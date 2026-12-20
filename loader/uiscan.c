/* uiscan.c - the loader finds the game's UI layer in what the game's render thread records.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method is ps5-mvfg's (dcbprobe.inc, uiauto; #153 by Arctco): the game's draws set their user data, some of
 * it pointing at tables of descriptors; one of those tables holds the UI layer's descriptor, and the game profile
 * says what that descriptor looks like (struct ng_game, ui_*). The core notes where the render thread's words go on
 * after the upscaler (common/ng_ui.h); from there this file walks them:
 *   - packets one after the other (type 2 and the one-word no-op: one word; type 1: the end);
 *   - SET_SH_REG (0x76) sets user data registers 0xc .. 0x2b; SET_SH_REG_PAIRS from memory (0x63) sets them from a
 *     table of (register, value) pairs;
 *   - two neighbouring registers that name an address in the game's descriptor range: 256 bytes read there, a
 *     descriptor checked every 16 bytes;
 *   - a chained INDIRECT_BUFFER (0x3f or 0x33 with bit 20 of its fourth word) ends the piece; the walk goes on in
 *     the piece it names.
 * ps5-mvfg does this inside the game, with the system's "is this readable" asked first. NG does it from the loader:
 * a read of memory that is not there fails here and the game never sees it. Before the core gets the words, the
 * image itself is checked readable all through: the GPU reading an image that is gone would take the game down.
 */
#include "uiscan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_LINKS   512u     /* pieces of command buffer one walk follows */
#define MAX_WORDS   0x100000u /* a piece's length has 20 bits */
#define TABLE_BYTES 256u     /* ps5-mvfg: DCBP_UD_BYTES */
#define PAIRS_MAX   4096u    /* bytes of a register pair table read */
#define SEEN        1024u
#define REG_LO      0x0cu
#define REG_HI      0x2bu
#define TABLE_LO    0x1000000000ull /* where the game's descriptor tables are */
#define TABLE_HI    0x1100000000ull
#define WALK_WORDS  0x100000u /* words one walk reads at most (one walk a poll): 4 MiB */

uint64_t ng_ui_layer_at(const struct ng_game *game, const uint32_t w[8])
{
    if (!game || !game->ui_bytes)
        return 0;
    for (int i = 0; i < 8; i++)
        if ((w[i] & game->ui_mask[i]) != game->ui_value[i])
            return 0;
    const uint64_t base = ((uint64_t)(w[1] & 0xffu) << 32 | w[0]) << 8;
    if (base < 0x1000000000ull || base >= 0x800000000000ull)
        return 0;
    return w[7] == (uint32_t)((base + game->ui_meta) >> 16) ? base : 0;
}

struct walk {
    const struct ng_game *game;
    pid_t pid;
    ng_ui_rw rd;
    uint32_t *out;
    struct ng_ui_scan_stats *stats;
    uint64_t seen[SEEN];
    uint64_t pieces[MAX_LINKS]; /* the pieces walked: a chain that comes back to one ends the walk */
    uint32_t val[REG_HI + 1];
    uint8_t set[REG_HI + 1];
};

/* a table of descriptors at p (each address once a walk) */
static int table_check(struct walk *k, uint64_t p)
{
    if (p < TABLE_LO || p >= TABLE_HI || (p & 3))
        return 0;
    uint32_t h = (uint32_t)((p >> 2) * 0x9e3779b97f4a7c15ull >> 54);
    for (uint32_t i = 0;; i++, h = (h + 1) % SEEN) {
        if (k->seen[h] == p || i == 16)
            return 0;
        if (!k->seen[h]) {
            k->seen[h] = p;
            break;
        }
    }
    uint8_t b[TABLE_BYTES];
    if (k->rd(k->pid, p, b, sizeof b) != 0)
        return 0;
    k->stats->tables++;
    for (uint32_t off = 0; off + 32 <= sizeof b; off += 16) {
        uint32_t w[8];
        memcpy(w, b + off, 32);
        if (ng_ui_layer_at(k->game, w)) {
            memcpy(k->out, w, 32);
            return 1;
        }
    }
    return 0;
}

/* the register pairs around registers lo .. hi, just set */
static int pairs(struct walk *k, uint32_t lo, uint32_t hi)
{
    for (uint32_t r = lo > REG_LO ? lo - 1 : REG_LO; r <= hi && r + 1 <= REG_HI; r++)
        if (k->set[r] && k->set[r + 1] && table_check(k, (uint64_t)(k->val[r + 1] & 0xffffu) << 32 | k->val[r]))
            return 1;
    return 0;
}

/* as many words from at as can be read (the piece the core noted reaches to the end of its buffer) */
static uint32_t read_words(struct walk *k, uint64_t at, uint32_t *w, uint32_t n)
{
    if (k->rd(k->pid, at, w, (size_t)n * 4) == 0)
        return n;
    uint32_t got = 0;
    while (got < n) {
        const uint32_t step = n - got < 1024 ? n - got : 1024;
        if (k->rd(k->pid, at + (uint64_t)got * 4, w + got, (size_t)step * 4) != 0)
            break;
        got += step;
    }
    return got;
}

int ng_ui_scan(const struct ng_game *game, pid_t pid, ng_ui_rw rd, uint64_t at, uint32_t words, uint32_t out[8],
               struct ng_ui_scan_stats *stats)
{
    struct walk *k = calloc(1, sizeof *k);
    uint32_t *w = malloc((size_t)MAX_WORDS * 4);
    uint8_t *pt = malloc(PAIRS_MAX);
    int found = 0;
    if (!k || !w || !pt || !game || !game->ui_bytes)
        goto done;
    k->game = game, k->pid = pid, k->rd = rd, k->out = out, k->stats = stats;
    uint32_t budget = WALK_WORDS;
    for (uint32_t link = 0; link < MAX_LINKS && at && words && budget && !found; link++) {
        /* The game's command buffer is a ring of pieces: words past a frame's end may still hold an old chain that
         * leads back to a piece walked already. Each piece once, and WALK_WORDS words a walk */
        int again = 0;
        for (uint32_t i = 0; i < link && !again; i++)
            again = k->pieces[i] == at;
        if (again)
            break;
        k->pieces[link] = at;
        uint32_t want = words > MAX_WORDS ? MAX_WORDS : words;
        want = want > budget ? budget : want;
        budget -= want;
        const uint32_t n = read_words(k, at, w, want);
        uint64_t next = 0;
        uint32_t next_words = 0;
        stats->links++;
        stats->words += n;
        for (uint32_t i = 0; i < n && !found;) {
            const uint32_t h = w[i], type = h >> 30;
            if (type == 2 || h == 0xffff1000u) {
                i++;
                continue;
            }
            if (type == 1)
                break;
            const uint32_t size = ((h >> 16) & 0x3fffu) + 2;
            if (i + size > n)
                break;
            stats->packets++;
            const uint32_t op = (h >> 8) & 0xffu;
            if (type == 3 && op == 0x76 && size >= 3) { /* SET_SH_REG */
                const uint32_t reg = w[i + 1] & 0xffffu;
                uint32_t lo = REG_HI + 1, hi = 0;
                for (uint32_t j = 0; j + 2 < size; j++)
                    if (reg + j >= REG_LO && reg + j <= REG_HI) {
                        k->val[reg + j] = w[i + 2 + j], k->set[reg + j] = 1;
                        lo = lo < reg + j ? lo : reg + j, hi = reg + j;
                    }
                found = hi && pairs(k, lo, hi);
            } else if (type == 3 && op == 0x63 && size >= 5) { /* SET_SH_REG_PAIRS from memory */
                const uint64_t table = (uint64_t)w[i + 2] << 32 | (w[i + 1] & ~3u);
                const uint32_t bytes = w[i + 4] * 8u > PAIRS_MAX ? PAIRS_MAX : w[i + 4] * 8u;
                if (bytes && rd(pid, table, pt, bytes) == 0) {
                    uint32_t lo = REG_HI + 1, hi = 0;
                    for (uint32_t r = 0; r + 8 <= bytes; r += 8) {
                        uint16_t reg;
                        uint32_t v;
                        memcpy(&reg, pt + r, 2);
                        memcpy(&v, pt + r + 4, 4);
                        if (reg >= REG_LO && reg <= REG_HI) {
                            k->val[reg] = v, k->set[reg] = 1;
                            lo = lo < reg ? lo : reg, hi = hi > reg ? hi : reg;
                        }
                    }
                    found = hi && pairs(k, lo, hi);
                }
            } else if (type == 3 && (op == 0x3f || op == 0x33) && size >= 4 && (w[i + 3] & (1u << 20))) { /* the chain */
                next = (uint64_t)(w[i + 2] & 0xffffu) << 32 | (w[i + 1] & ~3u);
                next_words = w[i + 3] & 0xfffffu;
                break;
            }
            i += size;
        }
        at = next, words = next_words;
    }
done:
    free(pt);
    free(w);
    free(k);
    return found;
}

/* the whole image readable (64 KiB apart, its last word, and the first word of its compression data) */
static int readable(const struct ng_game *game, pid_t pid, ng_ui_rw rd, const uint32_t w[8])
{
    const uint64_t base = ng_ui_layer_at(game, w);
    uint32_t v;
    if (!base)
        return 0;
    for (uint64_t off = 0; off < game->ui_bytes; off += 0x10000)
        if (rd(pid, base + off, &v, 4) != 0)
            return 0;
    return rd(pid, base + game->ui_bytes - 4, &v, 4) == 0 && rd(pid, base + game->ui_meta, &v, 4) == 0;
}

/* layers confirmed in earlier sessions: lines of eight words and "sdr" (ps5-mvfg's uimask-ok.txt) */
static int remembered(const char *path, const uint32_t w[8])
{
    FILE *f = path ? fopen(path, "r") : NULL;
    char line[160];
    int known = 0;
    while (f && !known && fgets(line, sizeof line, f)) {
        uint32_t r[8];
        char mode[8];
        known = sscanf(line, "%x %x %x %x %x %x %x %x %7s", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5], &r[6], &r[7],
                       mode) == 9 &&
                !strcmp(mode, "sdr") && !memcmp(r, w, 32);
    }
    if (f)
        fclose(f);
    return known;
}

static void remember(const char *path, const uint32_t w[8])
{
    if (!path || remembered(path, w))
        return;
    char dir[256];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        mkdir(dir, 0777);
    }
    FILE *f = fopen(path, "a");
    if (f) {
        fprintf(f, "%08x %08x %08x %08x %08x %08x %08x %08x sdr\n", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
        fclose(f);
    }
}

_Static_assert(offsetof(struct ng_ui, links) == offsetof(struct ng_ui, scans) + 4 &&
                   offsetof(struct ng_ui, tables) == offsetof(struct ng_ui, scans) + 8,
               "struct ng_ui_counts is written over scans, links and tables in one piece");
_Static_assert(offsetof(struct ng_ui, drop_want) == offsetof(struct ng_ui, drop_note) + 4,
               "the drop's mark is read in one piece");

int ng_ui_walk_due(uint32_t poll, int have, int again, uint32_t misses)
{
    if (again || (!have && misses < NG_UI_MISSES_MAX))
        return 1;
    return poll % NG_UI_LOOK_EVERY == 0;
}

int ng_ui_counts_due(uint32_t poll, const struct ng_ui_counts *now, const struct ng_ui_counts *written)
{
    if (!memcmp(now, written, sizeof *now))
        return 0;
    if (now->links != written->links || now->tables != written->tables)
        return 1;
    return poll % NG_UI_REFRESH_EVERY == 0;
}

static struct {
    /* gen: the last number a publish began with (never used twice: the core's forget takes a busy one as seen);
     * gen_whole, words, have: of the last publish whose writes all went in, so what the core may read */
    uint32_t polls, gen, gen_whole, want_seen, confirmed_seen, have, words[8];
    uint32_t after; /* only notes of the render thread numbered from this on are walked (0 = any) */
    uint32_t misses; /* walks in a row that found nothing (up to NG_UI_MISSES_MAX); a poll with no note to walk, or
                      * a note half written, reads nothing of the game's words and is not one */
    struct ng_ui_counts counts, written; /* the walk counters now, and as last written into the game (begin: all 0) */
    uint32_t on, turns;                  /* the masks as the last ng_ui_turn saw them, and their turns this game */
    uint32_t at[5];                      /* the self-check's counts at the last turn: checks, agree, few, unsure, disagree */
    uint32_t quick_left;                 /* quick polls that may still walk in this search (ng_ui_quick) */
    int quick_now, walked;               /* the poll being made is a quick one; the last poll walked a note */
} st;

/* the loader stays from game to game (loader/main.c run_once): nothing of one game's search is kept for the next */
void ng_ui_reset(void)
{
    memset(&st, 0, sizeof st);
}

int ng_ui_begin(const struct ng_game *game, pid_t pid, uint64_t block_at, ng_ui_wr wr)
{
    ng_ui_reset();
    if (!game || !game->ui_bytes)
        return 0;
    struct ng_ui u;
    memset(&u, 0, sizeof u);
    u.magic = NG_UI_MAGIC;
    return wr(pid, block_at, &u, sizeof u) == 0;
}

/* the core gets new words: gen marked busy (the core reads no words while it is), the words, whether they are
 * remembered, then the new number that says they are complete. One write may be refused alone in a running game
 * (loader/fence.h: the fence word not read): the writes end there, so gen stays busy and the core reads no number
 * whose words are not all in, and what the loader keeps as published stays as it was. The core still has its layer
 * from before then: the next polls prove that one readable and publish again, with a new number */
static void publish(pid_t pid, uint64_t block_at, ng_ui_wr wr, const char *remember_path, const uint32_t w[8],
                    uint32_t want)
{
    const uint32_t known = remembered(remember_path, w), gen = ++st.gen & ~NG_UI_GEN_BUSY, busy = gen | NG_UI_GEN_BUSY;
    if (wr(pid, block_at + offsetof(struct ng_ui, gen), &busy, 4) != 0 ||
        wr(pid, block_at + offsetof(struct ng_ui, words), w, 32) != 0 ||
        wr(pid, block_at + offsetof(struct ng_ui, known), &known, 4) != 0 ||
        wr(pid, block_at + offsetof(struct ng_ui, gen_want), &want, 4) != 0 ||
        wr(pid, block_at + offsetof(struct ng_ui, gen), &gen, 4) != 0)
        return;
    st.gen_whole = gen;
    memcpy(st.words, w, 32);
    st.have = w[0] || w[1];
}

void ng_ui_poll(const struct ng_game *game, pid_t pid, uint64_t block_at, ng_ui_rw rd, ng_ui_wr wr, const char *remember_path,
                struct ng_ui *copy)
{
    struct ng_ui u;
    /* a quick poll (ng_ui_quick) is no poll of the twice-a-second count: the walks that go by that count, and the
     * walks that found nothing before the search slows down, stay as they are in time. Taken before the read below:
     * a poll whose read fails ends there, and the next regular poll must not pass for a quick one */
    const int quick = st.quick_now;
    st.quick_now = 0;
    /* zeroed first: a game whose memory is going answers with an empty copy that leaves the buffer as it was, and the
     * last poll's block (NG's magic and all) must not pass for this one */
    memset(&u, 0, sizeof u);
    if (!game || !game->ui_bytes || rd(pid, block_at, &u, sizeof u) != 0 || u.magic != NG_UI_MAGIC)
        return;
    st.walked = 0;
    if (!quick)
        st.polls++;
    /* The words the core says it reads (the last ones published): proven readable on every poll, whatever the walk
     * below does and whatever the core asked, and taken back at once when they are not (the image is gone) */
    if (u.used_gen && u.used_gen == st.gen_whole && (st.words[0] || st.words[1]) && !readable(game, pid, rd, st.words)) {
        static const uint32_t none[8];
        publish(pid, block_at, wr, remember_path, none, u.want);
        u.used_gen = 0;
        st.misses = 0; /* a new search: walks every poll again */
    }
    const int again = u.want != st.want_seen; /* the core dropped the layer: whatever is found is new */
    if (again) {
        /* The game may have made its images anew: the notes from before the drop may name the old layer, and that
         * image may still be readable for a moment before the game frees it. Only notes the render thread made after
         * the core's drop (one more to spare) are walked. The core marks where the notes were at its drop (drop_note,
         * read again here, after `want`: it wrote the mark before `want`); a mark of another drop, or none, leaves the
         * notes from now on, as without it. After a menu (no notes in it) the game's first frames already have notes
         * past the mark, so a poll that comes after the menu closed walks them at once, as at the game's start */
        st.want_seen = u.want, st.have = 0;
        st.after = (u.note_seq & ~1u) / 2 + 1;
        uint32_t mark[2]; /* drop_note, drop_want */
        if (rd(pid, block_at + offsetof(struct ng_ui, drop_note), mark, sizeof mark) == 0 && mark[1] == u.want &&
            mark[0] + 1 < st.after)
            st.after = mark[0] + 1;
        st.misses = 0; /* a new search: walks every poll again */
    }
    if (quick ? again || !st.have : ng_ui_walk_due(st.polls, st.have, again, st.misses)) {
        struct ng_ui_scan_stats stats = { 0, 0, 0, 0 };
        uint32_t w[8];
        int found = 0, walked = 0;
        if (!(u.note_seq & 1)) {
            /* one walk a poll: the newest note whose words are done (the newest note's words may still be being
             * written: the one before it) */
            const uint32_t newest = u.note_seq / 2 - 1;
            for (uint32_t age = 1; age < NG_UI_STARTS; age++) {
                const struct ng_ui_start s = u.start[(newest - age) % NG_UI_STARTS];
                if (u.note_seq / 2 > age && s.frame == newest - age && s.frame >= st.after && s.at && s.words) {
                    found = ng_ui_scan(game, pid, rd, s.at, s.words, w, &stats);
                    walked = 1;
                    break;
                }
            }
        }
        st.walked = walked;
        if (walked) { /* the counters are of walks: a poll with nothing to walk leaves them */
            st.counts.scans++;
            st.counts.links = stats.links, st.counts.tables = stats.tables;
        }
        if (found && readable(game, pid, rd, w)) {
            st.misses = 0;
            if (!st.have || memcmp(w, st.words, 32))
                publish(pid, block_at, wr, remember_path, w, u.want);
        } else {
            /* a walk that read the game's words and found nothing: a game that is closing or draws no UI layer looks
             * like this, and after NG_UI_MISSES_MAX of them in a row it is walked less often. A note half written or
             * no note to walk (a loading screen before the render thread notes anything) read nothing and do not
             * count: the walks every poll are kept for when there are words to walk */
            if (walked && !quick && st.misses < NG_UI_MISSES_MAX)
                st.misses++;
            if (st.have && !readable(game, pid, rd, st.words)) {
                static const uint32_t none[8];
                publish(pid, block_at, wr, remember_path, none, u.want); /* the image is gone: the core stops reading it */
                st.misses = 0; /* a new search: walks every poll again, whatever the walks found while it was known */
            }
        }
    }
    /* the walk counters (status only) go into the game when the last walk read other pieces or tables, or now and
     * then for the number of walks: most polls write nothing. A write that fails is dropped, not tried again on the
     * next polls: they are for status.txt only, and a game whose writes fail may be closing */
    if (!quick && ng_ui_counts_due(st.polls, &st.counts, &st.written)) { /* at the regular polls only */
        wr(pid, block_at + offsetof(struct ng_ui, scans), &st.counts, sizeof st.counts);
        st.written = st.counts;
    }
    if (u.agree != st.confirmed_seen) { /* a check agreed with the words in use: remembered */
        st.confirmed_seen = u.agree;
        if (st.have && u.used_gen == st.gen_whole)
            remember(remember_path, st.words);
    }
    if (copy)
        rd(pid, block_at, copy, sizeof *copy);
}

_Static_assert(NG_UI_TURN_EVERY == 64, "ng_ui_turn's line names every 64th turn");

int ng_ui_quick(pid_t pid, uint64_t block_at, ng_ui_rw rd)
{
    uint32_t want = 0;
    if (!st.polls || rd(pid, block_at + offsetof(struct ng_ui, want), &want, sizeof want) != 0)
        return 0;
    if (want != st.want_seen)
        st.quick_left = NG_UI_QUICK_WALKS; /* the core dropped the layer: a new search */
    else if (st.have)
        return 0;
    else {
        if (st.walked && st.quick_left)
            st.quick_left--; /* the quick poll before this one walked a note and found nothing */
        if (!st.quick_left)
            return 0;
    }
    st.quick_now = 1;
    return 1;
}

int ng_ui_turn(const struct ng_ui *u, char *out, size_t cap)
{
    if (u->magic != NG_UI_MAGIC || !u->on == !st.on)
        return 0;
    const uint32_t now[5] = { u->checks, u->agree, u->few, u->unsure, u->disagree };
    uint32_t d[5];
    for (int i = 0; i < 5; i++)
        d[i] = now[i] - st.at[i], st.at[i] = now[i];
    st.on = u->on != 0;
    st.turns++;
    if (st.turns > NG_UI_TURN_LINES && st.turns % NG_UI_TURN_EVERY)
        return 0;
    const int n = snprintf(out, cap,
                           "ui_masks: %s (turn %u) at check %u; since the turn before: %u checks, %u agree, %u too "
                           "little, %u unsure, %u disagree; the last check: %u points in B's opaque mask, %u of them the "
                           "game's UI mark, r %.3f; layer gen %u, in use %u, remembered %u, asked again %u; layers "
                           "dropped: %u remade, %u menu, %u rested, %u unsure%s",
                           st.on ? "on" : "off", st.turns, u->checks, d[0], d[1], d[2], d[3], d[4],
                           ng_ui_points(u->last_points, 0), ng_ui_points(u->last_points, 1), (double)u->last_r / 1000.0,
                           u->gen, u->used_gen, u->known, u->want, ng_ui_drop_count(u->drops, NG_UI_DROP_REMADE),
                           ng_ui_drop_count(u->drops, NG_UI_DROP_MENU), ng_ui_drop_count(u->drops, NG_UI_DROP_REST),
                           ng_ui_drop_count(u->drops, NG_UI_DROP_UNSURE),
                           st.turns == NG_UI_TURN_LINES ? "; from here on a line for every 64th turn only" : "");
    return n < 0 ? 0 : (size_t)n >= cap ? (int)cap - 1 : n;
}

int ng_ui_status(char *out, size_t cap, const struct ng_ui *u)
{
    if (u->magic != NG_UI_MAGIC)
        return snprintf(out, cap, "ui_layer=not looked for (the game profile knows none, or the upscaler is not hooked)\n");
    static const char *const hud[] = { "neither", "minimap", "compass", "minimap and compass" };
    return snprintf(out, cap,
                    "ui_layer=%s gen=%u in_use=%u remembered=%u walks=%u pieces=%u tables=%u asked_again=%u\n"
                    "ui_words=%08x %08x %08x %08x %08x %08x %08x %08x\n"
                    "ui_masks=%s checks=%u agree=%u too_little=%u unsure=%u disagree=%u turns=%u\n"
                    "ui_last_check=%u points in B's opaque mask, %u of them the game's UI mark; r %.3f\n"
                    "ui_drops=remade %u, menu %u, rested %u, looked again %u (layers in use dropped, 255 at most)\n"
                    "ui_frames=masks %u, UI motion %u; layers without room for their buffer %u\n"
                    "ui_tiles=with UI %u moving %u unsure %u list_full %u\n"
                    "hud_check=%s%s (size: hold %u, last look %s, points panel %u Large %u guard %u)\n"
                    "hud_frames=exact masks %u, HUD rules %u (by the check %u, hud 1 always %u, no layer in use %u, "
                    "10-bit by the minimap's place %u), none (hud 2) %u; masks on but not both there %u, exact masks "
                    "dropped %u times\n",
                    u->gen && (u->words[0] || u->words[1]) ? "found" : "not found", u->gen, u->used_gen, u->known,
                    u->scans, u->links, u->tables, u->want, u->words[0], u->words[1], u->words[2], u->words[3],
                    u->words[4], u->words[5], u->words[6], u->words[7], u->on ? "on" : "off", u->checks, u->agree,
                    u->few, u->unsure, u->disagree, st.turns, ng_ui_points(u->last_points, 0),
                    ng_ui_points(u->last_points, 1), (double)u->last_r / 1000.0,
                    ng_ui_drop_count(u->drops, NG_UI_DROP_REMADE), ng_ui_drop_count(u->drops, NG_UI_DROP_MENU),
                    ng_ui_drop_count(u->drops, NG_UI_DROP_REST), ng_ui_drop_count(u->drops, NG_UI_DROP_UNSURE),
                    u->mask_frames, u->motion_frames, u->no_room, u->tiles[0], u->tiles[1], u->tiles[2], u->tiles[3],
                    u->hud & 8 ? "none yet" : hud[u->hud & 3], (u->hud & 12) == 4 ? ", large minimap" : "",
                    u->hud >> 8 & 127, u->hud >> 15 & 1 ? "asked" : "no masks", u->hud >> 16 & 31, u->hud >> 21 & 31,
                    u->hud >> 26 & 15,
                    u->hud_frames[0],
                    u->hud_frames[2] + u->hud_frames[3] + u->hud_frames[4] + u->hud_frames[5], u->hud_frames[5],
                    u->hud_frames[3], u->hud_frames[4], u->hud_frames[2], u->hud_frames[1], u->exact_gaps,
                    u->exact_drops);
}
