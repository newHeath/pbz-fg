/* motion_test.cpp - MOTION's shaders run on the PC, on made-up game frames, pass by pass as core/motion.c puts them.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Each pass is its .comp file as written, turned into C++ by tools/glsl2cpp.py (tests/host/glsl.hpp has the GLSL
 * it needs): snap for each game frame, then for the added frame prep (the clear with the dilation, as a game frame's
 * first added frame has it), keys, write, the pyramid down and up, holes and the resolve, with the blocks and flags
 * core/motion.c gives them (core/motion_flags.h for the rule settings); the HUD check's half 0 (uihud.comp) for
 * the travel cue the resolve reads; and UI motion's two halves (uimotion.comp) on masks of the game's UI layer. With
 * 10-bit frames (Run.ten) the HUD check's half 1 (the element boxes' votes) and the 10-bit resolve (NG_HDR=1) in
 * place of the 8-bit one, with the UI flags core/ui.c sets (motion_hud_flags). The resolve is built with NG_DEBUG_BUILD, so a run with debug view 13 shows which
 * rule drew each pixel: the tests read that picture (white = held by hold.glsl, yellow = the still overlay rule)
 * besides the real one.
 * The scenes are at 960 x 540 shown from a 480 x 270 render (s = 2), a quarter of 4K, at driving speed (120 shown
 * pixels a game frame here: 480 at 4K); one added frame at t = 1/2 (30 to 60). The HUD's places scale with the
 * size as the resolve scales them. The compass's per-pixel rule runs at a 4K output alone: its scene also runs at
 * 3840 x 2160, the resolve there on the part of the frame around the bar (Run.part). The Guard (guard.comp) is not run: the scenes have no "player" it would take.
 * What a test proves: the shaders' own logic on these frames. Not the console's compiler, precision or timing.
 * Usage: motion_test [rule [bits]]  (no argument: every test but `specks`, `specks10`, `asphalt`, `asphalt10`, `coarse`
 * and `coarse10`: issue #7's scene on three roads, in 8-bit frames and in 10-bit ones too, which run by their names
 * alone, with `bits` of hold_fix added if given; and `bumper`, `bumper10`, `night`, `night10`: the contact shadow's scenes over their three
 * added frames; `steep`, `steep10` [0 [level]]: its steep profile, with the car's lower part at `level`; `roadheld`,
 * `asphaltheld`, `coarseheld` and each with `10`: the plain road's held pixels by the hold's rounds, hold_fix 8 alone
 * and with 2, 32 and both)
 */
#include <cstdio>
#include <cstring>
#include <vector>

#include "glsl.hpp"
#include "chase_scene.hpp"
#include "../../common/ng_switch.h"
#include "../../core/motion_flags.h"

using namespace glsl;

#define PASS(name) namespace glsl { namespace name { void run(Env &env, int w, int h); } }
PASS(pass_snap)
PASS(pass_prep)
PASS(pass_keys)
PASS(pass_write)
PASS(pass_down)
PASS(pass_up)
PASS(pass_holes)
PASS(pass_resolve)
PASS(pass_hud0)
PASS(pass_uimo0)
PASS(pass_uimo1)
PASS(pass_resolveh)
PASS(pass_hud1)

static int fails;
#define EXPECT(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL motion_test:%d: %s: ", __LINE__, #cond); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            fails++; \
        } \
    } while (0)

/* shaders/common/ng_motion.glsl's block and flags; ng_ui.glsl's block (the same members, so the same C++ layout as
 * the generated passes: glsl2cpp's run() checks the size) */
struct NgMotion {
    ivec2 render_size, display_size;
    float t;
    uint cur, prev, flags;
    ivec2 fine_size;
    uint fine, reach;
    ivec2 coarse_size;
    uint coarse, pad1;
};
struct NgUi {
    uint flags, frame, maskB, maskA, list, ntimes;
    float t0, t1;
    ivec2 render_size;
    float to_render;
    uint snapB;
    ivec2 display_size;
    uint sampB, result;
};
enum : uint { FLAG_PREV = 1u, FLAG_LEVEL0 = 4u, FLAG_VIEW = 16u };
/* ng_hud.glsl's UI flags: the masks of A and B there, the exact masks in use, the HUD rules, hud 1 (always up), the
 * element boxes, hud 0 with no UI layer in use, 10-bit buffers, hud_fix 8 (ps5-mvfg's nearhudskip) */
enum : uint { UI_MASKS = 1u, UI_EXACT = 2u, UI_HUD = 16u, UI_ALWAYS = 32u, UI_BOXES = 64u, UI_MARKS_ONLY = 128u,
              UI_HDR = 256u, UI_NEARHUD_SKIP = 1024u, UI_MASK_B = 2048u };
static const uint UI_WORDS = 6u * 120u * 2160u + 3u * 4096u + 2u * 8160u + 3u * 8160u * 8u, ST_WORDS = 32u + 256u;
static const uint ST_DRIVE = 18u; /* ng_ui.glsl: the travel cue's state word (ng_hud.glsl drive_next) */
/* ng_ui.glsl: the HUD check's answer, the elements' votes (1..5); ng_hud.glsl: its bits */
static const uint ST_HUD = 0u, ST_VOTES = 1u, HUD_MAP = 1u, HUD_COMPASS = 2u, HUD_SHIFT = 5u, HUD_ELEMENTS = 5u;
static const uint ST_MAP_LARGE = 19u; /* ng_ui.glsl: the Large panel's hold counter (ng_hud.glsl hud_large_hold) */
static const uint HUD_LARGE = 4u; /* ng_hud.glsl: the minimap's panel is the Large one (NG's own) */
static const uint HUD_GROUPS = 128u; /* core/ui.c: half 1's work groups of 8 x 8, dispatched HUD_GROUPS * 8 x 8 */

static const int W = 960, H = 540, RW = 480, RH = 270, S = 2, LEVELS = 10;

/* a game frame: its shown picture (rgba8 values / 255), its motion (render texels, to the frame before) and depth; at
 * the scenes' size unless one asks for another (the compass's 4K run), rendered at 1 / S of it */
struct Frame {
    int w, h, rw, rh;
    std::vector<vec4> rgba, motion, depth;
    explicit Frame(int width = W, int height = H, int render_w = 0, int render_h = 0)
        : w(width), h(height), rw(render_w ? render_w : width / S), rh(render_h ? render_h : height / S),
          rgba((size_t)width * (size_t)height), motion((size_t)rw * (size_t)rh), depth((size_t)rw * (size_t)rh)
    {
    }
};

static float q8(float v) { return (float)(int)(clamp(v, 0.0f, 255.0f) + 0.5f) / 255.0f; } /* a byte of the frame */

/* the settings a run takes (their defaults unless a test says otherwise) and what it gives */
struct Run {
    int32_t same_place = NG_DEF_same_place, hold_fix = NG_DEF_hold_fix, pan_fix = NG_DEF_pan_fix;
    int32_t hud_fix = NG_DEF_hud_fix;
    bool ten = false;                       /* 10-bit frames: the HUD check's half 1 and the 10-bit resolve */
    uint ui_flags = UI_HUD | UI_MARKS_ONLY; /* hud 0, no UI layer: the rules by the game's mark; with ten UI_HDR too.
                                             * hud_fix's flags are added as core/ui.c adds them (motion_hud_flags) */
    uint votes[5] = {};                     /* ten: the elements' votes half 1 left (ST_VOTES) */
    uint view = 0;                          /* debug view (13: the rule per pixel) */
    uint drive = 0;                         /* the travel cue's word (ST_DRIVE) as the HUD check left it; 0: none for
                                             * this frame (the hold runs, as before the cue) */
    bool compass = false;                   /* the HUD check saw the compass up (ST_HUD's HUD_COMPASS for this frame) */
    bool check = false;                     /* the HUD check's half 0 runs on the frames before the resolve, its
                                             * answer in place of `compass` (the travel cue stays `drive`). With ten:
                                             * as core/ui.c plans it there, before half 1 */
    int map_mask = 0;                       /* ten and check: B's "any UI" mask, as the mask pass leaves it with a layer
                                             * in use (UI_MASK_B is set with it). 0 no layer in use: no masks; 1 the
                                             * Default minimap panel; 2 the Large one; 3 the Large one under UI over the
                                             * whole lower left quarter of the layer (the guard points too) */
    uint hud_on = 0, hud_off = 0;           /* bits put into / taken out of the check's answer before the resolve (with
                                             * hud_on the answer is this frame's) */
    uint hud_before = 0, large_left = 0;    /* check: the state the check finds, ST_HUD (its last answer and the frame it
                                             * ran in; this run's frame is 2) and ST_MAP_LARGE (the Large panel's hold) */
    uint hud_word = 0;                      /* ST_HUD as the resolve read it */
    ivec2 part = ivec2(0);                  /* not 0: the resolve runs on the pixels x < part.x, y < part.y alone (the
                                             * rest of `out` stays 0); every other pass on the whole frame */
    ivec2 from = ivec2(0);                  /* ... and from this pixel on */
    float t = 0.5f;                         /* the added frame's time */
    bool sums = true;                       /* the run counts in the sums below */
    std::vector<uint8_t> out = std::vector<uint8_t>(W * H * 4); /* the added frame, at the frames' size */
};

/* sums over what the passes wrote in every run of this test (the field after the holes pass, the resolve's picture):
 * a change that must keep the picture bit for bit keeps both (printed at the end) */
static uint64_t sum_field = 1469598103934665603ull, sum_picture = 1469598103934665603ull;
static uint64_t sum_picture8 = 1469598103934665603ull; /* the 8-bit runs' pictures alone */
static int sum_runs, sum_runs8;
static void sum_add(uint64_t *sum, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        *sum = (*sum ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
}

static bool map_in4(float x, float y, bool large, float grow); /* the minimap's panel (test 12) */

/* core/motion.c motion_ready + motion_emit for one added frame at t = 1/2 from A (older) and B (newer), at their size */
static void generate(const Frame &A, const Frame &B, Run &run)
{
    const int W = A.w, H = A.h, RW = A.rw, RH = A.rh; /* this run's sizes (the scenes' own unless the frames say else) */
    run.out.resize((size_t)W * (size_t)H * 4u);
    const uint texels = (uint)(RW * RH), slotA = 0, slotB = texels * 2u;
    int lw[LEVELS], lh[LEVELS];
    uint at[LEVELS], cells = 0;
    for (int i = 0, w = RW, h = RH; i < LEVELS; i++, w = (w + 1) / 2, h = (h + 1) / 2)
        lw[i] = w, lh[i] = h, at[i] = cells * 2u, cells += (uint)(w * h);
    std::vector<uint32_t> snap(texels * 2u * 3u), dil(texels * 2u), keys(texels), field(cells * 2u), uibuf(UI_WORDS),
        uist(ST_WORDS);
    Env env = {};
    env.NgSnap = snap.data(), env.NgDil = dil.data(), env.NgKeys = keys.data(), env.NgField = field.data();
    env.NgUiBuf = uibuf.data(), env.NgUiState = uist.data();
    uist[ST_DRIVE] = run.drive;
    uist[ST_HUD] = run.hud_before, uist[ST_MAP_LARGE] = run.large_left;
    NgMotion blk = {};
    blk.render_size = ivec2(RW, RH), blk.display_size = ivec2(W, H);
    env.NgMotion = &blk, env.NgMotion_size = sizeof blk;
    /* the snapshots: A's into slot 0, B's into slot 1 (motion.c: snap_stage's block.cur) */
    for (int k = 0; k < 2; k++) {
        const Frame &f = k ? B : A;
        blk.cur = k ? slotB : slotA;
        env.motion = sampler2D{ f.motion.data(), RW, RH };
        env.depth = sampler2D{ f.depth.data(), RW, RH };
        pass_snap::run(env, RW, RH);
    }
    blk.t = run.t, blk.cur = slotB, blk.prev = slotA;
    const uint flags = FLAG_PREV | motion_rule_flags(run.same_place, run.hold_fix, run.pan_fix) |
                       (run.view ? FLAG_VIEW | run.view << 8 : 0u);
    auto pair = [&](int i) {
        blk.flags = flags | (i == 0 ? FLAG_LEVEL0 : 0u);
        blk.fine_size = ivec2(lw[i], lh[i]), blk.fine = at[i], blk.reach = at[6]; /* motion.c's REACH_LEVEL */
        blk.coarse_size = ivec2(lw[i + 1], lh[i + 1]), blk.coarse = at[i + 1];
    };
    pair(0);
    pass_prep::run(env, RW, RH);
    pass_keys::run(env, RW, RH);
    pass_write::run(env, RW, RH);
    for (int i = 0; i < LEVELS - 1; i++)
        pair(i), pass_down::run(env, lw[i + 1], lh[i + 1]);
    for (int i = LEVELS - 2; i >= 0; i--)
        pair(i), pass_up::run(env, lw[i], lh[i]);
    pair(0);
    pass_holes::run(env, RW, RH);
    NgUi ui = {};
    ui.flags = run.ui_flags | motion_hud_flags(run.hud_fix, run.ten, run.ui_flags);
    ui.frame = 2, ui.ntimes = 1, ui.t0 = 0.5f, ui.t1 = 0.5f;
    ui.render_size = ivec2(RW, RH), ui.display_size = ivec2(W, H), ui.to_render = (float)RW / 3840.0f;
    env.NgUi = &ui, env.NgUi_size = sizeof ui;
    env.older = sampler2D{ A.rgba.data(), W, H };
    env.newer = sampler2D{ B.rgba.data(), W, H };
    env.dst = image2D{ run.out.data(), W, H };
    if (run.ten && run.check) {
        /* the mask pass's work for B (slot 0, plane 0: one bit a pixel of the 3840 x 2160 layer), then half 0 */
        if (run.map_mask) {
            ui.flags |= UI_MASK_B, ui.maskB = 0u;
            for (int y = 1080; y < 2160; y++)
                for (int x = 0; x < 1920; x++)
                    if (run.map_mask == 3 || map_in4((float)x + 0.5f, (float)y + 0.5f, run.map_mask >= 2, 0.0f))
                        uibuf[(uint)y * 120u + (uint)(x >> 5)] |= 1u << (x & 31);
        }
        pass_hud0::run(env, 1, 1);
        uist[ST_DRIVE] = run.drive;
    } else if (run.ten) {
        /* what the HUD check's half 0 leaves with 10-bit buffers in a first frame: no holds, no votes, the minimap up
         * (the 10-bit resolve holds it by its place); then half 1's votes when the boxes are on, as core/ui.c plans it */
        uist[ST_HUD] = (ui.frame << HUD_SHIFT) | HUD_MAP | ((ui.flags & UI_ALWAYS) ? HUD_COMPASS : 0u);
    }
    if (run.ten) {
        if (ui.flags & UI_BOXES)
            pass_hud1::run(env, (int)(HUD_GROUPS * 8u), 8);
        for (uint e = 0; e < HUD_ELEMENTS; e++)
            run.votes[e] = uist[ST_VOTES + e];
        if (run.compass)
            uist[ST_HUD] |= HUD_COMPASS;
        uist[ST_HUD] = (uist[ST_HUD] | run.hud_on) & ~run.hud_off;
        run.hud_word = uist[ST_HUD];
        env.x0 = run.from.x, env.y0 = run.from.y;
        pass_resolveh::run(env, run.part.x ? run.part.x : W, run.part.y ? run.part.y : H);
        env.x0 = env.y0 = 0;
    } else {
        /* the HUD check's answer (0: none for this frame, as no check ran) */
        if (run.compass)
            uist[ST_HUD] = (ui.frame << HUD_SHIFT) | HUD_COMPASS;
        if (run.check) {
            pass_hud0::run(env, 1, 1);
            uist[ST_DRIVE] = run.drive;
        }
        if (run.hud_on)
            uist[ST_HUD] = (ui.frame << HUD_SHIFT) | (uist[ST_HUD] >> HUD_SHIFT == ui.frame ? uist[ST_HUD] & 31u : 0u) | run.hud_on;
        uist[ST_HUD] &= ~run.hud_off;
        run.hud_word = uist[ST_HUD];
        env.x0 = run.from.x, env.y0 = run.from.y;
        pass_resolve::run(env, run.part.x ? run.part.x : W, run.part.y ? run.part.y : H);
        env.x0 = env.y0 = 0;
    }
    if (!run.sums)
        return;
    sum_add(&sum_field, field.data(), field.size() * 4);
    sum_add(&sum_picture, run.out.data(), run.out.size());
    sum_runs++;
    if (!run.ten)
        sum_add(&sum_picture8, run.out.data(), run.out.size()), sum_runs8++;
}

/* debug view 13 at p: the rule that drew the pixel, by its colour over the dimmed picture (resolve.comp's end) */
enum { R_WARP, R_BAND, R_HELD, R_STILL, R_OTHER };
static int rule_at(const Run &r, int x, int y)
{
    const uint8_t *o = &r.out[4 * (y * W + x)];
    const int R = o[0], G = o[1], B = o[2];
    if (B >= 176 && R >= 176 && G >= 176)
        return R_HELD; /* white: rule 10, held by hold.glsl */
    if (R >= 176 && G >= 176 && B < 80)
        return R_STILL; /* yellow: rule 2, the still overlay */
    if (R >= 176 && G >= 88 && G < 168 && B < 80)
        return R_BAND; /* orange: the exit band, warped */
    if (R < 80 && G < 80 && B < 80)
        return R_WARP; /* the dimmed picture alone: warped */
    return R_OTHER;
}

static int count_rule(const Run &r, int x0, int y0, int x1, int y1, int rule, int *all)
{
    int n = 0, a = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++, a++)
            n += rule_at(r, x, y) == rule;
    if (all)
        *all = a;
    return n;
}

/* hash() and noise(), the smooth noise of the world: tests/host/chase_scene.hpp */

static void set_px(Frame &f, int x, int y, float r, float g, float b)
{
    f.rgba[y * W + x] = vec4(q8(r), q8(g), q8(b), 0.0f); /* alpha 0: a world pixel by the game's mark */
}
/* the render texels: one motion (render texels, to the frame before) and metres for the whole frame */
static void set_field(Frame &f, vec2 m, float metres)
{
    for (int i = 0; i < f.rw * f.rh; i++)
        f.motion[i] = vec4(m.x, m.y, 0, 0), f.depth[i] = vec4(0.05f / metres, 0, 0, 0);
}

/* ---- 1. same_place: a place the motion does not describe, where the UI is not known ----
 * A textured background pans at driving speed (120 px a game frame) behind the player's car, which stays put on the
 * screen near the camera. A patch at a fixed place on the screen, the same in both game frames, carries the
 * background's motion and no UI mark: something the game's vectors do not describe (an overlay with 10-bit buffers
 * and no UI masks, where no rule by the mark can see it). ps5-mvfg keeps it in place by his still-pixel mean (rule 2
 * here) in both of his settings (same_place 1 and 2); with the rules off (same_place 0, the default, as 1.0.0-beta1)
 * it is warped away and the background shows through. */
static void scene_overlay(Frame &A, Frame &B)
{
    const float V = 120.0f; /* the background's move from A to B, shown pixels, to the right */
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float u = (float)x - shift, n = noise(u, (float)y);
                float r = 40 + 180 * n, g = 60 + 150 * noise(u + 999.0f, (float)y), b = 90 + 100 * n;
                if (x >= 400 && x < 560 && y >= 280 && y < 370) /* the car */
                    r = 30 + 40 * noise((float)x * 3, (float)y * 3), g = 30, b = 120;
                if (x >= 600 && x < 640 && y >= 100 && y < 160) /* the overlay: narrower than half the move, so no warped
                                                                   sample of the pixels measured lands on it */
                    r = 230, g = 40, b = 40;
                set_px(f, x, y, r, g, b);
            }
        set_field(f, vec2(-V / S, 0.0f), 80.0f);
        for (int y = 140; y < 185; y++)
            for (int x = 200; x < 280; x++) /* the car's texels: no motion, 6 m away */
                f.motion[y * RW + x] = vec4(0.0f), f.depth[y * RW + x] = vec4(0.05f / 6.0f, 0, 0, 0);
    }
}

static int overlay_kept(const Run &r)
{
    int bad = 0;
    for (int y = 110; y < 150; y++)
        for (int x = 605; x < 635; x++) {
            const uint8_t *o = &r.out[4 * (y * W + x)];
            bad += o[0] < 222 || o[1] > 48 || o[2] > 48;
        }
    return bad; /* pixels of the overlay not shown as it is (of 1200) */
}

static void test_same_place(void)
{
    Frame A, B;
    scene_overlay(A, B);
    /* the default, same_place 0: the rules nowhere, as 1.0.0-beta1, also where the UI is not known (hud 2, no UI
     * masks): the overlay is warped away, the pixels keep their detail */
    EXPECT(NG_DEF_same_place == 0, "same_place's default is %d", NG_DEF_same_place);
    Run off;
    off.ui_flags = 0;
    generate(A, B, off);
    EXPECT(overlay_kept(off) > 1100, "same_place 0, UI not known: the overlay was kept (%d lost), as only 1 and 2 do",
           overlay_kept(off));
    off.view = 13;
    generate(A, B, off);
    int all;
    EXPECT(count_rule(off, 0, 0, W, H, R_STILL, &all) == 0, "same_place 0: rule 2 on %d pixels",
           count_rule(off, 0, 0, W, H, R_STILL, nullptr));
    Run marks0; /* the default with hud 0 too */
    marks0.view = 13;
    generate(A, B, marks0);
    EXPECT(count_rule(marks0, 0, 0, W, H, R_STILL, nullptr) == 0, "same_place 0 with the mark: rule 2 on %d pixels",
           count_rule(marks0, 0, 0, W, H, R_STILL, nullptr));

    Run hud2; /* same_place 2 (his nostillmean), hud 2, no UI masks: the UI is not known */
    hud2.same_place = 2, hud2.ui_flags = 0;
    generate(A, B, hud2);
    const int lost = overlay_kept(hud2);
    EXPECT(lost == 0, "same_place 2, UI not known: %d of 1200 overlay pixels not kept (ps5-mvfg keeps them)", lost);
    hud2.view = 13;
    generate(A, B, hud2);
    const int still = count_rule(hud2, 605, 110, 635, 150, R_STILL, &all);
    EXPECT(still == all, "same_place 2, UI not known: rule 2 on %d of %d overlay pixels", still, all);

    Run marks; /* same_place 2 with hud 0: the rules by the game's mark know the UI; nostillmean leaves the two rules out */
    marks.same_place = 2;
    generate(A, B, marks);
    EXPECT(overlay_kept(marks) > 1100, "same_place 2 with the mark: the overlay was kept (%d lost), as only same_place 1 does",
           overlay_kept(marks));
    Run every;
    every.same_place = 1;
    generate(A, B, every);
    EXPECT(overlay_kept(every) == 0, "same_place 1 with the mark: %d overlay pixels not kept", overlay_kept(every));
    /* the background beside the overlay is warped in every case (not held in place) */
    const int warped = count_rule(hud2, 600, 200, 700, 260, R_WARP, &all);
    EXPECT(warped * 100 >= all * 99, "the background beside the overlay: %d of %d warped", warped, all);
    printf("  same_place: overlay pixels lost: 0 (hud 2) %d, 2 (hud 2) %d, 2 (mark) %d, 1 (mark) %d (of 1200)\n",
           overlay_kept(off), lost, overlay_kept(marks), overlay_kept(every));
}

/* ---- 2. hold_fix 1: the hold's half-way test at the screen's lower edge ----
 * Driving forward at speed: the road runs down the screen, 120 px a game frame. At t = 1/2 its bottom 60 rows are the
 * exit band: what is there has left the screen in B. hold.glsl's half-way test reads B at c - m/2, below the screen
 * for those rows: the read clamps to B's last rows, here a dark line on the road that has just reached them, and the
 * band's smooth road was held (shown unmoved) as if it were the car's shadow. */
static void scene_band(Frame &A, Frame &B)
{
    const float V = 120.0f; /* down */
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float v = (float)y - shift; /* the road's own row */
                float g = 120 + 2 * noise((float)x, v);
                if (v >= 412 && v < 420) /* a dark line across the road: B's rows 532..539, A's 412..419 */
                    g = 40;
                set_px(f, x, y, g, g, g);
            }
        set_field(f, vec2(0.0f, -V / S), 8.0f);
    }
}

static void test_hold_edge(void)
{
    Frame A, B;
    scene_band(A, B);
    /* rows 490..523: their half-way place in B lies 60 px further down, below the screen; their own place, their A
     * sample and its half-way place are smooth road (the line is in neither) */
    Run fixed;
    fixed.view = 13, fixed.hold_fix = 1;
    generate(A, B, fixed);
    int all;
    const int held = count_rule(fixed, 300, 490, 900, 524, R_HELD, &all);
    const int band = count_rule(fixed, 300, 490, 900, 524, R_BAND, nullptr);
    EXPECT(NG_DEF_hold_fix == 9, "hold_fix's default is %d (9: bits 1 and 8; bit 2 off until a console A/B)", NG_DEF_hold_fix);
    EXPECT(held == 0, "hold_fix 1: %d of %d pixels of the exit band held by a read past the screen's edge", held, all);
    EXPECT(band == all, "hold_fix 1: %d of %d pixels of the exit band warped as the band", band, all);
    Run old; /* ps5-mvfg's main, hold_fix 0 */
    old.view = 13, old.hold_fix = 0;
    generate(A, B, old);
    const int held0 = count_rule(old, 300, 490, 900, 524, R_HELD, nullptr);
    EXPECT(held0 > all / 2, "hold_fix 0 (ps5-mvfg's main): only %d of %d held; the scene no longer shows the edge read", held0, all);
    /* above the band, where both half-way places are on the screen, nothing is held either way */
    EXPECT(count_rule(fixed, 300, 300, 900, 400, R_HELD, nullptr) == 0, "road held above the band");
    printf("  hold_fix 1: exit band rows 490..523 held %d of %d (hold_fix 0: %d)\n", held, all, held0);
}

/* ---- 3. hold_fix 2: the box around the car ----
 * The player's car stays put on the screen while the road runs down under it at speed. The road is lit by the view:
 * the same point is brighter seen far off (higher on the screen, A's sample) than near (B's), here 13 % over the
 * move of a game frame (about 20 of 255), with a smooth surface. The tests on means read that as a shadow and held
 * the road all round the car (the box). Beside the car a real shadow stays on the screen, at half the light. Below
 * the car a strip of road comes out from under it (holes at t = 1/2): no rule of this test is asked there. */
static void scene_box(Frame &A, Frame &B)
{
    const float V = 120.0f;
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float v = (float)y - shift, light = 1.3f - 0.6f * (float)y / (float)H;
                float r = (130 + 3 * noise((float)x, v)) * light, g = r, b = r * 0.9f;
                if (x >= 600 && x < 700 && y >= 300 && y < 370) /* the car's shadow, on the screen in both */
                    r *= 0.5f, g *= 0.5f, b *= 0.5f;
                if (x >= 400 && x < 560 && y >= 280 && y < 370) /* the car */
                    r = 30 + 40 * noise((float)x * 3, (float)y * 3), g = 30, b = 120;
                set_px(f, x, y, r, g, b);
            }
        set_field(f, vec2(0.0f, -V / S), 7.0f);
        for (int y = 140; y < 185; y++)
            for (int x = 200; x < 280; x++)
                f.motion[y * RW + x] = vec4(0.0f), f.depth[y * RW + x] = vec4(0.05f / 6.0f, 0, 0, 0);
    }
}

static void test_hold_dark(void)
{
    Frame A, B;
    scene_box(A, B);
    Run box; /* hold_fix 1 alone */
    box.view = 13, box.hold_fix = 1;
    generate(A, B, box);
    int left, right, shadow_all;
    const int road0 = count_rule(box, 250, 150, 360, 480, R_HELD, &left) + count_rule(box, 740, 150, 900, 480, R_HELD, &right);
    const int road_all = left + right;
    Run dark;
    dark.view = 13, dark.hold_fix = 3;
    generate(A, B, dark);
    const int road = count_rule(dark, 250, 150, 360, 480, R_HELD, nullptr) + count_rule(dark, 740, 150, 900, 480, R_HELD, nullptr);
    const int shadow = count_rule(dark, 615, 315, 685, 355, R_HELD, &shadow_all);
    const int shadow0 = count_rule(box, 615, 315, 685, 355, R_HELD, nullptr);
    EXPECT(road0 > road_all / 4, "hold_fix 1: only %d of %d road pixels held; the scene no longer shows the box", road0, road_all);
    EXPECT(road * 50 <= road_all, "hold_fix 3: %d of %d road pixels around the car held (the box)", road, road_all);
    EXPECT(shadow == shadow_all, "hold_fix 3: the car's shadow held on %d of %d pixels only", shadow, shadow_all);
    EXPECT(shadow0 == shadow_all, "hold_fix 1: the car's shadow held on %d of %d pixels only", shadow0, shadow_all);
    printf("  hold_fix 2: road held %d of %d (hold_fix 1: %d); shadow held %d of %d (hold_fix 1: %d)\n", road, road_all, road0,
           shadow, shadow_all, shadow0);
}

/* ---- 4. ps5-mvfg's TEST 5Y: the HUD's places skipped only without the exact UI masks ----
 * Driving forward at speed, as in 2: the road runs down the screen, 120 px a game frame, and its bottom 60 rows are
 * the exit band at t = 1/2 (B's sample below the screen). In A alone a thin pole stands nearer, one render texel wide
 * and moving as the road does: a band pixel next to it fails A's neighbour depth test, so neither sample is visible
 * and B's is off the screen. The resolve's off-screen rule then keeps the nearer game frame as it is, except where
 * the HUD is drawn (nearhud: the corner beside the minimap, x < 850 and y > 1600 at 4K, and the top 300 rows); there
 * it blends. Since his 5Y the corner is no longer skipped with the exact masks: the UI pixels are the nearer frame's
 * after these rules anyway. Two poles: one in that corner (render column 50), one right of it (column 200). */
static void scene_corner(Frame &A, Frame &B)
{
    scene_band(A, B);
    for (int y = 0; y < RH; y++)
        for (int x : { 50, 200 })
            A.depth[y * RW + x] = vec4(0.05f / 4.0f, 0, 0, 0);
}

/* debug view 1 at p (resolve.comp: red = a hole, blue = neither sample visible: half the farther sample or a blend,
 * full the nearer game frame as it is) */
static bool kept_at(const Run &r, int x, int y)
{
    const uint8_t *o = &r.out[4 * (y * W + x)];
    return o[0] == 255 && o[1] == 0 && o[2] == 255;
}
static bool blended_at(const Run &r, int x, int y)
{
    const uint8_t *o = &r.out[4 * (y * W + x)];
    return o[0] == 255 && o[1] == 0 && o[2] >= 126 && o[2] <= 129;
}

/* the exit band at the top: the road runs up the screen (reversing), and B is brighter by 10 than A. The band's
 * seam work (seam_feather) matches the band's brightness to B's above it: there in the top 300 rows only since 5Y,
 * and only with the exact masks */
static void scene_top_band(Frame &A, Frame &B)
{
    const float V = 120.0f; /* up */
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? -V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float g = 100 + 60 * noise((float)x, (float)y - shift) + (k ? 10.0f : 0.0f);
                set_px(f, x, y, g, g, g);
            }
        set_field(f, vec2(0.0f, V / S), 8.0f);
    }
}

static void test_nearhud(void)
{
    Frame A, B;
    scene_corner(A, B);
    const uint layer = UI_HUD | UI_MASKS; /* a UI layer, both masks there, the self-check not agreeing: not exact */
    Run why; /* the scene: A not visible beside the poles for its nearer neighbour (debug view 11 green) */
    why.view = 11, why.ui_flags = layer | UI_EXACT;
    generate(A, B, why);
    const int xs[] = { 98, 99, 102, 103, 402, 403 }; /* beside the poles (shown columns 100..101 and 400..401) */
    for (int x : xs) {
        const uint8_t *o = &why.out[4 * (500 * W + x)];
        EXPECT(o[0] == 0 && o[1] == 255 && o[2] == 0, "x %d: A not thrown out by its neighbour's depth (%d %d %d)", x, o[0], o[1], o[2]);
    }
    Run exact, plain, skip;
    exact.view = plain.view = skip.view = 1;
    exact.ui_flags = layer | UI_EXACT, plain.ui_flags = layer, skip.ui_flags = layer | UI_EXACT | UI_NEARHUD_SKIP;
    generate(A, B, exact);
    generate(A, B, plain);
    generate(A, B, skip);
    int corner = 0, kept_exact = 0, kept_plain = 0, kept_skip = 0;
    for (int y = 485; y < 535; y++) /* the band's rows, in the corner (x < 212.5, y > 400.0 here) */
        for (int x : { 98, 99, 102, 103 }) {
            corner++;
            kept_exact += kept_at(exact, x, y);
            kept_plain += blended_at(plain, x, y);
            kept_skip += blended_at(skip, x, y);
        }
    EXPECT(kept_exact == corner, "5Y, the exact masks: the corner's band kept on %d of %d pixels", kept_exact, corner);
    EXPECT(kept_plain == corner, "no exact masks: the corner's band blended (as before 5Y) on %d of %d pixels", kept_plain, corner);
    EXPECT(kept_skip == corner, "hud_fix 8: the corner's band blended (as before 5Y) on %d of %d pixels", kept_skip, corner);
    /* right of the corner the rule runs either way */
    int right = 0, right_all = 0;
    for (int y = 485; y < 535; y++)
        for (int x : { 402, 403 })
            right_all += 3, right += kept_at(exact, x, y) + kept_at(plain, x, y) + kept_at(skip, x, y);
    EXPECT(right == right_all, "right of the corner: the band kept on %d of %d pixels", right, right_all);

    /* the top 300 rows (75 here): the seam's brightness matched with the exact masks, not without them or with hud_fix 8 */
    Frame A2, B2;
    scene_top_band(A2, B2);
    Run top_exact, top_plain, top_skip;
    top_exact.ui_flags = layer | UI_EXACT, top_plain.ui_flags = layer, top_skip.ui_flags = layer | UI_EXACT | UI_NEARHUD_SKIP;
    generate(A2, B2, top_exact);
    generate(A2, B2, top_plain);
    generate(A2, B2, top_skip);
    int n = 0, lifted = 0, same = 0;
    for (int y = 4; y < 40; y++) /* the band, more than 12 px from B's sample's edge (no B row mixed in) */
        for (int x = 300; x < 660; x += 3) {
            const int i = 4 * (y * W + x), d = top_exact.out[i] - top_skip.out[i];
            n++;
            lifted += d >= 8 && d <= 12;
            same += top_plain.out[i] == top_skip.out[i];
        }
    EXPECT(lifted == n, "5Y, the exact masks: the top band's brightness matched on %d of %d pixels", lifted, n);
    EXPECT(same == n, "the top band without the exact masks and with hud_fix 8 alike on %d of %d pixels", same, n);
    printf("  nearhud (5Y): corner kept %d of %d with the exact masks; top band matched %d of %d\n", kept_exact, corner, lifted, n);
}

/* ---- 8. ps5-mvfg's travel cue (his TEST 5V, #230): the hold only while the player travels over the ground ----
 * First the resolve with the cue as the HUD check leaves it, on test 3's scene (the car's shadow on the screen in both
 * frames while the road runs under it, held): no cue for the frame (as before the cue), travelling, on foot, on foot
 * with hold_fix 4 (his holdalways). Then the HUD check's half 0 itself (uihud.comp) on B's snapshot of three scenes,
 * three game frames each: a ground plane below a sky, the player at 62 % of the height on it (the depth of the ground
 * there), and the camera driving forward at 0.5 m a game frame, turning on the spot (every texel 25 render pixels
 * across, the player too), or walking forward at 0.1 m */
static uint drive_word(uint frame, uint latch) { return frame << 8 | latch; }

static void test_travel(void)
{
    Frame A, B;
    scene_box(A, B);
    Run none, drive, foot, always;
    none.view = drive.view = foot.view = always.view = 13;
    drive.drive = drive_word(2u, 45u), foot.drive = drive_word(2u, 0u), always.drive = foot.drive, always.hold_fix = NG_DEF_hold_fix | 4;
    generate(A, B, none);
    generate(A, B, drive);
    generate(A, B, foot);
    generate(A, B, always);
    int all;
    const int held = count_rule(none, 615, 315, 685, 355, R_HELD, &all);
    const int held_foot = count_rule(foot, 0, 0, W, H, R_HELD, nullptr);
    EXPECT(held == all, "no cue for the frame: the shadow held on %d of %d pixels", held, all);
    EXPECT(drive.out == none.out && always.out == none.out, "travelling or hold_fix 4: not the picture of the hold as before");
    EXPECT(held_foot == 0, "on foot: %d pixels held", held_foot);
    Run none_pic, foot_pic; /* the real pictures: on foot the shadow comes from r17 or the warp, not held */
    foot_pic.drive = foot.drive;
    generate(A, B, none_pic);
    generate(A, B, foot_pic);
    int differ = 0;
    for (int i = 0; i < W * H; i++)
        differ += memcmp(&none_pic.out[4 * i], &foot_pic.out[4 * i], 4) != 0;
    EXPECT(differ > 0, "on foot: the picture the same as with the hold");

    /* the cue's count, in the HUD check's half 0 */
    const uint texels = RW * RH;
    std::vector<uint32_t> snap(texels * 2u), uibuf(UI_WORDS), uist(ST_WORDS);
    Env env = {};
    env.NgSnap = snap.data(), env.NgUiBuf = uibuf.data(), env.NgUiState = uist.data();
    env.older = sampler2D{ A.rgba.data(), W, H };
    env.newer = sampler2D{ B.rgba.data(), W, H };
    NgUi ui = {};
    ui.flags = UI_HUD, ui.render_size = ivec2(RW, RH), ui.display_size = ivec2(W, H), ui.snapB = 0u;
    env.NgUi = &ui, env.NgUi_size = sizeof ui;
    uint latch[3];
    for (int sc = 0; sc < 3; sc++) {
        const float v = sc == 0 ? 0.5f : sc == 2 ? 0.1f : 0.0f; /* forward, metres a game frame */
        for (int y = 0; y < RH; y++)
            for (int x = 0; x < RW; x++) {
                const uint i = (uint)(y * RW + x) * 2u;
                if (y <= RH * 45 / 100) { /* the sky: depth 0 and the game's no-motion vector */
                    snap[i] = packHalf2x16(vec2(-10000.0f)), snap[i + 1u] = floatBitsToUint(0.0f);
                    continue;
                }
                const float z = 3.0f * (float)RH / ((float)y - 0.45f * (float)RH); /* the ground, metres */
                const vec2 m = sc == 1 ? vec2(25.0f, 0.0f) : vec2(-((float)x - (float)(RW / 2)) * v / z, 0.0f);
                snap[i] = packHalf2x16(m), snap[i + 1u] = floatBitsToUint(0.05f / z);
            }
        uist[ST_DRIVE] = 0u;
        for (uint fr = 10u; fr < 13u; fr++) {
            ui.frame = fr;
            pass_hud0::run(env, 1, 1);
        }
        EXPECT(uist[ST_DRIVE] >> 8 == 12u, "scene %d: the cue not written for frame 12 (%08x)", sc, uist[ST_DRIVE]);
        latch[sc] = uist[ST_DRIVE] & 63u;
        /* the setting hud 2 with a UI layer in use (core/ui.c: half 0 for the minimap's size alone): the answer is
         * written, the cue is not, so the resolve keeps the hold on as it does there without the check */
        const uint cue = uist[ST_DRIVE];
        ui.flags = 0u;
        for (uint fr = 13u; fr < 16u; fr++) {
            ui.frame = fr;
            pass_hud0::run(env, 1, 1);
        }
        ui.flags = UI_HUD;
        EXPECT(uist[ST_DRIVE] == cue && uist[ST_HUD] >> HUD_SHIFT == 15u && uist[ST_DRIVE] >> 8 == 12u,
               "scene %d: hud 2: the cue %08x after %08x, the answer %08x", sc, uist[ST_DRIVE], cue, uist[ST_HUD]);
    }
    EXPECT(latch[0] == 45u, "driving at 0.5 m a game frame: the latch %u, not 45", latch[0]);
    EXPECT(latch[1] == 0u && latch[2] == 0u, "turning on the spot / walking: the latch %u / %u, not 0", latch[1], latch[2]);
    printf("  travel cue: shadow held %d of %d without a cue, the same picture travelling and with hold_fix 4, %d held on "
           "foot (%d pixels differ); latch driving %u, turning %u, walking %u\n", held, all, held_foot, differ, latch[0],
           latch[1], latch[2]);
}

/* ---- 9. issue #7's dark specks below the car's shadow, over road with texture (hold_fix 8) ----
 * The chase camera at 3840 x 2160 from a 2560 x 1440 render, its numbers read off the owner's capture at 198 km/h:
 * the horizon on row 980, the camera 1.8 m up, focal length 2316 px, the car's rear 6.3 m away and still on the
 * screen, 1.74 m of road a game frame (55 m/s at 31.7 ms). The road is a ground plane with a texture of the world,
 * spatially correlated as concrete is (stains, cracks, aggregate): value noise of 1.5, 4 and 9 cm (6 to 24 px on the
 * screen below the car), darker blotches, and a fine grain of 3 mm; luma about 200 of 255, sd about 16. Its motion and
 * depth are the plane's, exact. The car's hard shadow lies on it at 30 % of the light, fixed on the screen; its texels
 * carry the road's motion. The travel cue is on. Counted in the added frames at t = 1/3, 1/2 and 2/3, on the road below
 * the shadow: the pixels darker by more than 50 than the true frame without the shadow and darker than 100 (specks: the
 * shadow is 75 at most, the road 123 at least; more than 50 below the truth alone is also a sample of other, darker
 * road, about 2350 pixels at each t with no shadow at all). Without the car and its shadow, the same road: the pixels
 * held (debug view 13 white, rule 10), with hold_fix 0 and with 8. 4K frames, about 25 s: run by its name alone.
 * An earlier version of this scene with white grain (per-pixel noise) had 14 to 22 specks: the tests on means average
 * white grain out. On the console the specks sit in clumps on the road's features, where the means change too.
 * What it shows (2026-12-12; road luma 199, sd 15.2, the place changes by more than 24 from A to B on 23 % of it):
 *   specks, t 1/3, 1/2, 2/3   hold_fix 0: 361, 848, 364, every one in the exit band; hold_fix 8: 30, 107, 3
 *   plain road held, 3 t      hold_fix 0: 998007 of 3366000; hold_fix 8: 998027
 * The same texture at sd 12.4 (amplitudes about 0.8 times these): hold_fix 0 141, 468, 149; hold_fix 8 1, 0, 0;
 * plain road held 653236 with both. How the counts scale with the road's contrast on the console is not known.
 * "specks10": the same scene in 10-bit frames too (HDR output: chase_scene.hpp chase_pq, each pixel's light as a PQ
 * code) through the 10-bit resolve (NG_HDR=1), counted the same way with the added frame's codes taken back to sRGB's.
 * "asphalt", "asphalt10": the same on the darker road of chase_scene.hpp (the levels of the owner's HDR capture);
 * "coarse", "coarse10": on the road with that capture's texture contrast (chase_coarse: sd 12 in PQ codes, where the
 * other two have under 5; in 8-bit frames sd 34, more than twice the concrete's, and past what the hold's numbers
 * hold: the 8-bit counts of this road are there to compare, no claim about a game's 8-bit picture).
 * The 10-bit resolve runs every round of the hold on the PQ codes as they are (hold.glsl); before 2026-12-13 it ran the
 * first test alone, and on the console (HDR, 170 km/h) the specks were there with hold_fix 0 and with 8.
 * What they show (2026-12-13; sums over t 1/3, 1/2, 2/3; "below": more than a quarter of the road's level below the
 * truth, a speck or not - a shadow's copy mixed half with the road is one of these and no speck; on the coarse road
 * the texture alone puts 13 % of the pixels there, so it is not judged):
 *                         specks, hold_fix 0 / 8   below, hold_fix 0 / 8   plain road held, hold_fix 0 / 8
 *   concrete, 8-bit            1573 / 140              6131 / 4516             998007 / 998027
 *   concrete, 10-bit              0 / 0                7741 / 7741               9574 / 9574
 *     the resolve before          9 / 9               11717 / 11717                69 / 69
 *   asphalt, 8-bit              161 / 114             21930 / 21871            244317 / 244317
 *   asphalt, 10-bit               7 / 7               25926 / 25926             21354 / 21354
 *     the resolve before         34 / 34              34840 / 34840               393 / 393
 *   coarse, 8-bit             11255 / 5971                                    1876193 / 1892747
 *   coarse, 10-bit              679 / 366                                      600567 / 600567
 *     the resolve before       8412 / 3011                                     116398 / 116398
 * The coarse road is the one that shows the console's finding: thousands of specks from the resolve before, with
 * hold_fix 0 and with 8. The checks of the 10-bit runs (test_specks10) are against that resolve's counts, so they fail
 * with it: its specks, a quarter of them at most on the coarse road, and four fifths of its pixels below on the other
 * two; and no more specks or held plain road than the 8-bit resolve has on the same road.
 * Since 2026-12-14 hold_fix 8 runs on the round on means too (hold.glsl loneMeans): the counts with hold_fix 8 above
 * are the ones before it, the ones with it are at lone_means_check below, which checks the coarse road against them.
 * The hold's rounds on the colours taken back to sRGB's codes (tried: hold.glsl) count as the 8-bit rows do, within
 * a tenth: more specks than the resolve before on every road (147, 61 and 6175 with hold_fix 8).
 * All six also count with the travel cue off (on foot: ps5-mvfg's r17 alone), to show what the hold does at all. */
static const int KW = 3840, KH = 2160, KRW = 2560, KRH = 1440; /* the scene: tests/host/chase_scene.hpp */
/* the game frame n game frames on from A, with or without the car and its shadow; ten: a 10-bit frame */
static void chase_frame(Frame &f, double n, bool car, bool shadow, bool ten = false)
{
    for (int y = 0; y < KH; y++)
        for (int x = 0; x < KW; x++) {
            float rgb[3];
            chase_rgb(x, y, n, car, shadow, rgb);
            f.rgba[(size_t)y * KW + x] = ten ? vec4(chase_q10(rgb[0]), chase_q10(rgb[1]), chase_q10(rgb[2]), 1.0f)
                                             : vec4(q8(rgb[0]), q8(rgb[1]), q8(rgb[2]), 0.0f);
        }
    const double s = (double)KW / KRW;
    for (int y = 0; y < KRH; y++)
        for (int x = 0; x < KRW; x++) {
            float m[2], d;
            chase_vectors((x + 0.5) * s, (y + 0.5) * s, s, car, m, &d);
            f.motion[(size_t)y * KRW + x] = vec4(m[0], m[1], 0, 0), f.depth[(size_t)y * KRW + x] = vec4(d, 0, 0, 0);
        }
}
static float luma_of(float r, float g, float b) { return 0.299f * r + 0.587f * g + 0.114f * b; }

/* what a run of the scene counted, over the three added frames: [0] the travel cue off, [1] hold_fix 0, [2] hold_fix 8;
 * the plain road's pixels held with hold_fix 0 and 8 */
struct Specks {
    int specks[3], band[3], below[3], held_road[2];
};
/* bits of hold_fix added to both of a run's settings (the cue on): `motion_test <road> 16` counts a road with the
 * contact shadow's rule on */
static int specks_more;

/* hold_fix 8 on the round on means too (hold.glsl loneMeans, 2026-12-14; dev issue #7, what was left: single dark
 * pixels on coarse light road in the exit band). What the resolve before it counted on the coarse road with hold_fix 8:
 * the specks, and the plain road's pixels held with no car there (every one a hold with no shadow to hold). The sums
 * over the three added frames, and for the runs of every make the added frame at t = 1/2 alone.
 * With it (the three frames): 8-bit 4349 specks (1029, 1764, 1556 at t 1/3, 1/2, 2/3; before 1350, 2249, 2372) and
 * 1893816 pixels of the plain road held, 0.06 % more; 10-bit 343 specks (22, 235, 86; before 22, 257, 87) and the same
 * 600567 held: on PQ codes the road's contrast is under the numbers and few places' means change by 24. The concrete in
 * 8-bit frames: 103 specks (18, 84, 1; before 30, 107, 3), the same 998027 held; in 10-bit frames and on the asphalt in
 * both no speck more or less and the same pixels held */
struct Lone {
    int specks, held;
};
static const Lone LONE_COARSE = { 5971, 1892747 }, LONE_COARSE10 = { 366, 600567 };
static const Lone LONE_QUICK = { 2249, 633871 }, LONE_QUICK10 = { 257, 201076 };
/* fewer specks than the resolve before, and at most 0.2 % more of the plain road held */
static void lone_means_check(const char *name, const Specks &c, const Lone &was)
{
    EXPECT(c.specks[2] < was.specks, "%s, hold_fix 8: %d specks, %d from the resolve before hold_fix 8 on the means: no fewer", name,
           c.specks[2], was.specks);
    EXPECT(500ll * (c.held_road[1] - was.held) <= was.held, "%s, hold_fix 8: %d pixels of the plain road held, %d from the resolve "
           "before hold_fix 8 on the means: over 0.2 %% more", name, c.held_road[1], was.held);
}

/* ten: 10-bit frames and the 10-bit resolve. No HUD rule runs there (the scene has no HUD; with 10-bit frames they go by
 * place). asphalt, coarse: the darker road, the coarse one (chase_scene.hpp). quick: the specks at t = 1/2 with
 * hold_fix 0 and 8 alone, and the plain road's held pixels there with hold_fix 8 (no run with the cue off, no check of
 * its own) */
static Specks test_specks(bool ten, bool asphalt, bool coarse = false, bool quick = false)
{
    chase_asphalt = asphalt, chase_coarse = coarse;
    /* a speck: more than a quarter of the road's level below the truth and under half of it (concrete: 50 and 100) */
    const float quarter = chase_level() / 4.0f, half = chase_level() / 2.0f;
    const int X0 = 1300, Y0 = 1790, X1 = 2800, Y1 = 2160; /* the road below the shadow, down to the screen's edge */
    const int PX0 = 1200, PY0 = 1500, PX1 = 2900;          /* the part the resolve runs on (to the screen's edge) */
    const char *const name = coarse ? (ten ? "coarse10" : "coarse") : asphalt ? (ten ? "asphalt10" : "asphalt") : ten ? "specks10" : "specks";
    /* a debug view's colours are at the UI's paper white in a 10-bit frame (resolve.comp: HDR_WHITE of 255) */
    const int white = ten ? 114 : 176, full = ten ? 166 : 255;
    /* a byte of the added frame as sRGB's code: a 10-bit frame's is a PQ code */
    float level[256];
    for (int v = 0; v < 256; v++)
        level[v] = ten ? (float)chase_sdr(v) : (float)v;
    auto setup = [&](Run &r, float t, int hold) { /* hold: -1 the travel cue off, else hold_fix with the cue on */
        r.t = t, r.sums = false, r.drive = drive_word(2u, hold < 0 ? 0u : 45u), r.hold_fix = hold < 0 ? 0 : hold | specks_more;
        r.from = ivec2(PX0, PY0), r.part = ivec2(PX1, KH);
        if (ten)
            r.ten = true, r.ui_flags = UI_HDR;
    };
    Frame A(KW, KH, KRW, KRH), B(KW, KH, KRW, KRH), T(KW, KH, KRW, KRH);
    /* the texture: its luma on the counted road in A, and how much the place changes from A to B there */
    const int n = (X1 - X0) * (Y1 - Y0);
    chase_frame(A, 0.0, false, false, ten);
    chase_frame(B, 1.0, false, false, ten);
    if (!quick) {
        double s1 = 0, s2 = 0;
        int moved = 0;
        for (int y = Y0; y < Y1; y++)
            for (int x = X0; x < X1; x++) {
                const vec4 a = A.rgba[(size_t)y * KW + x], b = B.rgba[(size_t)y * KW + x];
                const double l = 255.0 * luma_of(a.x, a.y, a.z);
                s1 += l, s2 += l * l;
                moved += 255.0f * __builtin_fabsf(a.y - b.y) > 24.0f;
            }
        const double mean = s1 / n, sd = __builtin_sqrt(s2 / n - mean * mean);
        printf("  %s: road luma %.0f, sd %.1f%s; the place changes by more than 24 from A to B on %.0f %% of its pixels\n", name,
               mean, sd, ten ? " (PQ codes of 255)" : "", 100.0 * moved / n);
    }
    /* without the car: the pixels held over the plain road, hold_fix 0 and 8 */
    int held_road[2] = { 0, 0 }, road_all = 0;
    const float times[3] = { 1.0f / 3.0f, 0.5f, 2.0f / 3.0f };
    const int time0 = quick ? 1 : 0, time1 = quick ? 2 : 3;
    for (int ti = time0; ti < time1; ti++)
        for (int fix = quick ? 1 : 0; fix < 2; fix++) {
            const float t = times[ti];
            Run r;
            setup(r, t, fix ? 8 : 0), r.view = 13;
            generate(A, B, r);
            for (int y = PY0; y < KH; y++)
                for (int x = PX0; x < PX1; x++) {
                    const uint8_t *v = &r.out[4 * ((size_t)y * KW + x)];
                    held_road[fix] += v[0] >= white && v[1] >= white && v[2] >= white; /* view 13 white: rule 10 */
                    road_all += !fix;
                }
        }
    if (!quick)
        printf("  %s: without the car, pixels held of %d over t 1/3, 1/2, 2/3: hold_fix 0 %d, hold_fix 8 %d\n", name, road_all,
               held_road[0], held_road[1]);
    /* with the car and its shadow: the travel cue off, hold_fix 0, hold_fix 8 */
    chase_frame(A, 0.0, true, true, ten);
    chase_frame(B, 1.0, true, true, ten);
    int specks_all[3] = { 0, 0, 0 }, band_all[3] = { 0, 0, 0 }, below_all[3] = { 0, 0, 0 };
    for (int ti = time0; ti < time1; ti++) {
        const float t = times[ti];
        chase_frame(T, t, true, false); /* the truth below the shadow: the road, no copy of it (sRGB codes) */
        Run vis;
        setup(vis, t, NG_DEF_hold_fix), vis.view = 1;
        if (!quick)
            generate(A, B, vis);
        int specks[3] = { 0, 0, 0 }, band[3] = { 0, 0, 0 }, below[3] = { 0, 0, 0 };
        for (int k = quick ? 1 : 0; k < 3; k++) {
            Run pic;
            setup(pic, t, k == 0 ? -1 : k == 1 ? 0 : 8);
            generate(A, B, pic);
            for (int y = Y0; y < Y1; y++)
                for (int x = X0; x < X1; x++) {
                    const size_t i = (size_t)y * KW + x;
                    const uint8_t *o = &pic.out[4 * i];
                    const float l = luma_of(level[o[0]], level[o[1]], level[o[2]]);
                    if (l >= 255.0f * luma_of(T.rgba[i].x, T.rgba[i].y, T.rgba[i].z) - quarter)
                        continue;
                    below[k]++;
                    if (l >= half) /* the road's own darkness (a sample of other road), not the shadow's */
                        continue;
                    specks[k]++;
                    band[k] += !quick && vis.out[4 * i] == full; /* view 1 red: a hole (here the exit band) */
                }
            specks_all[k] += specks[k], band_all[k] += band[k], below_all[k] += below[k];
        }
        if (!quick)
            printf("    t %.2f: specks of %d pixels: hold_fix 0 %d (%d in the exit band), hold_fix 8 %d (%d); more than %.0f below "
                   "the truth at all %d, %d; the travel cue off: specks %d (%d), below %d\n", t, n, specks[1], band[1], specks[2],
                   band[2], quarter, below[1], below[2], specks[0], band[0], below[0]);
    }
    Specks c = {};
    for (int k = 0; k < 3; k++)
        c.specks[k] = specks_all[k], c.band[k] = band_all[k], c.below[k] = below_all[k];
    c.held_road[0] = held_road[0], c.held_road[1] = held_road[1];
    if (quick)
        return c;
    EXPECT(held_road[1] <= held_road[0] + held_road[0] / 100, "%s: hold_fix 8 holds %d pixels of the plain road, hold_fix 0 %d: "
           "more than 1 %% more", name, held_road[1], held_road[0]);
    /* (the coarse road in 8-bit frames: over a quarter are left, see the scene's text) */
    EXPECT(specks_all[2] <= specks_all[1] && (specks_all[1] * 4 < specks_all[0] || (coarse && !ten)), "%s: specks %d with "
           "hold_fix 8, %d with 0, %d with the travel cue off", name, specks_all[2], specks_all[1], specks_all[0]);
    if (!asphalt && !coarse && !ten) { /* the concrete's own numbers in 8-bit frames (10-bit: test_specks10) */
        EXPECT(band_all[1] > 600, "%s, hold_fix 0: only %d specks in the exit band: the scene no longer shows issue #7", name,
               band_all[1]);
        EXPECT(band_all[2] * 5 <= band_all[1], "%s, hold_fix 8: %d specks in the exit band, hold_fix 0 %d: not a fifth or less",
               name, band_all[2], band_all[1]);
    }
    if (coarse && !specks_more)
        lone_means_check(name, c, ten ? LONE_COARSE10 : LONE_COARSE);
    return c;
}

/* What NG's 10-bit resolve before 2026-12-13 (the hold's first test alone) counted on each road, hold_fix 0 and 8,
 * sums over the three added frames: the 10-bit checks are against these. quick: on the coarse road at t = 1/2 alone */
struct Before {
    int specks[2], below[2];
};
static const Before BEFORE_CONCRETE = { { 9, 9 }, { 11717, 11717 } }, BEFORE_ASPHALT = { { 34, 34 }, { 34840, 34840 } };
static const Before BEFORE_COARSE = { { 8412, 3011 }, { 0, 0 } }, BEFORE_QUICK = { { 3324, 1482 }, { 0, 0 } };

/* the scene in 8-bit and in 10-bit frames. With hold_fix 0 and with 8 the 10-bit resolve leaves no more specks than the
 * one before, on the coarse road (the console's finding) a quarter at most; on the other two four fifths of its pixels
 * below the truth at most; and it has no more specks and no more of the plain road held than the 8-bit resolve has on
 * the same road in 8-bit frames */
static void test_specks10(bool asphalt, bool coarse = false)
{
    const Specks a = test_specks(false, asphalt, coarse), b = test_specks(true, asphalt, coarse);
    const Before &was = coarse ? BEFORE_COARSE : asphalt ? BEFORE_ASPHALT : BEFORE_CONCRETE;
    for (int k = 1; k < 3; k++) {
        const int fix = k == 1 ? 0 : 8;
        EXPECT(b.specks[k] * (coarse ? 4 : 1) <= was.specks[k - 1], "hold_fix %d: %d specks in 10-bit frames, %d from the resolve "
               "before", fix, b.specks[k], was.specks[k - 1]);
        if (!coarse)
            EXPECT(5 * b.below[k] <= 4 * was.below[k - 1], "hold_fix %d: %d pixels below the truth in 10-bit frames, %d from the "
                   "resolve before", fix, b.below[k], was.below[k - 1]);
        EXPECT(b.specks[k] <= a.specks[k], "hold_fix %d: %d specks in 10-bit frames, %d in 8-bit frames", fix, b.specks[k],
               a.specks[k]);
        EXPECT(b.held_road[k - 1] <= a.held_road[k - 1], "hold_fix %d: %d pixels of the plain road held in 10-bit frames, %d in "
               "8-bit frames", fix, b.held_road[k - 1], a.held_road[k - 1]);
    }
}

/* On every run of make: the coarse road in 10-bit frames, the added frame at t = 1/2 alone (about 9 s). The specks
 * with hold_fix 0 and with 8 are a quarter at most of what the resolve before left there: the rounds on means, the
 * half-way round and hold_fix 8 run with 10-bit buffers. And hold_fix 8 on the round on means (lone_means_check) */
static void test_hold10(void)
{
    const Specks b = test_specks(true, false, true, true);
    lone_means_check("the coarse road, 10-bit, t 1/2", b, LONE_QUICK10);
    for (int k = 1; k < 3; k++)
        EXPECT(4 * b.specks[k] <= BEFORE_QUICK.specks[k - 1], "the coarse road, 10-bit, t 1/2, hold_fix %d: %d specks, %d from the "
               "resolve before", k == 1 ? 0 : 8, b.specks[k], BEFORE_QUICK.specks[k - 1]);
    printf("  10-bit shadow hold, the coarse road at t 1/2: specks hold_fix 0 %d, hold_fix 8 %d (the resolve before: %d, %d); "
           "before hold_fix 8 on the means %d; the plain road held %d (%d)\n", b.specks[1], b.specks[2], BEFORE_QUICK.specks[0],
           BEFORE_QUICK.specks[1], LONE_QUICK10.specks, b.held_road[1], LONE_QUICK10.held);
    chase_coarse = false;
}

/* On every run of make: the same road in 8-bit frames at t = 1/2, where its contrast is past the hold's numbers and
 * most places' means change by 24 or more (the scene's text): hold_fix 8 on the round on means leaves fewer specks
 * than the resolve before it and holds at most 0.2 % more of the plain road */
static void test_lone_means(void)
{
    const Specks a = test_specks(false, false, true, true);
    lone_means_check("the coarse road, 8-bit, t 1/2", a, LONE_QUICK);
    printf("  hold_fix 8 on the means, the coarse road, 8-bit, t 1/2: specks hold_fix 0 %d, hold_fix 8 %d (before: %d); the plain "
           "road held %d (before: %d)\n", a.specks[1], a.specks[2], LONE_QUICK.specks, a.held_road[1], LONE_QUICK.held);
    chase_coarse = false;
}

/* ---- 9b. dev issue #7's dark blocks under the bumper: the contact shadow (hold_fix 16) ----
 * Scene 9's camera and road (the concrete), with the car's rear of chase_scene.hpp's chase_diffuser: its lower edge
 * 0.25 m above the road, a near-black diffuser (10 of 255) with four fins, the shadow at 12 % of the light from 5.2 m
 * to 10.8 m (24 of 255), and under the car's lower edge the contact shadow: half of that (12) for 70 px, then rising
 * evenly to all of it 210 px below the edge, the profile of the owner's 8-bit capture of 2026-12-13 (chase_scene.hpp
 * K_CONTACT; a version of this scene with a step of 45 % within 72 px had dark blocks the capture's profile does not
 * give). The shadow and the contact shadow stay with the car on the screen; the road's motion and depth are the plane's,
 * exact, the car's its own. The travel cue is on. Counted in the added frames on the road under the car, 840 x 360 px
 * around its lower edge, against the true frame at that time (the road moved on, the car and both shadows where they
 * are):
 *   light   a pixel of the shadow lighter than the truth by more than 30 % (5 at least): the contact shadow drawn as
 *           the shadow further down;
 *   dark    the same, darker: the contact shadow drawn once more further down;
 *   error   the mean difference from the truth on the road the contact shadow darkens.
 * And by the resolve's debug view 13 the pixels held, in the band where hold_fix 16 can hold (bumper_band) and outside
 * it, here on the road around the counted part too.
 * What it shows (2026-12-13; t 1/3, 1/2, 2/3; of 191014 road pixels a frame, 135389 of them the contact shadow's):
 *                    light, hold_fix 8 / 24                 error, hold_fix 8 / 24
 *   8-bit       34612, 40483, 23016 / 1008, 1414, 1128      3.45, 3.63, 2.84 / 1.18, 1.24, 1.29
 *   10-bit      33352, 39253, 22236 / 942, 1302, 1155       3.31, 3.48, 2.67 / 1.18, 1.25, 1.30
 * (with 24 before the strip's own share, 2026-12-13: light 3009, 2039, 1238 and 2983, 1955, 1262)
 * dark: 59 over the three frames with 8, 16 with 24 (8-bit); 41 and 13 (10-bit). With hold_fix 2 too (10 against 26) the
 * 10-bit counts are these to within 4 pixels (hold.glsl: the rule runs after hold_fix 2's, which would undo it there).
 * With twice the texture in the shadow (tried, not in the scene: sd 3.5 at level 24, where the capture has 2.0 at 22 in
 * a 1920 x 1080 copy) light is 116631 / 53686 over the three frames and the error 4.11 / 2.84 (8-bit): light counts
 * the texture too then, and the test's rule does not pass.
 * "night", "night10": the same camera and car over the coarse road at 15 % of its light (codes 17 to 36) with no
 * shadow: a dim road with texture, which the rule is not to take for a contact shadow. Without the car hold_fix 16
 * holds no pixel more; with it 184155 of the band's 1649442 over the three frames against 61115 (10-bit: 207391
 * against 112854), none outside the band, and the mean error on the road under the car is 5.47 against 5.56 (10-bit:
 * 5.50 against 5.58): the dim road held there is no further from the truth than the road warped. Most of what it holds
 * there is the strip under the black diffuser, by the half-way round's test against the car's mean (hold.glsl).
 * `contact` (every run of make, about 35 s): the first added frame of two, 8-bit and 10-bit, the road at night
 * without the car, and the steep profile's second added frame of two (test_steep). `bumper`, `bumper10`, `night`, `night10`: the three added frames, by name. No pixel of the car takes
 * the road's colour in any of them (0 of 111386). */
struct Bumper {
    int dark, light, on_car, band, reach, held, held_out;
    double err;
};
static const int BUMPER_ROAD = 191014, BUMPER_CAR = 111386; /* the counted pixels: road, car */
/* the band under the car where hold_fix 16 can hold (hold.glsl under_car): from the car's lower edge 200 px (DIM_REACH)
 * and what the road moves there in the added frame's time down (220 at most), in the car's columns and 260 more each
 * side (the road's motion fans out from the horizon) */
static bool bumper_band(int x, int y)
{
    return __builtin_fabs(x + 0.5 - K_CX) < chase_car_half * K_F / K_CAR_Z + 260.0 && y + 0.5 < chase_row(K_LIP) + 420.0;
}
/* the road the contact shadow darkens */
static bool bumper_contact(int x, int y) { return chase_contact(x + 0.5, y + 0.5) < 1.0f && chase_shadow(x + 0.5, y + 0.5); }

/* one added frame of the scene from A and B (ten: 10-bit frames), counted against the true frame T (sRGB codes); view 13
 * for the pixels held (white: rule 10), in the band and outside it. car_in: the frames have the car. what: 1 the
 * picture's counts alone, 2 the pixels held alone, 3 both */
static Bumper bumper_count(const Frame &A, const Frame &B, const Frame &T, bool ten, float t, int hold, bool car_in = true, int what = 3)
{
    const int PX0 = 1300, PY0 = 1380, PX1 = 2540, PY1 = 2060; /* the part the resolve runs on */
    const int X0 = 1500, X1 = 2340, Y0 = 1400, Y1 = 1760;     /* counted: the car's lower part and the road under it */
    const int HX0 = 1340, HX1 = 2500, HY1 = 2020;             /* ... and for the pixels held, the road around that too */
    const int white = ten ? 114 : 176; /* a debug view's colours in a 10-bit frame: test_specks */
    float level[256]; /* a byte of the added frame as sRGB's code: a 10-bit frame's is a PQ code */
    for (int v = 0; v < 256; v++)
        level[v] = ten ? (float)chase_sdr(v) : (float)v;
    Run pic, rule;
    for (int k = 0; k < 2; k++) {
        Run &r = k ? rule : pic;
        r.t = t, r.sums = false, r.drive = drive_word(2u, 45u), r.hold_fix = hold, r.view = k ? 13 : 0;
        r.from = ivec2(PX0, PY0), r.part = ivec2(PX1, PY1);
        if (ten)
            r.ten = true, r.ui_flags = UI_HDR;
        if (what & (k ? 2 : 1))
            generate(A, B, r);
        else
            r.out.assign((size_t)KW * KH * 4u, 0); /* not run: its counts are not read */
    }
    Bumper c = {};
    int road = 0, car = 0;
    for (int y = Y0; y < HY1; y++)
        for (int x = HX0; x < HX1; x++) {
            const size_t i = (size_t)y * KW + x;
            const uint8_t *o = &pic.out[4 * i], *v = &rule.out[4 * i];
            const float l = luma_of(level[o[0]], level[o[1]], level[o[2]]);
            const float lt = 255.0f * luma_of(T.rgba[i].x, T.rgba[i].y, T.rgba[i].z);
            const bool counted = x >= X0 && x < X1 && y < Y1, on_car = car_in && chase_car(x + 0.5, y + 0.5);
            if (on_car) {
                car += counted;
                c.on_car += counted && l - lt > 9.0f;
                continue;
            }
            const bool held = v[0] >= white && v[1] >= white && v[2] >= white;
            if (bumper_band(x, y))
                c.reach++, c.held += held;
            else
                c.held_out += held;
            if (!counted)
                continue;
            road++;
            c.light += lt < 40.0f && l - lt > __builtin_fmaxf(5.0f, 0.3f * lt);
            c.dark += lt < 40.0f && lt - l > __builtin_fmaxf(5.0f, 0.3f * lt);
            if (bumper_contact(x, y))
                c.band++, c.err += __builtin_fabsf(l - lt);
        }
    EXPECT(!car_in || (road == BUMPER_ROAD && car == BUMPER_CAR), "the bumper scene: %d road and %d car pixels counted", road, car);
    return c;
}

static void bumper_add(Bumper &sum, const Bumper &c)
{
    sum.dark += c.dark, sum.light += c.light, sum.on_car += c.on_car, sum.band += c.band, sum.reach += c.reach, sum.held += c.held;
    sum.held_out += c.held_out, sum.err += c.err;
}

/* quick: the first added frame of two alone, in 8-bit and in 10-bit frames; else the three added frames, 8-bit or (ten)
 * 10-bit. Without hold_fix 16 the scene shows the defect; with it a quarter at most of the light pixels are left and half
 * at most of the contact shadow's mean error; the car's own pixels are the car's either way. `specks_more` (bits of
 * hold_fix by the command line) goes to both settings: `motion_test bumper10 2` is hold_fix 10 against 26 */
static void test_bumper(bool ten, bool quick)
{
    chase_asphalt = chase_coarse = false, chase_diffuser = true;
    const float times[3] = { 1.0f / 3.0f, 0.5f, 2.0f / 3.0f };
    const int base = (NG_DEF_hold_fix | specks_more) & ~16, fix = base | 16;
    Frame A(KW, KH, KRW, KRH), B(KW, KH, KRW, KRH), T(KW, KH, KRW, KRH);
    for (int k = quick ? 0 : (int)ten; k < (quick ? 2 : (int)ten + 1); k++) {
        const char *const bits = k ? "10-bit" : "8-bit";
        chase_frame(A, 0.0, true, true, k != 0);
        chase_frame(B, 1.0, true, true, k != 0);
        Bumper off = {}, on = {};
        for (int ti = 0; ti < (quick ? 1 : 3); ti++) {
            if (!quick || k == 0)
                chase_frame(T, times[ti], true, true); /* the truth: sRGB codes for both */
            const int what = quick ? 1 : 3;
            const Bumper a = bumper_count(A, B, T, k != 0, times[ti], base, true, what);
            const Bumper b = bumper_count(A, B, T, k != 0, times[ti], fix, true, what);
            bumper_add(off, a), bumper_add(on, b);
            printf("  the contact shadow, %s, t %.2f, hold_fix %d / %d: light %d / %d, dark %d / %d of %d road pixels; mean error "
                   "on the %d of the contact shadow %.2f / %.2f", bits, times[ti], base, fix, a.light, b.light, a.dark, b.dark,
                   BUMPER_ROAD, a.band, a.err / a.band, b.err / b.band);
            if (!quick)
                printf("; held of the band's %d %d / %d, outside it %d / %d", a.reach, a.held, b.held, a.held_out, b.held_out);
            printf("\n");
        }
        EXPECT(off.light >= 8000 * (quick ? 1 : 3), "%s, hold_fix %d: %d light pixels: the scene no longer shows the defect", bits,
               base, off.light);
        EXPECT(4 * on.light <= off.light && 2.0 * on.err <= off.err, "%s: light %d with hold_fix %d, %d with %d: not a quarter or "
               "less; or the contact shadow's mean error %.2f, %.2f: not half or less", bits, on.light, fix, off.light, base,
               on.err / on.band, off.err / off.band);
        EXPECT(off.on_car == 0 && on.on_car == 0, "%s: %d and %d of the car's pixels with the road's colour", bits, off.on_car,
               on.on_car);
    }
    chase_diffuser = false;
}

/* The contact shadow with the second captures' profile (chase_scene.hpp chase_steep), and debug view 21 on it: per
 * pixel the round that held it or what stopped hold_fix 16's rule. Counted on the road of bumper_count's box, apart for
 * the strip the road crosses in the added frame's time: there A's sample is the car, so the pixel has B's sample alone
 * (`lone`; the console's view 19 shows that strip green where it is not held) */
/* debug view 21 at a pixel (resolve.comp's end): the round that held it (hold.glsl HR_*; 0: not held), and for one not
 * held what stopped hold_fix 16's rule (HM_*; 0: not asked). A tint is 0.7 or 0.35 a channel over the dimmed picture; a
 * held pixel has full green, or full blue without red */
static int why_at(const uint8_t *v, bool ten, int *miss)
{
    const int hi = ten ? 114 : 176, lo = ten ? 56 : 86;
    const int R = v[0] >= hi ? 2 : v[0] >= lo, G = v[1] >= hi ? 2 : v[1] >= lo, B = v[2] >= hi ? 2 : v[2] >= lo;
    const bool held = G == 2 || (B == 2 && R == 0);
    *miss = held ? 0 : R == 1 ? (B == 2 ? 4 : 1) : R == 2 ? (B == 2 ? 3 : 2) : B == 1 ? 5 : 0;
    return !held ? 0 : R == 2 ? (B == 2 ? 1 : 2) : G == 2 ? (B == 2 ? 3 : 4) : G == 1 ? 6 : 5;
}
struct Why {
    int road, lone, held[2], round[2][7], miss[2][6], light[2], dark[2]; /* [1]: the strip's pixels */
    double err[2], over[2]; /* the mean difference from the truth, and the mean of picture minus truth */
};
static Why bumper_why(const Frame &A, const Frame &B, const Frame &T, bool ten, float t, int hold)
{
    const int PX0 = 1300, PY0 = 1380, PX1 = 2540, PY1 = 2060, X0 = 1500, X1 = 2340, Y0 = 1400, Y1 = 1760; /* bumper_count's */
    float level[256];
    for (int v = 0; v < 256; v++)
        level[v] = ten ? (float)chase_sdr(v) : (float)v;
    Run pic, why;
    for (int k = 0; k < 2; k++) {
        Run &r = k ? why : pic;
        r.t = t, r.sums = false, r.drive = drive_word(2u, 45u), r.hold_fix = hold, r.view = k ? 21 : 0;
        r.from = ivec2(PX0, PY0), r.part = ivec2(PX1, PY1);
        if (ten)
            r.ten = true, r.ui_flags = UI_HDR;
        generate(A, B, r);
    }
    Why c = {};
    const double s = (double)KW / KRW;
    for (int y = Y0; y < Y1; y++)
        for (int x = X0; x < X1; x++) {
            if (chase_car(x + 0.5, y + 0.5))
                continue;
            const size_t i = (size_t)y * KW + x;
            const uint8_t *o = &pic.out[4 * i], *v = &why.out[4 * i];
            float m[2], d;
            chase_vectors(x + 0.5, y + 0.5, s, true, m, &d);
            const int lone = chase_car(x + 0.5 + t * m[0] * s, y + 0.5 + t * m[1] * s);
            int miss;
            const int round = why_at(v, ten, &miss);
            const bool held = round != 0;
            const float l = luma_of(level[o[0]], level[o[1]], level[o[2]]);
            const float lt = 255.0f * luma_of(T.rgba[i].x, T.rgba[i].y, T.rgba[i].z);
            c.road++, c.lone += lone;
            for (int k = 0; k <= lone; k++) {
                c.held[k] += held, c.round[k][round]++, c.miss[k][miss]++;
                c.light[k] += lt < 60.0f && l - lt > __builtin_fmaxf(3.0f, 0.15f * lt);
                c.dark[k] += lt < 60.0f && lt - l > __builtin_fmaxf(3.0f, 0.15f * lt);
                c.err[k] += __builtin_fabsf(l - lt), c.over[k] += l - lt;
            }
        }
    return c;
}
static void why_add(Why &sum, const Why &c)
{
    sum.road += c.road, sum.lone += c.lone;
    for (int k = 0; k < 2; k++) {
        sum.held[k] += c.held[k], sum.light[k] += c.light[k], sum.dark[k] += c.dark[k], sum.err[k] += c.err[k], sum.over[k] += c.over[k];
        for (int j = 0; j < 7; j++)
            sum.round[k][j] += c.round[k][j];
        for (int j = 0; j < 6; j++)
            sum.miss[k][j] += c.miss[k][j];
    }
}
static void why_print(const char *what, const Why &c)
{
    for (int k = 0; k < 2; k++)
        printf("    %s, %s %d: held %d (the pixel %d, hold_fix 8 %d, means %d, means by 16 %d, half-way %d, half-way by 16 %d); not "
               "held: not asked %d, the place's means moved %d, not still by the share %d, level %d, share %d, no car %d; lighter "
               "than the truth by 15 %% %d, darker %d; mean error %.2f, mean over %.2f\n", what, k ? "the strip's" : "road pixels",
               k ? c.lone : c.road, c.held[k], c.round[k][1], c.round[k][2], c.round[k][3], c.round[k][4], c.round[k][5],
               c.round[k][6], c.miss[k][0] - c.held[k], c.miss[k][1], c.miss[k][2], c.miss[k][3], c.miss[k][4], c.miss[k][5],
               c.light[k], c.dark[k], c.err[k] / (k ? c.lone : c.road), c.over[k] / (k ? c.lone : c.road));
}
/* The steep profile under a car whose lower part is as light as the road under it (chase_rear 24), hold_fix 8 against 24:
 * the three added frames, 8-bit or (ten) 10-bit; quick: the second of two alone, 8-bit, and view 21's held pixels
 * against view 13's. `rear` (by the command line: `motion_test steep 0 10`): another level of the car's lower part.
 * What it shows (2026-12-13; of the strip's 39150, 65456, 96228 pixels at t 1/3, 1/2, 2/3, those lighter than the truth
 * by 15 %, 3 at least; the rule before: the strip by DIM_UNLIKE as the rest, the half-way round against the car's mean):
 *                       hold_fix 8             24 before             24
 *   8-bit, rear 24      21163, 28440, 31261    6640, 9379, 11503     5517, 4947, 4603
 *   8-bit, rear 10      21088, 28233, 29923    1878, 3291, 4649      1843, 3273, 4652
 *   10-bit, rear 24     21059, 28606, 29703    6665, 9497, 11994     5540, 4816, 4662
 * Held of the strip with 24, 8-bit, rear 24: 33767, 53273, 73966 (before: 32422, 46308, 58519); rear 10: 38394, 63593,
 * 90542 (before: 38344, 63208, 90426). Under a black diffuser (rear 10, the daylight captures' case) the rule before
 * held nearly all of the strip already, by the half-way round's test against the car's mean, which the rule keeps
 * beside the strip's own: there the change gains nothing to speak of, and a daylight console frame with 24 is not
 * expected to differ by it. (Tried: the strip's own test in that test's place. Rear 10: 1845, 4411, 4464 lighter and
 * 58043, 79034 of the strip held at t 1/2, 2/3, less than before; so both stay.)
 * Not held in the strip with 24, 8-bit, rear 24, by view 21: the side nearer the car not darker by the share 4633,
 * 10703, 17313 (at t 2/3 most of them where the profile is flat and the warp is right); the place's means not still by
 * the share 536, 1033, 1811 */
static int steep_rear = 24;
static void test_steep(bool ten, bool quick)
{
    chase_asphalt = chase_coarse = false, chase_diffuser = chase_steep = true, chase_rear = (float)steep_rear;
    const float times[3] = { 1.0f / 3.0f, 0.5f, 2.0f / 3.0f };
    const int base = NG_DEF_hold_fix & ~16, fix = base | 16;
    Frame A(KW, KH, KRW, KRH), B(KW, KH, KRW, KRH), T(KW, KH, KRW, KRH);
    chase_frame(A, 0.0, true, true, ten);
    chase_frame(B, 1.0, true, true, ten);
    Why off = {}, on = {};
    for (int ti = quick ? 2 : 0; ti < 3; ti++) {
        chase_frame(T, times[ti], true, true);
        const Why a = bumper_why(A, B, T, ten, times[ti], base), b = bumper_why(A, B, T, ten, times[ti], fix);
        why_add(off, a), why_add(on, b);
        printf("  the steep contact shadow, the car's lower part at %d, %s, t %.2f:\n", steep_rear, ten ? "10-bit" : "8-bit", times[ti]);
        char name[32];
        snprintf(name, sizeof name, "hold_fix %d", base), why_print(name, a);
        snprintf(name, sizeof name, "hold_fix %d", fix), why_print(name, b);
        /* the scene has the console's strip: with hold_fix 8 most of it is one sample only and not held, and a fifth of
         * it at least is lighter than the truth (the least: 24 %, 10-bit under a black diffuser at t 2/3) */
        EXPECT(2 * a.held[1] < a.lone && 5 * a.light[1] > a.lone, "the steep scene, t %.2f, hold_fix %d: %d of the strip's %d held, %d "
               "lighter than the truth: the scene no longer shows the strip", times[ti], base, a.held[1], a.lone, a.light[1]);
    }
    EXPECT(4 * on.held[1] >= 3 * on.lone && 2 * on.light[1] <= off.light[1] && on.err[1] < off.err[1], "the steep scene, %s: of the "
           "strip's %d pixels hold_fix %d holds %d (three quarters wanted) and leaves %d lighter than the truth, hold_fix %d %d (half "
           "at most wanted); mean error %.2f against %.2f", ten ? "10-bit" : "8-bit", on.lone, fix, on.held[1], on.light[1], base,
           off.light[1], on.err[1] / on.lone, off.err[1] / off.lone);
    if (quick) {
        /* view 21 says "held" for the pixels view 13 does, and gives every held pixel a round */
        const Bumper held = bumper_count(A, B, T, ten, times[2], fix, true, 2);
        Run why;
        why.t = times[2], why.sums = false, why.drive = drive_word(2u, 45u), why.hold_fix = fix, why.view = 21;
        why.from = ivec2(1300, 1380), why.part = ivec2(2540, 2060);
        generate(A, B, why);
        int n = 0;
        for (int y = 1400; y < 2020; y++)
            for (int x = 1340; x < 2500; x++) {
                int miss;
                n += !chase_car(x + 0.5, y + 0.5) && why_at(&why.out[4 * ((size_t)y * KW + x)], ten, &miss) != 0;
            }
        EXPECT(n == held.held + held.held_out, "view 21: %d pixels held, view 13: %d", n, held.held + held.held_out);
    }
    chase_diffuser = chase_steep = false, chase_rear = K_DIFF;
}

/* The plain road without the car, the travel cue on: by debug view 21 the round that holds each pixel the hold takes (dev
 * issue #7's view 19 in 8-bit output: held pixels far over the lit road around the car), and how far the held pixels and
 * the warped ones are from the true frame. Scene 9's part of the screen, in two halves: the road beside and behind the
 * car's place (rows 1500 to 1790) and the fast road below it (to the screen's edge) */
static void test_road_held(bool ten, int road)
{
    chase_asphalt = road == 1, chase_coarse = road == 2;
    const int PX0 = 1200, PY0 = 1500, PX1 = 2900, YM = 1790;
    const float times[3] = { 1.0f / 3.0f, 0.5f, 2.0f / 3.0f };
    float level[256];
    for (int v = 0; v < 256; v++)
        level[v] = ten ? (float)chase_sdr(v) : (float)v;
    Frame A(KW, KH, KRW, KRH), B(KW, KH, KRW, KRH), T(KW, KH, KRW, KRH);
    chase_frame(A, 0.0, false, false, ten);
    chase_frame(B, 1.0, false, false, ten);
    const int fixes[4] = { NG_DEF_hold_fix, NG_DEF_hold_fix | 2, NG_DEF_hold_fix | 32, NG_DEF_hold_fix | 34 };
    for (int f = 0; f < 4; f++) {
        int all[2] = {}, round[2][7] = {};
        double err[2][2] = {}; /* [half][held]: the sum of the difference from the truth */
        int n[2][2] = {};
        for (int ti = 0; ti < 3; ti++) {
            chase_frame(T, times[ti], false, false);
            Run pic, why;
            for (int k = 0; k < 2; k++) {
                Run &r = k ? why : pic;
                r.t = times[ti], r.sums = false, r.drive = drive_word(2u, 45u), r.hold_fix = fixes[f], r.view = k ? 21 : 0;
                r.from = ivec2(PX0, PY0), r.part = ivec2(PX1, KH);
                if (ten)
                    r.ten = true, r.ui_flags = UI_HDR;
                generate(A, B, r);
            }
            for (int y = PY0; y < KH; y++)
                for (int x = PX0; x < PX1; x++) {
                    const size_t i = (size_t)y * KW + x;
                    const uint8_t *o = &pic.out[4 * i];
                    int miss;
                    const int by = why_at(&why.out[4 * i], ten, &miss), h = y >= YM;
                    const float l = luma_of(level[o[0]], level[o[1]], level[o[2]]);
                    const float lt = 255.0f * luma_of(T.rgba[i].x, T.rgba[i].y, T.rgba[i].z);
                    all[h]++, round[h][by]++;
                    err[h][by != 0] += __builtin_fabsf(l - lt), n[h][by != 0]++;
                }
        }
        for (int h = 0; h < 2; h++)
            printf("  the plain road, %s, hold_fix %d, rows %s: held %d of %d (%.1f %%): the pixel %d, hold_fix 8 %d, means %d, "
                   "half-way %d; mean error held %.2f, warped %.2f\n", ten ? "10-bit" : "8-bit", fixes[f], h ? "1790 to 2160" : "1500 to 1790",
                   all[h] - round[h][0], all[h], 100.0 * (all[h] - round[h][0]) / all[h], round[h][1], round[h][2],
                   round[h][3] + round[h][4], round[h][5] + round[h][6], n[h][1] ? err[h][1] / n[h][1] : 0.0, n[h][0] ? err[h][0] / n[h][0] : 0.0);
    }
    chase_asphalt = chase_coarse = false;
}

/* The same camera and car over the coarse road at night (15 % of the light: codes 17 to 36), no shadow: a dim road with
 * texture, which hold_fix 16 is not to hold. Without the car the rule holds nothing (the same pixels held with and
 * without it); with the car, nothing outside the band under it (bumper_band). quick: the first added frame of two in
 * 8-bit and in 10-bit frames, without the car and the pixels held alone; else the three added frames, 8-bit or (ten) 10-bit, both */
static void test_night(bool ten, bool quick)
{
    chase_asphalt = false, chase_coarse = chase_diffuser = true, chase_night = 0.15f;
    const float times[3] = { 1.0f / 3.0f, 0.5f, 2.0f / 3.0f };
    const int base = NG_DEF_hold_fix & ~16, fix = base | 16;
    Frame A(KW, KH, KRW, KRH), B(KW, KH, KRW, KRH), T(KW, KH, KRW, KRH);
    for (int k = quick ? 0 : (int)ten; k < (quick ? 2 : (int)ten + 1); k++)
        for (int car = 0; car < (quick ? 1 : 2); car++) {
            const char *const bits = k ? "10-bit" : "8-bit";
            chase_frame(A, 0.0, car != 0, false, k != 0);
            chase_frame(B, 1.0, car != 0, false, k != 0);
            Bumper off = {}, on = {};
            for (int ti = 0; ti < (quick ? 1 : 3); ti++) {
                if (!quick)
                    chase_frame(T, times[ti], car != 0, false);
                bumper_add(off, bumper_count(A, B, T, k != 0, times[ti], base, car != 0, quick ? 2 : 3));
                bumper_add(on, bumper_count(A, B, T, k != 0, times[ti], fix, car != 0, quick ? 2 : 3));
            }
            printf("  the road at night, %s, %s, hold_fix %d / %d: held of the %d in the band under the car %d / %d, outside it %d / %d",
                   bits, car ? "with the car" : "no car", base, fix, off.reach, off.held, on.held, off.held_out, on.held_out);
            if (!quick)
                printf("; mean error on the road under the car %.2f / %.2f", off.err / off.band, on.err / on.band);
            printf("\n");
            EXPECT(on.held_out == off.held_out, "the road at night, %s: hold_fix %d holds %d pixels outside the band under the "
                   "car, %d holds %d", bits, fix, on.held_out, base, off.held_out);
            if (!car)
                EXPECT(on.held == off.held, "the road at night, %s, no car: hold_fix %d holds %d pixels, %d holds %d", bits, fix,
                       on.held, base, off.held);
        }
    chase_coarse = chase_diffuser = false, chase_night = 1.0f;
}
static void test_contact(void)
{
    EXPECT((NG_DEF_hold_fix & 16) == 0, "hold_fix's default is %d: bit 16 is off until a console A/B", NG_DEF_hold_fix);
    test_bumper(false, true);
    test_night(false, true);
    test_steep(false, true);
}
/* ---- 0. the harness itself: a plain pan comes out as the frame at t = 1/2, exactly ---- */
static void test_plain_pan(void)
{
    Frame A, B, T;
    const float V = 40.0f; /* right, an even number of render texels: every sample lands on a texel */
    for (int k = 0; k < 3; k++) {
        Frame &f = k == 0 ? A : k == 1 ? B : T;
        const float shift = k == 0 ? 0.0f : k == 1 ? V : V / 2;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float u = (float)x - shift;
                set_px(f, x, y, 40 + 180 * noise(u, (float)y), 90, 60 + 120 * noise(u + 500, (float)y));
            }
        set_field(f, vec2(-V / S, 0.0f), 30.0f);
    }
    Run r;
    generate(A, B, r);
    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = (int)V; x < W - (int)V; x++) /* the edges: what enters or leaves the screen */
            bad += r.out[4 * (y * W + x)] != (uint8_t)(T.rgba[y * W + x].x * 255.0f + 0.5f);
    EXPECT(bad == 0, "a plain pan: %d pixels unlike the frame at t = 1/2", bad);
}

/* ---- 6. a sky: holes far from anything scattered ----
 * A pan with the game's no-motion vector (-10000, -10000) over the top half of the screen, as its sky has: every sky
 * texel is thrown off the screen by the scatter, so the field there is holes more than 64 texels from any scattered
 * texel (the pyramid's level-0 rule 1 finds nothing there and the coarser levels fill them). Nothing is asserted on
 * the picture: the run is for the sums (main) of the field and the picture over such holes, with and without A's
 * snapshot's rules (pan_fix 0 and its default) and in debug view 12 (the field) */
static void scene_sky(Frame &A, Frame &B)
{
    const float V = 90.0f; /* to the right, shown pixels a game frame */
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float u = (float)x - shift;
                if (y < H / 2)
                    set_px(f, x, y, 20 + 30 * noise(u * 0.25f, (float)y * 0.25f), 30, 70);
                else
                    set_px(f, x, y, 50 + 160 * noise(u, (float)y), 80 + 90 * noise(u + 300, (float)y), 60);
            }
        set_field(f, vec2(-V / S, 0.0f), 40.0f);
        for (int y = 0; y < RH / 2; y++)
            for (int x = 0; x < RW; x++)
                f.motion[y * RW + x] = vec4(-10000.0f, -10000.0f, 0, 0), f.depth[y * RW + x] = vec4(0.0f);
        for (int y = 100; y < 190; y++) /* a tower against the sky, nearer: 20 m */
            for (int x = 300 + (k ? (int)V / S : 0); x < 330 + (k ? (int)V / S : 0); x++)
                f.depth[y * RW + x] = vec4(0.05f / 20.0f, 0, 0, 0), f.motion[y * RW + x] = vec4(-V / S, 0.0f, 0, 0);
    }
}

static void test_sky(void)
{
    Frame A, B;
    scene_sky(A, B);
    Run plain, ps0, field;
    ps0.pan_fix = 0;
    field.view = 12;
    generate(A, B, plain);
    generate(A, B, ps0);
    generate(A, B, field);
}

/* ---- 7. a still place under a passing thing, and still UI over a pan ----
 * For the sums (main), as 6: two scenes whose pixels reach the resolve's rules that read this pixel in A and in B
 * besides the plain blend. First a still world with a thing passing over it between A and B: where the field holds the
 * thing at t = 1/2 the place is still in both frames (fill_fix's still place), except over a light that changes
 * between them. Then a pan under a still UI box by the game's mark, half of it one colour and half stripes, so close
 * to the left edge that the world behind it is off the screen in the other frame: rule 8 asks ui_edge_px there */
static void scene_still_place(Frame &A, Frame &B)
{
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const int x0 = k ? 320 : 200; /* the thing, shown pixels: 120 to the right from A to B, 48 x 48 */
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float n = noise((float)x, (float)y);
                float r = 50 + 160 * n, g = 70 + 120 * noise((float)x + 500, (float)y), b = 60 + 80 * n;
                if (k && x >= 260 && x < 290 && y >= 300 && y < 348) /* the light, brighter in B */
                    r += 40, g += 40, b += 40;
                if (x >= x0 && x < x0 + 48 && y >= 300 && y < 348)
                    r = 220, g = 60 + 40 * noise((float)x * 2, (float)y * 2), b = 40;
                set_px(f, x, y, r, g, b);
            }
        set_field(f, vec2(0.0f), 30.0f);
        for (int y = 150; y < 174; y++)
            for (int x = x0 / S; x < x0 / S + 24; x++) /* its texels: 5 m away */
                f.motion[y * RW + x] = vec4(-120.0f / S, 0.0f, 0, 0), f.depth[y * RW + x] = vec4(0.05f / 5.0f, 0, 0, 0);
    }
}

static void scene_ui_box(Frame &A, Frame &B)
{
    const float V = 120.0f; /* to the right, shown pixels a game frame */
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float u = (float)x - shift;
                set_px(f, x, y, 40 + 170 * noise(u, (float)y), 60 + 140 * noise(u + 300, (float)y), 80);
                if (x >= 70 && x < 116 && y >= 100 && y < 160) { /* the box: one colour, then stripes from x 100 */
                    const bool light = x >= 100 && x % 6 >= 3;
                    const float r = x < 100 ? 200.0f : light ? 230.0f : 30.0f, b = x < 100 ? 60.0f : light ? 230.0f : 200.0f;
                    f.rgba[y * W + x] = vec4(q8(r), q8(x < 100 ? 200.0f : r), q8(b), 1.0f);
                }
            }
        set_field(f, vec2(-V / S, 0.0f), 80.0f);
    }
}

static void test_still_ui(void)
{
    Frame A, B;
    scene_still_place(A, B);
    Run still;
    generate(A, B, still);
    scene_ui_box(A, B);
    Run box;
    generate(A, B, box);
}

/* ---- 9. UI motion (uimotion.comp, ps5-mvfg's PASS 12): which UI moved with the world ----
 * Its two halves on masks drawn in the UI layer (3840 x 2160) and B's snapshot from a 960 x 540 render, two game
 * frames in a row (the second reads the first's tiles: the frame before's motion), with the world panning right
 * 192 layer px a game frame, then standing. The masks: the status bars and the minimap (the fixed HUD), a help text
 * and an ammo counter whose digits change (still HUD), a prompt that moves with the world, a marker that moves with
 * the far background in front of a nearer wall, two small elements with motions of their own (one alone, one beside a
 * still text). The test asserts the tiles' states where the scene decides them, and prints the sum of everything
 * the halves wrote (the tiles' motions and states, their lists, the counts): a change that must not change the
 * outcome, such as a cheaper misfit, keeps it. */
static const int UW = 3840, UH = 2160, UMW = UW / 32, URW = 960, URH = 540;
static const uint UTX = 120u, UTY = 68u, UTN = UTX * UTY, UTL_K = 8u;
static const uint UMN = (uint)(UMW * UH), UTM_OFF = 6u * UMN + 3u * 4096u, UTL_OFF = UTM_OFF + 2u * UTN;
static const uint UST_MO = 8u, UST_MO_HAD = 9u, UST_MO_COUNT = 10u;
enum : uint { US_NONE = 0u, US_STILL = 1u, US_MOVING = 2u, US_UNSURE = 3u };

static void umask_set(std::vector<uint32_t> &buf, uint base, int x, int y)
{
    if (x >= 0 && y >= 0 && x < UW && y < UH)
        buf[base + (uint)(y * UMW + (x >> 5))] |= 1u << (x & 31);
}
/* a text-like block: glyph cells of 4 x 4 px, about half of them set (k: which text) */
static void umask_text(std::vector<uint32_t> &buf, uint base, int x0, int y0, int w, int h, int k)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (hash(x / 4 + 1000 * k, y / 4) > 0.5f)
                umask_set(buf, base, x0 + x, y0 + y);
}
struct UiScene {
    vec2 world;     /* the far world's motion, layer px, B's place minus A's */
    bool moved_hud; /* the ammo digits and the minimap's inside changed between the game frames */
};
/* game frame n's mask: element positions advance by their motions once a frame from frame 0 */
static void umask_frame(std::vector<uint32_t> &buf, uint base, int n, const UiScene &sc)
{
    std::fill(buf.begin() + base, buf.begin() + base + UMN, 0u);
    const ivec2 w = ivec2((int)sc.world.x, (int)sc.world.y) * n;
    umask_text(buf, base, 1400, 40, 1000, 80, 1);            /* the status bars */
    umask_text(buf, base, 80, 1740, 560, 360, 2 + (sc.moved_hud ? n : 0)); /* the minimap (its inside changes) */
    umask_text(buf, base, 100, 300, 600, 160, 3);            /* a help text */
    umask_text(buf, base, 3300, 1850, 200, 100, 4);          /* the ammo counter's frame */
    umask_text(buf, base, 3500, 1850, 120, 100, 5 + (sc.moved_hud ? n : 0)); /* its digits */
    umask_text(buf, base, 1700 + w.x, 900 + w.y, 160, 60, 6); /* a prompt on the world */
    for (int y = -24; y <= 24; y++)                           /* a marker on the far background: a diamond */
        for (int x = -24; x <= 24; x++)
            if (abs(x) + abs(y) <= 24 && abs(x) + abs(y) >= 18)
                umask_set(buf, base, 2850 + w.x + x, 1300 + w.y + y);
    const ivec2 e = w + ivec2(13, -9) * n;                    /* an element alone, its own motion */
    umask_text(buf, base, 1100 + e.x, 1500 + e.y, 64, 40, 7);
    const ivec2 f = w + ivec2(10, 6) * n;                     /* one beside a still text */
    umask_text(buf, base, 600 + f.x, 1100 + f.y, 64, 40, 8);
    umask_text(buf, base, 900, 1080, 120, 80, 9);
}
/* B's snapshot: the far world everywhere, a nearer wall (twice the motion) behind the marker */
static void usnap_frame(std::vector<uint32_t> &snap, const UiScene &sc)
{
    const float to_render = (float)URW / (float)UW;
    for (int y = 0; y < URH; y++)
        for (int x = 0; x < URW; x++) {
            const bool wall = x >= 650 && x < 780 && y >= 275 && y < 375; /* layer 2600..3120 x 1100..1500 */
            const vec2 m = (wall ? sc.world * 2.0f : sc.world) * -to_render;
            snap[(uint)(y * URW + x) * 2u] = packHalf2x16(m);
            snap[(uint)(y * URW + x) * 2u + 1u] = floatBitsToUint(0.05f / (wall ? 4.0f : 40.0f));
        }
}
static uint64_t sum_uimo = 1469598103934665603ull;
static uint ustate(const std::vector<uint32_t> &buf, int x, int y) { return buf[UTM_OFF + 2u * ((uint)(y / 32) * UTX + (uint)(x / 32)) + 1u]; }
static vec2 umotion(const std::vector<uint32_t> &buf, int x, int y)
{
    return unpackHalf2x16(buf[UTM_OFF + 2u * ((uint)(y / 32) * UTX + (uint)(x / 32))]);
}

static void test_ui_motion(void)
{
    const uint maskB = 0u, maskA = 2u * UMN;
    std::vector<uint32_t> buf(UTL_OFF + 3u * UTN * UTL_K), uist(ST_WORDS), snap((uint)(URW * URH) * 2u);
    Env env = {};
    env.NgSnap = snap.data(), env.NgUiBuf = buf.data(), env.NgUiState = uist.data();
    NgUi ui = {};
    ui.flags = UI_MASKS, ui.maskB = maskB, ui.maskA = maskA, ui.ntimes = 2, ui.t0 = 1.0f / 3.0f, ui.t1 = 2.0f / 3.0f;
    ui.render_size = ivec2(URW, URH), ui.display_size = ivec2(UW, UH), ui.to_render = (float)URW / (float)UW;
    env.NgUi = &ui, env.NgUi_size = sizeof ui;
    const UiScene scenes[] = { { vec2(192.0f, 0.0f), true }, { vec2(0.0f), true }, { vec2(192.0f, 0.0f), false } };
    uint frame = 10u;
    for (const UiScene &sc : scenes)
        for (int n = 1; n <= 2; n++, frame++) {
            umask_frame(buf, maskA, n - 1, sc);
            umask_frame(buf, maskB, n, sc);
            usnap_frame(snap, sc);
            ui.frame = frame;
            pass_uimo0::run(env, (int)UTX, (int)UTY);
            pass_uimo1::run(env, (int)UTX, (int)UTY);
            sum_add(&sum_uimo, &buf[UTM_OFF], (UTL_OFF + 3u * UTN * UTL_K - UTM_OFF) * 4u);
            sum_add(&sum_uimo, &uist[UST_MO], (UST_MO_COUNT + 7u - UST_MO) * 4u);
            if (&sc != &scenes[0])
                continue;
            /* the pan: the fixed HUD and the still texts STILL, the prompt and the marker MOVING with the world, the
             * element alone with its own motion */
            EXPECT(ustate(buf, 1600, 64) == US_STILL && ustate(buf, 300, 1900) == US_STILL, "frame %u: the fixed HUD %u %u",
                   frame, ustate(buf, 1600, 64), ustate(buf, 300, 1900));
            EXPECT(ustate(buf, 300, 352) == US_STILL && ustate(buf, 3340, 1888) == US_STILL, "frame %u: still text %u %u",
                   frame, ustate(buf, 300, 352), ustate(buf, 3340, 1888));
            const int px = 1700 + 192 * n, mx = 2850 + 192 * n;
            EXPECT(ustate(buf, px + 64, 928) == US_MOVING && umotion(buf, px + 64, 928) == vec2(192.0f, 0.0f),
                   "frame %u: the prompt %u (%g %g)", frame, ustate(buf, px + 64, 928), umotion(buf, px + 64, 928).x,
                   umotion(buf, px + 64, 928).y);
            EXPECT(ustate(buf, mx, 1300) == US_MOVING, "frame %u: the marker %u (%g %g)", frame, ustate(buf, mx, 1300),
                   umotion(buf, mx, 1300).x, umotion(buf, mx, 1300).y);
            printf("  ui motion frame %u: element alone %u (%g %g), beside text %u (%g %g); counts", frame,
                   ustate(buf, 1100 + 205 * n + 16, 1500 - 9 * n + 16), umotion(buf, 1100 + 205 * n + 16, 1500 - 9 * n + 16).x,
                   umotion(buf, 1100 + 205 * n + 16, 1500 - 9 * n + 16).y, ustate(buf, 600 + 202 * n + 16, 1100 + 6 * n + 16),
                   umotion(buf, 600 + 202 * n + 16, 1100 + 6 * n + 16).x, umotion(buf, 600 + 202 * n + 16, 1100 + 6 * n + 16).y);
            for (uint k = 0; k < 7u; k++)
                printf(" %u", uist[UST_MO_COUNT + k]);
            printf("\n");
        }
    printf("  ui motion: sum %016llx\n", (unsigned long long)sum_uimo);
    /* the sum of uimotion.comp as it was before misfit's stop and the skips: a change of the work only keeps it */
    EXPECT(sum_uimo == 0xe61f84801d7090d0ull, "ui motion: sum %016llx, not e61f84801d7090d0: the halves' outcome changed",
           (unsigned long long)sum_uimo);
}

/* ---- 10. pan_fix 64: the dilation's ring in a fast pan ----
 * From a moving car: a fence 4 m away, bars one render texel wide every 8 texels, passing 37 render texels (74 shown
 * px) a game frame, in front of a far background (60 m) that moves 6 texels, above the player's car (6 m, still on
 * the screen). The frame at t = 1/2 is known exactly (bars and background half-way), so each shown pixel's error is
 * measured, by class: the bars, the texel either side of a bar at t (where the dilation, clear.comp, carries the
 * bar's motion and depth) and the rest of the gaps. Without pan_fix 64 neither sample is visible on the ring and the
 * resolve took A's sample, background from the bar's whole move away: streaks beside every bar, on foot and in a car
 * (ps5-mvfg's rules; NG the same). In a car the hold (hold.glsl) also holds the bars (pan_fix 1 is the fix there) and
 * many gap pixels (its rounds on means: the bars pass through the 16 px means; no fix here).
 * Then a car whose outline is blended over a render texel, as an upscaled picture has it (there the dilation carries
 * the blend with the car): crossing the screen fast in front of a still background, and nearly still on the screen
 * while the background pans (the player's car as the camera turns). The ring rule must not make its outline worse.
 * And every earlier scene: with pan_fix 64 the picture changes only on the pixels debug view 17 shows cyan (the
 * rule's own pixels). */
static const int FENCE_Y0 = 30, FENCE_Y1 = 120, FENCE_GAP = 8;
static bool fence_bar(float xr, int yr) /* xr: the render column in the fence's own frame */
{
    const int k = (int)floor(xr);
    return yr >= FENCE_Y0 && yr < FENCE_Y1 && ((k % FENCE_GAP) + FENCE_GAP) % FENCE_GAP == 0;
}
static void scene_fence(Frame &F, float n, float vf, float vb)
{
    const float shown_f = 2.0f * vf * n, shown_b = 2.0f * vb * n;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float u = (float)x - shown_b, n0 = noise(u, (float)y);
            float r = 40 + 150 * n0, g = 70 + 120 * noise(u + 700.0f, (float)y), b = 60 + 60 * n0;
            if (fence_bar(((float)x - shown_f) / 2.0f, y / 2))
                r = 225 + 20 * noise((float)y * 2.0f, 0.0f), g = 220, b = 190;
            if (x >= 400 && x < 560 && y >= 280 && y < 370) /* the car */
                r = 30 + 40 * noise((float)x * 3, (float)y * 3), g = 30, b = 120;
            set_px(F, x, y, r, g, b);
        }
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            const bool bar = fence_bar((float)x - vf * n, y), car = x >= 200 && x < 280 && y >= 140 && y < 185;
            F.motion[y * RW + x] = vec4(car ? 0.0f : bar ? -vf : -vb, 0.0f, 0, 0);
            F.depth[y * RW + x] = vec4(0.05f / (car ? 6.0f : bar ? 4.0f : 60.0f), 0, 0, 0);
        }
}
/* the class of a shown pixel of the fence at t = 1/2 (vf: the bars' move in render texels): -1 outside it */
enum { FC_BAR, FC_RING, FC_GAP, FC_N };
static int fence_class(int x, int y, float vf)
{
    const int yr = y / 2;
    if (x < 100 || x >= W - 100 || yr < FENCE_Y0 + 2 || yr >= FENCE_Y1 - 2)
        return -1;
    const float xr = ((float)x + 0.5f - vf) / 2.0f; /* the pixel's centre in the fence's frame at t = 1/2 */
    const float k = xr - FENCE_GAP * floor(xr / FENCE_GAP); /* 0..8: the bar is 0..1 */
    return k < 1.0f ? FC_BAR : (k < 2.0f || k >= FENCE_GAP - 1.0f) ? FC_RING : FC_GAP;
}
static int px_error(const Run &r, const Frame &T, int x, int y)
{
    const uint8_t *o = &r.out[4 * (y * W + x)];
    const vec4 t = T.rgba[y * W + x];
    const float tc[3] = { t.x, t.y, t.z };
    int e = 0;
    for (int ch = 0; ch < 3; ch++)
        e = max(e, abs((int)o[ch] - (int)(tc[ch] * 255.0f + 0.5f)));
    return e;
}
struct ClassStats {
    double err[FC_N] = {};
    int held[FC_N] = {};
};
/* the mean error per class and the pixels held (view 13 white); cls(x, y): the class or -1 */
template <class F> static ClassStats class_run(const Frame &A, const Frame &B, const Frame &T, int32_t pan_fix, uint drive, F cls)
{
    Run pic, v13;
    pic.pan_fix = v13.pan_fix = pan_fix, pic.drive = v13.drive = drive;
    pic.ui_flags = v13.ui_flags = 0; /* no HUD rules: the world's rules alone */
    v13.view = 13;
    generate(A, B, pic);
    generate(A, B, v13);
    ClassStats st;
    long n[FC_N] = {};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const int k = cls(x, y);
            if (k < 0)
                continue;
            n[k]++, st.err[k] += px_error(pic, T, x, y), st.held[k] += rule_at(v13, x, y) == R_HELD;
        }
    for (int k = 0; k < FC_N; k++)
        st.err[k] = n[k] ? st.err[k] / (double)n[k] : 0.0;
    return st;
}

/* a car 6 m away moving vc render texels a game frame over a far background (60 m) moving vb, its outline blended over
 * one render texel (2 shown px) as the upscaled picture has it; its texels are those whose centre is on it */
static void scene_aa_car(Frame &F, float n, float vc, float vb)
{
    const float x0 = 300.0f + 2.0f * vc * n, x1 = x0 + 240.0f, y0 = 200.0f, y1 = 330.0f; /* shown px */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float xb = (float)x - 2.0f * vb * n, n0 = noise(xb, (float)y);
            const float bg[3] = { 50 + 160 * n0, 60 + 140 * noise(xb + 500.0f, (float)y), 70 + 50 * n0 };
            const float u = (float)x + 0.5f - x0;
            const float car[3] = { 200 + 30 * noise(u * 3.0f, (float)y * 3.0f), 40, 40 };
            /* the cover of a 2 px wide box at the pixel's centre */
            const float cx = clamp(min((float)x + 1.5f, x1) - max((float)x - 0.5f, x0), 0.0f, 2.0f) / 2.0f;
            const float cy = clamp(min((float)y + 1.5f, y1) - max((float)y - 0.5f, y0), 0.0f, 2.0f) / 2.0f;
            const float a = cx * cy;
            set_px(F, x, y, mix(bg[0], car[0], a), mix(bg[1], car[1], a), mix(bg[2], car[2], a));
        }
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            const float sx = 2.0f * (float)x + 1.0f, sy = 2.0f * (float)y + 1.0f;
            const bool on = sx >= x0 && sx < x1 && sy >= y0 && sy < y1;
            F.motion[y * RW + x] = vec4(on ? -vc : -vb, 0.0f, 0, 0);
            F.depth[y * RW + x] = vec4(0.05f / (on ? 6.0f : 60.0f), 0, 0, 0);
        }
}

/* a run's picture with and without pan_fix 64: the pixels that differ, those of them view 17 shows cyan */
static void ring_only(const Frame &A, const Frame &B, Run base, const char *name)
{
    base.pan_fix &= ~64;
    Run on = base, v17 = base;
    on.pan_fix |= 64, v17.pan_fix |= 64, v17.view = 17;
    generate(A, B, base);
    generate(A, B, on);
    generate(A, B, v17);
    int differ = 0, outside = 0, cyan = 0;
    for (int i = 0; i < W * H; i++) {
        const uint8_t *v = &v17.out[4 * i];
        const bool ring = v[0] < 80 && v[1] >= 176 && v[2] >= 176;
        cyan += ring;
        if (memcmp(&base.out[4 * i], &on.out[4 * i], 4) != 0)
            differ++, outside += !ring;
    }
    EXPECT(outside == 0, "pan_fix 64, %s: %d pixels changed that are not the ring rule's", name, outside);
    printf("  pan_fix 64 on %s: %d pixels changed, %d the rule's (view 17 cyan)\n", name, differ, cyan);
}

/* Where B shows a near surface at the ring's own place, the ring rule must leave the pixel (fill.glsl: "where B shows a
 * clearly farther surface at this place too"): bars one render texel wide 4 m away, VT texels a game frame to the
 * right, each with a twin of its kind VT / 2 + 1 texels behind it, so that in B the twin is on the bar's left ring
 * texel at t = 1/2. A and B elsewhere there (the samples of that texel's pixels) show the far background (60 m), so
 * every other test of the rule passes: the left ring texel is the rule's, but for B's near twin. Its right ring texel
 * (B far there) is the rule's own, the proof the scene reaches it */
static const int TWIN_G = 48, TWIN_VT = 36;
static void scene_twin(Frame &F, float n)
{
    const float vb = 6.0f;
    auto near = [&](int xr, int yr, bool *twin) {
        const float b = (float)xr - (float)TWIN_VT * n; /* the bar's own frame */
        const int k = (int)floor(b), m = ((k % TWIN_G) + TWIN_G) % TWIN_G;
        *twin = m == TWIN_G - (TWIN_VT / 2 + 1);
        return yr >= FENCE_Y0 && yr < FENCE_Y1 && (m == 0 || *twin);
    };
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float u = (float)x - 2.0f * vb * n, n0 = noise(u, (float)y);
            float r = 40 + 150 * n0, g = 70 + 120 * noise(u + 700.0f, (float)y), b = 60 + 60 * n0;
            bool twin;
            if (near(x / 2, y / 2, &twin))
                r = twin ? 200.0f : 225.0f, g = twin ? 80.0f : 220.0f, b = twin ? 60.0f : 190.0f;
            set_px(F, x, y, r, g, b);
        }
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            bool twin;
            const bool bar = near(x, y, &twin);
            F.motion[y * RW + x] = vec4(bar ? -(float)TWIN_VT : -vb, 0.0f, 0, 0);
            F.depth[y * RW + x] = vec4(0.05f / (bar ? 4.0f : 60.0f), 0, 0, 0);
        }
}
static void test_ring_near_b(void)
{
    Frame A, B;
    scene_twin(A, 0.0f);
    scene_twin(B, 1.0f);
    const int32_t off = NG_DEF_pan_fix & ~64;
    Run base, on, v17;
    base.pan_fix = off, on.pan_fix = v17.pan_fix = off | 64, v17.view = 17;
    base.ui_flags = on.ui_flags = v17.ui_flags = 0;
    generate(A, B, base);
    generate(A, B, on);
    generate(A, B, v17);
    int left = 0, left_cyan = 0, left_changed = 0, right_cyan = 0;
    for (int k = 1; k * TWIN_G + TWIN_VT / 2 + 1 < RW - 8; k++)
        for (int side = -1; side <= 1; side += 2) {
            const int xr = k * TWIN_G + TWIN_VT / 2 + side; /* the bar's ring texels at t = 1/2 */
            for (int y = 2 * FENCE_Y0 + 4; y < 2 * FENCE_Y1 - 4; y++)
                for (int x = 2 * xr; x < 2 * xr + 2; x++) {
                    const uint8_t *v = &v17.out[4 * (y * W + x)];
                    const bool cyan = v[0] < 80 && v[1] >= 176 && v[2] >= 176;
                    if (side < 0) {
                        left++, left_cyan += cyan;
                        left_changed += memcmp(&base.out[4 * (y * W + x)], &on.out[4 * (y * W + x)], 4) != 0;
                    } else
                        right_cyan += cyan;
                }
        }
    EXPECT(left_cyan == 0 && left_changed == 0, "pan_fix 64 with B near at the ring: %d of %d pixels taken by the ring rule, %d "
           "changed", left_cyan, left, left_changed);
    EXPECT(right_cyan > left / 2, "pan_fix 64, the twins: only %d ring pixels where B is far: the scene no longer reaches the rule",
           right_cyan);
    printf("  pan_fix 64 with B near at the ring: %d of %d pixels the rule's (%d changed); beside it, B far: %d\n", left_cyan,
           left, left_changed, right_cyan);
}

static void test_ring(void)
{
    const float vf = 37.0f, vb = 6.0f;
    Frame A, B, T;
    scene_fence(A, 0.0f, vf, vb);
    scene_fence(B, 1.0f, vf, vb);
    scene_fence(T, 0.5f, vf, vb);
    auto fence = [&](int x, int y) { return fence_class(x, y, vf); };
    const uint drive = drive_word(2u, 45u), foot = drive_word(2u, 0u);
    const int32_t off = NG_DEF_pan_fix & ~64;
    const ClassStats f0 = class_run(A, B, T, off, foot, fence), f1 = class_run(A, B, T, off | 64, foot, fence);
    const ClassStats d0 = class_run(A, B, T, off, drive, fence), d1 = class_run(A, B, T, off | 65, drive, fence);
    EXPECT(f0.err[FC_RING] > 30.0, "the fence on foot without pan_fix 64: the ring's error only %.1f; the scene no longer shows it", f0.err[FC_RING]);
    EXPECT(f1.err[FC_RING] < 1.0 && f1.err[FC_GAP] < 1.0 && f1.err[FC_BAR] < 1.0, "the fence on foot, pan_fix 64: errors bar %.1f ring %.1f gap %.1f",
           f1.err[FC_BAR], f1.err[FC_RING], f1.err[FC_GAP]);
    EXPECT(d0.held[FC_BAR] > 0 && d1.held[FC_BAR] == 0 && d1.err[FC_BAR] < 1.0 && d1.err[FC_RING] < 1.0,
           "the fence in a car, pan_fix 1 + 64: bars held %d (without: %d), errors bar %.1f ring %.1f", d1.held[FC_BAR],
           d0.held[FC_BAR], d1.err[FC_BAR], d1.err[FC_RING]);
    printf("  fence, mean error bar / ring / gap: on foot %.1f / %.1f / %.1f, with pan_fix 64 %.1f / %.1f / %.1f; in a car %.1f / %.1f / "
           "%.1f (gap pixels held %d), with pan_fix 1 + 64 %.1f / %.1f / %.1f (held %d)\n", f0.err[FC_BAR], f0.err[FC_RING],
           f0.err[FC_GAP], f1.err[FC_BAR], f1.err[FC_RING], f1.err[FC_GAP], d0.err[FC_BAR], d0.err[FC_RING], d0.err[FC_GAP],
           d0.held[FC_GAP], d1.err[FC_BAR], d1.err[FC_RING], d1.err[FC_GAP], d1.held[FC_GAP]);

    /* the blended outline: within 2 render texels of the car's left edge at t (class 0) and its right edge (1), its
     * inside (2) */
    Frame CA, CB, CT, DA, DB;
    const float cases[2][2] = { { 29.5f, 0.0f }, { 1.0f, 30.0f } }; /* crossing; still on the screen in a pan */
    for (int k = 0; k < 2; k++) {
        const float vc = cases[k][0], vbg = cases[k][1];
        scene_aa_car(k ? DA : CA, 0.0f, vc, vbg);
        scene_aa_car(k ? DB : CB, 1.0f, vc, vbg);
        scene_aa_car(CT, 0.5f, vc, vbg);
        auto outline = [&](int x, int y) {
            const float x0 = 300.0f + vc, x1 = x0 + 240.0f, fx = (float)x + 0.5f;
            if (y < 210 || y >= 320)
                return -1;
            return abs(fx - x0) < 4.0f ? 0 : abs(fx - x1) < 4.0f ? 1 : (fx > x0 + 4.0f && fx < x1 - 4.0f) ? 2 : -1;
        };
        const Frame &XA = k ? DA : CA, &XB = k ? DB : CB;
        const ClassStats c0 = class_run(XA, XB, CT, off, foot, outline), c1 = class_run(XA, XB, CT, off | 64, foot, outline);
        for (int e = 0; e < 3; e++)
            EXPECT(c1.err[e] <= c0.err[e] + 0.5, "the blended outline (%s), pan_fix 64: error %.1f in class %d (without %.1f)",
                   k ? "still, the world panning" : "crossing", c1.err[e], e, c0.err[e]);
        printf("  a car's blended outline %s, mean error left / right / inside: %.1f / %.1f / %.1f, with pan_fix 64 %.1f / %.1f / %.1f\n",
               k ? "still in a pan" : "crossing", c0.err[0], c0.err[1], c0.err[2], c1.err[0], c1.err[1], c1.err[2]);
    }

    /* the earlier scenes */
    Frame SA, SB;
    scene_overlay(SA, SB);
    ring_only(SA, SB, Run(), "the overlay scene");
    scene_band(SA, SB);
    ring_only(SA, SB, Run(), "the exit band");
    scene_box(SA, SB);
    ring_only(SA, SB, Run(), "the car's box");
    scene_corner(SA, SB);
    ring_only(SA, SB, Run(), "the poles in the band");
    scene_sky(SA, SB);
    ring_only(SA, SB, Run(), "the sky");
    scene_still_place(SA, SB);
    ring_only(SA, SB, Run(), "the still place");
    scene_ui_box(SA, SB);
    ring_only(SA, SB, Run(), "the UI box");
    ring_only(A, B, Run(), "the fence");
    ring_only(CA, CB, Run(), "the crossing car");
    ring_only(DA, DB, Run(), "the car in a pan");
    test_ring_near_b();
}

/* ---- 10-bit frames: the phone in a moving car (tester issue #3, HDR, the UI masks off) ----
 * With 10-bit buffers the game's frames carry no UI mark (alpha 3 of 3 everywhere), so the resolve's rules by the mark
 * cannot hold the phone; ps5-mvfg holds it by its element box there, by default (mvfg.inc g_fg_hud_extra; NG's hud_fix
 * 4). The scene: the world (noise) panning right at V shown pixels a game frame, and a still frosted panel with text
 * inside the phone's box (2990..3780 x 1560..2112 of 3840 x 2160: 747.5..945 x 390..528 here). Without the boxes the
 * world's motion drags the panel's text; with them the panel comes from the nearer game frame, exactly. */
static const int PH_X0 = 760, PH_X1 = 935, PH_Y0 = 445, PH_Y1 = 522; /* the panel */
static const int BOX_X0 = 747, BOX_X1 = 945, BOX_Y0 = 390, BOX_Y1 = 528; /* the phone's box, whole pixels around it */

static float phone_world(float u, int y, int c)
{
    return c == 0 ? 40 + 170 * noise(u, (float)y) : c == 1 ? 60 + 140 * noise(u + 300, (float)y) : 80;
}
/* alpha: 1 the 10-bit frames' (3 of 3 everywhere); 0: the same picture as 8-bit frames without a UI mark */
static void scene_phone(Frame &A, Frame &B, float V, float alpha = 1.0f)
{
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? V : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float u = (float)x - shift;
                float r = phone_world(u, y, 0), g = phone_world(u, y, 1), b = phone_world(u, y, 2);
                if (x >= PH_X0 && x < PH_X1 && y >= PH_Y0 && y < PH_Y1) { /* the panel, text in 3 x 9 glyph cells */
                    const bool ink = y >= 452 && y < 515 && (y - 452) % 9 < 6 && hash((x - PH_X0) / 3, (y - 452) / 9) > 0.45f &&
                                     (x % 3) != 2;
                    r = g = b = ink ? 30.0f : 190.0f;
                }
                f.rgba[y * W + x] = vec4(q8(r), q8(g), q8(b), alpha);
            }
        set_field(f, vec2(-V / S, 0.0f), 30.0f);
    }
}
static double dabs(double v) { return v < 0 ? -v : v; } /* (no <cmath>: its abs would clash with glsl.hpp's) */
/* mean error per channel (0..255) of the panel against the newer game frame's (it is still: either frame's) */
static double panel_err(const Run &r, const Frame &B)
{
    double e = 0;
    int n = 0;
    for (int y = PH_Y0; y < PH_Y1; y++)
        for (int x = PH_X0; x < PH_X1; x++, n++) {
            const uint8_t *o = &r.out[4 * (y * W + x)];
            const vec4 t = B.rgba[y * W + x];
            e += dabs(o[0] - t.x * 255.0) + dabs(o[1] - t.y * 255.0) + dabs(o[2] - t.z * 255.0);
        }
    return e / (3.0 * n);
}
/* mean error of the world in a rectangle against the world at t = 1/2 (the panel and a 5 px rim left out) */
static double world_err(const Run &r, float V, int x0, int y0, int x1, int y1)
{
    double e = 0;
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            if (x >= PH_X0 - 5 && x < PH_X1 + 5 && y >= PH_Y0 - 5 && y < PH_Y1 + 5)
                continue;
            const uint8_t *o = &r.out[4 * (y * W + x)];
            for (int c = 0; c < 3; c++)
                e += dabs(o[c] - q8(phone_world((float)x - V * 0.5f, y, c)) * 255.0);
            n++;
        }
    return e / (3.0 * n);
}
static void test_phone(void)
{
    for (float V : { 120.0f, 40.0f }) {
        Frame A, B;
        scene_phone(A, B, V);
        /* hud 0 without a UI layer (UI Masks Off) and hud 1 (the presets with HDR output); hud_fix at its default and 0 */
        for (int always = 0; always < 2; always++) {
            Run def, off;
            def.ten = off.ten = true;
            /* the travel cue off: the boxes' own work (with the cue on, the shadow hold's rounds hold most of the
             * still panel by themselves, and the run without the boxes no longer shows the case) */
            def.drive = off.drive = drive_word(2u, 0u);
            def.ui_flags = off.ui_flags = always ? UI_HUD | UI_ALWAYS | UI_HDR : UI_HUD | UI_MARKS_ONLY | UI_HDR;
            off.hud_fix = 0;
            generate(A, B, def);
            generate(A, B, off);
            const double e_def = panel_err(def, B), e_off = panel_err(off, B);
            EXPECT(e_def < 1.0, "V %.0f, hud %d: the phone's panel off by %.2f a channel with hud_fix %d (without the boxes %.2f)",
                   V, always, e_def, NG_DEF_hud_fix, e_off);
            EXPECT(e_off > 5.0, "V %.0f, hud %d: the panel without the boxes off by only %.2f: the scene does not show the case",
                   V, always, e_off);
            /* only the phone voted (half 1 in its votes' boxes: the money's text, the bars, the popup and the
             * notifications see the panning world, no still edge) */
            EXPECT(def.votes[3] != 0u && !def.votes[0] && !def.votes[1] && !def.votes[2] && !def.votes[4],
                   "V %.0f, hud %d: votes %08x %08x %08x %08x %08x, the phone's alone wanted", V, always, def.votes[0],
                   def.votes[1], def.votes[2], def.votes[3], def.votes[4]);
            EXPECT(!off.votes[0] && !off.votes[1] && !off.votes[2] && !off.votes[3] && !off.votes[4],
                   "V %.0f, hud %d: half 1 ran with hud_fix 0", V, always);
            /* outside the phone's box a pixel changes only within V of it across (a warped sample thrown out because
             * it lands in the box: the other one taken); the far world not at all */
            int beside = 0, far = 0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    if (x >= BOX_X0 && x < BOX_X1 && y >= BOX_Y0 && y < BOX_Y1)
                        continue;
                    if (!memcmp(&def.out[4 * (y * W + x)], &off.out[4 * (y * W + x)], 4))
                        continue;
                    if (x >= BOX_X0 - (int)V && x < BOX_X1 + (int)V && y >= BOX_Y0 && y < BOX_Y1)
                        beside++;
                    else
                        far++;
                }
            EXPECT(far == 0, "V %.0f, hud %d: %d pixels away from the phone's box changed by the boxes", V, always, far);
            /* the trade-off, ps5-mvfg's too (his hudBoth: the nearer frame): while the phone is up, the world inside its
             * box whose two samples both land in it comes from the nearer game frame, a box stepping at the game's rate */
            printf("  10-bit phone panel at %3.0f px a game frame, hud %d: mean error %.2f with hud_fix %d, %.2f with 0; "
                   "%d pixels beside the box changed; the world in the box %.2f / %.2f, far %.2f / %.2f\n",
                   V, always, e_def, NG_DEF_hud_fix, e_off, beside, world_err(def, V, BOX_X0, BOX_Y0, BOX_X1, BOX_Y1),
                   world_err(off, V, BOX_X0, BOX_Y0, BOX_X1, BOX_Y1), world_err(def, V, 200, 100, 600, 300),
                   world_err(off, V, 200, 100, 600, 300));
        }
        /* The travel cue on: the hold's rounds on means run, with 10-bit frames as with 8-bit ones. In this scene the
         * whole world is at one depth ("beside the car") and pans 120 px a game frame (480 at 4K): the rounds hold
         * pixels of it far from the panel, where its means are still by chance - ps5-mvfg's rounds, the 8-bit resolve
         * does the same to the same codes. The 10-bit resolve holds no more of the far world than the 8-bit one does
         * of this picture as 8-bit frames (the boxes off: the panel is not what is measured) */
        Frame A8, B8;
        scene_phone(A8, B8, V, 0.0f);
        Run ten, eight;
        ten.ten = true, ten.ui_flags = UI_HUD | UI_MARKS_ONLY | UI_HDR;
        ten.hud_fix = eight.hud_fix = 0, ten.sums = eight.sums = false;
        ten.drive = eight.drive = drive_word(2u, 45u);
        generate(A, B, ten);
        generate(A8, B8, eight);
        const double far10 = world_err(ten, V, 200, 100, 600, 300), far8 = world_err(eight, V, 200, 100, 600, 300);
        EXPECT(far10 <= 1.1 * far8 + 0.1, "V %.0f, travelling: the far world off by %.2f a channel in 10-bit frames, %.2f in 8-bit "
               "frames", V, far10, far8);
        printf("  the phone's scene travelling, %3.0f px a game frame: the far world off by %.2f in 10-bit frames, %.2f in 8-bit "
               "frames\n", V, far10, far8);
    }
}

/* ---- 11. the compass per pixel with 8-bit frames (ps5-mvfg's cmp8 and his rule 11; ui.glsl in_compass) ----
 * The compass bar at the top centre (1320..2520 x 30..170 of 4K: 330..630 x 7.5..42.5 here) over a world panning 40
 * shown px right and 10 down a game frame (160 and 40 at 4K). Its pixels, at fixed places: the centre disc (opaque,
 * the black ring and flat grey fill the HUD check's compass_in looks for), two opaque markers, the see-through line
 * (rows 64..78 of 4K: a dark veil, the world's alpha) and four see-through letters, two with the world's alpha ("their
 * alpha tells nothing", his captures) and two that raise it off the world's levels. Without the rule (the check not
 * seeing the compass: NG before the port) the letters with the world's alpha are warped with the world, torn at
 * their place and copied beside it, and the line's veil is carried into the rows above and below it. His rule is for a
 * 4K output alone (its taps are his pixels, not scaled: ng_hud.glsl hud_compass_px): on this test's 960 x 540 it does
 * not run, with the check seeing the compass or with hud 1: the picture is the one without it, as before the port
 * (the rule's own picture: test_compass4's 4K run below). Nothing with 10-bit frames either. */
static const float CMP_VX = 40.0f, CMP_VY = 10.0f;
enum { CMP_WORLD, CMP_LINE, CMP_LETTER, CMP_LETTER_MARKED, CMP_OPAQUE };
/* what of the bar is at shown pixel x, y (it does not move) */
static int cmp_kind(int x, int y)
{
    const float dx = (float)(x - 480), dy = (float)(y - 17), d = dx * dx + dy * dy;
    if (d <= 6.0f * 6.0f)
        return CMP_OPAQUE; /* the centre disc: its fill (to 4.2 px) and its black ring */
    if (y >= 26 && y < 32 && ((x >= 455 && x < 461) || (x >= 505 && x < 511)))
        return CMP_OPAQUE; /* the markers */
    for (int k = 0; k < 4; k++) { /* the letters: 8 x 10 outlines, strokes 2 px */
        const int x0 = 370 + 60 * k + (k >= 2 ? 50 : 0), y0 = 24;
        if (x >= x0 && x < x0 + 8 && y >= y0 && y < y0 + 10 && (x < x0 + 2 || x >= x0 + 6 || y < y0 + 2 || y >= y0 + 8))
            return (k & 1) ? CMP_LETTER_MARKED : CMP_LETTER;
    }
    if (y >= 16 && y < 20 && x >= 335 && x < 625)
        return CMP_LINE;
    return CMP_WORLD;
}
static float cmp_world(float u, float v, int c)
{
    return 110.0f + 50.0f * noise(u + 400.0f * (float)c, v);
}
/* the frame at time n (0 = A, 1 = B, 1/2 = the truth); alpha in the world's 0 except where the bar raises it */
static void scene_compass(Frame &F, float n)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            const float u = (float)x - CMP_VX * n, v = (float)y - CMP_VY * n;
            float c[3] = { cmp_world(u, v, 0), cmp_world(u, v, 1), cmp_world(u, v, 2) }, a = 0.0f;
            const int kind = cmp_kind(x, y);
            const float dx = (float)(x - 480), dy = (float)(y - 17);
            if (kind == CMP_OPAQUE) {
                const bool disc = dx * dx + dy * dy <= 36.0f, fill = dx * dx + dy * dy <= 4.2f * 4.2f;
                const float o[3] = { disc ? (fill ? 128.0f : 0.0f) : 20.0f, disc ? (fill ? 128.0f : 0.0f) : 20.0f,
                                     disc ? (fill ? 128.0f : 0.0f) : 250.0f };
                c[0] = o[0], c[1] = o[1], c[2] = o[2], a = 255.0f;
            } else if (kind == CMP_LETTER || kind == CMP_LETTER_MARKED) {
                for (int i = 0; i < 3; i++)
                    c[i] = 0.85f * 245.0f + 0.15f * c[i];
                a = kind == CMP_LETTER_MARKED ? 120.0f : 0.0f;
            } else if (kind == CMP_LINE) {
                for (int i = 0; i < 3; i++)
                    c[i] *= 0.35f;
            }
            F.rgba[y * W + x] = vec4(q8(c[0]), q8(c[1]), q8(c[2]), q8(a));
        }
    set_field(F, vec2(-CMP_VX / S, -CMP_VY / S), 80.0f);
}
struct CmpCount {
    int bar_off = 0;    /* the bar's own pixels more than 8 off the newer game frame's */
    int letter_off = 0; /* of them the letters' */
    int line_off = 0;   /* of them the line's */
    int copies = 0;     /* pixels off the bar that show a piece of it: a letter's white, the line's veil, a marker's blue */
    double world = 0;   /* the mean error of the world in the bar's box against the truth */
};
static CmpCount cmp_count(const Run &r, const Frame &B, const Frame &T)
{
    CmpCount n;
    int nw = 0;
    for (int y = 0; y < 70; y++)
        for (int x = 270; x < 690; x++) {
            const uint8_t *o = &r.out[4 * (y * W + x)];
            const int kind = cmp_kind(x, y);
            if (kind != CMP_WORLD) {
                const vec4 b = B.rgba[y * W + x];
                const float bc[3] = { b.x, b.y, b.z };
                int e = 0;
                for (int c = 0; c < 3; c++)
                    e = max(e, abs((int)o[c] - (int)(bc[c] * 255.0f + 0.5f)));
                n.bar_off += e > 8;
                n.letter_off += e > 8 && kind != CMP_LINE && kind != CMP_OPAQUE;
                n.line_off += e > 8 && kind == CMP_LINE;
                continue;
            }
            const int lo = min((int)o[0], min((int)o[1], (int)o[2]));
            n.copies += lo > 200 || max((int)o[0], max((int)o[1], (int)o[2])) < 80 || (o[2] > 220 && o[0] < 60);
            if (y >= 8 && y < 42 && x >= 330 && x < 630)
                n.world += px_error(r, T, x, y), nw++;
        }
    n.world /= nw;
    return n;
}
/* ... and at a 4K output, where the rule runs: the same bar at four times the size (3840 x 2160 shown from 1920 x 1080),
 * with the line on his rows 65..76, over a world of finer grain (the same noise per 4K pixel) panning CMP4_VX px right
 * and CMP4_VY down a game frame. The resolve runs on the frame's top left CMP4_PX x CMP4_PY alone (the bar, the places
 * its samples come from and the world around it; the passes before it on the whole frame): one 4K run with the HUD
 * check seeing the compass, one as without the rule. His outcomes: every pixel of the bar is the newer game frame's
 * (t = 1/2), no piece of it beside it, and the world in its box still moves (a few of its pixels whose samples both
 * came from the bar are the newer frame's, his cmpKeep). With his rule cut down (its colour threshold 24 raised, like_near
 * to its one place, the rule off) these fail */
static const int W4 = 3840, H4 = 2160, CMP4_PX = 2760, CMP4_PY = 300;
static const float CMP4_VX = 160.0f, CMP4_VY = 40.0f;
static int cmp4_kind(int x, int y)
{
    const float dx = (float)(x - 1920), dy = (float)(y - 68), d = dx * dx + dy * dy;
    if (d <= 24.0f * 24.0f)
        return CMP_OPAQUE; /* the centre disc: its fill (to 16.8 px) and its black ring */
    if (y >= 104 && y < 128 && ((x >= 1820 && x < 1844) || (x >= 2020 && x < 2044)))
        return CMP_OPAQUE; /* the markers */
    for (int k = 0; k < 4; k++) { /* the letters: 32 x 40 outlines, strokes 8 px */
        const int x0 = 1480 + 240 * k + (k >= 2 ? 200 : 0), y0 = 96;
        if (x >= x0 && x < x0 + 32 && y >= y0 && y < y0 + 40 && (x < x0 + 8 || x >= x0 + 24 || y < y0 + 8 || y >= y0 + 32))
            return (k & 1) ? CMP_LETTER_MARKED : CMP_LETTER;
    }
    if (y >= 65 && y < 77 && x >= 1340 && x < 2500)
        return CMP_LINE;
    return CMP_WORLD;
}
/* the shown pixel at time n (0 = A, 1 = B, 1/2 = the truth), its colour and alpha (0..255) */
static void cmp4_px(int x, int y, float n, float c[3], float *a)
{
    const float u = (float)x - CMP4_VX * n, v = (float)y - CMP4_VY * n;
    for (int i = 0; i < 3; i++)
        c[i] = cmp_world(u, v, i);
    *a = 0.0f;
    const int kind = cmp4_kind(x, y);
    const float dx = (float)(x - 1920), dy = (float)(y - 68), d = dx * dx + dy * dy;
    if (kind == CMP_OPAQUE) {
        const bool disc = d <= 24.0f * 24.0f, fill = d <= 16.8f * 16.8f;
        c[0] = c[1] = disc ? (fill ? 128.0f : 0.0f) : 20.0f;
        c[2] = disc ? (fill ? 128.0f : 0.0f) : 250.0f;
        *a = 255.0f;
    } else if (kind == CMP_LETTER || kind == CMP_LETTER_MARKED) {
        for (int i = 0; i < 3; i++)
            c[i] = 0.85f * 245.0f + 0.15f * c[i];
        *a = kind == CMP_LETTER_MARKED ? 120.0f : 0.0f;
    } else if (kind == CMP_LINE) {
        for (int i = 0; i < 3; i++)
            c[i] *= 0.35f;
    }
}
static void scene_compass4(Frame &F, float n)
{
    for (int y = 0; y < F.h; y++)
        for (int x = 0; x < F.w; x++) {
            float c[3], a;
            cmp4_px(x, y, n, c, &a);
            F.rgba[(size_t)y * (size_t)F.w + (size_t)x] = vec4(q8(c[0]), q8(c[1]), q8(c[2]), q8(a));
        }
    set_field(F, vec2(-CMP4_VX / S, -CMP4_VY / S), 80.0f);
}
struct Cmp4Count {
    int bar_off = 0, letter_off = 0, line_off = 0, copies = 0; /* as CmpCount's */
    int world_n = 0, world_held = 0; /* the world's pixels in the bar's box; of them the ones that did not move (the newer
                                      * frame's, where that is more than 8 off the truth) */
    double world = 0; /* their mean error against the truth */
};
static int off8(const uint8_t *o, const float c[3])
{
    int e = 0;
    for (int i = 0; i < 3; i++)
        e = max(e, abs((int)o[i] - (int)(clamp(c[i], 0.0f, 255.0f) + 0.5f)));
    return e;
}
static Cmp4Count cmp4_count(const Run &r, const Frame &B)
{
    Cmp4Count n;
    for (int y = 0; y < CMP4_PY - 20; y++)
        for (int x = 1080; x < CMP4_PX; x++) {
            const uint8_t *o = &r.out[4 * ((size_t)y * W4 + (size_t)x)];
            const vec4 b = B.rgba[(size_t)y * W4 + (size_t)x];
            const float bc[3] = { b.x * 255.0f, b.y * 255.0f, b.z * 255.0f };
            const int kind = cmp4_kind(x, y);
            if (kind != CMP_WORLD) {
                const int e = off8(o, bc);
                n.bar_off += e > 8;
                n.letter_off += e > 8 && kind != CMP_LINE && kind != CMP_OPAQUE;
                n.line_off += e > 8 && kind == CMP_LINE;
                continue;
            }
            const int lo = min((int)o[0], min((int)o[1], (int)o[2]));
            n.copies += lo > 200 || max((int)o[0], max((int)o[1], (int)o[2])) < 80 || (o[2] > 220 && o[0] < 60);
            if (y >= 30 && y < 170 && x >= 1320 && x < 2520) {
                float t[3], a;
                cmp4_px(x, y, 0.5f, t, &a);
                for (int i = 0; i < 3; i++)
                    t[i] = q8(t[i]) * 255.0f;
                const int e = off8(o, t);
                n.world += e, n.world_n++;
                n.world_held += e > 8 && off8(o, bc) <= 2;
            }
        }
    n.world /= n.world_n;
    return n;
}
static void test_compass4(void)
{
    Frame A(W4, H4), B(W4, H4);
    scene_compass4(A, 0.0f);
    scene_compass4(B, 1.0f);
    Run up, before;
    up.check = true;
    up.part = before.part = ivec2(CMP4_PX, CMP4_PY);
    generate(A, B, up);
    EXPECT((up.hud_word & HUD_COMPASS) != 0u && (up.hud_word >> HUD_SHIFT) == 2u,
           "4K: the HUD check did not see the scene's compass (word %08x)", up.hud_word);
    generate(A, B, before);
    const Cmp4Count cu = cmp4_count(up, B), cb = cmp4_count(before, B);
    EXPECT(cb.letter_off > 1000 && cb.line_off > 10000 && cb.copies > 500, "4K without the rule only %d letter and %d "
           "line pixels off, %d copies: the scene no longer shows the case", cb.letter_off, cb.line_off, cb.copies);
    EXPECT(cu.bar_off == 0, "4K: %d of the bar's pixels are not the newer game frame's (letters %d, line %d)", cu.bar_off,
           cu.letter_off, cu.line_off);
    EXPECT(cu.copies == 0, "4K: %d pixels beside the bar show a piece of it", cu.copies);
    EXPECT(cu.world <= 1.5 && cu.world_held * 100 <= cu.world_n * 6, "4K: the world in the bar's box no longer moves: "
           "mean error %.2f, %d of %d pixels the newer frame's", cu.world, cu.world_held, cu.world_n);
    printf("  compass at %.0f / %.0f px a game frame, 3840 x 2160 (the rule runs): bar pixels off the newer frame %d "
           "(letters %d, line %d), copies %d, world in the box %.2f (%d of %d not moving); without the rule %d (%d, %d), "
           "%d, %.2f (%d)\n", CMP4_VX, CMP4_VY, cu.bar_off, cu.letter_off, cu.line_off, cu.copies, cu.world,
           cu.world_held, cu.world_n, cb.bar_off, cb.letter_off, cb.line_off, cb.copies, cb.world, cb.world_held);
}
static void test_compass(void)
{
    Frame A, B, T;
    scene_compass(A, 0.0f);
    scene_compass(B, 1.0f);
    scene_compass(T, 0.5f);
    /* hud 0 without a UI layer (UI Masks Off), the HUD check run on the frames: it finds the compass */
    Run up, before;
    up.check = true;
    generate(A, B, up);
    EXPECT((up.hud_word & HUD_COMPASS) != 0u && (up.hud_word >> HUD_SHIFT) == 2u,
           "the HUD check did not see the scene's compass (word %08x)", up.hud_word);
    generate(A, B, before); /* no answer for this frame: the compass not up, the resolve as before the port */
    const CmpCount cu = cmp_count(up, B, T), cb = cmp_count(before, B, T);
    EXPECT(cb.letter_off > 50 && cb.line_off > 500 && cb.copies > 50, "without the rule only %d letter and %d line pixels "
           "off, %d copies: the scene no longer shows the case", cb.letter_off, cb.line_off, cb.copies);
    /* below a 4K output the rule does not run: the compass up, the picture as without it */
    int changed = 0;
    for (size_t i = 0; i < up.out.size(); i++)
        changed += up.out[i] != before.out[i];
    EXPECT(changed == 0, "below 4K: the compass rule changed %d bytes", changed);
    /* hud 1 (the HDR presets' setting, without HDR here): the same, without the check (the letters and the line
     * stay as torn as without the rule; with it every one of the bar's pixels was the newer frame's) */
    Run always;
    always.ui_flags = UI_HUD | UI_ALWAYS;
    generate(A, B, always);
    const CmpCount ca = cmp_count(always, B, T);
    EXPECT(ca.letter_off > 50 && ca.line_off > 500, "below 4K, hud 1: the compass rule ran (%d letter, %d line pixels "
           "off)", ca.letter_off, ca.line_off);
    /* hud 2 (no HUD rule) and the exact masks: no compass rule, as his (cmp8 needs his bit 0) */
    Run soft, soft_up;
    soft.ui_flags = soft_up.ui_flags = 0;
    soft_up.compass = true;
    generate(A, B, soft);
    generate(A, B, soft_up);
    EXPECT(soft.out == soft_up.out, "hud 2: the compass rule ran");
    /* 10-bit frames: the bar is one box there (his v0.8), the rule does not run (cmp8 needs 8-bit buffers) */
    Run ten, ten_up;
    ten.ten = ten_up.ten = true;
    ten.ui_flags = ten_up.ui_flags = UI_HUD | UI_MARKS_ONLY | UI_HDR;
    ten_up.compass = true;
    generate(A, B, ten);
    generate(A, B, ten_up);
    EXPECT((ten_up.hud_word & HUD_COMPASS) != 0u && ten.out == ten_up.out, "10-bit: the compass rule changed the picture");
    /* hud_fix 16 (a console trial, off by default: the runs above are without it): with 10-bit frames the bar held by
     * its box, ps5-mvfg's FSR3 rule for 10-bit frames in MOTION's resolve (ng_hud.glsl hud_compass_box). The bar's
     * pixels are the newer game frame's and no piece of it stands beside it; the price, his too, is the world in the
     * box, the newer frame's wherever both samples land in it. Not while the check does not see the compass, and
     * nothing more than 30 px from the box changes (the samples are 20 and 5 px from their pixel here) */
    EXPECT(motion_hud_flags(NG_DEF_hud_fix, 1, UI_HUD) == UI_BOXES && motion_hud_flags(16, 1, UI_HUD) == 4096u &&
           motion_hud_flags(20, 1, UI_HUD) == (UI_BOXES | 4096u) && motion_hud_flags(31, 0, UI_HUD) == (512u | 1024u) &&
           motion_hud_flags(16, 1, UI_HUD | UI_EXACT) == 0u && motion_hud_flags(16, 1, 0u) == 0u,
           "hud_fix 16's flag: 10-bit buffers, the HUD rules on, no exact masks");
    Run box, box_down;
    box.ten = box_down.ten = true, box.sums = box_down.sums = false;
    box.ui_flags = box_down.ui_flags = UI_HUD | UI_MARKS_ONLY | UI_HDR;
    box.hud_fix = box_down.hud_fix = NG_DEF_hud_fix | 16;
    box.compass = true;
    generate(A, B, box);
    generate(A, B, box_down);
    const CmpCount ct = cmp_count(ten_up, B, T), cx = cmp_count(box, B, T);
    EXPECT(ct.letter_off > 50 && ct.line_off > 500 && ct.copies > 50, "10-bit without hud_fix 16 only %d letter and %d line "
           "pixels off, %d copies: the scene no longer shows the case", ct.letter_off, ct.line_off, ct.copies);
    EXPECT(cx.bar_off == 0 && cx.copies == 0, "10-bit, hud_fix 16: %d of the bar's pixels are not the newer game frame's "
           "(letters %d, line %d), %d pixels beside it show a piece of it", cx.bar_off, cx.letter_off, cx.line_off, cx.copies);
    EXPECT(box_down.out == ten.out, "10-bit, hud_fix 16, the compass not seen: the picture changed");
    int cmp_far = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (x < 300 || x >= 660 || y >= 73)
                cmp_far += memcmp(&box.out[4 * (y * W + x)], &ten_up.out[4 * (y * W + x)], 4) != 0;
    EXPECT(cmp_far == 0, "10-bit, hud_fix 16: %d pixels away from the compass's box changed", cmp_far);
    printf("  compass, 10-bit, 960 x 540: bar pixels off the newer frame %d (letters %d, line %d), copies %d, world in the "
           "box %.2f; with hud_fix 16 %d (%d, %d), %d, %.2f\n", ct.bar_off, ct.letter_off, ct.line_off, ct.copies, ct.world,
           cx.bar_off, cx.letter_off, cx.line_off, cx.copies, cx.world);
    printf("  compass at %.0f / %.0f px a game frame, 960 x 540 (below 4K: no rule): bar pixels off the newer frame %d "
           "(letters %d, line %d), copies %d, world in the box %.2f; as without the rule %d (%d, %d), %d, %.2f\n", CMP_VX,
           CMP_VY, cu.bar_off, cu.letter_off, cu.line_off, cu.copies, cu.world, cb.bar_off, cb.letter_off, cb.line_off,
           cb.copies, cb.world);
    test_compass4();
}

/* ---- 12. the minimap's two sizes (NG's own, dev issue 6) ----
 * The game's Settings > UI > Minimap Size: Default, the panel ps5-mvfg's rules know, and Large, which keeps the bottom
 * left corner and is 1.38 times as large. Without the exact masks the part of a Large panel beyond the Default one was
 * under no minimap rule: its map, which turns under a full mark, was warped and held by the world's rules. The HUD
 * check now tells the sizes apart by the mark (ng_hud.glsl hud_large_seen) and the rules take the Large rectangle.
 * The scene, a quarter of 4K, driving forward at speed with the travel cue on: the road runs down the screen at 200 px
 * a game frame (800 of 4K; the console's captures were taken at 160 to 200 km/h); the panel carries the full mark and
 * its map scrolls from A to B; around it, as a test wants them, the blips on its rim (marked discs that stick out 26 px
 * of 4K and slide along it), the vehicle popup on top of the panel (marked, still), and an overexposed ground (the full
 * mark on the whole lower left quarter of the frame).
 * What the scene shows of the defect: by the Default rectangle most of a marked Large panel is still kept by the rules
 * by the mark (rules 1 and 8); the rest, where both samples come from the road beside it, is drawn by the shadow hold
 * or the warp. The console's debug view 19 showed the shadow hold on the whole part beyond the Default rectangle. */
static const float MAP_V = 200.0f;
/* a 3840 x 2160 position in the panel's rounded rectangle grown by `grow` (hold.glsl on_minimap, ng_hud.glsl's numbers) */
static bool map_in4(float x, float y, bool large, float grow)
{
    const float x0 = 94.0f, y0 = large ? 1669.0f : 1797.0f, x1 = large ? 868.0f : 638.0f, y1 = 2075.0f;
    const float dx = x < x0 ? x0 - x : x > x1 ? x - x1 : 0.0f, dy = y < y0 ? y0 - y : y > y1 ? y - y1 : 0.0f;
    return dx * dx + dy * dy <= (30.5f + grow) * (30.5f + grow);
}
static bool map_px(int x, int y, bool large, float grow) { return map_in4(4.0f * (float)x + 2.0f, 4.0f * (float)y + 2.0f, large, grow); }
/* the blips: discs of 30 px (4K) centred 4 px inside the panel's outer edge, at the top, the right and the left; they
 * slide 16 px along the rim from A to B. 0: none here, else which */
static int map_blip_in(int x, int y, bool large, int k, float radius)
{
    const float top = large ? 1638.5f : 1766.5f, right = large ? 898.5f : 668.5f, s = 16.0f * (float)k;
    const float at[3][2] = { { 300.0f + s, top + 4.0f }, { right - 4.0f, 1900.0f + s }, { 67.5f, 1960.0f - s } };
    const float x4 = 4.0f * (float)x + 2.0f, y4 = 4.0f * (float)y + 2.0f;
    for (int i = 0; i < 3; i++)
        if ((x4 - at[i][0]) * (x4 - at[i][0]) + (y4 - at[i][1]) * (y4 - at[i][1]) <= radius * radius)
            return i + 1;
    return 0;
}
static int map_blip(int x, int y, bool large, int k) { return map_blip_in(x, y, large, k, 30.0f); }
/* the vehicle popup (measured with the Large panel: x 64..668, y 1398..1624 of 4K, 14 px above the panel; with the
 * Default one 128 lower) */
static bool map_popup(int x, int y, bool large)
{
    const float top = large ? 1398.0f : 1526.0f, x4 = 4.0f * (float)x + 2.0f, y4 = 4.0f * (float)y + 2.0f;
    return x4 >= 64.0f && x4 < 668.0f && y4 >= top && y4 < top + 226.0f;
}
static float map_world(int x, float v, int c)
{
    return c == 0 ? 90 + 120 * noise((float)x, v) : c == 1 ? 90 + 120 * noise((float)x + 300, v) : 100;
}
/* the road of the console's 10-bit captures (2026-12-13, HDR, daylight, 50 km/h): PQ codes of 255 around 126..146 */
static float map_world_pale(int x, float v, int c)
{
    return c == 0 ? 126 + 20 * noise((float)x, v) : c == 1 ? 122 + 20 * noise((float)x + 300, v) : 118;
}
struct MapScene {
    bool large, blips, popup, bright;
    bool pale = false;  /* the 10-bit captures' codes: the pale road, and blips as the game's icons there (a dark outline,
                         * a fill within 11 to 36 codes of the road: cream 162 157 131, pink 157 134 144, white 166) */
    float v = MAP_V;    /* the road's move from A to B, shown pixels */
};
static void scene_map(Frame &A, Frame &B, const MapScene &sc)
{
    for (int k = 0; k < 2; k++) {
        Frame &f = k ? B : A;
        const float shift = k ? sc.v : 0.0f;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const float v = (float)y - shift;
                float r = map_world(x, v, 0), g = map_world(x, v, 1), b = map_world(x, v, 2);
                if (sc.pale)
                    r = map_world_pale(x, v, 0), g = map_world_pale(x, v, 1), b = map_world_pale(x, v, 2);
                float a = sc.bright && x < W / 2 && y >= H / 2 ? 255.0f : 0.0f;
                if (sc.popup && map_popup(x, y, sc.large)) { /* a dark plate with text */
                    r = g = b = (y % 9 < 6 && hash(x / 3, y / 9) > 0.45f && x % 3 != 2) ? 235.0f : 25.0f;
                    a = 255.0f;
                }
                if (map_px(x, y, sc.large, 0.0f)) { /* the map: grey shapes of 8 px, scrolled by 6 and 4 px in B */
                    r = g = b = 110.0f + 90.0f * noise((float)x * 2.0f + 12.0f * (float)k, (float)y * 2.0f - 8.0f * (float)k);
                    a = 255.0f;
                }
                const int blip = sc.blips ? map_blip(x, y, sc.large, k) : 0;
                if (blip)
                    r = 250.0f, g = blip == 2 ? 100.0f : 250.0f, b = blip == 2 ? 180.0f : 250.0f, a = 255.0f;
                if (blip && sc.pale) {
                    const bool edge = !map_blip_in(x, y, sc.large, k, 22.0f);
                    r = edge ? 40.0f : blip == 1 ? 162.0f : blip == 2 ? 157.0f : 166.0f;
                    g = edge ? 40.0f : blip == 1 ? 157.0f : blip == 2 ? 134.0f : 166.0f;
                    b = edge ? 40.0f : blip == 1 ? 131.0f : blip == 2 ? 144.0f : 166.0f;
                }
                f.rgba[y * W + x] = vec4(q8(r), q8(g), q8(b), q8(a));
            }
        set_field(f, vec2(0.0f, -sc.v / S), 8.0f);
    }
}
static bool same_px(const Run &r, const Frame &F, int x, int y)
{
    const uint8_t *o = &r.out[4 * (y * W + x)];
    const vec4 t = F.rgba[y * W + x];
    return o[0] == (uint8_t)(t.x * 255.0f + 0.5f) && o[1] == (uint8_t)(t.y * 255.0f + 0.5f) && o[2] == (uint8_t)(t.z * 255.0f + 0.5f);
}
struct MapCount {
    int panel = 0, panel_off = 0;   /* the panel's pixels; of them not the newer game frame's */
    int beyond = 0, beyond_off = 0; /* (a Large panel) those beyond the Default panel and its hold ring (40 px) */
    int blips = 0, blips_off = 0;   /* the blips' pixels outside the panel */
};
static MapCount map_count(const Run &r, const Frame &B, const MapScene &sc)
{
    MapCount n;
    for (int y = H / 2; y < H; y++)
        for (int x = 0; x < W / 2; x++) {
            const bool off = !same_px(r, B, x, y);
            if (map_px(x, y, sc.large, -1.0f)) {
                n.panel++, n.panel_off += off;
                if (sc.large && !map_px(x, y, false, 40.0f))
                    n.beyond++, n.beyond_off += off;
            } else if (sc.blips && map_blip(x, y, sc.large, 1) && !map_px(x, y, sc.large, 1.0f)) {
                n.blips++, n.blips_off += off;
            }
        }
    return n;
}
/* the mean error of the road right of the panel, above the exit band, against the road `n` game frames on from A
 * (1/2: the truth of the added frame; 1: the newer game frame, what a held road would show) */
static double map_world_err(const Run &r, float n)
{
    double e = 0;
    int px = 0;
    for (int y = 250; y < 430; y++)
        for (int x = 330; x < 620; x++, px++) {
            const uint8_t *o = &r.out[4 * (y * W + x)];
            for (int c = 0; c < 3; c++)
                e += dabs(o[c] - q8(map_world(x, (float)y - MAP_V * n, c)) * 255.0);
        }
    return e / (3.0 * px);
}
/* the Default panel's pictures, the 8-bit runs and the 10-bit ones apart. Together they were 30c4f823d32c8a39 on the
 * shaders before the Large rule and until 2026-12-13, when the 10-bit resolve got the shadow hold's rounds (hold.glsl):
 * the 10-bit pictures changed with that (these runs travel), the 8-bit resolve did not (its binary is the same) */
static uint64_t sum_map_default = 1469598103934665603ull, sum_map_default10 = 1469598103934665603ull;
/* (the 10-bit sum was 1886f7cd348a3ec7 until the rim's 10-bit rules of 2026-12-13, test 12b: the icons on the rim and the
 * road pixels whose samples read one are the newer game frame's now; the 8-bit sum is the one before. Both changed
 * again with hold_fix's default 9 of 2026-12-13, the half-way round only inside the screen: 67df4dc8afc3500b and
 * 3f700065e86834c9 before; and with hold_fix 8 on the round on means of 2026-12-14 (hold.glsl loneMeans; these runs
 * travel): 25372ab2a486830b and 797a6daeb31f748f before) */
static const uint64_t MAP_DEFAULT_SUM = 0x3727dcc4c77e1299ull, MAP_DEFAULT_SUM10 = 0xd961f5072aab938full;
static const int MAP_OFF_MIN = 300; /* (720 when the scene was written) */

static void test_minimap(void)
{
    const uint up_map = (2u << HUD_SHIFT) | HUD_MAP;
    Frame A, B;
    /* --- the Large panel, UI Masks Off (hud 0, no layer in use): seen by the mark, its whole rectangle held --- */
    const MapScene large = { true, false, false, false };
    scene_map(A, B, large);
    const uint driving = drive_word(2u, 45u);
    Run up, was;
    up.check = was.check = true, up.sums = was.sums = false, up.drive = was.drive = driving;
    was.hud_off = HUD_LARGE; /* the same frames with the answer as before the rule: the Default rectangle */
    generate(A, B, up);
    generate(A, B, was);
    EXPECT(up.hud_word == (up_map | HUD_LARGE), "the Large panel: the check's answer %08x, not minimap + Large", up.hud_word);
    const MapCount cu = map_count(up, B, large), cw = map_count(was, B, large);
    EXPECT(cu.panel > 8000 && cu.beyond > 2500, "the scene's Large panel: %d pixels, %d beyond the Default one", cu.panel, cu.beyond);
    EXPECT(cu.panel_off == 0, "the Large panel: %d of %d pixels not the newer game frame's", cu.panel_off, cu.panel);
    EXPECT(cw.beyond_off > MAP_OFF_MIN, "the Large panel by the Default rectangle: only %d of %d pixels beyond it off: the "
           "scene no longer shows dev issue 6", cw.beyond_off, cw.beyond);
    /* the road still moves right of the panel, and far from it nothing changed (the samples lie straight above and
     * below a pixel: none right of x 320 reaches the panel, its rings or the corner beside it) */
    int far = 0;
    for (int y = 0; y < H; y++)
        for (int x = 320; x < W; x++)
            far += memcmp(&up.out[4 * (y * W + x)], &was.out[4 * (y * W + x)], 4) != 0;
    EXPECT(map_world_err(up, 0.5f) * 2.0 < map_world_err(up, 1.0f) && far == 0, "the Large panel: the road beside it off the "
           "truth by %.2f (off the newer frame: %.2f), %d pixels far from it changed", map_world_err(up, 0.5f),
           map_world_err(up, 1.0f), far);
    /* hud 1 (always): the size is asked all the same */
    Run always;
    always.check = true, always.sums = false, always.drive = driving, always.ui_flags = UI_HUD | UI_ALWAYS;
    generate(A, B, always);
    const MapCount ca = map_count(always, B, large);
    EXPECT(always.hud_word == (up_map | HUD_COMPASS | HUD_LARGE) && ca.panel_off == 0,
           "the Large panel with hud 1: answer %08x, %d of %d pixels not the newer game frame's", always.hud_word, ca.panel_off, ca.panel);
    /* 10-bit frames carry no mark. With no UI layer in use (none found, UI Masks Off) nothing tells the sizes apart:
     * the check's answer is the Default panel, the picture the one from before the check ran with 10-bit buffers
     * (`ten`: the answer written by hand, as the test did then), and the part beyond the Default panel is off */
    Run ten, ten_none;
    ten.ten = ten_none.ten = true, ten.sums = ten_none.sums = false, ten.drive = ten_none.drive = driving;
    ten.ui_flags = ten_none.ui_flags = UI_HUD | UI_MARKS_ONLY | UI_HDR;
    ten_none.check = true;
    generate(A, B, ten);
    generate(A, B, ten_none);
    const MapCount ctn = map_count(ten_none, B, large);
    EXPECT(ten_none.hud_word == up_map && ten.out == ten_none.out, "10-bit, no layer in use: answer %08x, the picture %s",
           ten_none.hud_word, ten.out == ten_none.out ? "as before" : "changed");
    EXPECT(ctn.beyond_off > MAP_OFF_MIN, "10-bit, the Large panel by the Default rectangle: only %d of %d pixels beyond it "
           "off: the scene no longer shows the console's finding", ctn.beyond_off, ctn.beyond);
    /* With a layer in use the mask pass builds B's masks in every frame, also while the exact masks are not in use
     * (the self-check has not agreed, or the frame before has none): the check reads the size from B's mask at its
     * points, and the 10-bit rules by place take the Large rectangle. hud 0 and 1, with the masks of both frames
     * there or B's alone, with the element boxes (hud_fix 4, the default) and without */
    int ten_runs = 0;
    for (int v = 0; v < 4; v++) {
        Run tl;
        tl.ten = tl.check = true, tl.sums = false, tl.drive = driving, tl.map_mask = 2;
        tl.ui_flags = UI_HUD | UI_HDR | (v == 1 ? UI_ALWAYS : 0u) | (v == 2 ? UI_MASKS : 0u);
        tl.hud_fix = v == 3 ? 0 : NG_DEF_hud_fix;
        generate(A, B, tl);
        const MapCount c = map_count(tl, B, large);
        EXPECT(tl.hud_word == (up_map | HUD_LARGE | (v == 1 ? HUD_COMPASS : 0u)) && c.panel_off == 0 && c.beyond > 2500,
               "10-bit, the Large panel in B's mask (run %d): answer %08x, %d of %d panel pixels not the newer game frame's", v,
               tl.hud_word, c.panel_off, c.panel);
        int far = 0;
        for (int y = 0; y < H; y++)
            for (int x = 320; x < W; x++)
                far += memcmp(&tl.out[4 * (y * W + x)], &ten_none.out[4 * (y * W + x)], 4) != 0;
        EXPECT(far == 0 && map_world_err(tl, 0.5f) * 2.0 < map_world_err(tl, 1.0f), "10-bit, the Large panel (run %d): %d "
               "pixels far from it changed, the road beside it %.2f off the truth", v, far, map_world_err(tl, 0.5f));
        ten_runs++;
    }
    /* a Large panel on screen, but B's mask has UI over the whole corner (a full-screen UI, a layer that is not the
     * game's UI): the guard points say no, the Default place stays and the picture is the one without a layer */
    Run ten_guard;
    ten_guard.ten = ten_guard.check = true, ten_guard.sums = false, ten_guard.drive = driving, ten_guard.map_mask = 3;
    ten_guard.ui_flags = UI_HUD | UI_HDR;
    generate(A, B, ten_guard);
    EXPECT(ten_guard.hud_word == up_map && ten_guard.out == ten_none.out, "10-bit, UI over the whole corner in B's mask: "
           "answer %08x, the picture %s", ten_guard.hud_word, ten_guard.out == ten_none.out ? "as without a layer" : "changed");
    printf("  minimap, Large, 10-bit: by the Default rectangle (no layer in use) %d of %d pixels beyond it off; by B's mask "
           "the whole panel the newer frame's in %d runs\n", ctn.beyond_off, ctn.beyond, ten_runs);
    /* with its blips and the popup on top of it (128 higher than with the Default panel): Large, the blips whole */
    const MapScene dressed = { true, true, true, false };
    scene_map(A, B, dressed);
    Run dr, dr_was;
    dr.check = dr_was.check = true, dr.sums = dr_was.sums = false, dr.drive = dr_was.drive = driving;
    dr_was.hud_off = HUD_LARGE;
    generate(A, B, dr);
    generate(A, B, dr_was);
    const MapCount cd = map_count(dr, B, dressed), cdw = map_count(dr_was, B, dressed);
    EXPECT(dr.hud_word == (up_map | HUD_LARGE) && cd.panel_off == 0 && cd.blips > 200 && cd.blips_off == 0,
           "the Large panel with blips and popup: answer %08x, panel %d of %d off, blips %d of %d off", dr.hud_word, cd.panel_off,
           cd.panel, cd.blips_off, cd.blips);
    /* 10-bit, the element boxes (hud_fix 4, the default) with the Large panel in B's mask: the popup's box is the one
     * on top of that panel (ng_hud.glsl hud_box), for half 1's votes and for the resolve. The popup votes and every
     * pixel of it is the newer game frame's. By the Default place (the answer's Large bit taken out before the
     * resolve, which then reads the box as before) the box covers the popup's lower rows alone and the rest takes the
     * road's motion. The travel cue off, as in the phone's test: the boxes' own work */
    Run pl, pl_was;
    pl.ten = pl_was.ten = pl.check = pl_was.check = true, pl.sums = pl_was.sums = false;
    pl.drive = pl_was.drive = drive_word(2u, 0u), pl.map_mask = pl_was.map_mask = 2;
    pl.ui_flags = pl_was.ui_flags = UI_HUD | UI_HDR;
    pl_was.hud_off = HUD_LARGE;
    generate(A, B, pl);
    generate(A, B, pl_was);
    int popup = 0, popup_off = 0, popup_was = 0;
    for (int y = H / 2; y < H; y++)
        for (int x = 0; x < W / 2; x++)
            if (map_popup(x, y, true))
                popup++, popup_off += !same_px(pl, B, x, y), popup_was += !same_px(pl_was, B, x, y);
    EXPECT(pl.hud_word == (up_map | HUD_LARGE) && pl.votes[2] != 0u, "10-bit, the popup on the Large panel: answer %08x, "
           "votes %08x", pl.hud_word, pl.votes[2]);
    EXPECT(popup > 5000 && popup_off == 0, "10-bit, the popup on the Large panel: %d of %d pixels not the newer game frame's",
           popup_off, popup);
    EXPECT(4 * popup_was > popup, "10-bit, the popup by the Default box: only %d of %d pixels off: the scene does not show "
           "the case", popup_was, popup);
    printf("  minimap, Large, 10-bit: the popup on top of it, %d px: %d off the newer frame by its box there, %d by the "
           "Default box\n", popup, popup_off, popup_was);
    /* an overexposed ground around a Large panel carries the mark at the guard points too: the answer is Default, the
     * picture as before the rule (ng_hud.glsl hud_guard_x) */
    const MapScene large_bright = { true, true, true, true };
    scene_map(A, B, large_bright);
    Run lb;
    lb.check = true, lb.sums = false, lb.drive = driving;
    generate(A, B, lb);
    EXPECT(lb.hud_word == up_map, "a Large panel on overexposed ground: answer %08x, not the Default one", lb.hud_word);
    printf("  minimap, Large: panel %d px (%d beyond Default's hold ring): off the newer frame %d with the rule, %d of the "
           "part beyond without; with blips and popup %d and %d of %d blip px (without: %d, %d); the road beside it %.2f "
           "off the truth, %.2f off the newer frame\n",
           cu.panel, cu.beyond, cu.panel_off, cw.beyond_off, cd.panel_off, cd.blips_off, cd.blips, cdw.panel_off, cdw.blips_off,
           map_world_err(up, 0.5f), map_world_err(up, 1.0f));

    /* --- the Default panel never reads as Large: plain, with blips on its rim, with the popup above it, on overexposed
     * ground, with all of them; hud 0 without a layer, hud 1, 10-bit. Its pictures are the ones from before the rule:
     * their sum is that of this test run on the shaders before it (the reference tree) --- */
    int scenes = 0;
    for (int v = 0; v < 5; v++) {
        const MapScene sc = { false, v == 1 || v == 4, v == 2 || v == 4, v == 3 || v == 4 };
        scene_map(A, B, sc);
        for (int mode = 0; mode < (v == 0 || v == 4 ? 3 : 1); mode++, scenes++) {
            Run r;
            r.check = mode != 2, r.sums = false, r.ten = mode == 2, r.drive = driving;
            r.ui_flags = mode == 0 ? UI_HUD | UI_MARKS_ONLY : mode == 1 ? UI_HUD | UI_ALWAYS : UI_HUD | UI_MARKS_ONLY | UI_HDR;
            generate(A, B, r);
            sum_add(r.ten ? &sum_map_default10 : &sum_map_default, r.out.data(), r.out.size());
            EXPECT((r.hud_word & HUD_LARGE) == 0u && (r.hud_word & HUD_MAP) != 0u && r.hud_word >> HUD_SHIFT == 2u,
                   "the Default panel (blips %d, popup %d, bright %d, mode %d): answer %08x", sc.blips, sc.popup, sc.bright, mode,
                   r.hud_word);
            const MapCount c = map_count(r, B, sc);
            EXPECT(c.panel > 5000 && c.panel_off == 0, "the Default panel (scene %d, mode %d): %d of %d pixels not the newer "
                   "game frame's", v, mode, c.panel_off, c.panel);
        }
    }
    /* 10-bit with a layer in use: the Default panel in B's mask is the Default panel, and its picture the one of the
     * 10-bit run above (v 0, mode 2, the answer written by hand; the frames are still the last scene's, v 4) */
    for (int v = 0; v < 5; v += 4) {
        const MapScene sc = { false, v == 4, v == 4, v == 4 };
        scene_map(A, B, sc);
        Run by_hand, by_mask;
        by_hand.ten = by_mask.ten = true, by_hand.sums = by_mask.sums = false, by_hand.drive = by_mask.drive = driving;
        by_hand.ui_flags = by_mask.ui_flags = UI_HUD | UI_HDR;
        by_mask.check = true, by_mask.map_mask = 1;
        generate(A, B, by_hand);
        generate(A, B, by_mask);
        EXPECT(by_mask.hud_word == up_map && by_mask.out == by_hand.out, "10-bit, the Default panel in B's mask (scene %d): "
               "answer %08x, the picture %s", v, by_mask.hud_word, by_mask.out == by_hand.out ? "as before" : "changed");
    }
    printf("  minimap, Default: %d runs, none Large; sums %016llx (8-bit), %016llx (10-bit)\n", scenes,
           (unsigned long long)sum_map_default, (unsigned long long)sum_map_default10);
    EXPECT(sum_map_default == MAP_DEFAULT_SUM && sum_map_default10 == MAP_DEFAULT_SUM10,
           "minimap, Default: sums %016llx, %016llx, not the ones before the Large rule", (unsigned long long)sum_map_default,
           (unsigned long long)sum_map_default10);

    /* --- the corner the vehicle rules skip (nearhud, test 4's poles): 230 px of 4K wider with the Large panel. A pole
     * at render column 120 (x 960..967 of 4K: right of 850, left of 1080), no exact masks --- */
    scene_band(A, B);
    for (int y = 0; y < RH; y++)
        A.depth[y * RW + 120] = vec4(0.05f / 4.0f, 0, 0, 0);
    Run corner, corner_large;
    corner.view = corner_large.view = 1, corner.sums = corner_large.sums = false;
    corner.ui_flags = corner_large.ui_flags = UI_HUD | UI_MASKS;
    corner_large.hud_on = HUD_LARGE;
    generate(A, B, corner);
    generate(A, B, corner_large);
    int n = 0, kept = 0, blended = 0;
    for (int y = 485; y < 535; y++)
        for (int x : { 238, 239, 242, 243 })
            n++, kept += kept_at(corner, x, y), blended += blended_at(corner_large, x, y);
    EXPECT(kept == n && blended == n, "beside the Large panel: the band kept on %d of %d pixels with the Default corner, blended "
           "on %d with the Large one", kept, n, blended);
    printf("  minimap, Large: the corner beside it: %d of %d band pixels kept by the Default corner, %d blended by the Large one\n",
           kept, n, blended);
}

/* ---- 12b. the icons on the minimap's rim with 10-bit buffers, in frames without the exact masks ----
 * Console captures of 2026-12-13 (HDR, MOTION, the Large panel, driving 50 km/h; debug views 4 and 19): in the frames
 * right after a capture's read-out the icons on the panel's rim were double and the panel beyond the Default rectangle
 * shifted. Those frames have no exact masks (the layer is dropped over the gap and named anew some frames later), so
 * the 10-bit rules by place run (hdr.glsl), and three things were wrong with them:
 *   - the Large panel's hold started anew after the gap, and a frame without B's masks cannot vote: the Default
 *     rectangle, the rest of the Large panel and its rim under the world's rules (ng_hud.glsl hud_large_hold);
 *   - with the size known, an icon's fill is within 40 codes of a road in daylight on PQ's curve (the captures: road
 *     135..165, fills 131..166 of 255), so the strip rule's 40 did not hold it and the road was warped through it;
 *   - a warped sample that read an icon was drawn where it landed outside the 34 px strip: a second icon in the scene.
 * With 8-bit buffers the game's mark does all of it (resolve.comp mapHold, mapRej): the same scene there has none.
 * The scene: test 12's at 32 px a game frame (128 of 4K), with the captures' codes (MapScene.pale): the icon at the top
 * has its copy 64 px of 4K above it (beyond the strip), the ones at the sides theirs along the rim (inside it).
 * On the shaders before (measured 2026-12-13): the Large panel 66 of 204 icon pixels not the newer game frame's and 80
 * road pixels with a piece of an icon; the Default panel 48 of 210 and 74; after the gap 129 of 204, 3169 and 10013
 * panel pixels. */
struct RimCount {
    int blips = 0, blips_off = 0; /* the icons' pixels outside the panel in the newer game frame; of them not that frame's */
    int copies = 0;               /* road pixels around the panel that are neither the added frame's truth nor the newer
                                   * game frame's pixel: a piece of an icon or of the panel carried there */
    int panel_off = 0;            /* the panel's pixels that are not the newer game frame's */
};
static RimCount rim_count(const Run &r, const Frame &B, const MapScene &sc)
{
    RimCount n;
    for (int y = H / 2 - 40; y < H - 20; y++) /* (not the bottom rows: the exit band, test 4) */
        for (int x = 0; x < W / 2; x++) {
            const uint8_t *o = &r.out[4 * (y * W + x)];
            const bool same = same_px(r, B, x, y);
            if (map_px(x, y, sc.large, 1.0f)) {
                n.panel_off += map_px(x, y, sc.large, -1.0f) && !same;
                continue;
            }
            if (sc.blips && map_blip(x, y, sc.large, 1)) {
                n.blips++, n.blips_off += !same;
                continue;
            }
            /* the road moves whole pixels: its warped samples are the truth to the code */
            bool truth = true;
            for (int c = 0; c < 3; c++)
                truth = truth && dabs(o[c] - q8(map_world_pale(x, (float)y - sc.v * 0.5f, c)) * 255.0) <= 3.0;
            n.copies += !same && !truth;
        }
    return n;
}
static void test_rim(void)
{
    Frame A, B;
    const uint driving = drive_word(2u, 45u);
    RimCount got[2];
    /* the size known (B's mask has the panel, the self-check has not agreed): the Large panel, then the Default one */
    for (int v = 0; v < 2; v++) {
        MapScene sc = { v == 0, true, false, false };
        sc.pale = true, sc.v = 32.0f;
        scene_map(A, B, sc);
        Run r;
        r.ten = r.check = true, r.sums = false, r.drive = driving, r.map_mask = v == 0 ? 2 : 1, r.ui_flags = UI_HUD | UI_HDR;
        generate(A, B, r);
        const RimCount n = got[v] = rim_count(r, B, sc);
        EXPECT(r.hud_word == ((2u << HUD_SHIFT) | HUD_MAP | (v == 0 ? HUD_LARGE : 0u)) && n.blips > 200 && n.blips_off == 0 &&
               n.copies == 0 && n.panel_off == 0, "10-bit, the rim of the %s panel: answer %08x, %d of %d icon pixels not the "
               "newer game frame's, %d road pixels with a piece of an icon, %d panel pixels off", v == 0 ? "Large" : "Default",
               r.hud_word, n.blips_off, n.blips, n.copies, n.panel_off);
    }
    MapScene sc = { true, true, false, false };
    sc.pale = true, sc.v = 32.0f;
    scene_map(A, B, sc);
    /* the road beside the panel is still the added frame's own: of the pixels out to 110 px whose sample lands on the
     * panel (thrown out as the panel's: the other one is the world) none is the newer game frame's instead */
    {
        Run r;
        r.ten = r.check = true, r.sums = false, r.drive = driving, r.map_mask = 2, r.ui_flags = UI_HUD | UI_HDR;
        generate(A, B, r);
        int strip = 0, held = 0;
        for (int y = H / 2 - 40; y < 409 - 9; y++) /* above the panel (its outer edge: y 409.6), beyond the 34 px strip */
            for (int x = 80; x < 220; x++) {
                if (y < 409 - 16 || map_blip(x, y + 16, true, 1) || map_blip(x, y - 16, true, 0) || map_blip(x, y, true, 1))
                    continue;
                bool truth = true;
                for (int c = 0; c < 3; c++)
                    truth = truth && dabs(r.out[4 * (y * W + x) + c] - q8(map_world_pale(x, (float)y - 16.0f, c)) * 255.0) <= 3.0;
                strip++, held += !truth;
            }
        EXPECT(strip > 500 && held == 0, "10-bit, the road above the Large panel: %d of %d pixels whose sample lands on the "
               "panel not the added frame's road", held, strip);
    }
    /* the same scene with 8-bit buffers: the mark holds the rim (no change there) */
    Run eight;
    eight.check = true, eight.sums = false, eight.drive = driving;
    generate(A, B, eight);
    const RimCount n8 = rim_count(eight, B, sc);
    EXPECT(n8.blips_off == 0 && n8.copies == 0 && n8.panel_off == 0, "8-bit, the rim of the Large panel: %d icon pixels off, %d "
           "copies, %d panel pixels off", n8.blips_off, n8.copies, n8.panel_off);
    /* after a time the check did not run in (its last answer 20 game frames old: Large, the hold at 40), in a frame
     * that cannot vote (no layer in use yet): the Large panel still. `lost`: the same frame with the answer as it was
     * before (the hold started anew: Default), which shows the captures' defect */
    Run gap, lost, next;
    gap.ten = lost.ten = next.ten = gap.check = lost.check = next.check = true, gap.sums = lost.sums = next.sums = false;
    gap.drive = lost.drive = next.drive = driving;
    gap.ui_flags = lost.ui_flags = next.ui_flags = UI_HUD | UI_MARKS_ONLY | UI_HDR;
    gap.hud_before = lost.hud_before = (((2u - 20u) & 0x07ffffffu) << HUD_SHIFT) | HUD_MAP | HUD_LARGE;
    next.hud_before = (1u << HUD_SHIFT) | HUD_MAP | HUD_LARGE; /* the check ran in the game frame before: counted down */
    gap.large_left = lost.large_left = next.large_left = 40u;
    lost.hud_off = HUD_LARGE;
    generate(A, B, gap);
    generate(A, B, lost);
    generate(A, B, next);
    const RimCount ng = rim_count(gap, B, sc), nl = rim_count(lost, B, sc);
    EXPECT(gap.hud_word == ((2u << HUD_SHIFT) | HUD_MAP | HUD_LARGE) && ng.blips_off == 0 && ng.copies == 0 && ng.panel_off == 0,
           "10-bit, the Large panel after a gap: answer %08x, %d icon pixels off, %d copies, %d panel pixels off", gap.hud_word,
           ng.blips_off, ng.copies, ng.panel_off);
    EXPECT(next.hud_word == gap.hud_word && next.out == gap.out, "10-bit, the Large panel a frame after a vote: answer %08x",
           next.hud_word);
    EXPECT(nl.blips_off > 100 && nl.copies > 1000 && nl.panel_off > 5000, "10-bit, the Large panel by the Default rectangle: "
           "%d icon pixels off, %d copies, %d panel pixels off: the scene no longer shows the captures' defect", nl.blips_off,
           nl.copies, nl.panel_off);
    printf("  minimap's rim, 10-bit: icon pixels off / road pixels with a piece of one: Large %d of %d / %d, Default %d of %d / "
           "%d (before: 66 of 204 / 80, 48 of 210 / 74); 8-bit %d / %d; after a gap %d / %d, %d panel pixels off (by the "
           "Default rectangle: %d / %d, %d)\n", got[0].blips_off, got[0].blips, got[0].copies, got[1].blips_off, got[1].blips,
           got[1].copies, n8.blips_off, n8.copies, ng.blips_off, ng.copies, ng.panel_off, nl.blips_off, nl.copies, nl.panel_off);
}

/* UI motion's box for the minimap (uimotion.comp fixed_hud) with the Large panel: UI that fits the world's motion in
 * the part only the Large box covers (x < 950, y > 1560 of the layer) is held while the check sees the Large panel,
 * and moves as before without; right of it it moves either way */
static void test_ui_motion_large(void)
{
    const uint maskB = 0u, maskA = 2u * UMN;
    const UiScene sc = { vec2(32.0f, 0.0f), false };
    uint state[3][2]; /* 2: the Large panel with 10-bit buffers (the answer is the same check's there) */
    for (int v = 0; v < 3; v++) {
        const int large = v != 0;
        std::vector<uint32_t> buf(UTL_OFF + 3u * UTN * UTL_K), uist(ST_WORDS), snap((uint)(URW * URH) * 2u);
        Env env = {};
        env.NgSnap = snap.data(), env.NgUiBuf = buf.data(), env.NgUiState = uist.data();
        NgUi ui = {};
        ui.flags = UI_MASKS | (v == 2 ? UI_HDR : 0u), ui.maskB = maskB, ui.maskA = maskA;
        ui.ntimes = 2, ui.t0 = 1.0f / 3.0f, ui.t1 = 2.0f / 3.0f;
        ui.render_size = ivec2(URW, URH), ui.display_size = ivec2(UW, UH), ui.to_render = (float)URW / (float)UW;
        ui.frame = 10u;
        env.NgUi = &ui, env.NgUi_size = sizeof ui;
        for (int n = 0; n < 2; n++) {
            const uint base = n ? maskB : maskA;
            umask_text(buf, base, 800 + 32 * n, 1640, 64, 40, 6);  /* in the Large box alone */
            umask_text(buf, base, 1100 + 32 * n, 1640, 64, 40, 6); /* right of it */
        }
        usnap_frame(snap, sc);
        uist[ST_HUD] = (ui.frame << HUD_SHIFT) | HUD_MAP | (large ? HUD_LARGE : 0u);
        pass_uimo0::run(env, (int)UTX, (int)UTY);
        pass_uimo1::run(env, (int)UTX, (int)UTY);
        state[v][0] = ustate(buf, 848, 1656), state[v][1] = ustate(buf, 1148, 1656);
    }
    EXPECT(state[0][0] == US_MOVING && state[0][1] == US_MOVING, "the Default panel: tiles %u %u, both moving wanted", state[0][0],
           state[0][1]);
    EXPECT(state[1][0] == US_STILL && state[1][1] == US_MOVING, "the Large panel: tiles %u %u, the first held wanted", state[1][0],
           state[1][1]);
    EXPECT(state[2][0] == US_STILL && state[2][1] == US_MOVING, "the Large panel, 10-bit: tiles %u %u, the first held wanted",
           state[2][0], state[2][1]);
    printf("  ui motion beside the minimap: Default %u / %u, Large %u / %u (1 held, 2 moving)\n", state[0][0], state[0][1],
           state[1][0], state[1][1]);
}

int main(int argc, char **argv)
{
    const char *only = argc > 1 ? argv[1] : nullptr;
    struct { const char *name; void (*fn)(void); } tests[] = {
        { "pan", test_plain_pan }, { "same_place", test_same_place }, { "hold_edge", test_hold_edge }, { "hold_dark", test_hold_dark },
        { "nearhud", test_nearhud }, { "sky", test_sky }, { "still_ui", test_still_ui }, { "travel", test_travel },
        { "ui_motion", test_ui_motion }, { "ring", test_ring }, { "phone", test_phone }, { "hold10", test_hold10 }, { "lone_means", test_lone_means }, { "contact", test_contact },
        { "compass", test_compass }, { "minimap", test_minimap }, { "rim", test_rim }, { "ui_motion_large", test_ui_motion_large },
    };
    for (auto &t : tests)
        if (!only || !strcmp(only, t.name))
            t.fn();
    /* issue #7's scene, by name only: the concrete road, the asphalt and the coarse one, in 8-bit frames or in both */
    const char *const roads[6] = { "specks", "specks10", "asphalt", "asphalt10", "coarse", "coarse10" };
    if (argc > 2 && sscanf(argv[2], "%d", &specks_more) == 1 && specks_more)
        printf("  hold_fix: %d added to 0 and to 8\n", specks_more);
    for (int k = 0; k < 6; k++)
        if (only && !strcmp(only, roads[k])) {
            if (k & 1)
                test_specks10(k / 2 == 1, k / 2 == 2);
            else
                test_specks(false, k / 2 == 1, k / 2 == 2);
        }
    /* the contact shadow's scene over its three added frames, by name only */
    if (only && (!strcmp(only, "bumper") || !strcmp(only, "bumper10")))
        test_bumper(only[6] != 0, false);
    /* the plain road's held pixels by the hold's rounds, by name only */
    {
        const char *const held[6] = { "roadheld", "roadheld10", "asphaltheld", "asphaltheld10", "coarseheld", "coarseheld10" };
        for (int k = 0; k < 6; k++)
            if (only && !strcmp(only, held[k]))
                test_road_held(k & 1, k / 2);
    }
    /* the contact shadow's steep profile over its three added frames, by name only (a third word: the car's lower
     * part's level) */
    if (only && (!strcmp(only, "steep") || !strcmp(only, "steep10"))) {
        if (argc > 3)
            sscanf(argv[3], "%d", &steep_rear);
        test_steep(only[5] != 0, false);
    }
    /* ... and the road at night with hold_fix 16, by name only */
    if (only && (!strcmp(only, "night") || !strcmp(only, "night10")))
        test_night(only[5] != 0, false);
    printf("  sums of %d runs: field %016llx, picture %016llx; the %d with 8-bit frames: picture %016llx\n", sum_runs,
           (unsigned long long)sum_field, (unsigned long long)sum_picture, sum_runs8, (unsigned long long)sum_picture8);
    if (fails)
        printf("FAILED motion_test: %d\n", fails);
    else
        printf("ok motion_test: the MOTION shaders on the PC (a pan, same_place, hold_fix 1 and 2, nearhud, the travel cue, UI motion, "
               "pan_fix 64's ring, the phone's box with 10-bit frames, hold_fix 8 on the means, hold_fix 16's contact shadow, the compass per pixel, the minimap's two sizes, its rim with 10-bit frames; a sky and a still place "
               "for the sums)\n");
    return fails != 0;
}
