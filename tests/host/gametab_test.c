/* gametab_test.c - host test of FGNG's rows in the game's Settings menu (loader/gametab.c with the generated
 * games/gta6/gametab_gen.c) against a stand-in game in memory: the pieces go in all or none, the code goes where the
 * padding has room and leaves NG's own two pieces their places, the texts are there before anything can ask for
 * them, the rows start with the settings, nothing is read from them before the game built FGNG's page or right after
 * it built it again, a row changed in the menu reaches the settings and settings.txt (other lines kept), a change of
 * settings.txt reaches the row, and every refusal leaves the game as it was. NG's menu block (the rows past the image's):
 * asked for at the launch, checked all zero, filled and read back, and only then, with the Settings menu closed and the
 * pool large enough, the code's word MENU written, last; every refusal leaves MENU 0 and the image's rows working; a
 * later run takes the block over only as this build would write it. SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   gametab_test <scratch dir>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stddef.h>

#include "../../common/ng_inject.h"
#include "../../common/ng_launch.h"
#include "../../common/ng_switch.h"
#include "../../loader/gametab.h"
#include "../../loader/patch.h"
#include "../../loader/preset.h"
#include "../../common/ng_patch.h"
#include "../../loader/place.h"
#include "../../loader/preset.h"
#include "../../games/gta6/patches_gen.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)
/* ... and what it was about */
#define EXPECTM(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            fails++; \
        } \
    } while (0)

extern const struct ng_game ng_game_gta6;
extern const struct ng_gametab ng_gametab_gta6;
extern const struct ng_patch_def ng_gta6_patch[];
static const struct ng_gametab *const T = &ng_gametab_gta6;
static const struct ng_game *const G = &ng_game_gta6;

#define GAME_BASE 0x800000000ull
#define STUB_BYTES 1916u  /* NG's flip piece and the upscaler's, as big as in the console's dump */
#define APPLY_BYTES 412u
#define TEXT_SITE 0x1f6b340u
#define TAB_SITE 0x51d207eu
#define REG_SITE 0x52bf070u
static uint8_t *mem, *pad_was;
static uint32_t mem_bytes, fail_lo, fail_hi;
static int fail_left; /* writes into [fail_lo, fail_hi) that fail */
static unsigned fail_part; /* not 0: such a write puts its first fail_part bytes in before it fails (else it changes
                            * the first byte) */
static int fail_keep; /* not 0: such a write fails with nothing of it in (before fail_part) */
static int empty_reads; /* a game whose memory is going: a read says done and leaves the buffer as it was */
static unsigned empty_after; /* not 0: the reads come back empty from this many reads on (the game goes mid-poll) */
static unsigned reads, writes; /* every read and every write that was done */
static uint64_t rd_fail_at; /* not 0: a read that takes in this address fails */
static void (*on_write)(uint64_t at); /* not NULL: called after each write into NG's menu block's region */
static void (*on_read)(uint64_t at, size_t n); /* not NULL: called after each read of NG's menu block's region */
static void (*on_game_write)(uint64_t at); /* not NULL: called after each write into the game's memory that went in */
static void (*on_fail)(uint64_t at); /* not NULL: called after each write into [fail_lo, fail_hi) that failed */
static void (*on_game_read)(uint64_t at); /* not NULL: called after each read of the game's memory that was done */
static uint64_t rd_fail_one_at; /* not 0: the next read of exactly rd_fail_one_n bytes at this address fails (once) */
static size_t rd_fail_one_n;

/* NG's menu block, as the launch blob takes it: a region of its own outside the game's image */
#define MB_AT 0x900000000ull
#define MB_BYTES 0x40000u
#define ROWS_BYTES 0x20000u /* the block as asked for without stage 2 of the pause image: the rows' part alone */
static uint8_t blk[MB_BYTES];
static int blk_on;        /* the region exists */
static int blk_lie;       /* once the block was written, its reads come back with a byte changed (a write that did not
                           * stick) */
static int blk_written;
/* the reads and writes of the block and of the word MENU, in order, while `logging` */
struct ev {
    char op;
    uint64_t at;
    uint32_t n;
};
static struct ev evs[256];
static unsigned nev, logging;

static void note(char op, uint64_t at, size_t n)
{
    if (logging && nev < sizeof evs / sizeof evs[0] &&
        ((at >= MB_AT && at < MB_AT + MB_BYTES) || at == GAME_BASE + ng_gametab_gta6.menu_word_at))
        evs[nev++] = (struct ev){ op, at, (uint32_t)n };
}

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    reads++;
    if (empty_after && !--empty_after)
        empty_reads = 1;
    note('r', at, n);
    if (rd_fail_at && at <= rd_fail_at && rd_fail_at < at + n)
        return -1;
    if (rd_fail_one_at && at == rd_fail_one_at && n == rd_fail_one_n) {
        rd_fail_one_at = 0;
        return -1;
    }
    if (blk_on && at >= MB_AT && at - MB_AT + n <= MB_BYTES) {
        if (!empty_reads) {
            memcpy(buf, blk + (at - MB_AT), n);
            if (blk_lie && blk_written)
                ((uint8_t *)buf)[n - 1] ^= 0x40;
        }
        if (on_read)
            on_read(at, n);
        return 0;
    }
    if (at < GAME_BASE || at - GAME_BASE + n > mem_bytes)
        return -1;
    if (!empty_reads)
        memcpy(buf, mem + (at - GAME_BASE), n);
    if (on_game_read)
        on_game_read(at);
    return 0;
}

static int wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    note('w', at, n);
    if (blk_on && at >= MB_AT && at - MB_AT + n <= MB_BYTES) {
        memcpy(blk + (at - MB_AT), buf, n);
        blk_written = 1;
        writes++;
        if (on_write)
            on_write(at);
        return 0;
    }
    if (at < GAME_BASE || at - GAME_BASE + n > mem_bytes)
        return -1;
    const uint32_t off = (uint32_t)(at - GAME_BASE);
    if (fail_left && off < fail_hi && fail_lo < off + n) {
        fail_left--;
        if (fail_keep)
            ;
        else if (fail_part)
            memcpy(mem + off, buf, fail_part < n ? fail_part : n);
        else
            mem[off] ^= 0xff; /* half in */
        if (on_fail)
            on_fail(at);
        return -1;
    }
    memcpy(mem + off, buf, n);
    writes++;
    if (on_game_write)
        on_game_write(at);
    return 0;
}

static const struct ng_patch_io io = { 1, GAME_BASE, rd, wr };
static char dir[512], settings[600];

static const struct ng_gametab_chunk *chunk_at(uint32_t at)
{
    for (unsigned i = 0; i < T->chunks; i++)
        if (T->chunk[i].at == at)
            return &T->chunk[i];
    return NULL;
}

static struct ng_launch *launch_block(void)
{
    return (struct ng_launch *)(mem + G->shared_at + NG_LAUNCH_OFFSET);
}

/* a game word as the game holds it (ng = 0) or as NG writes it (ng = 1), its pointers with the base added */
static void game_bytes(const struct ng_gametab_chunk *c, int ng, uint8_t *out)
{
    memcpy(out, ng ? c->now : c->was, c->bytes);
    for (unsigned k = 0; k < (ng ? c->ptr_count : c->wptr_count); k++) {
        uint64_t v;
        memcpy(&v, out + (ng ? c->ptrs : c->wptrs)[k], 8);
        v += GAME_BASE;
        memcpy(out + (ng ? c->ptrs : c->wptrs)[k], &v, 8);
    }
}

/* the game as it ships, with NG's launch piece in the padding as the launch leaves it before the rows, and NG's launch
 * block as inject.c writes it just before the rows (NG takes its own blocks at this start) */
static uint32_t bend_at; /* not 0: fresh_game gives the game another byte there */

static void fresh_game(void)
{
    memset(mem, 0, mem_bytes);
    memset(blk, 0, sizeof blk);
    blk_on = blk_lie = blk_written = 0;
    const struct ng_launch l = { .magic = NG_LAUNCH_MAGIC, .blocks_want = 6 };
    memcpy(launch_block(), &l, sizeof l);
    for (unsigned i = 0; i < T->chunks; i++)
        if (T->chunk[i].was)
            game_bytes(&T->chunk[i], 0, mem + T->chunk[i].at);
    for (unsigned i = 0; T->image && i < T->image->makers; i++) /* the game's code the pause image only reads */
        memcpy(mem + T->image->maker[i].at, T->image->maker[i].was, T->image->maker[i].bytes);
    for (unsigned i = 0; T->image && i < T->image->quads; i++) /* ... and the scale of its quad */
        memcpy(mem + T->image->quad[i].at, T->image->quad[i].was, T->image->quad[i].bytes);
    if (bend_at) /* a game whose byte there is not as NG read it */
        mem[bend_at] ^= 0x01;
    memset(mem + 0x8f69300, 0x55, 0x4c0); /* the launch piece (0x8f69300..0x8f697c0 in the dump) */
    memcpy(pad_was, mem + G->pad_lo, G->pad_hi - G->pad_lo);
    fail_lo = fail_hi = 0, fail_left = 0;
}

static int as_shipped(void)
{
    for (unsigned i = 0; i < T->chunks; i++) {
        const struct ng_gametab_chunk *c = &T->chunk[i];
        if (c->kind == NG_GT_CODE)
            continue;
        uint8_t was[4096] = { 0 };
        if (c->was)
            game_bytes(c, 0, was);
        if (memcmp(mem + c->at, was, c->bytes))
            return 0;
    }
    return !memcmp(pad_was, mem + G->pad_lo, G->pad_hi - G->pad_lo);
}

static const struct ng_gametab_row *row(const char *name)
{
    for (unsigned i = 0; i < T->rows; i++)
        if (!strcmp(T->row[i].name, name))
            return &T->row[i];
    printf("FAIL: no row %s\n", name);
    fails++;
    return &T->row[0];
}

/* a row's value word: in the game's image, or in NG's menu block */
static uint8_t *word_at(const struct ng_gametab_row *r)
{
    return r->space ? blk + r->word : mem + r->word;
}

static uint32_t word(const char *name)
{
    const struct ng_gametab_row *r = row(name);
    uint32_t w = 0;
    memcpy(&w, word_at(r), r->bytes);
    return w;
}

static void set_word(const char *name, uint32_t w)
{
    const struct ng_gametab_row *r = row(name);
    memcpy(word_at(r), &w, r->bytes);
}

static uint64_t q(uint64_t at)
{
    uint64_t v;
    memcpy(&v, mem + (at >= GAME_BASE ? at - GAME_BASE : at), 8);
    return v;
}

static uint32_t u32(uint32_t at)
{
    uint32_t v;
    memcpy(&v, mem + at, 4);
    return v;
}

/* the game builds FGNG's page n more times (what the register piece counts) */
static void built(uint32_t n)
{
    const uint32_t c = u32(T->calls_at) + n;
    memcpy(mem + T->calls_at, &c, 4);
}

static void put_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* `line` is a whole line of the file (searched by length: past a NUL byte too) */
static int file_has(const char *path, const char *line)
{
    static char text[8192];
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    text[0] = '\n';
    const size_t n = fread(text + 1, 1, sizeof text - 3, f);
    fclose(f);
    text[n + 1] = '\n', text[n + 2] = 0;
    char want[128];
    const size_t k = (size_t)snprintf(want, sizeof want, "\n%s\n", line);
    for (size_t i = 0; i + k <= n + 2; i++)
        if (!memcmp(text + i, want, k))
            return 1;
    return 0;
}

/* the text piece as the game meets it: the object for a key, or 0 when it goes on to the game's own lookup */
/* The rows that show the game's Stepper with FGNG's names (games/gta6/gametab.py BORROW_ROWS): the list each borrows,
 * the text keys of the options it uses (BORROWED_LISTS, as the console's probe read them) and FGNG's names
 * (switches.def). `added`: named rows that showed a number before (the ten past the eight of the console's screen
 * check of 2026-12-09) */
static const struct {
    const char *name;
    uint32_t list;
    unsigned n, added;
    uint32_t key[5];
    const char *opt[5];
} steppers[] = {
    { "generator", 0x2db6307e, 2, 0, { 0x57d214fa, 0x85ed33f1 }, { "MOTION", "FSR3" } },
    { "mode", 0x047a381f, 4, 0, { 0x16d2d2a8, 0x5e35197b, 0xe36aa248, 0x86f0b991 }, { "30 to 60", "40 to 120", "60 to 120", "Unlocked" } },
    { "color", 0x689e28e5, 4, 0, { 0x359d404f, 0x0e9fa605, 0xf6324477, 0xae440ed2 }, { "Off", "Subtle", "Vivid", "Cinema" } },
    { "hud", 0x12ce3fa6, 3, 0, { 0x5b9b9e2d, 0xfd9b955d, 0x4522f370 }, { "By the game's UI mark", "Always", "None" } },
    { "ui_masks", 0x483c77f4, 3, 0, { 0x64c5ae15, 0xf99540c8, 0xe50dd3d4 }, { "Off", "On", "On, UI magenta" } },
    { "scenes", 0x6c49eca4, 3, 0, { 0x5837d4e5, 0x0b86b9ba, 0x7b5d5314 }, { "REAL", "BLEND", "MIXED" } },
    { "hdr", 0x84cbf115, 3, 0, { 0x980ef3b7, 0x7c99412f, 0x54a50bdc }, { "Found by itself", "Always 10-bit", "Always 8-bit" } },
    { "fps_counter", 0x946b57e2, 4, 0, { 0x76e68ebc, 0xe0c4e0f3, 0x359e8bd4, 0x4e1fe4df }, { "Off", "Frame rates", "Also details", "Also a graph" } },
    { "preset", 0x8b460a0e, 5, 1, { 0xb34d0700, 0x6a27e0dd, 0xfb836c24, 0xe0d1b48b, 0xaccee0e7 }, { "None", "Auto", "Quality", "Balanced", "Performance" } },
    { "upscaler", 0x6959b361, 5, 1, { 0x4d9e65d0, 0x57242f20, 0x72934c22, 0x852572c6, 0xd3811004 }, { "Auto", "PSSR as shipped", "PSSR 35 %", "PSSR 50 %", "Game TAA" } },
    { "graphics", 0x9596cb17, 3, 1, { 0xe0f54dd7, 0x86edef8f, 0xdce71386 }, { "Auto", "PS5", "PS5 Pro" } },
    { "render", 0x3726cccf, 5, 1, { 0xca4db2f6, 0xf6b3594b, 0x993e1677, 0x288a1603, 0x0ae812bf }, { "As shipped", "1260p", "1188p", "1116p", "1080p" } },
    { "shadows", 0xb3d8d3f0, 3, 1, { 0x21e7915e, 0x579cfcc8, 0x456b5865 }, { "Auto", "On", "The game's own" } },
    { "weather", 0x03251294, 4, 1, { 0x76464362, 0xf4f62efa, 0xb201e8e5, 0xb5e3d8b2 }, { "As shipped", "Dynamic", "Story fix", "Classic fix" } },
    { "fov", 0xba02916a, 5, 1, { 0xf452850b, 0x1f20daa7, 0x50eebe42, 0xc3c9a40a, 0x928bc18f }, { "The game's own", "110 %", "120 %", "130 %", "140 %" } },
    { "xml_patches", 0x90ae5fa7, 3, 1, { 0xe1c78eb3, 0x14691d22, 0x7e7ab41a }, { "None", "All in the folder", "Also PS Patch System's" } },
    { "vi_ultrawide", 0xf940df08, 3, 1, { 0x3e6cc7fc, 0x2ff6d43d, 0x83263d6d }, { "Off", "21:9", "32:9" } },
    { "vi_dismember", 0x6d126853, 4, 1, { 0x3ee7fd18, 0x2c1d9043, 0xe15bd158, 0x3d5dfbcb }, { "Off", "25 %", "50 %", "100 %" } },
};
#define STEPPERS (sizeof steppers / sizeof steppers[0])

static const struct ng_switch_row *switch_row(const char *name)
{
    for (unsigned i = 0; i < ng_switch_count; i++)
        if (!strcmp(ng_switch_table[i].name, name))
            return &ng_switch_table[i];
    return NULL;
}

static uint64_t text_object(uint32_t key)
{
    for (unsigned i = 0; i < T->texts; i++)
        if (u32(T->keys_at + 4 * i) == key)
            return GAME_BASE + T->objects_at + 16 * i;
    return 0;
}

/* the text of a key of the block's list of the Graphics rows' descriptions, as the block holds it; "" when none */
static const char *block_desc(uint32_t key)
{
    for (unsigned j = 0; j < T->graphics_descs; j++) {
        uint32_t k;
        uint64_t text;
        memcpy(&k, blk + T->menu_gkeys + 4 * j, 4);
        memcpy(&text, blk + T->menu_gobjects + 16 * j + 8, 8);
        if (k == key && text >= MB_AT && text < MB_AT + T->menu_content)
            return (const char *)blk + (text - MB_AT);
    }
    return "";
}

static uint32_t joaat(const char *s)
{
    uint32_t h = 0;
    for (; *s; s++) {
        h += (uint8_t)*s;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

/* where the probe puts NG's two pieces in the padding as it is now */
static void probe_places(uint32_t *stub, uint32_t *apply)
{
    const uint32_t n = G->pad_hi - G->pad_lo;
    uint8_t *pad = malloc(n);
    memcpy(pad, mem + G->pad_lo, n);
    ng_patch_mark_pad(G, pad, STUB_BYTES);
    *stub = ng_place(G, pad, STUB_BYTES);
    *apply = 0;
    if (*stub) {
        memset(pad + (*stub - G->pad_lo), 0xcc, STUB_BYTES);
        *apply = ng_place(G, pad, APPLY_BYTES);
    }
    free(pad);
}

static int image_hooked(void);
static int quad_hooked(void);

/* every piece in, for code at `at` and the given page; the tab hook only with `tab` */
static void check_pieces(uint32_t at, uint32_t page, int tab)
{
    const int64_t moved = (int64_t)at - T->code_origin;
    for (unsigned i = 0; i < T->chunks; i++) {
        const struct ng_gametab_chunk *c = &T->chunk[i];
        if (c->kind == NG_GT_VALUES || c->kind == NG_GT_GAME)
            continue; /* the game's own words: game_words() */
        static uint8_t want[4096];
        memcpy(want, c->now, c->bytes);
        for (unsigned k = 0; k < c->ptr_count; k++) {
            uint64_t v;
            memcpy(&v, want + c->ptrs[k], 8);
            v += GAME_BASE;
            memcpy(want + c->ptrs[k], &v, 8);
        }
        for (unsigned k = 0; k < c->cptr_count; k++) {
            uint64_t v;
            memcpy(&v, want + c->cptrs[k], 8);
            v += GAME_BASE + (uint64_t)moved;
            memcpy(want + c->cptrs[k], &v, 8);
            EXPECT(v >= GAME_BASE + at && v < GAME_BASE + at + T->code_bytes); /* into the code where it is */
        }
        for (unsigned p = 0; p < T->pages; p++)
            if (c->kind == NG_GT_DATA && T->page_at[p] >= c->at && T->page_at[p] < c->at + c->bytes)
                memcpy(want + (T->page_at[p] - c->at), &page, 4);
        if (c->kind == NG_GT_CODE) {
            EXPECT(c->rel_count > 0);
            for (unsigned k = 0; k < c->rel_count; k++) {
                int32_t v; /* each rel32 still reaches the same place outside the code */
                memcpy(&v, want + c->rels[k], 4);
                const int64_t to = (int64_t)c->at + c->rels[k] + 4 + v;
                int32_t got;
                memcpy(&got, mem + at + c->rels[k], 4);
                EXPECT((int64_t)at + c->rels[k] + 4 + got == to);
                memcpy(want + c->rels[k], &got, 4);
            }
            EXPECT(!memcmp(mem + at, want, c->bytes));
            continue;
        }
        if (c->kind == NG_GT_HOOK) {
            if (c->route == NG_GT_IMAGE || c->route == NG_GT_QUAD) { /* the game's texture lookup and quad maker: NG's
                                                                       * jumps with the pause image (pause_image = 2, every
                                                                       * release start), else the game's (pause_image()) */
                EXPECT(ng_gametab_image_in() ? (c->route == NG_GT_IMAGE ? image_hooked() : quad_hooked())
                                             : !memcmp(mem + c->at, c->was, c->bytes));
                continue;
            }
            if (c->route == NG_GT_OWN_TAB && !tab) {
                EXPECT(!memcmp(mem + c->at, c->was, c->bytes)); /* the tab site stays the game's */
                continue;
            }
            int32_t rel, got;
            memcpy(&rel, c->now + 1, 4);
            memcpy(&got, mem + c->at + 1, 4);
            EXPECT((int64_t)got == rel + moved);
            const uint32_t to = c->at + 5 + (uint32_t)got;
            EXPECT(to >= at && to < at + T->code_bytes);
            memcpy(want + 1, &got, 4);
        }
        /* the pause image's words its hooks are written with (pause_image()): IMG_MODE 3 with the quad maker's hook
         * (IMG_SCALE 2.0) or 2 without, 0 without the image */
        const uint32_t mode_at = T->image->words_at + 8, scale_at = T->image->words_at + 32;
        const uint32_t mode = !ng_gametab_image_in() ? 0 : quad_hooked() ? 3 : 2;
        const float scale = mode == 3 ? 2.0f : 0.0f;
        if (mode_at >= c->at && mode_at + 4 <= c->at + c->bytes)
            memcpy(want + (mode_at - c->at), &mode, 4);
        if (scale_at >= c->at && scale_at + 4 <= c->at + c->bytes)
            memcpy(want + (scale_at - c->at), &scale, 4);
        EXPECT(!memcmp(mem + c->at, want, c->bytes));
    }
}

/* every game word NG changes for the second tab on `route` holds NG's bytes (ng = 1) or the game's (ng = 0) */
static int game_words(int route, int ng)
{
    int n = 0, ok = 1;
    for (unsigned i = 0; i < T->chunks; i++) {
        const struct ng_gametab_chunk *c = &T->chunk[i];
        if (c->kind != NG_GT_GAME || c->route != route)
            continue;
        n++;
        uint8_t want[16];
        if (!c->was || c->bytes > sizeof want)
            return 0;
        game_bytes(c, ng, want);
        ok &= !memcmp(mem + c->at, want, c->bytes);
    }
    return n > 0 && ok;
}

/* every page word holds `page` */
static int pages_are(uint32_t page)
{
    for (unsigned p = 0; p < T->pages; p++)
        if (u32(T->page_at[p]) != page)
            return 0;
    return 1;
}

/* the code's words for the second tab: GTAB, builds of the Graphics page, the page built last, second tabs added */
static uint32_t gword(unsigned i)
{
    return u32(T->gwords_at + 4 * i);
}

static void set_gword(unsigned i, uint32_t v)
{
    memcpy(mem + T->gwords_at + 4 * i, &v, 4);
}

/* the game's row pool, as the game makes it: {+0 storage, +8 row size, +0xC rows, +0x10 in use, ..., +0x28 mark} */
#define POOL_AT 0xe7c8800u
static void pool(uint32_t rows, uint32_t used, uint32_t size, uint32_t mark)
{
    const uint64_t at = GAME_BASE + POOL_AT;
    memset(mem + POOL_AT, 0, 0x30);
    memcpy(mem + T->pool_at, &at, 8);
    memcpy(mem + POOL_AT + 0x08, &size, 4);
    memcpy(mem + POOL_AT + 0x0C, &rows, 4);
    memcpy(mem + POOL_AT + 0x10, &used, 4);
    memcpy(mem + POOL_AT + 0x28, &mark, 4);
}

static void no_pool(void)
{
    memset(mem + T->pool_at, 0, 8);
    memset(mem + POOL_AT, 0, 0x30);
}

/* the code's word MENU */
static uint64_t menu_word(void)
{
    return q(GAME_BASE + T->menu_word_at);
}

/* the launch blob at the game's first register call (core/regstub.c menu()): with the block asked for, the system's
 * answer rc (0: the block at `at`) */
static void blob_takes(int32_t rc, uint64_t at)
{
    struct ng_launch *l = launch_block();
    if (!l->menu_bytes)
        return;
    if (!rc) {
        l->menu_at = at;
        blk_on = at == MB_AT;
    }
    l->menu_rc = rc;
    l->menu_taken = 1;
}

/* the block taken, filled and published with a pool of 80 rows, the Settings menu closed; then no pool again */
static void menu_live(void)
{
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    /* the settings card's word for the Settings menu (loader/inject.c webqr_menu): its rows in use = open */
    EXPECT(ng_gametab_menu_open() == 0);
    pool(80, 56, 0x90, 0x1ffff);
    EXPECT(ng_gametab_menu_open() == 1);
    pool(80, 56, 0x80, 0x1ffff); /* not the game's pool as NG knows it: not known */
    EXPECT(ng_gametab_menu_open() == -1);
    pool(80, 56, 0x90, 0x12345);
    EXPECT(ng_gametab_menu_open() == -1);
    no_pool();
    EXPECT(ng_gametab_menu_open() == -1);
    EXPECT(menu_word() == MB_AT);
}

static void happy_path(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    cfg.enabled = 1, cfg.sharpen = 40, cfg.fov = 120, cfg.generator = 1, cfg.queue = 3;
    put_file(settings, "# my settings\nenabled=1\nsharpen=40\nfov=120\nsomething_new=7\ngenerator=1\nqueue=3");
    fresh_game();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    uint32_t stub0, apply0;
    probe_places(&stub0, &apply0);
    EXPECT(stub0 && apply0);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());
    const uint32_t at = ng_gametab_code_at();
    EXPECT(at >= G->pad_lo && at + T->code_bytes <= G->pad_hi && at % NG_PLACE_ALIGN == 0);
    check_pieces(at, T->page_own, 1);
    /* the probe still finds its two places, the same as without the rows */
    uint32_t stub1, apply1;
    probe_places(&stub1, &apply1);
    EXPECT(stub1 == stub0 && apply1 == apply0);
    EXPECT(at + T->code_bytes <= stub0 || at >= stub0 + STUB_BYTES);
    EXPECT(at + T->code_bytes <= apply0 || at >= apply0 + APPLY_BYTES);
    /* the menu block asked for in the launch block (all of it: the pause image, pause_image = 2 by default and at every
     * release start, has its part after the rows'); taken by the blob, filled and published */
    EXPECT(launch_block()->menu_bytes == T->menu_bytes && T->menu_bytes > ROWS_BYTES && menu_word() == 0);
    menu_live();

    /* the texts are in before anything can ask: tabs, sections, every image row's title and description, as NG's
     * objects */
    const uint64_t tab = text_object(joaat("ng_tab")), sec = text_object(joaat("ng_sec_fg"));
    EXPECT(tab && sec && text_object(joaat("ng_sharpen")) && text_object(joaat("ng_sharpen_desc")) && !text_object(0x12345678));
    EXPECT(tab && !strcmp((const char *)mem + (q(tab + 8) - GAME_BASE), "FGNG Settings"));
    EXPECT(sec && !strcmp((const char *)mem + (q(sec + 8) - GAME_BASE), "Frame Generation"));
    EXPECT(!text_object(joaat("ng_fov")) && !text_object(T->menu_key0)); /* the block's rows: their texts are in the block */
    const uint64_t tab2 = text_object(joaat("ng_tab_graphics")); /* the second tab's title, there before it is turned on */
    EXPECT(tab2 && !strcmp((const char *)mem + (q(tab2 + 8) - GAME_BASE), "FGNG Graphics"));
    unsigned options = 0; /* a row on a borrowed list has a text for each option, under the list's own keys */
    for (unsigned i = 0; i < T->rows; i++)
        options += T->row[i].list ? (unsigned)(T->row[i].max - T->row[i].min + 1) : 0;
    EXPECT(T->list_texts == options && T->texts == 2 + T->sections + 2 * T->rows_base + options + T->graphics_texts);
    /* every named row shows the game's Stepper (the menu block's too): on the list it borrows, its range 0 to its
     * options less 1, as many options as the switch has values (each value of a value-mapped row), and each option's
     * text under the list's key in the image's key list, there before anything can ask (the block's rows' too, whatever
     * the block does). Every other row with a list is one of them; the true numbers have none */
    {
        unsigned listed = 0, added = 0, in_block = 0;
        for (unsigned i = 0; i < T->rows; i++)
            listed += T->row[i].list != 0;
        for (unsigned k = 0; k < STEPPERS; k++) {
            const struct ng_gametab_row *r = row(steppers[k].name);
            const struct ng_switch_row *sw = switch_row(steppers[k].name);
            const unsigned n = steppers[k].n;
            EXPECT(r && sw && r->list == steppers[k].list && r->min == 0 && r->max == (int32_t)n - 1 && r->bytes == 4);
            if (!r || !sw)
                continue;
            if (r->values)
                for (unsigned v = 0; v < n; v++)
                    EXPECT(r->values[v] >= sw->min && r->values[v] <= sw->max);
            else
                EXPECT(sw->min == 0 && sw->max == (int32_t)n - 1);
            for (unsigned o = 0; o < n; o++) {
                const uint64_t t = text_object(steppers[k].key[o]);
                EXPECT(t && !strcmp((const char *)mem + (q(t + 8) - GAME_BASE), steppers[k].opt[o]));
            }
            added += steppers[k].added;
            in_block += r->space;
        }
        EXPECT(listed == STEPPERS && STEPPERS == 18 && added == 10 && in_block == 6 && options == 66);
        EXPECT(!row("sharpen")->list && !row("queue")->list && row("queue")->min == 1 && row("queue")->max == 4);
    }
    /* the second tab's row titles (games/gta6/graphics_titles.py): the game's PS5 text data has none for them */
    const uint64_t g0 = text_object(0x6896DE76), g75 = text_object(0xFB0E70C2);
    EXPECT(T->graphics_texts == 70 && g0 && g75);
    /* the one option name of the Graphics page's level list NG gives: option 3, the game's key mo_gfx_ultra */
    const uint64_t ultra = text_object(0x50A5E9C8);
    EXPECT(ultra && joaat("mo_gfx_ultra") == 0x50A5E9C8 && !strcmp((const char *)mem + (q(ultra + 8) - GAME_BASE), "Ultra"));
    EXPECT(g0 && !strcmp((const char *)mem + (q(g0 + 8) - GAME_BASE), "Ambient Lighting Quality"));
    EXPECT(g75 && !strcmp((const char *)mem + (q(g75 + 8) - GAME_BASE), "V-Sync"));
    EXPECT(!text_object(0) && !text_object(0x0651DD7E)); /* key 0 and a description key: the game's */
    for (unsigned i = 1; i < T->texts; i++) /* one list, lowest key first: the text piece bisects it */
        EXPECT(u32(T->keys_at + 4 * (i - 1)) < u32(T->keys_at + 4 * i));
    for (unsigned i = 0; i < T->texts; i++) { /* each object's table: 8 entries, all NG's code */
        const uint64_t vt = q(GAME_BASE + T->objects_at + 16 * i);
        for (int s = 0; s < 8; s++)
            EXPECT(q(vt + 8 * s) >= GAME_BASE + at && q(vt + 8 * s) < GAME_BASE + at + T->code_bytes);
    }

    /* each image row block points at its value word (the block's: in the block); the rows start with the settings */
    for (unsigned i = 0; i < T->rows_base; i++) {
        int found = 0;
        for (unsigned c = 0; c < T->chunks; c++)
            for (uint32_t b = T->chunk[c].at; T->chunk[c].kind == NG_GT_DATA && b + 0x68 <= T->chunk[c].at + T->chunk[c].bytes; b += 8)
                found += q(b) == GAME_BASE + b + 0x18 && q(b + 0x10) == GAME_BASE + T->row[i].word;
        EXPECT(found == 1);
    }
    EXPECT(word("enabled") == 1 && word("sharpen") == 40 && word("generator") == 1 && word("queue") == 3);
    EXPECT(word("fov") == 2); /* 0, 110, 120, ... : row value 2 */
    EXPECT(word("color") == 0 && word("no_blur") == 1);

    /* nothing is read from the rows before the game built FGNG's page: the game writing them changes nothing */
    set_word("enabled", 0);
    set_word("sharpen", 0);
    set_word("queue", 0);
    ng_gametab_poll();
    EXPECT(word("enabled") == 1 && word("sharpen") == 40 && word("queue") == 3);
    set_word("enabled", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.enabled == 1 && word("enabled") == 1);
    EXPECT(file_has(settings, "enabled=1") && file_has(settings, "sharpen=40") && !file_has(settings, "queue=1"));
    /* the page is built: the look right after it still only writes the settings in */
    built(1);
    set_word("sharpen", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 40 && word("sharpen") == 40);

    /* a row changed in the menu: taken on the second tick that reads it, into the settings and settings.txt, every
     * other line kept */
    set_word("sharpen", 68);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 40 && word("sharpen") == 68 && file_has(settings, "sharpen=40"));
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 68);
    EXPECT(file_has(settings, "sharpen=68") && file_has(settings, "# my settings") && file_has(settings, "something_new=7") &&
           file_has(settings, "fov=120") && !file_has(settings, "sharpen=40"));
    /* the rows alone (main's wait_closed, after a start whose core did not run): a row changed in the menu is taken
     * on the second look as by the tick, and a setting changed in settings.txt goes into its row */
    set_word("sharpen", 70);
    EXPECT(ng_gametab_rows_tick(&cfg) == 0 && cfg.sharpen == 68 && !file_has(settings, "sharpen=70"));
    EXPECT(ng_gametab_rows_tick(&cfg) == 1 && cfg.sharpen == 70 && file_has(settings, "sharpen=70"));
    set_word("sharpen", 68);
    EXPECT(ng_gametab_rows_tick(&cfg) == 0 && ng_gametab_rows_tick(&cfg) == 1 && cfg.sharpen == 68 &&
           file_has(settings, "sharpen=68"));
    cfg.sharpen = 69;
    EXPECT(ng_gametab_rows_tick(&cfg) == 0 && word("sharpen") == 69);
    cfg.sharpen = 68;
    EXPECT(ng_gametab_rows_tick(&cfg) == 0 && word("sharpen") == 68 && file_has(settings, "sharpen=68"));
    set_word("fov", 4); /* two rows at once are still the player's */
    set_word("enabled", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.fov == 120 && cfg.enabled == 1);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.fov == 140 && cfg.enabled == 0);
    EXPECT(file_has(settings, "fov=140") && file_has(settings, "enabled=0") && file_has(settings, "queue=3"));
    set_word("color", 2); /* not in the file yet: added */
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.color == 0 && !file_has(settings, "color=2"));
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.color == 2 && file_has(settings, "color=2"));
    /* a value the row's widget cannot give is not the player's: nothing is taken, nothing written into the game */
    const uint32_t sharpen_was = word("sharpen");
    set_word("sharpen", 250);
    set_word("color", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == (int32_t)sharpen_was && cfg.color == 2 && word("sharpen") == 250);
    EXPECT(file_has(settings, "color=2"));
    set_word("sharpen", sharpen_was);
    set_word("color", 2);
    /* a game that is closing reads as zeros (queue's row starts at 1): settings.txt keeps the player's values */
    {
        uint32_t keep[64];
        EXPECT(T->rows <= 64);
        for (unsigned i = 0; i < T->rows; i++) {
            keep[i] = word(T->row[i].name);
            set_word(T->row[i].name, 0);
        }
        EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.queue == 3 && cfg.fov == 140 && file_has(settings, "queue=3") &&
               file_has(settings, "fov=140") && !file_has(settings, "queue=1"));
        for (unsigned i = 0; i < T->rows; i++)
            set_word(T->row[i].name, keep[i]);
    }
    /* nothing changed: nothing written */
    EXPECT(ng_gametab_tick(&cfg) == 0);
    /* settings.txt changed from outside (main's tick read it into cfg): the row follows */
    cfg.scenes = 2, cfg.weather = 1, cfg.fov = 110;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("scenes") == 2 && word("weather") == 1 && word("fov") == 1);
    EXPECT(cfg.scenes == 2 && cfg.fov == 110);
    cfg.fov = 115; /* not a value the row has: the row shows 0 and the setting is left alone */
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("fov") == 0 && cfg.fov == 115);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.fov == 115);
    cfg.fov = 110;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("fov") == 1);
    /* the same for a value-mapped row whose other values do something: the Stepper shows option 0's name and the
     * setting stays until the player steps the row; the description says so (switches.def). Launch Render Size 32 (a
     * real size, 32/60 of 4K) shows "As shipped". Generator's row is value-mapped too, its option 0 MOTION */
    cfg.render = 32, cfg.generator = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("render") == 0 && word("generator") == 0 && cfg.render == 32);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.render == 32 && !file_has(settings, "render=0"));
    {
        const uint64_t t0 = text_object(0xca4db2f6), g0 = text_object(0x57d214fa); /* option 0 of each list */
        EXPECT(row("render")->values && row("render")->values[0] == 0 && row("generator")->values &&
               row("generator")->values[0] == 0);
        EXPECT(t0 && !strcmp((const char *)mem + (q(t0 + 8) - GAME_BASE), "As shipped"));
        EXPECT(g0 && !strcmp((const char *)mem + (q(g0 + 8) - GAME_BASE), "MOTION"));
    }
    cfg.render = 0, cfg.generator = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("render") == 0 && word("generator") == 1);

    /* the page built again (another tab and back): what the game wrote then is not the player's */
    built(1);
    set_word("color", 0);
    set_word("queue", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.color == 2 && cfg.queue == 3 && word("color") == 2 && word("queue") == 3);
    EXPECT(file_has(settings, "color=2") && file_has(settings, "queue=3"));

    char status[2048], want[200];
    ng_gametab_status(status, sizeof status);
    snprintf(want, sizeof want, "game_menu=added: %u rows in its own tab \"FGNG Settings\" of the game's Settings menu (%u in "
             "the game's memory, %u in NG's menu block)", T->rows, T->rows_base, T->rows - T->rows_base);
    EXPECT(strstr(status, want) && strstr(status, "page built 2 times") && strstr(status, "6 from the menu"));
    snprintf(want, sizeof want, "game_menu_block=live at %#llx: its rows show from the next opening of the Settings menu; "
             "%u of its %#x bytes filled, %u rows on", MB_AT, T->menu_content, T->menu_bytes, T->rows - T->rows_base);
    EXPECT(strstr(status, want));
    snprintf(want, sizeof want, "; %u descriptions of FGNG Graphics' rows on\n", T->graphics_descs);
    EXPECT(T->graphics_descs == 55 && strstr(status, want));
    EXPECT(strstr(status, "game_menu_refused=2 looks the game did not answer as a live one") &&
           strstr(status, " 0 ticks with more than 2 rows") && strstr(status, " 0 menu changes lost"));
    EXPECT(options ? strstr(status, "game_menu_lists=") && !strstr(status, "game_menu_lists=none")
                   : strstr(status, "game_menu_lists=none: named rows show a number") != NULL);
    /* the block is live: every Stepper row is on, by name and list id (the console's screen check reads this line) */
    EXPECT(strstr(status, "game_menu_lists=18 rows show the game's Stepper with FGNG's names: preset 0x8b460a0e, mode 0x47a381f, "
                          "generator 0x2db6307e, ") && strstr(status, ", render 0x3726cccf, fps_counter 0x946b57e2, shadows 0xb3d8d3f0, ") && strstr(status, ", vi_dismember 0x6d126853\n") &&
           !strstr(status, "more in NG's menu block, not on"));

    /* the loader sent again while the game runs: it takes the rows over where they are, writes nothing new; the
     * block's rows too (MENU is the launch block's block and holds what this build writes, the values aside) */
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(ng_gametab_added() && ng_gametab_code_at() == at && writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_block=live at 0x900000000: taken over from an earlier run of the loader"));
    cfg.fov = 140; /* a block row still follows settings.txt */
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("fov") == 4);
    cfg.sharpen = 10;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("sharpen") == 10);
    set_word("sharpen", 12); /* and a menu change after it still reaches settings.txt */
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 10);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 12 && file_has(settings, "sharpen=12") && file_has(settings, "# my settings"));

    /* a value seen on one tick only is not taken, and a row that goes back to its value starts over */
    set_word("sharpen", 30);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12);
    set_word("sharpen", 12);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12 && word("sharpen") == 12);
    set_word("sharpen", 30);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12);
    set_word("sharpen", 31); /* a different value on the next tick: still not settled */
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12);
    set_word("sharpen", 12);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12 && file_has(settings, "sharpen=12"));

    /* 3 rows changed at once (each a value its widget can give) are not the player: the whole tick is left. Going
     * back before the next tick is 3 rows at once again; nothing is taken, nothing written into the game */
    set_word("sharpen", 50);
    set_word("color", 1);
    set_word("scenes", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    EXPECT(cfg.sharpen == 12 && cfg.color == 2 && cfg.scenes == 2 && word("sharpen") == 50 && word("color") == 1);
    EXPECT(file_has(settings, "sharpen=12") && file_has(settings, "color=2"));
    set_word("sharpen", 12);
    set_word("color", 2);
    set_word("scenes", 2);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0);
    EXPECT(cfg.sharpen == 12 && cfg.color == 2 && cfg.scenes == 2 && file_has(settings, "sharpen=12"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "=0 looks the game did not answer") && strstr(status, " 2 ticks with more than 2 rows"));

    /* the page's counter drops to 0, or below the last look (the game's memory went): nothing is written into the rows */
    const uint32_t calls_was = u32(T->calls_at);
    EXPECT(calls_was >= 2);
    for (int k = 0; k < 2; k++) {
        const uint32_t calls = k ? calls_was - 1 : 0;
        memcpy(mem + T->calls_at, &calls, 4);
        set_word("queue", 0);
        set_word("sharpen", 77);
        ng_gametab_poll();
        EXPECT(word("queue") == 0 && word("sharpen") == 77);
        EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0);
        EXPECT(word("queue") == 0 && word("sharpen") == 77 && cfg.queue == 3 && cfg.sharpen == 12);
        EXPECT(file_has(settings, "queue=3") && file_has(settings, "sharpen=12"));
    }
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "=6 looks the game did not answer") && strstr(status, " 2 ticks with more than 2 rows") &&
           strstr(status, "page built 2 times"));
    /* the counter back where it was: the rows are as before, and nothing was the player's */
    memcpy(mem + T->calls_at, &calls_was, 4);
    set_word("queue", 3);
    set_word("sharpen", 12);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12 && cfg.queue == 3);
}

/* Write Report turned Off and On in the menu (loader/gametab.h ng_gametab_turned_on): seen also when the On comes
 * before the Off could reach the settings, by the ticks and by the looks between them, while settings.txt is written
 * only on a value read twice. A row NG wrote from settings.txt, a page built again and a hook that does not answer are
 * not the player's turn */
static void menu_turns(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    put_file(settings, "report=1\n");
    fresh_game();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());
    menu_live();
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("report") == 1 && cfg.report == 1);
    EXPECT(ng_gametab_turned_on("report") == 0); /* asked once: watched from now on */
    /* Off on one tick, On again before the next: the setting never follows (settings.txt keeps report=1), the turn is
     * seen once */
    set_word("report", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.report == 1);
    set_word("report", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.report == 1 && file_has(settings, "report=1"));
    EXPECT(ng_gametab_turned_on("report") == 1 && ng_gametab_turned_on("report") == 0);
    /* Off and On between two ticks: only the looks between them see it */
    set_word("report", 0);
    ng_gametab_watch();
    set_word("report", 1);
    ng_gametab_watch();
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.report == 1 && ng_gametab_turned_on("report") == 1);
    /* Off long enough to reach the settings, then On: one turn, when the menu shows the On */
    set_word("report", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1 && cfg.report == 0 && file_has(settings, "report=0"));
    EXPECT(ng_gametab_turned_on("report") == 0);
    set_word("report", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_turned_on("report") == 1);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.report == 1 && ng_gametab_turned_on("report") == 0);
    /* Off and On by settings.txt (the row written by NG): not the player's turn */
    cfg.report = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("report") == 0 && ng_gametab_tick(&cfg) == 0);
    cfg.report = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("report") == 1 && ng_gametab_tick(&cfg) == 0);
    EXPECT(ng_gametab_turned_on("report") == 0);
    /* the page built again since the tick: the looks between ticks read nothing (its rows are the settings) */
    built(1);
    set_word("report", 0);
    reads = 0;
    ng_gametab_watch();
    EXPECT(reads == 1);
    set_word("report", 1);
    ng_gametab_watch();
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_turned_on("report") == 0);
    /* FGNG's hook not answering at a look between ticks: that look counts for nothing */
    const uint8_t site_was = mem[TEXT_SITE];
    mem[TEXT_SITE] = 0;
    set_word("report", 0);
    ng_gametab_watch();
    mem[TEXT_SITE] = site_was;
    set_word("report", 1);
    ng_gametab_watch();
    EXPECT(ng_gametab_turned_on("report") == 0);
    /* a row not in the tab, or not ON/OFF */
    EXPECT(ng_gametab_turned_on("no_such_row") == 0 && ng_gametab_turned_on("sharpen") == 0);
    char status[2048];
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; 3 turned Off and On (Write Report), ") != NULL);
    /* no settings.txt while the loader runs (deleted to start over): the file a menu change makes begins with the
     * version line, so the next start reads it as this version's and the player's Write Report Off stays (without the
     * line it took report=0 for one of 1.0.0-beta1's file and put it behind a #) */
    {
        remove(settings);
        struct ng_cfg read;
        set_word("report", 0);
        EXPECT(ng_gametab_tick(&cfg) == 0);
        EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.report == 0);
        EXPECT(file_has(settings, "report=0") && file_has(settings, "# NG settings file version 5. A line behind # follows "
                                                                    "NG's default, also a later one. Keep this line."));
        EXPECT(ng_settings_migrate(settings) == 0 && file_has(settings, "report=0") &&
               ng_settings_load(settings, &read, NG_MODEL_PRO) == 0 && read.report == 0);
    }
    /* a settings.txt that is there and cannot be opened (no read right; root opens it all the same): a menu change
     * never replaces it with the changed lines alone */
    if (geteuid() != 0) {
        put_file(settings, "sharpen=7\n");
        EXPECT(chmod(settings, 0) == 0);
        set_word("report", 1);
        EXPECT(ng_gametab_tick(&cfg) == 0);
        EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.report == 1);
        ng_gametab_status(status, sizeof status);
        EXPECT(chmod(settings, 0644) == 0 && file_has(settings, "sharpen=7") && !file_has(settings, "report=1") &&
               strstr(status, "settings.txt could NOT be written") != NULL);
    }
}

/* the menu and settings.txt kept in step when it goes less plainly: a game whose memory goes before the page was
 * ever built, a refused look that ends the tick, changes on neighbouring ticks, 3 rows that keep their new values,
 * and the page built again over a change that waits for its second read */
static void menu_sync(void)
{
    struct ng_cfg cfg;
    char status[1024];
    ng_cfg_defaults(&cfg);
    cfg.sharpen = 12, cfg.color = 2, cfg.scenes = 2, cfg.queue = 3;
    put_file(settings, "sharpen=12\ncolor=2\nscenes=2\nqueue=3\n");
    fresh_game();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());

    /* the page never built (both counters 0) and every read comes back empty: the zeros are not taken as rows that
     * differ, and nothing is written into the game, by the poll or by the tick */
    set_word("sharpen", 7);
    empty_reads = 1;
    writes = 0;
    EXPECT(ng_gametab_poll() == NG_GT_POLL_REFUSED);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    empty_reads = 0;
    EXPECT(writes == 0 && word("sharpen") == 7);
    /* ... or FGNG's hook no longer jumps to its code: nothing written either */
    const uint8_t site_was = mem[TEXT_SITE];
    mem[TEXT_SITE] = 0;
    EXPECT(ng_gametab_poll() == NG_GT_POLL_REFUSED && writes == 0 && word("sharpen") == 7);
    mem[TEXT_SITE] = site_was;
    /* ... or the game goes after the poll's first look at the hook: the rows read empty, and so does the hook after
     * them: nothing written */
    empty_after = 5; /* the counter, the launch block (the menu block not taken yet), the tab counter and the hook read
                      * as they are */
    EXPECT(ng_gametab_poll() == NG_GT_POLL_REFUSED && writes == 0 && word("sharpen") == 7);
    empty_reads = 0, empty_after = 0;
    /* the game answers: the rows get the settings */
    EXPECT(ng_gametab_poll() == NG_GT_POLL_SETTINGS && word("sharpen") == 12 && writes == 1);
    EXPECT(ng_gametab_poll() == NG_GT_POLL_SETTINGS && writes == 1); /* not built yet: still nothing taken */

    /* the page built; the look right after it gives the rows the settings */
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_poll() == NG_GT_POLL_BUILT);

    /* the counter drops: the tick ends at the poll's one read, nothing more is read from the game */
    const uint32_t calls_was = u32(T->calls_at), calls_none = 0;
    memcpy(mem + T->calls_at, &calls_none, 4);
    reads = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && reads == 1);
    memcpy(mem + T->calls_at, &calls_was, 4);
    /* FGNG's hook gone while the page's counter stays: a changed row is not taken, nothing is written */
    mem[TEXT_SITE] = 0;
    set_word("sharpen", 55);
    writes = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0);
    EXPECT(cfg.sharpen == 12 && writes == 0 && file_has(settings, "sharpen=12"));
    mem[TEXT_SITE] = site_was;
    set_word("sharpen", 12);

    /* two rows changed on one tick, a third before the next: each is taken on its second read, nothing is refused,
     * and a change of settings.txt after it still reaches its row */
    set_word("sharpen", 55);
    set_word("color", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 12 && cfg.color == 2);
    set_word("scenes", 1);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 55 && cfg.color == 1 && cfg.scenes == 2);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.scenes == 1);
    EXPECT(file_has(settings, "sharpen=55") && file_has(settings, "color=1") && file_has(settings, "scenes=1"));
    cfg.queue = 2;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("queue") == 2 && cfg.queue == 2);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.queue == 2 && word("queue") == 2);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, " 0 ticks with more than 2 rows") && strstr(status, "3 from the menu, 1 from settings.txt"));

    /* 3 rows changed at once that keep their new values: the tick is left, the next reads count from it, and they are
     * taken two ticks later (nothing stays refused) */
    set_word("sharpen", 20);
    set_word("color", 0);
    set_word("scenes", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 55 && cfg.color == 1);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 20 && cfg.color == 0 && cfg.scenes == 0);
    EXPECT(file_has(settings, "sharpen=20") && file_has(settings, "color=0") && file_has(settings, "scenes=0"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, " 1 ticks with more than 2 rows"));

    /* the page built again while a change waits for its second read, and the build left the player's value in the
     * row: the rebuild's read is that second read, the change is taken (before, the settings went back in and it was
     * lost: the row jumped back under the player's hand) */
    set_word("sharpen", 33);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 20);
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 33 && word("sharpen") == 33 && file_has(settings, "sharpen=33"));
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 33 && word("sharpen") == 33);
    /* ... the same with the poll alone (the loader's other loops): settings.txt has it, the next tick's cfg follows */
    set_word("sharpen", 44);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 33);
    built(1);
    EXPECT(ng_gametab_poll() == NG_GT_POLL_SETTINGS && word("sharpen") == 44 && file_has(settings, "sharpen=44"));
    cfg.sharpen = 44; /* main's tick reads settings.txt */
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 44 && word("sharpen") == 44);
    /* ... and a build that wrote its own value into the row: the build wins (the settings go back in), the change is
     * counted as lost, and the same value set again starts over at its first read */
    set_word("sharpen", 50);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 44);
    built(1);
    set_word("sharpen", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 44 && word("sharpen") == 44 && file_has(settings, "sharpen=44"));
    set_word("sharpen", 50);
    EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.sharpen == 44);
    EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 50 && file_has(settings, "sharpen=50"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, " 1 menu changes lost to a page rebuild") && strstr(status, "page built 4 times"));
    EXPECT(strstr(status, "game_menu_refused=8 looks the game did not answer"));

    /* a NUL byte in settings.txt (an editor that pads with them): the loader parses past it, and a change from the menu
     * keeps every line after it (before, the file was cut at the NUL) */
    {
        static const char with_nul[] = "sharpen=50\ncolor=0\n\0\0\nscenes=0\nqueue=2\nxml_patches=1\n";
        FILE *f = fopen(settings, "wb");
        if (f) {
            fwrite(with_nul, 1, sizeof with_nul - 1, f);
            fclose(f);
        }
        set_word("sharpen", 60);
        EXPECT(ng_gametab_tick(&cfg) == 0);
        EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 60);
        EXPECT(file_has(settings, "sharpen=60") && file_has(settings, "queue=2") && file_has(settings, "xml_patches=1"));
    }
    /* a settings.txt of 8191 bytes is whole (a read of 8192 may be cut): a change from the menu is written into it as
     * into any shorter one, and as loader/preset.c writes it */
    {
        static char full[8192];
        const int k = snprintf(full, sizeof full, "sharpen=60\n#");
        memset(full + k, 'x', sizeof full - 2 - (size_t)k);
        full[sizeof full - 2] = '\n', full[sizeof full - 1] = 0;
        put_file(settings, full);
        struct stat st;
        EXPECT(stat(settings, &st) == 0 && st.st_size == 8191);
        set_word("sharpen", 61);
        EXPECT(ng_gametab_tick(&cfg) == 0);
        EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 61);
        EXPECT(file_has(settings, "sharpen=61") && stat(settings, &st) == 0 && st.st_size == 8191);
        ng_gametab_status(status, sizeof status);
        EXPECT(!strstr(status, "settings.txt could NOT be written"));
    }
}

/* a start for the menu block's cases: the rows in, the block asked for; cfg as given */
static void menu_start(struct ng_cfg *cfg)
{
    fresh_game();
    no_pool();
    ng_patch_prepare(cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());
}

/* the image's 18 rows work whatever the block did: a change either way reaches the other side */
static void base_rows_work(struct ng_cfg *cfg)
{
    built(1);
    EXPECT(ng_gametab_tick(cfg) == 0);
    cfg->sharpen = 33;
    EXPECT(ng_gametab_tick(cfg) == 0 && word("sharpen") == 33);
    const int32_t other = !cfg->enabled;
    set_word("enabled", (uint32_t)other);
    EXPECT(ng_gametab_tick(cfg) == 0 && ng_gametab_tick(cfg) == 1 && cfg->enabled == other);
}

/* NG's menu block: the order of its writes, and every way it is refused (MENU stays 0, the image's rows work) */
static void menu_block(void)
{
    struct ng_cfg cfg;
    char status[2048], want[240];
    ng_cfg_defaults(&cfg);
    cfg.fov = 120, cfg.weather = 3, cfg.vi_ultrawide = 2;
    put_file(settings, "fov=120\nweather=3\nvi_ultrawide=2\n");
    EXPECT(T->rows_base == 18 && T->rows > T->rows_base && T->rows + T->sections <= T->page_rows_max &&
           T->menu_bytes == 0x40000 && T->menu_content <= 0x10000 && T->mcalls_at == T->menu_word_at + 8);
    EXPECT(row("fov")->space == 1 && row("vi_ultrawide")->space == 1 && row("no_blur")->space == 1 &&
           row("auto_launch")->space == 1 && row("counter_box")->space == 0 &&
           row("preset")->space == 0);

    /* asked for, the blob not there yet: waiting, MENU 0, the image's rows work */
    menu_start(&cfg);
    EXPECT(launch_block()->menu_bytes == T->menu_bytes);
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_poll() == NG_GT_POLL_SETTINGS && menu_word() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_block=waiting: asked for at the launch") && strstr(status, "0 of its 30 rows on") &&
           strstr(status, "game_menu=added: 18 rows in its own tab \"FGNG Settings\"") &&
           strstr(status, "not shown: see game_menu_block="));
    base_rows_work(&cfg);

    /* taken: checked all zero, written, read back; MENU waits for the pool; then for the Settings menu to close; then
     * it is written last */
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    /* the rows alone (main's wait_closed) leave the menu block as it is: not filled, MENU 0 */
    ng_gametab_rows_tick(&cfg);
    ng_gametab_rows_tick(&cfg);
    EXPECT(menu_word() == 0 && blk[0] == 0);
    nev = 0, logging = 1;
    ng_gametab_poll();
    EXPECT(menu_word() == 0 && !memcmp(blk, "FGNGMEN1", 8));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_block=filled at 0x900000000; waiting: the game's row pool is not made yet"));
    pool(80, 7, 0x90, 0x1ffff);
    ng_gametab_poll();
    EXPECT(menu_word() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "waiting for the Settings menu to close (7 rows of the game's row pool in use)"));
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    logging = 0;
    EXPECT(menu_word() == MB_AT);
    {
        /* every piece: read (all zero) before its write, its write, read back after its write, all before MENU's
         * write, which is the last write and is read back */
        unsigned menu_w = ~0u, last_blk_w = 0, pieces_ok = 1;
        for (unsigned i = 0; i < nev; i++) {
            if (evs[i].op == 'w' && evs[i].at == GAME_BASE + T->menu_word_at) {
                EXPECT(menu_w == ~0u);
                menu_w = i;
            }
            if (evs[i].op == 'w' && evs[i].at >= MB_AT)
                last_blk_w = i;
        }
        EXPECT(menu_w != ~0u && last_blk_w < menu_w && menu_w + 1 < nev && evs[menu_w + 1].op == 'r' &&
               evs[menu_w + 1].at == GAME_BASE + T->menu_word_at);
        for (unsigned c = 0; c < T->menu_chunks; c++) {
            const uint64_t a = MB_AT + T->menu_chunk[c].at;
            unsigned zero_r = ~0u, w = ~0u, back = ~0u;
            for (unsigned i = 0; i < nev; i++)
                if (evs[i].at == a && evs[i].n == T->menu_chunk[c].bytes) {
                    if (evs[i].op == 'r' && w == ~0u && zero_r == ~0u)
                        zero_r = i;
                    else if (evs[i].op == 'w' && w == ~0u)
                        w = i;
                    else if (evs[i].op == 'r' && w != ~0u && back == ~0u)
                        back = i;
                }
            pieces_ok &= zero_r < w && w < back && back < menu_w;
        }
        EXPECT(pieces_ok && T->menu_chunks > 0);
        /* nothing of the block is written while MENU is not yet written, nothing after it */
        unsigned reads_of_menu_before = 0;
        for (unsigned i = 0; i < menu_w; i++)
            reads_of_menu_before += evs[i].at == GAME_BASE + T->menu_word_at;
        EXPECT(reads_of_menu_before == 0);
    }
    /* the block's values are the settings; its head, records and texts as the generator made them */
    EXPECT(word("fov") == 2 && word("weather") == 3 && word("vi_ultrawide") == 2 && word("vi_no_bloom") == 0);
    {
        uint32_t head[12];
        memcpy(head, blk + 8, sizeof head);
        EXPECT(head[0] == T->menu_content && head[1] == T->rows - T->rows_base && head[2] == T->menu_key0 &&
               head[3] == T->menu_keys && head[3] == 2 * head[1]);
        /* the descriptions of the rows of FGNG Graphics: one sorted list of keys in the block, each with its text */
        EXPECT(head[9] == T->graphics_descs && T->graphics_descs == 55 && head[10] == T->menu_gkeys &&
               head[11] == T->menu_gobjects && T->menu_gobjects + 16 * T->graphics_descs <= T->menu_content);
        EXPECT(!strcmp(block_desc(0x0651DD7E), "Quality of indirect light in shaded areas. A change is kept over restarts. "
                                               "Undo: Forget Graphics Changes."));
        EXPECT(!strcmp(block_desc(0x1C34418E), "Quality of light bouncing between surfaces. Higher: more GPU time. A change "
                                               "is kept over restarts. Undo: Forget Graphics Changes."));
        EXPECT(!strcmp(block_desc(0x5C7BB3E9), "Detail of hair. Higher: more GPU time. A change is kept over restarts. "
                                               "Undo: Forget Graphics Changes."));
        EXPECT(!strcmp(block_desc(0x58C6A7B7), "Depth on flat surfaces such as stone and brick. A change is kept over "
                                               "restarts. Restore Default: the value at game start."));
        EXPECT(!strcmp(block_desc(joaat("fgng_gdesc_rtdirectionalshadows")), "Quality of ray-traced shadows from the "
                       "sun. A change is kept over restarts. Restore Default: the value at game start."));
        EXPECT(!strcmp(block_desc(joaat("fgng_gdesc_alphatransmission")), "Light passing through thin things such as "
                       "leaves. A change is kept over restarts. Undo: Forget Graphics Changes."));
        EXPECT(!*block_desc(0x12345678) && !*block_desc(T->menu_key0));
        for (unsigned j = 1; j < T->graphics_descs; j++)
            EXPECT(*(const uint32_t *)(blk + T->menu_gkeys + 4 * (j - 1)) < *(const uint32_t *)(blk + T->menu_gkeys + 4 * j));
        /* the text piece's answer for the run's first key: the block's object, its text the first block row's title (with the
         * mark of a row that takes effect at the next start) */
        const uint8_t *o = blk + T->menu_objects;
        uint64_t text;
        memcpy(&text, o + 8, 8);
        EXPECT(T->row[T->rows_base].space && !strcmp(T->row[T->rows_base].name, "skip_intro"));
        EXPECT(text >= MB_AT && text < MB_AT + T->menu_content && !strcmp((const char *)blk + (text - MB_AT), "Skip Intro *"));
    }
    ng_gametab_status(status, sizeof status);
    snprintf(want, sizeof want, "game_menu=added: %u rows in its own tab \"FGNG Settings\"", T->rows);
    EXPECT(strstr(status, want) && !strstr(status, "not shown"));
    /* the block's rows both ways once the page was built */
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    set_word("vi_ultrawide", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1 && cfg.vi_ultrawide == 1 &&
           file_has(settings, "vi_ultrawide=1"));
    /* settings.txt as NG writes it now: the version line, a setting at its default behind a #. A change in the menu is
     * an active line, and stays one when the row goes back to the default: the player's choice is kept as made */
    put_file(settings, NG_SETTINGS_MARK_LINE "fov=120\nweather=3\nvi_ultrawide=1\n#vi_no_vignette=1\n");
    EXPECT(cfg.vi_no_vignette == 1 && word("vi_no_vignette") == 1);
    set_word("vi_no_vignette", 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1 && cfg.vi_no_vignette == 0 &&
           file_has(settings, "vi_no_vignette=0") && file_has(settings, "#vi_no_vignette=1") && file_has(settings, "fov=120"));
    set_word("vi_no_vignette", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1 && cfg.vi_no_vignette == 1 &&
           file_has(settings, "vi_no_vignette=1") && !file_has(settings, "vi_no_vignette=0"));
    {
        struct ng_cfg back;
        ng_cfg_defaults(&back);
        back.vi_no_vignette = 0;
        FILE *f = fopen(settings, "r");
        static char text[4096];
        const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f)
            fclose(f);
        EXPECT(ng_cfg_parse(&back, text, (unsigned)n) == 0 && back.vi_no_vignette == 1 && back.fov == 120);
    }
    cfg.weather = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("weather") == 1);
    /* the code counts its builds with the block's rows */
    const uint32_t mc = 3;
    memcpy(mem + T->mcalls_at, &mc, 4);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "FGNG's page built with them 3 times"));
    /* a block row changed, the page built again before its second read: the rebuild reads the row's word in the
     * block, not the image's bytes at the same offset (0xef there, as the dump has at No Motion Blur's), and the change
     * is taken (before, it was read in the image and lost) */
    {
        uint8_t image_was[4];
        const struct ng_gametab_row *wr = row("weather");
        memcpy(image_was, mem + wr->word, wr->bytes);
        memset(mem + wr->word, 0xef, wr->bytes);
        set_word("weather", 2);
        EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.weather == 1);
        built(1);
        EXPECT(ng_gametab_tick(&cfg) == 1 && cfg.weather == 2 && word("weather") == 2 &&
               file_has(settings, "weather=2"));
        EXPECT(ng_gametab_tick(&cfg) == 0 && cfg.weather == 2 && word("weather") == 2);
        memcpy(mem + wr->word, image_was, wr->bytes);
        cfg.weather = 1; /* back as the cases below have it */
        EXPECT(ng_gametab_tick(&cfg) == 0 && word("weather") == 1);
    }

    /* a later run: MENU 0 while the launch block names a block (an earlier run did not publish): left out */
    {
        const uint64_t none = 0;
        memcpy(mem + T->menu_word_at, &none, 8);
        writes = 0;
        ng_gametab_attach(G, &io);
        EXPECT(ng_gametab_added() && writes == 0 && menu_word() == 0);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "game_menu_block=refused: an earlier run of the loader took the block but did not publish"));
        const uint64_t mb = MB_AT;
        memcpy(mem + T->menu_word_at, &mb, 8);
    }
    /* a later run: MENU is not the launch block's block: left out, nothing written there */
    launch_block()->menu_at = MB_AT + MB_BYTES;
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_block=refused: the code's word MENU (0x900000000) is not the launch block's"));
    launch_block()->menu_at = MB_AT;
    /* a later run: the block does not hold what this build writes (a value aside): left out, not kept in step */
    blk[T->menu_objects + 3] ^= 1;
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "does not hold what this build writes there"));
    cfg.weather = 2;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("weather") == 1); /* not kept in step */
    blk[T->menu_objects + 3] ^= 1;
    /* ... while other values in the block are the player's: taken over, the values read */
    set_word("fov", 4);
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "taken over from an earlier run"));
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("weather") == 2);

    /* the block's write does not read back: refused, MENU stays 0, the image's rows work */
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    blk_lie = 1;
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    blk_lie = 0;
    EXPECT(menu_word() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_block=refused: the block at 0x900000000 could not be written at +0 (or did not read "
                          "back): MENU stays 0; 0 of its 30 rows on: FGNG Settings shows its first 18 rows"));
    /* the image's Stepper rows stay on; the block's are not on the page, and the line says so */
    EXPECT(strstr(status, "game_menu_lists=12 rows show the game's Stepper with FGNG's names: ") &&
           strstr(status, "render 0x3726cccf, fps_counter 0x946b57e2; 6 more in NG's menu block, not on (game_menu_block= says why)\n") &&
           !strstr(status, "shadows 0x"));
    no_pool();
    base_rows_work(&cfg);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    EXPECT(menu_word() == 0); /* refused stays refused */
    no_pool();

    /* the block is not all zero: refused, nothing written into it */
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    blk[0x1000 + 5] = 9;
    writes = 0;
    ng_gametab_poll();
    EXPECT(menu_word() == 0 && blk[0] == 0 && blk[0x1000 + 5] == 9);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "is not all zero at +0x1000: nothing written into it"));

    /* the pool too small for every row, header and the margin: refused, MENU 0 */
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    const uint32_t need = T->rows + T->sections + T->graphics_margin;
    pool(need - 1, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    EXPECT(menu_word() == 0);
    ng_gametab_status(status, sizeof status);
    snprintf(want, sizeof want, "game_menu_block=refused: the game's row pool holds %u rows; with the block's rows FGNG's "
             "page needs %u (%u rows, %u section headers, %u kept free)", need - 1, need, T->rows, T->sections,
             T->graphics_margin);
    EXPECT(strstr(status, want));
    no_pool();
    base_rows_work(&cfg);

    /* the system did not give it */
    menu_start(&cfg);
    blob_takes((int32_t)0x8002000c, 0);
    ng_gametab_poll();
    ng_gametab_status(status, sizeof status);
    EXPECT(menu_word() == 0 && strstr(status, "game_menu_block=refused: the system did not give it (answer 0x8002000c)"));
    /* the blob did not ask (NG's own blocks not taken) */
    menu_start(&cfg);
    blob_takes(1, 0);
    ng_gametab_poll();
    ng_gametab_status(status, sizeof status);
    EXPECT(menu_word() == 0 && strstr(status, "refused: not asked for by the launch blob"));
    /* a block inside the game's image, or not aligned: not one NG asked for, nothing written there */
    for (int k = 0; k < 2; k++) {
        menu_start(&cfg);
        const uint64_t bad = k ? MB_AT + 0x1000 : GAME_BASE + 0x100000;
        blob_takes(0, bad);
        writes = 0;
        ng_gametab_poll();
        ng_gametab_status(status, sizeof status);
        EXPECT(menu_word() == 0 && strstr(status, "which is not one NG asked for"));
    }
    /* NG takes no memory at this start: not asked for, the launch block's word stays 0 */
    fresh_game();
    no_pool();
    launch_block()->blocks_want = 0;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(ng_gametab_added() && launch_block()->menu_bytes == 0 && strstr(status, "refused: NG takes no memory at this start"));
    /* no launch block (its magic not there): not asked for */
    fresh_game();
    launch_block()->magic = 0;
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(ng_gametab_added() && launch_block()->menu_bytes == 0 && strstr(status, "launch block could not be read"));
#ifdef NG_DEBUG_BUILD
    /* menu_page = 1: the rows on the Display tab, the block's never */
    cfg.menu_page = 1;
    menu_start(&cfg);
    EXPECT(launch_block()->menu_bytes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "refused: menu_page=1"));
    cfg.menu_page = 0;
#endif
    ng_cfg_defaults(&cfg);
    put_file(settings, "");
}

/* another mod in the padding: the code goes elsewhere, the probe's places stay as they would be */
static void other_padding(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game();
    memset(mem + 0x8f6bac0, 0x90, 0x200); /* where the rows' code would go */
    memcpy(pad_was, mem + G->pad_lo, G->pad_hi - G->pad_lo);
    uint32_t stub0, apply0, stub1, apply1;
    probe_places(&stub0, &apply0);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    if (ng_gametab_added()) {
        const uint32_t at = ng_gametab_code_at();
        EXPECT(at + T->code_bytes + NG_PLACE_MARGIN <= 0x8f6bac0 || at >= 0x8f6bcc0 + NG_PLACE_MARGIN);
        check_pieces(at, T->page_own, 1);
        probe_places(&stub1, &apply1);
        EXPECT(stub1 == stub0 && apply1 == apply0);
    } else {
        char status[512];
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "no room") && as_shipped());
    }
}

static void display_route(void)
{
#ifdef NG_DEBUG_BUILD
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    cfg.menu_page = 1;
    fresh_game();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());
    check_pieces(ng_gametab_code_at(), T->page_display, 0);
    EXPECT(!memcmp(mem + TAB_SITE, chunk_at(TAB_SITE)->was, 7));
    char status[1024];
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "on the game's Display tab"));
    /* taken over by a later run as the same layout */
    const uint32_t at = ng_gametab_code_at();
    ng_gametab_attach(G, &io);
    EXPECT(ng_gametab_added() && ng_gametab_code_at() == at);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "on the game's Display tab"));
#endif
}

/* the game builds `page` (what the register piece keeps), and `used` rows of the pool are in use after it */
static void page_built(uint32_t page, uint32_t rows, uint32_t used)
{
    if (page == T->page_graphics)
        set_gword(1, gword(1) + 1);
    set_gword(2, page);
    pool(rows, used, 0x90, 0x1ffff);
}

/* the PRUNE words of the tab "FGNG Graphics": the rows of no use on a PS5 leave the page, some rows get their range.
 * Written each time the tab is turned on, only where the game's bytes or NG's are read; a word of another mod refuses
 * the tab, a write that fails puts the game's bytes back and refuses it. The DEBUG switch menu_graphics_all = 1 puts the
 * game's bytes back (every row), taken while the Settings menu is closed */
static void graphics_prune(void)
{
    struct ng_cfg cfg;
    char status[3072];
    ng_cfg_defaults(&cfg);
    EXPECT(NG_SW(&cfg, menu_graphics) == 1 && NG_SW(&cfg, menu_graphics_all) == 0);
    const struct ng_gametab_chunk *ptr = NULL, *word = NULL;
    unsigned n = 0;
    for (unsigned i = 0; i < T->chunks; i++) {
        const struct ng_gametab_chunk *c = &T->chunk[i];
        if (c->route != NG_GT_PRUNE)
            continue;
        n++;
        EXPECT(c->kind == NG_GT_GAME && c->was && (c->bytes == 4 || c->bytes == 8));
        if (c->bytes == 8 && c->wptr_count && !ptr)
            ptr = c;
        if (c->bytes == 4 && !word)
            word = c;
    }
    EXPECT(n == 26 && ptr && word);
    if (!ptr || !word)
        return;
    /* a pointer word: the game's object and NG's, each with the game's base added */
    uint64_t was_p, now_p;
    memcpy(&was_p, ptr->was, 8);
    memcpy(&now_p, ptr->now, 8);
    fresh_game();
    EXPECT(!memcmp(mem + ptr->at, &(uint64_t){ was_p + GAME_BASE }, 8));
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(game_words(NG_GT_PRUNE, 0)); /* not at the launch */
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1 && game_words(NG_GT_PRUNE, 1));
    EXPECT(!memcmp(mem + ptr->at, &(uint64_t){ now_p + GAME_BASE }, 8));
    /* a later run of the loader sees them */
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "only the rows of use on a PS5)"));
#ifdef NG_DEBUG_BUILD
    /* menu_graphics_all = 1 while the menu is open: nothing yet; closed: the game's bytes, every row */
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    cfg.menu_graphics_all = 1;
    pool(80, 30, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && game_words(NG_GT_PRUNE, 1));
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && game_words(NG_GT_PRUNE, 0) && gword(0) == 1);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "shows every row of the Graphics page (menu_graphics_all=1)"));
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "every row)"));
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && game_words(NG_GT_PRUNE, 0)); /* the attached run keeps it so */
    cfg.menu_graphics_all = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && game_words(NG_GT_PRUNE, 1) && gword(0) == 1);
    /* the tab turned on with menu_graphics_all = 1: the game's bytes from the start */
    cfg.menu_graphics_all = 1;
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1 && game_words(NG_GT_PRUNE, 0) && game_words(NG_GT_GRAPHICS, 1));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "every row (menu_graphics_all=1)"));
    /* a later write that fails: the game's bytes back, the tab off for the game's life */
    cfg.menu_graphics_all = 0;
    fail_lo = ptr->at, fail_hi = ptr->at + 8, fail_left = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 2 && game_words(NG_GT_PRUNE, 0));
    fail_left = 0;
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=turned off: the game's word at"));
    cfg.menu_graphics_all = 0;
#endif
    /* a word that holds neither the game's bytes nor NG's (another mod): refused, nothing written */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    mem[word->at] ^= 0x22;
    writes = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0 && writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "refused: the game's word at") && strstr(status, "hides a Graphics row or gives it its range holds "
                                                                          "neither"));
    mem[word->at] ^= 0x22;
    /* a write that fails: the game's bytes back, the tab refused */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    fail_lo = ptr->at, fail_hi = ptr->at + 8, fail_left = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0 && game_words(NG_GT_PRUNE, 0) && game_words(NG_GT_GRAPHICS, 0));
    fail_left = 0;
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "could not be written (the game's bytes were put back)"));
    /* NG's bytes from an earlier start's run are taken as they are */
    fresh_game();
    for (unsigned i = 0; i < T->chunks; i++)
        if (T->chunk[i].route == NG_GT_PRUNE)
            game_bytes(&T->chunk[i], 1, mem + T->chunk[i].at);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1 && game_words(NG_GT_PRUNE, 1));
    no_pool();
}

/* menu_graphics = 1: the second tab "FGNG Graphics". At the launch stop the patch for a larger pool goes in on its own,
 * only while the game has not made its pool. While the game runs the tab is turned on (GTAB = 1) only when the Settings
 * menu is closed and the pool has room: with room for the whole Graphics page the game's words stay as they ship, else
 * the game's first Graphics structure leaves the page first. A build of the Graphics page that takes more rows than
 * counted turns the tab off for the game's life (GTAB = 2); a later run of the loader takes the state over */
static void graphics_route(void)
{
    struct ng_cfg cfg;
    char status[3072], want[200];
    const uint32_t part = T->graphics_rows + T->graphics_margin, whole = T->graphics_rows_full + T->graphics_margin;
    const uint32_t grown = 80 * T->pool_grow_times;
    EXPECT(T->page_graphics == 0x7a62ca2d && T->pool_at == 0xafac7b0 && T->pool_row_bytes == 0x90 && T->pool_mark == 0x1ffff);
    EXPECT(T->graphics_rows >= 19 && part <= 80 && whole > 80 && whole <= grown); /* the console's pool: 80 rows (P2) */
    EXPECT(!strcmp(T->graphics_tab_title, "FGNG Graphics") && !strcmp(T->tab_title, "FGNG Settings"));

    /* always on (the owner's decision): menu_graphics is a DEBUG switch with default 1; the release build reads the
     * constant 1 whatever settings.txt says, so 0 there changes nothing: the larger pool's patch still goes in */
    ng_cfg_defaults(&cfg);
    EXPECT(NG_SW(&cfg, menu_graphics) == 1);
    put_file(settings, "enabled=1\nmenu_graphics=0\n");
#ifndef NG_DEBUG_BUILD
    cfg.menu_graphics = 0;
    fresh_game();
    no_pool();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && game_words(NG_GT_CAPACITY, 1));
    cfg.menu_graphics = 1;
#else
    /* the debug build may still compare without it: 0 = the pool is read for status.txt, nothing of the second tab is
     * written */
    cfg.menu_graphics = 0;
    fresh_game();
    no_pool();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && game_words(NG_GT_CAPACITY, 0));
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    EXPECT(pages_are(T->page_own) && game_words(NG_GT_GRAPHICS, 0) && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=off (menu_graphics=0)\n") && !strstr(status, "game_menu_pool_start="));
    EXPECT(strstr(status, "game_menu_pool=the game's row pool holds 80 rows, 0 in use at the last look, at most 0 seen"));
#endif

    /* on, and the pool not made yet at the stop: the larger pool's patch goes in, nothing else changes */
    cfg.menu_graphics = 1;
    fresh_game();
    no_pool();
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added());
    const uint32_t at = ng_gametab_code_at();
    check_pieces(at, T->page_own, 1);
    EXPECT(game_words(NG_GT_CAPACITY, 1) && game_words(NG_GT_GRAPHICS, 0) && game_words(NG_GT_PRUNE, 0) && gword(0) == 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=waiting: the game's row pool is not made yet"));
    EXPECT(strstr(status, "game_menu_pool_start=the pool was not made yet at NG's launch stop: the patch for a pool 3 times"));
    /* a pool that is not as NG reads it, or one in use (the Settings menu is open): still waiting */
    pool(grown, 0, 0x80, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "waiting: the game's row pool is not as NG reads it (row size 0x80"));
    pool(grown, 21, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "waiting for the Settings menu to close (21 rows of the game's row pool in use)"));
    /* closed, and the game took the larger pool. The rows alone (main's wait_closed, after a start whose core did not
     * run) leave the second tab as it is: GTAB and the Graphics page's words stay the game's */
    pool(grown, 0, 0x90, 0x1ffff);
    for (int i = 0; i < 4; i++)
        EXPECT(ng_gametab_rows_tick(&cfg) == 0);
    EXPECT(gword(0) == 0 && game_words(NG_GT_PRUNE, 0) && game_words(NG_GT_GRAPHICS, 0));
    /* the tick: the whole page, the game's words as they ship */
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1);
    EXPECT(pages_are(T->page_own) && game_words(NG_GT_GRAPHICS, 0)); /* FGNG's tab keeps its own page */
    /* the rows of no use on a PS5 leave the page and some rows get their range, before the tab is on */
    EXPECT(game_words(NG_GT_PRUNE, 1));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "with a second tab \"FGNG Graphics\" for the game's Graphics page"));
    EXPECT(strstr(status, "game_menu_graphics=on: the tab \"FGNG Graphics\" shows the whole Graphics page"));
    /* the Graphics page built: its rows counted; another page built after it with more rows: not the Graphics page's */
    set_gword(3, 1);
    page_built(T->page_graphics, grown, T->graphics_rows_full);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1);
    page_built(0x1b243adf, grown, T->graphics_rows_full + 10);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1);
    ng_gametab_status(status, sizeof status);
    snprintf(want, sizeof want, "; the Graphics page built 1 time, the tab added 1 time, at most %u rows of the pool in use "
             "right after its builds", T->graphics_rows_full);
    EXPECT(strstr(status, want));
    /* FGNG's rows still go both ways */
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    set_word("sharpen", 61);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1 && cfg.sharpen == 61);
    /* a later run of the loader takes it over */
    ng_gametab_attach(G, &io);
    EXPECT(ng_gametab_added() && ng_gametab_code_at() == at);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=on: an earlier run of the loader turned the tab \"FGNG Graphics\" on (the whole"));
    EXPECT(strstr(status, "game_menu_pool_start=an earlier run of the loader put the patch for a larger pool in"));
    /* a build of the Graphics page that takes more rows than counted: off for the game's life, also for a later run */
    page_built(T->page_graphics, grown, T->graphics_rows_full + 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 2);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=turned off: right after a build of the Graphics page"));
    EXPECT(strstr(status, "in its own tab \"FGNG Settings\" of the game's Settings menu") && !strstr(status, "with a second tab"));
    pool(grown, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 2);
    ng_gametab_attach(G, &io);
    EXPECT(ng_gametab_added());
    pool(grown, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 2);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=turned off by an earlier run of the loader"));

    /* on, and the pool made before the stop with the game's 80 rows: no patch; the page without the first structure */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && game_words(NG_GT_CAPACITY, 0));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_pool_start=the game had made its pool before NG's launch stop (80 rows): not changed"));
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1 && game_words(NG_GT_GRAPHICS, 1) && pages_are(T->page_own));
    EXPECT(game_words(NG_GT_PRUNE, 1)); /* without room for the whole page as well */
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "shows the Graphics page without the game's first Graphics structure, only the rows of use on a PS5"));
    page_built(T->page_graphics, 80, T->graphics_rows);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1); /* within the count */
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "turned the tab \"FGNG Graphics\" on (without the game's first Graphics structure, only the rows of use on a PS5)"));
    EXPECT(strstr(status, "game_menu_pool_start=the patch for a larger pool is not in this game"));
    page_built(T->page_graphics, 80, T->graphics_rows + 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 2); /* the smaller count holds for it */
#ifdef NG_DEBUG_BUILD
    /* menu_graphics = 0 while the tab is on (debug build only): GTAB 0, the tab goes at the next opening */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1);
    cfg.menu_graphics = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=off: menu_graphics=0; the tab \"FGNG Graphics\" goes at the next opening"));
    /* and on again in settings.txt while the game runs: no patch at that time, the tab when the menu is closed */
    cfg.menu_graphics = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1 && game_words(NG_GT_CAPACITY, 0));
#endif

    graphics_prune();

    /* a pool too small even without the first structure: refused, nothing written, and it stays */
    fresh_game();
    pool(part - 1, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0 && game_words(NG_GT_GRAPHICS, 0));
    ng_gametab_status(status, sizeof status);
    snprintf(want, sizeof want, "game_menu_graphics=refused: the game's row pool holds %u rows", part - 1);
    EXPECT(strstr(status, want));
    pool(part, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);

    /* the game's word is not as it ships (another mod): refused, nothing written */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    const struct ng_gametab_chunk *gw = NULL;
    for (unsigned i = 0; i < T->chunks; i++)
        if (T->chunk[i].kind == NG_GT_GAME && T->chunk[i].route == NG_GT_GRAPHICS)
            gw = &T->chunk[i];
    EXPECT(gw != NULL);
    if (gw) {
        mem[gw->at] ^= 0x11;
        writes = 0;
        EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0 && writes == 0);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "refused: the game's word that takes its first Graphics structure off the page"));
        mem[gw->at] ^= 0x11;
    }

    /* GTAB cannot be written: refused, GTAB 0 again */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    fail_lo = T->gwords_at, fail_hi = fail_lo + 4, fail_left = 1;
    EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "refused: the code's word that adds the tab could not be written"));
    fail_left = 0;

    /* the pool's patch site is not as the game ships it: that patch is refused, FGNG's rows and the tab still go in */
    fresh_game();
    no_pool();
    const struct ng_gametab_chunk *grow = NULL;
    for (unsigned i = 0; i < T->chunks; i++)
        if (T->chunk[i].route == NG_GT_CAPACITY)
            grow = &T->chunk[i];
    EXPECT(grow && grow->kind == NG_GT_GAME && grow->at == 0x2baf356 && grow->bytes == 3);
    if (grow) {
        mem[grow->at] = 0x90;
        ng_gametab_prepare(&cfg, settings);
        ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
        EXPECT(ng_gametab_added() && mem[grow->at] == 0x90 && !memcmp(mem + grow->at + 1, grow->was + 1, 2));
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "game_menu_pool_start=refused: "));
        pool(80, 0, 0x90, 0x1ffff);
        EXPECT(ng_gametab_tick(&cfg) == 0 && gword(0) == 1);
        mem[grow->at] = grow->was[0];
    }

    /* the game is going (empty reads): nothing written, still waiting */
    fresh_game();
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    empty_reads = 1;
    writes = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && writes == 0);
    empty_reads = 0;
    EXPECT(gword(0) == 0 && game_words(NG_GT_GRAPHICS, 0));

#ifdef NG_DEBUG_BUILD
    /* menu_page = 1 wins: no tab hook, so no second tab, and no patch for the pool */
    cfg.menu_page = 1;
    fresh_game();
    no_pool();
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && game_words(NG_GT_CAPACITY, 0));
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && pages_are(T->page_display) && gword(0) == 0 && game_words(NG_GT_GRAPHICS, 0));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=refused: menu_page=1"));
#endif
    no_pool();
}

/* ---- the pause menu's image (pause_image) ---- */
extern const unsigned char ng_pause_pink_line_bin[], ng_pause_sunset_line_bin[], ng_pause_pink_x2_bin[],
    ng_pause_sunset_x2_bin[];
extern const unsigned ng_pause_pink_line_bin_len, ng_pause_sunset_line_bin_len, ng_pause_pink_x2_bin_len,
    ng_pause_sunset_x2_bin_len;
#ifdef NG_DEBUG_BUILD
extern const unsigned char ng_pause_card_bin[], ng_pause_pink_x3_bin[], ng_pause_sunset_x3_bin[];
extern const unsigned ng_pause_card_bin_len, ng_pause_pink_x3_bin_len, ng_pause_sunset_x3_bin_len;
#endif
/* the line's names of the pictures, the one-line mark in each look (pause_image_style): at the VI's own size (a quad
 * the scale was refused for, or the debug build's pause_image_scale=100), and laid out for the quad grown 2 times (the
 * default of every build: a release build always asks for 200 %) */
#define PINK_LINE "NG's mark FGNG on one line, pink outline"
#define SUNSET_LINE "NG's mark FGNG on one line, the sunset (pause_image_style=1)"
#define AT_2X ", laid out for path D's quad at 2x (its top at texel row 16)"
#define PINK_2X PINK_LINE AT_2X
#define SUNSET_2X SUNSET_LINE AT_2X
/* the look pause_image_style=1 gives: the sunset in the debug build, the pink outline in a release build (no such switch) */
#ifdef NG_DEBUG_BUILD
#define SUNSET_OR_PINK(sunset, pink) sunset
#else
#define SUNSET_OR_PINK(sunset, pink) pink
#endif
/* the line's words on the scale while nothing was built yet, and when the scale was refused */
#define SCALED_0 "; NG's quad scaled to 200 % at the quad maker: 0 builds\n"
#define KEPT_1X "; the quad keeps the game's size, NG's mark the VI's (1x)\n"

/* the stand-in game's heap: the texture store's map, the dictionary, the VI's texture object, its descriptor, name
 * and texels (offsets in the stand-in's memory; the game's pointers are GAME_BASE + these) */
#define HEAP 0x0d000000u
#define H_BUCKETS (HEAP + 0x0000u)
#define H_ENTRIES (HEAP + 0x1000u)
#define H_POOL (HEAP + 0x2000u)
#define H_DICT (HEAP + 0x3000u)
#define H_HASHES (HEAP + 0x3100u)
#define H_OBJECTS (HEAP + 0x3200u)
#define H_TEX (HEAP + 0x4000u) /* the VI's object (0x80 bytes), then an icon's */
#define H_DESC (HEAP + 0x5000u)
#define H_NAME (HEAP + 0x5100u)
#define H_TEXELS (HEAP + 0x10000u)

static void put64(uint32_t at, uint64_t v)
{
    memcpy(mem + at, &v, 8);
}

static void put32(uint32_t at, uint32_t v)
{
    memcpy(mem + at, &v, 4);
}

/* The pause menu's dictionary loaded, as the console's probe of 2026-12-09 read it: its VI object's 0x80 bytes (the
 * words of work/reports/vi-replace/console-probe.md, its pointers moved to the stand-in), the descriptor words, the
 * name entry "index_options_main". The map: 7 buckets, the key's chain of two entries, slot 2 of a pool of stride 8 */
static void store_loaded(void)
{
    const struct ng_gametab_image *im = T->image;
    static const uint32_t probe[32] = { 0x0a798c50, 0, 0x00001400, 0x00080010, 0x00000980, 0, 0x2e800000, 0x00000800,
                                        0, 0, 0x45f9c2d0, 0x00000800, 0x45f9d9c0, 0x00000800, 0x01000104, 0x62010001,
                                        0x00010005, 0x00020000, 0, 0x00000002, 0, 0x00014000, 0, 0,
                                        0x0a798de0, 0, 0x45f9c270, 0x00000800, 0xffff0241, 0xffffffff, 0x043b5040, 0x00000010 };
    static const uint32_t desc[8] = { 0x002e8000, 0xcb500008, 0x003fc040, 0x90500fac, 0, 0x00700000, 0, 0 };
    const uint64_t B = GAME_BASE, tex = B + H_TEX, texels = B + H_TEXELS;
    put32(im->txd_count, 7);
    put64(im->txd_buckets, B + H_BUCKETS);
    put64(im->txd_entries, B + H_ENTRIES);
    put64(im->txd_pool, B + H_POOL);
    put32(im->txd_stride, 8);
    memset(mem + H_BUCKETS, 0xff, 4 * 7);
    put32(H_BUCKETS + 4 * (uint32_t)(im->key % 7), 3);
    put64(H_ENTRIES + 16 * 3, 0x1234567812345678ull); /* another dictionary first in the chain */
    put32(H_ENTRIES + 16 * 3 + 8, 1);
    put32(H_ENTRIES + 16 * 3 + 12, 5);
    put64(H_ENTRIES + 16 * 5, im->key);
    put32(H_ENTRIES + 16 * 5 + 8, (5u << 22) | 2); /* slot 2, the store's generation bits above */
    put32(H_ENTRIES + 16 * 5 + 12, 0xffffffffu);
    put64(H_POOL + 2 * 8, B + H_DICT);
    put64(H_DICT + im->dict_hashes, B + H_HASHES);
    memcpy(mem + H_DICT + im->dict_count, &(uint16_t){ 3 }, 2);
    put64(H_DICT + im->dict_objects, B + H_OBJECTS);
    put32(H_HASHES, im->icon), put32(H_HASHES + 4, im->hash), put32(H_HASHES + 8, 0xbc3f3895);
    put64(H_OBJECTS, B + H_TEX + 0x80), put64(H_OBJECTS + 8, tex), put64(H_OBJECTS + 16, B + H_TEX + 0x100);
    memcpy(mem + H_TEX, probe, sizeof probe);
    put64(H_TEX + 0x00, B + 0x0a798c50 - 0x400000); /* the console's base is 0x400000 */
    put64(H_TEX + 0x60, B + 0x0a798de0 - 0x400000);
    put64(H_TEX + 0x18, texels);
    put64(H_TEX + 0x28, tex + 0x60);
    put64(H_TEX + 0x30, B + H_NAME);
    put64(H_TEX + 0x68, tex);
    put64(H_TEX + 0x78, B + H_DESC);
    memcpy(mem + H_DESC, desc, sizeof desc);
    put32(H_DESC, (uint32_t)(texels >> 8));
    put32(H_DESC + 4, 0xcb500000u | (uint32_t)((texels >> 40) & 0xff));
    memset(mem + H_NAME, 0, 0x40);
    strcpy((char *)mem + H_NAME + 8, "index_options_main");
    strcpy((char *)mem + H_NAME + 0x28, "index_progress_focus");
    for (uint32_t i = 0; i < im->texel_bytes; i++)
        mem[H_TEXELS + i] = (uint8_t)(i * 7 + 3);
}

/* a start with pause_image, pause_image_style (and pause_image_step, pause_image_scale: a release build has neither,
 * its scale is always 200), the menu block taken by the blob; the game tab added */
static void image_start_as(struct ng_cfg *cfg, int image, int step, int style, int scale)
{
    cfg->pause_image = image;
    cfg->pause_image_style = style;
#ifdef NG_DEBUG_BUILD
    cfg->pause_image_step = step;
    cfg->pause_image_scale = scale;
#else
    (void)step, (void)scale;
#endif
    menu_start(cfg);
}

/* ... with the default look and scale (200 %, as every release build) */
static void image_start(struct ng_cfg *cfg, int image, int step)
{
    image_start_as(cfg, image, step, 0, NG_DEF_pause_image_scale);
}

static uint32_t iword(unsigned off)
{
    return u32(T->image->words_at + off);
}

/* the hook's site holds NG's jump into img_hook where the code is, and 4 nops */
static int image_hooked(void)
{
    const struct ng_gametab_chunk *c = chunk_at(0x8cf0d10);
    int32_t rel;
    if (!c || c->route != NG_GT_IMAGE)
        return 0;
    memcpy(&rel, mem + c->at + 1, 4);
    return mem[c->at] == 0xe9 && c->at + 5 + (uint32_t)rel == ng_gametab_code_at() + T->image->hook &&
           !memcmp(mem + c->at + 5, "\x90\x90\x90\x90", 4);
}

/* the quad maker's site holds NG's jump into qm_hook where the code is, and a nop (only with the scale armed) */
static int quad_hooked(void)
{
    const struct ng_gametab_chunk *c = chunk_at(0x137c420);
    int32_t rel;
    if (!c || c->route != NG_GT_QUAD || c->bytes != 6)
        return 0;
    memcpy(&rel, mem + c->at + 1, 4);
    return mem[c->at] == 0xe9 && c->at + 5 + (uint32_t)rel == ng_gametab_code_at() + T->image->quad_hook &&
           mem[c->at + 5] == 0x90;
}

static int quad_site_game(void)
{
    const struct ng_gametab_chunk *c = chunk_at(0x137c420);
    return c && !memcmp(mem + c->at, "\x55\x48\x89\xe5\x41\x57", 6) && !memcmp(c->was, mem + c->at, 6);
}

static int image_site_game(void)
{
    const struct ng_gametab_chunk *c = chunk_at(0x8cf0d10);
    return c && !memcmp(mem + c->at, "\x55\x53\x44\x8b\x15\x27\x17\xaa\x05", 9) && !memcmp(c->was, mem + c->at, 9);
}

/* the shared block, where the loader asks NG's core for its flush */
static struct ng_shared *shared(void)
{
    return (struct ng_shared *)(mem + G->shared_at);
}

/* NG's core at its next frame (core/entry.c menu_flush): the loader's request answered when it lies inside the block
 * the launch block names. 1 = answered */
static int core_flushes(void)
{
    struct ng_shared *sh = shared();
    const struct ng_launch *l = launch_block();
    if (sh->flush_req == sh->flush_done || !l->menu_at || !sh->flush_bytes || sh->flush_at < l->menu_at ||
        sh->flush_at - l->menu_at > l->menu_bytes - sh->flush_bytes)
        return 0;
    sh->flush_done = sh->flush_req;
    return 1;
}

/* pause_image = 2 with NG's object published before the pause menu's dictionary is loaded: the block taken, NG's
 * object written, the core's flush answered, IMG_OBJ written */
/* what the piece hands the game's image maker for the VI's request now: NG's object, or 0 when it passes the request
 * (IMG_MODE not 2, or IMG_OBJ 0) */
static uint64_t hook_answer(void)
{
    const uint64_t o = q(GAME_BASE + T->image->words_at);
    return (iword(8) == 2 || iword(8) == 3) && o ? o : 0;
}

/* the piece answers with NG's whole object or not at all: never with part of a pointer */
static int hook_safe(void)
{
    const uint64_t a = hook_answer();
    return a == 0 || a == MB_AT + T->image->block_object;
}

static void image_ready(struct ng_cfg *cfg)
{
    image_start(cfg, 2, 0);
    blob_takes(0, MB_AT);
    ng_gametab_tick(cfg);
    EXPECT(core_flushes());
    ng_gametab_tick(cfg);
    EXPECT(q(GAME_BASE + T->image->words_at) == MB_AT + T->image->block_object);
}

static void pause_image(void)
{
    const struct ng_gametab_image *im = T->image;
    struct ng_cfg cfg;
    char status[4096];
    EXPECT(im && im->key == 0xf12c8d5e71c5119bull && im->hash == 0x8803478e && im->icon == 0x22160851);
    EXPECT(im->words_at % 8 == 0 && im->hook > 0 && im->hook < T->code_bytes && T->code_bytes <= 0x500 &&
           im->quad_hook > im->hook && im->quad_hook < T->code_bytes);
    EXPECT(im->block_texels >= T->menu_content && im->block_object + im->object_bytes <= T->menu_bytes);
    EXPECT(ng_pause_pink_line_bin_len == im->texel_bytes && ng_pause_sunset_line_bin_len == im->texel_bytes &&
           im->texel_bytes == 0x14000);
    ng_cfg_defaults(&cfg);
    EXPECT(cfg.pause_image == 2 && NG_SW(&cfg, pause_image) == 2 && NG_SW(&cfg, pause_image_step) == 0);
    put_file(settings, "");

#ifdef NG_DEBUG_BUILD
    /* 0 and 1 for tests (the debug build's switch). 0: nothing at the lookup, the words stay 0 */
    image_start(&cfg, 0, 0);
    EXPECT(image_site_game() && iword(8) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=off (pause_image=0): no hook\n"));
    EXPECT(ng_gametab_image_out() == 0 && image_site_game());

    /* 1, the proof: IMG_MODE 1, then the hook; the piece's counts reach the line; out at NG's stop: mode 0, the site
     * the game's again (the piece stays in FGNG's code) */
    image_start(&cfg, 1, 0);
    EXPECT(image_hooked() && iword(8) == 1 && iword(12) == 0 && iword(16) == 0 && q(GAME_BASE + im->words_at) == 0 &&
           quad_site_game()); /* the quad maker's hook only with the scale */
    EXPECT(launch_block()->menu_bytes == ROWS_BYTES && ng_gametab_image_in()); /* no memory for an image it never makes */
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=1 (proof): hook at 0x8cf0d10; the pause menu's image 0x8803478e of dictionary "
                          "0xf12c8d5e71c5119b asked 0 times, answered 0 times with the icon 0x22160851\n"));
    put32(im->words_at + 12, 3), put32(im->words_at + 16, 3);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "asked 3 times, answered 3 times with the icon 0x22160851\n"));
    put32(im->words_at + 12, 0); /* a read that comes back empty: the counts stay */
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "asked 3 times"));
    /* a later run of the loader: reads what is there, writes nothing */
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=1 (proof): hook at 0x8cf0d10, put in by an earlier run of the loader"));
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && iword(8) == 0 && !ng_gametab_image_in());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; taken out at NG's stop\n"));
    EXPECT(ng_gametab_image_out() == 0);
    /* the game's bytes go in part way, then the write fails: written again, the site the game's */
    image_start(&cfg, 1, 0);
    fail_lo = 0x8cf0d10, fail_hi = 0x8cf0d19, fail_left = 1, fail_part = 2;
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && fail_left == 0);
    /* ... and every time: left so, and the line says the site holds part of NG's bytes */
    image_start(&cfg, 1, 0);
    fail_lo = 0x8cf0d10, fail_hi = 0x8cf0d19, fail_left = 3, fail_part = 2;
    EXPECT(ng_gametab_image_out() == -1 && !memcmp(mem + 0x8cf0d10, "\x55\x53", 2) && mem[0x8cf0d12] != 0x44);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "at NG's stop: the game's bytes could not be written back: the hook's site holds part of NG's bytes"));
    fail_left = 0, fail_part = 0;
    /* the site holding someone else's bytes at NG's stop: left as it is, mode 0 */
    image_start(&cfg, 1, 0);
    EXPECT(image_hooked());
    mem[0x8cf0d10] = 0xcc;
    EXPECT(ng_gametab_image_out() == -1 && mem[0x8cf0d10] == 0xcc && iword(8) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "at NG's stop: the hook's site holds neither the game's bytes nor NG's"));
#else
    /* a release build: 2 at every start, whatever the struct holds (settings.txt cannot set it: the parser skips the
     * line); out at NG's stop as ever */
    image_start(&cfg, 0, 0);
    EXPECT(image_hooked() && iword(8) == 3 && quad_hooked() && launch_block()->menu_bytes == T->menu_bytes);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10") && !strstr(status, "pause_image=off"));
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && quad_site_game() && iword(8) == 0);
    image_start(&cfg, 1, 0);
    EXPECT(image_hooked() && iword(8) == 3 && quad_hooked());
#endif

    /* the lookup's bytes are not the game's: nothing written, the rows still in */
    fresh_game();
    no_pool();
    mem[0x8cf0d12] = 0x90;
    cfg.pause_image = 2; /* as every release start */
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && iword(8) == 0 && mem[0x8cf0d10] == 0x55 && mem[0x8cf0d12] == 0x90);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=not in: the 9 bytes at 0x8cf0d10 are not the game's (another mod, or another "
                          "version of the game): not written\n"));
    /* the hook's write fails (line 3, after the scale and the mode): all of it put back, mode 0 */
    fresh_game();
    no_pool();
    fail_lo = 0x8cf0d10, fail_hi = 0x8cf0d19, fail_left = 1;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    EXPECT(ng_gametab_added() && iword(8) == 0 && image_site_game());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=not in: line 3 could not be written: all of it put back"));
    fail_left = 0;
    /* game_menu = 0: no code, so no hook; the game's own row pool is still read for the settings card */
    fresh_game();
    cfg.game_menu = 0;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    cfg.game_menu = 1;
    pool(80, 56, 0x90, 0x1ffff);
    EXPECT(!ng_gametab_added() && ng_gametab_menu_open() == 1);
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_menu_open() == 0);
    no_pool();
    ng_gametab_status(status, sizeof status);
    EXPECT(image_site_game() && strstr(status, "pause_image=not in: its piece is in FGNG's code, which is not in the game"));

    /* 2: the image maker's bytes as NG read them, or not in */
    fresh_game();
    no_pool();
    mem[0x8cf10ea + 3] ^= 1;
    cfg.pause_image = 2;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(image_site_game() && strstr(status, "pause_image=not in: the game's code at 0x8cf10ea is not as NG read it"));

    /* 2: hooked, waiting for the block; then NG's object, built from the table before the pause menu's dictionary is
     * loaded, IMG_OBJ last: the first opening of the menu gets it. The default scale, 200 % (every release build): the
     * quad maker's hook in the same write, IMG_MODE 3 */
    image_start(&cfg, 2, 0);
    EXPECT(image_hooked() && iword(8) == 3 && launch_block()->menu_bytes == 0x40000 && quad_hooked());
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10; NG's image waiting: NG's menu block is not taken yet"));
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    const uint64_t obj = MB_AT + im->block_object, tex = MB_AT + im->block_texels;
    /* written into the block; IMG_OBJ waits for NG's core to flush NG's part of the block */
    EXPECT(q(GAME_BASE + im->words_at) == 0 && shared()->flush_at == tex &&
           shared()->flush_bytes == im->block_object + im->object_bytes - im->block_texels &&
           shared()->flush_req == 1 && shared()->flush_done == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image waiting: NG's object is written at 0x900034080; NG's core has not yet pushed it out "
                          "of the CPU's cache"));
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == 0);
    /* the core's way in writes the whole shared block: asked again */
    shared()->flush_at = 0, shared()->flush_bytes = 0, shared()->flush_req = 0;
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == 0 && shared()->flush_at == tex && shared()->flush_req == 1);
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == obj && iword(20) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10; NG's image ready, not yet checked against the game's own: at "
                          "0x900034080 (" PINK_2X "); the check waits for the pause menu's dictionary 0xf12c8d5e71c5119b "
                          "(it is loaded when the menu opens); asked 0 times, answered 0 times" SCALED_0));
    ng_gametab_tick(&cfg); /* still no dictionary: still ready */
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == obj && iword(20) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080"));
    {
        const uint8_t *o = blk + im->block_object;
        uint64_t v;
        uint16_t refs;
        EXPECT(!memcmp(blk + im->block_texels, ng_pause_pink_x2_bin, im->texel_bytes));
        memcpy(&v, o + 0x00, 8);
        EXPECT(v == GAME_BASE + 0x0a798c50 - 0x400000);
        memcpy(&v, o + 0x60, 8);
        EXPECT(v == GAME_BASE + 0x0a798de0 - 0x400000);
        memcpy(&v, o + 0x18, 8);
        EXPECT(v == tex);
        memcpy(&v, o + 0x28, 8);
        EXPECT(v == obj + 0x60);
        memcpy(&v, o + 0x30, 8);
        EXPECT(v == MB_AT + im->block_name);
        memcpy(&refs, o + 0x46, 2);
        EXPECT(refs == 0x4000);
        memcpy(&v, o + 0x68, 8);
        EXPECT(v == obj);
        memcpy(&v, o + 0x78, 8);
        EXPECT(v == MB_AT + im->block_desc);
        uint32_t d[8];
        memcpy(d, blk + im->block_desc, sizeof d);
        EXPECT(d[0] == (uint32_t)(tex >> 8) && d[1] == (0xcb500000u | (uint32_t)(tex >> 40)) && d[2] == 0x003fc040 &&
               d[3] == 0x90500fac && d[4] == 0 && d[5] == 0x00700000 && d[6] == 0 && d[7] == 0);
        static const uint8_t name[0x20] = { 0, 0, 0, 0, 0, 0, 0, 0, 'i', 'n', 'd', 'e', 'x', '_', 'o', 'p',
                                            't', 'i', 'o', 'n', 's', '_', 'm', 'a', 'i', 'n', 0, 0, 0, 0, 0, 0 };
        EXPECT(!memcmp(blk + im->block_name, name, sizeof name));
    }
    /* the menu opens: the piece answered its first request; the dictionary is loaded, and the tick checks the live
     * texture against NG's object */
    put32(im->words_at + 12, 1), put32(im->words_at + 16, 1);
    store_loaded();
    uint8_t keep_live[0x80], keep_obj[0x80];
    memcpy(keep_live, mem + H_TEX, 0x80);
    memcpy(keep_obj, blk + im->block_object, 0x80);
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == obj && iword(20) == 1);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10; NG's image ready, checked: at 0x900034080 (" PINK_2X "; "
                          "the live texture 0x80d004000); asked 1 time, answered 1 time" SCALED_0));
    {
        const uint8_t *o = blk + im->block_object;
        EXPECT(!memcmp(o, keep_obj, 0x80)); /* the check writes nothing into NG's object */
        /* every byte of NG's object is the live one's, but NG's own fields; none points into the game's dictionary */
        for (unsigned i = 0; i < 0x80; i++)
            if (!(i >= 0x18 && i < 0x20) && !(i >= 0x28 && i < 0x38) && i != 0x46 && i != 0x47 && !(i >= 0x68 && i < 0x70) && i < 0x78)
                EXPECT(o[i] == keep_live[i]);
        EXPECT(!memcmp(blk + im->block_name, mem + H_NAME, 0x20));
        EXPECT(!memcmp(mem + H_TEX, keep_live, 0x80)); /* nothing of the game's was written */
    }
    /* checked once: later ticks do not check again, even a dictionary that changed */
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(q(GAME_BASE + im->words_at) == obj && strstr(status, "NG's image ready, checked: at 0x900034080"));
    mem[H_TEX + 0x08] ^= 0x10;
    /* the counts; a later run of the loader reads that it was checked; out at NG's stop: IMG_OBJ and NG's object stay */
    put32(im->words_at + 12, 2), put32(im->words_at + 16, 2);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "asked 2 times, answered 2 times" SCALED_0));
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10, put in by an earlier run of the loader; NG's image ready, "
                          "checked: at 0x900034080 (built and checked by an earlier run of the loader); asked 2 times"));
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && quad_site_game() && iword(8) == 0 &&
           q(GAME_BASE + im->words_at) == obj);
    /* ready and not yet checked when a later run comes: it says so, and writes nothing */
    image_ready(&cfg);
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080 (built by an earlier "
                          "run of the loader; a later run does not check it)"));
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == obj && iword(8) == 3);

    /* every checked word of the live object differing in turn, once NG's object answers: read again at the next tick,
     * then withdrawn (IMG_MODE 0, IMG_OBJ left as NG's whole object), the word named; NG's object stays in the block */
    for (unsigned w = 0; w < 0x80; w += 4) {
        unsigned checked = 0;
        for (unsigned i = w; i < w + 4; i++)
            checked += im->checked[i];
        if (!checked)
            continue;
        image_ready(&cfg);
        store_loaded();
        unsigned i = w;
        while (!im->checked[i])
            i++;
        mem[H_TEX + i] ^= 0x10;
        ng_gametab_tick(&cfg);
        char want[300];
        snprintf(want, sizeof want, "NG's image ready, not yet checked against the game's own: at 0x900034080 (" PINK_2X
                 "); read again at the next tick: the live texture object at 0x80d004000 differs at +%#x (read", w);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, want) && q(GAME_BASE + im->words_at) == obj);
        ng_gametab_tick(&cfg);
        snprintf(want, sizeof want, "NG's image withdrawn: the game's own texture is not as NG read it on the console (the "
                 "live texture object at 0x80d004000 differs at +%#x (read", w);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, want) &&
               strstr(status, "); IMG_MODE is 0: the piece passes every request and the game shows its own VI; asked") &&
               iword(8) == 0 && q(GAME_BASE + im->words_at) == obj && hook_answer() == 0 && iword(20) == 0 &&
               blk[im->block_object] != 0);
        /* withdrawn for the game's life, even with the live texture right again */
        mem[H_TEX + i] ^= 0x10;
        ng_gametab_tick(&cfg);
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(hook_answer() == 0 && iword(8) == 0 && q(GAME_BASE + im->words_at) == obj &&
               strstr(status, "NG's image withdrawn: "));
    }
    /* its pointers to itself, the descriptor's words, the name; another texture in the dictionary: withdrawn */
    struct {
        uint32_t at;
        uint8_t flip;
        const char *why;
    } bad[] = { { H_TEX + 0x68, 0x80, "does not point at itself" }, { H_TEX + 0x28, 0x80, "does not point at itself" },
                { H_DESC + 8, 1, "descriptor word 2 is 0x003fc041" }, { H_DESC + 4, 0x80, "descriptor word 1" },
                { H_DESC + 0, 1, "descriptor word 0" },
                { H_NAME + 9, 1, "name entry is not 8 zero bytes and \"index_options_main\" (whose joaat is 0x8803478e)" },
                { H_NAME + 8 + 18, 1, "name entry is not 8 zero bytes" }, { H_NAME + 0, 1, "name entry" },
                { H_HASHES + 4, 1, "has no texture 0x8803478e" } };
    for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        image_ready(&cfg);
        store_loaded();
        mem[bad[k].at] ^= bad[k].flip;
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080 (" PINK_2X "); "
                              "read again at the next tick: ") && strstr(status, bad[k].why));
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "NG's image withdrawn: ") && strstr(status, bad[k].why) && iword(8) == 0 && hook_answer() == 0);
    }
    /* IMG_MODE's write fails with nothing in: withdrawing, IMG_OBJ not touched (the piece still answers with NG's whole
     * object), IMG_MODE written again at the next tick */
    image_ready(&cfg);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    fail_lo = im->words_at, fail_hi = im->words_at + 12, fail_left = 1, fail_keep = 1;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image withdrawing: the game's own texture is not as NG read it on the console (the live "
                          "texture object at 0x80d004000 differs at +0x8") &&
           strstr(status, "; IMG_MODE could not be written to 0 yet: written again at the next tick (IMG_OBJ keeps NG's "
                          "whole object until then); asked") &&
           fail_left == 0);
    EXPECT(iword(8) == 3 && hook_answer() == obj && hook_safe());
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image withdrawn: ") && strstr(status, "IMG_MODE is 0: the piece passes every request") &&
           iword(8) == 0 && q(GAME_BASE + im->words_at) == obj && hook_answer() == 0);
    fail_keep = 0;
    /* IMG_MODE's write fails part way: its low byte went in, which is all that differs between 2 and 0, so the piece
     * passes already; the write did not say done, so withdrawing, and the next tick writes it again */
    image_ready(&cfg);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    fail_lo = im->words_at, fail_hi = im->words_at + 12, fail_left = 2, fail_part = 1;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image withdrawing: ") && iword(8) == 0 && q(GAME_BASE + im->words_at) == obj &&
           hook_answer() == 0 && fail_left == 1);
    ng_gametab_tick(&cfg);
    EXPECT(hook_safe() && fail_left == 0);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image withdrawn: ") && iword(8) == 0 && q(GAME_BASE + im->words_at) == obj);
    fail_part = 0;
    /* IMG_OBJ's write at the publish fails part way: IMG_MODE 0 at once, then IMG_OBJ 0, refused for the game's life */
    image_start(&cfg, 2, 0);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    fail_lo = im->words_at, fail_hi = im->words_at + 8, fail_left = 1, fail_part = 4;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: the code's word IMG_OBJ could not be written; IMG_MODE is 0: the piece "
                          "passes every request; asked") &&
           iword(8) == 0 && q(GAME_BASE + im->words_at) == 0 && hook_answer() == 0 && fail_left == 0);
    ng_gametab_tick(&cfg);
    EXPECT(iword(8) == 0 && q(GAME_BASE + im->words_at) == 0);
    fail_part = 0;
    /* the same, and IMG_MODE's write fails with nothing in: IMG_OBJ 0 again stops the answers too */
    image_start(&cfg, 2, 0);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    fail_lo = im->words_at, fail_hi = im->words_at + 12, fail_left = 2, fail_keep = 1;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: the code's word IMG_OBJ could not be written; IMG_OBJ is 0 again: the "
                          "piece passes every request; asked") &&
           iword(8) == 3 && q(GAME_BASE + im->words_at) == 0 && hook_answer() == 0 && fail_left == 0);
    fail_keep = 0;
    /* the same, and neither says done yet (each write puts in half of itself, so here IMG_MODE is 0 already and the
     * piece passes): withdrawing, both written again at the next tick */
    image_start(&cfg, 2, 0);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    fail_lo = im->words_at, fail_hi = im->words_at + 12, fail_left = 3, fail_part = 4;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image withdrawing: the code's word IMG_OBJ could not be written (part of it may have gone "
                          "in); neither IMG_MODE nor IMG_OBJ could be written to 0 yet: both written again at the next "
                          "tick; asked") &&
           hook_answer() == 0 && fail_left == 0);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: the code's word IMG_OBJ could not be written; IMG_MODE is 0") &&
           iword(8) == 0 && q(GAME_BASE + im->words_at) == 0 && hook_answer() == 0);
    fail_part = 0;
    /* a later run of the loader after a withdrawal: IMG_MODE 0, the piece passes every request; it writes nothing */
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=0: hook at 0x8cf0d10, put in by an earlier run of the loader; NG's image not "
                          "answering: IMG_MODE is 0, so the piece passes every request (an earlier run of the loader "
                          "withdrew or refused NG's image, or NG's stop began to take the hook out); asked"));
    /* one tick reads the dictionary as the closing menu takes it down: the next tick reads it right, and it is checked */
    image_ready(&cfg);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, checked: at 0x900034080") && q(GAME_BASE + im->words_at) == obj);
    /* a doubt, then a tick that does not see the dictionary, then the same doubt: not two in a row, so still ready */
    image_ready(&cfg);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    put32(im->txd_count, 0);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080 (" PINK_2X "); the "
                          "check waits"));
    put32(im->txd_count, 7);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080 (" PINK_2X "); read "
                          "again at the next tick: the live texture object") && q(GAME_BASE + im->words_at) == obj);
    /* the game going while the check reads: an empty copy is no failure, nothing is withdrawn */
    image_ready(&cfg);
    store_loaded();
    empty_reads = 1;
    for (int k = 0; k < 4; k++)
        ng_gametab_tick(&cfg);
    empty_reads = 0;
    EXPECT(q(GAME_BASE + im->words_at) == obj);
    /* the core never answers (it is not in, or it failed): IMG_OBJ stays 0 */
    image_start(&cfg, 2, 0);
    blob_takes(0, MB_AT);
    store_loaded();
    for (int k = 0; k < 5; k++)
        ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == 0 && blk[im->block_object] != 0);
    image_start(&cfg, 2, 0);
    blob_takes(0, MB_AT);
    store_loaded();
    blk[im->block_desc + 5] = 1;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: NG's menu block at 0x900000000 is not all zero at +0x34000: nothing written") &&
           q(GAME_BASE + im->words_at) == 0 && blk[im->block_texels] == 0);
    /* the block refused by the system: stage 2 refused with its reason */
    image_start(&cfg, 2, 0);
    blob_takes(5, 0);
    store_loaded();
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: NG's menu block: refused: the system did not give it (answer 0x5)"));
    /* NG takes no memory at this start: no block, so stage 2 is not put in */
    fresh_game();
    no_pool();
    launch_block()->blocks_want = 0;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(image_site_game() && strstr(status, "pause_image=not in: stage 2 needs NG's menu block, which was not asked for: "
                                               "refused: NG takes no memory at this start"));
#ifdef NG_DEBUG_BUILD
    /* pause_image_step 1: a copy of the game's own texels, so NG's object waits for the dictionary and its check */
    image_start(&cfg, 2, 1);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image waiting: the pause menu's dictionary 0xf12c8d5e71c5119b is not loaded (open the "
                          "pause menu); asked 0 times, answered 0 times" SCALED_0));
    EXPECT(q(GAME_BASE + im->words_at) == 0 && blk[im->block_object] == 0 && blk[im->block_texels] == 0);
    store_loaded();
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
    EXPECT(q(GAME_BASE + im->words_at) == MB_AT + im->block_object && !memcmp(blk + im->block_texels, mem + H_TEXELS, im->texel_bytes));
    EXPECT(iword(20) == 1);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, checked: at 0x900034080 (a copy of the game's own texels, pause_image_step=1; "
                          "the live texture 0x80d004000); asked"));
    /* ... the scale does not depend on the step: at the default 200 the copy is drawn on the grown quad (IMG_MODE 3, the
     * quad maker's hook in), so the screen looks as before only with pause_image_scale=100 (IMG_MODE 2, the quad
     * maker's bytes the game's) */
    EXPECT(NG_DEF_pause_image_scale == 200 && iword(8) == 3 && quad_hooked());
    image_start_as(&cfg, 2, 1, 0, 100);
    EXPECT(iword(8) == 2 && quad_site_game() && !quad_hooked());
    /* ... and a check that fails on two ticks in a row refuses it before anything answers */
    image_start(&cfg, 2, 1);
    blob_takes(0, MB_AT);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image waiting: read again at the next tick: the live texture object at 0x80d004000 differs "
                          "at +0x8 (read"));
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image refused: the live texture object at 0x80d004000 differs at +0x8 (read") &&
           q(GAME_BASE + im->words_at) == 0 && blk[im->block_object] == 0 && blk[im->block_texels] == 0);
    /* 2: the test card, built before the dictionary is loaded as the mark is */
    image_start(&cfg, 2, 2);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(ng_pause_card_bin_len == im->texel_bytes && !memcmp(blk + im->block_texels, ng_pause_card_bin, im->texel_bytes));
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(q(GAME_BASE + im->words_at) == MB_AT + im->block_object &&
           strstr(status, "NG's image ready, not yet checked against the game's own: at 0x900034080 (the test card, "
                          "pause_image_step=2); the check waits"));
    store_loaded();
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "NG's image ready, checked: at 0x900034080 (the test card, pause_image_step=2; the live texture "
                          "0x80d004000)"));
#endif
    cfg.pause_image = 0;
    cfg.pause_image_style = 0;
#ifdef NG_DEBUG_BUILD
    cfg.pause_image_step = 0;
    cfg.pause_image_scale = 200;
#endif
}

/* the release's pictures: the one-line mark FGNG, pause_image_style picks the look (0, the default, the pink outline; 1
 * the sunset, the debug build's only: a release build shows the pink outline whatever the struct holds), each laid out
 * for the quad grown 2 times and at the VI's own size; all four built (a release loader links the pink ones only), and
 * they differ. The default of every build is the quad at 200 %: the release build's constant (its pause_image_scale cannot be
 * set), the debug build's default. With the scale armed (IMG_MODE 3, the quad maker's hook in) the 2x picture; a check
 * of the game's code for the quad that fails leaves the quad maker as it is, IMG_MODE 2, IMG_SCALE 0 and the 1x picture,
 * and the line says why; the debug build's pause_image_scale=100 the same, with no words on the scale */
static void pause_pictures(void)
{
    const struct ng_gametab_image *im = T->image;
    struct ng_cfg cfg;
    char status[4096];
    ng_cfg_defaults(&cfg);
    put_file(settings, "");
    EXPECT(cfg.pause_image_style == 0 && NG_SW(&cfg, pause_image_step) == 0 && NG_SW(&cfg, pause_image_scale) == 200);
    const unsigned char *four[4] = { ng_pause_pink_line_bin, ng_pause_sunset_line_bin, ng_pause_pink_x2_bin,
                                     ng_pause_sunset_x2_bin };
    EXPECT(ng_pause_pink_line_bin_len == im->texel_bytes && ng_pause_sunset_line_bin_len == im->texel_bytes &&
           ng_pause_pink_x2_bin_len == im->texel_bytes && ng_pause_sunset_x2_bin_len == im->texel_bytes);
    for (int a = 0; a < 4; a++)
        for (int b = a + 1; b < 4; b++)
            EXPECT(memcmp(four[a], four[b], im->texel_bytes) != 0);
#ifndef NG_DEBUG_BUILD
    cfg.pause_image_scale = 100; /* whatever the struct holds: the constant */
    EXPECT(ng_cfg_set(&cfg, "pause_image_step", 16, "2", 1) == -1 && NG_SW(&cfg, pause_image_step) == 0 &&
           ng_cfg_set(&cfg, "pause_image_scale", 17, "100", 3) == -1 && NG_SW(&cfg, pause_image_scale) == 200);
#endif
    /* bent: 0 none, 1 path D's function (a check of IMG_QUAD_BYTES), 2 the quad maker's first bytes (QUAD_SITE) */
    static const struct {
        int style, scale, bent;
        const unsigned char *bin;
        const char *said;
    } pic[] = {
        { 0, 200, 0, NULL, "(" PINK_2X "); the check waits" },
        { 1, 200, 0, NULL, "(" SUNSET_OR_PINK(SUNSET_2X, PINK_2X) "); the check waits" },
        { 0, 200, 1, NULL, "(" PINK_LINE "); the check waits" },
        { 1, 200, 2, NULL, "(" SUNSET_OR_PINK(SUNSET_LINE, PINK_LINE) "); the check waits" },
#ifdef NG_DEBUG_BUILD
        { 0, 100, 0, NULL, "(" PINK_LINE "); the check waits" },
        { 1, 100, 0, NULL, "(" SUNSET_LINE "); the check waits" },
#endif
    };
    for (unsigned k = 0; k < sizeof pic / sizeof pic[0]; k++) {
        const int armed = pic[k].scale == 200 && !pic[k].bent;
        const unsigned char *bin = four[(armed ? 2 : 0) + SUNSET_OR_PINK(pic[k].style, 0)];
        const uint32_t bent = pic[k].bent == 1 ? im->quad[0].at + im->quad[0].bytes / 2 : pic[k].bent == 2 ? 0x137c420 + 2 : 0;
        bend_at = bent;
        image_start_as(&cfg, 2, 0, pic[k].style, pic[k].scale);
        bend_at = 0;
        float f;
        uint32_t fw = iword(32);
        memcpy(&f, &fw, 4);
        ng_gametab_status(status, sizeof status);
        /* armed: IMG_SCALE 2.0, IMG_MODE 3, both hooks; else IMG_SCALE never written, IMG_MODE 2, the quad maker's
         * bytes as they were (the game's, or the bent ones: nothing written there) */
        EXPECT(image_hooked() && ng_gametab_image_in());
        if (armed)
            EXPECT(quad_hooked() && iword(8) == 3 && f == 2.0f && strstr(status, SCALED_0) &&
                   strstr(status, "\npause_image_trace="));
        else
            EXPECT(!quad_hooked() && iword(8) == 2 && fw == 0 && !strstr(status, "NG's quad scaled") &&
                   !strstr(status, "pause_image_trace=") &&
                   (pic[k].bent == 2 ? !memcmp(mem + 0x137c420, "\x55\x48\x88\xe5\x41\x57", 6) : quad_site_game()));
        if (pic[k].bent == 1) {
            char want[200];
            snprintf(want, sizeof want, "; NG's quad at 200 %% refused: the game's code at %#x is not as NG read it (path "
                     "D's quad)" KEPT_1X, im->quad[0].at);
            EXPECT(strstr(status, want));
        } else if (pic[k].bent == 2)
            EXPECT(strstr(status, "; NG's quad at 200 % refused: the 6 bytes at 0x137c420 (the quad maker's first) are not "
                                  "the game's (another mod, or another version of the game)" KEPT_1X));
        else if (!armed)
            EXPECT(!strstr(status, "NG's quad"));
        blob_takes(0, MB_AT);
        ng_gametab_tick(&cfg);
        EXPECT(core_flushes());
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(q(GAME_BASE + im->words_at) == MB_AT + im->block_object && iword(8) == (armed ? 3u : 2u) &&
               !memcmp(blk + im->block_texels, bin, im->texel_bytes) && strstr(status, pic[k].said));
        /* checked against the game's own texture: the same picture */
        store_loaded();
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        char want[200];
        snprintf(want, sizeof want, "NG's image ready, checked: at 0x900034080 (%.*s; the live texture 0x80d004000)",
                 (int)(strlen(pic[k].said) - strlen("); the check waits") - 1), pic[k].said + 1);
        EXPECT(!memcmp(blk + im->block_texels, bin, im->texel_bytes) && strstr(status, want));
        /* out at NG's stop: the quad maker's site as it was before NG */
        EXPECT(ng_gametab_image_out() == 1 && image_site_game() && iword(8) == 0 &&
               (pic[k].bent == 2 ? mem[0x137c422] == (0x89 ^ 0x01) : quad_site_game()));
    }
    cfg.pause_image = 0;
    cfg.pause_image_style = 0;
#ifdef NG_DEBUG_BUILD
    cfg.pause_image_step = 0;
    cfg.pause_image_scale = 200;
#endif
}

/* who asked last (IMG_FROM, which the piece writes): named as an offset in the game's image and, for one of the
 * lookup's five known calls, by its path's letter; and the scale of path D's quad (200 %, a release build's constant;
 * pause_image_scale in the debug build) */
static void pause_from_and_scale(void)
{
    const struct ng_gametab_image *im = T->image;
    struct ng_cfg cfg;
    char status[4096];
    ng_cfg_defaults(&cfg);
    put_file(settings, "");
    EXPECT(im->callers == 5 && im->quad_back == 0x240a348 && im->quads == 4 && im->quad_callers == 2 && im->d_callers == 2);
    static const struct {
        uint64_t from;
        const char *said;
    } from[] = {
        { 0x240a348, "; asked last from +0x240a348 (path D: the draw command's quad)" },
        { 0x8cf0ce7, "; asked last from +0x8cf0ce7 (path A: Scaleform's img:// image)" },
        { 0x8cf14b4, "; asked last from +0x8cf14b4 (path B: Scaleform's exported image)" },
        { 0x1eec329, "; asked last from +0x1eec329 (path C: a shape's bitmap fill)" },
        { 0x1eec3d1, "; asked last from +0x1eec3d1 (path C': a shape's bitmap fill, second list)" },
        { 0x1234567, "; asked last from +0x1234567 (none of the known calls)" },
    };
#ifdef NG_DEBUG_BUILD
    /* stage 1 (pause_image=1, the debug build's) keeps the caller too; nothing asked yet: no words on it */
    image_start(&cfg, 1, 0);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(!strstr(status, "asked last from") && strstr(status, "answered 0 times with the icon 0x22160851\n"));
#define FROM_HEAD "with the icon 0x22160851"
#define FROM_END "\n"
#else
    /* a release build has stage 2 alone; nothing asked yet: no words on it */
    image_ready(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(!strstr(status, "asked last from") && strstr(status, "answered 0 times" SCALED_0));
#define FROM_HEAD "" /* after the counts */
#define FROM_END SCALED_0
#endif
    for (unsigned k = 0; k < sizeof from / sizeof from[0]; k++) {
        put64(im->words_at + 24, GAME_BASE + from[k].from);
        put32(im->words_at + 12, k + 1), put32(im->words_at + 16, k + 1);
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        char want[200];
        snprintf(want, sizeof want, "%s%s%s", FROM_HEAD, from[k].said, FROM_END);
        EXPECT(strstr(status, want));
    }
    /* an address below the game's image; a read that comes back empty keeps the last one */
    put64(im->words_at + 24, 0x1000);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; asked last from 0x1000 (outside the game's image)" FROM_END));
    put64(im->words_at + 24, 0);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; asked last from 0x1000 (outside the game's image)" FROM_END));
#undef FROM_HEAD
#undef FROM_END
    /* stage 2: the same words after the image's */
    image_ready(&cfg);
    put64(im->words_at + 24, GAME_BASE + 0x240a348);
    put32(im->words_at + 12, 3), put32(im->words_at + 16, 2);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "(it is loaded when the menu opens); asked 3 times, answered 2 times; asked last from +0x240a348 (path "
                          "D: the draw command's quad)" SCALED_0));
#ifdef NG_DEBUG_BUILD
    /* the debug build's pause_image_scale=100: IMG_MODE 2, IMG_SCALE never written, no words on the scale, no hook at
     * the quad maker (its bytes the game's, not one written there) and no trace */
    image_start_as(&cfg, 2, 0, 0, 100);
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
    put64(im->words_at + 24, GAME_BASE + 0x240a348);
    put32(im->words_at + 12, 3), put32(im->words_at + 16, 2);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "asked 3 times, answered 2 times; asked last from +0x240a348 (path D: the draw command's quad)\n"));
    EXPECT(iword(8) == 2 && iword(32) == 0 && !strstr(status, "NG's quad") && quad_site_game() && !quad_hooked() &&
           !strstr(status, "pause_image_trace=") && ng_gametab_image_out() == 1 && image_site_game() && quad_site_game());
#endif
    /* 200, the default of every build and a release build's constant, with path D's code as NG read it: IMG_SCALE 2.0
     * written before IMG_MODE 3, then the lookup's hook and the quad maker's; NG's object as with 2 */
    image_start_as(&cfg, 2, 0, 0, 200);
    float f;
    uint32_t fw = iword(32);
    memcpy(&f, &fw, 4);
    EXPECT(image_hooked() && quad_hooked() && iword(8) == 3 && f == 2.0f && ng_gametab_image_in());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image_trace=path D's last answer: none yet; the quad maker's hook at 0x137c420: no build "
                          "scaled yet; 0 calls with NG's fill and another image\n"));
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
    put32(im->words_at + 12, 4), put32(im->words_at + 16, 4), put32(im->words_at + 36, 3);
    put64(im->words_at + 24, GAME_BASE + 0x240a348);
    /* the trace: img_hook's at path D's answer (its caller, the frame from [rbp-0x60]: the rect, the flag, the size,
     * the fill), qm_hook's at the last build it scaled (the resize handler's) and the calls it let pass by the image */
    {
        uint8_t frame[0x30] = { 0 };
        const float rect[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, wh[2] = { 122.0f, 92.5f };
        const uint32_t flag = 1;
        const uint64_t fill = 0x7712345650ull;
        memcpy(frame, rect, sizeof rect);
        memcpy(frame + 0x14, &flag, 4);
        memcpy(frame + 0x18, wh, sizeof wh);
        memcpy(frame + 0x28, &fill, 8);
        put64(im->words_at + 40, fill);
        put64(im->words_at + 48, GAME_BASE + 0x240b219);
        memcpy(mem + im->words_at + 56, frame, sizeof frame);
        put64(im->words_at + 104, GAME_BASE + 0x1ef33fd);
        memcpy(mem + im->words_at + 112, wh, sizeof wh);
        put32(im->words_at + 120, 0);
    }
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(q(GAME_BASE + im->words_at) == MB_AT + im->block_object && hook_answer() == MB_AT + im->block_object &&
           strstr(status, "pause_image=2: hook at 0x8cf0d10; NG's image ready, not yet checked") &&
           strstr(status, "; asked 4 times, answered 4 times; asked last from +0x240a348 (path D: the draw command's quad); "
                          "NG's quad scaled to 200 % at the quad maker: 3 builds\n"));
    EXPECT(strstr(status, "\npause_image_trace=path D's last answer: called from +0x240b219 (handler 1, 0x240AE00), size "
                          "122.00 x 92.50 before the scale, rect 0.00 0.00 0.00 0.00, flag 1, fill 0x7712345650; the quad "
                          "maker's hook at 0x137c420: 3 builds scaled, the last from +0x1ef33fd (the resize handler, "
                          "0x1EF3240, the draw command's size-only form), size 122.00 x 92.50 before the scale; 0 calls with "
                          "NG's fill and another image\n"));
    /* another caller of the quad maker named by its offset; the count of calls refused by the image */
    put64(im->words_at + 104, GAME_BASE + 0x2406530);
    put32(im->words_at + 120, 1);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "3 builds scaled, the last from +0x2406530, size 122.00 x 92.50 before the scale; 1 call with NG's "
                          "fill and another image\n"));
    put64(im->words_at + 104, GAME_BASE + 0x240a37a);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "the last from +0x240a37a (the first build, path D, 0x240A280)"));
    /* the picture for the grown quad: the one-line mark laid out for 2x */
    EXPECT(!memcmp(blk + im->block_texels, ng_pause_pink_x2_bin, im->texel_bytes) &&
           strstr(status, "(NG's mark FGNG on one line, pink outline, laid out for path D's quad at 2x (its top at texel row "
                          "16)); the check waits"));
    /* a later run reads mode 3 as stage 2 with the scale */
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image=2: hook at 0x8cf0d10, put in by an earlier run of the loader; NG's image ready, not yet "
                          "checked against the game's own: at 0x900034080 (built by an earlier run") &&
           strstr(status, "NG's quad scaled to 200 % at the quad maker: 3 builds\n") &&
           strstr(status, "pause_image_trace=path D's last answer: called from +0x240b219 (handler 1, 0x240AE00)") &&
           strstr(status, "the quad maker's hook at 0x137c420 (put in by an earlier run of the loader): 3 builds scaled"));
    /* ... and takes both hooks out at NG's stop */
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && quad_site_game() && iword(8) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; taken out at NG's stop\n") && strstr(status, "; the quad maker's hook taken out at NG's stop\n"));
    /* a later run that finds IMG_MODE 3 and no hook at the quad maker says so */
    image_start_as(&cfg, 2, 0, 0, 200);
    memcpy(mem + 0x137c420, "\x55\x48\x89\xe5\x41\x57", 6);
    writes = 0;
    ng_gametab_attach(G, &io);
    EXPECT(writes == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "pause_image_trace=path D's last answer: none yet; the quad maker's hook at 0x137c420: the quad "
                          "maker's hook is not in this game (its site does not hold NG's bytes): nothing scales the quad"));
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && quad_site_game());
    /* the quad maker's bytes not the game's (another mod): no scale, IMG_MODE 2, the lookup's hook as with 2, the
     * quad maker left as it is, and the line says why */
    bend_at = 0x137c420 + 2;
    image_start_as(&cfg, 2, 0, 0, 200);
    bend_at = 0;
    ng_gametab_status(status, sizeof status);
    EXPECT(image_hooked() && !quad_hooked() && mem[0x137c422] == (0x89 ^ 0x01) && iword(8) == 2 && iword(32) == 0 &&
           strstr(status, "; NG's quad at 200 % refused: the 6 bytes at 0x137c420 (the quad maker's first) are not the "
                          "game's (another mod, or another version of the game)" KEPT_1X) &&
           !strstr(status, "pause_image_trace="));
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && mem[0x137c422] == (0x89 ^ 0x01));
    /* the quad maker's hook written in part, then the write fails: all of it put back, nothing in */
    cfg.pause_image = 2, cfg.pause_image_style = 0, cfg.pause_image_step = 0, cfg.pause_image_scale = 200;
    fresh_game();
    no_pool();
    ng_patch_prepare(&cfg, NULL, NULL, NULL, NULL);
    fail_lo = 0x137c420, fail_hi = 0x137c426, fail_left = 1, fail_part = 0;
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(image_site_game() && quad_site_game() && iword(8) == 0 && iword(32) == 0 &&
           strstr(status, "pause_image=not in: line 4 could not be written: all of it put back"));
    fail_left = 0;
    /* the quad maker's site cannot be put back at NG's stop: the lookup's is, the line says which is left */
    image_start_as(&cfg, 2, 0, 0, 200);
    EXPECT(image_hooked() && quad_hooked());
    fail_lo = 0x137c420, fail_hi = 0x137c426, fail_left = 3, fail_part = 2;
    EXPECT(ng_gametab_image_out() == -1 && image_site_game() && !quad_site_game() && iword(8) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "; taken out at NG's stop\n") &&
           strstr(status, "; the quad maker's hook at NG's stop: the game's bytes could not be written back: the hook's site "
                          "holds part of NG's bytes\n"));
    fail_left = 0, fail_part = 0;
    /* the check fails on two ticks: withdrawn as with 2, IMG_MODE 0 (the debug build's 300 %: the 3x picture) */
#ifdef NG_DEBUG_BUILD
    image_start_as(&cfg, 2, 0, 0, 300);
#else
    image_start_as(&cfg, 2, 0, 0, 200);
#endif
    blob_takes(0, MB_AT);
    ng_gametab_tick(&cfg);
    EXPECT(core_flushes());
    ng_gametab_tick(&cfg);
#ifdef NG_DEBUG_BUILD
    EXPECT(!memcmp(blk + im->block_texels, ng_pause_pink_x3_bin, im->texel_bytes));
#else
    EXPECT(!memcmp(blk + im->block_texels, ng_pause_pink_x2_bin, im->texel_bytes));
#endif
    EXPECT(iword(8) == 3 && hook_answer() == MB_AT + im->block_object);
    store_loaded();
    mem[H_TEX + 0x08] ^= 0x10;
    ng_gametab_tick(&cfg);
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(iword(8) == 0 && hook_answer() == 0 && strstr(status, "NG's image withdrawn: "));
    mem[H_TEX + 0x08] ^= 0x10;
    /* out at NG's stop: IMG_MODE 0, the site the game's */
    EXPECT(ng_gametab_image_out() == 1 && image_site_game() && quad_site_game() && iword(8) == 0);
    /* path D's code, the quad maker's, the resize handler's or the image maker's not as NG read it (another version of
     * the game): no scale, IMG_MODE 2, IMG_SCALE not written, no hook at the quad maker; NG's image as without the
     * scale */
    for (unsigned i = 0; i < im->quads; i++) {
        bend_at = im->quad[i].at + im->quad[i].bytes / 2;
        image_start_as(&cfg, 2, 0, 0, 200);
        bend_at = 0;
        ng_gametab_status(status, sizeof status);
        char want[200];
        snprintf(want, sizeof want, "; NG's quad at 200 %% refused: the game's code at %#x is not as NG read it (path D's "
                 "quad)" KEPT_1X, im->quad[i].at);
        EXPECT(image_hooked() && quad_site_game() && iword(8) == 2 && iword(32) == 0 && strstr(status, want));
    }
    /* the hook not written (its site not the game's): neither IMG_SCALE nor IMG_MODE */
    bend_at = 0x8cf0d10 + 3;
    image_start_as(&cfg, 2, 0, 0, 200);
    bend_at = 0;
    ng_gametab_status(status, sizeof status);
    EXPECT(iword(8) == 0 && iword(32) == 0 && quad_site_game() &&
           strstr(status, "pause_image=not in: the 9 bytes at 0x8cf0d10 are not the game's"));
#ifdef NG_DEBUG_BUILD
    /* the picture with the scale: the one-line mark for the nearest of 2x and 3x in each look, with pause_image_step 0
     * only (2 keeps the test card); a refused scale keeps the default picture, the one-line mark at row 33 */
    const unsigned char *lines[6] = { ng_pause_pink_x2_bin, ng_pause_pink_x3_bin, ng_pause_sunset_x2_bin,
                                      ng_pause_sunset_x3_bin, ng_pause_pink_line_bin, ng_pause_sunset_line_bin };
    EXPECT(ng_pause_pink_x2_bin_len == im->texel_bytes && ng_pause_pink_x3_bin_len == im->texel_bytes &&
           ng_pause_sunset_x2_bin_len == im->texel_bytes && ng_pause_sunset_x3_bin_len == im->texel_bytes);
    for (int a = 0; a < 6; a++)
        for (int b = a + 1; b < 6; b++)
            EXPECT(memcmp(lines[a], lines[b], im->texel_bytes) != 0);
#define PINK_AT(s, row) "(" PINK_LINE ", laid out for path D's quad at " s "x (its top at texel row " row "))"
#define SUNSET_AT(s, row) "(" SUNSET_LINE ", laid out for path D's quad at " s "x (its top at texel row " row "))"
    static const struct {
        int style, step, scale, bent;
        const char *said;
    } with[] = {
        { 0, 0, 200, 0, PINK_AT("2", "16") },
        { 0, 0, 249, 0, PINK_AT("2", "16") },
        { 0, 0, 250, 0, PINK_AT("3", "11") },
        { 0, 0, 300, 0, PINK_AT("3", "11") },
        { 1, 0, 200, 0, SUNSET_AT("2", "16") },
        { 1, 0, 249, 0, SUNSET_AT("2", "16") },
        { 1, 0, 250, 0, SUNSET_AT("3", "11") },
        { 1, 0, 300, 0, SUNSET_AT("3", "11") },
        { 0, 2, 200, 0, "(the test card, pause_image_step=2)" },
        { 1, 2, 300, 0, "(the test card, pause_image_step=2)" },
        { 0, 0, 300, 1, "(" PINK_LINE ")" },
        { 1, 0, 200, 1, "(" SUNSET_LINE ")" },
    };
#undef PINK_AT
#undef SUNSET_AT
    const unsigned char *bins[] = { ng_pause_pink_x2_bin,    ng_pause_pink_x2_bin,   ng_pause_pink_x3_bin,
                                    ng_pause_pink_x3_bin,    ng_pause_sunset_x2_bin, ng_pause_sunset_x2_bin,
                                    ng_pause_sunset_x3_bin,  ng_pause_sunset_x3_bin, ng_pause_card_bin,
                                    ng_pause_card_bin,       ng_pause_pink_line_bin, ng_pause_sunset_line_bin };
    EXPECT(sizeof bins / sizeof bins[0] == sizeof with / sizeof with[0]);
    for (unsigned k = 0; k < sizeof with / sizeof with[0]; k++) {
        bend_at = with[k].bent ? im->quad[0].at + im->quad[0].bytes / 2 : 0;
        image_start_as(&cfg, 2, with[k].step, with[k].style, with[k].scale);
        bend_at = 0;
        blob_takes(0, MB_AT);
        ng_gametab_tick(&cfg);
        EXPECT(core_flushes());
        ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        char want[240];
        snprintf(want, sizeof want, "%s; the check waits", with[k].said);
        EXPECT(iword(8) == (with[k].bent ? 2u : 3u) && q(GAME_BASE + im->words_at) == MB_AT + im->block_object &&
               !memcmp(blk + im->block_texels, bins[k], im->texel_bytes) && strstr(status, want));
    }
#endif
    cfg.pause_image = 0;
    cfg.pause_image_style = 0;
#ifdef NG_DEBUG_BUILD
    cfg.pause_image_step = 0;
    cfg.pause_image_scale = 200;
#endif
}

static void refusals(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    char status[1024];

    /* VI-Patch's tab is in: nothing written, and the reason names it */
    fresh_game();
    const struct ng_gametab_chunk *text = chunk_at(TEXT_SITE);
    EXPECT(text && text->other);
    memcpy(mem + TEXT_SITE, text->other, text->bytes);
    EXPECT(ng_gametab_other_mod(G, &io) != NULL);
    /* a notification and status.txt why= (char[160]): whole, and naming no file to edit */
    {
        const char *msg = ng_gametab_other_mod(G, &io);
        EXPECT(msg && strlen(msg) < 160 && !strstr(msg, "/data/") && !strstr(msg, ".txt") && strstr(msg, "VI-Patch payload"));
    }
    ng_gametab_prepare(&cfg, settings);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(!ng_gametab_added() && strstr(status, "not added: VI-Patch"));
    memcpy(mem + TEXT_SITE, text->was, text->bytes);
    EXPECT(as_shipped() && word("enabled") == 0);

    /* another mod's bytes at a site */
    fresh_game();
    mem[REG_SITE] = 0xe9;
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(!ng_gametab_added() && strstr(status, "neither the game's bytes"));
    mem[REG_SITE] = 0xe8;
    EXPECT(as_shipped());

    /* a free place that is not free: the writable one, the read-only one */
    for (unsigned i = 0; i < T->chunks; i++) {
        const struct ng_gametab_chunk *c = &T->chunk[i];
        if (c->kind != NG_GT_DATA && c->kind != NG_GT_VALUES)
            continue;
        fresh_game();
        mem[c->at + c->bytes / 2] = 1;
        ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
        ng_gametab_status(status, sizeof status);
        EXPECT(!ng_gametab_added() && strstr(status, "neither the game's bytes"));
        mem[c->at + c->bytes / 2] = 0;
        EXPECT(as_shipped());
    }

    /* a write fails half way: everything put back */
    fresh_game();
    fail_lo = REG_SITE, fail_hi = REG_SITE + 5, fail_left = 1; /* the last piece */
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(!ng_gametab_added() && strstr(status, "all of it put back"));
    EXPECT(as_shipped());

    /* no room left for the code once NG's own two pieces have theirs */
    fresh_game();
    memset(mem + 0x8f6a800, 0x90, 0x8f6bf00 - 0x8f6a800);
    memcpy(pad_was, mem + G->pad_lo, G->pad_hi - G->pad_lo);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(!ng_gametab_added() && strstr(status, "bytes of code in the game's code padding"));
    EXPECT(as_shipped());

    /* no room even for NG's own pieces: the rows are left out, so frame generation keeps its place */
    fresh_game();
    memset(mem + 0x8f69800, 0x90, 0x8f6bf00 - 0x8f69800);
    memcpy(pad_was, mem + G->pad_lo, G->pad_hi - G->pad_lo);
    ng_gametab_launch(G, &io, STUB_BYTES, APPLY_BYTES);
    ng_gametab_status(status, sizeof status);
    EXPECT(!ng_gametab_added() && strstr(status, "frame generation keeps its place"));
    EXPECT(as_shipped());

    /* Another version of the game (an update): NG has no rows for it, so no row borrows a list there. The lists are
     * the game's run-time data and no check of them runs at play time; this, every write's byte check (above: another
     * mod's bytes) and the console's screen check are what keeps a borrowed list to the version the probe read */
    fresh_game();
    {
        struct ng_game other = *G;
        other.version = "01.003.000";
        ng_gametab_prepare(&cfg, settings);
        ng_gametab_launch(&other, &io, STUB_BYTES, APPLY_BYTES);
        ng_gametab_status(status, sizeof status);
        EXPECT(!ng_gametab_added() && strstr(status, "NG has no rows for PPSA38500 01.003.000") && !strstr(status, "game_menu_lists=") &&
               as_shipped());
    }

    /* the game was already running and has no rows: none are put in */
    fresh_game();
    ng_gametab_attach(G, &io);
    EXPECT(!ng_gametab_added() && as_shipped());
    /* ... or the text site jumps somewhere else */
    fresh_game();
    mem[TEXT_SITE] = 0xe9;
    ng_gametab_attach(G, &io);
    EXPECT(!ng_gametab_added());
}

/* Every row's member is its own switch's field (a row whose offset names another field would write that setting), and
 * the section Game TAA (ps5-mvfg's live Upscaling page): its five rows in NG's menu block in this order, all 0 at the
 * defaults (the game as before), and each one both ways with nothing of the others moving */
static void taa_rows(void)
{
    unsigned wrong = 0;
    for (unsigned i = 0; i < T->rows; i++) {
        const struct ng_switch_row *s = switch_row(T->row[i].name);
        wrong += !s || s->offset != T->row[i].offset;
    }
    EXPECT(wrong == 0);
    static const char *const taa[] = { "live_taa", "live_render", "live_output", "lod_bias", "live_keep" };
    for (unsigned i = 0; i < 5; i++) {
        const struct ng_gametab_row *r = &T->row[T->rows_base + 2 + i]; /* after Game Start's two rows, the block's first */
        EXPECT(!strcmp(r->name, taa[i]) && r->space == 1 && r->min == 0 && r->list == 0 && !r->values &&
               r->max == (i == 1 ? 2 : 1) && r->bytes == (i == 1 ? 4 : 1) && r->restart == (i == 4));
    }
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    EXPECT(!cfg.live_taa && !cfg.live_render && !cfg.live_output && !cfg.lod_bias && !cfg.live_keep);
    put_file(settings, "");
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    EXPECT(menu_word() == MB_AT);
    for (unsigned i = 0; i < 5; i++)
        EXPECT(word(taa[i]) == 0);
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    /* settings to rows: each row's word is its own setting's */
    cfg.live_render = 2;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("live_render") == 2 && word("live_taa") == 0 && word("live_output") == 0 &&
           word("lod_bias") == 0 && word("live_keep") == 0);
    cfg.live_render = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("live_render") == 0);
    /* rows to settings: one row stepped in the menu sets its own setting and line, and only that */
    for (unsigned i = 0; i < 5; i++) {
        const struct ng_cfg before = cfg;
        const uint32_t v = i == 1 ? 2 : 1;
        set_word(taa[i], v);
        EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 1);
        struct ng_cfg want = before;
        *(int32_t *)((char *)&want + switch_row(taa[i])->offset) = (int32_t)v;
        char line[40];
        snprintf(line, sizeof line, "%s=%u", taa[i], v);
        EXPECT(!memcmp(&want, &cfg, sizeof cfg) && file_has(settings, line));
    }
}

/* the whole settings file, for a compare byte for byte */
static const char *file_text(void)
{
    static char text[8192];
    FILE *f = fopen(settings, "r");
    const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = 0;
    return text;
}

/* the code's count of reset visits of a row (RESETS, gametab_caves.S attr_note): Restore Default on that row, or Restore
 * All, as the game's reset asks the row's attribute object */
static void press(const char *name, unsigned times)
{
    mem[T->resets_at + (unsigned)(row(name) - T->row)] += (uint8_t)times;
}

/* a row's default for the game's reset (struct ng_gametab_row dflt): the double in the game's image or NG's block */
static double dflt_of(const char *name)
{
    const struct ng_gametab_row *r = row(name);
    double d;
    memcpy(&d, (r->space ? blk : mem) + r->dflt, 8);
    return d;
}

/* every live row's default is the preset's value on the console, or NG's default, as the row shows it */
static int defaults_are(const struct ng_cfg *cfg, int model)
{
    struct ng_cfg d;
    ng_preset_defaults(&d, cfg->preset, model);
    for (unsigned i = 0; i < T->rows; i++) {
        const struct ng_gametab_row *r = &T->row[i];
        const int32_t v = *(const int32_t *)((const char *)&d + r->offset);
        uint32_t want = (uint32_t)v;
        for (unsigned k = 0; r->values && k <= (unsigned)r->max; k++)
            if (r->values[k] == v)
                want = k;
        if (!r->dflt || (r->space && menu_word() != MB_AT))
            continue;
        if (dflt_of(r->name) != (double)want)
            return 0;
    }
    return 1;
}

/* Restore Default (one row) and Restore All (every row) on FGNG's tab: the game resets a row to the default the loader
 * keeps in its record (the preset's on this console, or NG's); the loader counts the press and puts the row's lines
 * behind a # (all but the four Restore All keeps), so the row follows the preset or default again. Only a look the
 * game answered as a live one counts; a later run of the loader takes the counts there as they are */
static void restore_rows(void)
{
    struct ng_cfg cfg;
    char status[4096];
    ng_cfg_defaults(&cfg);
    EXPECT(T->resets_at && !memcmp(mem + T->resets_at, (uint8_t[64]){ 0 }, T->rows));
    cfg.color = 1, cfg.sharpen = 40, cfg.auto_launch = 0, cfg.web = 0, cfg.vi_ultrawide = 2;
    const char *file = "color=0\nsharpen=40\n# a comment\ncolor=1\nauto_launch=0\nweb=0\nreport=1\nvi_ultrawide=2\nweb_port=8111\n";
    put_file(settings, file);
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    EXPECT(menu_word() == MB_AT);
    built(1);
    ng_gametab_model(NG_MODEL_PRO);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 0, Restore All 0 (presses seen on FGNG's tab); 0 rows back to "
                          "the preset or default\n"));
    /* the rows' defaults: the preset's on this console (AUTO by default), NG's default elsewhere; a preset chosen or
     * another model moves them at the next tick, and they are written only when they change */
    EXPECT(defaults_are(&cfg, NG_MODEL_PRO));
    cfg.preset = 2;
    EXPECT(ng_gametab_tick(&cfg) == 0 && defaults_are(&cfg, NG_MODEL_PRO) && !defaults_are(&cfg, NG_MODEL_BASE));
    /* a later run of the loader takes the tab over with those defaults in the game (they are not this build's
     * generated ones), and leaves them as they are */
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(ng_gametab_added() && !strstr(status, "already running when the loader came") &&
           !strstr(status, "does not hold what this build writes"));
    if (strstr(status, "already running when the loader came") || strstr(status, "does not hold what this build writes"))
        printf("  a later run after row defaults: %.600s\n", status);
    ng_gametab_model(NG_MODEL_PRO);
    writes = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && writes == 0 && defaults_are(&cfg, NG_MODEL_PRO));
    ng_gametab_model(NG_MODEL_BASE);
    EXPECT(ng_gametab_tick(&cfg) == 0 && defaults_are(&cfg, NG_MODEL_BASE));
    cfg.preset = NG_DEF_preset;
    EXPECT(ng_gametab_tick(&cfg) == 0 && defaults_are(&cfg, NG_MODEL_BASE));
    writes = 0;
    EXPECT(ng_gametab_tick(&cfg) == 0 && writes == 0);
    /* a start the loader made: its patch wrote the counts as zeros, so a press before the first look counts */
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    press("sharpen", 3);
    built(1);
    const char *file1 = "color=0\n#sharpen=40\n# a comment\ncolor=1\nauto_launch=0\nweb=0\nreport=1\nvi_ultrawide=2\n"
                        "web_port=8111\n";
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), file1));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 1, Restore All 0 (presses seen on FGNG's tab); 1 rows back"));
    /* a game that is going (FGNG's hook gone): its counts are not looked at */
    const uint8_t site_was = mem[TEXT_SITE];
    mem[TEXT_SITE] = 0;
    press("vi_ultrawide", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), file1));
    mem[TEXT_SITE] = site_was;
    /* ... or a row holding a value its widget cannot give, with every count moved (as Restore All would): the file byte
     * for byte, no press counted, and the press seen before is not used up */
    const uint32_t sharpen_was = word("sharpen");
    set_word("sharpen", 1000);
    for (unsigned r = 0; r < T->rows; r++)
        mem[T->resets_at + r] += 2;
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), file1));
    for (unsigned r = 0; r < T->rows; r++)
        mem[T->resets_at + r] -= 2;
    set_word("sharpen", sharpen_was);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 1, Restore All 0 ("));
    /* the game back: that press is seen now; then Restore Default on Colour, the game writing the row's default into it:
     * both of its lines behind a #, nothing else changed, and the row's new value is no change of the player's */
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), "color=0\n#sharpen=40\n# a comment\ncolor=1\nauto_launch=0\n"
                                                              "web=0\nreport=1\n#vi_ultrawide=2\nweb_port=8111\n"));
    press("color", 1);
    set_word("color", (uint32_t)dflt_of("color"));
    char changes[160];
    ng_gametab_status(status, sizeof status);
    snprintf(changes, sizeof changes, "%.*s", (int)strcspn(strstr(status, "game_menu_changes="), "\n"),
             strstr(status, "game_menu_changes="));
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\n"
                                                              "web=0\nreport=1\n#vi_ultrawide=2\nweb_port=8111\n"));
    /* the value the game wrote is taken at once: nothing written back into the row in that tick */
    ng_gametab_status(status, sizeof status);
    EXPECT(word("color") == (uint32_t)dflt_of("color") && cfg.color == (int32_t)dflt_of("color") &&
           strstr(status, changes));
    cfg.color = 0, cfg.vi_ultrawide = 0; /* main's next read of the settings */
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("color") == 0 && word("vi_ultrawide") == 0 && cfg.color == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_changes=0 from the menu"));
    /* ... also when the game's write comes between the loader's read of the counts and of the rows: the change is
     * read first, the count at the next tick, and no line of the player's is written */
    set_word("sharpen", 7);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    press("sharpen", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0 && !file_has(settings, "sharpen=7"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_changes=0 from the menu"));
    cfg.sharpen = 7;
    /* Restore All: every row's line, but Auto-Launch, Web Settings Page, Phone Settings, Write Report and Forget
     * Graphics Changes stay */
    for (unsigned r = 0; r < T->rows; r++)
        mem[T->resets_at + r]++;
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\n"
                                                              "web=0\nreport=1\n#vi_ultrawide=2\nweb_port=8111\n"));
    /* a count of one of those alone, also one that wraps from 255 to 0, or with another row's: the game never resets
     * them (their records' flag 0x4), so it is no reset of theirs; the other row's is */
    mem[T->resets_at + (unsigned)(row("auto_launch") - T->row)] = 255;
    EXPECT(ng_gametab_tick(&cfg) == 0 && file_has(settings, "auto_launch=0") && !file_has(settings, "#auto_launch=0"));
    press("auto_launch", 1);
    EXPECT(mem[T->resets_at + (unsigned)(row("auto_launch") - T->row)] == 0 && ng_gametab_tick(&cfg) == 0);
    put_file(settings, "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\nweb=0\nreport=1\n#vi_ultrawide=2\n"
                       "web_port=8111\nsharpen=40\n");
    cfg.sharpen = 40;
    for (unsigned r = 0; r < T->rows; r++)
        if (T->row[r].keep)
            press(T->row[r].name, 1);
    press("sharpen", 1);
    set_word("sharpen", (uint32_t)dflt_of("sharpen"));
    EXPECT(ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\n"
                                                              "web=0\nreport=1\n#vi_ultrawide=2\nweb_port=8111\n#sharpen=40\n"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 5, Restore All 1 ("));
    /* the rows the game never resets: the Preset and the five (row() fails on a name that is none) */
    unsigned keeps = 0;
    for (unsigned r = 0; r < T->rows; r++)
        keeps += T->row[r].keep;
    EXPECT(keeps == 6 && row("preset")->keep && row("auto_launch")->keep && row("web")->keep && row("web_qr")->keep &&
           row("report")->keep && row("graphics_forget")->keep && !row("color")->keep);
    put_file(settings, "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\nweb=0\nreport=1\n#vi_ultrawide=2\n"
                       "web_port=8111\n");
    /* a later run of the loader while the counts are not 0 (an earlier run's presses): the rows are taken over (the
     * counts are the code's, not a difference of the code), and its first look takes them as they are */
    press("color", 2);
    const char *before = "#color=0\n#sharpen=40\n# a comment\n#color=1\nauto_launch=0\nweb=0\nreport=1\n#vi_ultrawide=2\n"
                         "web_port=8111\n";
    EXPECT(!strcmp(file_text(), before) && mem[T->resets_at + (unsigned)(row("color") - T->row)] != 0);
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(ng_gametab_added() && strstr(status, "taken over from an earlier run") &&
           strstr(status, "game_menu_restore=Restore Default 0, Restore All 0 ("));
    cfg.vi_ultrawide = 1; /* a row of the menu block kept in step */
    EXPECT(ng_gametab_tick(&cfg) == 0 && word("vi_ultrawide") == 1 && !strcmp(file_text(), before));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 0, Restore All 0 ("));
    press("color", 1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 1, Restore All 0 ("));

    /* Restore All with a preset chosen: the game writes every row's default into it, the Preset's own row aside (its
     * default is the preset chosen, and the game never resets it): the Preset's line stays, the others go behind a #,
     * and the rows take the preset's values at once */
    ng_cfg_defaults(&cfg);
    cfg.color = 3, cfg.preset = 3;
    put_file(settings, "color=3\npreset=3\n");
    menu_start(&cfg);
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_poll();
    built(1);
    ng_gametab_model(NG_MODEL_PRO);
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && menu_word() == MB_AT);
    EXPECT(dflt_of("preset") == 3.0 && dflt_of("color") != 3.0);
    for (unsigned r = 0; r < T->rows; r++) {
        press(T->row[r].name, 1);
        if (!T->row[r].keep && T->row[r].dflt)
            set_word(T->row[r].name, (uint32_t)dflt_of(T->row[r].name));
    }
    /* (more than 2 rows changed at once: that tick is left, the next takes the counts) */
    EXPECT(ng_gametab_tick(&cfg) == 0 && ng_gametab_tick(&cfg) == 0 && !strcmp(file_text(), "#color=3\npreset=3\n"));
    EXPECT(cfg.preset == 3 && word("preset") == 3 && cfg.color == (int32_t)dflt_of("color") &&
           word("color") == (uint32_t)dflt_of("color"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_restore=Restore Default 0, Restore All 1 ("));
}

/* --- FGNG Graphics over a restart (graphics_keep): a stand-in settings manager M ---
 * The holder W at the game's word, M with its tables, four containers (C1 applied, C2 pending, C3 deferred), the state
 * and the request bytes. game_update is the game's update 0x17519B0: C2 into C1 when the request byte is 1 and the
 * deferred byte 0, the request byte cleared */
#define W_AT 0xe7ca000u
#define M_AT 0xe7cb000u
static const struct ng_gametab_engine *E;
static uint8_t *mgr(uint32_t off)
{
    return mem + M_AT + off;
}
static const struct ng_gametab_keep *keep_row(const char *name, unsigned *i)
{
    for (unsigned k = 0; k < T->keeps; k++)
        if (!strcmp(T->keep[k].name, name)) {
            if (i)
                *i = k;
            return &T->keep[k];
        }
    printf("FAIL: no kept row %s\n", name);
    fails++;
    return &T->keep[0];
}
static uint32_t e1(const char *name)
{
    const struct ng_gametab_keep *k = keep_row(name, NULL);
    uint32_t w = 0;
    memcpy(&w, mgr(E->c1 + E->root + k->off), k->bytes);
    return w;
}
static void set_root(uint32_t container, const char *name, uint32_t w)
{
    const struct ng_gametab_keep *k = keep_row(name, NULL);
    memcpy(mgr(container + E->root + k->off), &w, k->bytes);
}
static void put_q(uint32_t at, uint64_t v)
{
    memcpy(mem + at, &v, 8);
}
static void manager(void)
{
    E = T->engine;
    for (unsigned i = 0; i < E->proofs; i++)
        memcpy(mem + E->proof[i].at, E->proof[i].was, E->proof[i].bytes);
    for (unsigned k = 0; k < T->keeps; k++)
        memcpy(mem + T->keep[k].record + 0x24, T->keep[k].was, 8);
    memcpy(mem + E->preset_at, E->preset_was, 4); /* the game's own start values (no PS5 preset) */
    memset(mem + W_AT, 0, 0x10);
    memset(mgr(0), 0, 0x22F8);
    put_q(E->holder, GAME_BASE + W_AT);
    put_q(W_AT, GAME_BASE + E->holder_vt);
    put_q(W_AT + 8, GAME_BASE + M_AT);
    put_q(M_AT, GAME_BASE + E->mgr_vt);
    for (unsigned c = 0; c < 3; c++) {
        const uint32_t at = c == 0 ? E->c1 : c == 1 ? E->c2 : E->c3;
        put_q(M_AT + at, GAME_BASE + E->container_vt);
        put_q(M_AT + at + E->root, GAME_BASE + E->root_vt);
    }
    *(int32_t *)mgr(E->state) = 2;
    *mgr(E->bits) = 0x18;
    set_root(E->c1, "pomquality", 1);
    set_root(E->c1, "directionalshadowquality", 0);
    set_root(E->c1, "grasslod", 0x3F800000u);
    set_root(E->c1, "shadowlongshadows", 0);
    memcpy(mgr(E->c2 + 0x10), mgr(E->c1 + 0x10), E->container_bytes - 0x10);
    const uint32_t header = 0x00090112; /* C2's header word after a menu apply (console fact 15) */
    memcpy(mgr(E->c2 + E->header), &header, 4);
    memcpy(mgr(E->c2 + E->root + E->text_from), "another string", 14);
    mem[G->live.renderer_up] = 1, mem[G->live.reset_pending] = 0, mem[G->live.in_reset] = 0;
}
static void game_update(void)
{
    if (*mgr(E->apply) == 1 && *mgr(E->deferred) == 0) {
        memcpy(mgr(E->c1 + 0x10), mgr(E->c2 + 0x10), E->root + E->text_from - 0x10);
        memcpy(mgr(E->c1 + E->root + E->text_to), mgr(E->c2 + E->root + E->text_to),
               E->container_bytes - E->root - E->text_to);
    }
    *mgr(E->apply) = 0;
}
static uint8_t m_was[0x22F8];
static void m_keep(void)
{
    memcpy(m_was, mgr(0), sizeof m_was);
}
static int m_same(void)
{
    return !memcmp(m_was, mgr(0), sizeof m_was);
}
static void keep_start(struct ng_cfg *cfg, const char *file)
{
    put_file(settings, file);
    menu_start(cfg);
    blob_takes(0, MB_AT);
    pool(80, 0, 0x90, 0x1ffff);
    manager();
    ng_gametab_poll();
    built(1);
}

/* the kept rows' lines for the black box the last ticks made (ng_gametab_said), one after another with a line end
 * each, taken out; returns how many */
static char said[8 * 440];
static unsigned said_lines(void)
{
    unsigned n = 0;
    size_t at = 0;
    said[0] = 0;
    for (char one[440]; ng_gametab_said(one, sizeof one) > 0; n++)
        at += (size_t)snprintf(said + at, sizeof said - at, "%s\n", one);
    return n;
}

/* C2 as C1 but for the container's header word and the root's string (what gx_c2_differs compares) */
static int c2_is_c1(void)
{
    for (uint32_t at = E->compare_from; at < E->container_bytes; at++) {
        if ((at >= E->header && at < E->header + 4) || (at >= E->root + E->text_from && at < E->root + E->text_to))
            continue;
        if (*mgr(E->c1 + at) != *mgr(E->c2 + at))
            return 0;
    }
    return 1;
}
static uint32_t c2_word(const struct ng_gametab_keep *k)
{
    uint32_t w = 0;
    memcpy(&w, mgr(E->c2 + E->root + k->off), k->bytes);
    return w;
}
static uint64_t c2_at(const struct ng_gametab_keep *k)
{
    return GAME_BASE + M_AT + E->c2 + E->root + k->off;
}

/* the hooks of keep_put_back: the game takes its manager (a request byte of its own) when a write fails, or once the
 * last kept row went in; another word in C2 when a write fails */
static uint64_t hook_at;
static unsigned hook_byte;
static void take_on_fail(uint64_t at)
{
    (void)at;
    *mgr(hook_byte) = 1;
}
static void take_after(uint64_t at)
{
    if (at == hook_at)
        *mgr(hook_byte) = 1;
}
static void gone_after(uint64_t at)
{
    if (at == hook_at)
        rd_fail_at = GAME_BASE + M_AT + E->apply;
}
static void none_after(uint64_t at) /* the next write in the range puts nothing in */
{
    (void)at;
    fail_part = 0, fail_keep = 1;
}
static void other_on_fail(uint64_t at)
{
    (void)at;
    const uint32_t w = 3;
    memcpy(mem + (hook_at - GAME_BASE), &w, 1);
}
static uint32_t hook_word;
static void third_on_fail(uint64_t at) /* the game writes a whole word of its own at hook_at */
{
    (void)at;
    memcpy(mem + (hook_at - GAME_BASE), &hook_word, 4);
}

/* The game held for NG's write of C2 (loader/gametab.c gx_c2_level, ng_gametab_holder), and the game's own apply as a
 * thread of its own would do it (SetSettings: C2 whole, then the request byte). The stand-in game runs only at the
 * hooks: at read number race_read of its request byte within a tick (0: never), or stopped inside its copy when the
 * hold begins (race_mid). While it is held it does nothing: what it was about to do is done when it is resumed
 * (hold_leaks: a hold that does not keep the game, which then runs at the hook all the same) */
static int held_now, hold_refuse, hold_leaks, hold_late, race_mid, race_due, race_done, race_was_held;
static unsigned holds, race_read, race_reads, c2_wr, c2_wr_unheld, c2_wr_late;
static uint8_t race_c2[0x800]; /* the pending settings the game writes */
static void race_image(void)
{
    memcpy(race_c2, mgr(E->c1), E->container_bytes);
    memcpy(race_c2 + E->header, mgr(E->c2 + E->header), 4);
    memcpy(race_c2 + E->root + E->text_from, mgr(E->c2 + E->root + E->text_from), E->text_to - E->text_from);
    race_c2[0x18] ^= 1;
    const uint32_t grass = 0x3F000000u;
    memcpy(race_c2 + E->root + keep_row("grasslod", NULL)->off, &grass, 4);
}
static void race_takes(void)
{
    memcpy(mgr(E->c2 + E->compare_from), race_c2 + E->compare_from, E->container_bytes - E->compare_from);
    *mgr(E->apply) = 1;
    race_done = 1;
}
static void race_on_read(uint64_t at)
{
    if (at != GAME_BASE + M_AT + E->apply || !race_read || ++race_reads != race_read)
        return;
    race_was_held = held_now;
    if (held_now && !hold_leaks)
        race_due = 1;
    else
        race_takes();
}
static void race_on_write(uint64_t at)
{
    if (at < GAME_BASE + M_AT + E->c2 || at >= GAME_BASE + M_AT + E->c2 + E->container_bytes)
        return;
    c2_wr++;
    c2_wr_unheld += !held_now;
    c2_wr_late += race_done;
}
static int test_held(void (*fn)(void *arg), void *arg, char *why, size_t cap)
{
    if (hold_refuse) {
        snprintf(why, cap, "the game could not be held");
        return -1;
    }
    holds++;
    if (hold_late) /* the game took its manager right before the stop reached it */
        race_takes();
    if (race_mid) { /* stopped inside its copy of C2: the first bytes are in, the request byte is not set yet */
        memcpy(mgr(E->c2 + E->compare_from), race_c2 + E->compare_from, 0x100 - E->compare_from);
        race_due = 1;
    }
    held_now = 1;
    fn(arg);
    held_now = 0;
    if (race_due)
        race_due = 0, race_takes();
    return 0;
}
/* a start with one kept line and an old C2, one look done: the next tick is the one that sets C2 to C1 */
static void race_start(struct ng_cfg *cfg, unsigned at_read, int mid)
{
    keep_start(cfg, "gfx__ps5preset=0\ngfx_pomquality=0\n");
    ng_gametab_tick(cfg);
    mgr(E->c2 + 0x300)[0] ^= 1;
    ng_gametab_tick(cfg);
    said_lines();
    race_image();
    race_read = at_read, race_mid = mid;
    race_reads = 0, race_due = race_done = race_was_held = 0, holds = c2_wr = c2_wr_unheld = c2_wr_late = 0;
    on_game_read = race_on_read, on_game_write = race_on_write;
    m_keep();
}
static void race_end(void)
{
    on_game_read = NULL, on_game_write = NULL;
    race_read = 0, race_mid = 0, hold_refuse = 0, hold_leaks = 0, hold_late = 0;
    said_lines();
}
static int c2_is_race(void)
{
    return !memcmp(mgr(E->c2 + E->compare_from), race_c2 + E->compare_from, E->container_bytes - E->compare_from);
}

/* the kept rows' apply that stops part way (loader/gametab.c gx_put_back): a write of a kept row into C2 fails at each
 * place, in each way, after the rows before it went in; then the other ways the apply stops with rows in C2 */
static void keep_put_back(struct ng_cfg *cfg)
{
    char status[4096];
    /* three rows in the table's order, each with a kept word other than this start's */
    const char *name[3] = { "directionalshadowquality", "grasslod", "pomquality" };
    const uint32_t keep[3] = { 1, 0x3F000000u, 0 }, game[3] = { 0, 0x3F800000u, 1 };
    const struct ng_gametab_keep *k[3];
    unsigned at[3];
    for (int r = 0; r < 3; r++)
        k[r] = keep_row(name[r], &at[r]);
    EXPECT(at[0] < at[1] && at[1] < at[2] && k[1]->lo <= keep[1] && k[0]->deferred && !k[1]->deferred && !k[2]->deferred);
    static const char file[] = "gfx__ps5preset=0\n"
                               "gfx_directionalshadowquality=1\ngfx_pomquality=0\ngfx_grasslod=1056964608\n";
    /* the place: 0, 1 or 2 rows in before it. The way: C2's word before the write does not answer (nothing written),
     * the write puts nothing in, all of it, or part of it (its first byte NG's) */
    for (int p = 0; p < 3; p++)
        for (int way = 0; way < 4; way++) {
            keep_start(cfg, file);
            EXPECT(said_lines() == 0);
            if (way == 0)
                rd_fail_one_at = c2_at(k[p]), rd_fail_one_n = k[p]->bytes;
            else
                fail_lo = (uint32_t)(c2_at(k[p]) - GAME_BASE), fail_hi = fail_lo + k[p]->bytes, fail_left = 1,
                fail_keep = way == 1, fail_part = way == 2 ? 8 : 1;
            ng_gametab_tick(cfg), ng_gametab_tick(cfg);
            EXPECTM(fail_left == 0 && rd_fail_one_at == 0, "place %d, way %d: the failure did not happen", p, way);
            fail_keep = 0, fail_part = 0;
            EXPECTM(*mgr(E->apply) == 0 && c2_is_c1(), "place %d, way %d: C2 is not C1 after the put back", p, way);
            char want[160];
            snprintf(want, sizeof want, "failed, after %d row%s went in", p, p == 1 ? "" : "s");
            EXPECTM(said_lines() == 1 && strstr(said, want) && !strstr(said, "not put back") &&
                       (p == 0) == !strstr(said, "the rows put back to the game's words"),
                   "place %d, way %d: %s", p, way, said);
            ng_gametab_status(status, sizeof status);
            EXPECTM(!strstr(status, "may be left") && !strstr(status, "(waiting:"), "place %d, way %d", p, way);
            /* the next tick applies all three; the game takes them */
            ng_gametab_tick(cfg);
            EXPECTM(*mgr(E->apply) == 1, "place %d, way %d: no apply after the put back", p, way);
            for (int r = 0; r < 3; r++)
                EXPECTM(c2_word(k[r]) == keep[r], "place %d, way %d, row %d", p, way, r);
            game_update();
            ng_gametab_tick(cfg);
            for (int r = 0; r < 3; r++)
                EXPECTM(e1(name[r]) == keep[r], "place %d, way %d, row %d", p, way, r);
            EXPECT(said_lines() >= 2 && strstr(said, "graphics_keep: apply 1 of this start asked for") == said &&
                   strstr(said, "graphics_keep: the game took apply 1: applied"));
        }

    /* the put back's own write fails (the last row's whole word went in and stays): that row may be left, said; at
     * the second look that finds C2 not C1 NG sets C2 to C1 (gx_c2_level), and the apply is asked for two looks on */
    keep_start(cfg, file);
    fail_lo = (uint32_t)(c2_at(k[2]) - GAME_BASE), fail_hi = fail_lo + k[2]->bytes, fail_left = 2, fail_part = 8;
    on_fail = none_after;
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    EXPECT(fail_left == 0);
    on_fail = NULL, fail_left = 0, fail_part = 0, fail_keep = 0;
    EXPECT(*mgr(E->apply) == 0 && c2_word(k[0]) == game[0] && c2_word(k[1]) == game[1] && c2_word(k[2]) == keep[2]);
    EXPECTM(said_lines() == 1 &&
           strstr(said, "failed, after 2 rows went in: Shadow Quality 0 -> 1 (reset), Grass Level of Detail 1065353216 -> 1056964608; "
                        "the apply is not asked for, 1 row of NG's not put back (the game took its settings manager, or "
                        "a read or write failed): they may stay there (failed writes at this start: 1)\n"),
           "%s", said);
    ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 0 && said_lines() == 0 && !c2_is_c1());
    ng_gametab_status(status, sizeof status);
    EXPECTM(strstr(status, "(waiting: the game's pending settings differ from its applied ones at container +") &&
           strstr(status, "; 1 row of NG's may be left in the game's pending settings (a write failed, or the game took "
                          "its settings manager meanwhile): no apply until they match its applied ones (NG sets them to "
                          "those before an apply, at most 3 times at a start)\n"),
           "%s", status);
    ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 0 && c2_is_c1());
    EXPECTM(said_lines() == 1 && strstr(said, "NG set them to the applied ones, the kept rows' apply is asked for next "
                                              "(time 1 of at most 3 at this start)\n"),
            "%s", said);
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 1 && c2_word(k[0]) == keep[0] && c2_word(k[1]) == keep[1] && c2_word(k[2]) == keep[2]);
    ng_gametab_status(status, sizeof status);
    EXPECT(!strstr(status, "may be left"));
    said_lines();
    keep_start(cfg, file);
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 1);
    ng_gametab_status(status, sizeof status);
    EXPECT(!strstr(status, "may be left"));
    said_lines();

    /* the game takes its manager when the write fails (its own apply, or a change for its device reset): nothing is
     * put back, C2 is the game's; said, and status.txt says rows may be left */
    for (int b = 0; b < 2; b++) {
        keep_start(cfg, file);
        hook_byte = b ? E->deferred : E->apply, on_fail = take_on_fail;
        fail_lo = (uint32_t)(c2_at(k[1]) - GAME_BASE), fail_hi = fail_lo + k[1]->bytes, fail_left = 1, fail_keep = 1;
        ng_gametab_tick(cfg), ng_gametab_tick(cfg);
        on_fail = NULL;
        EXPECT(c2_word(k[0]) == keep[0] && c2_word(k[1]) == game[1]); /* Shadow Quality left as it went in */
        EXPECTM(said_lines() == 1 && strstr(said, "the apply is not asked for, 2 rows of NG's not put back"), "%s", said);
        ng_gametab_status(status, sizeof status);
        EXPECT(strstr(status, "; 2 rows of NG's may be left in the game's pending settings"));
        /* its own apply takes C2 as it is (C1 = C2): nothing of NG's left. A change for its device reset leaves C2
         * as it is (the game commits C3 inside the reset): NG's row stays there for one look, status.txt says so,
         * then NG sets C2 to C1 and the apply is asked for */
        *mgr(E->deferred) = 0;
        game_update();
        ng_gametab_tick(cfg);
        ng_gametab_status(status, sizeof status);
        if (b)
            EXPECTM(strstr(status, "may be left") && *mgr(E->apply) == 0 && !c2_is_c1(), "%s", status);
        for (int n = 0; n < 3; n++)
            ng_gametab_tick(cfg);
        ng_gametab_status(status, sizeof status);
        EXPECTM(!strstr(status, "may be left"), "%s", status);
        if (b)
            EXPECTM(*mgr(E->apply) == 1 && said_lines() >= 1 && strstr(said, "NG set them to the applied ones"), "%s", said);
        said_lines();
    }
    /* another word in an earlier row's place when the write fails: not NG's, left alone */
    keep_start(cfg, file);
    hook_at = c2_at(k[0]), on_fail = other_on_fail;
    fail_lo = (uint32_t)(c2_at(k[1]) - GAME_BASE), fail_hi = fail_lo + k[1]->bytes, fail_left = 1, fail_keep = 1;
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    on_fail = NULL;
    EXPECT(c2_word(k[0]) == 3 && c2_word(k[1]) == game[1]);
    EXPECTM(said_lines() == 1 && strstr(said, "the rows put back to the game's words"), "%s", said);

    /* the failed row put back only when each byte is NG's or the game's word before: Grass Level of Detail kept at a
     * word whose low and high halves both differ from the game's, after Shadow Quality went in */
    static const char mixed[] = "gfx__ps5preset=0\ngfx_directionalshadowquality=1\ngfx_grasslod=1067030938\n";
    const uint32_t grass = 1067030938u; /* 0x3F99999A */
    /* a write that went in part way (its first 2 of 4 bytes NG's): put back, C2 is C1, the next look applies */
    keep_start(cfg, mixed);
    fail_lo = (uint32_t)(c2_at(k[1]) - GAME_BASE), fail_hi = fail_lo + 4, fail_left = 1, fail_part = 2;
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    EXPECT(fail_left == 0);
    fail_part = 0;
    EXPECT(*mgr(E->apply) == 0 && c2_is_c1() && c2_word(k[1]) == game[1]);
    EXPECTM(said_lines() == 1 && strstr(said, "the rows put back to the game's words") && !strstr(said, "left alone"),
            "%s", said);
    ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 1 && c2_word(k[0]) == keep[0] && c2_word(k[1]) == grass);
    game_update();
    ng_gametab_tick(cfg);
    said_lines();
    /* the game wrote a third word there meanwhile (none of its bytes NG's or the game's before): left alone, said */
    keep_start(cfg, mixed);
    hook_at = c2_at(k[1]), hook_word = 0x3F400000u, on_fail = third_on_fail;
    fail_lo = (uint32_t)(c2_at(k[1]) - GAME_BASE), fail_hi = fail_lo + 4, fail_left = 1, fail_keep = 1;
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    on_fail = NULL, fail_keep = 0;
    EXPECT(fail_left == 0 && *mgr(E->apply) == 0);
    EXPECTM(c2_word(k[1]) == 0x3F400000u && c2_word(k[0]) == game[0], "%#x", (unsigned)c2_word(k[1]));
    EXPECTM(said_lines() == 1 && strstr(said, "the rows put back to the game's words; the failed row left alone, the "
                                              "game wrote another word there meanwhile (failed writes at this start: 1)"),
            "%s", said);

    /* the put back works but the row's write fails at every look: 3 rounds at most, then given up for the start (no
     * more writes into the game), one line, status.txt says so; a new start of the game tries again */
    keep_start(cfg, file);
    fail_lo = (uint32_t)(c2_at(k[2]) - GAME_BASE), fail_hi = fail_lo + k[2]->bytes, fail_left = 1000, fail_keep = 1;
    for (int n = 0; n < 8; n++)
        ng_gametab_tick(cfg);
    EXPECTM(1000 - fail_left == 3, "%d tries", 1000 - fail_left);
    EXPECT(*mgr(E->apply) == 0 && c2_is_c1());
    EXPECTM(said_lines() == 2 && strstr(said, "failed, after 2 rows went in") &&
                strstr(said, "\ngraphics_keep: a row's write into the game's pending settings failed after other rows "
                             "went in, each time put back: the kept rows' apply given up for this start after 3 tries; "
                             "the rows are applied at the next game start\n"),
            "%s", said);
    const unsigned wrote = writes;
    for (int n = 0; n < 4; n++)
        ng_gametab_tick(cfg);
    EXPECT(writes == wrote && 1000 - fail_left == 3 && said_lines() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECTM(strstr(status, "apply 0 times (a row's write failed each time: given up for this start after 3 tries; the "
                           "rows are applied at the next game start)"),
            "%s", status);
    fail_left = 0, fail_keep = 0;
    ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 0);
    keep_start(cfg, file);
    ng_gametab_tick(cfg), ng_gametab_tick(cfg);
    EXPECT(*mgr(E->apply) == 1);
    game_update();
    ng_gametab_tick(cfg);
    said_lines();

    /* the game takes its manager after the last row went in, before the request byte (its own apply; a change for its
     * device reset); its request bytes do not answer; the request byte's write fails: a line each, the rows may be
     * left. No put back there (a line only) */
    for (int b = 0; b < 4; b++) {
        keep_start(cfg, file);
        hook_at = c2_at(k[2]), hook_byte = b == 1 ? E->deferred : E->apply;
        if (b < 2)
            on_game_write = take_after;
        else if (b == 2)
            on_game_write = gone_after;
        else
            fail_lo = M_AT + E->apply, fail_hi = fail_lo + 1, fail_left = 1, fail_keep = 1;
        ng_gametab_tick(cfg), ng_gametab_tick(cfg);
        on_game_write = NULL, rd_fail_at = 0, fail_left = 0, fail_keep = 0;
        for (int r = 0; r < 3; r++)
            EXPECTM(c2_word(k[r]) == keep[r], "exit %d, row %d", b, r);
        static const char *const why[4] = { "then the game took its settings manager (a request byte of its own set): "
                                            "the apply is not asked for, the rows may stay there: ",
                                            "then the game took its settings manager (a request byte of its own set): "
                                            "the apply is not asked for, the rows may stay there: ",
                                            "then the game's request bytes did not answer: the apply is not asked for, "
                                            "the rows may stay there: ",
                                            "then the write of its request byte failed: the apply is not asked for, the "
                                            "rows stay there: " };
        char want[440];
        snprintf(want, sizeof want, "graphics_keep: 3 kept rows went into the game's pending settings, %sShadow Quality "
                 "0 -> 1 (reset), Grass Level of Detail %u -> %u, Parallax Occlusion Mapping Quality 1 -> 0\n", why[b],
                 (unsigned)game[1], (unsigned)keep[1]);
        EXPECTM(said_lines() == 1 && !strcmp(said, want), "exit %d: %s", b, said);
        ng_gametab_status(status, sizeof status);
        EXPECTM(strstr(status, "; 3 rows of NG's may be left in the game's pending settings"), "exit %d", b);
        *mgr(E->deferred) = 0;
    }
    keep_start(cfg, "sharpen=40\n");
    said_lines();
}

static void keep_graphics(void)
{
    struct ng_cfg cfg;
    char status[4096];
    ng_cfg_defaults(&cfg);
    EXPECT(NG_DEF_graphics_keep == 1 && T->keep && T->keeps == 55 && T->engine);
    /* the table: lower-case names, a range each, deferred rows as the game's list, the records of the rows it resets */
    unsigned i;
    EXPECT(keep_row("pomquality", &i)->off == 0x130 && T->keep[i].bytes == 4 && !T->keep[i].deferred && T->keep[i].reset);
    EXPECT(keep_row("directionalshadowquality", &i)->off == 0x4C && T->keep[i].deferred && !T->keep[i].reset &&
           T->keep[i].lo == 0 && T->keep[i].hi == 3);
    /* a float row's range ends at the highest word float arithmetic gives its top step (tools/gen_gametab.py
     * float_top_word): 0.5 + 9 * 0.1 is 0x3FB33334 or 0x3FB33335, 1.4 itself 0x3FB33333 */
    EXPECT(keep_row("grasslod", &i)->type == 7 && T->keep[i].lo == 0x3F000000u && T->keep[i].hi == 0x3FB33335u);
    EXPECT(keep_row("shadowlongshadows", &i)->bytes == 1 && T->keep[i].record == 0xAB76AE5);
    unsigned deferred = 0, reset = 0;
    for (unsigned k = 0; k < T->keeps; k++)
        deferred += T->keep[k].deferred, reset += T->keep[k].reset;
    EXPECT(deferred == 23 && reset == 38);
    /* the place that decides the start values is one of the PS5 preset's lines, with its bytes (both preset patches) */
    {
        unsigned found = 0;
        for (unsigned p = 0; p < NG_GTA6_PATCH_COUNT; p++)
            for (unsigned l = 0; l < ng_gta6_patch[p].lines; l++) {
                const struct ng_patch_line *pl = &ng_gta6_patch[p].line[l];
                if (pl->at == T->engine->preset_at)
                    found += pl->bytes == 4 && !memcmp(pl->was, T->engine->preset_was, 4) &&
                             !memcmp(pl->now, T->engine->preset_now, 4) &&
                             (!strcmp(ng_gta6_patch[p].id, "ps5-preset") || !strcmp(ng_gta6_patch[p].id, "ps5-preset-taa"));
            }
        EXPECT(found == 2);
    }
#define MARK "gfx__ps5preset=0\n"

    /* no line: nothing written into the game, ever, with the Settings menu closed */
    keep_start(&cfg, "sharpen=40\n");
    m_keep();
    for (int k = 0; k < 4; k++)
        EXPECT(ng_gametab_tick(&cfg) == 0);
    EXPECT(m_same());
    EXPECT(said_lines() == 0); /* and nothing for the black box */
    for (unsigned k = 0; k < T->keeps; k++)
        EXPECT(!memcmp(mem + T->keep[k].record + 0x24, T->keep[k].was, 8));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=0 rows off this start's game value; apply 0 times (nothing to apply)"));
    EXPECT(strstr(status, "game_menu_graphics=on"));
    /* Restore on the tab gives this start's value: while the Settings menu is open the records of the rows the game
     * resets hold it; the game's bytes again when it closes */
    pool(80, 5, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && m_same());
    {
        uint64_t raw;
        memcpy(&raw, mem + keep_row("pomquality", NULL)->record + 0x24, 8);
        EXPECT(raw == 1);
        double d;
        memcpy(&d, mem + keep_row("grasslod", NULL)->record + 0x24, 8);
        EXPECT(d == 1.0);
        EXPECT(!memcmp(mem + keep_row("directionalshadowquality", NULL)->record + 0x24,
                       keep_row("directionalshadowquality", NULL)->was, 8)); /* the game never resets it */
    }
    pool(80, 0, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    for (unsigned k = 0; k < T->keeps; k++)
        EXPECT(!memcmp(mem + T->keep[k].record + 0x24, T->keep[k].was, 8));
    /* ... a record that holds another's bytes is left alone and said; with the tab off nothing is written */
    const uint32_t pom_rec = keep_row("pomquality", NULL)->record + 0x24;
    mem[pom_rec + 7] = 0x55;
    pool(80, 5, 0x90, 0x1ffff);
    EXPECT(ng_gametab_tick(&cfg) == 0 && mem[pom_rec] == keep_row("pomquality", NULL)->was[0] && mem[pom_rec + 7] == 0x55);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "(a record not as NG read it was left alone)"));
    mem[pom_rec + 7] = keep_row("pomquality", NULL)->was[7];
#ifdef NG_DEBUG_BUILD /* menu_graphics is the debug build's switch */
    keep_start(&cfg, "sharpen=40\n");
    cfg.menu_graphics = 0;
    ng_gametab_tick(&cfg);
    pool(80, 5, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_graphics=off"));
    for (unsigned k = 0; k < T->keeps; k++)
        EXPECT(!memcmp(mem + T->keep[k].record + 0x24, T->keep[k].was, 8));
    ng_cfg_defaults(&cfg);
#endif

    /* a kept line: applied once the manager is idle on two ticks: C2's word, then the request byte */
    keep_start(&cfg, MARK "gfx_pomquality=0\nsharpen=40\n");
    EXPECT(ng_gametab_tick(&cfg) == 0 && *mgr(E->apply) == 0); /* the values taken; idle once */
    EXPECT(said_lines() == 0);
    EXPECT(ng_gametab_tick(&cfg) == 0 && *mgr(E->apply) == 1 && mem[G->live.reset_pending] == 0);
    uint32_t c2w;
    memcpy(&c2w, mgr(E->c2 + E->root + 0x130), 4);
    EXPECT(c2w == 0 && e1("pomquality") == 1);
    /* the black box (tester row B5-31: a game that ended after rows were raised, and no line told NG's apply at the
     * start from the game's own in the menu): NG's apply is one line when its request byte went in, with each row's
     * word the game had and the kept one */
    EXPECT(said_lines() == 1 &&
           !strcmp(said, "graphics_keep: apply 1 of this start asked for (the kept rows into the game's pending settings, "
                         "then its request byte): Parallax Occlusion Mapping Quality 1 -> 0\n"));
    EXPECT(ng_gametab_tick(&cfg) == 0); /* the game has not run its update yet: nothing more */
    EXPECT(said_lines() == 0);
    game_update();
    EXPECT(ng_gametab_tick(&cfg) == 0 && e1("pomquality") == 0 && file_has(settings, "gfx_pomquality=0"));
    EXPECT(said_lines() == 1 && !strcmp(said, "graphics_keep: the game took apply 1: applied\n")); /* no reset for this row */
    EXPECT(ng_gametab_tick(&cfg) == 0 && said_lines() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=1 row off this start's game value: Parallax Occlusion Mapping Quality 0; "
                          "apply 1 time (applied), 0 device resets asked"));
    /* the game sets it back by itself (a sign-out): set again, at most 3 times */
    for (int k = 0; k < 5; k++) {
        set_root(E->c1, "pomquality", 1);
        set_root(E->c2, "pomquality", 1);
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        game_update();
        ng_gametab_tick(&cfg);
    }
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 4 times") && strstr(status, "3 set back by the game and set again"));
    /* ... each of them a line, and what the game took. Lines nobody took meanwhile: the first 6 wait, the next one that
     * finds room says how many did not */
    EXPECT(said_lines() == 6 &&
           strstr(said, "graphics_keep: apply 2 of this start asked for (the kept rows into the game's pending settings, "
                        "then its request byte): Parallax Occlusion Mapping Quality 1 -> 0; the game had set them back\n"
                        "graphics_keep: the game took apply 2: applied\n") == said &&
           strstr(said, "graphics_keep: the game took apply 4: applied\n") && !strstr(said, "not said"));
    set_gword(1, gword(1) + 1); /* the player sets the row to 2 on FGNG Graphics: kept, said */
    set_root(E->c1, "pomquality", 2);
    set_root(E->c2, "pomquality", 2);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(file_has(settings, "gfx_pomquality=2"));
    EXPECT(said_lines() == 1 &&
           !strcmp(said, "graphics_keep: 1 change of the player's on FGNG Graphics kept for the next starts (this start's "
                         "game value -> the new one): Parallax Occlusion Mapping Quality 1 -> 2\n"));

    /* ... more lines than wait at once (nobody took them over an apply and 3 set-backs): the first 6 stay, and the
     * next line that finds room says how many were not said */
    keep_start(&cfg, MARK "gfx_pomquality=0\nsharpen=40\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    game_update();
    ng_gametab_tick(&cfg);
    for (int k = 0; k < 3; k++) {
        set_root(E->c1, "pomquality", 1);
        set_root(E->c2, "pomquality", 1);
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        game_update();
        ng_gametab_tick(&cfg);
    }
    EXPECT(said_lines() == 6 && strstr(said, "graphics_keep: apply 1 of this start asked for") == said &&
           strstr(said, "the game took apply 3: applied\n") && !strstr(said, "apply 4") && !strstr(said, "not said"));
    set_gword(1, gword(1) + 1);
    set_root(E->c1, "pomquality", 3);
    set_root(E->c2, "pomquality", 3);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(said_lines() == 1 &&
           !strcmp(said, "graphics_keep: 1 change of the player's on FGNG Graphics kept for the next starts (this start's "
                         "game value -> the new one): Parallax Occlusion Mapping Quality 1 -> 3 (2 lines before it not "
                         "said)\n"));
    /* a new start: lines of the one before that nobody took are not this start's */
    set_gword(1, gword(1) + 1);
    set_root(E->c1, "pomquality", 2);
    set_root(E->c2, "pomquality", 2);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    keep_start(&cfg, "sharpen=40\n");
    EXPECT(said_lines() == 0);

    /* a kept row's write into C2 fails after another went in (the review: with no line, "no apply line" did not mean
     * NG wrote nothing): one line with the rows in before it and the row that failed, not again while the same fails
     * at each tick; the apply is not asked for */
    {
        unsigned first = 0, second = 0;
        const struct ng_gametab_keep *ks = keep_row("directionalshadowquality", &first),
                                     *kp = keep_row("pomquality", &second);
        EXPECT(first < second); /* the apply writes the rows in the table's order */
        /* the first row fails: nothing went in, the tick tries again at each tick; one line */
        keep_start(&cfg, MARK "gfx_pomquality=0\ngfx_directionalshadowquality=1\nsharpen=40\n");
        fail_lo = M_AT + E->c2 + E->root + ks->off, fail_hi = fail_lo + ks->bytes, fail_left = 1000, fail_keep = 1;
        const unsigned tried = (unsigned)fail_left;
        for (int k = 0; k < 6; k++)
            ng_gametab_tick(&cfg);
        EXPECT(tried - (unsigned)fail_left >= 3 && *mgr(E->apply) == 0);
        EXPECT(said_lines() == 1 &&
               !strcmp(said, "graphics_keep: the write of the kept row Shadow Quality into the game's pending settings "
                             "failed, after 0 rows went in; the apply is not asked for (failed writes at this start: 1)\n"));
        /* ... and once the write goes in, the apply is asked for */
        fail_left = 0;
        ng_gametab_tick(&cfg);
        EXPECT(*mgr(E->apply) == 1 && c2_word(ks) == 1 && c2_word(kp) == 0);
        /* the second fails after the first went in: Shadow Quality is put back to C2's word before NG's write, so C2
         * equals C1 again (before, it stayed in C2 and NG waited for "the game's pending settings differ" for the rest
         * of the start) */
        keep_start(&cfg, MARK "gfx_pomquality=0\ngfx_directionalshadowquality=1\nsharpen=40\n");
        fail_lo = M_AT + E->c2 + E->root + kp->off, fail_hi = fail_lo + kp->bytes, fail_left = 1000, fail_keep = 1;
        for (int k = 0; k < 5; k++)
            ng_gametab_tick(&cfg);
        EXPECT(*mgr(E->apply) == 0 && c2_word(ks) == 0 && c2_is_c1()); /* nothing of NG's in C2, nothing asked */
        /* the same at each look, then given up for this start after 3 (keep_put_back): one line more */
        EXPECT(said_lines() == 2 &&
               strstr(said, "graphics_keep: the write of the kept row Parallax Occlusion Mapping Quality into the game's "
                            "pending settings failed, after 1 row went in: Shadow Quality 0 -> 1") == said &&
               strstr(said, "; the apply is not asked for, the rows put back to the game's words (failed writes at this "
                            "start: 1)\n") &&
               strstr(said, "given up for this start after 3 tries"));
        for (int k = 0; k < 5; k++)
            ng_gametab_tick(&cfg);
        EXPECT(*mgr(E->apply) == 0 && said_lines() == 0 && c2_is_c1());
        ng_gametab_status(status, sizeof status);
        EXPECT(!strstr(status, "may be left") && !strstr(status, "(waiting:"));
        fail_left = 0, fail_keep = 0;
        keep_start(&cfg, MARK "gfx_pomquality=0\ngfx_directionalshadowquality=1\nsharpen=40\n");
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        EXPECT(*mgr(E->apply) == 1 && c2_word(ks) == 1 && c2_word(kp) == 0); /* the next start applies both */
        game_update();
        ng_gametab_tick(&cfg);
        EXPECT(e1("directionalshadowquality") == 1 && e1("pomquality") == 0);
        keep_start(&cfg, "sharpen=40\n");
        EXPECT(said_lines() == 0);
    }
    keep_put_back(&cfg);

    /* not idle, each said in status.txt: a request byte set, C2 not C1, the Settings menu open, a row pool not as NG
     * reads it (the menu may be open): no write */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    ng_gametab_tick(&cfg); /* this start's values taken */
    *mgr(E->deferred) = 1;
    memcpy(mgr(E->c3 + 0x10), mgr(E->c1 + 0x10), E->container_bytes - 0x10);
    set_root(E->c3, "motionblur", 1); /* tester row 91: four rows applied at once, one of them only inside the reset */
    set_root(E->c3, "pomquality", 3);
    set_root(E->c3, "rtlocalshadows", 2);
    m_keep();
    EXPECT(said_lines() == 0);
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 0 times (waiting: the game is applying settings of its own)"));
    EXPECT(strstr(status, "; 1 kept line not applied yet (the game still has its own value there); apply 0 times"));
    /* the black box: the game's own change that waits for its device reset, once, with the rows that differ; no apply
     * of NG's in it */
    EXPECT(said_lines() == 1 &&
           !strcmp(said, "graphics: the game holds a change of its own for its device reset (NG wrote none of it); 3 FGNG "
                         "Graphics rows differ from the applied ones: Motion Blur 0 -> 1 (reset), Parallax Occlusion "
                         "Mapping Quality 1 -> 3, Ray-Traced Local Shadows 0 -> 2\n"));
    /* C2 not C1 with no request byte set (console, 2026-12-14: the game's pending settings stayed old for a whole
     * start, at container +0x18 first, and two kept rows waited until the player changed a row in the menu): old
     * ones, which the game does not read before it writes them anew. One look waits, the second sets C2 to C1, from
     * the first byte that differs to the last in each part and nothing else in the manager; the header word and the
     * root's string stay C2's own */
    *mgr(E->deferred) = 0;
    mgr(E->c2 + 0x18)[0] ^= 1;
    mgr(E->c2 + 0x300)[0] ^= 1;
    set_root(E->c2, "grasslod", 0x3F000000u); /* a setting the apply of such a C2 would set back */
    m_keep();
    ng_gametab_tick(&cfg); /* the rows back from the third container's words: a change of the game's is read */
    ng_gametab_tick(&cfg);
    EXPECT(m_same() && said_lines() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 0 times (waiting: the game's pending settings differ from its applied ones at container "
                          "+0x18)"));
    /* a look that finds the settings not loaded in between: the two looks are counted anew after it */
    *mgr(E->bits) &= (uint8_t)~8;
    ng_gametab_tick(&cfg);
    *mgr(E->bits) |= 8;
    ng_gametab_tick(&cfg);
    EXPECT(m_same() && said_lines() == 0);
    ng_gametab_tick(&cfg);
    EXPECT(c2_is_c1() && *mgr(E->apply) == 0);
    EXPECT(!memcmp(mgr(E->c2 + E->root + E->text_from), "another string", 14) &&
           !memcmp(mgr(E->c2 + E->header), "\x12\x01\x09\x00", 4));
    memcpy(m_was + E->c2 + E->compare_from, mgr(E->c2 + E->compare_from), E->container_bytes - E->compare_from);
    EXPECT(m_same());
    EXPECTM(said_lines() == 1 &&
            !strcmp(said, "graphics_keep: the game's pending settings differed from its applied ones at container +0x18 "
                          "with no apply asked for (old ones: the game writes them only for an apply of its own that is "
                          "not for its device reset); NG set them to the applied ones, the kept rows' apply is asked for "
                          "next (time 1 of at most 3 at this start)\n"),
            "%s", said);
    pool(80, 5, 0x90, 0x1ffff);
    m_keep();
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 0 times (waiting: the Settings menu is open)"));
    pool(80, 0, 0x90, 0x12345);
    m_keep();
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 0 times (waiting: the game's row pool is not as NG reads it"));
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1);
    game_update();
    ng_gametab_tick(&cfg);
    EXPECT(e1("pomquality") == 0 && e1("grasslod") == 0x3F800000u); /* the kept row in, no other setting set back */
    said_lines();
    /* C2 old again after each time: set to C1 at most 3 times at a start, then NG waits and writes no more */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    ng_gametab_tick(&cfg);
    for (int n = 0; n < 3; n++) {
        mgr(E->c2 + 0x300)[0] ^= 1;
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        EXPECTM(c2_is_c1() && *mgr(E->apply) == 0, "time %d", n);
    }
    EXPECT(said_lines() == 3 && strstr(said, "(time 3 of at most 3 at this start)\n"));
    mgr(E->c2 + 0x300)[0] ^= 1;
    m_keep();
    for (int k = 0; k < 4; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same() && said_lines() == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 0 times (waiting: the game's pending settings differ from its applied ones at container "
                          "+0x300)"));
    /* no kept line: an old C2 is left as it is (NG writes nothing into the manager then) */
    keep_start(&cfg, "sharpen=40\n");
    mgr(E->c2 + 0x300)[0] ^= 1;
    m_keep();
    for (int k = 0; k < 4; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same() && said_lines() == 0);
    /* a request byte set before the look: NG waits for the game's own apply and holds nothing */
    race_start(&cfg, 0, 0);
    *mgr(E->apply) = 1;
    m_keep();
    ng_gametab_tick(&cfg);
    EXPECT(m_same() && holds == 0 && said_lines() == 0);
    *mgr(E->apply) = 0;
    race_end();
    /* C2 is set to C1 only with the game held: every write of it, and nothing but C2 is written */
    race_start(&cfg, 0, 0);
    ng_gametab_tick(&cfg);
    EXPECT(holds == 1 && c2_wr >= 1 && c2_wr_unheld == 0 && c2_is_c1() && *mgr(E->apply) == 0);
    EXPECT(said_lines() == 1 && strstr(said, "NG set them to the applied ones"));
    race_end();
    /* the game takes its manager (C2 whole, then its request byte) right after the look's read of the request byte,
     * before the hold: gx_c2_level's own check, with the game held, finds the byte set and nothing is written */
    race_start(&cfg, 1, 0);
    ng_gametab_tick(&cfg);
    EXPECT(race_done && !race_was_held && holds == 1 && c2_wr == 0 && c2_is_race() && *mgr(E->apply) == 1);
    EXPECTM(said_lines() == 1 &&
            strstr(said, "the game took its settings manager meanwhile (a request byte of its own set), NG wrote no more "
                         "(time 1 of at most 3 at this start)\n"), "%s", said);
    race_end();
    /* the game is about to take its manager between NG's check of the request bytes and NG's first write (the race
     * that was open before: NG's bytes went over the game's new ones). The game is held there, so it writes only once
     * NG is done: no byte of C2 is written after the game's, C2 is the game's whole, and its apply loses nothing */
    race_start(&cfg, 2, 0);
    ng_gametab_tick(&cfg);
    EXPECT(race_done && race_was_held && holds == 1 && c2_wr >= 1 && c2_wr_unheld == 0 && c2_wr_late == 0);
    EXPECT(c2_is_race() && *mgr(E->apply) == 1);
    m_keep();
    ng_gametab_tick(&cfg);
    EXPECT(m_same() && c2_wr_late == 0);
    game_update();
    EXPECT(e1("grasslod") == 0x3F000000u && c2_is_c1());
    race_end();
    /* ... and at the read after NG's writes the same: held, the byte reads 0, and the game writes after NG */
    race_start(&cfg, 3, 0);
    ng_gametab_tick(&cfg);
    EXPECT(race_done && race_was_held && c2_wr_late == 0 && c2_is_race() && *mgr(E->apply) == 1);
    EXPECT(said_lines() == 1 && strstr(said, "NG set them to the applied ones"));
    race_end();
    /* the hold stops the game inside its copy of C2, the request byte not set yet: C2 is no longer what the look read,
     * so NG writes nothing, and the game ends its copy with nothing of NG's in it */
    race_start(&cfg, 0, 1);
    ng_gametab_tick(&cfg);
    EXPECT(race_done && holds == 1 && c2_wr == 0 && c2_is_race() && *mgr(E->apply) == 1);
    EXPECTM(said_lines() == 1 &&
            strstr(said, "the game is writing them (they changed since NG's look), NG wrote nothing (time 1 of at most 3 "
                         "at this start)\n"), "%s", said);
    race_end();
    /* a game that cannot be held: nothing is written, said with the reason, and tried at most 3 times at a start */
    race_start(&cfg, 0, 0);
    hold_refuse = 1;
    for (int k = 0; k < 8; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same() && holds == 0 && c2_wr == 0);
    EXPECTM(said_lines() == 3 &&
            strstr(said, "the game could not be held for NG's write (the game could not be held), NG wrote nothing, tried "
                         "again at a later look (time 1 of at most 3 at this start)\n") &&
            strstr(said, "NG wrote nothing, not tried again at this start (time 3 of at most 3 at this start)\n"),
            "%s", said);
    race_end();
    /* ... and so with no way to hold it at all */
    race_start(&cfg, 0, 0);
    ng_gametab_holder(NULL);
    ng_gametab_tick(&cfg);
    ng_gametab_holder(test_held);
    EXPECT(m_same() && holds == 0 && said_lines() == 1 &&
           strstr(said, "the game could not be held for NG's write (there is no way to hold it), NG wrote nothing"));
    race_end();
    /* a hold that does not keep the game: it takes its manager right after NG's check of the request bytes, NG's
     * bytes go over the game's, and the read of the request bytes after the writes says so */
    race_start(&cfg, 2, 0);
    hold_leaks = 1;
    ng_gametab_tick(&cfg);
    EXPECT(race_done && race_was_held && holds == 1 && c2_wr >= 1 && *mgr(E->apply) == 1);
    EXPECTM(said_lines() == 1 &&
            strstr(said, "the game took its settings manager meanwhile (a request byte of its own set), NG wrote no more "
                         "(time 1 of at most 3 at this start)\n"), "%s", said);
    race_end();
    /* The kept rows' own writes and NG's request byte (gx_rows_apply) are made with the game held too: after C2 is set
     * to C1, the apply two looks on holds the game once more, and no byte of C2 is written with it running */
    race_start(&cfg, 0, 0);
    ng_gametab_tick(&cfg);
    EXPECT(holds == 1 && *mgr(E->apply) == 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(holds == 2 && c2_wr_unheld == 0 && *mgr(E->apply) == 1 && !race_done);
    EXPECT(said_lines() == 2 && strstr(said, "apply 1 of this start asked for"));
    race_end();
    /* ... that hold stops the game inside its copy of C2, its request byte not set yet: C2 is not C1 now, so NG writes
     * no row and asks for no apply (the game's update would take a C2 half written); the game ends its copy and its
     * own apply runs with nothing of NG's in it */
    race_start(&cfg, 0, 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(holds == 1 && *mgr(E->apply) == 0);
    c2_wr = 0, race_mid = 1;
    ng_gametab_tick(&cfg);
    EXPECT(holds == 2 && c2_wr == 0 && race_done && c2_is_race() && *mgr(E->apply) == 1);
    race_mid = 0;
    game_update();
    EXPECT(e1("grasslod") == 0x3F000000u && e1("pomquality") != 0);
    race_end();
    /* ... the game takes its manager (C2 whole, its request byte) between the look and the hold: nothing of NG's is
     * written */
    race_start(&cfg, 0, 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    c2_wr = 0, hold_late = 1;
    ng_gametab_tick(&cfg);
    EXPECT(holds == 2 && c2_wr == 0 && race_done && c2_is_race() && *mgr(E->apply) == 1);
    race_end();
    /* ... a game that cannot be held then: the rows and the request byte are written with it running, as before */
    race_start(&cfg, 0, 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    hold_refuse = 1;
    ng_gametab_tick(&cfg);
    EXPECT(holds == 1 && c2_wr_unheld >= 1 && *mgr(E->apply) == 1);
    game_update();
    EXPECT(e1("pomquality") == 0);
    race_end();
    /* ... nor while the pool's pointer does not answer */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    rd_fail_at = GAME_BASE + T->pool_at;
    m_keep();
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    rd_fail_at = 0;
    EXPECT(m_same());
    /* ... a pool not made yet is a closed menu */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    no_pool();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1);

    /* out of range: refused, said, not written */
    keep_start(&cfg, MARK "gfx_pomquality=9\ngfx_grasslod=1073741824\n");
    m_keep();
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    EXPECT(m_same());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "lines refused (out of the row's range): gfx_grasslod, gfx_pomquality") ||
           strstr(status, "lines refused (out of the row's range): gfx_pomquality, gfx_grasslod"));
    /* Grass Level of Detail at its top step as the slider's own arithmetic may leave it, 0x3FB33334 (a word above 1.4's
     * own): in the row's range, applied as any kept line. Before, the range ended at 0x3FB33333: such a top step was
     * not taken as the player's, and a line of it was refused. Two words more are out of the range still */
    keep_start(&cfg, MARK "gfx_grasslod=1068708660\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(*mgr(E->apply) == 1 && !strstr(status, "lines refused"));
    said_lines();
    keep_start(&cfg, MARK "gfx_grasslod=1068708662\n");
    m_keep();
    for (int k = 0; k < 3; k++)
        ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(m_same() && strstr(status, "lines refused (out of the row's range): gfx_grasslod"));

    /* a settings.txt of 8 KiB or more: read up to its last whole line, as the settings are, and said */
    {
        static char big[10000];
        snprintf(big, sizeof big, MARK "gfx_pomquality=0\n#");
        memset(big + strlen(big), 'x', 9000);
        strcat(big, "\n");
        keep_start(&cfg, big);
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(*mgr(E->apply) == 1 && strstr(status, "; settings.txt is 8 KiB or more: new rows cannot be kept"));
        /* ... and lines kept at other start values whose mark cannot be set to this start's there: applied all the same,
         * and said */
        memcpy(big, "gfx__ps5preset=1", 16);
        keep_start(&cfg, big);
        ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
        ng_gametab_status(status, sizeof status);
        EXPECT(*mgr(E->apply) == 1 && strstr(status, "0 times kept for a start with other graphics") &&
               strstr(status, "settings.txt could NOT be written"));
    }

    /* a deferred row: the device reset asked for once the game took the apply, so the reset builds with the new value;
     * not in the tick of the request byte */
    keep_start(&cfg, MARK "gfx_directionalshadowquality=2\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1 && mem[G->live.reset_pending] == 0);
    EXPECT(said_lines() == 1 && strstr(said, "apply 1 of this start asked for") &&
           strstr(said, "request byte): Shadow Quality 0 -> 2 (reset)\n")); /* marked: applied only inside the reset */
    ng_gametab_tick(&cfg);
    EXPECT(mem[G->live.reset_pending] == 0 && said_lines() == 0);
    game_update();
    ng_gametab_tick(&cfg);
    EXPECT(e1("directionalshadowquality") == 2 && mem[G->live.reset_pending] == 1);
    EXPECT(said_lines() == 2 &&
           !strcmp(said, "graphics_keep: the game took apply 1: applied; its device reset is asked for next\n"
                         "graphics_keep: the game's device reset asked for: it builds with the kept rows the game applies "
                         "only inside it (apply 1)\n"));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "apply 1 time (applied), 1 device reset asked (0 more done by a reset of the game's)"));
    /* ... with the renderer not up yet: asked once it is */
    keep_start(&cfg, MARK "gfx_directionalshadowquality=2\n");
    mem[G->live.renderer_up] = 0;
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    game_update();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(mem[G->live.reset_pending] == 0);
    EXPECT(said_lines() == 2 && strstr(said, "the game took apply 1: applied; its device reset is asked for next\n") &&
           !strstr(said, "device reset asked for:"));
    mem[G->live.renderer_up] = 1;
    ng_gametab_tick(&cfg);
    EXPECT(mem[G->live.reset_pending] == 1);
    EXPECT(said_lines() == 1 && strstr(said, "graphics_keep: the game's device reset asked for:") == said);
    /* ... a reset already running when the game took the apply: it comes after the apply, no other asked */
    keep_start(&cfg, MARK "gfx_directionalshadowquality=2\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    mem[G->live.in_reset] = 1;
    game_update();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(mem[G->live.reset_pending] == 0 && strstr(status, "0 device resets asked (1 more done by a reset of the game's)"));
    EXPECT(said_lines() == 3 &&
           strstr(said, "graphics_keep: a device reset of the game's is asked for or runs already: it builds with the kept "
                        "rows the game applies only inside it, NG asks for none (apply 1)\n"));
    mem[G->live.in_reset] = 0;
    /* a row the game does not take from NG's apply: no reset for it, not applied again at this start, said */
    keep_start(&cfg, MARK "gfx_directionalshadowquality=2\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    game_update();
    set_root(E->c1, "directionalshadowquality", 0);
    set_root(E->c2, "directionalshadowquality", 0);
    for (int k = 0; k < 6; k++)
        ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(*mgr(E->apply) == 0 && mem[G->live.reset_pending] == 0 &&
           strstr(status, "apply 1 time (applied, 1 row not taken by the game), 0 device resets asked") &&
           strstr(status, "1 not taken by the game (not applied again at this start: Shadow Quality)") &&
           file_has(settings, "gfx_directionalshadowquality=2"));
    EXPECT(said_lines() == 2 && strstr(said, "graphics_keep: the game took apply 1: applied, 1 row not taken by the game\n") &&
           !strstr(said, "device reset"));

    /* learning: only after a build of the Graphics page, on two equal reads; back at this start's value forgets */
    keep_start(&cfg, "sharpen=40\n");
    ng_gametab_tick(&cfg);
    set_root(E->c1, "shadowlongshadows", 1); /* the game's own change, no page built: not taken */
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!file_has(settings, "gfx_shadowlongshadows=1"));
    set_root(E->c1, "shadowlongshadows", 0);
    ng_gametab_tick(&cfg);
    set_gword(1, gword(1) + 1); /* FGNG Graphics built: the player's */
    set_root(E->c1, "shadowlongshadows", 1);
    set_root(E->c2, "shadowlongshadows", 1);
    ng_gametab_tick(&cfg);
    EXPECT(!file_has(settings, "gfx_shadowlongshadows=1"));
    EXPECT(said_lines() == 0); /* the game's own change, and the player's read once: no line */
    ng_gametab_tick(&cfg);
    EXPECT(!strcmp(file_text(), "sharpen=40\n" MARK "gfx_shadowlongshadows=1\n"));
    EXPECT(said_lines() == 1 &&
           !strcmp(said, "graphics_keep: 1 change of the player's on FGNG Graphics kept for the next starts (this start's "
                         "game value -> the new one): Long Shadows 0 -> 1\n"));
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg); /* settled */
    set_gword(1, gword(1) + 1);
    set_root(E->c1, "shadowlongshadows", 0); /* Restore Default: this start's value */
    set_root(E->c2, "shadowlongshadows", 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!strcmp(file_text(), "sharpen=40\n" MARK));
    EXPECT(said_lines() == 1 && !strcmp(said, "graphics_keep: 1 row of FGNG Graphics back at this start's game value, no "
                                              "longer kept: Long Shadows 0\n"));
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    /* ... a word out of the row's range, or the page's counter dropping (a game that is closing), is not the player's */
    set_gword(1, gword(1) + 1);
    set_root(E->c1, "pomquality", 9);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!file_has(settings, "gfx_pomquality=9"));
    set_root(E->c1, "pomquality", 1);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    set_gword(1, 0);
    set_root(E->c1, "pomquality", 2);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!file_has(settings, "gfx_pomquality=2"));
    set_root(E->c1, "pomquality", 1);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    /* ... a change the game applies on the leave, read after the menu was seen closed once: still the player's */
    set_gword(1, gword(1) + 1);
    pool(80, 5, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg);
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg);
    set_root(E->c1, "pomquality", 3);
    set_root(E->c2, "pomquality", 3);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(file_has(settings, "gfx_pomquality=3"));
    /* ... from the deferred container while a deferred change waits for the reset */
    set_gword(1, gword(1) + 1);
    *mgr(E->deferred) = 1;
    memcpy(mgr(E->c3 + 0x10), mgr(E->c1 + 0x10), E->container_bytes - 0x10);
    set_root(E->c3, "directionalshadowquality", 3);
    said_lines();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(file_has(settings, "gfx_directionalshadowquality=3"));
    EXPECT(said_lines() == 2 &&
           !strcmp(said, "graphics: the game holds a change of its own for its device reset (NG wrote none of it); 1 FGNG "
                         "Graphics row differs from the applied ones: Shadow Quality 0 -> 3 (reset)\n"
                         "graphics_keep: 1 change of the player's on FGNG Graphics kept for the next starts (this start's "
                         "game value -> the new one): Shadow Quality 0 -> 3 (reset)\n"));
    *mgr(E->deferred) = 0;
    set_root(E->c1, "directionalshadowquality", 3);
    set_root(E->c2, "directionalshadowquality", 3);
    ng_gametab_tick(&cfg);
    /* ... a change of Graphics (PS5 Pro) within a start changes nothing of this start: the lines and the records stay */
    cfg.graphics = cfg.graphics == 2 ? 1 : 2;
    pool(80, 5, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    {
        uint64_t raw;
        memcpy(&raw, mem + pom_rec, 8);
        EXPECT(raw == 1 && file_has(settings, "gfx_directionalshadowquality=3") && file_has(settings, "gfx_pomquality=3"));
    }
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg);
    ng_cfg_defaults(&cfg);

    /* a line is the player's value: a start with the PS5 preset in, or out, where the lines were kept with the other
     * (or with no mark) keeps them and applies them; the mark is set to this start's first, the line as it was */
    keep_start(&cfg, "gfx__ps5preset=1\ngfx_pomquality=0\nsharpen=40\n");
    ng_gametab_tick(&cfg);
    EXPECT(!strcmp(file_text(), "gfx__ps5preset=0\ngfx_pomquality=0\nsharpen=40\n"));
    ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "1 times kept for a start with other graphics than when they were kept, 0 times all forgotten "
                          "by Forget Graphics Changes"));
    game_update();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(e1("pomquality") == 0 && *mgr(E->apply) == 0 && file_has(settings, "gfx_pomquality=0"));
    keep_start(&cfg, "gfx_pomquality=0\nsharpen=40\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!strcmp(file_text(), "gfx_pomquality=0\nsharpen=40\ngfx__ps5preset=0\n") && *mgr(E->apply) == 1);
    /* ... back the other way: the same */
    keep_start(&cfg, "gfx__ps5preset=0\ngfx_pomquality=0\nsharpen=40\n");
    memcpy(mem + E->preset_at, E->preset_now, 4);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1 && !strcmp(file_text(), "gfx__ps5preset=1\ngfx_pomquality=0\nsharpen=40\n"));
    /* ... a line at this start's own value stays and is not applied: the manager is left alone */
    keep_start(&cfg, "gfx__ps5preset=1\ngfx_pomquality=1\nsharpen=40\n"); /* 1: manager()'s start value */
    m_keep();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(m_same() && !strcmp(file_text(), "gfx__ps5preset=0\ngfx_pomquality=1\nsharpen=40\n"));
    keep_start(&cfg, "gfx__ps5preset=1\ngfx_pomquality=0\nsharpen=40\n");
    memcpy(mem + E->preset_at, E->preset_now, 4);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(*mgr(E->apply) == 1 && file_has(settings, "gfx_pomquality=0"));
    /* ... and a line learned at such a start carries its mark */
    keep_start(&cfg, "sharpen=40\n");
    memcpy(mem + E->preset_at, E->preset_now, 4);
    ng_gametab_tick(&cfg);
    set_gword(1, gword(1) + 1);
    set_root(E->c1, "pomquality", 2);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(!strcmp(file_text(), "sharpen=40\ngfx__ps5preset=1\ngfx_pomquality=2\n"));
    /* Forget Graphics Changes: every gfx_ line out, the mark with them, every other line as it was; the count is of the
     * rows' lines. A file with none is not written; one of 8 KiB or more cannot be: -1, as it was */
    put_file(settings, "gfx__ps5preset=1\ngfx_pomquality=0\n#gfx_grasslod=3\nsharpen=40\n gfx_shadowlongshadows = 1\n");
    EXPECT(ng_gametab_forget(settings) == 2 && !strcmp(file_text(), "#gfx_grasslod=3\nsharpen=40\n"));
    EXPECT(ng_gametab_forget(settings) == 0 && !strcmp(file_text(), "#gfx_grasslod=3\nsharpen=40\n"));
    {
        static char big[10000];
        snprintf(big, sizeof big, MARK "gfx_pomquality=0\n#");
        memset(big + strlen(big), 'x', 9000);
        strcat(big, "\n");
        put_file(settings, big);
        EXPECT(ng_gametab_forget(settings) == -1 && file_has(settings, "gfx_pomquality=0"));
    }
    /* ... in a running start before its apply: nothing is applied, and the status counts it */
    keep_start(&cfg, "gfx__ps5preset=0\ngfx_pomquality=0\nsharpen=40\n");
    m_keep();
    EXPECT(ng_gametab_forget(settings) == 1);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(m_same() && !strcmp(file_text(), "sharpen=40\n") &&
           strstr(status, "3 times all forgotten by Forget Graphics Changes"));
    /* ... the row turned On (loader/main.c forget_step: ng_gametab_forget_step, its blackbox.txt line and notification):
     * the setting back to 0 in the file and in cfg, the lines out, every other line as it was; one change is one, not
     * "1 changes"; with none a note that says so. The status counts a Forget with no line too (the times the row was
     * turned On), as it does today. A file that cannot be written: nothing forgotten, said once, not again at the next
     * tick for the same file. After a Forget the file says 0: the next tick has nothing to do, the row shows Off */
    {
        struct ng_cfg fc;
        struct ng_once once = { 0 };
        char bb[160], note[160];
        ng_gametab_status(status, sizeof status);
        const char *const times_at = strstr(status, " times all forgotten");
        unsigned times = 0;
        if (times_at) {
            const char *n = times_at;
            while (n > status && n[-1] >= '0' && n[-1] <= '9')
                n--;
            times = (unsigned)atoi(n);
        }
        static const struct { const char *text, *after, *bb, *note; } cases[] = {
            { "graphics_forget=1\nsharpen=40\ngfx__ps5preset=1\ngfx_pomquality=0\n#fov=120\ngfx_grasslod=3\n gfx_hair = 1\n",
              "graphics_forget=0\nsharpen=40\n#fov=120\n",
              "graphics_forget: 3 FGNG Graphics lines forgotten: the next game start has the game's own values",
              "FGNG Graphics: 3 changes forgotten. The next game start has the game's own values." },
            { "sharpen=40\ngraphics_forget=1\ngfx_pomquality=0\n", "sharpen=40\ngraphics_forget=0\n",
              "graphics_forget: 1 FGNG Graphics line forgotten: the next game start has the game's own values",
              "FGNG Graphics: 1 change forgotten. The next game start has the game's own values." },
            { "graphics_forget=1\nsharpen=40\n", "graphics_forget=0\nsharpen=40\n",
              "graphics_forget: 0 FGNG Graphics lines forgotten: the next game start has the game's own values",
              "FGNG Graphics: no change was kept. Nothing to forget." },
        };
        for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
            put_file(settings, cases[k].text);
            memset(&once, 0, sizeof once);
            ng_settings_load(settings, &fc, NG_MODEL_PRO);
            bb[0] = note[0] = 0;
            EXPECT(NG_SW(&fc, graphics_forget) == 1);
            EXPECT(ng_gametab_forget_step(&fc, settings, &once, bb, sizeof bb, note, sizeof note) == 1);
            EXPECT(fc.graphics_forget == 0 && once.stuck == 0 && !strcmp(file_text(), cases[k].after));
            EXPECT(!strcmp(bb, cases[k].bb) && !strcmp(note, cases[k].note));
            if (strcmp(bb, cases[k].bb) || strcmp(note, cases[k].note) || strcmp(file_text(), cases[k].after))
                printf("  forget %u: file \"%s\", bb \"%s\", note \"%s\"\n", k, file_text(), bb, note);
            /* the next tick: the file says 0, nothing to do, no second note */
            ng_settings_load(settings, &fc, NG_MODEL_PRO);
            bb[0] = note[0] = 0;
            EXPECT(NG_SW(&fc, graphics_forget) == 0 &&
                   ng_gametab_forget_step(&fc, settings, &once, bb, sizeof bb, note, sizeof note) == 0 && !bb[0] && !note[0]);
        }
        /* each of the three counted, the one with no line too (the owner's question: a Forget with nothing kept is a
         * "time all forgotten" today) */
        ng_gametab_status(status, sizeof status);
        EXPECT(times && strstr(status, " times all forgotten"));
        {
            char want[40];
            snprintf(want, sizeof want, "%u times all forgotten", times + 3);
            EXPECT(strstr(status, want) != NULL);
        }
        /* the file cannot be written (8 KiB or more): nothing forgotten, said once; the same file at the next ticks
         * asks for nothing more, even with the setting still 1 in it */
        {
            static char big[10000];
            snprintf(big, sizeof big, "graphics_forget=1\ngfx_pomquality=0\n#");
            memset(big + strlen(big), 'x', 9000);
            strcat(big, "\n");
            put_file(settings, big);
            memset(&once, 0, sizeof once);
            memset(&fc, 0, sizeof fc);
            fc.graphics_forget = 1;
            EXPECT(ng_gametab_forget_step(&fc, settings, &once, bb, sizeof bb, note, sizeof note) == 1 && once.stuck == 1);
            EXPECT(!strcmp(bb, "graphics_forget: settings.txt could NOT be written: the FGNG Graphics lines stay") &&
                   !strcmp(note, "Forget Graphics Changes: the settings file could not be written. Nothing was forgotten."));
            EXPECT(file_has(settings, "gfx_pomquality=0") && file_has(settings, "graphics_forget=1"));
            for (int tick = 0; tick < 3; tick++) {
                fc.graphics_forget = 1;
                bb[0] = note[0] = 0;
                EXPECT(ng_gametab_forget_step(&fc, settings, &once, bb, sizeof bb, note, sizeof note) == 0 && !bb[0] &&
                       !note[0]);
            }
            EXPECT(file_has(settings, "gfx_pomquality=0"));
        }
    }
    /* ... after it: the game keeps the value it took, the next start has its own */
    keep_start(&cfg, "gfx__ps5preset=0\ngfx_pomquality=0\nsharpen=40\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    game_update();
    ng_gametab_tick(&cfg);
    EXPECT(e1("pomquality") == 0 && ng_gametab_forget(settings) == 1);
    m_keep();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(m_same() && e1("pomquality") == 0 && !strcmp(file_text(), "sharpen=40\n"));
    keep_start(&cfg, "sharpen=40\n");
    m_keep();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(m_same() && e1("pomquality") == 1);

    /* ... bytes there that are neither: refused */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    mem[E->preset_at] ^= 1;
    m_keep();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(m_same() && strstr(status, "game_graphics_kept=refused: the game's code at 0x3f71ee0 is neither as the game "
                                      "ships it nor as the PS5 preset writes it"));
    mem[E->preset_at] ^= 1;

    /* a later run of the loader in a running start: a row at its line's value may be the earlier run's apply, so its
     * start value is not known: its line is never forgotten in this run and its record keeps the game's bytes */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    game_update();
    ng_gametab_tick(&cfg);
    EXPECT(e1("pomquality") == 0);
    ng_gametab_attach(G, &io);
    EXPECT(ng_gametab_added());
    ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=0 rows off this start's game value; taken over from an earlier run: this "
                          "start's values not known for 1 row"));
    pool(80, 5, 0x90, 0x1ffff);
    set_root(E->c1, "pomquality", 1);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(file_has(settings, "gfx_pomquality=1") && !memcmp(mem + pom_rec, keep_row("pomquality", NULL)->was, 8));
    set_root(E->c1, "pomquality", 0);
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(file_has(settings, "gfx_pomquality=0"));
    pool(80, 0, 0x90, 0x1ffff);
    ng_gametab_tick(&cfg);

    /* a table not as NG read it: refused, nothing written; graphics_keep=0: off */
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    put_q(M_AT, GAME_BASE + E->mgr_vt + 8);
    m_keep();
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    EXPECT(m_same());
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=refused: the holder at 0xe76f510 or its manager is not the class NG read; "
                          "nothing written"));
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    mem[E->proof[0].at] ^= 1;
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=refused: the game's code at 0x17519de is not as NG read it") &&
           *mgr(E->apply) == 0);
    keep_start(&cfg, MARK "gfx_pomquality=0\n");
    cfg.graphics_keep = 0;
    ng_gametab_tick(&cfg), ng_gametab_tick(&cfg), ng_gametab_tick(&cfg);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_graphics_kept=off (graphics_keep=0)") && *mgr(E->apply) == 0);
#undef MARK
    memset(mem + W_AT, 0, 0x10);
    memset(mem + E->holder, 0, 8);
    memset(mem + E->preset_at, 0, 4);
}

/* --- a row's second description while its change waits for the next start (ng_gametab_wait_texts) --- */
static const char *waiting[2];
static int waits_of(const char *name)
{
    for (unsigned i = 0; i < 2; i++)
        if (waiting[i] && !strcmp(waiting[i], name))
            return 1;
    return 0;
}

static void wait_texts(void)
{
    struct ng_cfg cfg;
    char status[16384];
    ng_cfg_defaults(&cfg);
    put_file(settings, "");
    menu_start(&cfg);
    const struct ng_gametab_row *img = NULL, *blr = NULL;
    for (unsigned i = 0; i < T->rows; i++) {
        const struct ng_gametab_row *r = &T->row[i];
        if (r->wait_text && !r->space && !img)
            img = r;
        if (r->wait_text && r->space && !blr)
            blr = r;
    }
    EXPECT(img && blr);
    if (!img || !blr)
        return;
    waiting[0] = img->name, waiting[1] = blr->name;
    /* NG's menu block not live: the second descriptions are not there, nothing is written */
    unsigned w = writes;
    EXPECT(!ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 0 && writes == w);

    menu_live();
    built(1);
    EXPECT(ng_gametab_tick(&cfg) == 0);
    const uint64_t own_i = GAME_BASE + img->desc_text, own_b = MB_AT + blr->desc_text;
    uint8_t *const ip = mem + img->desc_ptr, *const bp = blk + blr->desc_ptr;
    uint64_t v;
    memcpy(&v, ip, 8);
    EXPECT(v == own_i);
    memcpy(&v, bp, 8);
    EXPECT(v == own_b);
    EXPECT(strstr((const char *)blk + img->wait_text, "* Changed: waits for the next game start.") &&
           strstr((const char *)blk + blr->wait_text, "* Changed: waits for the next game start."));

    /* both rows wait: their text objects point at the second description */
    EXPECT(ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 2);
    memcpy(&v, ip, 8);
    EXPECT(v == MB_AT + img->wait_text);
    memcpy(&v, bp, 8);
    EXPECT(v == MB_AT + blr->wait_text);
    EXPECT(!ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 0);
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "game_menu_wait_texts=2 rows show that their change waits for the next start; 2 moves, 0 refused\n"));

    /* a later run of the loader while both show their second descriptions: the rows taken over, with that state */
    writes = 0;
    ng_gametab_attach(G, &io);
    ng_gametab_status(status, sizeof status);
    EXPECT(ng_gametab_added() && writes == 0 && strstr(status, "game_menu_block=live at") &&
           strstr(status, "taken over from an earlier run"));
    EXPECT(strstr(status, "game_menu_wait_texts=2 rows show that their change waits for the next start; 0 moves, 0 refused\n"));
    EXPECT(!ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 0 && writes == 0);
    /* ... and one row's text object at another row's second description, in either space: not what this build leaves.
     * The image's row: the rows not taken over; the block's row: the block's rows not taken over */
    {
        const uint64_t wrong_i = MB_AT + blr->wait_text, wrong_b = MB_AT + img->wait_text, second_i = MB_AT + img->wait_text,
                       second_b = MB_AT + blr->wait_text;
        memcpy(ip, &wrong_i, 8);
        ng_gametab_attach(G, &io);
        EXPECT(!ng_gametab_added() && writes == 0);
        memcpy(ip, &own_i, 8);
        memcpy(bp, &wrong_b, 8);
        ng_gametab_attach(G, &io);
        ng_gametab_status(status, sizeof status);
        EXPECT(ng_gametab_added() && writes == 0 && strstr(status, "does not hold what this build writes there"));
        /* the block not taken over (a byte aside) while the image's row points into it: refused */
        memcpy(ip, &second_i, 8);
        memcpy(bp, &second_b, 8);
        blk[T->menu_objects + 3] ^= 1;
        ng_gametab_attach(G, &io);
        ng_gametab_status(status, sizeof status);
        EXPECT(!ng_gametab_added() && writes == 0 && strstr(status, "game_menu=not added: refused: the text object of "
                                                                     "the row ") &&
               strstr(status, "points into NG's menu block, which is not taken over\n"));
        blk[T->menu_objects + 3] ^= 1;
        /* the image's row at its own description, the block's at its second: taken over, each as it shows; the image's
         * row is then moved as it waits */
        memcpy(ip, &own_i, 8);
        ng_gametab_attach(G, &io);
        ng_gametab_status(status, sizeof status);
        EXPECT(ng_gametab_added() && strstr(status, "game_menu_wait_texts=1 rows show"));
        EXPECT(ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 1);
        memcpy(&v, ip, 8);
        EXPECT(v == second_i && writes == 1);
    }

    /* back as the game runs: their own descriptions again */
    waiting[0] = waiting[1] = NULL;
    EXPECT(ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 2);
    memcpy(&v, ip, 8);
    EXPECT(v == own_i);
    memcpy(&v, bp, 8);
    EXPECT(v == own_b);

    /* a text object that holds neither of the row's strings: left alone, not tried again until the row asks for its own */
    const uint64_t other = GAME_BASE + 0x123450;
    memcpy(ip, &other, 8);
    waiting[0] = img->name;
    w = writes;
    EXPECT(ng_gametab_wait_due(waits_of) && ng_gametab_wait_texts(waits_of) == 0 && writes == w);
    memcpy(&v, ip, 8);
    EXPECT(v == other && !ng_gametab_wait_due(waits_of));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "1 refused, the last: ") && strstr(status, "neither of its descriptions"));
    memcpy(ip, &own_i, 8);
    waiting[0] = NULL;
    EXPECT(!ng_gametab_wait_due(waits_of)); /* shown as wanted: the refusal forgotten */
    waiting[0] = img->name;
    EXPECT(ng_gametab_wait_due(waits_of));

    /* the game could not be held: not tried again until the row asks for the other */
    ng_gametab_wait_refused(waits_of, "the game could not be held");
    EXPECT(!ng_gametab_wait_due(waits_of));
    ng_gametab_status(status, sizeof status);
    EXPECT(strstr(status, "2 refused, the last: the game could not be held\n"));
    memcpy(&v, ip, 8);
    EXPECT(v == own_i);
    waiting[0] = NULL;
}

int main(int argc, char **argv)
{
    snprintf(dir, sizeof dir, "%s", argc > 1 ? argv[1] : "/tmp/ng_gametab_test");
    mkdir(dir, 0777);
    snprintf(settings, sizeof settings, "%s/settings.txt", dir);
    mem_bytes = 0xe7d0000u;
    mem = calloc(1, mem_bytes);
    pad_was = malloc(G->pad_hi - G->pad_lo);
    ng_gametab_holder(test_held);
    if (!mem || !pad_was) {
        printf("FAILED gametab_test: no memory for the stand-in game\n");
        return 1;
    }
    /* the page words in the image: each image row's record (2), the tab and the register piece; the block's rows carry
     * their page in the block (FGNG's own page only) */
    EXPECT(T->rows > 0 && T->pages == 2 * T->rows_base + 2 && T->page_own != T->page_display && T->page_display == 0x8cb118f1);
    happy_path();
    menu_turns();
    menu_sync();
    menu_block();
    taa_rows();
    restore_rows();
    keep_graphics();
    other_padding();
    display_route();
    graphics_route();
    pause_image();
    pause_pictures();
    pause_from_and_scale();
    refusals();
    wait_texts();
    free(mem);
    free(pad_was);
    printf("%s gametab_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
