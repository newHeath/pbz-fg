/* chase_scene.hpp - issue #7's scene for the host tests: the chase camera behind a car at speed, over road with
 * texture, the car's shadow fixed on the screen (tests/host/motion_test.cpp scene 9 describes it and where its
 * numbers come from; tests/host/fsr3_shadow_test.cpp runs FSR3's resolve on it).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A 3840 x 2160 screen. One copy of the scene for both generators: the frames' pixels (chase_rgb) and the game's
 * motion and depth at a point of the screen (chase_vectors). Include after glsl.hpp. */
#ifndef CHASE_SCENE_HPP
#define CHASE_SCENE_HPP

#include "glsl.hpp"

using namespace glsl;

/* a smooth noise of the world (value noise on a 16-unit grid), 0..1 */
static inline float hash(int x, int y)
{
    uint h = (uint)x * 374761393u + (uint)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xffffu) / 65535.0f;
}
static inline float noise(float x, float y)
{
    const int ix = (int)floor(x / 16.0f), iy = (int)floor(y / 16.0f);
    const float fx = x / 16.0f - (float)ix, fy = y / 16.0f - (float)iy;
    const float a = hash(ix, iy), b = hash(ix + 1, iy), c = hash(ix, iy + 1), d = hash(ix + 1, iy + 1);
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    return mix(mix(a, b, sx), mix(c, d, sx), sy);
}

static const double K_F = 2316.0, K_CAM = 1.8, K_H0 = 980.0, K_CX = 1920.0, K_CAR_Z = 6.3;
static const double K_STEP = 55.0 * 0.0317; /* metres a game frame */
/* the car's half width in metres: 1.0 unless a scene says otherwise */
static double chase_car_half = 1.0;
/* the road: sunlit concrete (luma 200, its texture's sd 15) unless a scene says otherwise. `chase_asphalt`: 104 darker
 * with 0.6 of the texture - luma 96, sd 9, the car's shadow near 28: the levels of the owner's HDR capture of 2026-12-13
 * taken back to sRGB (lit road at PQ code 111 of 255, the shadow at 61). The texture's share is the most that keeps
 * the darkest road (50) above half the road's level and the lightest shadow (37) below it, as on the concrete */
static bool chase_asphalt = false;
/* `chase_coarse`: asphalt with a coarse aggregate, the texture's contrast of the owner's HDR capture of 2026-12-13 (lit
 * road: PQ codes 135 to 147 from place to place, sd 8 to 10 in a 1920 x 1080 copy of the 4K picture, so more at 4K; the
 * shadow 49 to 61). The concrete's noise pushed to two levels, as light stones in dark binder are: sRGB codes 113 to 243
 * around 178, which chase_pq puts at PQ codes 119 to 163, sd about 12; the shadow at 0.13 of the code (15 to 32: PQ
 * codes 45 to 66). In PQ codes a place of this road changes by more than 24 from one game frame to the next on about a
 * fifth of its pixels, as the concrete does in sRGB's codes and as neither of the other roads does in PQ codes */
static bool chase_coarse = false;
static inline float chase_level() { return chase_coarse ? 178.0f : chase_asphalt ? 96.0f : 200.0f; }
/* `chase_night`: the road at this share of its light, 1 unless a scene says otherwise (0.15: a road at night, the
 * coarse one at codes 17 to 36) */
static float chase_night = 1.0f;
/* `chase_diffuser`: the car's rear as a sports car has it (the owner's captures of 2026-12-13, dev issue #7's dark
 * blocks under the bumper; motion_test's scene 9b). Its lower edge is 0.25 m above the road, so the road under the car
 * shows below it, and the shadow reaches from 5.2 m to 10.8 m: under the car and behind it, at K_DIFF_SHADE of the
 * light (the 8-bit capture: lit road about 160 of 255, the shadow 18 to 24). The car's lowest 0.35 m are the diffuser,
 * near black (K_DIFF; the capture: 8 to 12), with four fins that reach 0.08 m further down and two tunnels between
 * them, 0.6 m deeper than the car's rear face */
static bool chase_diffuser = false;
static const double K_LIP = 0.25, K_DIFF_UP = 0.35, K_FIN = 0.08, K_TUNNEL = 0.6;
static const float K_DIFF = 10.0f, K_DIFF_SHADE = 0.12f;
/* the screen row of a height above the road at the car's rear face */
static inline double chase_row(double up) { return K_H0 + K_F * (K_CAM - up) / K_CAR_Z; }
static inline bool chase_fin(double x)
{
    const double X = __builtin_fabs(x - K_CX) * K_CAR_Z / K_F;
    return __builtin_fabs(X - 0.25) < 0.012 || __builtin_fabs(X - 0.62) < 0.012;
}
static inline bool chase_tunnel(double x, double y)
{
    const double X = __builtin_fabs(x - K_CX) * K_CAR_Z / K_F;
    return chase_diffuser && X > 0.30 && X < 0.57 && y >= chase_row(K_LIP + 0.22) && y < chase_row(K_LIP);
}
static inline bool chase_car(double x, double y)
{
    const double low = !chase_diffuser ? K_H0 + K_F * K_CAM / K_CAR_Z : chase_row(chase_fin(x) ? K_LIP - K_FIN : K_LIP);
    return __builtin_fabs(x - K_CX) < chase_car_half * K_F / K_CAR_Z && y >= 1140.0 && y < low;
}
/* chase_diffuser: the contact shadow, the share of the shadow's light left on the road under the car: K_CONTACT down
 * to K_CONTACT_PX below the car's lower edge (the fins' where a fin is), then rising evenly to all of it at three
 * times that. The capture (V-sdr-hf8-2, 1080 rows, the columns beside the plate): 13 to 16 for some 40 rows under the
 * bumper, then 2.3 more every 10 rows up to 30 at the shadow's end, 100 rows below the bumper; the shadow's texture
 * there, each row's mean taken out, is sd 2.0 at level 22, the share of the level the lit road's has (14 at 140; this
 * scene's: 15 at 200). It stays with the car on the screen, as the shadow does, and the road's vectors do not describe
 * it */
static const float K_CONTACT = 0.5f;
static const double K_CONTACT_PX = 70.0;
/* `chase_steep` (with chase_diffuser): the profile of the owner's second set of 8-bit captures of 2026-12-13 (W-hf24-01
 * and W-hf8-10, 1080 rows, the columns beside the plate; lit road 190 to 200). The road under the bumper is at 14 to 16
 * for some 35 rows, then 0.33 more a row (0.27 to 0.33 from capture to capture) up to 38 to 43 at the shadow's end, 110
 * to 130 rows below the bumper: twice the slope of the first profile above, and the shadow's far end at 40, not 24.
 * Here: the shadow at K_STEEP_SHADE of the light (40), under the car's lower edge K_STEEP of that (15) for 70 px, then
 * rising evenly to all of it 230 px below the edge (0.16 a pixel of 2160 rows), where this scene's shadow ends.
 * `chase_rear`: the level of the car's lowest 0.35 m, K_DIFF unless a scene says otherwise. In the captures in debug
 * view 19 with hold_fix 24 (W-hf24-v19-0, behind exhaust smoke, and W-hf24-v19-1, at night) the car right above the
 * road is at 24 to 25, as light as the road under it, not the first captures' black diffuser */
static bool chase_steep = false;
static float chase_rear = K_DIFF;
static const float K_STEEP_SHADE = 0.20f, K_STEEP = 0.375f;
static const double K_STEEP_END = 230.0;
static inline float chase_shade() { return chase_steep ? K_STEEP_SHADE : K_DIFF_SHADE; }
static inline float chase_contact(double x, double y)
{
    if (!chase_diffuser || __builtin_fabs(x - K_CX) >= chase_car_half * K_F / K_CAR_Z)
        return 1.0f;
    const double px = y - chase_row(chase_fin(x) ? K_LIP - K_FIN : K_LIP), d = px / K_CONTACT_PX;
    if (chase_steep)
        return px < K_CONTACT_PX ? K_STEEP : px < K_STEEP_END ? K_STEEP + (1.0f - K_STEEP) * (float)((px - K_CONTACT_PX) / (K_STEEP_END - K_CONTACT_PX)) : 1.0f;
    return d < 1.0 ? K_CONTACT : d < 3.0 ? K_CONTACT + (1.0f - K_CONTACT) * (float)(d - 1.0) / 2.0f : 1.0f;
}
/* the shadow on the ground: 2.2 m across, from 5.2 to 6.4 m, rounded (chase_diffuser: to 10.8 m) */
static inline bool chase_shadow(double x, double y)
{
    const double z = K_F * K_CAM / (y - K_H0), X = (x - K_CX) * z / K_F;
    const double u = (X - 0.25) / 1.1, v = chase_diffuser ? (z - 8.0) / 2.8 : (z - 5.8) / 0.6;
    return u * u * u * u + v * v * v * v <= 1.0;
}
/* value noise of the world, -1..1, features of `cell` metres; seed: one lattice per octave */
static inline double world_noise(double X, double Z, double cell, int seed)
{
    const double x = X / cell, z = Z / cell;
    const double fx0 = __builtin_floor(x), fz0 = __builtin_floor(z);
    const int ix = (int)fx0 + seed * 7919, iz = (int)fz0 - seed * 104729;
    double fx = x - fx0, fz = z - fz0;
    fx = fx * fx * (3 - 2 * fx), fz = fz * fz * (3 - 2 * fz);
    const double a = hash(ix, iz), b = hash(ix + 1, iz), c = hash(ix, iz + 1), d = hash(ix + 1, iz + 1);
    return 2.0 * ((a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz) - 1.0;
}
/* the road's luma offset at a point of the world */
static inline double road_at(double X, double Z)
{
    const double n1 = world_noise(X, Z, 0.015, 1), n2 = world_noise(X, Z, 0.04, 2), n3 = world_noise(X, Z, 0.09, 3);
    const double grain = hash((int)__builtin_floor(X / 0.003) + 5003, (int)__builtin_floor(Z / 0.003)) * 2.0 - 1.0;
    double l = 12.0 * n1 + 14.0 * n2 + 9.0 * n3 + 6.0 * grain;
    const double s = world_noise(X, Z, 0.06, 4); /* blotches: stains and oil, 30 darker */
    if (s > 0.35)
        l -= 36.0 * (s > 0.6 ? 1.0 : (s - 0.35) / 0.25);
    return l;
}
/* chase_coarse: the concrete's offset over this is one of the two levels (the clamp in chase_road) */
static const double K_COARSE = 22.0;
/* the road at the shown pixel, the camera n game frames on from A: four taps down the pixel's length of road (the
 * texture filter) */
static inline float chase_road(int x, int y, double n)
{
    double sum = 0.0;
    for (int k = 0; k < 4; k++) {
        const double z = K_F * K_CAM / ((double)y + 0.125 + 0.25 * k - K_H0), X = ((double)x + 0.5 - K_CX) * z / K_F;
        const double l = road_at(X, z + n * K_STEP);
        sum += chase_coarse ? 65.0 * __builtin_fmax(-1.0, __builtin_fmin(1.0, l / K_COARSE)) : l;
    }
    return (float)(sum / 4.0);
}
/* the game frame's pixel n game frames on from A, 0..255 a channel, with or without the car and its shadow */
static inline void chase_rgb(int x, int y, double n, bool car, bool shadow, float rgb[3])
{
    float r, g, b;
    if (car && chase_car(x + 0.5, y + 0.5)) {
        r = 20 + 30 * noise((float)x * 3, (float)y * 3), g = 30, b = 70;
        if (chase_diffuser && y + 0.5 >= chase_row(K_LIP + K_DIFF_UP)) /* (a little grain: 9 to 11) */
            r = g = b = chase_rear - 1.0f + 2.0f * noise((float)x * 3, (float)y * 3);
    } else if (y <= (int)K_H0) {
        r = 150, g = 185, b = 225; /* the sky */
    } else {
        float l = chase_road(x, y, n);
        r = 213, g = 205, b = 187; /* sunlit concrete: luma 200 */
        if (chase_coarse)
            r = g = b = 178;
        else if (chase_asphalt)
            l *= 0.6f, r -= 104, g -= 104, b -= 104;
        r += l, g += l, b += l;
        r *= chase_night, g *= chase_night, b *= chase_night;
        if (car && shadow && chase_shadow(x + 0.5, y + 0.5)) {
            const float dark = (chase_coarse ? 0.13f : chase_diffuser ? chase_shade() : 0.3f) * chase_contact(x + 0.5, y + 0.5);
            r *= dark, g *= dark, b *= dark;
        }
    }
    rgb[0] = r, rgb[1] = g, rgb[2] = b;
}
/* the game's motion (render pixels of a render s times smaller than the screen; where the point was a game frame
 * before, minus where it is) and depth at the screen point (X0, Y0); `step` metres of road a game frame */
static inline void chase_vectors(double X0, double Y0, double s, bool car, float m[2], float *d, double step = K_STEP)
{
    m[0] = m[1] = 0.0f, *d = 0.0f;
    if (car && chase_car(X0, Y0)) {
        *d = (float)(0.05 / (chase_tunnel(X0, Y0) ? K_CAR_Z + K_TUNNEL : K_CAR_Z));
    } else if (Y0 < K_H0 + 1.0) {
        m[0] = m[1] = -10000.0f; /* the sky: the game's no-motion vector, depth 0 */
    } else { /* the ground: where this point was a game frame before */
        const double z = K_F * K_CAM / (Y0 - K_H0), zA = z + step;
        m[0] = (float)((K_CX + (X0 - K_CX) * z / zA - X0) / s), m[1] = (float)((K_H0 + K_F * K_CAM / zA - Y0) / s);
        *d = (float)(0.05 / z);
    }
}

/* The scene in 10-bit frames, as the game shows it with HDR output (motion_test "specks10", fsr3_shadow_test "scene10").
 * A pixel of sRGB code v (0..255) has the light of sRGB's curve, with white (255) at the UI's paper white: PQ code 166
 * of 255 (shaders/motion/hdr.glsl HDR_WHITE), which ST 2084 puts at 394 nits. The frame holds that light as a PQ code
 * (chase_pq, 0..255), in 10 bits; chase_sdr is the way back, for the counts: a speck's levels are sRGB's in both. */
static inline double chase_pq_light(double code)
{
    const double p = __builtin_pow(code / 255.0, 32.0 / 2523.0);
    return 10000.0 * __builtin_pow(__builtin_fmax(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), 16384.0 / 2610.0);
}
static inline double chase_pq(double v)
{
    const double c = __builtin_fmin(__builtin_fmax(v / 255.0, 0.0), 1.0);
    const double light = chase_pq_light(166.0) * (c <= 0.04045 ? c / 12.92 : __builtin_pow((c + 0.055) / 1.055, 2.4));
    const double y = __builtin_pow(light / 10000.0, 2610.0 / 16384.0);
    return 255.0 * __builtin_pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 2523.0 / 32.0);
}
static inline double chase_sdr(double code)
{
    const double l = chase_pq_light(code) / chase_pq_light(166.0);
    return 255.0 * (l <= 0.0031308 ? 12.92 * l : 1.055 * __builtin_pow(l, 1.0 / 2.4) - 0.055);
}
/* a channel of a 10-bit frame (0..1) from its sRGB code */
static inline float chase_q10(float v) { return (float)(__builtin_nearbyint(chase_pq(v) / 255.0 * 1023.0) / 1023.0); }

#endif
