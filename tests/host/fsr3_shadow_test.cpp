/* fsr3_shadow_test.cpp - FSR3's resolve (shaders/fsr3/fi_resolve.comp) on the PC on issue #7's scene: the chase
 * camera's car and its shadow over road with texture (tests/host/chase_scene.hpp, the scene of motion_test's
 * "specks"), and the resolve's debug view 19 (NG's own, bit 15) as the way to see which rule made each pixel.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What runs as written: fi_resolve.comp, turned into C++ by tools/glsl2cpp.py, twice: as the release build compiles
 * it and as the debug build does (NG_DEBUG_BUILD: the view's code is in it).
 * What is the test's own model, not the shaders: the passes before the resolve. fi_mv_prep.comp's image of the
 * vectors (2 x 2 taps a 1280 x 720 texel, the nearest tap's vector, the nearest and the farthest nearness), the
 * scatter to the added frame's time (fi_mv_scatter_keys / _write: 2 x 2 texels, the nearest wins), the pyramid down
 * (fi_mv_down4: the farthest valid child) and up (up.comp: a hole takes the farthest valid cell of its parent's
 * 3 x 3) are written again here in C++, each value rounded to the 16-bit float the console's images hold. Where the
 * shaders leave the order open (two scattered texels with the same key) the model takes the later one in rows.
 * The optical flow's field is zero: the resolve reads it only farther than 10 m, the scene's car and shadow are
 * nearer. No HUD is up, no UI masks.
 *
 * Checked on every run of make (the first scene, one added frame):
 *   - the debug build's resolve without the view's bit draws the release build's picture, byte for byte;
 *   - view 19 is that picture with each classed pixel mixed 0.3 with its class colour, and nothing else.
 * Measured and printed, with no verdict (the rules are ps5-mvfg's; whether a count is a defect the owner decides
 * after a look on the console), by the name "scene" alone, about half a minute:
 *   - on the shadow, in the band around it, on the road below it and on plain road beside it: the share of each
 *     class, how often the class changes from a pixel to the next in its row, and the pixels at the wrong level (a
 *     shadow pixel not dark, a road pixel dark: the shadow lost, a copy of it);
 *   - specks as motion_test counts them: on the road below the shadow, pixels more than 50 darker than the true added
 *     frame's road and darker than 100, and the class of each;
 *   - the same road without car and shadow: the share of each class.
 * Scenes: the render at 2560 x 1440 and at 1920 x 1080 (a base PS5); one added frame (t = 1/2) and two (t = 1/3 and
 * 2/3) of a game at 4/3 the rate (3/4 of the road a frame); the car 2.0 m wide and 2.2 m wide (in_car()'s limit lies
 * between: see the first printed line).
 * Not in the scene: the console's road contrast and shadow noise, real vectors at the car's edges, optical flow, a
 * shadow that moves on the screen, a thin shadow.
 * 10-bit frames (HDR output; `ten`): the same scene with each pixel's light as a PQ code (chase_scene.hpp chase_pq) and
 * core/fsr3.c's F_10BIT, by the name "scene10", the levels counted taken back to sRGB's. The resolve is ps5-mvfg's there:
 * its shadow hold tests the PQ codes as they are with the 8-bit numbers, his other tests have his own 10-bit numbers.
 * "coarse", "coarse10": the same on the road with the texture contrast of the owner's HDR capture (chase_scene.hpp
 * chase_coarse).
 * Usage: fsr3_shadow_test <shaders/fsr3/fi_resolve.comp> <core/fsr3.c> [scene | scene10 | coarse | coarse10]
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "glsl.hpp"
#include "chase_scene.hpp"

using namespace glsl;

namespace glsl {
namespace pass_resolve { void run(Env &env, int w, int h); }
namespace pass_resolve_dbg { void run(Env &env, int w, int h); }
}

static int fails;
#define EXPECT(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL fsr3_shadow_test:%d: %s: ", __LINE__, #cond); \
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
/* core/fsr3.c's flags of an active frame with the settings' defaults (FLAGS_ON | F_ACTIVE | F_B_PREPPED); the view's
 * bit and his exact ids (test_shared checks the lines these come from) */
static const uint FLAGS = 4u | 32u | 262144u | 2097152u | 134217728u | 268435456u | 536870912u | 512u | 1048576u;
static const uint F_NG_VIEW = 32768u, F_IDS = 524288u;
/* the setting hold_fix's bit 8, on by default (NG's own) */
static const uint F_HOLD_LONE = 2147483648u;
/* core/fsr3.c's F_10BIT: the frames are 10-bit */
static const uint F_10BIT = 128u;
static bool ten;         /* the scene in 10-bit frames */
static float level[256]; /* a byte of the added frame as sRGB's code: a 10-bit frame's is a PQ code */
static void set_ten(bool on)
{
    ten = on;
    for (int v = 0; v < 256; v++)
        level[v] = on ? (float)chase_sdr(v) : (float)v;
}

static const int OW = 3840, OH = 2160, MW = 1280, MH = 720;
/* the part of the frame the resolve runs on: the car, its shadow, the road below it down to the screen's edge */
static const int PX0 = 1200, PY0 = 1100, PX1 = 2900, PY1 = 2160;
/* motion_test's counted road below the shadow */
static const int SX0 = 1300, SY0 = 1790, SX1 = 2800, SY1 = 2160;
static const uint seq = 100;
enum { CLASSES = 14, AS_IS = 13 }; /* the view's classes; AS_IS: a path that ends early (the car: a still pixel) */
static const char *const CLASS_NAME[CLASSES] = { "blend", "UI", "held (shadow hold)", "held (older rules)", "re-lit", "re-lit under half",
                                                 "exit band, A", "exit band, other", "other hole", "shadow edge", "one sample",
                                                 "optical flow", "nearer frame", "as it is" };

static std::vector<vec4> fa((size_t)OW * OH), fb((size_t)OW * OH);
static std::vector<vec4> dm((size_t)MW * MH), field((size_t)MW * MH), flow(60u * 34u);
static std::vector<uint32_t> masks(64), keys((size_t)MW * MH);
static uint32_t tags[256];
static std::vector<uint8_t> out((size_t)OW * OH * 4);

struct Scene {
    const char *name;
    bool car;      /* the car and its shadow */
    double half;   /* the car's half width, metres */
    int rw, rh;    /* the game's render size */
    double frames; /* game frames from A to B at the scene's 1.74 m a frame: 1, or 3/4 for the faster game */
};

/* a value as an RGBA16F image holds it: 11 significant bits */
static float h16(float v)
{
    if (v == 0.0f)
        return 0.0f;
    int e;
    const float m = frexpf(v, &e);
    return ldexpf(nearbyintf(m * 2048.0f) / 2048.0f, e);
}
static vec4 h16(vec4 v) { return vec4(h16(v.x), h16(v.y), h16(v.z), h16(v.w)); }

/* frames A and B, and the model of fi_mv_prep.comp's image for B (A's is the same: the camera, the car and the plane
 * keep their places on the screen) */
static void build(const Scene &s)
{
    chase_car_half = s.half;
    for (int y = 0; y < OH; y++)
        for (int x = 0; x < OW; x++) {
            float a[3], b[3];
            chase_rgb(x, y, 0.0, s.car, s.car, a);
            chase_rgb(x, y, s.frames, s.car, s.car, b);
            const size_t i = (size_t)y * OW + x;
            if (ten) {
                fa[i] = vec4(chase_q10(a[0]), chase_q10(a[1]), chase_q10(a[2]), 1.0f);
                fb[i] = vec4(chase_q10(b[0]), chase_q10(b[1]), chase_q10(b[2]), 1.0f);
                continue;
            }
            fa[i] = vec4(nearbyintf(clamp(a[0], 0.0f, 255.0f)), nearbyintf(clamp(a[1], 0.0f, 255.0f)), nearbyintf(clamp(a[2], 0.0f, 255.0f)), 0.0f) / 255.0f;
            fb[i] = vec4(nearbyintf(clamp(b[0], 0.0f, 255.0f)), nearbyintf(clamp(b[1], 0.0f, 255.0f)), nearbyintf(clamp(b[2], 0.0f, 255.0f)), 0.0f) / 255.0f;
        }
    const float k = (float)s.rw / (float)MW;
    const double sx = (double)OW / s.rw, sy = (double)OH / s.rh;
    for (int y = 0; y < MH; y++)
        for (int x = 0; x < MW; x++) {
            float best = -1.0f, worst = 1e9f, bm[2] = { 0.0f, 0.0f };
            for (int j = 0; j < 4; j++) {
                const int qx = min((int)(((float)x + (float)(j & 1) * 0.5f + 0.25f) * k), s.rw - 1);
                const int qy = min((int)(((float)y + (float)(j >> 1) * 0.5f + 0.25f) * k), s.rh - 1);
                float m[2], d;
                chase_vectors((qx + 0.5) * sx, (qy + 0.5) * sy, sx, s.car, m, &d, s.frames * K_STEP);
                if (m[0] == -10000.0f && m[1] == -10000.0f)
                    m[0] = m[1] = 0.0f;
                const float z = d > 1e-6f ? min(0.05f / d, 1e5f) : 1e5f, n = 17.0f - log2f(1.0f + z);
                if (n > best)
                    best = n, bm[0] = m[0], bm[1] = m[1];
                worst = min(worst, n);
            }
            dm[(size_t)y * MW + x] = h16(vec4(bm[0] * (3840.0f / (float)s.rw), bm[1] * (2160.0f / (float)s.rh), best, worst));
        }
}

/* the model of the field at the added frame's time t: scatter, pyramid down, pyramid up (core/fsr3.c groups 2 to 13) */
static void field_at(float t)
{
    std::vector<vec4> lvl[10];
    int w[10], h[10];
    w[1] = MW, h[1] = MH;
    for (int l = 2; l < 10; l++)
        w[l] = (w[l - 1] + 1) / 2, h[l] = (h[l - 1] + 1) / 2;
    for (int l = 1; l < 10; l++)
        lvl[l].assign((size_t)w[l] * h[l], vec4(0.0f));
    for (auto &k : keys)
        k = 0u;
    for (int pass = 0; pass < 2; pass++)
        for (int y = 0; y < MH; y++)
            for (int x = 0; x < MW; x++) {
                const vec4 d = dm[(size_t)y * MW + x];
                const float px = (float)x + (1.0f - t) * (d.x * (1.0f / 3.0f)), py = (float)y + (1.0f - t) * (d.y * (1.0f / 3.0f));
                const uint key = floatBitsToUint(max(d.z, 1e-4f));
                const int fx = (int)floorf(px), fy = (int)floorf(py);
                for (int j = 0; j < 4; j++) {
                    const int qx = fx + (j & 1), qy = fy + (j >> 1);
                    if (qx < 0 || qy < 0 || qx >= MW || qy >= MH)
                        continue;
                    uint32_t &kk = keys[(size_t)qy * MW + qx];
                    if (!pass)
                        kk = max(kk, key);
                    else if (kk == key)
                        lvl[1][(size_t)qy * MW + qx] = vec4(d.x, d.y, d.z, 2.0f);
                }
            }
    for (int l = 2; l < 10; l++)
        for (int y = 0; y < h[l]; y++)
            for (int x = 0; x < w[l]; x++) {
                vec4 best(0.0f);
                float bz = 1e30f;
                for (int j = 0; j < 4; j++) {
                    const int qx = 2 * x + (j & 1), qy = 2 * y + (j >> 1);
                    if (qx >= w[l - 1] || qy >= h[l - 1])
                        continue;
                    const vec4 v = lvl[l - 1][(size_t)qy * w[l - 1] + qx];
                    if (v.w > 0.5f && v.z < bz)
                        bz = v.z, best = vec4(v.x, v.y, v.z, 1.0f);
                }
                lvl[l][(size_t)y * w[l] + x] = best;
            }
    for (int l = 8; l >= 1; l--)
        for (int y = 0; y < h[l]; y++)
            for (int x = 0; x < w[l]; x++) {
                if (lvl[l][(size_t)y * w[l] + x].w > 0.5f)
                    continue;
                const int cx = min(x / 2, w[l + 1] - 1), cy = min(y / 2, h[l + 1] - 1);
                vec4 best(0.0f);
                float bd = 1e30f;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        const int qx = cx + dx, qy = cy + dy;
                        if (qx < 0 || qy < 0 || qx >= w[l + 1] || qy >= h[l + 1])
                            continue;
                        const vec4 v = lvl[l + 1][(size_t)qy * w[l + 1] + qx];
                        if (v.w > 0.5f && v.z < bd)
                            bd = v.z, best = v;
                    }
                if (best.w > 0.5f)
                    lvl[l][(size_t)y * w[l] + x] = vec4(best.x, best.y, best.z, 0.75f);
            }
    field = lvl[1];
}

/* the resolve of an added frame at time t on the part (x0, y0) to (x1, y1), into `out` */
static void resolve(bool debug_build, uint flags, float t, const Scene &s, int x0 = PX0, int y0 = PY0, int x1 = PX1, int y1 = PY1)
{
    Fsr3Block b = {};
    b.flags = flags | (ten ? F_10BIT : 0u), b.num_levels = 3, b.dir = t > 0.6f ? 1u : 0u, b.t = t, b.w = (uint)OW, b.h = (uint)OH, b.seq = seq;
    b.rw = (uint)s.rw, b.rh = (uint)s.rh;
    for (uint i = 0; i < 256; i++) /* core/fsr3.c work_take */
        tags[i] = (i >= 4 && i <= 11) || i == 15 || (i >= 23 && i <= 30 && i != 28) || (i >= 227 && i <= 231) ? 0u : ~0u;
    tags[12 + seq % 3] = seq, tags[12 + (seq - 1) % 3] = seq - 1;
    Env env = {};
    env.Fsr3Block = &b, env.Fsr3Block_size = sizeof b;
    env.Masks = masks.data(), env.Tags = tags;
    env.dm = sampler2D{ dm.data(), MW, MH };
    env.frameA = sampler2D{ fa.data(), OW, OH }, env.frameB = sampler2D{ fb.data(), OW, OH };
    env.ofField = sampler2D{ flow.data(), 60, 34 }, env.gameMvField = sampler2D{ field.data(), MW, MH };
    env.dmPrev = sampler2D{ dm.data(), MW, MH }, env.dmCurr = sampler2D{ dm.data(), MW, MH };
    env.outImg = image2D{ out.data(), OW, OH };
    env.x0 = x0, env.y0 = y0;
    if (debug_build)
        pass_resolve_dbg::run(env, x1, y1);
    else
        pass_resolve::run(env, x1, y1);
}

static float luma_of(float r, float g, float b) { return 0.299f * r + 0.587f * g + 0.114f * b; }
static const uint8_t *px(const std::vector<uint8_t> &v, int x, int y) { return &v[4 * ((size_t)y * OW + x)]; }
/* the true added frame's luma at a pixel of the road below the shadow: the road n game frames on from A */
static float truth(int x, int y, double n, const Scene &s)
{
    float c[3];
    chase_rgb(x, y, n, s.car, false, c);
    return luma_of(nearbyintf(clamp(c[0], 0.0f, 255.0f)), nearbyintf(clamp(c[1], 0.0f, 255.0f)), nearbyintf(clamp(c[2], 0.0f, 255.0f)));
}

/* a pixel's class from the view with his bit 19 (red = the class * 16, green = his branch * 16, blue = 255 on a hole).
 * A path that ends early draws the frame's own pixel there too: AS_IS (no pixel of the scene's frames reads as a
 * class: their blue is never 0 or 255). -1: neither */
static int class_of(const uint8_t *id, const uint8_t *pic)
{
    if (id[0] % 16 == 0 && id[0] / 16 < AS_IS && id[1] % 16 == 0 && (id[2] == 0 || id[2] == 255))
        return id[0] / 16;
    return id[0] == pic[0] && id[1] == pic[1] && id[2] == pic[2] ? AS_IS : -1;
}

/* in_car() as the shader answers it: the view's first square (green = yes) */
static bool in_car_square(float t, const Scene &s)
{
    resolve(true, FLAGS | F_NG_VIEW, t, s, 16, 16, 64, 64);
    const uint8_t *p = px(out, 20, 20);
    const int full = ten ? 166 : 255; /* the view's colours are at the UI's paper white in a 10-bit frame */
    EXPECT((p[0] == 0 && p[1] == full) || (p[0] == full && p[1] == 0), "the view's first square is %u %u %u", p[0], p[1], p[2]);
    return p[1] == full;
}

/* a region's pixels by class, the class changes along its rows, and the pixels at the wrong level: the shadow is at
 * most 75 and the road at least 123, so a pixel of the shadow at 100 or more has lost it and a pixel of the road
 * under 100 shows a copy of it. (No error against the true added frame is taken: at this speed the road's place at
 * time t is up to 38 px off the half-way place a vector gives, in any generator.) */
struct Region {
    long n, by[CLASSES], pairs, changes, wrong, wrong_by[CLASSES];
    void print(const char *name, const char *wrong_name) const
    {
        printf("      %-18s %7ld px, %s %ld (%.2f %%)", name, n, wrong_name, wrong, n ? 100.0 * wrong / n : 0.0);
        for (int k = 0; k < CLASSES; k++)
            if (wrong_by[k])
                printf("%s%s %ld", k && wrong_by[k] == wrong ? ": all " : ", ", CLASS_NAME[k], wrong_by[k]);
        printf("\n        classes:");
        for (int k = 0; k < CLASSES; k++)
            if (by[k] * 200 >= n && by[k])
                printf(" %s %.1f %%,", CLASS_NAME[k], 100.0 * by[k] / n);
        printf(" changes along rows %.1f %%\n", pairs ? 100.0 * changes / pairs : 0.0);
    }
};

/* one added frame of a scene: the picture and the classes, the counts printed */
static long measure(const Scene &s, float t, uint flags = FLAGS | F_HOLD_LONE)
{
    field_at(t);
    resolve(true, flags, t, s);
    const std::vector<uint8_t> pic = out;
    resolve(true, flags | F_NG_VIEW | F_IDS, t, s);
    const std::vector<uint8_t> ids = out;
    const double n = t * s.frames;
    const int reach = (int)(0.5 * 480.0 * s.frames); /* about what the road near the shadow moves from A to B, halved */
    Region shadow = {}, ring = {}, road = {}, below = {};
    long specks = 0, speck_by[CLASSES] = {}, holes = 0, unknown = 0;
    for (int y = PY0; y < PY1; y++)
        for (int x = PX0; x < PX1; x++) {
            const uint8_t *o = px(pic, x, y), *c = px(ids, x, y);
            const int k = class_of(c, o);
            if (k < 0) {
                unknown++;
                continue;
            }
            const float l = luma_of(level[o[0]], level[o[1]], level[o[2]]);
            holes += k != AS_IS && c[2] == 255;
            if (s.car && chase_car(x + 0.5, y + 0.5))
                continue;
            const bool sh = s.car && chase_shadow(x + 0.5, y + 0.5);
            Region *r = nullptr;
            if (sh)
                r = &shadow;
            else if (x >= SX0 && x < SX1 && y >= SY0 && y < SY1)
                r = &below;
            else if (s.car && (chase_shadow(x + 0.5, y + 0.5 - reach) || chase_shadow(x + 0.5, y + 0.5 + reach) ||
                               chase_shadow(x + 0.5, y + 0.5 - reach / 2) || chase_shadow(x + 0.5, y + 0.5 + reach / 2) ||
                               chase_shadow(x + 0.5 - 40, y + 0.5) || chase_shadow(x + 0.5 + 40, y + 0.5)))
                r = &ring;
            else if (x < 1450 && y >= 1560 && y < 1790)
                r = &road;
            if (r) {
                const bool wrong = sh ? l >= 100.0f : l < 100.0f;
                r->n++, r->by[k]++, r->wrong += wrong, r->wrong_by[k] += wrong;
                if (x + 1 < PX1 && (s.car && chase_shadow(x + 1.5, y + 0.5)) == sh && !(s.car && chase_car(x + 1.5, y + 0.5)))
                    r->pairs++, r->changes += class_of(px(ids, x + 1, y), px(pic, x + 1, y)) != k;
            }
            if (r == &below && l < truth(x, y, n, s) - 50.0f && l < 100.0f)
                specks++, speck_by[k]++;
        }
    EXPECT(unknown == 0, "%ld pixels without a class", unknown);
    printf("    t %.2f: holes %ld of %d px\n", (double)t, holes, (PX1 - PX0) * (PY1 - PY0));
    if (s.car) {
        shadow.print("the shadow", "not dark");
        ring.print("around the shadow", "dark");
    }
    road.print("plain road beside", "dark");
    below.print("the road below", "dark");
    printf("      specks on the road below, as motion_test counts them: %ld", specks);
    for (int k = 0; k < CLASSES; k++)
        if (speck_by[k])
            printf(", %s %ld", CLASS_NAME[k], speck_by[k]);
    printf("\n");
    return specks;
}

static const Scene BASE = { "the car 2.0 m wide, render 2560 x 1440", true, 1.0, 2560, 1440, 1.0 };

/* the view against the picture, and the debug build's resolve against the release build's */
static void test_view()
{
    static const float COL[CLASSES][3] = { { 0, 0, 0 }, { 1, 0, 1 }, { 0, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 }, { 0, 0.5f, 0.5f }, { 1, 1, 0 },
                                           { 1, 0.5f, 0 }, { 1, 0, 0 }, { 0.6f, 1, 0 }, { 0, 1, 0 }, { 0, 0, 0.5f }, { 0.5f, 0.5f, 0.5f }, { 0, 0, 0 } };
    const float t = 0.5f;
    build(BASE);
    field_at(t);
    resolve(false, FLAGS, t, BASE);
    const std::vector<uint8_t> release = out;
    resolve(true, FLAGS, t, BASE);
    const std::vector<uint8_t> pic = out;
    EXPECT(pic == release, "the debug build's resolve without the view's bit does not draw the release build's picture");
    /* the release build's shader has no view: the bit changes nothing in it */
    resolve(false, FLAGS | F_NG_VIEW, t, BASE);
    EXPECT(out == release, "bit 15 changes the release build's picture");
    resolve(true, FLAGS | F_NG_VIEW | F_IDS, t, BASE);
    const std::vector<uint8_t> ids = out;
    resolve(true, FLAGS | F_NG_VIEW, t, BASE);
    long by[CLASSES] = {}, wrong = 0, bad_id = 0;
    for (int y = PY0; y < PY1; y++)
        for (int x = PX0; x < PX1; x++) {
            const uint8_t *p = px(pic, x, y), *v = px(out, x, y), *c = px(ids, x, y);
            const int k = class_of(c, p);
            if (k < 0) {
                bad_id++;
                continue;
            }
            by[k]++;
            for (int ch = 0; ch < 3; ch++) {
                const bool tint = k != 0 && k != AS_IS;
                const float want = tint ? (float)p[ch] * 0.7f + COL[k][ch] * 255.0f * 0.3f : (float)p[ch];
                wrong += __builtin_fabsf((float)v[ch] - want) > (tint ? 1.0f : 0.0f);
            }
        }
    EXPECT(bad_id == 0 && wrong == 0, "view 19: %ld pixels without a class, %ld channels not the picture mixed with the class colour",
           bad_id, wrong);
    /* the scene has what the view is for: held, re-lit, exit band and plain pixels */
    EXPECT(by[0] > 100000 && by[2] + by[3] > 1000 && by[4] + by[5] > 1000 && by[6] + by[7] > 1000,
           "classes: blend %ld, held %ld + %ld, re-lit %ld + %ld, exit band %ld + %ld", by[0], by[2], by[3], by[4], by[5], by[6], by[7]);
    printf("  fsr3 view 19, t = 1/2, %d px: the debug build's picture is the release build's;", (PX1 - PX0) * (PY1 - PY0));
    for (int k = 0; k < CLASSES; k++)
        if (by[k])
            printf(" %s %ld", CLASS_NAME[k], by[k]);
    printf("\n");
}

static void test_scene()
{
    static const Scene scenes[] = {
        BASE,
        { "the car 2.0 m wide, render 1920 x 1080", true, 1.0, 1920, 1080, 1.0 },
        { "the car 2.2 m wide, render 1920 x 1080", true, 1.1, 1920, 1080, 1.0 },
        { "no car, no shadow, render 1920 x 1080", false, 1.0, 1920, 1080, 1.0 },
        { "the car 2.0 m wide, render 1920 x 1080, the game at 4/3 the rate, two added frames", true, 1.0, 1920, 1080, 0.75 },
        { "no car, no shadow, render 1920 x 1080, the game at 4/3 the rate, two added frames", false, 1.0, 1920, 1080, 0.75 },
    };
    for (const Scene &s : scenes) {
        build(s);
        field_at(s.frames == 1.0 ? 0.5f : 1.0f / 3.0f);
        printf("  %s: in_car() %s\n", s.name, in_car_square(0.5f, s) ? "yes" : "no");
        if (s.frames == 1.0) {
            const long with = measure(s, 0.5f);
            if (s.car) { /* hold_fix 8 against ps5-mvfg's rule alone */
                printf("    the same without hold_fix 8:\n");
                const long without = measure(s, 0.5f, FLAGS);
                /* (10-bit frames and the coarse road: counts only, the bit must not add specks) */
                EXPECT(ten || chase_coarse ? with <= without : without > 1000 && 4 * with < without,
                       "hold_fix 8: %ld specks with it, %ld without", with, without);
            }
        }
        else {
            const long with = measure(s, 1.0f / 3.0f);
            measure(s, 2.0f / 3.0f);
            if (s.car) { /* the snap to the nearer frame's sample in the shadow */
                printf("    the first added frame without hold_fix 8:\n");
                const long without = measure(s, 1.0f / 3.0f, FLAGS);
                EXPECT(ten || chase_coarse ? with <= without : without > 1000 && 4 * with < without,
                       "hold_fix 8, two added frames: %ld specks with it, %ld without", with, without);
            }
        }
    }
    chase_car_half = 1.0;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("FAIL fsr3_shadow_test: cannot read %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = (char *)malloc((size_t)n + 1);
    if (fread(s, 1, (size_t)n, f) != (size_t)n)
        exit(1);
    s[n] = 0;
    fclose(f);
    return s;
}

/* the numbers this test shares with the shader and the core */
static void test_shared(char **argv)
{
    char *r = slurp(argv[1]), *c = slurp(argv[2]);
    EXPECT(strstr(r, "bool ng_view() { return (pc.flags & 32768u) != 0u; }") && strstr(c, "#define F_NG_VIEW    32768u"),
           "the view's bit");
    EXPECT(strstr(r, "bool dbg_ids() { return (pc.flags & 524288u) != 0u; }"), "his exact ids' bit");
    EXPECT(strstr(r, "bool hold_lone() { return (pc.flags & 2147483648u) != 0u; }") && strstr(c, "#define F_HOLD_LONE  2147483648u"),
           "hold_fix 8's bit");
    EXPECT(strstr(c, "#define FLAGS_ON (F_HUD | F_HUD_EXTRA | F_FILL_FIX | F_SHADOW_EDGE | F_SHADOW_HOLD | F_CAR_RELIGHT | F_CAR_ROAD)") &&
           strstr(c, "#define F_HUD        4u") && strstr(c, "#define F_HUD_EXTRA  32u") && strstr(c, "#define F_ACTIVE     512u") &&
           strstr(c, "#define F_B_PREPPED  1048576u") && strstr(c, "#define F_FILL_FIX   262144u") &&
           strstr(c, "#define F_SHADOW_EDGE 2097152u") && strstr(c, "#define F_SHADOW_HOLD 134217728u") &&
           strstr(c, "#define F_CAR_RELIGHT 268435456u") && strstr(c, "#define F_CAR_ROAD   536870912u"),
           "core/fsr3.c's flags of an active frame");
    /* the view is in the debug build alone, and the core sets its bit there alone */
    const char *v = strstr(r, "bool ng_view()"), *open = v ? v : r, *set = strstr(c, "F_NG_VIEW :");
    while (open > r && strncmp(open, "#ifdef NG_DEBUG_BUILD", 21) && strncmp(open, "#endif", 6))
        open--;
    EXPECT(v && !strncmp(open, "#ifdef NG_DEBUG_BUILD", 21), "ng_view() is not inside #ifdef NG_DEBUG_BUILD");
    open = set ? set : c;
    while (open > c && strncmp(open, "#ifdef NG_DEBUG_BUILD", 21) && strncmp(open, "#endif", 6))
        open--;
    EXPECT(set && !strncmp(open, "#ifdef NG_DEBUG_BUILD", 21), "core/fsr3.c sets the view's bit outside #ifdef NG_DEBUG_BUILD");
    free(r), free(c);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        printf("usage: fsr3_shadow_test <fi_resolve.comp> <core/fsr3.c> [scene | scene10 | coarse | coarse10]\n");
        return 2;
    }
    test_shared(argv);
    const char *const name = argc > 3 ? argv[3] : "";
    set_ten(!strcmp(name, "scene10") || !strcmp(name, "coarse10"));
    chase_coarse = !strncmp(name, "coarse", 6);
    if (!strncmp(name, "scene", 5) || chase_coarse)
        test_scene(); /* issue #7's counts: by name only */
    else
        test_view();
    if (fails) {
        printf("fsr3_shadow_test: %d failed\n", fails);
        return 1;
    }
    printf("ok fsr3_shadow_test\n");
    return 0;
}
