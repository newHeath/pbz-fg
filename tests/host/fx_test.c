/* fx_test.c - the L3+R3 effect's fix (core/fx.c) against a stand-in game: its objects and descriptor heap in memory,
 * its mappings in a table the fake sceKernelVirtualQuery answers from, a fake clock and a fake GPU.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The stand-in game is laid out as the console showed the game (work/reports/descfx/fxchain-console-720.txt): four
 * globals, each a pointer to a view whose texture object is 8 bytes on (render-size colour and mask, output-size colour
 * and mask), each texture object with its base, size and descriptor-heap entry, the render-size entries 18 entries
 * after the output-size ones, and the effect's state byte in a table two indices pick from.
 *
 * First the pure sums (the image's bytes, the format's texel size). Then the gate: with the images at the start's
 * size, or the game's reset asked for, nothing of the game's is read. Then ps5-mvfg's two fixes, each rule on its own:
 * the copies of the output-size entry re-pointed to their own set's render-size entry (and nothing else touched), when
 * the checks run (after a reset whatever the effect's state, at a start of the effect, twice a second while it is on,
 * never with it off and nothing new), what is refused (sizes equal, another format, a global that is 0 or names no
 * view, an object that is not a texture), a reset that changes bases and entries while the objects stay; then the
 * colour image's own memory put in at a flip that saw the GPU done or with the effect off a second, put back before a
 * reset of NG's (at once, or after a second without such a flip), at once for the game's own reset, kept after a reset
 * not seen coming, released when the game mapped the addresses again, and left alone where the game has no memory to
 * spare, and with the switch fx_memory 0. Last, what held the game's flip for 18 to 24 s at the effect's first start
 * on the testers' base PS5s (a walk of all the game's mappings, about 1.9 ms each): a game with 12,000 more mappings
 * and a system that takes 2 ms to answer for one. No flip of any test here asks the system about more than
 * QUERIES_A_FLIP mappings, and the stand-in system cannot be asked for "the next mapping" at all.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../common/ng_live.h"
#include "../../core/fx.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

/* --- the stand-in game --- */
#define ARENA_BYTES  0x10000u
#define HEAP_BYTES   0x100000u
/* the game's data, from the arena (the "image base"): the four globals, the two tables, the reset byte, the effect's
 * state (its table's first entry's byte, 0x38 bytes an entry) and the two indices */
#define G_RC         0x1000u                  /* render-size colour */
#define G_OC         0x1040u                  /* output-size colour */
#define G_RM         0x1080u                  /* render-size mask */
#define G_OM         0x10c0u                  /* output-size mask */
#define VT_TEXTURE   0x2000u
#define VT_VIEW      0x2100u
#define PENDING      0x2200u
#define STATE        0x2310u
#define STEP         0x38u
#define INDEX0       0x2400u
#define INDEX1       0x2404u
/* the game's objects: a view of each image, and its texture object */
#define V_RC 0x3200u
#define V_OC 0x3240u
#define V_RM 0x3280u
#define V_OM 0x32c0u
#define T_RC 0x3000u
#define T_OC 0x3100u
#define T_RM 0x3400u
#define T_OM 0x3500u
#define IMG          0x500012340000ull        /* the colour image's addresses (never read: only mapped) */
#define IMG_OUT      0x500056780000ull        /* the output-size one's */
#define IMG_M        0x5000abcd0000ull        /* the mask's, and its output-size one's */
#define IMG_MOUT     0x5000ef010000ull
#define ORIG         0x10000000ull            /* the game's direct memory under the colour image */
#define ALIAS_AT     0x600000000000ull        /* another mapping of the same memory: the colour tables */
#define W 1280u
#define H 720u
#define DATA         (10ull * 6ull * 0x10000ull) /* 1280 x 720 RGBA8 in 64 KiB pages of 128 x 128 */
#define LEN          (DATA + 0x10000ull)          /* and its keys, 4 x 8 KiB in one page */
#define FILL_AT      (IMG + LEN)                  /* w.filler more mappings of 64 KiB, back to back after the image's */
#define FILL_ORIG    0x80000000ull
/* the mappings one flip may ask the system about. The most any flip here asks is printed with the test's last line;
 * the walk asked about every mapping of the game, 9,500 to 12,800 on the consoles */
#define QUERIES_A_FLIP 64

struct map {
    uint64_t start, end, offset;
    int32_t prot, mtype;
    uint32_t bits;
};

static struct world {
    uint8_t *arena, *heap;
    struct map maps[16];
    int nmaps;
    uint64_t t;           /* the fake clock, in ms (hz 1000) */
    int caught;           /* what caught_up answers */
    int queries, allocs, temp_maps, fixed_maps, unmaps, releases, flushes, waits;
    uint64_t zeroed, next_phys, released_bytes;
    int no_room;
    int filler;           /* mappings after the image's (FILL_AT) */
    uint64_t query_ms;    /* what the system takes to answer for one mapping, on the fake clock */
    uint64_t caught_ms;   /* ... and what the wait for the GPU takes */
} w;
static int most_queries;  /* the most mappings one flip asked about, over the whole test */

static int map_find(uint64_t at)
{
    for (int i = 0; i < w.nmaps; i++)
        if (w.maps[i].start <= at && at < w.maps[i].end)
            return i;
    return -1;
}

static void map_add(uint64_t start, uint64_t end, uint64_t offset, int32_t prot, int32_t mtype, uint32_t bits)
{
    w.maps[w.nmaps++] = (struct map){ start, end, offset, prot, mtype, bits };
}

static int f_query(void *ctx, uint64_t at, struct ng_fx_vq *q)
{
    (void)ctx;
    w.queries++;
    w.t += w.query_ms;
    const int best = map_find(at);
    if (best < 0 && w.filler && at >= FILL_AT && at < FILL_AT + (uint64_t)w.filler * 0x10000ull) {
        memset(q, 0, sizeof *q);
        q->start = at & ~0xffffull, q->end = q->start + 0x10000ull, q->offset = FILL_ORIG + (q->start - FILL_AT);
        q->prot = 0x33, q->mtype = 12, q->bits = NG_FX_DIRECT;
        return 0;
    }
    if (best < 0)
        return -1;
    memset(q, 0, sizeof *q);
    q->start = w.maps[best].start, q->end = w.maps[best].end, q->offset = w.maps[best].offset;
    q->prot = w.maps[best].prot, q->mtype = w.maps[best].mtype, q->bits = w.maps[best].bits;
    return 0;
}

static int32_t f_alloc(void *ctx, uint64_t bytes, int32_t type, int64_t *phys)
{
    (void)ctx;
    (void)type;
    if (w.no_room)
        return NG_FX_NO_ROOM;
    w.allocs++;
    *phys = (int64_t)(0x40000000ull + w.next_phys);
    w.next_phys += bytes;
    return 0;
}

static int32_t f_map(void *ctx, uint64_t *at, uint64_t bytes, int32_t prot, int fixed, int64_t phys)
{
    (void)ctx;
    (void)prot;
    if (!fixed) {
        w.temp_maps++;
        *at = 0x700000000000ull;
        return 0;
    }
    w.fixed_maps++;
    const int i = map_find(*at);
    if (i < 0 || w.maps[i].start != *at || w.maps[i].end != *at + bytes)
        return -1; /* the stand-in maps only over a whole mapping */
    w.maps[i].offset = (uint64_t)phys;
    return 0;
}

static int32_t f_unmap(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    (void)at;
    (void)bytes;
    w.unmaps++;
    return 0;
}

static int32_t f_release(void *ctx, int64_t phys, uint64_t bytes)
{
    (void)ctx;
    (void)phys;
    w.releases++;
    w.released_bytes += bytes;
    return 0;
}

static void f_zero(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    (void)at;
    w.zeroed += bytes;
}

static void f_flush(void *ctx, uint64_t at, uint64_t bytes)
{
    (void)ctx;
    (void)at;
    (void)bytes;
    w.flushes++;
}

static uint64_t f_now(void *ctx)
{
    (void)ctx;
    return w.t;
}

static int f_caught(void *ctx)
{
    (void)ctx;
    if (w.caught >= 0)
        w.waits++;
    w.t += w.caught_ms;
    return w.caught;
}

static const struct ng_fx_env env = { 0, 1000, f_query, f_alloc, f_map, f_unmap, f_release, f_zero, f_flush, f_now, f_caught };

static struct ng_fx_block places;
static struct ng_fx st;
static struct ng_fx_report rep;
static struct ng_fx_in in;

#define A(off) ((uint64_t)(uintptr_t)(w.arena + (off)))
#define HEAP(off) ((uint64_t)(uintptr_t)(w.heap + (off)))
static void put64(uint64_t at, uint64_t v) { memcpy((void *)(uintptr_t)at, &v, 8); }
static void put32(uint64_t at, uint32_t v) { memcpy((void *)(uintptr_t)at, &v, 4); }

/* a T#: word 0 the base >> 8, the format in word 1, the compression keys' address in words 6 and 7 */
static void tsharp(uint64_t at, uint64_t base, uint32_t format, uint64_t meta, uint32_t tag)
{
    const uint64_t m = meta >> 8;
    const uint32_t t[8] = { (uint32_t)(base >> 8), format << 20 | 0x5, tag, 0x90000000u, 0, 0, (uint32_t)(m & 0xff) << 24,
                            (uint32_t)(m >> 8) };
    memcpy((void *)(uintptr_t)at, t, 32);
}

/* a texture object at arena offset `off`: its table, base, size (format byte above), heap entry */
static void texture(uint32_t off, uint64_t base, uint32_t width, uint32_t height, uint32_t format_byte, uint64_t entry)
{
    put64(A(off), A(VT_TEXTURE));
    put64(A(off) + 0x18, base);
    put64(A(off) + 0x38, (uint64_t)(width | height << 16) | (uint64_t)(1u | format_byte << 24) << 32);
    put64(A(off) + 0x78, entry);
}

/* a view at arena offset `off` of the texture object at `tex`, and the global at `global` naming it */
static void view(uint32_t global, uint32_t off, uint32_t tex)
{
    put64(A(off), A(VT_VIEW));
    put64(A(off) + 8, A(tex));
    put64(A(global), A(off));
}

/* the effect's state: on or off in entry `entry` of the game's table, the two indices naming that entry */
static void effect(int on)
{
    w.arena[STATE] = (uint8_t)on;
    w.arena[STATE + STEP] = (uint8_t)on;
}

/* the heap: the output-size entries (mask, colour), then the render-size ones 18 entries on, as on the console */
#define EOM 0x8000u
#define EO  0x8020u
#define ERM 0x8240u
#define ER  0x8260u
#define COPY1 0x20000u
#define COPY2 0x40000u
#define ORPHAN 0x60000u
#define META (IMG + DATA)

/* the images' T#s at heap offset `at` and `at` + 0x240 for the given bases (a reset gives new ones) */
static void entries(uint32_t eo, uint32_t er, uint32_t eom, uint32_t erm, uint64_t img, uint64_t img_out)
{
    tsharp(HEAP(er), img, 56, img + DATA, 0x11);
    tsharp(HEAP(eo), img_out, 56, 0, 0x22);
    tsharp(HEAP(erm), IMG_M, 14, 0, 0x33);
    tsharp(HEAP(eom), IMG_MOUT, 14, 0, 0x44);
}

/* a game at 720p with the effect on: the output-size pair at 1440p, two descriptor sets holding a copy of the colour's
 * output-size entry each with their render-size entry near, one copy without */
static void fresh(void)
{
    memset(w.arena, 0, ARENA_BYTES);
    memset(w.heap, 0, HEAP_BYTES);
    uint8_t *const arena = w.arena, *const heap = w.heap;
    memset(&w, 0, sizeof w);
    w.arena = arena, w.heap = heap;
    w.t = 10000;
    w.caught = 1;
    map_add(A(0), A(ARENA_BYTES), 0, 3, 0, 1);
    map_add(HEAP(0), HEAP(HEAP_BYTES), 0x20000000ull, 0x33, 12, NG_FX_DIRECT);
    map_add(IMG, IMG + LEN, ORIG, 0x32, 12, NG_FX_DIRECT);
    map_add(ALIAS_AT, ALIAS_AT + 0x20000, ORIG + 0x30000, 0x32, 12, NG_FX_DIRECT); /* the colour tables */
    texture(T_RC, IMG, W, H, 0x1c, HEAP(ER));
    texture(T_OC, IMG_OUT, 2560, 1440, 0x1c, HEAP(EO));
    texture(T_RM, IMG_M, W, H, 0x31, HEAP(ERM));
    texture(T_OM, IMG_MOUT, 2560, 1440, 0x31, HEAP(EOM));
    view(G_RC, V_RC, T_RC);
    view(G_OC, V_OC, T_OC);
    view(G_RM, V_RM, T_RM);
    view(G_OM, V_OM, T_OM);
    put32(A(INDEX0), 0);
    put32(A(INDEX1), 1);
    effect(1);
    entries(EO, ER, EOM, ERM, IMG, IMG_OUT);
    memcpy(w.heap + COPY1, w.heap + EO, 32);
    memcpy(w.heap + COPY1 + 64, w.heap + ER, 16); /* set 1's render-size entry, two on */
    memcpy(w.heap + COPY2, w.heap + EO, 32);
    memcpy(w.heap + COPY2 - 96, w.heap + ER, 16); /* set 2's, three before */
    memcpy(w.heap + ORPHAN, w.heap + EO, 32);     /* no render-size entry within 256 */

    memset(&places, 0, sizeof places);
    places.base = A(0);
    places.render[0] = G_RC, places.render[1] = G_RM, places.output[0] = G_OC, places.output[1] = G_OM;
    places.vt_texture = VT_TEXTURE, places.vt_view = VT_VIEW, places.reset_pending = PENDING;
    places.state = STATE, places.state_index[0] = INDEX0, places.state_index[1] = INDEX1, places.state_step = STEP;
    places.view_texture = 8, places.tex_base = 0x18, places.tex_size = 0x38, places.tex_entry = 0x78, places.mtype = 12;
    ng_fx_init(&st, &rep);
    in = (struct ng_fx_in){ &places, NG_LIVE_THIRD, NG_LIVE_THIRD, 3, 0, 0, 1, 0 };
}

static void flip(void)
{
    const int asked = w.queries;
    ng_fx_flip(&st, &env, &in, &rep);
    if (w.queries - asked > most_queries)
        most_queries = w.queries - asked;
    w.t += 25; /* 40 frames a second */
}

static void flips(int n)
{
    for (int i = 0; i < n; i++)
        flip();
}

static uint64_t offset_at(uint64_t at)
{
    const int i = map_find(at);
    return i < 0 ? ~0ull : w.maps[i].offset + (at - w.maps[i].start);
}

static void test_sums(void)
{
    EXPECT(ng_fx_image_bytes(IMG, W, H, 4, META) == LEN);
    EXPECT(ng_fx_image_bytes(IMG, 1920, 1080, 4, IMG + 15ull * 9 * 0x10000) == 15ull * 9 * 0x10000 + 0x10000);
    EXPECT(ng_fx_image_bytes(IMG, W, H, 2, META) == 0);                 /* not 4 bytes a texel */
    EXPECT(ng_fx_image_bytes(IMG + 0x100, W, H, 4, META) == 0);         /* not on a page */
    EXPECT(ng_fx_image_bytes(IMG, W, H, 4, IMG + 0x1000) == 0);         /* keys inside the texels */
    EXPECT(ng_fx_image_bytes(IMG, W, H, 4, 0) == 0);                    /* no keys */
    EXPECT(ng_fx_image_bytes(IMG, W, H, 4, IMG + (65ull << 20)) == 0);  /* keys too far */
    EXPECT(ng_fx_format_bytes(56) == 4 && ng_fx_format_bytes(0) == 0 && ng_fx_format_bytes(1) == 1 &&
           ng_fx_format_bytes(14) == 2 && ng_fx_format_bytes(77) == 16 && ng_fx_format_bytes(72) == 0);
}

static void test_gate(void)
{
    fresh();
    in.applied = in.want = 0; /* the start's size: nothing read */
    flips(10);
    EXPECT(rep.gate == NG_FX_AS_STARTED && w.queries == 0 && rep.checks == 0 && rep.mem_state == NG_FX_MEM_NONE);
    fresh();
    in.pending = 1; /* the game's reset asked for */
    flips(10);
    EXPECT(rep.gate == NG_FX_RESET && w.queries == 0 && rep.checks == 0);
    fresh();
    places.base = 0; /* no places */
    flips(3);
    EXPECT(rep.gate == NG_FX_NO_PLACES && w.queries == 0);
    fresh();
    const struct ng_fx_env none = { 0, 1000, 0, f_alloc, f_map, f_unmap, f_release, f_zero, f_flush, f_now, f_caught };
    ng_fx_flip(&st, &none, &in, &rep);
    EXPECT(rep.gate == NG_FX_NO_QUERY && w.queries == 0);
}

/* the entries as they must be after the fix: each copy of the colour's output-size entry with a render-size entry
 * near holds its own set's, the mask's own entry holds the mask's render-size one */
static int fixed_as_expected(const uint8_t sets[2][32])
{
    return !memcmp(w.heap + COPY1, sets[0], 32) && !memcmp(w.heap + COPY2, sets[1], 32) &&
           !memcmp(w.heap + EO, w.heap + ER, 32) && !memcmp(w.heap + EOM, w.heap + ERM, 32);
}

static void test_descriptors(void)
{
    /* sizes differ: the first flip re-points every copy with its set's render-size entry near, and the output-size
     * images' own entries (their render-size entries 18 on); the copy with none near is left, nothing else written */
    fresh();
    in.memory = 0; /* the descriptors alone */
    uint8_t eo_before[32], er_before[32], erm_before[32], sets[2][32];
    memcpy(eo_before, w.heap + EO, 32);
    memcpy(er_before, w.heap + ER, 32);
    memcpy(erm_before, w.heap + ERM, 32);
    memcpy(sets[0], w.heap + COPY1 + 64, 32);
    memcpy(sets[1], w.heap + COPY2 - 96, 32);
    flip();
    EXPECT(rep.gate == NG_FX_ACTING && rep.effect == 1 && rep.starts == 1 && rep.checks == 1);
    EXPECT(rep.found[0] == 1 && rep.repointed[0] == 3 && rep.last_n[0] == 3 && rep.orphans[0] == 1);
    EXPECT(rep.found[1] == 1 && rep.repointed[1] == 1 && rep.orphans[1] == 0 && rep.on_frame == 2);
    EXPECT(rep.size_render[0] == (W | H << 16) && rep.size_output[0] == (2560u | 1440u << 16) &&
           rep.size_render[1] == (W | H << 16) && rep.size_output[1] == (2560u | 1440u << 16));
    EXPECT(fixed_as_expected((const uint8_t(*)[32])sets));
    EXPECT(!memcmp(w.heap + ORPHAN, eo_before, 32) && !memcmp(w.heap + ER, er_before, 32) &&
           !memcmp(w.heap + ERM, erm_before, 32));
    EXPECT(w.flushes == 4);
    /* nothing changed: both settled at once, and while the effect is on one check every half second, each done at the
     * output-size entries (re-pointed already): no look at the heap, nothing written */
    const int q0 = w.queries;
    flips(40); /* a second */
    EXPECT(rep.checks == 3 && rep.found[0] == 1 && rep.found[1] == 1 && w.flushes == 4);
    EXPECT(w.queries - q0 <= 2 * 2 * 8 + 40 * 2); /* the checks' reads, and the colour image looked up at each flip */

    /* the effect off (the state byte 0): no check at all, nothing of the game's objects read */
    effect(0);
    flip();
    const int q1 = w.queries, checks = (int)rep.checks;
    flips(80);
    EXPECT(rep.effect == 0 && (int)rep.checks == checks && w.queries == q1);
    /* on again: a start, checked at once on its first frame; the game wrote its descriptor anew meanwhile */
    memcpy(w.heap + EO, eo_before, 32);
    effect(1);
    flip();
    EXPECT(rep.effect == 1 && rep.starts == 2 && (int)rep.checks == checks + 1 && rep.repointed[0] == 4 &&
           rep.on_frame == 3 && !memcmp(w.heap + EO, w.heap + ER, 32));
    /* the two indices pick the entry: entry 1 on, entry 0 off, read by either index */
    put32(A(INDEX0), 1);
    put32(A(INDEX1), 1);
    w.arena[STATE] = 0;
    flip();
    EXPECT(rep.effect == 1);
    w.arena[STATE + STEP] = 0;
    flip();
    EXPECT(rep.effect == 0);
    put32(A(INDEX1), 7); /* not a table NG knows: taken as on */
    flip();
    EXPECT(rep.effect == 1 && rep.starts == 3);

    /* sizes equal (the live mode's reset made the output-size pair at the render size): nothing to do, both settled
     * on the first flip, nothing written */
    fresh();
    in.memory = 0;
    put64(A(T_OC) + 0x38, (uint64_t)(W | H << 16) | (uint64_t)(1u | 0x1cu << 24) << 32);
    put64(A(T_OM) + 0x38, (uint64_t)(W | H << 16) | (uint64_t)(1u | 0x31u << 24) << 32);
    effect(0);
    flips(20);
    EXPECT(rep.checks == 1 && rep.found[0] == 0 && rep.found[1] == 0 && rep.repointed[0] == 0 && w.flushes == 0);
    EXPECT(rep.size_render[0] == rep.size_output[0]);
    /* another format: not the pair this is about */
    fresh();
    in.memory = 0;
    put64(A(T_OC) + 0x38, (uint64_t)(2560u | 1440u << 16) | (uint64_t)(1u | 0x31u << 24) << 32);
    flips(3);
    EXPECT(rep.found[0] == 0 && rep.repointed[0] == 0 && rep.repointed[1] == 1);

    /* a global that is 0, or names no view (a texture object's table), or a view whose +8 is not a texture object: that
     * image is not found and none of its entries written; the other image is fixed all the same */
    for (int c = 0; c < 4; c++) {
        fresh();
        in.memory = 0;
        effect(0);
        if (c == 0)
            put64(A(G_RC), 0);
        else if (c == 1)
            put64(A(G_OC), A(T_OC));
        else if (c == 2)
            put64(A(V_OC), A(VT_TEXTURE));
        else
            put64(A(V_RC) + 8, A(V_OC));
        flips(20);
        EXPECT(rep.found[0] == 0 && rep.repointed[0] == 0 && !memcmp(w.heap + EO, eo_before, 32) &&
               !memcmp(w.heap + COPY1, eo_before, 32) && rep.repointed[1] == 1);
        EXPECT(rep.checks == NG_FX_TRIES); /* the colour image never settled: tried on the reset's 16 frames, then not */
    }
    /* a global that names unmapped memory: not read */
    fresh();
    in.memory = 0;
    put64(A(G_OC), 0x7f0000000000ull);
    flips(3);
    EXPECT(rep.found[0] == 0 && rep.repointed[1] == 1);
    /* an object that is not a texture (another table), or a heap entry that does not name the object's memory */
    fresh();
    in.memory = 0;
    put64(A(T_RC), A(VT_VIEW));
    flips(3);
    EXPECT(rep.found[0] == 0 && !memcmp(w.heap + EO, eo_before, 32));
    fresh();
    in.memory = 0;
    put32(HEAP(ER), 0x1234u);
    flips(3);
    EXPECT(rep.found[0] == 0 && !memcmp(w.heap + EO, eo_before, 32));

    /* a reset of NG's with the effect off: the objects stay at their addresses, their bases and entries are new. Nothing
     * read while the reset is asked for or runs, then checked on the frames after it and fixed before the effect starts */
    fresh();
    in.memory = 0;
    effect(0);
    flips(5);
    EXPECT(rep.repointed[0] == 3 && rep.checks == 1);
    in.pending = 1;
    const int q2 = w.queries;
    flips(3);
    EXPECT(rep.gate == NG_FX_RESET && w.queries == q2);
    in.pending = 0;
    in.reset_calls += 2;
    const uint64_t img2 = IMG + 0x1000000ull, out2 = IMG_OUT + 0x1000000ull;
    put64(A(T_RC) + 0x18, img2);
    put64(A(T_OC) + 0x18, out2);
    put64(A(T_RC) + 0x78, HEAP(ER + 0x1000));
    put64(A(T_OC) + 0x78, HEAP(EO + 0x1000));
    put64(A(T_RM) + 0x78, HEAP(ERM + 0x1000));
    put64(A(T_OM) + 0x78, HEAP(EOM + 0x1000));
    entries(EO + 0x1000, ER + 0x1000, EOM + 0x1000, ERM + 0x1000, img2, out2);
    memcpy(w.heap + COPY1, w.heap + EO + 0x1000, 32); /* the sets hold the new output-size entry */
    memcpy(w.heap + COPY1 + 64, w.heap + ER + 0x1000, 16);
    flip();
    EXPECT(rep.gate == NG_FX_ACTING && rep.checks == 2 && rep.repointed[0] == 5 && rep.repointed[1] == 2 &&
           !memcmp(w.heap + EO + 0x1000, w.heap + ER + 0x1000, 32) && !memcmp(w.heap + COPY1, w.heap + COPY1 + 64, 32) &&
           !memcmp(w.heap + COPY1, w.heap + ER + 0x1000, 16)); /* the copy holds its own set's entry, of the new image */
    flips(40);
    EXPECT(rep.checks == 2); /* the effect off: nothing more */

    /* how near: a copy whose set's render-size entry is 256 entries away is re-pointed, one 257 away is left */
    fresh();
    in.memory = 0;
    memcpy(w.heap + ORPHAN + 256 * 32, w.heap + ER, 16);
    memcpy(w.heap + COPY1 + 0x10000, w.heap + EO, 32);
    memcpy(w.heap + COPY1 + 0x10000 - 257 * 32, w.heap + ER, 16);
    flip();
    EXPECT(rep.repointed[0] == 4 && rep.orphans[0] == 1 && !memcmp(w.heap + ORPHAN, w.heap + ER, 16) &&
           !memcmp(w.heap + COPY1 + 0x10000, eo_before, 32));

    /* no copy with its render-size entry near (the render-size entries far away): searched once, then not again until
     * a reset (the failed key), the effect on all the while */
    fresh();
    in.memory = 0;
    put64(A(T_RC) + 0x78, HEAP(0x90000));
    memcpy(w.heap + 0x90000, w.heap + ER, 32);
    memset(w.heap + ER, 0, 32);
    memset(w.heap + COPY1 + 64, 0, 16);
    memset(w.heap + COPY2 - 96, 0, 16);
    flips(80); /* two seconds */
    EXPECT(rep.found[0] == 1 && rep.repointed[0] == 0 && rep.no_copy[0] == 1 && rep.orphans[0] == 4 && rep.checks >= 4);
    in.reset_calls++;
    flip();
    EXPECT(rep.found[0] == 2 && rep.no_copy[0] == 2);
}

static void test_memory(void)
{
    /* the effect on, the GPU done at the first flip that waits: NG's memory in */
    fresh();
    flip();
    EXPECT(rep.mem_orig == ORIG && rep.mem_base == IMG && rep.mem_bytes == LEN && rep.mem_format == 56);
    EXPECT(w.allocs == 1 && w.temp_maps == 1 && w.zeroed == LEN && w.unmaps == 1 && w.fixed_maps == 1);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.swaps_frame == 1 && rep.bytes_mapped == LEN && offset_at(IMG) != ORIG);
    EXPECT(offset_at(ALIAS_AT) == ORIG + 0x30000); /* the other mapping keeps the game's memory */
    flips(100);
    EXPECT(w.allocs == 1 && w.fixed_maps == 1 && rep.mem_state == NG_FX_MEM_HELD);

    /* a reset of NG's comes (another mode wanted): the game's memory back at the next flip that sees the GPU done */
    in.want = NG_LIVE_HALF;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 0 && offset_at(IMG) == ORIG &&
           w.releases == 1 && w.released_bytes == LEN);
    flips(10);
    EXPECT(w.allocs == 1); /* nothing new until the mode is taken */

    /* ... the GPU never seen done: back after a second all the same */
    fresh();
    flip();
    w.caught = 0;
    in.want = NG_LIVE_HALF;
    flips(39);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD);
    flips(2);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 1 && offset_at(IMG) == ORIG);
    EXPECT(w.waits >= 4 && w.waits <= 5); /* a wait at most every quarter of a second */
    /* ... the same when the wait begins at an even tick (the start is stored as now | 1: the first flip's own test
     * must not take the second as over) */
    fresh();
    flip();
    w.t += 25;
    EXPECT(!(w.t & 1));
    w.caught = 0;
    in.want = NG_LIVE_HALF;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.backs == 0);
    flips(38);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD);
    flips(3);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 1 && offset_at(IMG) == ORIG);
    /* ... asked for, taken back before the second was over, and asked for again much later: its own second */
    fresh();
    flip();
    w.caught = 0;
    in.want = NG_LIVE_HALF;
    flips(10);
    in.want = in.applied;
    flips(80);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.backs == 0);
    in.want = NG_LIVE_HALF;
    flips(30);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.backs == 0);
    flips(12);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 1 && offset_at(IMG) == ORIG);

    /* ... with the effect off: at once */
    fresh();
    flip();
    effect(0);
    in.want = NG_LIVE_HALF;
    w.caught = 0;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && offset_at(IMG) == ORIG);

    /* the game's own reset asked for: back at once, the GPU not waited for */
    fresh();
    flip();
    const int waits = w.waits;
    in.pending = 1;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 1 && w.waits == waits &&
           offset_at(IMG) == ORIG);

    /* NG leaves, and the switch off: back */
    fresh();
    flip();
    in.leave = 1;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD); /* the next flip that may wait for the GPU is a quarter of a second on */
    flips(10);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.backs_now == 0 && offset_at(IMG) == ORIG);
    flips(10);
    EXPECT(w.allocs == 1);
    fresh();
    flip();
    in.memory = 0;
    flips(11);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && rep.mem_why == NG_FX_WHY_SWITCH);

    /* no stage that can tell the GPU's progress: NG's memory goes in only once the effect is off a second */
    fresh();
    w.caught = -1;
    flips(10);
    EXPECT(rep.mem_state == NG_FX_MEM_READY && w.fixed_maps == 0 && rep.waits == 0);
    effect(0);
    flips(40);
    EXPECT(rep.mem_state == NG_FX_MEM_READY);
    flips(2);
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.swaps_off == 1 && rep.swaps_frame == 0);
    effect(1); /* the effect again, at the same addresses: they are NG's already */
    flips(5);
    EXPECT(w.allocs == 1 && rep.mem_state == NG_FX_MEM_HELD);

    /* the GPU never done in time: 8 waits for this image, then only the effect off */
    fresh();
    w.caught = 0;
    flips(200);
    EXPECT(rep.waits == NG_FX_WAIT_TRIES && rep.waits_out == NG_FX_WAIT_TRIES && rep.mem_state == NG_FX_MEM_READY);

    /* a reset not seen coming while NG's memory is in: the game's is not put back, NG's stays */
    fresh();
    flip();
    in.reset_calls++;
    in.want = NG_LIVE_HALF;
    flips(12);
    EXPECT(rep.mem_state == NG_FX_MEM_KEPT && rep.kept == 1 && rep.backs == 0 && offset_at(IMG) != ORIG);
    /* ... until the game maps the addresses again itself: NG's released */
    w.maps[map_find(IMG)].offset = 0x30000000ull;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.lost == 1 && w.releases == 1);

    /* the game maps the addresses again while NG's is in and nothing else happens: released */
    fresh();
    flip();
    w.maps[map_find(IMG)].offset = 0x30000000ull;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.lost == 1 && w.releases == 1);

    /* no other mapping of the image's memory: NG's goes in all the same (nothing looks for the others: fx.h, 2.) */
    fresh();
    w.nmaps--; /* the colour tables' mapping gone */
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && w.allocs == 1 && rep.swaps_frame == 1 && offset_at(IMG) != ORIG);

    /* the game has no memory to spare: left alone */
    fresh();
    w.no_room = 1;
    flips(5);
    EXPECT(rep.mem_why == NG_FX_WHY_ROOM && rep.mem_state == NG_FX_MEM_NONE && w.temp_maps == 0);
    /* ... looked at again only after a reset (another layout) */
    w.no_room = 0;
    flips(5);
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && w.allocs == 0);
    in.reset_calls++;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && w.allocs == 1);

    /* another memory type under the image, or the image across two mappings: left alone */
    fresh();
    w.maps[map_find(IMG)].mtype = 3;
    flips(3);
    EXPECT(rep.mem_why == NG_FX_WHY_TYPE && w.allocs == 0);
    fresh();
    w.maps[map_find(IMG)].end = IMG + LEN - 0x10000;
    flips(3);
    EXPECT(rep.mem_why == NG_FX_WHY_MAPPING && w.allocs == 0);

    /* the images at the start's size again (TAA Live Sizes off went through): everything back at once */
    fresh();
    flip();
    in.applied = in.want = 0;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && offset_at(IMG) == ORIG && rep.gate == NG_FX_AS_STARTED);
}

/* the console's own words at 720p (work/reports/descfx/fxchain-console-720.txt): the four texture objects' bases,
 * sizes and formats, and their descriptor-heap entries as read, at their places relative to each other (the output-size
 * mask and colour entries at heap + 0x1440 and + 0x1460, the render-size ones at + 0x1680 and + 0x16a0). Only the
 * heap's other copies are not known from the console: none here, so the fix re-points the two output-size entries */
static void test_console(void)
{
    static const uint32_t rc[8] = { 0xfb9f1b00u, 0xc3800000u, 0x00b3c13fu, 0x91b00facu, 0, 0x00700000u, 0x006b0000u,
                                    0x00fb9f57u };
    static const uint32_t oc[8] = { 0xfb9d9600u, 0xc3800000u, 0x0167c27fu, 0x91b00facu, 0, 0x00700000u, 0, 0 };
    static const uint32_t rm[8] = { 0xfb9efc00u, 0xc0e00000u, 0x00b3c13fu, 0x91b0022cu, 0, 0x00700000u, 0x006b0000u,
                                    0x00fb9f1au };
    static const uint32_t om[8] = { 0xfb9d1e00u, 0xc0e00000u, 0x0167c27fu, 0x91b0022cu, 0, 0x00700000u, 0, 0 };
    const uint64_t base_rc = 0xfb9f1b0000ull, base_oc = 0xfb9d960000ull, base_rm = 0xfb9efc0000ull, base_om = 0xfb9d1e0000ull;
    const uint64_t size_r = 1280u | 720u << 16, size_o = 2560u | 1440u << 16;
    fresh();
    memset(w.heap, 0, HEAP_BYTES);
    w.nmaps = 2; /* the game's data and the heap; the stand-in images' mappings out */
    map_add(base_rc, base_rc + 0x3d0000, ORIG, 0x32, 12, NG_FX_DIRECT);
    map_add(ALIAS_AT, ALIAS_AT + 0x20000, ORIG + 0x30000, 0x32, 12, NG_FX_DIRECT);
    put64(A(T_RC) + 0x18, base_rc);
    put64(A(T_OC) + 0x18, base_oc);
    put64(A(T_RM) + 0x18, base_rm);
    put64(A(T_OM) + 0x18, base_om);
    put64(A(T_RC) + 0x38, size_r | 0x1c010001ull << 32);
    put64(A(T_OC) + 0x38, size_o | 0x1c010001ull << 32);
    put64(A(T_RM) + 0x38, size_r | 0x31010001ull << 32);
    put64(A(T_OM) + 0x38, size_o | 0x31010001ull << 32);
    put64(A(T_OM) + 0x78, HEAP(0x1440));
    put64(A(T_OC) + 0x78, HEAP(0x1460));
    put64(A(T_RM) + 0x78, HEAP(0x1680));
    put64(A(T_RC) + 0x78, HEAP(0x16a0));
    memcpy(w.heap + 0x1440, om, 32);
    memcpy(w.heap + 0x1460, oc, 32);
    memcpy(w.heap + 0x1680, rm, 32);
    memcpy(w.heap + 0x16a0, rc, 32);
    /* as read with the effect on: both indices 1, entry 1's byte 1 */
    put32(A(INDEX0), 1);
    put32(A(INDEX1), 1);
    w.arena[STATE] = 0;
    w.arena[STATE + STEP] = 1;
    flip();
    EXPECT(rep.gate == NG_FX_ACTING && rep.effect == 1 && rep.checks == 1);
    EXPECT(rep.size_render[0] == size_r && rep.size_output[0] == size_o && rep.size_render[1] == size_r &&
           rep.size_output[1] == size_o);
    EXPECT(rep.found[0] == 1 && rep.found[1] == 1 && rep.repointed[0] == 1 && rep.repointed[1] == 1 &&
           rep.orphans[0] == 0 && rep.orphans[1] == 0 && w.flushes == 2);
    EXPECT(!memcmp(w.heap + 0x1460, rc, 32) && !memcmp(w.heap + 0x1440, rm, 32)); /* the output-size entries */
    EXPECT(!memcmp(w.heap + 0x16a0, rc, 32) && !memcmp(w.heap + 0x1680, rm, 32)); /* the render-size ones as they were */
    /* the colour image's memory: format 56, its keys 0x3c0000 on, 0x3d0000 bytes in all */
    EXPECT(rep.mem_format == 56 && rep.mem_base == base_rc && rep.mem_bytes == 0x3d0000 &&
           rep.mem_state == NG_FX_MEM_HELD);
    /* the next checks find the output-size entries re-pointed: no look at the heap, nothing written */
    flips(40);
    EXPECT(rep.found[0] == 1 && rep.found[1] == 1 && w.flushes == 2);
    /* as read with the effect off (both indices 1, the byte 0): no check */
    w.arena[STATE + STEP] = 0;
    const uint32_t checks = rep.checks;
    flips(40);
    EXPECT(rep.effect == 0 && rep.checks == checks);
}

/* What the testers' base PS5s showed (six games, beta5 to beta7-test2): the effect's first start after the live
 * reset held one frame for 18 to 24 s, 1.9 ms for each of the game's 9,500 to 12,800 mappings, because the memory part
 * walked them all for others of the image's memory. Here the game has 12,000 more mappings back to back after the
 * image's and the system takes 2 ms to answer for one: the effect starts, and NG's memory is in at that very flip
 * with a handful of mappings asked about. Then the record's two times: this part's own work, and its wait for the
 * GPU apart */
static void test_no_walk(void)
{
    fresh();
    effect(0);
    flips(40); /* the frames after the reset with the effect off: the descriptors settled */
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && w.allocs == 0);
    w.filler = 12000;
    w.query_ms = 2;
    int asked = w.queries;
    uint64_t t0 = w.t;
    effect(1);
    flip();
    EXPECT(rep.starts == 1 && rep.mem_state == NG_FX_MEM_HELD && rep.swaps_frame == 1 && offset_at(IMG) != ORIG);
    EXPECT(w.queries - asked >= 1 && w.queries - asked <= QUERIES_A_FLIP);
    EXPECT(w.t - t0 - 25 == 2ull * (uint64_t)(w.queries - asked)); /* the flip took its queries' time, nothing more */
    EXPECT(rep.mem_us_max >= 2000 && rep.mem_us_max <= 2000u * (uint32_t)(w.queries - asked) && rep.wait_us_max == 0);
    EXPECT(rep.mem_us_max <= 2000u * QUERIES_A_FLIP); /* the walk: 24,000,000 here, and status.txt would have said so */
    /* the effect stays on for a minute, goes off, comes back: no flip asks about more */
    asked = w.queries;
    flips(2400);
    EXPECT(w.queries - asked <= 2400 * 8); /* a few a flip while NG's memory is in (the measure: one for the memory) */
    effect(0);
    flips(80);
    effect(1);
    flips(80);
    EXPECT(rep.starts == 2 && rep.mem_state == NG_FX_MEM_HELD && w.allocs == 1);
    /* a reset of NG's with the big game: the game's memory back, and NG's in again after it, the same way */
    in.want = NG_LIVE_HALF;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_NONE && rep.backs == 1 && offset_at(IMG) == ORIG);
    in.applied = NG_LIVE_HALF;
    in.reset_calls++;
    flips(12); /* the next wait for the GPU comes a quarter of a second after the last one */
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && w.allocs == 2 && rep.swaps_frame == 2);

    /* the two times of the record. The system answers at once and the GPU takes 7 ms to be seen done: the wait is the
     * wait's, none of it this part's own */
    fresh();
    w.caught_ms = 7;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.waits == 1 && rep.wait_us_max == 7000 && rep.mem_us_max == 0);
    /* ... and the other way round: 3 ms an answer, the GPU seen done at once */
    fresh();
    w.query_ms = 3;
    flip();
    EXPECT(rep.mem_state == NG_FX_MEM_HELD && rep.wait_us_max == 0 && rep.mem_us_max >= 3000 &&
           rep.mem_us_max <= 3000u * (uint32_t)w.queries && rep.check_us_max >= 3000);
    /* the longest stays: quick flips after it change nothing */
    const uint32_t longest = rep.mem_us_max;
    w.query_ms = 0;
    flips(50);
    EXPECT(rep.mem_us_max == longest);
}

int main(void)
{
    w.arena = aligned_alloc(0x10000, ARENA_BYTES);
    w.heap = aligned_alloc(0x10000, HEAP_BYTES);
    if (!w.arena || !w.heap)
        return 2;
    test_sums();
    test_gate();
    test_descriptors();
    test_memory();
    test_console();
    test_no_walk();
    free(w.arena);
    free(w.heap);
    EXPECT(most_queries >= 1 && most_queries <= QUERIES_A_FLIP);
    if (fails) {
        printf("FAILED fx_test: %d\n", fails);
        return 1;
    }
    printf("fx_test: ok (no flip asked the system about more than %d mappings; %d allowed)\n", most_queries,
           QUERIES_A_FLIP);
    return 0;
}
