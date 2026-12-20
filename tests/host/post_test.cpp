/* post_test.cpp - POST's pass (shaders/post/sharpen.comp) run on the PC: which pixels the sharpening leaves alone.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The .comp as written, turned into C++ by tools/glsl2cpp.py: the 8-bit shader (pass_sharpen0) and its 10-bit variant
 * (pass_sharpen1, NG_HDR=1), on a made-up noisy picture every pixel of which the sharpening changes.
 * With 10-bit buffers the frame has no UI mark, and the pass leaves the minimap's box and the compass's alone by
 * their place (ps5-mvfg's post pass with the HUD always up). The minimap has two sizes; the pass takes the one the
 * generator's HUD check holds, which core/post.c hands it in its own block (NgPost.large). Before 2026-12-13 it knew
 * the Default box alone, and the part of a Large minimap beyond it was sharpened.
 * What the test proves: the shader's own choice of pixels for each size, at the PS5's three outputs; and that the
 * 8-bit shader decides by the game's mark alone, wherever the minimap is. Not the console's compiler, and not what
 * core/post.c puts into the block (tests/host/inject_test.c: the 10-bit session's "post" step).
 */
#include <cstdio>
#include <cstring>
#include <vector>

#include "glsl.hpp"
#include "ng_switches.glsl" /* the settings' fields of the frame's block (generated; shaders/common/ng_frame.glsl) */

using namespace glsl;

namespace glsl {
namespace pass_sharpen0 { void run(Env &env, int w, int h); }
namespace pass_sharpen1 { void run(Env &env, int w, int h); }
}

typedef uint32_t uint;
#include "../../shaders/common/ng_hud.glsl" /* hud_post_map: the minimap's box, as the shader has it */

static int fails;
#define EXPECT(cond, ...) \
    do { \
        if (!(cond)) { \
            printf("FAIL post_test:%d: %s: ", __LINE__, #cond); \
            printf(__VA_ARGS__); \
            printf("\n"); \
            fails++; \
        } \
    } while (0)

/* shaders/common/ng_frame.glsl's block and sharpen.comp's own (the same members: glsl2cpp's run() checks the sizes) */
struct NgFrame {
    ivec2 render_size, display_size;
    float phase;
    int reset;
    NG_SWITCH_BLOCK_FIELDS
};
struct NgPost {
    uint large;
};

/* what the pass did to the pixels of one kind of place */
struct Count {
    int px = 0, changed = 0;
};
enum { IN_DEFAULT, IN_LARGE_ONLY, IN_COMPASS, IN_REST, KINDS };

/* the kind of place of pixel (x, y) of a w x h picture: the Default minimap's box, the part of the Large one's beyond
 * it, the compass's box, the rest (3840 x 2160 places, scaled by the height as the shader does) */
static int kind_of(int x, int y, int h)
{
    const float k = 2160.0f / (float)h, qx = (float)x * k, qy = (float)y * k;
    if (hud_post_map(qx, qy, false))
        return IN_DEFAULT;
    if (hud_post_map(qx, qy, true))
        return IN_LARGE_ONLY;
    if (qx >= 1320.0f && qx < 2520.0f && qy >= 30.0f && qy < 170.0f)
        return IN_COMPASS;
    return IN_REST;
}

/* one run of the pass on a noisy w x h picture (alpha `alpha` everywhere): the picture written, the pixels changed by
 * kind */
static std::vector<uint8_t> run(bool ten, int large, int w, int h, int alpha, Count n[KINDS])
{
    std::vector<uint8_t> src((size_t)w * h * 4), dst((size_t)w * h * 4);
    uint32_t seed = 12345u;
    for (size_t i = 0; i < src.size(); i++) {
        seed = seed * 1664525u + 1013904223u;
        src[i] = i % 4 == 3 ? (uint8_t)alpha : (uint8_t)(70 + (seed >> 24) % 100);
    }
    NgFrame frame = {};
    frame.render_size = frame.display_size = ivec2(w, h);
    frame.sw_sharpen = 40;
    NgPost post = { (uint)large };
    Env env = {};
    env.NgFrame = &frame, env.NgFrame_size = sizeof frame;
    env.NgPost = &post, env.NgPost_size = sizeof post;
    env.src = image2D{ src.data(), w, h };
    env.dst = image2D{ dst.data(), w, h };
    if (ten)
        pass_sharpen1::run(env, w, h);
    else
        pass_sharpen0::run(env, w, h);
    for (int k = 0; k < KINDS; k++)
        n[k] = Count();
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            Count &c = n[kind_of(x, y, h)];
            c.px++, c.changed += memcmp(&src[4 * ((size_t)y * w + x)], &dst[4 * ((size_t)y * w + x)], 4) != 0;
        }
    return dst;
}

int main(void)
{
    static const int out[3][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
    for (int o = 0; o < 3; o++) {
        const int w = out[o][0], h = out[o][1];
        Count d[KINDS], l[KINDS], e[KINDS], m[KINDS];
        /* 10-bit, no answer or the Default panel: the Default box and the compass's left alone, the rest sharpened,
         * the part only a Large panel covers too */
        const std::vector<uint8_t> pd = run(true, 0, w, h, 255, d);
        EXPECT(d[IN_DEFAULT].px > 0 && d[IN_DEFAULT].changed == 0 && d[IN_COMPASS].px > 0 && d[IN_COMPASS].changed == 0,
               "%d x %d, 10-bit, Default: %d of %d minimap pixels changed, %d of %d compass pixels", w, h, d[IN_DEFAULT].changed,
               d[IN_DEFAULT].px, d[IN_COMPASS].changed, d[IN_COMPASS].px);
        EXPECT(d[IN_LARGE_ONLY].px > 0 && d[IN_LARGE_ONLY].changed * 10 > d[IN_LARGE_ONLY].px * 9 &&
               d[IN_REST].changed * 10 > d[IN_REST].px * 9, "%d x %d, 10-bit, Default: sharpened %d of %d pixels beyond the "
               "Default box, %d of %d of the rest", w, h, d[IN_LARGE_ONLY].changed, d[IN_LARGE_ONLY].px, d[IN_REST].changed,
               d[IN_REST].px);
        /* 10-bit, the HUD check holds the Large panel: its whole box left alone, nothing else differs */
        const std::vector<uint8_t> pl = run(true, 1, w, h, 255, l);
        EXPECT(l[IN_DEFAULT].changed == 0 && l[IN_LARGE_ONLY].changed == 0 && l[IN_COMPASS].changed == 0 &&
               l[IN_REST].changed == d[IN_REST].changed, "%d x %d, 10-bit, Large: %d + %d minimap pixels changed, %d compass "
               "pixels, %d of the rest (Default: %d)", w, h, l[IN_DEFAULT].changed, l[IN_LARGE_ONLY].changed, l[IN_COMPASS].changed,
               l[IN_REST].changed, d[IN_REST].changed);
        int other = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                other += kind_of(x, y, h) != IN_LARGE_ONLY && memcmp(&pd[4 * ((size_t)y * w + x)], &pl[4 * ((size_t)y * w + x)], 4) != 0;
        EXPECT(other == 0, "%d x %d, 10-bit: %d pixels outside the part only the Large box covers differ by the size", w, h, other);
        /* 8-bit: the game's mark alone decides, whatever the place and the block: unmarked pixels sharpened in the
         * minimap's box too, marked ones nowhere */
        run(false, 1, w, h, 0, e);
        run(false, 1, w, h, 255, m);
        for (int k = 0; k < KINDS; k++)
            EXPECT(e[k].changed * 10 > e[k].px * 9 && m[k].changed == 0, "%d x %d, 8-bit, place %d: %d of %d unmarked pixels "
                   "sharpened, %d marked ones changed", w, h, k, e[k].changed, e[k].px, m[k].changed);
        printf("  post, %d x %d, 10-bit: sharpened beyond the Default minimap box %d of %d pixels with the Default size, %d with "
               "the Large one; in the Default box %d and %d, the compass's %d and %d; 8-bit: by the mark (%d of %d there)\n", w, h,
               d[IN_LARGE_ONLY].changed, d[IN_LARGE_ONLY].px, l[IN_LARGE_ONLY].changed, d[IN_DEFAULT].changed, l[IN_DEFAULT].changed,
               d[IN_COMPASS].changed, l[IN_COMPASS].changed, e[IN_LARGE_ONLY].changed, e[IN_LARGE_ONLY].px);
    }
    if (fails) {
        printf("FAILED post_test: %d\n", fails);
        return 1;
    }
    printf("ok post_test: POST's pass on the PC (the minimap's box by its size with 10-bit buffers, the mark with 8-bit ones)\n");
    return 0;
}
