/* fsr3_uimo_test.cpp - FSR3's UI motion (shaders/fsr3/uimotion.comp, ps5-mvfg's mvfg.comp PASS 13) run on the PC, and
 * FSR3's resolve (shaders/fsr3/fi_resolve.comp) drawing what it found.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The three shaders are the .comp files as written, turned into C++ by tools/glsl2cpp.py, run as core/fsr3.c puts
 * them: UI motion's half 0 and half 1 over the 120 x 68 tiles, then the resolve of each added frame (here over the top
 * left RW x RH pixels, where the scene's UI is; the rest of a frame is not looked at). What a test proves: the shaders'
 * own logic on these frames, and that the three agree on the buffer and the tags. Not the console's compiler or timing.
 *
 * The scene: 4K game frames A and B whose world (grey blocks) moved by PAN between them, FSR3's vectors saying so
 * everywhere (fi_mv_prep.comp's image: the motion in 4K pixels with its sign, the nearness), and the game's UI in both
 * frames and in core/ui.c's masks of both:
 *   the HUD      a box that does not move: it must stay put, pixel for pixel, while the world pans under it
 *   prompt 1     moves with the world under it (a prompt over its object): drawn where it is at the added frame's time
 *   prompt 2     moves by a motion of its own, which is not the world's under it (a marker over a moving thing): it
 *                must follow that motion, not the world's
 *   the compass  UI inside the compass's place that fits the world's motion: held all the same (screen-fixed)
 * Then the tag protocol (the frame tag of the vectors, tag 22 for the resolve, tag 28 for the next frame's half 0, the
 * resolve's bit 14), the words the pass writes and no other, and the numbers it shares with fi_resolve.comp,
 * shaders/common/ng_ui.glsl, core/ui.c and core/fsr3.c.
 * Usage: fsr3_uimo_test <shaders/fsr3/uimotion.comp> <shaders/fsr3/fi_resolve.comp> <shaders/common/ng_ui.glsl>
 *        <core/ui.c> <core/fsr3.c>
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "glsl.hpp"

using namespace glsl;

namespace glsl {
namespace pass_uimo0 { void run(Env &env, int w, int h); }
namespace pass_uimo1 { void run(Env &env, int w, int h); }
namespace pass_resolve { void run(Env &env, int w, int h); }
}

static int fails;
#define EXPECT(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL fsr3_uimo_test:%d: %s: ", __LINE__, #cond); \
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
/* core/fsr3.c's flags of an active frame with the exact masks; F_UI_MOVE is the resolves' alone */
enum : uint { F_HUD = 4u, F_HUD_EXTRA = 32u, F_ACTIVE = 512u, F_UI_EXACT = 4096u, F_UI_TINT = 8192u, F_UI_MOVE = 16384u,
              F_FILL_FIX = 262144u, F_B_PREPPED = 1048576u };
static const uint STALE = 0x80000000u, CUT = 0x40000000u;

/* the masks' buffer (shaders/common/ng_ui.glsl; test_shared checks the shaders' and the core's lines against these) */
static const int OW = 3840, OH = 2160;
static const uint MW = 120u, MN = MW * 2160u, SAMP_OFF = 6u * MN;
static const uint TX = 120u, TY = 68u, TN = TX * TY, TL_K = 8u;
static const uint TM_OFF = SAMP_OFF + 3u * 4096u, TL_OFF = TM_OFF + 2u * TN, BUF_WORDS = TL_OFF + 3u * TN * TL_K;
static const uint UIMO_TAG = 22u, TL_NONE = 0xffffffffu;
enum : uint { TS_NONE, TS_STILL, TS_MOVING, TS_UNSURE };
/* the resolve's part of the frame */
static const int RW = 1024, RH = 640;
/* guard words before and after each buffer: a write outside it lands there */
static const uint GUARD = 4096u, GUARD_WORD = 0x5a5a5a5au;

static std::vector<vec4> fa((size_t)OW * OH), fb((size_t)OW * OH);
static std::vector<vec4> dm_a(1280u * 720u), dm_b(1280u * 720u), field(1280u * 720u), flow(60u * 34u);
static std::vector<uint32_t> buf_mem(GUARD + BUF_WORDS + GUARD);
static uint32_t tags_mem[GUARD + 256 + GUARD];
static uint32_t *const buf = buf_mem.data() + GUARD, *const tags = tags_mem + GUARD;
static std::vector<uint8_t> out((size_t)RW * RH * 4);
/* test_scene's tiles, lists and tags as a sum (FNV-1a) */
static const uint64_t SCENE_SUM = 0x07822bdfcb412c21ull;

struct Vec { int x, y; };
struct Box { int x0, y0, x1, y1; };
static const Vec PAN = { 24, 6 };     /* the world's motion, B's place minus A's, 4K px a game frame */
static const Vec OWN = { -12, 18 };   /* prompt 2's */
static const Box HUD = { 80, 392, 272, 456 }, PROMPT1 = { 496, 168, 592, 216 }, PROMPT2 = { 688, 424, 784, 472 },
                 COMPASS = { 1808, 40, 1904, 88 };
static const uint8_t HUD_RGB[3] = { 20, 230, 250 }, P1_RGB[3] = { 250, 30, 220 }, P2_RGB[3] = { 240, 250, 20 };
/* the masks' slots as core/ui.c gives them to the block: B's planes, A's (words) */
static const uint MASK_B = 1u * 2u * MN, MASK_A = 0u;

static uint hash2(int x, int y)
{
    uint h = (uint)x * 0x9e3779b1u ^ (uint)y * 0x85ebca6bu;
    h ^= h >> 15, h *= 0x2c1b3c6du, h ^= h >> 12;
    return h;
}
/* the world: grey blocks of 16 px, 40..199 (no UI colour), the same content at p in A and at p + pan in B */
static vec4 world_px(int x, int y)
{
    const float v = (float)(40u + hash2(x >> 4, y >> 4) % 160u) / 255.0f;
    return vec4(v, v, v, 0.0f);
}
/* an element's own pixels: a letter-like pattern of 4 x 4 cells, two thirds of them set, in a frame of 4 px */
static bool glyph(const Box &b, int x, int y)
{
    if (x < b.x0 || y < b.y0 || x >= b.x1 || y >= b.y1)
        return false;
    if (x < b.x0 + 4 || y < b.y0 + 4 || x >= b.x1 - 4 || y >= b.y1 - 4)
        return true;
    return hash2((x - b.x0) >> 2, (y - b.y0) >> 2) % 3u != 0u;
}
static void set_bit(uint base, int x, int y)
{
    if (x >= 0 && y >= 0 && x < OW && y < OH)
        buf[base + (uint)y * MW + (uint)(x >> 5)] |= 1u << (x & 31);
}
static bool bit(uint base, int x, int y)
{
    return x >= 0 && y >= 0 && x < OW && y < OH && ((buf[base + (uint)y * MW + (uint)(x >> 5)] >> (x & 31)) & 1u) != 0u;
}
/* fi_resolve.comp's uim_at: one of the four texels a filtered read at q takes is UI */
static bool ui_at(uint base, float qx, float qy)
{
    const int ix = (int)floor(qx - 0.5f), iy = (int)floor(qy - 0.5f);
    return bit(base, ix, iy) || bit(base, ix + 1, iy) || bit(base, ix, iy + 1) || bit(base, ix + 1, iy + 1);
}
/* an element drawn into B at its box and into A where it was (its box moved back by `moved`): the frame's pixels with
 * the game's UI mark, and both planes of that frame's masks */
static void element(const Box &b, Vec moved, const uint8_t rgb[3])
{
    const vec4 c((float)rgb[0] / 255.0f, (float)rgb[1] / 255.0f, (float)rgb[2] / 255.0f, 1.0f);
    for (int y = b.y0; y < b.y1; y++)
        for (int x = b.x0; x < b.x1; x++) {
            if (!glyph(b, x, y))
                continue;
            fb[(size_t)y * OW + x] = c;
            set_bit(MASK_B, x, y), set_bit(MASK_B + MN, x, y);
            const int ax = x - moved.x, ay = y - moved.y; /* off the screen in A: not there */
            if (ax < 0 || ay < 0 || ax >= OW || ay >= OH)
                continue;
            fa[(size_t)ay * OW + ax] = c;
            set_bit(MASK_A, ax, ay), set_bit(MASK_A + MN, ax, ay);
        }
}

/* an element as element(), with pixels more in B alone: `permille` of B's pixels in each of its first `columns` tile
 * columns, spread evenly over its gaps (a part that changed between the frames: a counter's digits, a blinking icon).
 * No motion explains them */
static void changed(const Box &b, Vec moved, const uint8_t rgb[3], uint permille, int columns)
{
    element(b, moved, rgb);
    const vec4 c((float)rgb[0] / 255.0f, (float)rgb[1] / 255.0f, (float)rgb[2] / 255.0f, 1.0f);
    for (int x0 = b.x0; x0 < b.x1 && x0 < b.x0 + 32 * columns; x0 += 32) {
        uint own = 0, gaps = 0, gap = 0;
        for (int y = b.y0; y < b.y1; y++)
            for (int x = x0; x < x0 + 32; x++)
                own += glyph(b, x, y), gaps += !glyph(b, x, y);
        const uint more = (permille * own + 999u - permille) / (1000u - permille); /* more / (own + more) = permille */
        for (int y = b.y0; y < b.y1; y++)
            for (int x = x0; x < x0 + 32; x++) {
                if (glyph(b, x, y))
                    continue;
                if ((uint64_t)(gap + 1) * more / gaps > (uint64_t)gap * more / gaps) {
                    fb[(size_t)y * OW + x] = c;
                    set_bit(MASK_B, x, y), set_bit(MASK_B + MN, x, y);
                }
                gap++;
            }
    }
}

static uint seq = 100;
/* the scene before any UI: the world, FSR3's vectors of both frames (the world's motion with fi_mv_prep's sign: a
 * content at p in the added frame is at p - (1 - t) v in B), the frame tags, core/fsr3.c's start values of the rest */
static void scene(Vec pan)
{
    for (int y = 0; y < OH; y++)
        for (int x = 0; x < OW; x++) {
            fa[(size_t)y * OW + x] = world_px(x, y);
            fb[(size_t)y * OW + x] = world_px(x - pan.x, y - pan.y);
        }
    const vec4 v(-(float)pan.x, -(float)pan.y, 9.0f, 9.0f);
    for (size_t i = 0; i < dm_a.size(); i++)
        dm_a[i] = dm_b[i] = v, field[i] = vec4(v.x, v.y, 9.0f, 2.0f);
    for (size_t i = 0; i < flow.size(); i++)
        flow[i] = vec4(0.0f);
    for (size_t i = 0; i < buf_mem.size(); i++)
        buf_mem[i] = GUARD_WORD;
    for (uint i = 0; i < SAMP_OFF; i++)
        buf[i] = 0u;
    for (uint i = 0; i < GUARD + 256 + GUARD; i++)
        tags_mem[i] = GUARD_WORD;
    for (uint i = 0; i < 256; i++) /* core/fsr3.c work_take */
        tags[i] = (i >= 4 && i <= 11) || i == 15 || (i >= 23 && i <= 30 && i != 28) || (i >= 227 && i <= 231) ? 0u : ~0u;
    tags[12 + seq % 3] = seq, tags[12 + (seq - 1) % 3] = seq - 1;
}

static Fsr3Block block(uint flags, uint gens, float t)
{
    Fsr3Block b = {};
    b.flags = flags, b.num_levels = 3, b.dir = gens, b.t = t, b.w = 1280, b.h = 720, b.seq = seq, b.rw = 1280, b.rh = 720;
    b.mask_b = MASK_B, b.mask_a = MASK_A, b.ui = 3u; /* core/ui.c: UI_MASKS | UI_EXACT */
    return b;
}
static Env env_of(const Fsr3Block &b)
{
    Env env = {};
    env.Fsr3Block = &b, env.Fsr3Block_size = sizeof b;
    env.Masks = buf, env.Tags = tags;
    env.dm = sampler2D{ dm_b.data(), 1280, 720 };
    env.frameA = sampler2D{ fa.data(), OW, OH }, env.frameB = sampler2D{ fb.data(), OW, OH };
    env.ofField = sampler2D{ flow.data(), 60, 34 }, env.gameMvField = sampler2D{ field.data(), 1280, 720 };
    env.dmPrev = sampler2D{ dm_a.data(), 1280, 720 }, env.dmCurr = sampler2D{ dm_b.data(), 1280, 720 };
    env.outImg = image2D{ out.data(), RW, RH };
    return env;
}
static const uint FLAGS = F_HUD | F_HUD_EXTRA | F_FILL_FIX | F_ACTIVE | F_B_PREPPED | F_UI_EXACT;
/* UI motion as core/fsr3.c add_uimo puts it: its block without bit 14, pc.dir added frames, pc.t the first's time;
 * 15 x 9 work groups of 8 x 8, so four rows of invocations more than there are tiles */
static void half(int h, uint gens, uint ui = 3u)
{
    Fsr3Block b = block(FLAGS, gens, gens == 2 ? 1.0f / 3.0f : 0.5f);
    b.ui = ui;
    Env env = env_of(b);
    if (h)
        pass_uimo1::run(env, 15 * 8, 9 * 8);
    else
        pass_uimo0::run(env, 15 * 8, 9 * 8);
}
/* the resolve of added frame g of `gens` (core/fsr3.c add_resolve), into `out` */
static void resolve(uint flags, uint gens, uint g)
{
    Fsr3Block b = block(flags, g, gens == 2 ? (g ? 2.0f / 3.0f : 1.0f / 3.0f) : 0.5f);
    b.w = (uint)OW, b.h = (uint)OH;
    Env env = env_of(b);
    memset(out.data(), 0, out.size());
    pass_resolve::run(env, RW, RH);
}

static uint tile_state(int tx, int ty) { return buf[TM_OFF + 2u * ((uint)ty * TX + (uint)tx) + 1u]; }
static vec2 tile_d(int tx, int ty) { return unpackHalf2x16(buf[TM_OFF + 2u * ((uint)ty * TX + (uint)tx)]); }
/* the tiles a box touches: how many, how many in `state`, and the largest distance of a MOVING one's motion from d */
struct Tiles { int n, in_state; float off; };
static Tiles tiles(const Box &b, uint state, Vec d)
{
    Tiles r = { 0, 0, 0.0f };
    for (int ty = b.y0 >> 5; ty <= (b.y1 - 1) >> 5; ty++)
        for (int tx = b.x0 >> 5; tx <= (b.x1 - 1) >> 5; tx++) {
            r.n++;
            r.in_state += tile_state(tx, ty) == state;
            if (tile_state(tx, ty) == TS_MOVING) {
                const vec2 m = tile_d(tx, ty);
                r.off = max(r.off, max(abs(m.x - (float)d.x), abs(m.y - (float)d.y)));
            }
        }
    return r;
}
/* The lists as the tiles' states and motions ask for them, worked out here: a MOVING tile is entered in the list of
 * every tile its 32 x 32 pixels touch at the first added frame's time (list 0), at the second's (list 1, with two
 * added frames) and in A (list 2); a tile outside the screen has no list. Returns the lists that differ (each list's
 * entries in any order; a list of more than 8 keeps 8 of them, the rest counted in tag 23) */
static uint lists_wrong(uint gens)
{
    static std::vector<uint32_t> want[3];
    uint over = 0, wrong = 0;
    for (uint l = 0; l < 3; l++)
        want[l].assign((size_t)TN * 9, 0); /* a tile's count, then up to 8 entries */
    for (uint T = 0; T < TN; T++) {
        if (buf[TM_OFF + 2u * T + 1u] != TS_MOVING)
            continue;
        const vec2 d = unpackHalf2x16(buf[TM_OFF + 2u * T]), o((float)(T % TX * 32u), (float)(T / TX * 32u));
        for (uint l = 0; l < 3; l++) {
            if (l < 2 && l >= gens)
                continue;
            const float back = l == 2 ? 1.0f : 1.0f - (l == 1 ? 2.0f / 3.0f : gens == 2 ? 1.0f / 3.0f : 0.5f);
            const vec2 p = o - back * d;
            const int ax = (int)floor((p.x - 0.5f) / 32.0f), bx = (int)floor((p.x + 31.5f) / 32.0f);
            const int ay = (int)floor((p.y - 0.5f) / 32.0f), by = (int)floor((p.y + 31.5f) / 32.0f);
            for (int y = ay; y <= by; y++)
                for (int x = ax; x <= bx; x++) {
                    if (x < 0 || y < 0 || x >= (int)TX || y >= (int)TY)
                        continue;
                    uint32_t *w = &want[l][((size_t)y * TX + (size_t)x) * 9];
                    if (w[0] < 8)
                        w[1 + w[0]] = T;
                    else
                        over++;
                    w[0]++;
                }
        }
    }
    for (uint l = 0; l < 3; l++)
        for (uint D = 0; D < TN; D++) {
            const uint32_t *w = &want[l][(size_t)D * 9], *have = buf + TL_OFF + (l * TN + D) * TL_K;
            uint n = 0, found = 0;
            while (n < TL_K && have[n] != TL_NONE)
                n++;
            for (uint k = n; k < TL_K; k++)
                found += have[k] != TL_NONE; /* an entry after a free place */
            if (w[0] <= 8)
                for (uint k = 0; k < n; k++)
                    for (uint j = 0; j < w[0]; j++)
                        found += have[k] == w[1 + j];
            wrong += n != min(w[0], 8u) || (w[0] <= 8 && found != n);
        }
    return wrong + (tags[UIMO_TAG + 1] != over);
}

/* the words of the masks' buffer and of the tags, with the guard words around both, at one moment; and how many
 * words outside UI motion's own (the tiles and lists; tags 22 to 30) differ from then */
struct Words {
    std::vector<uint32_t> b;
    uint32_t t[GUARD + 256 + GUARD];
    Words() : b(buf_mem) { memcpy(t, tags_mem, sizeof t); }
    uint outside() const
    {
        uint n = 0;
        for (size_t i = 0; i < buf_mem.size(); i++)
            n += !(i >= GUARD + TM_OFF && i < GUARD + BUF_WORDS) && buf_mem[i] != b[i];
        for (uint i = 0; i < GUARD + 256 + GUARD; i++)
            n += !(i >= GUARD + UIMO_TAG && i <= GUARD + UIMO_TAG + 8u) && tags_mem[i] != t[i];
        return n;
    }
    uint own() const
    {
        uint n = 0;
        for (size_t i = GUARD + TM_OFF; i < GUARD + BUF_WORDS; i++)
            n += buf_mem[i] != b[i];
        return n;
    }
};

static bool is_rgb(const uint8_t *p, const uint8_t rgb[3]) { return p[0] == rgb[0] && p[1] == rgb[1] && p[2] == rgb[2]; }
static const uint8_t *out_at(int x, int y) { return out.data() + 4 * ((size_t)y * RW + x); }

/* an added frame's picture of an element: its pixels where they are at time t (B's place minus (1 - t) of its motion
 * `d`; the scenes' motions make that a whole pixel), each with its own colour. Its colour anywhere else around it:
 *   held    at a UI pixel of the nearer real frame for which the resolve has no world: the world's sample in A and the
 *           one in B both touch UI (fi_resolve.comp: "both: the nearer real frame"). The rims and gaps of a moved
 *           element's place in the nearer frame; the resolve's rule from before the pass, counted here
 *   stray   at any other pixel: a fault */
struct Drawn { int want, right, held, stray; };
static Drawn drawn(const Box &b, Vec d, float t, const uint8_t rgb[3])
{
    Drawn r = { 0, 0, 0, 0 };
    const int ix = (int)__builtin_nearbyintf((1.0f - t) * (float)d.x), iy = (int)__builtin_nearbyintf((1.0f - t) * (float)d.y);
    for (int y = b.y0 - 64; y < b.y1 + 64; y++)
        for (int x = b.x0 - 64; x < b.x1 + 64; x++) {
            const bool there = glyph(b, x + ix, y + iy);
            const bool has = is_rgb(out_at(x, y), rgb);
            const float cx = (float)x + 0.5f, cy = (float)y + 0.5f;
            const bool no_world = bit(t < 0.5f ? MASK_A : MASK_B, x, y) && ui_at(MASK_A, cx - t * (float)PAN.x, cy - t * (float)PAN.y) &&
                                  ui_at(MASK_B, cx + (1.0f - t) * (float)PAN.x, cy + (1.0f - t) * (float)PAN.y);
            r.want += there, r.right += there && has, r.held += !there && has && no_world, r.stray += !there && has && !no_world;
        }
    return r;
}

/* the main scene: the HUD, the two prompts, UI in the compass's place */
static void main_scene()
{
    scene(PAN);
    element(HUD, Vec{ 0, 0 }, HUD_RGB);
    element(PROMPT1, PAN, P1_RGB);
    element(PROMPT2, OWN, P2_RGB);
    element(COMPASS, PAN, P1_RGB);
}

static uint64_t fnv(uint64_t h, const uint32_t *w, size_t n)
{
    for (size_t i = 0; i < n; i++)
        for (int k = 0; k < 4; k++)
            h = (h ^ ((w[i] >> (8 * k)) & 0xffu)) * 0x100000001b3ull;
    return h;
}

/* The tiles: the HUD still, prompt 1 with the world's motion, prompt 2 with its own, the compass's place held; the
 * counters; then the added frame's picture, one added frame (t = 1/2) */
static void test_scene()
{
    main_scene();
    half(0, 1);
    EXPECT(tags[UIMO_TAG] == seq, "half 0 ran for %u, tag 22 says %u", seq, tags[UIMO_TAG]);
    const Tiles hud = tiles(HUD, TS_STILL, Vec{ 0, 0 });
    EXPECT(hud.n == 21 && hud.in_state == hud.n, "the HUD: %d of %d tiles still", hud.in_state, hud.n);
    const Tiles p1 = tiles(PROMPT1, TS_MOVING, PAN), p2 = tiles(PROMPT2, TS_MOVING, OWN);
    EXPECT(p1.n == 8 && p1.in_state == p1.n && p1.off == 0.0f, "prompt 1: %d of %d tiles moving, %.3f px off the world's motion",
           p1.in_state, p1.n, (double)p1.off);
    EXPECT(p2.n == 8 && p2.in_state == p2.n && p2.off <= 0.02f, "prompt 2: %d of %d tiles moving, %.3f px off its own motion",
           p2.in_state, p2.n, (double)p2.off);
    /* UI that fits the world's motion inside the compass's place: never MOVING (his fixed_hud) */
    const Tiles compass = tiles(COMPASS, TS_STILL, Vec{ 0, 0 });
    EXPECT(compass.n == 8 && compass.in_state == compass.n, "the compass's place: %d of %d tiles still", compass.in_state, compass.n);
    /* every other tile has no UI: no state, no motion (a still tile keeps the motion it was tried with, as his; the
     * resolve reads a motion only of a MOVING tile) */
    uint with_ui = 0, moving = 0, none_moved = 0;
    for (uint T = 0; T < TN; T++) {
        with_ui += buf[TM_OFF + 2u * T + 1u] != TS_NONE;
        moving += buf[TM_OFF + 2u * T + 1u] == TS_MOVING;
        none_moved += buf[TM_OFF + 2u * T + 1u] == TS_NONE && buf[TM_OFF + 2u * T] != 0u;
    }
    EXPECT(with_ui == 45u && moving == 16u && none_moved == 0u, "tiles with UI %u, moving %u; %u without UI have a motion", with_ui,
           moving, none_moved);
    /* his counters: 25 tiles with UI, 24 moving, 30 found by the search (prompt 2: its motion is not the vectors'),
     * 26 unsure, 27 slow, 23 list overflows, 29 rescued */
    EXPECT(tags[UIMO_TAG + 3] == 45u && tags[UIMO_TAG + 2] == 16u && tags[UIMO_TAG + 8] == 8u && tags[UIMO_TAG + 4] == 0u &&
           tags[UIMO_TAG + 5] == 0u && tags[UIMO_TAG + 1] == 0u && tags[UIMO_TAG + 7] == 0u,
           "counters: with UI %u moving %u searched %u unsure %u slow %u overflows %u rescued %u", tags[UIMO_TAG + 3],
           tags[UIMO_TAG + 2], tags[UIMO_TAG + 8], tags[UIMO_TAG + 4], tags[UIMO_TAG + 5], tags[UIMO_TAG + 1], tags[UIMO_TAG + 7]);
    /* half 0 cleared every list, and half 1 has not run: tag 28 is no frame's */
    uint listed = 0;
    for (uint i = TL_OFF; i < BUF_WORDS; i++)
        listed += buf[i] != TL_NONE;
    EXPECT(listed == 0u && tags[UIMO_TAG + 6] == ~0u, "after half 0: %u list entries, tag 28 %08x", listed, tags[UIMO_TAG + 6]);
    half(1, 1);
    EXPECT(tags[UIMO_TAG + 6] == seq && tags[UIMO_TAG] == seq, "half 1 ran for %u: tags 28 %u, 22 %u", seq, tags[UIMO_TAG + 6],
           tags[UIMO_TAG]);
    /* the lists: only MOVING tiles are entered, in the first added frame's list and in A's; none in the second's */
    uint in_list[3] = { 0, 0, 0 }, not_moving = 0;
    for (uint l = 0; l < 3; l++)
        for (uint i = 0; i < TN * TL_K; i++) {
            const uint T = buf[TL_OFF + l * TN * TL_K + i];
            if (T == TL_NONE)
                continue;
            in_list[l]++;
            not_moving += T >= TN || buf[TM_OFF + 2u * T + 1u] != TS_MOVING;
        }
    EXPECT(in_list[0] >= 16u && in_list[1] == 0u && in_list[2] >= 16u && not_moving == 0u,
           "lists: %u %u %u entries, %u of tiles not moving", in_list[0], in_list[1], in_list[2], not_moving);
    EXPECT(lists_wrong(1) == 0u, "%u lists differ from the tiles' motions", lists_wrong(1));
    /* the outcome as a sum: the tiles, the lists and the tags. The same sum with every count taken whole (ps5-mvfg's
     * PASS 13 without NG's early stops), checked when the pass was ported */
    uint64_t sum = fnv(0xcbf29ce484222325ull, buf + TM_OFF, BUF_WORDS - TM_OFF);
    sum = fnv(sum, tags + UIMO_TAG, 9);
    printf("  fsr3 UI motion: tiles with UI %u, moving %u, searched %u; sum %016llx\n", tags[UIMO_TAG + 3], tags[UIMO_TAG + 2],
           tags[UIMO_TAG + 8], (unsigned long long)sum);
    EXPECT(sum == SCENE_SUM, "the tiles, lists and tags: sum %016llx", (unsigned long long)sum);

    /* the added frame at t = 1/2, with the resolve's bit 14 */
    resolve(FLAGS | F_UI_MOVE, 1, 0);
    std::vector<uint8_t> moved = out;
    /* the HUD: every pixel of it B's (the nearer frame), none of its colour beside it */
    const Drawn h = drawn(HUD, Vec{ 0, 0 }, 0.5f, HUD_RGB);
    EXPECT(h.want > 5000 && h.right == h.want && h.held + h.stray == 0, "the HUD: %d of %d pixels in place, %d beside it", h.right,
           h.want, h.held + h.stray);
    /* prompt 1 half of the world's motion back from its place in B, prompt 2 half of its own: every pixel; of their
     * places in B only the pixels the resolve has no world for are left (under an eighth of the element) */
    const Drawn d1 = drawn(PROMPT1, PAN, 0.5f, P1_RGB), d2 = drawn(PROMPT2, OWN, 0.5f, P2_RGB);
    EXPECT(d1.want > 2500 && d1.right == d1.want && d1.stray == 0 && d1.held * 8 < d1.want,
           "prompt 1: %d of %d pixels at t = 1/2, %d held, %d elsewhere", d1.right, d1.want, d1.held, d1.stray);
    EXPECT(d2.want > 2500 && d2.right == d2.want && d2.stray == 0 && d2.held * 8 < d2.want,
           "prompt 2: %d of %d pixels at t = 1/2, %d held, %d elsewhere", d2.right, d2.want, d2.held, d2.stray);
    printf("  fsr3 UI motion, t = 1/2: the HUD %d px in place; prompt 1 %d of %d px moved (%d held, %d stray), prompt 2 %d of %d "
           "(%d held, %d stray)\n", h.right, d1.right, d1.want, d1.held, d1.stray, d2.right, d2.want, d2.held, d2.stray);

    /* the tag protocol with the resolve. Without bit 14 (no UI motion pass in this frame): the prompts are held, at
     * their places in B, as before the port */
    resolve(FLAGS, 1, 0);
    const std::vector<uint8_t> held = out;
    const Drawn k1 = drawn(PROMPT1, Vec{ 0, 0 }, 0.5f, P1_RGB), k2 = drawn(PROMPT2, Vec{ 0, 0 }, 0.5f, P2_RGB);
    EXPECT(k1.right == k1.want && k1.held + k1.stray == 0 && k2.right == k2.want && k2.held + k2.stray == 0,
           "without bit 14: prompt 1 %d of %d at its place in B (%d beside it), prompt 2 %d of %d (%d beside it)", k1.right, k1.want,
           k1.held + k1.stray, k2.right, k2.want, k2.held + k2.stray);
    EXPECT(held != moved, "the added frame is the same with and without bit 14");
    /* with bit 14 but tiles of another frame (tag 22 is not this frame's: the pass did not run): held as well */
    for (int other = 0; other < 2; other++) {
        tags[UIMO_TAG] = other ? seq + 1u : seq - 1u;
        resolve(FLAGS | F_UI_MOVE, 1, 0);
        EXPECT(out == held, "tag 22 = %u with bit 14: the added frame is not the held one", tags[UIMO_TAG]);
    }
    tags[UIMO_TAG] = seq;
    /* the masks made visible (bit 13): moved UI cyan, held UI magenta - the picture a console run can look at */
    resolve(FLAGS | F_UI_MOVE | F_UI_TINT, 1, 0);
    {
        const int x = PROMPT1.x0 - PAN.x / 2 + 1, y = PROMPT1.y0 - PAN.y / 2 + 1; /* a pixel of prompt 1's frame, moved */
        const uint8_t *p = out_at(x, y), *q = out_at(HUD.x0 + 1, HUD.y0 + 1);
        EXPECT(p[0] == 100 && p[1] == 165 && p[2] == 241, "moved UI with the tint: %u %u %u", p[0], p[1], p[2]);
        EXPECT(q[0] == 161 && q[1] == 92 && q[2] == 253, "held UI with the tint: %u %u %u", q[0], q[1], q[2]);
    }
}

/* two added frames (t = 1/3 and 2/3): the first one's list and A's side of the resolve, the second one's list */
static void test_two()
{
    main_scene();
    half(0, 2);
    half(1, 2);
    uint in_list[3] = { 0, 0, 0 };
    for (uint l = 0; l < 3; l++)
        for (uint i = 0; i < TN * TL_K; i++)
            in_list[l] += buf[TL_OFF + l * TN * TL_K + i] != TL_NONE;
    EXPECT(in_list[0] >= 16u && in_list[1] >= 16u && in_list[2] >= 16u, "lists: %u %u %u entries", in_list[0], in_list[1], in_list[2]);
    EXPECT(lists_wrong(2) == 0u, "%u lists differ from the tiles' motions", lists_wrong(2));
    for (uint g = 0; g < 2; g++) {
        const float t = g ? 2.0f / 3.0f : 1.0f / 3.0f;
        resolve(FLAGS | F_UI_MOVE, 2, g);
        const Drawn h = drawn(HUD, Vec{ 0, 0 }, t, HUD_RGB), d1 = drawn(PROMPT1, PAN, t, P1_RGB), d2 = drawn(PROMPT2, OWN, t, P2_RGB);
        EXPECT(h.right == h.want && h.held + h.stray == 0, "added frame %u: the HUD %d of %d in place, %d beside it", g, h.right,
               h.want, h.held + h.stray);
        EXPECT(d1.right == d1.want && d1.stray == 0 && d1.held * 8 < d1.want, "added frame %u: prompt 1 %d of %d pixels, %d held, "
               "%d elsewhere", g, d1.right, d1.want, d1.held, d1.stray);
        EXPECT(d2.right == d2.want && d2.stray == 0 && d2.held * 8 < d2.want, "added frame %u: prompt 2 %d of %d pixels, %d held, "
               "%d elsewhere", g, d2.right, d2.want, d2.held, d2.stray);
        printf("  fsr3 UI motion, t = %u/3: prompt 1 %d of %d px moved (%d held, %d stray), prompt 2 %d of %d (%d held, %d stray)\n",
               g + 1, d1.right, d1.want, d1.held, d1.stray, d2.right, d2.want, d2.held, d2.stray);
    }
}

/* What the pass asks before it moves anything, and what it leaves alone */
static void test_protocol()
{
    /* vectors that are not frame B's (no tag, another frame's, a stale or a cut mark), or masks that are not there
     * (pc.ui bit 0): no tile has a state, every list is empty, and tag 22 still says that half 0 ran */
    for (int why = 0; why < 5; why++) {
        main_scene();
        const uint slot = 12 + seq % 3;
        if (why < 4)
            tags[slot] = why == 0 ? ~0u : why == 1 ? seq - 3u : why == 2 ? (seq | STALE) : (seq | CUT);
        half(0, 1, why == 4 ? 2u : 3u);
        half(1, 1, why == 4 ? 2u : 3u);
        uint with_state = 0, listed = 0;
        for (uint T = 0; T < TN; T++)
            with_state += buf[TM_OFF + 2u * T + 1u] != TS_NONE || buf[TM_OFF + 2u * T] != 0u;
        for (uint i = TL_OFF; i < BUF_WORDS; i++)
            listed += buf[i] != TL_NONE;
        EXPECT(with_state == 0u && listed == 0u && tags[UIMO_TAG] == seq && tags[UIMO_TAG + 3] == 0u,
               "case %d: %u tiles with a state, %u list entries, tag 22 %u, counted %u", why, with_state, listed, tags[UIMO_TAG],
               tags[UIMO_TAG + 3]);
    }
    /* half 1 without this frame's half 0 (tag 22 another frame's): it writes nothing */
    main_scene();
    half(0, 1);
    tags[UIMO_TAG] = seq - 1u;
    {
        const std::vector<uint32_t> before = buf_mem;
        uint32_t tags_before[256];
        memcpy(tags_before, tags, sizeof tags_before);
        half(1, 1);
        EXPECT(buf_mem == before && !memcmp(tags_before, tags, sizeof tags_before), "half 1 wrote without half 0's tag");
    }

    /* the frame before (tag 28). Frame 1: prompt 2 moves by its own motion. Frame 2: it moves on by the same, and the
     * world stands (vectors of 0: no candidate from them, his "slow"). With the frame before's tiles (half 1 ran for
     * seq - 1) the tile's motion of then is a candidate and it goes on moving; with tag 28 another frame's it is held */
    for (int had = 0; had < 2; had++) {
        main_scene();
        half(0, 1);
        half(1, 1);
        /* the next frame: its frames, masks and vectors anew; the tiles and UI motion's tags stay as frame 1 left them */
        const std::vector<uint32_t> tm(buf + TM_OFF, buf + TL_OFF);
        uint32_t tags_keep[9];
        memcpy(tags_keep, tags + UIMO_TAG, sizeof tags_keep);
        seq++;
        scene(Vec{ 0, 0 });
        memcpy(buf + TM_OFF, tm.data(), tm.size() * 4);
        memcpy(tags + UIMO_TAG, tags_keep, sizeof tags_keep);
        const Box now = { PROMPT2.x0 + OWN.x, PROMPT2.y0 + OWN.y, PROMPT2.x1 + OWN.x, PROMPT2.y1 + OWN.y };
        element(now, OWN, P2_RGB);
        EXPECT(tags[UIMO_TAG + 6] == seq - 1u, "tag 28 after frame 1: %u, the frame is %u", tags[UIMO_TAG + 6], seq - 1u);
        if (!had)
            tags[UIMO_TAG + 6] = seq - 2u;
        half(0, 1);
        /* the tiles it was on in frame 1 and is on now (8 of its 12 now) */
        const Box both = { now.x0, PROMPT2.y0, now.x1, PROMPT2.y1 };
        const Tiles mv = tiles(both, TS_MOVING, OWN), all = tiles(now, TS_MOVING, OWN), st = tiles(now, TS_STILL, OWN);
        if (had)
            EXPECT(mv.n == 8 && mv.in_state == 8 && all.in_state == 8 && st.in_state == 4 && mv.off <= 0.02f,
                   "the frame before's motion: %d of %d tiles moving (%d of all %d, %d still), %.3f off", mv.in_state, mv.n,
                   all.in_state, all.n, st.in_state, (double)mv.off);
        else
            EXPECT(all.n == 12 && all.in_state == 0 && st.in_state == 12, "without tag 28: %d of %d tiles moving, %d still",
                   all.in_state, all.n, st.in_state);
        EXPECT(tags[UIMO_TAG + 5] == (had ? 4u : 12u), "tiles the world did not move (his slow): %u", tags[UIMO_TAG + 5]);
        seq--;
    }
}

/* The words the two halves write: the tiles and the lists in the masks' buffer (from TM_OFF to its end) and tags 22 to
 * 30. Nothing else: not the masks, not the self-check's samples, not another tag (the vectors' frame tags, the HUD
 * check's, the MV-corruption counters), not a word before or after either buffer. With tiles of the frame before and
 * elements at the screen's corners and edges, where a tile's window and its lists reach past the screen */
static void test_bounds()
{
    for (uint gens = 1; gens <= 2; gens++) {
        main_scene();
        static const Box edges[6] = { { 0, 0, 96, 48 }, { 3744, 0, 3840, 48 }, { 0, 2112, 96, 2160 }, { 3744, 2112, 3840, 2160 },
                                      { 1900, 2120, 1996, 2160 }, { 3800, 1000, 3840, 1048 } };
        for (int i = 0; i < 6; i++)
            element(edges[i], i & 1 ? Vec{ -40, -30 } : Vec{ 40, 30 }, P1_RGB);
        /* vectors that throw a tile's motion far off the screen at some places: 60000 px, the longest fi_mv_prep.comp
         * stores (4000 render px at the smallest render size, times 15) */
        for (int y = 0; y < 720; y++)
            for (int x = 0; x < 1280; x++) {
                const uint k = hash2(x >> 3, y >> 3) % 7u;
                if (k < 4u)
                    dm_b[(size_t)y * 1280 + x] = vec4(k & 1u ? 60000.0f : -60000.0f, k & 2u ? -60000.0f : 60000.0f, 9.0f,
                                                      (float)(hash2(x, y) % 17u));
            }
        for (uint T = 0; T < TN; T++) /* the frame before left every tile moving far */
            buf[TM_OFF + 2u * T] = packHalf2x16(vec2(T & 1u ? 30000.0f : -30000.0f, T & 2u ? -30000.0f : 30000.0f)),
                               buf[TM_OFF + 2u * T + 1u] = TS_MOVING;
        tags[UIMO_TAG + 6] = seq - 1u;
        const Words before;
        half(0, gens);
        half(1, gens);
        EXPECT(before.outside() == 0u && before.own() > TN, "%u added: %u words changed outside the tiles, the lists and tags "
               "22..30 (%u of its own written)", gens, before.outside(), before.own());
        EXPECT(lists_wrong(gens) == 0u, "%u added: %u lists differ from the tiles' motions", gens, lists_wrong(gens));
        /* every list entry is a tile, every state one of the four */
        uint bad = 0;
        for (uint i = TL_OFF; i < BUF_WORDS; i++)
            bad += buf[i] != TL_NONE && buf[i] >= TN;
        for (uint T = 0; T < TN; T++)
            bad += buf[TM_OFF + 2u * T + 1u] > TS_UNSURE;
        EXPECT(bad == 0u, "%u added: %u list entries or states out of range", gens, bad);
    }
}

/* An element coming in over each edge of the screen, the world with it: its tiles at the edge move, and their places
 * in A and at the added frames' times reach past the edge - no list there, no word outside */
static void test_edges()
{
    static const struct { Box box; Vec d; int tx, ty; const char *name; } edge[4] = {
        { { 0, 608, 96, 656 }, { 2, 0 }, 0, -1, "left" }, { { 3744, 608, 3840, 656 }, { -2, 0 }, 119, -1, "right" },
        { { 608, 0, 704, 48 }, { 0, 2 }, -1, 0, "top" }, { { 992, 2112, 1088, 2160 }, { 0, -2 }, -1, 67, "bottom" } };
    for (int e = 0; e < 4; e++)
        for (uint gens = 1; gens <= 2; gens++) {
            scene(edge[e].d);
            element(edge[e].box, edge[e].d, P1_RGB);
            const Words before;
            half(0, gens);
            half(1, gens);
            int at_edge = 0;
            for (uint T = 0; T < TN; T++)
                at_edge += buf[TM_OFF + 2u * T + 1u] == TS_MOVING &&
                           ((int)(T % TX) == edge[e].tx || (int)(T / TX) == edge[e].ty);
            const Tiles mv = tiles(edge[e].box, TS_MOVING, edge[e].d);
            EXPECT(at_edge >= 2 && mv.in_state == mv.n && mv.off == 0.0f, "the %s edge, %u added: %d tiles at the edge moving, %d of "
                   "%d of the element, %.3f px off", edge[e].name, gens, at_edge, mv.in_state, mv.n, (double)mv.off);
            EXPECT(before.outside() == 0u && lists_wrong(gens) == 0u, "the %s edge, %u added: %u words outside, %u lists wrong",
                   edge[e].name, gens, before.outside(), lists_wrong(gens));
        }
}

/* How well a motion must fit (his thresholds). UI with some pixels in B alone, the same share in each tile column:
 *   it moves with the world (the vectors give the motion): moved while the pixels no motion explains are at most 1/8
 *     of B's around the tile; more: unsure, held
 *   it moves by a motion of its own (the search gives it): at most 1/10
 *   a tile that moved in the frame before (tag 28): at most 1/4, counted as rescued (tag 29)
 *   an unsure tile beside a moving one, in half 1: that tile's motion, at most 1/4; counted as moving and rescued, no
 *     longer as unsure */
static void test_fit()
{
    static const Box row = { 512, 512, 832, 544 }, small = { 96, 192, 192, 240 };
    /* 11 % changed: with the world moved, by its own motion held; 8 %: moved by its own motion too */
    for (int own8 = 0; own8 < 2; own8++) {
        scene(PAN);
        changed(row, PAN, P1_RGB, 110, 10);
        changed(small, OWN, P2_RGB, own8 ? 80 : 110, 3);
        half(0, 1);
        const Tiles w = tiles(row, TS_MOVING, PAN), o = tiles(small, TS_MOVING, OWN), ou = tiles(small, TS_UNSURE, OWN);
        EXPECT(w.n == 10 && w.in_state == 10 && w.off == 0.0f, "11 %% changed, the world's motion: %d of %d tiles moving, %.3f off",
               w.in_state, w.n, (double)w.off);
        if (own8) /* the motion is the shape's (the centres of its pixels in B and in A): the changed pixels pull it a little */
            EXPECT(o.n == 6 && o.in_state == 6 && o.off <= 0.25f && tags[UIMO_TAG + 8] == 6u && tags[UIMO_TAG + 4] == 0u,
                   "8 %% changed, its own motion: %d of %d tiles moving, %.3f off; searched %u unsure %u", o.in_state, o.n,
                   (double)o.off, tags[UIMO_TAG + 8], tags[UIMO_TAG + 4]);
        else
            EXPECT(o.in_state == 0 && ou.in_state == 6 && tags[UIMO_TAG + 8] == 0u && tags[UIMO_TAG + 4] == 6u,
                   "11 %% changed, its own motion: %d of %d tiles moving, %d unsure; searched %u unsure %u", o.in_state, o.n,
                   ou.in_state, tags[UIMO_TAG + 8], tags[UIMO_TAG + 4]);
        half(1, 1); /* no moving tile beside an unsure one: nothing changes */
        EXPECT(tiles(small, TS_MOVING, OWN).in_state == (own8 ? 6 : 0) && tags[UIMO_TAG + 7] == 0u && lists_wrong(1) == 0u,
               "after half 1: %d tiles of the small element moving, rescued %u, %u lists wrong", tiles(small, TS_MOVING, OWN).in_state,
               tags[UIMO_TAG + 7], lists_wrong(1));
    }
    /* 18 % changed, moving with the world: unsure, held; moving the frame before: goes on moving */
    for (int had = 0; had < 2; had++) {
        scene(PAN);
        changed(row, PAN, P1_RGB, 180, 10);
        if (had) {
            for (uint T = 0; T < TN; T++)
                buf[TM_OFF + 2u * T] = packHalf2x16(vec2((float)PAN.x, (float)PAN.y)), buf[TM_OFF + 2u * T + 1u] = TS_MOVING;
            tags[UIMO_TAG + 6] = seq - 1u;
        }
        half(0, 1);
        const Tiles mv = tiles(row, TS_MOVING, PAN), un = tiles(row, TS_UNSURE, PAN);
        EXPECT(mv.in_state == (had ? 10 : 0) && un.in_state == (had ? 0 : 10) && mv.off == 0.0f &&
               tags[UIMO_TAG + 7] == (had ? 10u : 0u) && tags[UIMO_TAG + 4] == (had ? 0u : 10u) && tags[UIMO_TAG + 2] == (had ? 10u : 0u),
               "18 %% changed, moving before %d: %d tiles moving, %d unsure; rescued %u unsure %u moving %u", had, mv.in_state,
               un.in_state, tags[UIMO_TAG + 7], tags[UIMO_TAG + 4], tags[UIMO_TAG + 2]);
        half(1, 1);
        EXPECT(tiles(row, TS_MOVING, PAN).in_state == (had ? 10 : 0) && lists_wrong(1) == 0u, "after half 1: %d tiles moving, %u "
               "lists wrong", tiles(row, TS_MOVING, PAN).in_state, lists_wrong(1));
        if (!had) { /* held: the added frame has the row at its place in B */
            resolve(FLAGS | F_UI_MOVE, 1, 0);
            int at_b = 0, ui = 0;
            for (int y = row.y0; y < row.y1; y++)
                for (int x = row.x0; x < row.x1; x++)
                    ui += bit(MASK_B, x, y), at_b += bit(MASK_B, x, y) && is_rgb(out_at(x, y), P1_RGB);
            EXPECT(ui > 6000 && at_b == ui, "unsure tiles: %d of %d UI pixels held at their place in B", at_b, ui);
        }
    }
    /* the first tile column alone changed, 14 % of B's pixels around the first tile and 10 % around the second: half 0
     * leaves the first tile unsure, half 1 gives it its neighbour's motion */
    scene(PAN);
    changed(row, PAN, P1_RGB, 250, 1);
    half(0, 1);
    EXPECT(tile_state(16, 16) == TS_UNSURE && tiles(row, TS_MOVING, PAN).in_state == 9 && tags[UIMO_TAG + 4] == 1u &&
           tags[UIMO_TAG + 2] == 9u, "one column changed: the first tile %u, %d tiles moving; unsure %u moving %u", tile_state(16, 16),
           tiles(row, TS_MOVING, PAN).in_state, tags[UIMO_TAG + 4], tags[UIMO_TAG + 2]);
    half(1, 1);
    const Tiles all = tiles(row, TS_MOVING, PAN);
    EXPECT(all.in_state == 10 && all.off == 0.0f && tags[UIMO_TAG + 4] == 0u && tags[UIMO_TAG + 2] == 10u && tags[UIMO_TAG + 7] == 1u &&
           lists_wrong(1) == 0u, "after half 1: %d tiles moving, %.3f off; unsure %u moving %u rescued %u; %u lists wrong", all.in_state,
           (double)all.off, tags[UIMO_TAG + 4], tags[UIMO_TAG + 2], tags[UIMO_TAG + 7], lists_wrong(1));

    /* twice as good as no motion: a still panel of a pattern that repeats every 8 x 6 px, so that the world's motion
     * (24, 6) lays it on itself. In one tile 4 pixels more that do move by it (in A, and 24, 6 on in B) and 12 in B
     * alone: no motion leaves 20 pixels unexplained, the world's 12 - under 1/8, but not half of 20. Held: the nine
     * tiles that see those pixels unsure, with no motion; the rest of the panel still */
    static const Box panel = { 256, 224, 576, 480 }; /* past every side of the nine tiles' windows by 32 px and more */
    const vec4 c((float)HUD_RGB[0] / 255.0f, (float)HUD_RGB[1] / 255.0f, (float)HUD_RGB[2] / 255.0f, 1.0f);
    scene(PAN);
    for (int y = panel.y0; y < panel.y1; y++)
        for (int x = panel.x0; x < panel.x1; x++)
            if ((((x >> 2) + y / 3) & 1) == 0) {
                fa[(size_t)y * OW + x] = fb[(size_t)y * OW + x] = c;
                set_bit(MASK_A, x, y), set_bit(MASK_A + MN, x, y), set_bit(MASK_B, x, y), set_bit(MASK_B + MN, x, y);
            }
    int with = 0, alone = 0;
    for (int y = 320; y < 326; y++) /* tile 12, 10: 384, 320 */
        for (int x = 384; x < 392; x++)
            if ((((x >> 2) + y / 3) & 1) != 0 && with < 4) {
                fa[(size_t)y * OW + x] = fb[(size_t)(y + PAN.y) * OW + x + PAN.x] = c;
                set_bit(MASK_A, x, y), set_bit(MASK_A + MN, x, y);
                set_bit(MASK_B, x + PAN.x, y + PAN.y), set_bit(MASK_B + MN, x + PAN.x, y + PAN.y);
                with++;
            }
    for (int y = 336; y < 352; y++)
        for (int x = 384; x < 416; x++)
            if ((((x >> 2) + y / 3) & 1) != 0 && alone < 12) {
                fb[(size_t)y * OW + x] = c;
                set_bit(MASK_B, x, y), set_bit(MASK_B + MN, x, y);
                alone++;
            }
    half(0, 1);
    half(1, 1);
    const Tiles around = tiles(Box{ 352, 288, 448, 384 }, TS_UNSURE, Vec{ 0, 0 }), still = tiles(panel, TS_STILL, Vec{ 0, 0 });
    uint unsure_moved = 0;
    for (uint T = 0; T < TN; T++)
        unsure_moved += buf[TM_OFF + 2u * T + 1u] == TS_UNSURE && buf[TM_OFF + 2u * T] != 0u;
    EXPECT(with == 4 && alone == 12 && around.n == 9 && around.in_state == 9 && still.n == 80 && still.in_state == 71 &&
           tags[UIMO_TAG + 2] == 0u && tags[UIMO_TAG + 4] == 9u && unsure_moved == 0u,
           "the panel: %d of %d tiles around the changed pixels unsure (%u with a motion), %d of %d still; moving %u unsure %u",
           around.in_state, around.n, unsure_moved, still.in_state, still.n, tags[UIMO_TAG + 2], tags[UIMO_TAG + 4]);
}

/* The compass's and the minimap's places (his fixed_hud): a tile of UI there is held whatever it fits, the next tile
 * outside moves. One tile of UI each, moving with the world: the zones' corner tiles inside, the tiles next to them
 * outside */
static void test_zones()
{
    static const struct { int tx, ty, in; } tile[10] = {
        { 41, 2, 1 }, { 78, 5, 1 }, { 40, 4, 0 }, { 79, 1, 0 }, { 60, 6, 0 },  /* the compass: x 1312..2527, y 0..191 */
        { 22, 53, 1 }, { 0, 67, 1 }, { 23, 55, 0 }, { 10, 52, 0 }, { 30, 67, 0 } }; /* the minimap: x 0..735, y 1696.. */
    scene(PAN);
    for (int i = 0; i < 10; i++)
        element(Box{ tile[i].tx * 32, tile[i].ty * 32, tile[i].tx * 32 + 32, min(tile[i].ty * 32 + 32, OH) }, PAN, P1_RGB);
    half(0, 1);
    half(1, 1);
    for (int i = 0; i < 10; i++) {
        const uint state = tile_state(tile[i].tx, tile[i].ty);
        const vec2 d = tile_d(tile[i].tx, tile[i].ty);
        EXPECT(state == (tile[i].in ? TS_STILL : TS_MOVING) && (tile[i].in || (d.x == (float)PAN.x && d.y == (float)PAN.y)),
               "tile %d, %d (%s the zone): state %u, motion %.2f, %.2f", tile[i].tx, tile[i].ty, tile[i].in ? "in" : "outside",
               state, (double)d.x, (double)d.y);
    }
    EXPECT(tags[UIMO_TAG + 3] == 10u && tags[UIMO_TAG + 2] == 6u && lists_wrong(1) == 0u, "tiles with UI %u, moving %u, %u lists wrong",
           tags[UIMO_TAG + 3], tags[UIMO_TAG + 2], lists_wrong(1));
}

/* NG's own (dev issue 6): with the Large minimap panel (hud.comp's answer in tags 3, bit 2, for this frame or the one
 * before) the minimap's place is the Large panel's box, x < 950 and y > 1560; without the bit, or with an answer two
 * frames old, the Default one as in test_zones */
static void test_zones_large()
{
    static const struct { int tx, ty, in_large, in_default; } tile[7] = {
        { 29, 49, 1, 0 }, { 28, 50, 1, 0 }, { 22, 53, 1, 1 }, { 0, 67, 1, 1 }, /* x 0..959, y 1568.. */
        { 30, 49, 0, 0 }, { 29, 48, 0, 0 }, { 40, 60, 0, 0 } };
    for (int mode = 0; mode < 4; mode++) { /* Large this frame, Large the frame before, Default, Large two frames ago */
        scene(PAN);
        for (int i = 0; i < 7; i++)
            element(Box{ tile[i].tx * 32, tile[i].ty * 32, tile[i].tx * 32 + 32, min(tile[i].ty * 32 + 32, OH) }, PAN, P1_RGB);
        tags[3] = ((seq - (mode == 1 ? 1u : mode == 3 ? 2u : 0u)) << 5) | 1u | (mode == 2 ? 0u : 4u);
        half(0, 1);
        half(1, 1);
        const bool large = mode < 2;
        for (int i = 0; i < 7; i++) {
            const uint state = tile_state(tile[i].tx, tile[i].ty);
            const int in = large ? tile[i].in_large : tile[i].in_default;
            EXPECT(state == (in ? TS_STILL : TS_MOVING), "mode %d, tile %d, %d (%s the minimap's box): state %u", mode, tile[i].tx,
                   tile[i].ty, in ? "in" : "outside", state);
        }
    }
}

/* ... and FSR3's resolve with it, without the exact masks (the HUD rules): the Large panel's whole rounded rectangle
 * from the nearer game frame, as the Default panel's is. The panel carries the game's mark and its map scrolls from A
 * to B; the resolve runs on the screen's lower left part */
static bool in_panel(int x, int y, bool large, float grow)
{
    const float x0 = 94.0f, y0 = large ? 1669.0f : 1797.0f, x1 = large ? 868.0f : 638.0f, y1 = 2075.0f;
    const float cx = (float)x + 0.5f, cy = (float)y + 0.5f;
    const float dx = cx < x0 ? x0 - cx : cx > x1 ? cx - x1 : 0.0f, dy = cy < y0 ? y0 - cy : cy > y1 ? cy - y1 : 0.0f;
    return dx * dx + dy * dy <= (30.5f + grow) * (30.5f + grow);
}
static void test_large_panel()
{
    const int X1 = 1200, Y0 = 1400;
    std::vector<uint8_t> pic[2];
    int panel = 0, beyond = 0, off[2] = { 0, 0 }, beyond_off[2] = { 0, 0 }, default_off[2] = { 0, 0 }, far = 0;
    for (int large = 0; large < 2; large++) {
        scene(PAN);
        for (int y = Y0; y < OH; y++)
            for (int x = 0; x < X1; x++) {
                if (!in_panel(x, y, true, 0.0f))
                    continue;
                for (int k = 0; k < 2; k++) {
                    const float v = (float)(60u + hash2((x + 9 * k) >> 3, (y - 6 * k) >> 3) % 150u) / 255.0f;
                    (k ? fb : fa)[(size_t)y * OW + x] = vec4(v, v, v, 1.0f);
                }
            }
        tags[3] = (seq << 5) | 1u | (large ? 4u : 0u); /* hud.comp's answer: the minimap up, Default or Large */
        Fsr3Block b = block(F_HUD | F_HUD_EXTRA | F_FILL_FIX | F_ACTIVE | F_B_PREPPED, 0, 0.5f);
        b.w = (uint)OW, b.h = (uint)OH, b.ui = 0u;
        Env env = env_of(b);
        pic[large].assign((size_t)OW * OH * 4, 0);
        env.outImg = image2D{ pic[large].data(), OW, OH };
        env.y0 = Y0;
        pass_resolve::run(env, X1, OH);
        for (int y = Y0; y < OH; y++)
            for (int x = 0; x < X1; x++) {
                if (!in_panel(x, y, true, -1.0f))
                    continue;
                const uint8_t *o = &pic[large][4 * ((size_t)y * OW + x)];
                const vec4 n = fb[(size_t)y * OW + x]; /* t = 1/2: the nearer frame is B */
                const bool is_off = o[0] != (uint8_t)(n.x * 255.0f + 0.5f) || o[1] != (uint8_t)(n.y * 255.0f + 0.5f) ||
                                    o[2] != (uint8_t)(n.z * 255.0f + 0.5f);
                const bool in_default = in_panel(x, y, false, -1.0f), is_beyond = !in_panel(x, y, false, 110.0f);
                panel += large, beyond += large && is_beyond;
                off[large] += is_off, beyond_off[large] += is_off && is_beyond, default_off[large] += is_off && in_default;
            }
    }
    for (int y = Y0; y < OH; y++) /* far from the Large panel and its rings (110 px) nothing changes */
        for (int x = 0; x < X1; x++)
            far += !in_panel(x, y, true, 150.0f) && memcmp(&pic[0][4 * ((size_t)y * OW + x)], &pic[1][4 * ((size_t)y * OW + x)], 4) != 0;
    EXPECT(panel > 350000 && off[1] == 0, "the Large panel: %d of %d pixels not the nearer frame's", off[1], panel);
    EXPECT(default_off[0] == 0 && far == 0, "by the Default rectangle: %d pixels of the Default panel off; %d pixels far from "
           "the panel changed with the Large one", default_off[0], far);
    printf("  fsr3 resolve, the Large minimap panel: %d px, off the nearer frame %d with the Large rectangle, %d by the Default "
           "one (%d of the %d beyond its rings)\n", panel, off[1], off[0], beyond_off[0], beyond);
}

/* NG's own (ps5-mvfg has no rule for it): the phone box without the exact masks. The resolve throws out a sample that
 * lands in the box (the panel is frosted glass: its pixels follow the blurred world, so no still test finds them) and
 * holds a pixel whose two samples both do. A pixel of the box with one sample inside and the other outside it, a band
 * as wide as the motion along the box's edges, kept the outside one: the sharp world drawn into the panel. It is the
 * nearer game frame's too. The panel here: the world's mean over 128 px, no mark; the phone's votes say it is up */
static const Box PHONE = { 2990, 1560, 3780, 2112 }; /* fi_resolve.comp in_panel */
static bool in_phone(int x, int y) { return x >= PHONE.x0 && x < PHONE.x1 && y >= PHONE.y0 && y < PHONE.y1; }
static vec4 frost_px(int x, int y)
{
    float sum = 0.0f;
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++)
            sum += world_px(x + 16 * i - 56, y + 16 * j - 56).x;
    return vec4(sum / 64.0f, sum / 64.0f, sum / 64.0f, 0.0f);
}
static void test_phone_box()
{
    const int X0 = 2880, Y0 = 1472, X1 = OW, Y1 = OH;
    scene(PAN);
    for (int y = PHONE.y0; y < PHONE.y1; y++)
        for (int x = PHONE.x0; x < PHONE.x1; x++) {
            fa[(size_t)y * OW + x] = frost_px(x, y);
            fb[(size_t)y * OW + x] = frost_px(x - PAN.x, y - PAN.y);
        }
    tags[3] = seq << 5;              /* hud.comp's answer for this frame: no minimap, no compass */
    tags[7] = 60u | 30u << 16;       /* the phone's votes (element_up: 40 and 16) */
    Fsr3Block b = block(F_HUD | F_HUD_EXTRA | F_FILL_FIX | F_ACTIVE | F_B_PREPPED, 0, 0.5f);
    b.w = (uint)OW, b.h = (uint)OH, b.ui = 0u;
    Env env = env_of(b);
    std::vector<uint8_t> pic((size_t)OW * OH * 4, 0);
    env.outImg = image2D{ pic.data(), OW, OH };
    env.x0 = X0, env.y0 = Y0;
    pass_resolve::run(env, X1, Y1);
    /* t = 1/2: A's sample is half the motion before the pixel, B's half after it, and the nearer frame is B */
    int band = 0, band_off = 0, band_far = 0, inner = 0, inner_off = 0, beside = 0, beside_moved = 0;
    for (int y = Y0; y < Y1; y++)
        for (int x = X0; x < X1; x++) {
            const uint8_t *o = &pic[4 * ((size_t)y * OW + x)];
            const vec4 n = fb[(size_t)y * OW + x];
            const int want = (int)(n.x * 255.0f + 0.5f);
            const bool is_off = o[0] != want || o[1] != want || o[2] != want;
            const bool a_in = in_phone(x - PAN.x / 2, y - PAN.y / 2), b_in = in_phone(x + PAN.x / 2, y + PAN.y / 2);
            if (in_phone(x, y) && a_in != b_in)
                band++, band_off += is_off, band_far += (int)o[0] - want > 12 || want - (int)o[0] > 12;
            else if (in_phone(x, y))
                inner++, inner_off += is_off;
            else if (!a_in && !b_in && !in_phone(x - 2 * PAN.x, y - 2 * PAN.y) && !in_phone(x + 2 * PAN.x, y + 2 * PAN.y))
                beside++, beside_moved += is_off;
        }
    EXPECT(band > 15000 && band_off == 0, "the phone box, one sample from outside it: %d of %d pixels not the nearer frame's "
           "(%d of them more than 12 off)", band_off, band, band_far);
    EXPECT(inner > 400000 && inner_off == 0, "the phone box, both samples inside: %d of %d pixels not the nearer frame's",
           inner_off, inner);
    /* beside the box the world is still drawn at its place at the added frame's time, not held */
    EXPECT(beside > 100000 && beside_moved * 2 > beside, "beside the phone box: %d of %d pixels not the nearer frame's",
           beside_moved, beside);
    printf("  fsr3 resolve, the phone box: its band of one outside sample %d px, off the nearer frame %d (%d by more than 12); "
           "inside %d px, off %d; beside it %d px, %d drawn moved\n", band, band_off, band_far, inner, inner_off, beside,
           beside_moved);
}

/* the numbers the pass shares with the resolve, core/ui.c's buffer and core/fsr3.c's plan */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return nullptr;
    static char tmp[1 << 20];
    const size_t n = fread(tmp, 1, sizeof tmp - 1, f);
    fclose(f);
    tmp[n] = 0;
    char *copy = (char *)malloc(n + 1);
    memcpy(copy, tmp, n + 1);
    return copy;
}
static void test_shared(char **argv)
{
    char *m = slurp(argv[1]), *r = slurp(argv[2]), *u = slurp(argv[3]), *c = slurp(argv[4]), *f = slurp(argv[5]);
    EXPECT(m && r && u && c && f, "cannot read one of the five files");
    if (!m || !r || !u || !c || !f)
        return;
    /* the buffer's layout: the pass, the resolve, MOTION's shaders (ng_ui.glsl) and core/ui.c, which sizes it */
    EXPECT(strstr(m, "const uint OW = 3840u, OH = 2160u, MW = OW / 32u, MN = MW * OH;") && strstr(m, "const uint SAMP_OFF = 6u * MN;") &&
           strstr(m, "const uint TX = 120u, TY = 68u, TN = TX * TY, TL_K = 8u;") &&
           strstr(m, "const uint TM_OFF = SAMP_OFF + 3u * 4096u, TL_OFF = TM_OFF + 2u * TN;") &&
           strstr(m, "const uint UIMO_TAG = 22u, TL_NONE = 0xffffffffu, TS_NONE = 0u, TS_STILL = 1u, TS_MOVING = 2u, TS_UNSURE = 3u;"),
           "uimotion.comp lays the buffer out differently");
    EXPECT(strstr(u, "const uint OW = 3840u, OH = 2160u, MW = OW / 32u, MN = MW * OH;") && strstr(u, "const uint SAMP_OFF = 6u * MN;") &&
           strstr(u, "const uint TX = 120u, TY = 68u, TN = TX * TY, TL_K = 8u;") &&
           strstr(u, "const uint TM_OFF = SAMP_OFF + 3u * 4096u, TL_OFF = TM_OFF + 2u * TN;") &&
           strstr(u, "const uint UI_WORDS = TL_OFF + 3u * TN * TL_K;"), "ng_ui.glsl lays the buffer out differently");
    EXPECT(strstr(r, "const uint UI_OW = 3840u, UI_OH = 2160u, UI_MW = UI_OW / 32u, UI_MN = UI_MW * UI_OH, UIM_TAG = 16u;") &&
           strstr(r, "const uint UIMO_TX = 120u, UIMO_TN = UIMO_TX * 68u, UIMO_TM = 6u * UI_MN + 3u * 4096u, UIMO_TL = UIMO_TM + 2u * UIMO_TN,") &&
           strstr(r, "UIMO_K = 8u, UIMO_TAG = 22u, UIMO_NONE = 0xffffffffu, UIMO_MOVING = 2u;") &&
           strstr(r, "if (exact && (pc.flags & 16384u) != 0u && tags.tag[UIMO_TAG] == pc.seq)") &&
           strstr(r, "masks.w[UIMO_TL + (min(pc.dir, 1u) * UIMO_TN + D) * UIMO_K + k]") &&
           strstr(r, "masks.w[UIMO_TL + (2u * UIMO_TN + D) * UIMO_K + k]"), "fi_resolve.comp reads the tiles differently");
    EXPECT(strstr(c, "#define TN        (120u * 68u)") && strstr(c, "#define TM_OFF    (SAMP_OFF + 3u * 4096u)") &&
           strstr(c, "#define TL_OFF    (TM_OFF + 2u * TN)") && strstr(c, "#define BUF_WORDS (TL_OFF + 3u * TN * 8u)") &&
           strstr(c, "m->at = (uint64_t)(uintptr_t)buf, m->bytes = (uint64_t)BUF_WORDS * 4;") &&
           strstr(c, "m->motion = (flags & UI_MOTION) != 0;"), "core/ui.c sizes or hands out the buffer differently");
    /* core/fsr3.c: one invocation a tile whatever the frame, each half behind a barrier, the pass only in a frame
     * core/ui.c marks, bit 14 for the resolves after it; the tags' start values; the plan's room */
    EXPECT(strstr(f, "#define UIMO_TX 120u") && strstr(f, "#define UIMO_TY 68u") &&
           strstr(f, "uint8_t *t = add(shader, pc, ng_groups(UIMO_TX, 8), ng_groups(UIMO_TY, 8), 1);") &&
           strstr(f, "ng_desc_storage_buffer(entry, masks.at, (uint32_t)masks.bytes);\n    put_entry(t, shader, 1, entry, 16);\n"
                     "    bind_read(t, shader, 2, &dm[slot], NG_NEAREST);\n    bind_buffer(t, shader, 3, tags_at, TAGS_BYTES);") &&
           strstr(f, "        if (masks.motion) {\n            pc.dir = gens, pc.t = t0;\n            add_uimo(&pc, 0, slot);\n"
                     "            add_uimo(&pc, 1, slot);\n            pc.flags |= F_UI_MOVE;\n        }") &&
           strstr(f, "#define F_UI_MOVE    16384u") && strstr(f, "masks.flags = 0, masks.motion = 0;"),
           "core/fsr3.c plans or binds UI motion differently");
    EXPECT(strstr(f, "(i >= 23 && i <= 30 && i != 28)") && strstr(f, "#define TAGS_BYTES 1024u") &&
           strstr(f, "#define PLAN_PASSES (38u + 2u + 2u)") && strstr(f, "#define PLAN_MAX 48u") &&
           strstr(f, "_Static_assert(PLAN_PASSES < PLAN_MAX, \"a frame's passes do not fit the plan\");"),
           "core/fsr3.c starts the counters or sizes the plan differently");
    /* the second added frame's time in the pass is core/fsr3.c's t1, to the bit (the lists are for the resolve's t) */
    const float two_thirds = 2.0 / 3.0;
    EXPECT(strstr(m, "(h == 0u ? pc.t : 2.0 / 3.0)") && strstr(f, "t1 = 2.0f / 3.0f;") && two_thirds == 2.0f / 3.0f,
           "the second added frame's time");
    EXPECT(BUF_WORDS == 1779648u && TM_OFF == 1567488u && TL_OFF == 1583808u, "the buffer: %u words, tiles at %u, lists at %u",
           BUF_WORDS, TM_OFF, TL_OFF);
    free(m), free(r), free(u), free(c), free(f);
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        printf("usage: fsr3_uimo_test <uimotion.comp> <fi_resolve.comp> <ng_ui.glsl> <core/ui.c> <core/fsr3.c>\n");
        return 2;
    }
    test_scene();
    test_two();
    test_protocol();
    test_bounds();
    test_edges();
    test_fit();
    test_zones();
    test_zones_large();
    test_large_panel();
    test_phone_box();
    test_shared(argv);
    if (fails) {
        printf("fsr3_uimo_test: %d failed\n", fails);
        return 1;
    }
    printf("ok fsr3_uimo_test\n");
    return 0;
}
