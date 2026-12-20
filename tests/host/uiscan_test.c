/* uiscan_test.c - loader/uiscan.c: how often a poll walks the game's words and writes into its block. A game that is
 * closing or draws no UI layer is left alone: after NG_UI_MISSES_MAX walks in a row that found nothing, one walk in
 * NG_UI_LOOK_EVERY polls; the walk counters written only when they changed (the number of walks alone: every
 * NG_UI_REFRESH_EVERY polls). Against a stand-in game in memory: its block, two pieces of command words (one with
 * nothing, one whose user data names a table with the UI layer's descriptor), the table and the image.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../../loader/uiscan.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

#define BLOCK     0x0000000200000000ull
#define CMD_EMPTY 0x0000000300000000ull /* 16 words of nothing */
#define CMD_UI    0x0000000300001000ull /* SET_SH_REG of user data 0xc, 0xd: the table at TABLE */
#define TABLE     0x0000001000000000ull /* in the game's descriptor range (uiscan.c TABLE_LO .. TABLE_HI) */
#define IMAGE     0x0000002000000000ull
#define IMAGE_BYTES 0x20000u
#define META      0x10000u

static struct ng_ui block;
static uint32_t cmd_empty[16], cmd_ui[16];
static uint8_t table[256];
static int image_there = 1, wr_fails;
static int wr_refuse; /* n: the n'th write from now is refused, alone (loader/fence.h: the fence word not read) */
static int empty_reads; /* a game whose memory is going: a read says done and leaves the buffer as it was */
static int block_fails; /* the read of the whole block fails (the 4 bytes a tick reads still come) */
static unsigned walks, writes, count_writes;

static int in(uint64_t at, size_t n, uint64_t lo, size_t bytes)
{
    return at >= lo && at + n <= lo + bytes;
}

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    if (at == CMD_EMPTY || at == CMD_UI)
        walks++; /* a walk reads its first piece from the start, in one read when it is all there */
    if (empty_reads)
        return 0;
    if (block_fails && at == BLOCK && n == sizeof block)
        return -1;
    if (in(at, n, BLOCK, sizeof block)) {
        memcpy(buf, (uint8_t *)&block + (at - BLOCK), n);
        return 0;
    }
    if (in(at, n, CMD_EMPTY, sizeof cmd_empty)) {
        memcpy(buf, (uint8_t *)cmd_empty + (at - CMD_EMPTY), n);
        return 0;
    }
    if (in(at, n, CMD_UI, sizeof cmd_ui)) {
        memcpy(buf, (uint8_t *)cmd_ui + (at - CMD_UI), n);
        return 0;
    }
    if (in(at, n, TABLE, sizeof table)) {
        memcpy(buf, table + (at - TABLE), n);
        return 0;
    }
    if (image_there && in(at, n, IMAGE, IMAGE_BYTES)) {
        memset(buf, 0, n);
        return 0;
    }
    return -1;
}

static int wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    if (wr_fails || !in(at, n, BLOCK, sizeof block))
        return -1;
    if (wr_refuse && !--wr_refuse)
        return -1;
    writes++;
    if (at == BLOCK + offsetof(struct ng_ui, scans))
        count_writes++;
    memcpy((uint8_t *)&block + (at - BLOCK), buf, n);
    return 0;
}

/* the core's side, as core/ui.c ui_frame takes the loader's words: a number that is new and not busy, its words read
 * once; all 0, or of a search before the last drop, is no layer */
static uint32_t core_seen;
static int core_has;

static void core_frame(void)
{
    const uint32_t gen = block.gen;
    if (gen == core_seen || (gen & NG_UI_GEN_BUSY))
        return;
    core_seen = gen;
    core_has = gen && block.gen_want == block.want && (block.words[0] || block.words[1]);
    block.used_gen = core_has ? gen : 0;
}

/* the game made its images anew (core/ui.c forget): the layer dropped, a number being written is from before as well */
static void core_forget(void)
{
    core_has = 0, block.used_gen = 0;
    core_seen = block.gen & ~NG_UI_GEN_BUSY;
    block.drop_note = (block.note_seq & ~1u) / 2;
    block.drop_want = block.want + 1;
    block.want++;
}

/* the render thread noted a start in frame `frame`, and one after it (the newest, whose words may still be written) */
static void note(uint64_t at, uint32_t frame)
{
    block.note_seq = (frame + 2) * 2;
    block.start[frame % NG_UI_STARTS] = (struct ng_ui_start){ at, 16, frame };
}

/* polls from..to (numbered as uiscan.c numbers them); the walks and the counter writes they made */
static void polls(const struct ng_game *g, uint32_t from, uint32_t to, unsigned *w, unsigned *c)
{
    const unsigned w0 = walks, c0 = count_writes;
    for (uint32_t p = from; p <= to; p++)
        ng_ui_poll(g, 1, BLOCK, rd, wr, NULL, NULL);
    *w = walks - w0, *c = count_writes - c0;
}

int main(void)
{
    /* the walk: every poll while the layer is not known and fewer than NG_UI_MISSES_MAX walks in a row failed */
    EXPECT(ng_ui_walk_due(1, 0, 0, 0) && ng_ui_walk_due(7, 0, 0, NG_UI_MISSES_MAX - 1));
    EXPECT(!ng_ui_walk_due(21, 0, 0, NG_UI_MISSES_MAX) && !ng_ui_walk_due(39, 0, 0, NG_UI_MISSES_MAX));
    EXPECT(ng_ui_walk_due(NG_UI_LOOK_EVERY * 2, 0, 0, NG_UI_MISSES_MAX));
    /* the layer known: every NG_UI_LOOK_EVERY polls, however the walks went */
    EXPECT(!ng_ui_walk_due(5, 1, 0, 0) && ng_ui_walk_due(NG_UI_LOOK_EVERY, 1, 0, 0));
    /* the core dropped the layer: a walk at once, backed off or not */
    EXPECT(ng_ui_walk_due(21, 0, 1, NG_UI_MISSES_MAX) && ng_ui_walk_due(5, 1, 1, 0));

    /* the counters: nothing new, nothing written, refresh or not */
    const struct ng_ui_counts a = { 5, 3, 2 };
    struct ng_ui_counts b = a;
    EXPECT(!ng_ui_counts_due(1, &a, &b) && !ng_ui_counts_due(NG_UI_REFRESH_EVERY, &a, &b));
    /* other pieces or tables: written at once */
    b.links = 4;
    EXPECT(ng_ui_counts_due(3, &a, &b));
    b = a, b.tables = 0;
    EXPECT(ng_ui_counts_due(3, &a, &b));
    /* only the number of walks moved: every NG_UI_REFRESH_EVERY polls */
    b = a, b.scans = 1;
    EXPECT(!ng_ui_counts_due(3, &a, &b) && ng_ui_counts_due(NG_UI_REFRESH_EVERY * 3, &a, &b));

    /* the game's profile: any words whose seventh names the image's compression data */
    struct ng_game game;
    memset(&game, 0, sizeof game);
    game.ui_bytes = IMAGE_BYTES, game.ui_meta = META;
    const uint32_t layer[8] = { (uint32_t)(IMAGE >> 8), (uint32_t)(IMAGE >> 40), 0, 0, 0, 0, 0,
                                (uint32_t)((IMAGE + META) >> 16) };
    EXPECT(ng_ui_layer_at(&game, layer) == IMAGE);
    memcpy(table + 64, layer, sizeof layer);
    cmd_ui[0] = 3u << 30 | 2u << 16 | 0x76u << 8; /* SET_SH_REG, three words: register 0xc, then 0xc and 0xd */
    cmd_ui[1] = 0x0c, cmd_ui[2] = (uint32_t)TABLE, cmd_ui[3] = (uint32_t)(TABLE >> 32);
    unsigned w, c;

    /* A game that draws no UI layer (or has stopped drawing): a walk each poll for NG_UI_MISSES_MAX polls, then one
     * in NG_UI_LOOK_EVERY. The counters: at the first walk (its pieces are new), then only every
     * NG_UI_REFRESH_EVERY polls and only when a walk came since */
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1 && block.magic == NG_UI_MAGIC);
    note(CMD_EMPTY, 1);
    writes = 0;
    polls(&game, 1, 20, &w, &c);
    EXPECT(w == 20 && c == 2 && writes == 2 && block.scans == 20 && block.links == 1 && block.tables == 0);
    polls(&game, 21, 39, &w, &c);
    EXPECT(w == 0 && c == 0 && writes == 2);
    polls(&game, 40, 100, &w, &c);
    EXPECT(w == 4 && c == 4 && writes == 6 && block.scans == 24 && block.gen == 0);

    /* a note half written walks nothing: it is not a walk, and the counters stay as they are */
    block.note_seq |= 1;
    polls(&game, 101, 140, &w, &c);
    EXPECT(w == 0 && c == 0 && block.scans == 24);

    /* the core dropped the layer: walks every poll again, NG_UI_MISSES_MAX of them, and only notes the render thread
     * makes from then on (the first poll sees the half written one: nothing to walk, and not a miss) */
    block.want = 1;
    polls(&game, 141, 141, &w, &c);
    EXPECT(w == 0 && c == 0);
    note(CMD_EMPTY, block.note_seq / 2 + 1);
    polls(&game, 142, 161, &w, &c);
    EXPECT(w == 20 && c == 1 && block.scans == 43);
    polls(&game, 162, 200, &w, &c);
    EXPECT(w == 2 && c == 2 && block.scans == 46);

    /* The core's mark of its drop (core/ui.c forget: drop_note, drop_want, then want), the layer found before it. 0: a
     * menu closes before the loader's next poll: that poll walks a note the game made after the drop and publishes the
     * layer. 1: the mark is of another drop: only notes from that poll on, as without a mark (the next poll finds it).
     * 2: a poll in the menu (no note since the drop) walks nothing; the first poll after it finds the layer */
    for (int k = 0; k < 3; k++) {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        EXPECT(block.gen == 1);
        block.drop_note = block.note_seq / 2; /* notes of frames 0 to 2 done */
        block.drop_want = k == 1 ? 7 : 1;
        block.want = 1;
        if (k == 2) {
            polls(&game, 2, 2, &w, &c);
            EXPECT(w == 0 && block.gen == 1);
        }
        note(CMD_UI, 4); /* the game's frames after the menu: 3 and 4 noted, 5 being noted */
        polls(&game, 3, 3, &w, &c);
        if (k == 1) {
            EXPECT(w == 0 && block.gen == 1);
            note(CMD_UI, 7);
            polls(&game, 4, 4, &w, &c);
        }
        EXPECT(w == 1 && block.gen == 2 && block.gen_want == 1 && !memcmp((const void *)block.words, layer, 32));
        if (fails)
            printf("  the drop's mark, case %d: walks %u gen %u\n", k, w, block.gen);
    }

    /* Between two polls (ng_ui_quick, the loader's ticks). Nothing before the first poll, and nothing while the layer
     * is known and the core has not dropped it (one read of 4 bytes, no walk). The core drops it (a menu): the next
     * tick polls at once; in the menu (no note past the drop) the quick polls walk nothing and use up none of their
     * walks; the first note past the drop is walked by the tick that sees it and the layer published, without a poll of
     * the twice-a-second count between. Then quiet again */
    {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        EXPECT(ng_ui_quick(1, BLOCK, rd) == 0);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        EXPECT(block.gen == 1);
        unsigned w0 = walks;
        for (int i = 0; i < 50; i++)
            EXPECT(ng_ui_quick(1, BLOCK, rd) == 0);
        EXPECT(walks == w0);
        core_seen = 0, core_frame();
        EXPECT(core_has);
        core_forget(); /* notes of frames 0 to 2 done at the drop */
        int quick = 0;
        for (int i = 0; i < 200; i++) /* 8 s of menu: every tick polls, none walks */
            if (ng_ui_quick(1, BLOCK, rd))
                quick++, ng_ui_poll(&game, 1, BLOCK, rd, wr, NULL, NULL);
        EXPECT(quick == 200 && walks == w0 && block.gen == 1);
        note(CMD_UI, 4); /* the menu closed: frames 3 and 4 noted */
        EXPECT(ng_ui_quick(1, BLOCK, rd) == 1);
        ng_ui_poll(&game, 1, BLOCK, rd, wr, NULL, NULL);
        EXPECT(walks == w0 + 1 && block.gen == 2 && block.gen_want == block.want && !memcmp((const void *)block.words, layer, 32));
        core_frame();
        EXPECT(core_has);
        EXPECT(ng_ui_quick(1, BLOCK, rd) == 0);
        /* a drop after which the game shows no layer (a cutscene without UI): the quick polls walk NG_UI_QUICK_WALKS
         * notes that find nothing (the first quick poll has no note past the drop yet), then the ticks are quiet and
         * the polls go on as before: none of the quick walks counted before the search slows down */
        core_forget();
        quick = 0, w0 = walks;
        for (uint32_t f = 6; f < 400; f++) {
            note(CMD_EMPTY, f);
            if (ng_ui_quick(1, BLOCK, rd))
                quick++, ng_ui_poll(&game, 1, BLOCK, rd, wr, NULL, NULL);
        }
        EXPECT(quick == (int)NG_UI_QUICK_WALKS + 1 && walks == w0 + NG_UI_QUICK_WALKS && block.gen == 2);
        if (fails)
            printf("  quick polls, no layer: %d quick, walks %u, gen %u\n", quick, walks - w0, block.gen);
        note(CMD_EMPTY, 401);
        polls(&game, 2, NG_UI_MISSES_MAX + 1, &w, &c);
        EXPECT(w == NG_UI_MISSES_MAX);
        note(CMD_UI, 404); /* the layer is back: found by the next walk that is due */
        polls(&game, NG_UI_MISSES_MAX + 2, NG_UI_LOOK_EVERY * 2, &w, &c);
        EXPECT(w == 1 && block.gen == 3 && !memcmp((const void *)block.words, layer, 32));
        if (fails)
            printf("  quick polls: %d quick, walks %u, gen %u\n", quick, walks - w0, block.gen);
    }

    /* A quick poll whose read of the block fails ends there, and the regular poll after it is a regular one (before
     * the review it passed for the quick one: not counted, so every walk by the count came a poll late from then on).
     * The layer known at poll 1; a drop, the tick's quick poll fails; poll 2 walks for the drop and finds the layer;
     * the look at the known layer is due at poll NG_UI_LOOK_EVERY, not one later */
    {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        EXPECT(block.gen == 1);
        core_seen = 0, core_frame();
        core_forget();
        note(CMD_UI, 4);
        EXPECT(ng_ui_quick(1, BLOCK, rd) == 1);
        block_fails = 1;
        ng_ui_poll(&game, 1, BLOCK, rd, wr, NULL, NULL);
        block_fails = 0;
        EXPECT(block.gen == 1);
        polls(&game, 2, 2, &w, &c);
        EXPECT(w == 1 && block.gen == 2 && block.gen_want == block.want);
        core_frame();
        polls(&game, 3, NG_UI_LOOK_EVERY - 1, &w, &c);
        EXPECT(w == 0);
        polls(&game, NG_UI_LOOK_EVERY, NG_UI_LOOK_EVERY, &w, &c);
        EXPECT(w == 1);
        if (fails)
            printf("  a quick poll's read failed: walks %u at poll %u, gen %u\n", w, (unsigned)NG_UI_LOOK_EVERY, block.gen);
    }

    /* The walk counters (status only) are written at the regular polls: a quick poll whose walk read other tables
     * than the last written ones (the layer gone after a drop) writes none of them, where before the review each of
     * up to 25 ticks a second could; the next regular poll does */
    {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        EXPECT(block.gen == 1 && c == 1 && block.tables == 1);
        core_seen = 0, core_frame();
        core_forget();
        note(CMD_EMPTY, 4);
        const unsigned c0 = count_writes, w0 = walks;
        EXPECT(ng_ui_quick(1, BLOCK, rd) == 1);
        ng_ui_poll(&game, 1, BLOCK, rd, wr, NULL, NULL);
        const unsigned at_quick = count_writes - c0;
        EXPECT(walks == w0 + 1 && at_quick == 0 && block.tables == 1); /* walked; the game still holds the old counters */
        polls(&game, 2, 2, &w, &c);
        EXPECT(c == 1 && block.tables == 0 && block.scans >= 2);
        if (fails)
            printf("  counters at a quick poll: %u writes at it, %u at the poll after, scans %u tables %u\n", at_quick, c,
                   block.scans, block.tables);
    }

    /* a game that has the layer: found at the first walk and published, then looked at every NG_UI_LOOK_EVERY polls
     * (the counters written with it); nothing else is written while it stays */
    ng_ui_reset();
    memset(&block, 0, sizeof block);
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
    note(CMD_UI, 1);
    writes = 0;
    polls(&game, 1, 1, &w, &c);
    EXPECT(w == 1 && c == 1 && block.gen == 1 && !memcmp((const void *)block.words, layer, 32) && block.scans == 1 &&
           block.links == 1 && block.tables == 1);
    const unsigned after_found = writes;
    polls(&game, 2, 59, &w, &c);
    EXPECT(w == 2 && c == 2 && writes == after_found + 2 && block.gen == 1 && block.scans == 3);

    /* the image goes (the game is closing): the next walk takes the words back, then walks every poll for
     * NG_UI_MISSES_MAX walks in a row that found nothing (the count starts over at the take back), then one in
     * NG_UI_LOOK_EVERY */
    image_there = 0;
    polls(&game, 60, 60, &w, &c);
    EXPECT(w == 1 && block.gen == 2 && block.words[0] == 0 && block.words[1] == 0);
    polls(&game, 61, 80, &w, &c);
    EXPECT(w == 20);
    polls(&game, 81, 119, &w, &c);
    EXPECT(w == 1);

    /* A game start or a long load: for longer than NG_UI_MISSES_MAX polls the render thread has noted nothing, then a
     * note half written. None of those polls is a walk, so the first note with words done is walked at once, and the
     * layer found there; no counter was written before it */
    ng_ui_reset();
    memset(&block, 0, sizeof block);
    image_there = 1;
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
    polls(&game, 1, 15, &w, &c);
    EXPECT(w == 0 && c == 0);
    note(CMD_UI, 1);
    block.note_seq |= 1;
    polls(&game, 16, 30, &w, &c);
    EXPECT(w == 0 && c == 0 && block.gen == 0);
    block.note_seq &= ~1u;
    polls(&game, 31, 31, &w, &c);
    EXPECT(w == 1 && c == 1 && block.gen == 1 && block.scans == 1);

    /* The layer known, then not drawn for a long while (a pause menu or a map: the newest frames have no layer, its
     * image stays readable): every walk while it is known finds nothing. When the image then goes, the take back
     * starts a new search that walks every poll again */
    for (int top = 0; top < 2; top++) {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        EXPECT(w == 1 && block.gen == 1);
        if (top)
            block.used_gen = 1; /* the core reads the words: each poll proves them readable, the take back is at once */
        note(CMD_EMPTY, 2);
        polls(&game, 2, 400, &w, &c);
        EXPECT(w == 20 && block.gen == 1);
        image_there = 0;
        if (top) {
            polls(&game, 401, 420, &w, &c);
            EXPECT(w == 20 && block.gen == 2 && block.words[0] == 0);
        } else {
            polls(&game, 401, 420, &w, &c); /* the take back at the walk of poll 420 */
            EXPECT(w == 1 && block.gen == 2 && block.words[0] == 0);
            polls(&game, 421, 440, &w, &c);
            EXPECT(w == 20);
        }
    }

    /* One write of a publish refused, alone (the words the core reads name an image that is gone, the take back's
     * n'th write does not go in): the core never gets a complete number with the words from before, the loader does
     * not take the words as taken back, and the next poll takes them back. Before, the loader counted the publish as
     * done: with the words' write refused the core took the gone image again under the new number, with the last
     * write refused the number stayed busy, and no later poll looked at that image again */
    for (int n = 1; n <= 5; n++) {
        ng_ui_reset();
        memset(&block, 0, sizeof block);
        image_there = 1, core_seen = 0, core_has = 0;
        EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
        note(CMD_UI, 1);
        polls(&game, 1, 1, &w, &c);
        core_frame();
        EXPECT(core_has && block.used_gen == 1);
        image_there = 0;
        wr_refuse = n;
        polls(&game, 2, 2, &w, &c);
        core_frame();
        EXPECT(!wr_refuse && (block.gen == 1 || (block.gen & NG_UI_GEN_BUSY)) && block.used_gen == 1);
        polls(&game, 3, 3, &w, &c);
        core_frame();
        EXPECT(!core_has && block.used_gen == 0 && !(block.gen & NG_UI_GEN_BUSY) && block.gen > 1 && block.words[0] == 0 &&
               block.words[1] == 0);
        if (fails)
            printf("  a publish's write %d refused: gen %x, in use %u, words %x %x\n", n, block.gen, block.used_gen,
                   block.words[0], block.words[1]);
    }
    /* ... and a number left busy by it is never used again: the core that drops its layer meanwhile (the game made its
     * images anew) takes that number as seen, and still takes the layer the next search publishes */
    ng_ui_reset();
    memset(&block, 0, sizeof block);
    image_there = 1, core_seen = 0, core_has = 0;
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
    note(CMD_UI, 1);
    polls(&game, 1, 1, &w, &c);
    core_frame();
    image_there = 0;
    wr_refuse = 3;
    polls(&game, 2, 2, &w, &c);
    EXPECT(block.gen & NG_UI_GEN_BUSY);
    core_forget();
    image_there = 1;
    note(CMD_UI, 4);
    polls(&game, 3, 3, &w, &c);
    core_frame();
    EXPECT(core_has && block.used_gen == block.gen && !(block.gen & NG_UI_GEN_BUSY) && !memcmp((const void *)block.words, layer, 32));

    /* a counter write that fails is dropped: not tried again on the next polls, only when the counters are due again */
    ng_ui_reset();
    memset(&block, 0, sizeof block);
    image_there = 1;
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
    note(CMD_EMPTY, 1);
    wr_fails = 1;
    polls(&game, 1, 1, &w, &c);
    EXPECT(w == 1 && c == 0 && block.links == 0);
    wr_fails = 0;
    polls(&game, 2, 19, &w, &c);
    EXPECT(w == 18 && c == 0 && block.scans == 0 && block.links == 0);
    polls(&game, 20, 20, &w, &c);
    EXPECT(w == 1 && c == 1 && block.scans == 20 && block.links == 1);

    /* an empty copy of the block (the game's memory going: the read says done, the buffer is as it was): the last
     * poll's block does not pass for this one, so nothing is walked and nothing written */
    ng_ui_reset();
    memset(&block, 0, sizeof block);
    EXPECT(ng_ui_begin(&game, 1, BLOCK, wr) == 1);
    note(CMD_EMPTY, 1);
    polls(&game, 1, 5, &w, &c);
    EXPECT(w == 5);
    empty_reads = 1;
    writes = 0;
    polls(&game, 6, 25, &w, &c);
    empty_reads = 0;
    EXPECT(w == 0 && c == 0 && writes == 0);

    /* the masks' turns (blackbox.txt): a line when they went on or off since the last look, with the self-check's
     * answers since the turn before; none while they stay; the first NG_UI_TURN_LINES turns of a game, then every
     * NG_UI_TURN_EVERY'th, and status.txt's turns= counts them all; nothing for a block that is not NG's */
    {
        static struct ng_ui u;
        static char line[480], out[2048];
        ng_ui_reset();
        memset(&u, 0, sizeof u);
        EXPECT(ng_ui_turn(&u, line, sizeof line) == 0);
        u.magic = NG_UI_MAGIC;
        u.checks = 5, u.agree = 2, u.few = 3, u.used_gen = u.gen = 1;
        EXPECT(ng_ui_turn(&u, line, sizeof line) == 0);
        u.on = 1;
        u.last_points = 40 | 38 << 16, u.last_r = 953;
        EXPECT(ng_ui_turn(&u, line, sizeof line) > 0 &&
               !strcmp(line, "ui_masks: on (turn 1) at check 5; since the turn before: 5 checks, 2 agree, 3 too little, 0 "
                             "unsure, 0 disagree; the last check: 40 points in B's opaque mask, 38 of them the game's UI "
                             "mark, r 0.953; layer gen 1, in use 1, remembered 0, asked again 0; layers dropped: 0 remade, "
                             "0 menu, 0 rested, 0 unsure"));
        EXPECT(ng_ui_turn(&u, line, sizeof line) == 0);
        u.checks = 37, u.agree = 20, u.few = 6, u.unsure = 7, u.disagree = 4, u.on = 0;
        u.last_points = 50 | 12 << 16, u.last_r = -120;
        u.drops = 3u << NG_UI_DROP_REMADE * 8 | 9u << NG_UI_DROP_MENU * 8 | 255u << NG_UI_DROP_REST * 8 | 1u << NG_UI_DROP_UNSURE * 8;
        EXPECT(ng_ui_turn(&u, line, sizeof line) > 0 &&
               !strcmp(line, "ui_masks: off (turn 2) at check 37; since the turn before: 32 checks, 18 agree, 3 too "
                             "little, 7 unsure, 4 disagree; the last check: 50 points in B's opaque mask, 12 of them the "
                             "game's UI mark, r -0.120; layer gen 1, in use 1, remembered 0, asked again 0; layers dropped: "
                             "3 remade, 9 menu, 255 rested, 1 unsure"));
        unsigned lines = 0, last = 0;
        for (unsigned t = 3; t <= 200; t++) {
            u.on = t & 1, u.checks++;
            if (ng_ui_turn(&u, line, sizeof line) > 0)
                lines++, last = t;
            if (t == NG_UI_TURN_LINES)
                EXPECT(strstr(line, "(turn 16) ") && strstr(line, "; from here on a line for every 64th turn only"));
        }
        EXPECT(lines == NG_UI_TURN_LINES - 2 + 3 && last == 192 && strstr(line, "ui_masks: off (turn 192) "));
        EXPECT(ng_ui_turn(&u, line, sizeof line) == 0);
        EXPECT(ng_ui_status(out, sizeof out, &u) > 0 && strstr(out, " too_little=6 unsure=7 disagree=4 turns=200\n") &&
               strstr(out, "\nui_last_check=50 points in B's opaque mask, 12 of them the game's UI mark; r -0.120\n") &&
               strstr(out, "\nui_drops=remade 3, menu 9, rested 255, looked again 1 (layers in use dropped, 255 at most)\n"));
        /* a new game starts over; a line cut to its buffer */
        ng_ui_reset();
        u.on = 1;
        EXPECT(ng_ui_turn(&u, line, 32) == 31 && strlen(line) == 31 && !strncmp(line, "ui_masks: on (turn 1) at check ", 31));
    }

    /* status.txt: the HUD rules the added frames ran by (core/ui.c hud_frames, exact_gaps, exact_drops); the whole UI
     * text with every counter at its widest stays under the 1152 bytes loader/main.c leaves it */
    {
        static struct ng_ui u;
        static char out[2048];
        memset(&u, 0, sizeof u);
        u.magic = NG_UI_MAGIC;
        u.hud = 1;
        u.hud_frames[0] = 900, u.hud_frames[1] = 1, u.hud_frames[2] = 2, u.hud_frames[3] = 3, u.hud_frames[4] = 4;
        u.hud_frames[5] = 5, u.exact_gaps = 6, u.exact_drops = 7;
        int n = ng_ui_status(out, sizeof out, &u);
        EXPECT(n > 0 && strstr(out, "hud_check=minimap (size: hold 0, last look no masks, points panel 0 Large 0 guard 0)\n") &&
               strstr(out, "\nhud_frames=exact masks 900, HUD rules 14 (by the check 5, hud 1 always 3, no layer in use 4, "
                           "10-bit by the minimap's place 2), none (hud 2) 1; masks on but not both there 6, exact masks "
                           "dropped 7 times\n"));
        /* NG's own (dev issue 6): the Large minimap panel is named; "none yet" stays as it is */
        u.hud = 5;
        n = ng_ui_status(out, sizeof out, &u);
        EXPECT(n > 0 && strstr(out, "hud_check=minimap, large minimap (size: "));
        u.hud = 8;
        n = ng_ui_status(out, sizeof out, &u);
        EXPECT(n > 0 && strstr(out, "hud_check=none yet (size: "));
        memset(&u, 0xff, sizeof u);
        u.magic = NG_UI_MAGIC;
        u.last_r = -2147483647 - 1;
        n = ng_ui_status(out, sizeof out, &u);
        EXPECT(n > 0 && n < 1152 && strstr(out, "hud_frames="));
        if (n >= 1152)
            printf("ui status %d bytes\n", n);
    }

    if (fails)
        return 1;
    printf("ok uiscan_test\n");
    return 0;
}
