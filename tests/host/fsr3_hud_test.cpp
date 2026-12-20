/* fsr3_hud_test.cpp - FSR3's HUD check (shaders/fsr3/hud.comp, ps5-mvfg's pass 7 with his FSR3 rules) run on the PC.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Both halves are the .comp as written, turned into C++ by tools/glsl2cpp.py, run as core/fsr3.c puts them: half 0 as
 * one invocation, then half 1 over HUD_GROUPS work groups of 8 x 8, on made-up 4K game frames A and B, with the tags
 * buffer FSR3's resolve reads (fi_resolve.comp: tags 3, 4..8, 15 and STATS_TAG). What a test proves: the shader's own
 * logic on these frames, against the numbers ps5-mvfg's pass 7 has. Not the console's compiler or timing.
 * The frames: the world in A black and in B light grey (a camera move: every world pixel differs, as the HUD check
 * expects of a moving scene), or the same grey in both (a still scene); the HUD drawn the same in A and B where a test
 * wants it, a checkerboard of 4-pixel cells (a still edge at each grid point, in both directions), with the game's UI
 * mark (alpha 255) or without.
 * Also here: the MV-corruption counters' place in the tags (shaders/fsr3/fsr3_mvc.glsl, test_mvc below).
 * Usage: fsr3_hud_test <shaders/fsr3/fi_resolve.comp> <core/fsr3.c> <shaders/fsr3/fi_mv_prep.comp>  (the reader's,
 * the planner's and the prep's numbers)
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "glsl.hpp"

using namespace glsl;

namespace glsl {
namespace pass_hud0 { void run(Env &env, int w, int h); }
namespace pass_hud1 { void run(Env &env, int w, int h); }
}

#include "../../shaders/fsr3/fsr3_mvc.glsl" /* mvc_tag, as fi_mv_prep.comp and fi_resolve.comp have it */

static int fails;
#define EXPECT(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL fsr3_hud_test:%d: %s: ", __LINE__, #cond); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            fails++; \
        } \
    } while (0)

/* shaders/fsr3/fsr3_block.glsl (the same members: glsl2cpp's run() checks the size) */
struct Fsr3Block {
    uint flags, level, num_levels, dir;
    float t;
    uint w, h, seq, rw, rh, pass, mask_b, mask_a, ui;
};
/* core/fsr3.c's resolve flags the check reads */
enum : uint { F_HUD = 4u, F_HUD_EXTRA = 32u, F_HUD_ALWAYS = 64u, F_10BIT = 128u };
static const uint STATS_TAG = 227u, HUD_GROUPS = 128u;
static const int OW = 3840, OH = 2160;

struct Box { int x0, y0, x1, y1; };
/* pass 7 half 1's vote boxes (ps5-mvfg mvfg.comp): money, status bars, vehicle popup, phone, notification, stats */
static const Box BOXES[6] = { { 3495, 48, 3785, 205 }, { 60, 45, 540, 215 }, { 60, 1515, 675, 1755 },
                              { 2990, 1560, 3780, 2112 }, { 3150, 760, 3800, 1060 }, { 2900, 1060, 3840, 1560 } };
static uint grid(const Box &b) { return (uint)((b.x1 - b.x0 - 1) / 12) * (uint)((b.y1 - b.y0 - 3) / 10); }

static std::vector<vec4> fa((size_t)OW * OH), fb((size_t)OW * OH);
static uint32_t tags[256];
static uint seq = 100;

static vec4 px(float v, float a) { return vec4(v / 255.0f, v / 255.0f, v / 255.0f, a / 255.0f); }
/* the world: A and B as given everywhere, no mark */
static void world(float a, float b, float alpha = 0.0f)
{
    for (size_t i = 0; i < fa.size(); i++)
        fa[i] = px(a, alpha), fb[i] = px(b, alpha);
}
/* the HUD's checkerboard over a box in both frames (lo / hi its two values; B tinted by `tint`) */
static void hud(const Box &b, float lo, float hi, float alpha, float tint = 0.0f)
{
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            const float v = (((x >> 2) + (y >> 2)) & 1) ? hi : lo;
            fa[(size_t)y * OW + x] = px(v, alpha);
            fb[(size_t)y * OW + x] = px(v + tint, alpha);
        }
}
static void mark_at(std::vector<vec4> &f, int x, int y) { f[(size_t)y * OW + x].w = 1.0f; }

/* core/ui.c's buffer of the UI layer's masks as half 0 gets it in a frame whose mask pass ran (core/fsr3.c add_hud:
 * the block's mask_b and ui with UI_MASK_B, binding 4): the newer game frame's "any UI" plane at MASK_B words, one
 * bit a 4K pixel. have_masks 0: the block says none and nothing is bound (a read would crash the test) */
static const uint UI_MASK_B = 2048u, MASK_B = 4u * (uint)(OW / 32 * OH), LARGE_TAG = 232u;
static std::vector<uint32_t> ui_masks(6u * (size_t)(OW / 32 * OH));
static bool have_masks;
static void mask_clear() { std::fill(ui_masks.begin(), ui_masks.end(), 0u); }
static void mask_at(int x, int y) { ui_masks[MASK_B + (size_t)y * (OW / 32) + (size_t)(x >> 5)] |= 1u << (x & 31); }
static void mask_box(const Box &b)
{
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++)
            mask_at(x, y);
}

/* one game frame of the check: half 0, then half 1 (core/fsr3.c add_hud) */
static void check(uint flags)
{
    seq++;
    Fsr3Block blk = {};
    blk.flags = flags, blk.seq = seq;
    Env env = {};
    if (have_masks)
        blk.mask_b = MASK_B, blk.ui = UI_MASK_B, env.Masks = ui_masks.data();
    env.Tags = tags;
    env.frameA = sampler2D{ fa.data(), OW, OH };
    env.frameB = sampler2D{ fb.data(), OW, OH };
    env.Fsr3Block = &blk;
    env.Fsr3Block_size = sizeof blk;
    pass_hud0::run(env, 1, 1);
    if (flags & F_HUD_EXTRA)
        pass_hud1::run(env, (int)(HUD_GROUPS * 8u), 8);
}
static uint votes(uint e) { return tags[e < 5 ? 4 + e : STATS_TAG]; }
static uint held(uint e) { return (tags[15] >> (6u * e)) & 63u; }
static void reset_tags()
{
    memset(tags, 0, sizeof tags);
    tags[3] = ~0u; /* core/fsr3.c work_take: no answer yet; votes and holds 0 */
}

/* PQ (SMPTE ST 2084) code 0..255 of an SDR value 0..255 at 203 nits for white: what a 10-bit frame holds */
static float pq_of(float sdr)
{
    const float lin = __builtin_powf(sdr / 255.0f, 2.2f) * (203.0f / 10000.0f);
    const float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    const float p = __builtin_powf(lin, m1);
    return 255.0f * __builtin_powf((c1 + c2 * p) / (1.0f + c3 * p), m2);
}

static void test_map_compass()
{
    reset_tags();
    world(0, 200);
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(tags[3] == (seq << 5), "nothing up: %08x (seq %u)", tags[3], seq);
    /* the minimap: 12 of the 16 points inside its panel marked in A and B */
    for (int n = 11; n <= 12; n++) {
        world(0, 200);
        for (int k = 0; k < n; k++) {
            const int x = 150 + 140 * (k % 4), y = 1830 + 65 * (k / 4);
            mark_at(fa, x, y), mark_at(fb, x, y);
        }
        check(F_HUD | F_HUD_EXTRA);
        EXPECT((tags[3] & 1u) == (n >= 12 ? 1u : 0u) && tags[3] >> 5 == seq, "minimap with %d points: %08x", n, tags[3]);
    }
    /* marked in B only: not up (A and B) */
    world(0, 200);
    for (int k = 0; k < 16; k++)
        mark_at(fb, 150 + 140 * (k % 4), 1830 + 65 * (k / 4));
    check(F_HUD | F_HUD_EXTRA);
    EXPECT((tags[3] & 1u) == 0u, "minimap marked in B only: %08x", tags[3]);
    /* the compass's centre marker in B only: black across each radius, a flat grey fill */
    for (int fill = 0; fill < 2; fill++) {
        world(0, 200);
        static const int dirs[4][2] = { { -1, 0 }, { 1, 0 }, { 0, 1 }, { 0, -1 } };
        for (int d = 0; d < 4; d++)
            fb[(size_t)(70 + dirs[d][1] * 17) * OW + 1920 + dirs[d][0] * 17] = px(5, 255);
        static const int at[4][2] = { { 1908, 70 }, { 1932, 70 }, { 1920, 84 }, { 1920, 56 } };
        for (int k = 0; k < 4; k++) /* fill 1: one fill point 20 brighter, not flat */
            fb[(size_t)at[k][1] * OW + at[k][0]] = px(fill && k == 2 ? 93 : 73, 255);
        check(F_HUD | F_HUD_EXTRA);
        EXPECT((tags[3] & 2u) == (fill ? 0u : 2u) && tags[3] >> 5 == seq, "compass (fill %d): %08x", fill, tags[3]);
    }
    /* the setting hud 1 (always): both up whatever the frames show */
    world(0, 200);
    check(F_HUD | F_HUD_EXTRA | F_HUD_ALWAYS);
    EXPECT(tags[3] == ((seq << 5) | 3u), "always: %08x", tags[3]);
    /* 10-bit frames: their alpha is 3 everywhere (read as 255), so the minimap counts as up, as in his hardware path */
    world(0, pq_of(200), 255);
    check(F_HUD | F_HUD_EXTRA | F_10BIT);
    EXPECT((tags[3] & 1u) == 1u, "10-bit minimap: %08x", tags[3]);
}

/* NG's own (dev issue 6): the minimap's size, tags 3 bit 2. The Default panel's outer edge is x 63.5..668.5, y
 * 1766.5..2105.5 of 4K, the Large one's 63.5..898.5 x 1638.5..2105.5 (shaders/common/ng_hud.glsl hud_map_side); the
 * check asks 16 points in the part only the Large panel covers and 8 beside and above it */
static const Box PANEL_DEFAULT = { 64, 1767, 669, 2106 }, PANEL_LARGE = { 64, 1639, 899, 2106 };
static void mark_box(const Box &b, bool in_a = true)
{
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            if (in_a)
                mark_at(fa, x, y);
            mark_at(fb, x, y);
        }
}
static void large_point(int k, int *x, int *y) { *x = 740 + 40 * (k % 4), *y = 1680 + 125 * (k / 4); }
static void guard_point(int k, int *x, int *y)
{
    *x = k < 4 ? 990 : 740 + 60 * (k - 4), *y = k < 4 ? 1700 + 125 * k : 1570;
}
static void test_large()
{
    const uint F = F_HUD | F_HUD_EXTRA;
    reset_tags();
    /* the Large panel, marked in A and B: the minimap up and Large */
    world(0, 200);
    mark_box(PANEL_LARGE);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 5u), "the Large panel: %08x (seq %u)", tags[3], seq);
    /* the setting hud 2 (core/fsr3.c: the block without the HUD rules' bit; half 0 then runs for the size alone, which
     * UI motion and POST's 10-bit pass read): the same answer */
    check(F_HUD_EXTRA);
    EXPECT(tags[3] == ((seq << 5) | 5u), "the Large panel, hud 2: %08x (seq %u)", tags[3], seq);
    /* the Default panel: plain; with blips on its rim (to x 703) and the vehicle popup above it; on an overexposed
     * ground (the mark on the whole frame): the minimap up, never Large */
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "the Default panel: %08x", tags[3]);
    mark_box(Box{ 639, 1870, 704, 1935 }), mark_box(Box{ 270, 1737, 335, 1800 }), mark_box(Box{ 34, 1900, 99, 1965 });
    mark_box(Box{ 64, 1526, 668, 1752 });
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "the Default panel with blips and the popup: %08x", tags[3]);
    world(0, 200, 255);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "the mark on the whole frame: %08x", tags[3]);
    world(0, 200);
    mark_box(PANEL_LARGE);
    mark_box(Box{ 0, 1080, 1920, 2160 });
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "a Large panel on overexposed ground: %08x", tags[3]);
    /* 12 of the 16 Large points (with the Default panel there), and at most 2 of the 8 guard points */
    for (int n = 11; n <= 12; n++) {
        world(0, 200);
        mark_box(PANEL_DEFAULT);
        for (int k = 0; k < n; k++) {
            int x, y;
            large_point(k, &x, &y);
            mark_at(fa, x, y), mark_at(fb, x, y);
        }
        check(F);
        EXPECT((tags[3] & 7u) == (n >= 12 ? 5u : 1u), "%d Large points: %08x", n, tags[3]);
    }
    for (int n = 2; n <= 3; n++) {
        world(0, 200);
        mark_box(PANEL_LARGE);
        for (int k = 0; k < n; k++) {
            int x, y;
            guard_point(k * 3, &x, &y); /* beside it and above it */
            mark_at(fa, x, y), mark_at(fb, x, y);
        }
        check(F);
        EXPECT((tags[3] & 7u) == (n <= 2 ? 5u : 1u), "%d guard points: %08x", n, tags[3]);
    }
    /* the points are inside the Large panel and outside the Default one; the guards outside both */
    for (int k = 0; k < 16; k++) {
        int x, y;
        large_point(k, &x, &y);
        EXPECT(x >= PANEL_LARGE.x0 + 31 && x < PANEL_LARGE.x1 - 31 && y >= PANEL_LARGE.y0 + 31 && y < PANEL_LARGE.y1 - 31 &&
               x >= PANEL_DEFAULT.x1 + 40, "Large point %d at %d, %d", k, x, y);
    }
    for (int k = 0; k < 8; k++) {
        int x, y;
        guard_point(k, &x, &y);
        EXPECT(x >= PANEL_LARGE.x1 + 34 || y < PANEL_LARGE.y0 - 34, "guard point %d at %d, %d", k, x, y);
    }
    /* the part beyond the Default panel marked in B only (the size just changed): not Large yet */
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    mark_box(PANEL_LARGE, false);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "Large in B only: %08x", tags[3]);
    /* the setting hud 1 (always): the size is asked all the same */
    world(0, 200);
    mark_box(PANEL_LARGE);
    check(F | F_HUD_ALWAYS);
    EXPECT(tags[3] == ((seq << 5) | 7u), "always, the Large panel: %08x", tags[3]);
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    check(F | F_HUD_ALWAYS);
    EXPECT(tags[3] == ((seq << 5) | 3u), "always, the Default panel: %08x", tags[3]);
    /* 10-bit frames (alpha 3 everywhere, read as 255) without the UI layer's masks (no layer in use): the minimap up
     * as before, never Large */
    world(0, pq_of(200), 255);
    check(F | F_10BIT);
    EXPECT((tags[3] & 7u) == 1u, "10-bit: %08x", tags[3]);
    /* 8-bit frames never read the masks: the answers above with a mask that says the opposite */
    have_masks = true;
    mask_clear(), mask_box(PANEL_LARGE);
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 1u), "8-bit, the Default panel marked, a Large one in the mask: %08x", tags[3]);
    mask_clear();
    world(0, 200);
    mark_box(PANEL_LARGE);
    check(F);
    EXPECT(tags[3] == ((seq << 5) | 5u), "8-bit, the Large panel marked, an empty mask: %08x", tags[3]);

    /* --- 10-bit frames with the newer game frame's mask: the size by the mask at the same points --- */
    const uint T = F | F_10BIT;
    reset_tags();
    world(0, pq_of(200), 255);
    mask_clear(), mask_box(PANEL_LARGE);
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 5u), "10-bit, the Large panel in the mask: %08x", tags[3]);
    check(T | F_HUD_ALWAYS);
    EXPECT(tags[3] == ((seq << 5) | 7u), "10-bit, always, the Large panel in the mask: %08x", tags[3]);
    /* the Default panel, plain and with blips and the popup: Default */
    mask_clear(), mask_box(PANEL_DEFAULT);
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 1u), "10-bit, the Default panel in the mask: %08x", tags[3]);
    mask_box(Box{ 639, 1870, 704, 1935 }), mask_box(Box{ 270, 1737, 335, 1800 }), mask_box(Box{ 64, 1526, 668, 1752 });
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 1u), "10-bit, the Default panel with blips and the popup in the mask: %08x", tags[3]);
    /* a mask with UI everywhere (a full-screen UI, or a layer that is not the game's UI), and an empty one: Default */
    mask_box(Box{ 0, 0, OW, OH });
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 1u), "10-bit, a full mask: %08x", tags[3]);
    mask_clear();
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 1u), "10-bit, an empty mask: %08x", tags[3]);
    /* the Large part without the panel's own points, 11 of the Large points, 3 of the guards: Default */
    /* only a clear answer is a vote with 10-bit frames (the Large panel, or the Default one with at most 4 of the
     * Large points): anything else leaves the last clear answer, here the Default panel's, then the Large one's */
    mask_clear(), mask_box(PANEL_DEFAULT);
    check(T);
    EXPECT((tags[3] & 7u) == 1u, "10-bit, the Default panel in the mask: %08x", tags[3]);
    mask_clear(), mask_box(Box{ 700, 1639, 899, 2106 });
    check(T);
    EXPECT((tags[3] & 7u) == 1u, "10-bit, only the part beyond the Default panel in the mask: %08x", tags[3]);
    for (int n = 11; n <= 12; n++) {
        mask_clear(), mask_box(PANEL_DEFAULT);
        for (int k = 0; k < n; k++) {
            int x, y;
            large_point(k, &x, &y);
            mask_at(x, y);
        }
        check(T);
        EXPECT((tags[3] & 7u) == (n >= 12 ? 5u : 1u), "10-bit, %d Large points in the mask: %08x", n, tags[3]);
    }
    for (int n = 2; n <= 3; n++) {
        mask_clear(), mask_box(PANEL_LARGE);
        for (int k = 0; k < n; k++) {
            int x, y;
            guard_point(k * 3, &x, &y);
            mask_at(x, y);
        }
        check(T);
        /* 3 guard points (a popup, an icon): no vote, the Large answer of the frame before stays */
        EXPECT((tags[3] & 7u) == 5u, "10-bit, %d guard points in the mask: %08x", n, tags[3]);
    }
    mask_clear(), mask_box(PANEL_DEFAULT);
    check(T);
    EXPECT((tags[3] & 7u) == 1u, "10-bit, the Default panel after the Large one: %08x (a clear answer ends the hold at once)", tags[3]);
    mask_clear();
    for (int k = 0; k < 3; k++) {
        int x, y;
        guard_point(k * 3, &x, &y);
        mask_at(x, y);
    }
    mask_box(PANEL_LARGE);
    check(T);
    EXPECT((tags[3] & 7u) == 1u, "10-bit, 3 guard points over a Large panel after the Default one: %08x", tags[3]);
    /* a frame without the masks after one that saw the Large panel (the game did not call its upscaler): it stays,
     * 600 game frames at most; a frame with them votes anew */
    mask_clear(), mask_box(PANEL_LARGE);
    check(T);
    have_masks = false;
    check(T);
    EXPECT(tags[3] == ((seq << 5) | 5u) && tags[LARGE_TAG] == 600u, "10-bit, a frame without masks: %08x, %u left", tags[3],
           tags[LARGE_TAG]);
    int kept = 1;
    for (int n = 0; n < 800; n++) {
        check(T);
        kept += (tags[3] & 4u) != 0u;
    }
    EXPECT(kept == 600 && tags[3] == ((seq << 5) | 1u), "10-bit, no masks any more: Large for %d frames, then %08x", kept, tags[3]);
    /* over a gap in the check's runs (FSR3 did not add frames for a while: a pause, a debug capture's read-out) the
     * last vote stays as it was: the layer is dropped over such a time, the frames after it have no masks, and they
     * are the ones FSR3's HUD rules by place run in. Counted down from there, one for each game frame the check runs
     * in, the first after the gap too: 600 of them in all at most (MOTION's rule: ng_hud.glsl hud_large_hold, with the
     * console captures of 2026-12-13); a frame with masks votes anew */
    have_masks = true;
    check(T);
    EXPECT((tags[3] & 7u) == 5u, "10-bit, the masks back: %08x", tags[3]);
    have_masks = false;
    seq += 5;
    check(T);
    EXPECT((tags[3] & 7u) == 5u && tags[LARGE_TAG] == 600u, "10-bit, no masks after a gap: %08x, %u left", tags[3], tags[LARGE_TAG]);
    seq--;
    check(T); /* the same game frame again: not counted twice */
    EXPECT((tags[3] & 7u) == 5u && tags[LARGE_TAG] == 600u, "10-bit, the same frame again: %08x, %u left", tags[3], tags[LARGE_TAG]);
    kept = 1;
    for (int n = 0; n < 800; n++) {
        check(T);
        kept += (tags[3] & 4u) != 0u;
    }
    EXPECT(kept == 600 && tags[3] == ((seq << 5) | 1u), "10-bit, no masks after a gap: Large for %d frames, then %08x", kept, tags[3]);
    /* the check never in two game frames in a row, never with masks: the hold still runs out after 600 of its frames */
    have_masks = true;
    check(T);
    have_masks = false;
    kept = 0;
    for (int n = 0; n < 800; n++) {
        seq += 2;
        check(T);
        kept += (tags[3] & 4u) != 0u;
    }
    EXPECT(kept == 600 && tags[LARGE_TAG] == 0u && tags[3] == ((seq << 5) | 1u), "10-bit, no masks, a run every third game frame: "
           "Large for %d runs, then %08x", kept, tags[3]);
    /* the Default panel in the mask right after a gap (the size changed in the pause menu): Default at once */
    have_masks = true;
    mask_clear(), mask_box(PANEL_LARGE);
    check(T);
    mask_clear(), mask_box(PANEL_DEFAULT);
    seq += 5;
    check(T);
    EXPECT((tags[3] & 7u) == 1u && tags[LARGE_TAG] == 0u, "10-bit, the Default panel in the mask after a gap: %08x", tags[3]);
    /* ... and a Default panel stays Default over a gap */
    have_masks = false;
    seq += 5;
    check(T);
    EXPECT((tags[3] & 7u) == 1u && tags[LARGE_TAG] == 0u, "10-bit, Default, no masks after a gap: %08x", tags[3]);
    mask_clear(), mask_box(PANEL_LARGE); /* (the Large panel in the mask again, for what follows) */
    /* the popup's votes above the Large panel seen by the mask */
    have_masks = true;
    reset_tags();
    world(0, pq_of(200), 255);
    hud(Box{ 60, 1387, 675, 1627 }, pq_of(30), pq_of(220), 255);
    check(T);
    EXPECT(votes(2) == (grid(BOXES[2]) | grid(BOXES[2]) << 16), "10-bit, the popup above the Large panel: %08x", votes(2));
    have_masks = false;

    /* the vehicle popup's votes: with the Large panel its box is 128 higher (on top of that panel) */
    const Box up = { 60, 1387, 675, 1627 };
    reset_tags();
    world(0, 200);
    mark_box(PANEL_LARGE);
    hud(up, 30, 220, 255);
    check(F);
    EXPECT(votes(2) == (grid(up) | grid(up) << 16) && grid(up) == grid(BOXES[2]), "the popup above the Large panel: %08x, want "
           "%u each", votes(2), grid(up));
    /* the same popup with the Default panel (it is not there then: the Default box sees only its lower rows) */
    reset_tags();
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    hud(up, 30, 220, 255);
    check(F);
    EXPECT((votes(2) & 0xffffu) < grid(up) && (tags[3] & 4u) == 0u, "the higher popup box with the Default panel: %08x", votes(2));
    /* and the popup at its Default place with the Default panel: every point, as before */
    reset_tags();
    world(0, 200);
    mark_box(PANEL_DEFAULT);
    hud(BOXES[2], 30, 220, 255);
    check(F);
    EXPECT(votes(2) == (grid(BOXES[2]) | grid(BOXES[2]) << 16), "the popup above the Default panel: %08x", votes(2));
}

static void test_votes()
{
    /* each element's checkerboard, marked: every grid point votes in both directions */
    for (uint e = 0; e < 6; e++) {
        reset_tags();
        world(0, 200);
        hud(BOXES[e], 30, 220, 255);
        check(F_HUD | F_HUD_EXTRA);
        for (uint k = 0; k < 6; k++) {
            const uint want = k == e ? grid(BOXES[e]) : 0u;
            EXPECT(votes(k) == (want | want << 16), "element %u drawn: votes of %u %08x, want %u each", e, k, votes(k), want);
        }
    }
    EXPECT(grid(BOXES[0]) == 360u && grid(BOXES[3]) == 3510u && grid(BOXES[5]) == 3822u, "grids %u %u %u",
           grid(BOXES[0]), grid(BOXES[3]), grid(BOXES[5]));
    /* without the game's mark: no votes (8-bit frames) */
    reset_tags();
    world(0, 200);
    for (uint e = 0; e < 6; e++)
        hud(BOXES[e], 30, 220, 0);
    check(F_HUD | F_HUD_EXTRA);
    for (uint k = 0; k < 6; k++)
        EXPECT(votes(k) == 0u, "unmarked: votes of %u %08x", k, votes(k));
    /* under a screen-wide tint (B 20 brighter): the edges still vote */
    reset_tags();
    world(0, 200);
    hud(BOXES[1], 30, 200, 255, 20);
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(votes(1) == (grid(BOXES[1]) | grid(BOXES[1]) << 16), "tinted bars: %08x", votes(1));
    /* without his element boxes (F_HUD_EXTRA off) half 1 adds nothing, and half 0 still clears the votes */
    tags[4] = tags[STATS_TAG] = 77u;
    world(0, 200);
    hud(BOXES[0], 30, 220, 255);
    check(F_HUD);
    EXPECT(tags[4] == 0u && tags[STATS_TAG] == 0u && tags[3] >> 5 == seq, "no extra: %08x %08x", tags[4], tags[STATS_TAG]);
    /* 10-bit frames: the same HUD in PQ codes votes as in SDR (hud_rgb), the alpha of every pixel 3 */
    reset_tags();
    world(0, pq_of(200), 255);
    for (uint e = 0; e < 6; e++)
        hud(BOXES[e], pq_of(30), pq_of(220), 255);
    check(F_HUD | F_HUD_EXTRA | F_10BIT);
    for (uint k = 0; k < 6; k++)
        EXPECT(votes(k) == (grid(BOXES[k]) | grid(BOXES[k]) << 16), "10-bit: votes of %u %08x", k, votes(k));
    /* ... and read without the remap (as 8-bit) the PQ checkerboard's steps are too small to vote: the remap does it */
    reset_tags();
    world(0, pq_of(200), 255);
    hud(BOXES[0], pq_of(90), pq_of(160), 255);
    check(F_HUD | F_HUD_EXTRA);
    const uint raw = votes(0);
    reset_tags();
    world(0, pq_of(200), 255);
    hud(BOXES[0], pq_of(90), pq_of(160), 255);
    check(F_HUD | F_HUD_EXTRA | F_10BIT);
    EXPECT(raw == 0u && votes(0) == (grid(BOXES[0]) | grid(BOXES[0]) << 16), "PQ steps: raw %08x remapped %08x (codes %.1f %.1f)",
           raw, votes(0), pq_of(90), pq_of(160));
}

static void test_holds()
{
    /* every element up in a moving scene: the next check holds each 60 game frames, the phone 12 */
    reset_tags();
    world(0, 200);
    for (uint e = 0; e < 6; e++)
        hud(BOXES[e], 30, 220, 255);
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(tags[15] == 0u, "holds after the first votes: %08x", tags[15]);
    check(F_HUD | F_HUD_EXTRA);
    for (uint e = 0; e < 5; e++)
        EXPECT(held(e) == (e == 3 ? 12u : 60u), "held %u: %u", e, held(e));
    /* the HUD gone: each counts down by one a check */
    world(0, 200);
    check(F_HUD | F_HUD_EXTRA); /* holds from the last votes: still the most */
    check(F_HUD | F_HUD_EXTRA);
    for (uint e = 0; e < 5; e++)
        EXPECT(held(e) == (e == 3 ? 11u : 59u), "counting down %u: %u", e, held(e));
    for (int k = 0; k < 11; k++)
        check(F_HUD | F_HUD_EXTRA);
    EXPECT(held(3) == 0u && held(0) == 48u, "phone %u money %u after 12 more", held(3), held(0));
    /* the same HUD in a still scene: its votes count but no hold starts (the middle of the screen does not move) */
    reset_tags();
    world(100, 100);
    for (uint e = 0; e < 6; e++)
        hud(BOXES[e], 30, 220, 255);
    check(F_HUD | F_HUD_EXTRA);
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(votes(0) == (grid(BOXES[0]) | grid(BOXES[0]) << 16) && tags[15] == 0u, "still scene: votes %08x holds %08x",
           votes(0), tags[15]);
    /* the phone below its 40 / 16 votes: no hold; the status bars with their own 4 / 1 */
    reset_tags();
    world(0, 200);
    hud(Box{ 2990, 1560, 2990 + 12 * 6 + 4, 1560 + 10 * 5 + 4 }, 30, 220, 255); /* 6 x 5 points of the phone's grid */
    hud(Box{ 60, 45, 60 + 12 * 4 + 4, 45 + 10 * 1 + 4 }, 30, 220, 255);         /* 4 x 1 of the bars' */
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(votes(3) == (30u | 30u << 16) && votes(1) == (4u | 4u << 16), "few: phone %08x bars %08x", votes(3), votes(1));
    check(F_HUD | F_HUD_EXTRA);
    EXPECT(held(3) == 0u && held(1) == 60u, "few: phone held %u, bars held %u", held(3), held(1));
}

/* the numbers the resolve and the planner share with the shader */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return nullptr;
    static char buf[1 << 20];
    const size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char *copy = (char *)malloc(n + 1);
    memcpy(copy, buf, n + 1);
    return copy;
}
static void test_shared(const char *resolve_path, const char *fsr3_path)
{
    char *r = slurp(resolve_path), *c = slurp(fsr3_path);
    EXPECT(r && c, "cannot read %s or %s", resolve_path, fsr3_path);
    if (!r || !c)
        return;
    /* fi_resolve.comp's element_up: the same votes as hud.comp's votes_up, the same tags */
    EXPECT(strstr(r, "(e == 1u) ? (nv >= 4u && nh >= 1u) : (e == 3u) ? (nv >= 40u && nh >= 16u) : (nv >= 6u && nh >= 3u)") &&
           strstr(r, "uint v = tags.tag[4u + e];") && strstr(r, "(tags.tag[15] >> (6u * e)) & 63u") &&
           strstr(r, "uint hudBits = tags.tag[3];") && strstr(r, "const uint STATS_TAG = 227u;") &&
           strstr(r, "const uint HUD_SHIFT = 5u;") &&
           strstr(r, "const bool map_large = hudFresh && (hudBits & 4u) != 0u;"),
           "fi_resolve.comp reads the check's answers differently");
    /* core/fsr3.c's dispatch of half 1: the stride the shader takes */
    EXPECT(strstr(c, "#define HUD_GROUPS 128u") && strstr(c, "add(shader, &b, half ? HUD_GROUPS : 1, 1, 1)"),
           "core/fsr3.c dispatches the check differently");
    free(r), free(c);
}

/* The MV-corruption counters (shaders/fsr3/fsr3_mvc.glsl). fi_mv_prep.comp's and fi_resolve.comp's lines on them, run
 * here with the shaders' own mvc_tag: the prep of game frame n (core/fsr3.c after_apply: pc.seq = n + TAG_BASE - 1)
 * counts the frame's bad cells into the frame's word and clears the next frame's; the flip of frame n (pc.seq = n +
 * TAG_BASE) reads the frame's word and the one of the frame before. In three orders on the GPU: ps5-mvfg's (the prep
 * of frame n right before its flip), NG's with the render thread a frame ahead (the prep of frame n + 1 before the
 * resolve of flip n), and the two in turn. With one frame's motion overwritten, at every place in the ring, each flip
 * must read that frame as corrupt when it is its newer frame and when it is its older one, and no other. (ps5-mvfg's
 * ring of 3 lost the older frame's answer in NG's order: the prep a frame ahead cleared that word.) Then the shaders'
 * and the core's lines themselves: these, and the words' start values */
static void test_mvc(const char *resolve_path, const char *fsr3_path, const char *prep_path)
{
    const uint TAG_BASE = 3u, FRAMES = 24u;
    for (int order = 0; order < 3; order++)
        for (uint bad = 2; bad < 2 + 8; bad++) {
            uint32_t t[256];
            memset(t, 0xff, sizeof t);
            for (uint f = 0; f < 4; f++)
                t[mvc_tag(f)] = 0u; /* core/fsr3.c work_take */
            uint prepped = 0, wrong = 0;
            const auto prep = [&](uint n) {
                const uint seq = n + TAG_BASE - 1u, nextSeq = seq + 1u;
                for (uint cell = 0; n == bad && cell < 500u; cell++)
                    if (t[mvc_tag(nextSeq)] < 1024u)
                        t[mvc_tag(nextSeq)] += 1u;
                t[mvc_tag(nextSeq + 1u)] = 0u;
            };
            prep(0);
            for (uint n = 0; n < FRAMES; n++) {
                const uint ahead = order == 1 || (order == 2 && (n & 1u)) ? 1u : 0u;
                while (prepped < n + ahead)
                    prep(++prepped);
                const uint seq = n + TAG_BASE;
                const bool cur = t[mvc_tag(seq)] >= 64u, prv = t[mvc_tag(seq - 1u)] >= 64u;
                wrong += cur != (n == bad) || prv != (n == bad + 1u);
            }
            EXPECT(wrong == 0u, "order %d, frame %u corrupt: %u flips read another answer", order, bad, wrong);
        }
    for (uint f = 0; f < 64; f++)
        EXPECT(mvc_tag(f) >= 228u && mvc_tag(f) <= 231u && mvc_tag(f) == mvc_tag(f + 4u) && mvc_tag(f) != mvc_tag(f + 1u) &&
               mvc_tag(f) != mvc_tag(f + 2u) && mvc_tag(f) != mvc_tag(f + 3u), "mvc_tag(%u) = %u", f, mvc_tag(f));
    EXPECT(mvc_tag(0xffffffffu) == 231u && mvc_tag(0u) == 228u, "the ring at the tag's wrap");
    char *r = slurp(resolve_path), *c = slurp(fsr3_path), *p = slurp(prep_path);
    EXPECT(r && c && p, "cannot read %s, %s or %s", resolve_path, fsr3_path, prep_path);
    if (r && c && p) {
        EXPECT(strstr(p, "uint nextSeq = pc.seq + 1u;") && strstr(p, "if (tags.tag[mvc_tag(nextSeq)] < 1024u)") &&
               strstr(p, "atomicAdd(tags.tag[mvc_tag(nextSeq)], 1u);") && strstr(p, "tags.tag[mvc_tag(nextSeq + 1u)] = 0u;") &&
               !strstr(p, "tags.tag[MVC_TAG"), "fi_mv_prep.comp counts or clears the counters differently");
        EXPECT(strstr(r, "bool mvCorruptCur = (tags.tag[mvc_tag(pc.seq)] >= 64u);") &&
               strstr(r, "bool mvCorruptPrv = (tags.tag[mvc_tag(pc.seq - 1u)] >= 64u);") && !strstr(r, "tags.tag[224u"),
               "fi_resolve.comp reads the counters differently");
        EXPECT(strstr(c, "(i >= 227 && i <= 232) ? 0 : ~0u;") && strstr(c, "#define TAG_BASE 3u") &&
               strstr(c, "block.seq = (uint32_t)(number + TAG_BASE - 1);") &&
               strstr(c, "const uint32_t seq = (uint32_t)(snap_used - 1 + TAG_BASE)"),
               "core/fsr3.c starts the counters or numbers the frames differently");
        /* the CPU's read for status.txt (fsr3_flow_only=): the resolve's counter of that frame and its limit */
        EXPECT(MVC_TAG == 228u && strstr(c, "#define MVC_TAG 228u") && strstr(c, "#define MVC_BAD 64u") &&
               strstr(c, "(const uint32_t *)(work + tags_at) + MVC_TAG + (flow_seq & 3u);") && strstr(c, "if (*bad >= MVC_BAD)"),
               "core/fsr3.c reads another counter than the resolve's mvCorruptCur, or by another limit");
    }
    free(r), free(c), free(p);
}

int main(int argc, char **argv)
{
    if (argc < 4) {
        printf("usage: fsr3_hud_test <fi_resolve.comp> <core/fsr3.c> <fi_mv_prep.comp>\n");
        return 2;
    }
    test_map_compass();
    test_large();
    test_votes();
    test_holds();
    test_shared(argv[1], argv[2]);
    test_mvc(argv[1], argv[2], argv[3]);
    if (fails) {
        printf("fsr3_hud_test: %d failed\n", fails);
        return 1;
    }
    printf("ok fsr3_hud_test\n");
    return 0;
}
