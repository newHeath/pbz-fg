/* live_test.c - the live render and output (loader/live.c) and the size blob (core/sizestub.c) against a stand-in game:
 * its memory at the profile's places, its size entry, its device reset run as the game runs it, its heat haze image.
 * Also the start of each game (live_keep; the presets and a PS5 Pro on the game's TAA leave it alone) on a settings
 * file, and the LOD bias's want and its mode put back at the stop. Built twice: release and debug.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   live_test <sizestub.bin> <applystub.bin> <empty folder>
 *
 * The blob runs from a page that can be executed but not read, as in the game. The game's own size function is a
 * jump at the profile's place to a function of this test, which stores the game's 2/3 and 2/3 as the game does.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../../common/ng_fx.h"
#include "../../common/ng_game.h"
#include "../../common/ng_live.h"
#include "../../common/ng_patch.h"
#include "../../loader/live.h"
#include "../../loader/preset.h"

extern const struct ng_game ng_game_gta6;

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

#define GAME_BYTES 0x0e800000ull
static uint8_t *mem;      /* the stand-in game: mem + rva */
static uint8_t *blob;     /* the size blob's page */
static const struct ng_game *g = &ng_game_gta6;
static int held, holds, refuse_hold;
static int refuse_sys;   /* the system's debugger call refuses writes (the page-table way is not taken for the haze) */
static int bump_on_hold; /* a reset goes through the blob right before the next hold */
static int reset_skips_entry; /* the stand-in game's reset does not call the size entry (a reset that takes nothing) */
static uint64_t frames;
static char notes[4096][512];
static int note_n;

static uint64_t A(uint32_t rva) { return (uint64_t)(uintptr_t)(mem + rva); }
#define U8(rva) (*(volatile uint8_t *)(mem + (rva)))
#define U32(rva) (*(volatile uint32_t *)(mem + (rva)))
#define U64(rva) (*(volatile uint64_t *)(mem + (rva)))

static int inside(uint64_t at, size_t n)
{
    const uint64_t m = (uint64_t)(uintptr_t)mem;
    return at >= m && at + n <= m + GAME_BYTES && at + n >= at;
}

static int t_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    if (!inside(at, n))
        return -1;
    memcpy(buf, (const void *)(uintptr_t)at, n);
    return 0;
}

static int t_wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    if (!inside(at, n))
        return -1;
    memcpy((void *)(uintptr_t)at, buf, n);
    return 0;
}

static int t_wr_sys(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    return refuse_sys ? -1 : t_wr(pid, at, buf, n);
}

static int t_hold(void)
{
    if (refuse_hold)
        return -1;
    if (bump_on_hold) {
        bump_on_hold = 0;
        ((struct ng_live *)(void *)(mem + g->shared_at + NG_LIVE_OFFSET))->reset_calls++;
    }
    EXPECT(!held);
    held = 1;
    holds++;
    return 0;
}

static void t_resume(void)
{
    EXPECT(held);
    held = 0;
}

static void game_frame(void);

static int in_reset_ends_at_wait; /* a reset of the game's own that the test holds open is over at this wait (0: none) */
static void reset_over(void);

static void t_wait(unsigned ms)
{
    (void)ms;
    if (in_reset_ends_at_wait && !--in_reset_ends_at_wait)
        reset_over();
    game_frame();
}

static void t_note(const char *line)
{
    if (note_n < 4096)
        snprintf(notes[note_n++], sizeof notes[0], "%s", line);
}

static const struct ng_live_io *io(void)
{
    static struct ng_live_io x;
    x = (struct ng_live_io){ 77, (uint64_t)(uintptr_t)mem, t_rd, t_wr, t_wr_sys, t_hold, t_resume, t_wait, t_note };
    return &x;
}

/* the profile's places */
#define FALLBACK g->upscaler[1]
#define OBJ FALLBACK.object
#define SLOT10 (FALLBACK.table + 8u * g->live.size_slot)
#define BLOCK (g->shared_at + NG_LIVE_OFFSET)
#define FXBLOCK (g->shared_at + NG_FX_OFFSET)
#define APPLY (g->shared_at + NG_APPLY_OFFSET)
#define HAZE_OBJ 0x0d000000u /* the stand-in heat haze image object and its chain, and its memory */
#define HAZE_MEM 0x0d100000u

/* the game's own size function: the shipped scales, 2/3 and 2/3 (or the launch's own, start_scale) */
static uint32_t start_scale = NG_LIVE_TWO_THIRDS;
static uint64_t game_size_calls;
static void game_size(uint64_t self)
{
    game_size_calls++;
    *(volatile uint32_t *)(uintptr_t)(self + 0x90) = start_scale;
    *(volatile uint32_t *)(uintptr_t)(self + 0x94) = start_scale;
}

static void size_entry(void)
{
    ((void (*)(uint64_t))(uintptr_t)U64(SLOT10))(A(OBJ));
}

static float bits_float(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* the images made from the scales, as the reset's listeners do: render and post-chain sizes of the 3840-wide display */
static void make_images(void)
{
    const float r = bits_float(U32(OBJ + 0x90)), p = bits_float(U32(OBJ + 0x94));
    U32(OBJ + 0x44) = (uint32_t)(3840.0f * r + 0.5f), U32(OBJ + 0x48) = (uint32_t)(2160.0f * r + 0.5f);
    U32(OBJ + 0x4c) = (uint32_t)(3840.0f * p + 0.5f), U32(OBJ + 0x50) = (uint32_t)(2160.0f * p + 0.5f);
}

/* the heat haze's input: an image object, its chain (+8, +0x28, +0x18) and its 8 words; its memory left as it was */
static void haze_image(uint32_t w, uint32_t h, uint32_t fmt, uint32_t sw, int compressed, uint8_t fill, uint32_t k)
{
    const uint32_t rva = HAZE_MEM + k * 0x100000u; /* another memory: another image for the loader */
    const uint64_t at = A(rva);
    const uint32_t o = HAZE_OBJ;
    U64(g->live.haze) = A(o);
    U64(o + 8) = A(o + 0x100);
    U64(o + 0x100 + 0x28) = A(o + 0x200);
    U64(o + 0x200 + 0x18) = A(o + 0x300);
    uint32_t t[8] = { 0 };
    t[0] = (uint32_t)(at >> 8);
    t[1] = (uint32_t)(at >> 40) & 0xffu;
    t[1] |= fmt << 20 | ((w - 1u) & 3u) << 30;
    t[2] = (w - 1u) >> 2 | (h - 1u) << 14;
    t[3] = 9u << 28 | sw << 20;
    if (compressed)
        t[6] = 1u << 21;
    memcpy(mem + o + 0x300, t, sizeof t);
    memset(mem + rva, fill, 1u << 20);
}

#define FX_RECORD 0x0d400000u /* the stand-in core's record of the L3+R3 effect (core/fx.c) */
static int fx_core_answers;   /* the stand-in core puts the game's memory back, and gives its own back, when NG leaves */

/* one frame of the stand-in game: its reset when one is asked for (the listeners call the size entry, re-make the
 * images and free and make the haze's targets anew), then a few size queries */
static void reset_over(void)
{
    U8(g->live.in_reset) = 0;
}

static void game_frame(void)
{
    frames++;
    struct ng_fx_report *const fx = (struct ng_fx_report *)(void *)(mem + FX_RECORD);
    if (fx_core_answers && ((struct ng_fx_block *)(void *)(mem + FXBLOCK))->leave &&
        (fx->mem_state == NG_FX_MEM_HELD || fx->mem_state == NG_FX_MEM_READY))
        fx->backs += fx->mem_state == NG_FX_MEM_HELD, fx->mem_state = NG_FX_MEM_NONE;
    if (U8(g->live.reset_pending) == 1 && U8(g->live.renderer_up) == 1) {
        U8(g->live.in_reset) = 1;
        if (!reset_skips_entry)
            size_entry();
        make_images();
        memset(mem + HAZE_MEM, 0x5a, 4096); /* the freed images' memory, reused */
        U8(g->live.reset_pending) = 0;
        U8(g->live.in_reset) = 0;
    }
    for (int i = 0; i < 3; i++)
        size_entry();
}

static struct ng_live *block(void)
{
    return (struct ng_live *)(void *)(mem + BLOCK);
}

static void ticks(const struct ng_cfg *cfg, int n)
{
    for (int i = 0; i < n; i++) {
        ng_live_tick(g, io(), cfg, A(APPLY), (const struct ng_apply *)(const void *)(mem + APPLY));
        game_frame();
    }
}

static int noted(const char *part)
{
    for (int i = 0; i < note_n; i++)
        if (strstr(notes[i], part))
            return 1;
    return 0;
}

/* a fresh stand-in game: the proofs' bytes, the TAA upscaler in use, its entry the game's, the renderer up */
static void fresh_game(uint32_t scale)
{
    memset(mem + 0x0b3d0000, 0, 0x4000);
    memset(mem + g->shared_at, 0, g->shared_bytes);
    for (unsigned i = 0; i < sizeof g->live.proof / sizeof g->live.proof[0] && g->live.proof[i].bytes; i++)
        memcpy(mem + g->live.proof[i].at, g->live.proof[i].was, g->live.proof[i].bytes);
    U64(g->upscaler_active) = A(OBJ);
    U32(g->live.kind) = g->live.kind_this;
    U8(g->live.renderer_up) = 1;
    U8(g->live.reset_pending) = 0;
    U8(g->live.in_reset) = 0;
    U64(SLOT10) = A(g->live.size_fn);
    start_scale = scale;
    game_size(A(OBJ));
    make_images();
    U64(g->live.haze) = 0;
    reset_skips_entry = 0;
    note_n = 0;
}

static int begin(int which, struct ng_apply *a)
{
    memset(a, 0, sizeof *a);
    a->magic = NG_APPLY_MAGIC;
    a->fov_object = A(OBJ);
    const int r = ng_live_begin(g, io(), which, A(BLOCK), A(FXBLOCK), (uint64_t)(uintptr_t)blob, a);
    memcpy(mem + APPLY, a, sizeof *a);
    return r;
}

static void cfg_live(struct ng_cfg *cfg, int taa, int render, int output)
{
    cfg->live_taa = taa, cfg->live_render = render, cfg->live_output = output;
}

static void test_begin(void)
{
    struct ng_apply a;
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(0, &a) == 0 && a.lod_mode == 0); /* PSSR in use: nothing */
    EXPECT(block()->magic == 0);
    mem[g->live.proof[3].at + 2] ^= 1; /* the game's code not as NG knows it */
    EXPECT(begin(1, &a) == 0 && a.lod_mode == 0 && block()->magic == 0);
    char st[2048];
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "live=off: the game's code at") != NULL);
    mem[g->live.proof[3].at + 2] ^= 1;
    U64(SLOT10) = 0x1234; /* an earlier run's blob in the entry: its block is not touched */
    block()->magic = 99;
    EXPECT(begin(1, &a) == 0 && a.lod_mode == g->live.lod_mode && block()->magic == 99);
    U64(SLOT10) = A(g->live.size_fn);
    /* the apply block's field of view object is not the TAA upscaler's: the LOD bias's places are not given */
    memset(&a, 0, sizeof a);
    a.fov_object = A(g->upscaler[0].object);
    EXPECT(ng_live_begin(g, io(), 1, A(BLOCK), A(FXBLOCK), (uint64_t)(uintptr_t)blob, &a) == 1 && a.lod_mode == 0 &&
           noted("lod_bias is not used"));
    EXPECT(begin(1, &a) == 1 && a.lod_mode == 0xa8 && a.lod_sizes == 0x44);
    const struct ng_live *b = block();
    EXPECT(b->magic == NG_LIVE_MAGIC && b->fn_original == A(g->live.size_fn) && b->object == A(OBJ) &&
           b->in_reset == A(g->live.in_reset) && b->scales == 0x90 && b->top == 0 && b->want == 0 && b->applied == 0);
    EXPECT(U64(SLOT10) == A(g->live.size_fn)); /* the entry is not changed at the probe */
}

/* the blob alone: the game's function first, a new mode only inside a reset, never above the start's scale */
static void test_blob(void)
{
    struct ng_apply a;
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    struct ng_live *b = block();
    U64(SLOT10) = (uint64_t)(uintptr_t)blob;
    const uint64_t c0 = game_size_calls;
    size_entry(); /* top 0 (not read yet), nothing wanted: as the game stores it */
    EXPECT(game_size_calls == c0 + 1 && U32(OBJ + 0x90) == NG_LIVE_TWO_THIRDS && b->calls == 1 && b->reset_calls == 0);
    b->top = NG_LIVE_TWO_THIRDS;
    b->want = NG_LIVE_HALF;
    size_entry(); /* a query: the images are still the start's */
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_TWO_THIRDS && b->applied == 0 && b->latches == 0);
    U8(g->live.in_reset) = 1;
    size_entry(); /* inside the reset: taken */
    U8(g->live.in_reset) = 0;
    EXPECT(b->applied == NG_LIVE_HALF && b->latches == 1 && b->reset_calls == 1 && U32(OBJ + 0x90) == NG_LIVE_HALF &&
           U32(OBJ + 0x94) == NG_LIVE_TWO_THIRDS && b->last_render == NG_LIVE_HALF);
    U32(OBJ + 0x90) = 0;
    size_entry(); /* every query after it: the mode's scale over the game's */
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_HALF);
    b->want = NG_LIVE_THIRD | (uint64_t)NG_LIVE_ONE << 32;
    U8(g->live.in_reset) = 1;
    size_entry();
    U8(g->live.in_reset) = 0;
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_THIRD && U32(OBJ + 0x94) == NG_LIVE_ONE && b->latches == 2);
    b->want = NG_LIVE_ONE; /* above the start's scale: the game's own */
    U8(g->live.in_reset) = 1;
    size_entry();
    U8(g->live.in_reset) = 0;
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_TWO_THIRDS && U32(OBJ + 0x94) == NG_LIVE_TWO_THIRDS);
    /* another object through the same entry: passes as the game made it */
    static uint8_t other[0x100];
    b->want = b->applied = NG_LIVE_HALF;
    ((void (*)(uint64_t))(uintptr_t)blob)((uint64_t)(uintptr_t)other);
    EXPECT(*(uint32_t *)(other + 0x90) == NG_LIVE_TWO_THIRDS);
    b->want = b->applied = 0;
}

static void test_live(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    struct ng_live *b = block();
    /* live_taa 0: ready, the entry left alone, no reset */
    U8(g->live.renderer_up) = 0;
    ticks(&cfg, 2);
    char st[4096];
    ng_live_status(st, sizeof st);
    EXPECT(b->top == 0 && strstr(st, "live=waiting") != NULL);
    U8(g->live.renderer_up) = 1;
    ticks(&cfg, 2);
    EXPECT(b->top == NG_LIVE_TWO_THIRDS && U64(SLOT10) == A(g->live.size_fn) && U8(g->live.reset_pending) == 0 &&
           noted("live: ready: the game started at render 2560x1440, output 2560x1440"));
    /* GAME TAA, 1080p: the entry in, the mode wanted, the reset asked with the game held, taken in it */
    cfg_live(&cfg, 1, 1, 0);
    holds = 0;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(U64(SLOT10) == (uint64_t)(uintptr_t)blob && b->want == NG_LIVE_HALF && U8(g->live.reset_pending) == 1 &&
           b->applied == 0 && holds == 3 && !held); /* the entry, the mode, the reset: each with the game held */
    size_entry(); /* a query before the reset: the start's size */
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_TWO_THIRDS);
    game_frame();
    EXPECT(b->applied == NG_LIVE_HALF && U32(OBJ + 0x44) == 1920 && U32(OBJ + 0x48) == 1080 && U32(OBJ + 0x4c) == 2560);
    ticks(&cfg, 3); /* the reset ran: no more asked */
    EXPECT(U8(g->live.reset_pending) == 0 && noted("live: the game's reset ran: images made with 1080p"));
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "live=on: images made with 1080p, wanted 1080p; render 1920x1080, output 2560x1440; resets asked 1, ran 1") != NULL);
    /* 4K output: 1080p in; then 720p in */
    cfg_live(&cfg, 1, 0, 1);
    ticks(&cfg, 3);
    EXPECT(b->applied == (NG_LIVE_HALF | (uint64_t)NG_LIVE_ONE << 32) && U32(OBJ + 0x4c) == 3840 && U32(OBJ + 0x50) == 2160 &&
           U32(OBJ + 0x44) == 1920);
    cfg_live(&cfg, 1, 2, 1);
    ticks(&cfg, 3);
    EXPECT(b->applied == (NG_LIVE_THIRD | (uint64_t)NG_LIVE_ONE << 32) && U32(OBJ + 0x44) == 1280 && U32(OBJ + 0x48) == 720);
    /* the reset not allowed: the renderer down, another kind in use, one pending already */
    cfg_live(&cfg, 1, 1, 0);
    U8(g->live.renderer_up) = 0;
    ticks(&cfg, 3);
    EXPECT(b->applied == (NG_LIVE_THIRD | (uint64_t)NG_LIVE_ONE << 32) && b->want == NG_LIVE_HALF);
    U8(g->live.renderer_up) = 1;
    U32(g->live.kind) = 5;
    ticks(&cfg, 3);
    EXPECT(b->applied != NG_LIVE_HALF);
    U32(g->live.kind) = g->live.kind_this;
    ticks(&cfg, 2);
    EXPECT(b->applied == NG_LIVE_HALF && U32(OBJ + 0x4c) == 2560);
    /* resets that take nothing: 3 at once, then one every 10 ticks, 15 in all, then none */
    reset_skips_entry = 1;
    cfg_live(&cfg, 1, 2, 0);
    note_n = 0;
    ticks(&cfg, 6);
    char line[4096];
    ng_live_status(line, sizeof line);
    const char *asked = strstr(line, "resets asked ");
    const int asked0 = asked ? atoi(asked + 13) : -1;
    ticks(&cfg, 200);
    ng_live_status(line, sizeof line);
    asked = strstr(line, "resets asked ");
    EXPECT(asked && atoi(asked + 13) - asked0 <= 12 && strstr(line, "given up for this mode") &&
           noted("none inside this one: the mode was not taken") && noted("15 resets did not take 720p"));
    EXPECT(b->applied == NG_LIVE_HALF);
    /* live_taa 0 while the resets take nothing: the blob stays in (stuck), passing the images' size */
    cfg_live(&cfg, 0, 2, 0);
    ticks(&cfg, 220);
    EXPECT(U64(SLOT10) == (uint64_t)(uintptr_t)blob && b->want == 0 && noted("NG's blob stays in"));
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "live=stuck") != NULL);
    size_entry();
    EXPECT(U32(OBJ + 0x90) == NG_LIVE_HALF);
    /* a reset of the game's own takes the start's size: the game's entry back */
    reset_skips_entry = 0;
    U8(g->live.reset_pending) = 1;
    game_frame();
    ticks(&cfg, 3);
    EXPECT(U64(SLOT10) == A(g->live.size_fn) && b->applied == 0 && U32(OBJ + 0x44) == 2560 && noted("the game's size entry is back"));
    /* GAME TAA again, then off with resets that take: back, then the entry out */
    cfg_live(&cfg, 1, 2, 0);
    ticks(&cfg, 3);
    EXPECT(b->applied == NG_LIVE_THIRD && U64(SLOT10) == (uint64_t)(uintptr_t)blob);
    cfg_live(&cfg, 0, 2, 0);
    ticks(&cfg, 4);
    EXPECT(b->applied == 0 && U64(SLOT10) == A(g->live.size_fn) && U32(OBJ + 0x48) == 1440);
    /* holds refused: nothing written into the game, asked again later */
    cfg_live(&cfg, 1, 1, 0);
    refuse_hold = 1;
    ticks(&cfg, 3);
    EXPECT(U64(SLOT10) == A(g->live.size_fn));
    refuse_hold = 0;
    ticks(&cfg, 3);
    EXPECT(U64(SLOT10) == (uint64_t)(uintptr_t)blob && b->applied == NG_LIVE_HALF);
    /* NG leaves: back to the start's size through the reset, then the entry out in the stop; the piece may go */
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1 && b->applied == 0 && b->want == 0);
    EXPECT(ng_live_unhook(g, io(), A(APPLY)) == (NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK) && U64(SLOT10) == A(g->live.size_fn));
}

/* the L3+R3 effect's fix is the core's (core/fx.c): the loader gives it the places, holds a reset of NG's while NG's
 * memory is under the effect's image (at most 6 ticks), says what the core did, and asks it back when NG leaves */
static void test_fx(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    memset(mem + FX_RECORD, 0, sizeof(struct ng_fx_report));
    fx_core_answers = 0;
    EXPECT(begin(1, &a) == 1);
    struct ng_live *b = block();
    struct ng_fx_block *const fb = (struct ng_fx_block *)(void *)(mem + FXBLOCK);
    const struct ng_fx_places *x = &g->live.fx;
    EXPECT(x->render[0] && fb->base == (uint64_t)(uintptr_t)mem && fb->render[0] == x->render[0] &&
           fb->render[1] == x->render[1] && fb->output[0] == x->output[0] && fb->output[1] == x->output[1] &&
           fb->vt_texture == x->vt_texture && fb->vt_view == x->vt_view && fb->reset_pending == g->live.reset_pending &&
           fb->state == x->state && fb->state_index[0] == x->state_index[0] && fb->state_index[1] == x->state_index[1] &&
           fb->state_step == x->state_step && fb->view_texture == x->view_texture && fb->tex_base == x->tex_base &&
           fb->tex_size == x->tex_size && fb->tex_entry == x->tex_entry && fb->mtype == x->mtype &&
           fb->report == 0 && fb->leave == 0);
    ticks(&cfg, 2);
    cfg_live(&cfg, 1, 2, 0);
    ticks(&cfg, 3);
    EXPECT(b->applied == NG_LIVE_THIRD);
    char st[8192];
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "fx_fix=") == NULL); /* no record of the core's yet */
    /* the core's record: NG's memory under the image */
    struct ng_fx_report *const r = (struct ng_fx_report *)(void *)(mem + FX_RECORD);
    r->magic = NG_FX_MAGIC;
    r->mem_state = NG_FX_MEM_HELD;
    r->repointed[0] = 6;
    r->mem_bytes = 0x3d0000;
    r->mem_format = 56;
    fb->report = A(FX_RECORD);
    cfg_live(&cfg, 1, 1, 0);
    note_n = 0;
    ticks(&cfg, 3);
    EXPECT(b->applied == NG_LIVE_THIRD && b->want == NG_LIVE_HALF && U8(g->live.reset_pending) == 0 &&
           noted("waits for the game's memory to go back under the L3+R3 effect's image"));
    r->mem_state = NG_FX_MEM_NONE; /* the core put it back */
    ticks(&cfg, 2);
    EXPECT(b->applied == NG_LIVE_HALF);
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "fx_fix=on") != NULL && strstr(st, "6 entries re-pointed") != NULL &&
           strstr(st, "fx_memory=none of NG's") != NULL &&
           strstr(st, "(format 56), 0x3d0000 bytes") != NULL && strstr(st, "resets asked with it in 0") != NULL);
    /* the core never puts it back: the reset is asked for after 6 ticks all the same, and said */
    r->mem_state = NG_FX_MEM_HELD;
    cfg_live(&cfg, 1, 2, 0);
    ticks(&cfg, 5);
    EXPECT(b->applied == NG_LIVE_HALF);
    ticks(&cfg, 4);
    EXPECT(b->applied == NG_LIVE_THIRD && noted("with NG's memory still under the L3+R3 effect's image"));
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "resets asked with it in 1") != NULL);
    /* kept after a reset the core did not see coming: never put back, so a reset of NG's does not wait for it */
    r->mem_state = NG_FX_MEM_KEPT;
    cfg_live(&cfg, 1, 1, 0);
    note_n = 0;
    ticks(&cfg, 2);
    EXPECT(b->applied == NG_LIVE_HALF && !noted("waits for the game's memory") && !noted("still under"));
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "fx_memory=NG's memory kept there after a reset") != NULL);
    /* a wait dropped (the mode the images have picked again) is not counted into the next one */
    r->mem_state = NG_FX_MEM_HELD;
    cfg_live(&cfg, 1, 2, 0);
    note_n = 0;
    ticks(&cfg, 2);
    EXPECT(b->applied == NG_LIVE_HALF && noted("waits for the game's memory"));
    cfg_live(&cfg, 1, 1, 0);
    ticks(&cfg, 1);
    cfg_live(&cfg, 1, 2, 0);
    note_n = 0;
    ticks(&cfg, 1);
    EXPECT(b->applied == NG_LIVE_HALF && noted("waits for the game's memory"));
    r->mem_state = NG_FX_MEM_NONE;
    ticks(&cfg, 2);
    EXPECT(b->applied == NG_LIVE_THIRD);
    /* NG leaves: the core asked to put the game's memory back first, and waited for */
    r->mem_state = NG_FX_MEM_HELD;
    fx_core_answers = 1;
    ng_live_leave(io());
    EXPECT(fb->leave == 1 && r->mem_state == NG_FX_MEM_NONE && noted("live: NG leaves: the game's memory is back"));
    /* ... NG's memory taken and not in yet: given back all the same (else the game's direct memory stays short of it) */
    fb->leave = 0;
    r->mem_state = NG_FX_MEM_READY;
    ticks(&cfg, 1);
    note_n = 0;
    ng_live_leave(io());
    EXPECT(fb->leave == 1 && r->mem_state == NG_FX_MEM_NONE && noted("live: NG leaves: NG's memory taken for the effect's "
                                                                     "colour image is given back"));
    /* ... nothing of NG's there: not asked */
    fb->leave = 0;
    ticks(&cfg, 1);
    note_n = 0;
    ng_live_leave(io());
    EXPECT(fb->leave == 0 && !noted("NG leaves"));
    /* ... and when it does not answer: said, not waited for longer than 1.5 s */
    fb->leave = 0;
    r->mem_state = NG_FX_MEM_HELD;
    fx_core_answers = 0;
    ticks(&cfg, 1);
    const uint64_t f0 = frames;
    ng_live_leave(io());
    EXPECT(frames - f0 == 15 && noted("stays under the effect's colour image for the game's life"));
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "NG left: NG's memory stays") != NULL);
    /* the core gone: its record is not read again, a reset is not held for it */
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1 && b->applied == 0);
    memset(r, 0, sizeof *r);
}

static int noted_times(const char *part)
{
    int n = 0;
    for (int i = 0; i < note_n; i++)
        n += strstr(notes[i], part) != NULL;
    return n;
}

/* the core's record in the black box (tester row B5-27: a game that ended minutes after a live render change, and no
 * line said whether NG's memory was under the effect's image then): one line at each change of the colour image's
 * memory, none while the record stays as it is, starts of the effect alone at most every 10 s */
static void test_fx_lines(void)
{
    static const char line[] = "live: the L3+R3 effect: ";
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    struct ng_fx_report *const r = (struct ng_fx_report *)(void *)(mem + FX_RECORD);
    memset(r, 0, sizeof *r);
    r->magic = NG_FX_MAGIC;
    r->gate = NG_FX_AS_STARTED;
    fx_core_answers = 0;
    EXPECT(begin(1, &a) == 1);
    struct ng_fx_block *const fb = (struct ng_fx_block *)(void *)(mem + FXBLOCK);
    fb->report = A(FX_RECORD);
    /* a record that says nothing yet (the game's images at the size it started with): no line */
    ticks(&cfg, 4);
    EXPECT(noted_times(line) == 0);
    /* the effect started, entries re-pointed, the image left alone (a game with too little memory free): one line */
    r->gate = NG_FX_ACTING;
    r->starts = 1, r->repointed[0] = 4, r->mem_why = NG_FX_WHY_ROOM;
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 1 &&
           noted("live: the L3+R3 effect: 1 starts seen, 4 entries re-pointed; its colour image: none of NG's; NG's memory "
                 "put in 0 times, put back 0, lost 0, kept after a reset 0; last left alone: the game has too little "
                 "direct memory free (rc 0)"));
    /* the same record again: nothing */
    r->checks = 40, r->waits = 3; /* numbers that are not the line's */
    ticks(&cfg, 5);
    EXPECT(noted_times(line) == 1);
    /* NG's memory put in: an ordinary change, not before 20 ticks after the last line, then with what changed since */
    r->mem_state = NG_FX_MEM_HELD, r->swaps_frame = 1, r->mem_why = NG_FX_WHY_NONE;
    ticks(&cfg, 14); /* 19 ticks after the first line */
    EXPECT(noted_times(line) == 1);
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 2 && noted("its colour image: NG's memory under the effect's colour image; NG's memory put "
                                           "in 1 times, put back 0, lost 0, kept after a reset 0; last left alone: - (rc 0); "
                                           "since the line before: 0 starts, 1 put in, 0 put back"));
    ticks(&cfg, 3);
    EXPECT(noted_times(line) == 2);
    /* a reset the core did not see coming: NG's stays in, said at once (the evidence), and only once */
    r->mem_state = NG_FX_MEM_KEPT, r->kept = 1;
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 3 && noted("its colour image: NG's memory kept there after a reset NG did not see coming; "
                                           "NG's memory put in 1 times, put back 0, lost 0, kept after a reset 1"));
    ticks(&cfg, 2);
    EXPECT(noted_times(line) == 3);
    /* starts of the effect alone (the player's L3+R3): not before 20 ticks after the last ordinary line (the kept line
     * does not count), then the counts since the line before */
    r->starts = 2;
    ticks(&cfg, 1);
    r->starts = 3, r->repointed[1] = 2;
    ticks(&cfg, 12); /* 19 ticks after the put-in line */
    EXPECT(noted_times(line) == 3);
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 4 && noted("live: the L3+R3 effect: 3 starts seen, 6 entries re-pointed; its colour image: "
                                           "NG's memory kept there") &&
           noted("since the line before: 2 starts, 0 put in, 0 put back"));
    /* ... NG's memory lost right after it is said all the same (the game mapped the addresses again itself), with the
     * start that waited */
    r->starts = 4;
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 4);
    r->mem_state = NG_FX_MEM_NONE, r->lost = 1;
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 5 && noted("4 starts seen, 6 entries re-pointed; its colour image: none of NG's; NG's "
                                           "memory put in 1 times, put back 0, lost 1, kept after a reset 1") &&
           noted("put back 0, lost 1, kept after a reset 1; last left alone: - (rc 0); since the line before: 1 starts"));
    /* the system refused NG's map: an ordinary change, its answer in the line 20 ticks after the last ordinary one */
    r->mem_why = NG_FX_WHY_SWAP, r->mem_rc = (int32_t)0x80020016;
    ticks(&cfg, 17); /* 19 ticks after the starts line */
    EXPECT(noted_times(line) == 5);
    ticks(&cfg, 1);
    EXPECT(noted_times(line) == 6 && noted("last left alone: NG's memory could not be mapped over it (rc 0x80020016)"));
    /* a player who uses L3+R3 all the time, NG's memory put in and back each time: one line per 20 ticks, never more;
     * 32 such lines a run (4 were said above), then one for every 64th change, with the count left out before it. The
     * loop's 2800 ticks take changes 5 to 144, one each 20 ticks */
    int most = 0, since = 0;
    for (int i = 0; i < 20 * 140; i++) {
        r->starts++, r->repointed[0] += 2, r->swaps_frame += i & 1, r->backs += !(i & 1);
        r->mem_state = i & 1 ? NG_FX_MEM_HELD : NG_FX_MEM_NONE;
        const int had = noted_times(line);
        ticks(&cfg, 1);
        if (noted_times(line) > had) {
            EXPECT(noted_times(line) == had + 1 && (!most || since >= 20));
            most++, since = 0;
        }
        since++;
    }
    /* changes 5 to 32 said, the 32nd says what follows; 33 to 63 left out, the 64th said with their count, 65 to 127
     * left out, the 128th said with theirs; 129 to 144 left out */
    EXPECT(noted_times(line) == 6 + 28 + 2 && noted("; from here on a line for every 64th change only") &&
           noted("; 31 changes left out before it") && noted("; 63 changes left out before it"));
    EXPECT(noted("since the line before: 20 starts, 10 put in, 10 put back"));
    char st[8192];
    EXPECT(ng_live_status(st, sizeof st) > 0 && strstr(st, "black box lines 36, changes left out of them 110"));
    /* a record that cannot be read (the core gone): no line, whatever it holds */
    fb->report = 0;
    r->backs = 7;
    ticks(&cfg, 3);
    EXPECT(noted_times(line) == 36);
    memset(r, 0, sizeof *r);
}

static void test_leave_stuck(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    cfg_live(&cfg, 1, 1, 0);
    ticks(&cfg, 4);
    EXPECT(block()->applied == NG_LIVE_HALF);
    reset_skips_entry = 1; /* the resets take nothing: the entry and its piece stay */
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 0);
    EXPECT(ng_live_unhook(g, io(), A(APPLY)) == 0 && U64(SLOT10) == (uint64_t)(uintptr_t)blob);
    /* never hooked: the piece may go */
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    ng_cfg_defaults(&cfg);
    ticks(&cfg, 2);
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1 && ng_live_unhook(g, io(), A(APPLY)) == (NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK));
    /* an earlier run's blob in the entry (this run left it alone): this run's piece may go, that blob's block stays */
    fresh_game(NG_LIVE_TWO_THIRDS);
    U64(SLOT10) = 0x1234;
    EXPECT(begin(1, &a) == 0);
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1 && ng_live_unhook(g, io(), A(APPLY)) == NG_LIVE_FREE_PIECE && U64(SLOT10) == 0x1234);
}

/* starts at another size than the game's own 1440p: the rows that cannot apply do nothing */
static void test_other_starts(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    /* the setting render=35 at the start (2240 x 1260, both scales 35/60): no live render, no 4K output */
    fresh_game(0x3f155785u);
    EXPECT(begin(1, &a) == 1);
    cfg_live(&cfg, 1, 2, 1);
    ticks(&cfg, 4);
    char st[4096];
    ng_live_status(st, sizeof st);
    EXPECT(block()->want == 0 && block()->applied == 0 && U32(OBJ + 0x48) == 1260 &&
           strstr(st, "live_render: not at this start") && strstr(st, "live_output: not at this start"));
    cfg_live(&cfg, 0, 0, 0);
    ticks(&cfg, 3);
    EXPECT(U64(SLOT10) == A(g->live.size_fn));
    /* started at 1080p: 1080p is the start's size; 720p below it; no 4K output */
    fresh_game(NG_LIVE_HALF);
    EXPECT(begin(1, &a) == 1);
    cfg_live(&cfg, 1, 1, 1);
    ticks(&cfg, 3);
    EXPECT(block()->want == 0);
    cfg_live(&cfg, 1, 2, 1);
    ticks(&cfg, 3);
    EXPECT(block()->applied == NG_LIVE_THIRD && U32(OBJ + 0x48) == 720);
    cfg_live(&cfg, 0, 0, 0);
    ticks(&cfg, 4);
    EXPECT(U64(SLOT10) == A(g->live.size_fn) && U32(OBJ + 0x48) == 1080);
}

/* a mode chosen while a reset of the game's own runs is not written into it: the blob takes `want` at each call of the
 * size function inside a reset, and a change between two of them gives one reset two sizes */
static void test_mode_in_reset(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    struct ng_live *const b = block();
    cfg_live(&cfg, 1, 1, 0);
    ticks(&cfg, 3);
    EXPECT(b->applied == NG_LIVE_HALF && b->want == NG_LIVE_HALF);
    cfg_live(&cfg, 1, 2, 0);
    U8(g->live.in_reset) = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(b->want == NG_LIVE_HALF && !held);
    U8(g->live.in_reset) = 0;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(b->want == NG_LIVE_THIRD && !held);
    ticks(&cfg, 3);
    EXPECT(b->applied == NG_LIVE_THIRD);
    /* NG leaves in such a reset: the start's size goes in once the reset is over, and the game is asked for its reset */
    U8(g->live.in_reset) = 1;
    in_reset_ends_at_wait = 2;
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1);
    EXPECT(b->want == 0 && b->applied == 0 && !held);
}

static uint64_t nonzero_words(uint32_t k, uint32_t bytes)
{
    uint64_t n = 0;
    for (uint32_t o = 0; o < bytes; o += 8)
        n += *(const uint64_t *)(const void *)(mem + HAZE_MEM + k * 0x100000u + o) != 0;
    return n;
}

static void test_haze(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    /* 320 x 180, 4 bytes a texel (format 56), 64 KiB blocks (layout 9: 128 x 128 texels): 384 x 256 x 4 bytes */
    haze_image(320, 180, 56, 9, 0, 0xa5, 0);
    const uint32_t bytes = 384u * 256u * 4u;
    char st[4096];
    /* off by default; on, but no reset through NG's blob yet (the game's own size): left as the game made it */
    EXPECT(NG_DEF_haze_fix == 0);
    ticks(&cfg, 2);
    cfg.haze_fix = 1;
    holds = 0;
    ticks(&cfg, 2);
    ng_live_status(st, sizeof st);
    EXPECT(nonzero_words(0, bytes) == bytes / 8 && holds == 0 && strstr(st, "heat_haze=") == NULL);
    /* a reset of NG's (the haze's targets made anew in the same memory, which held other images): cleared */
    cfg_live(&cfg, 1, 1, 0);
    ticks(&cfg, 3);
    ng_live_status(st, sizeof st);
    EXPECT(block()->applied == NG_LIVE_HALF && nonzero_words(0, bytes) == 0 && mem[HAZE_MEM + bytes] == 0xa5 && !held);
    EXPECT(strstr(st, "heat_haze=cleared: 320x180, 393216 bytes, 49152 of 49152 words were not 0 (1 times)") != NULL);
    memset(mem + HAZE_MEM, 0x11, 64);
    ticks(&cfg, 1); /* the same image: left */
    EXPECT(mem[HAZE_MEM] == 0x11);
    /* a reset running: not cleared now, looked at again after it */
    haze_image(320, 180, 56, 9, 0, 0x77, 1);
    U8(g->live.in_reset) = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(mem[HAZE_MEM + 0x100000u] == 0x77);
    U8(g->live.in_reset) = 0;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(nonzero_words(1, bytes) == 0);
    /* a reset through the blob between the tick's look and the hold: not cleared then, at the next tick */
    haze_image(320, 180, 56, 9, 0, 0x44, 7);
    bump_on_hold = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(mem[HAZE_MEM + 0x700000u] == 0x44 && !held);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(nonzero_words(7, bytes) == 0);
    /* haze_fix 0: a new image is left; on again, it is cleared */
    cfg.haze_fix = 0;
    haze_image(320, 180, 56, 9, 0, 0x66, 5);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(mem[HAZE_MEM + 0x500000u] == 0x66);
    cfg.haze_fix = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    EXPECT(nonzero_words(5, bytes) == 0);
    /* the system's debugger call does not write it: nothing cleared, said so (the page-table way is not taken) */
    haze_image(320, 180, 56, 9, 0, 0x55, 6);
    refuse_sys = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    refuse_sys = 0;
    ng_live_status(st, sizeof st);
    EXPECT(mem[HAZE_MEM + 0x600000u] == 0x55 && !held &&
           strstr(st, "heat_haze=not written: the system's debugger call did not take it") != NULL);
    /* compressed, linear, too large: left as they are */
    haze_image(320, 180, 56, 9, 1, 0x33, 2);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    ng_live_status(st, sizeof st);
    EXPECT(mem[HAZE_MEM + 0x200000u] == 0x33 && strstr(st, "heat_haze=compressed") != NULL);
    haze_image(321, 180, 56, 0, 0, 0x34, 3);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    ng_live_status(st, sizeof st);
    EXPECT(mem[HAZE_MEM + 0x300000u] == 0x34 && strstr(st, "heat_haze=format or layout not handled") != NULL);
    haze_image(4096, 4096, 56, 9, 0, 0x35, 4);
    ng_live_tick(g, io(), &cfg, A(APPLY), &a);
    ng_live_status(st, sizeof st);
    EXPECT(mem[HAZE_MEM + 0x400000u] == 0x35 && strstr(st, "heat_haze=larger than 8 MiB") != NULL);
    cfg_live(&cfg, 0, 0, 0);
    ticks(&cfg, 4);
}

static void test_lod(void)
{
    struct ng_apply a;
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    fresh_game(NG_LIVE_TWO_THIRDS);
    /* the size entry not the game's: the live sizes are left out, the LOD bias's places (proven) still go in. No game
     * frame is run while the entry is not a function (ticks below without game_frame) */
    U64(SLOT10) = 0x1234;
    EXPECT(begin(1, &a) == 0 && a.lod_mode != 0);
    struct ng_apply *in = (struct ng_apply *)(void *)(mem + APPLY);
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    EXPECT(in->lod_want == 0);
    /* its row Texture Detail is under TAA Live Sizes: nothing while that is Off */
    cfg.lod_bias = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    EXPECT(in->lod_want == 0 && !noted("texture detail"));
    char said[4096];
    ng_live_status(said, sizeof said); /* status.txt says why */
    EXPECT(strstr(said, "lod_bias=the game's own: TAA Live Sizes (live_taa) is Off; ") != NULL);
    cfg.live_taa = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    EXPECT(in->lod_want == 1 && noted("texture detail AUTO"));
    cfg.live_taa = 0; /* Off again: the game's own */
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    EXPECT(in->lod_want == 0 && noted("texture detail the game's own"));
    cfg.lod_bias = 0;
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    ng_live_status(said, sizeof said);
    EXPECT(strstr(said, "lod_bias=the game's own; ") != NULL);
    cfg.lod_bias = 1;
    cfg.live_taa = 1;
    ng_live_tick(g, io(), &cfg, A(APPLY), in);
    EXPECT(in->lod_want == 1);
    U64(SLOT10) = A(g->live.size_fn);
    /* the blob's mode in (as the apply blob leaves it), NG leaves: want off, then the game's own mode back in the stop */
    in->lod_active = 1, in->lod_saved = 2;
    U32(OBJ + 0xa8) = 1;
    EXPECT(ng_live_end(g, io(), A(APPLY)) == 1 && in->lod_want == 0);
    EXPECT(ng_live_unhook(g, io(), A(APPLY)) == (NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK) && U32(OBJ + 0xa8) == 2 && in->lod_active == 0);
    /* a mode the game set itself meanwhile: left */
    in->lod_active = 1, in->lod_saved = 0;
    U32(OBJ + 0xa8) = 2;
    ng_live_unhook(g, io(), A(APPLY));
    EXPECT(U32(OBJ + 0xa8) == 2);
    char st[4096];
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "lod_bias=") != NULL);
}

/* the start: live_keep; a PS5 Pro on the game's TAA and the presets leave it alone */
static void test_start(const char *dir)
{
    char path[512], text[1024];
    snprintf(path, sizeof path, "%s/settings.txt", dir);
    struct ng_cfg cfg;
    FILE *f;
#define WRITE(s) (f = fopen(path, "wb"), fputs((s), f), fclose(f))
#define READ() (f = fopen(path, "rb"), text[fread(text, 1, sizeof text - 1, f)] = 0, fclose(f), text)
    WRITE("live_taa=1\nlive_render=1\nlive_output=1\nlod_bias=1\n");
    EXPECT(ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0);
    EXPECT(ng_live_start(&cfg, path) == 3);
    READ();
    EXPECT(strstr(text, "live_taa=0\n") && strstr(text, "live_render=0\n") && strstr(text, "live_output=0\n") &&
           strstr(text, "lod_bias=1\n"));
    char st[1024];
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "live_start=each start begins at the game's own size") != NULL);
    WRITE("live_taa=1\nlive_render=1\nlive_keep=1\n"); /* kept */
    ng_settings_load(path, &cfg, NG_MODEL_BASE);
    EXPECT(ng_live_start(&cfg, path) == 0);
    READ();
    EXPECT(strstr(text, "live_taa=1\n") && strstr(text, "live_render=1\n"));
    /* a PS5 Pro started on the game's TAA: ps5-mvfg's switch to live_taa=1 at 720p is left out, so as any start */
    WRITE("upscaler=4\nlive_taa=1\nlive_render=2\n");
    ng_settings_load(path, &cfg, NG_MODEL_BASE);
    EXPECT(ng_live_start(&cfg, path) == 2);
    READ();
    EXPECT(strstr(text, "live_taa=0\n") && strstr(text, "live_render=0\n"));
    WRITE("upscaler=4\n");
    ng_settings_load(path, &cfg, NG_MODEL_BASE);
    EXPECT(ng_live_start(&cfg, path) == 0);
    READ();
    EXPECT(strstr(text, "live_taa") == NULL);
    ng_live_status(st, sizeof st);
    EXPECT(strstr(st, "PS5 Pro") == NULL);
    /* the next game is one NG leaves alone (no ng_live_start, no ng_live_begin): its status has no line of this one,
     * neither the start's nor the probe's */
    {
        struct ng_apply a;
        fresh_game(NG_LIVE_TWO_THIRDS);
        EXPECT(begin(0, &a) == 0); /* PSSR in use: live=off, and the start's line kept through the probe */
        EXPECT(ng_live_status(st, sizeof st) > 0 && strstr(st, "live_start=") && strstr(st, "live=off: "));
        ng_live_reset();
        EXPECT(ng_live_status(st, sizeof st) == 0 && !st[0]);
    }
    /* no preset turns the live render on (ps5-mvfg's base PS5 PERFORMANCE is left out until a console run proves it) */
    WRITE("preset=4\n");
    EXPECT(ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0);
    EXPECT(cfg.live_taa == 0 && cfg.live_render == 0 && cfg.live_output == 0 && cfg.live_keep == 0);
    WRITE("preset=3\n");
    EXPECT(ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0 && cfg.live_taa == 0 && cfg.live_keep == 0);
    WRITE("preset=4\n");
    EXPECT(ng_settings_load(path, &cfg, NG_MODEL_PRO) == 0 && cfg.live_taa == 0 && cfg.live_keep == 0);
}

/* the rows of the section Game TAA (round3-plan 1.4): a row stepped in the menu writes its line as the loader writes one
 * setting (ng_settings_set); the next read of the settings gives the live tick its mode. The next start without Keep
 * After Restart puts the three lines back to 0, so the rows read 0 again; with it, they stay */
static void test_rows(const char *dir)
{
    char path[512];
    snprintf(path, sizeof path, "%s/settings-rows.txt", dir);
    FILE *f = fopen(path, "wb");
    if (f)
        fclose(f);
    struct ng_apply a;
    struct ng_cfg cfg;
    fresh_game(NG_LIVE_TWO_THIRDS);
    EXPECT(begin(1, &a) == 1);
    struct ng_live *b = block();
    EXPECT(ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0);
    ticks(&cfg, 3);
    EXPECT(b->top == NG_LIVE_TWO_THIRDS && b->want == 0 && U64(SLOT10) == A(g->live.size_fn));
    /* TAA Render 1080p alone: nothing while TAA Live Sizes is Off */
    EXPECT(ng_settings_set(path, "live_render", 1) == 0 && ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0 &&
           cfg.live_render == 1 && cfg.live_taa == 0);
    ticks(&cfg, 3);
    EXPECT(b->want == 0 && U64(SLOT10) == A(g->live.size_fn) && U8(g->live.reset_pending) == 0);
    /* TAA Live Sizes On: the entry in and 1080p wanted, the reset asked and run by the game's next frame */
    EXPECT(ng_settings_set(path, "live_taa", 1) == 0 && ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0 && cfg.live_taa == 1);
    ticks(&cfg, 1);
    EXPECT(U64(SLOT10) == (uint64_t)(uintptr_t)blob && b->want == NG_LIVE_HALF && b->applied == NG_LIVE_HALF &&
           U32(OBJ + 0x44) == 1920);
    /* the next start without Keep After Restart: the lines back to 0, and the rows read them */
    EXPECT(ng_live_start(&cfg, path) == 2 && ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0 && cfg.live_taa == 0 &&
           cfg.live_render == 0 && cfg.live_output == 0);
    /* with Keep After Restart On (written as its row writes it): they stay */
    EXPECT(ng_settings_set(path, "live_taa", 1) == 0 && ng_settings_set(path, "live_render", 2) == 0 &&
           ng_settings_set(path, "live_keep", 1) == 0 && ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0);
    EXPECT(ng_live_start(&cfg, path) == 0 && ng_settings_load(path, &cfg, NG_MODEL_BASE) == 0 && cfg.live_taa == 1 &&
           cfg.live_render == 2 && cfg.live_keep == 1);
    cfg_live(&cfg, 0, 0, 0);
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        printf("usage: live_test <sizestub.bin> <applystub.bin> <empty folder>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    uint8_t bin[0x400];
    const size_t n = fread(bin, 1, sizeof bin, f);
    fclose(f);
    mem = mmap(NULL, GAME_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    EXPECT(mem != MAP_FAILED);
    if (mem == MAP_FAILED)
        return 1;
    /* the game's size function: a jump to game_size at the profile's place, on a page that can be executed */
    uint8_t *fn = mem + g->live.size_fn;
    const uint64_t to = (uint64_t)(uintptr_t)game_size;
    fn[0] = 0x48, fn[1] = 0xb8;
    memcpy(fn + 2, &to, 8);
    fn[10] = 0xff, fn[11] = 0xe0; /* movabs rax, game_size; jmp rax */
    EXPECT(mprotect(mem + (g->live.size_fn & ~0xfffu), 4096, PROT_READ | PROT_EXEC) == 0);
    /* the size blob, its block's address in it */
    blob = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(blob, bin, n);
    const uint64_t mark = NG_SIZESTUB_PLACEHOLDER, at = A(BLOCK);
    uint8_t *m = memmem(blob, n, &mark, 8);
    EXPECT(m != NULL);
    if (!m)
        return 1;
    memcpy(m, &at, 8);
    mprotect(blob, 4096, PROT_EXEC);
    /* the upscaler's piece: its blob, then this one on a 64-byte border, within what the loader takes */
    f = fopen(argv[2], "rb");
    if (!f)
        return 2;
    fseek(f, 0, SEEK_END);
    const long apply_bytes = ftell(f);
    fclose(f);
    EXPECT(apply_bytes > 0 && ng_live_stub_offset((uint32_t)apply_bytes) + n <= 0x400);

    test_begin();
    test_blob();
    test_live();
    test_fx();
    test_fx_lines();
    test_leave_stuck();
    test_other_starts();
    test_mode_in_reset();
    test_haze();
    test_lod();
    test_start(argv[3]);
    test_rows(argv[3]);

    printf("%s live_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
