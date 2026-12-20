/* glsl.hpp - just enough GLSL for the PC to run NG's MOTION shaders as they are written (tests/host/motion_test.cpp),
 * and FSR3's HUD check (tests/host/fsr3_hud_test.cpp), UI motion and resolve (tests/host/fsr3_uimo_test.cpp).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * tools/glsl2cpp.py turns a shader's source into C++ inside namespace glsl::<pass>: its bindings become plain
 * variables (Env below fills them), main() a function run once for each invocation, in order. What the console's
 * GPU does in parallel runs one after the other here, so a pass whose invocations race on the GPU (none of MOTION's
 * results depend on such a race but the order of equal keys) gives one of the GPU's possible answers.
 * The types and functions follow the GLSL 4.50 rules the shaders use: float math in single precision, conversions
 * from float to int toward zero, round() to the nearest even, texture reads with a bilinear filter clamped to the
 * edge (NG's samplers, gpu/ng_gpu.h), rgba8 images stored as bytes.
 * No <cmath> or <cstdlib>: their abs, round and min would stand beside these at global scope.
 */
#ifndef NG_GLSL_HPP
#define NG_GLSL_HPP

#include <cstdint>
#include <cstring>

namespace glsl {

typedef unsigned int uint;

/* ---- scalar helpers ---- */
inline float abs(float x) { return __builtin_fabsf(x); }
inline int abs(int x) { return x < 0 ? -x : x; }
inline float min(float a, float b) { return b < a ? b : a; }
inline float max(float a, float b) { return a < b ? b : a; }
inline int min(int a, int b) { return b < a ? b : a; }
inline int max(int a, int b) { return a < b ? b : a; }
inline uint min(uint a, uint b) { return b < a ? b : a; }
inline uint max(uint a, uint b) { return a < b ? b : a; }
inline float clamp(float x, float a, float b) { return min(max(x, a), b); }
inline int clamp(int x, int a, int b) { return min(max(x, a), b); }
inline float floor(float x) { return __builtin_floorf(x); }
inline float fract(float x) { return x - __builtin_floorf(x); }
inline float round(float x) { return __builtin_nearbyintf(x); } /* to the nearest even, as the GPU's v_rndne */
inline float sqrt(float x) { return __builtin_sqrtf(x); }
inline float pow(float a, float b) { return __builtin_powf(a, b); }
inline float exp2(float x) { return __builtin_exp2f(x); }
inline float cos(float x) { return __builtin_cosf(x); }
inline float sin(float x) { return __builtin_sinf(x); }
inline float mix(float a, float b, float t) { return a + (b - a) * t; }
inline float smoothstep(float e0, float e1, float x)
{
    const float t = clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline bool isnan(float x) { return __builtin_isnan(x); }
inline bool isinf(float x) { return __builtin_isinf(x); }
inline uint floatBitsToUint(float f) { uint u; std::memcpy(&u, &f, 4); return u; }
inline float uintBitsToFloat(uint u) { float f; std::memcpy(&f, &u, 4); return f; }
inline uint atomicMax(uint &m, uint v) { const uint was = m; m = max(m, v); return was; }
inline uint atomicAdd(uint &m, uint v) { const uint was = m; m += v; return was; }
inline uint atomicCompSwap(uint &m, uint compare, uint v) { const uint was = m; if (was == compare) m = v; return was; }
inline int bitCount(uint v) { return __builtin_popcount(v); }

/* ---- vectors ---- */
struct vec3;
struct vec4;
struct ivec2;
struct uvec2;

struct bvec2 { bool x, y; bvec2() : x(false), y(false) {} bvec2(bool a, bool b) : x(a), y(b) {} };
struct bvec3 { bool x, y, z; bvec3(bool a, bool b, bool c) : x(a), y(b), z(c) {} };
struct bvec4 { bool x, y, z, w; bvec4(bool a, bool b, bool c, bool d) : x(a), y(b), z(c), w(d) {} };
inline bool any(bvec2 v) { return v.x || v.y; }
inline bool all(bvec2 v) { return v.x && v.y; }
inline bool any(bvec3 v) { return v.x || v.y || v.z; }
inline bool all(bvec3 v) { return v.x && v.y && v.z; }
inline bool any(bvec4 v) { return v.x || v.y || v.z || v.w; }
inline bool all(bvec4 v) { return v.x && v.y && v.z && v.w; }

struct vec2 {
    float x, y;
    vec2() : x(0), y(0) {}
    explicit vec2(float s) : x(s), y(s) {}
    vec2(float a, float b) : x(a), y(b) {}
    explicit vec2(const ivec2 &v);
    explicit vec2(const uvec2 &v);
    vec2 xy() const { return *this; }
};
struct vec3 {
    union { float x; float r; };
    union { float y; float g; };
    union { float z; float b; };
    vec3() : x(0), y(0), z(0) {}
    explicit vec3(float s) : x(s), y(s), z(s) {}
    vec3(float a, float b_, float c) : x(a), y(b_), z(c) {}
    explicit vec3(const vec4 &v);
    vec2 xy() const { return vec2(x, y); }
};
/* a swizzle that is written to: o.rgb = ..., o.rgb *= ... */
struct rgb_ref {
    float *p;
    operator vec3() const { return vec3(p[0], p[1], p[2]); }
    rgb_ref &operator=(const vec3 &v) { p[0] = v.x, p[1] = v.y, p[2] = v.z; return *this; }
    rgb_ref &operator*=(float s) { p[0] *= s, p[1] *= s, p[2] *= s; return *this; }
    rgb_ref &operator+=(const vec3 &v) { p[0] += v.x, p[1] += v.y, p[2] += v.z; return *this; }
};
struct vec4 {
    union { float x; float r; };
    union { float y; float g; };
    union { float z; float b; };
    union { float w; float a; };
    vec4() : x(0), y(0), z(0), w(0) {}
    explicit vec4(float s) : x(s), y(s), z(s), w(s) {}
    vec4(float a_, float b_, float c, float d) : x(a_), y(b_), z(c), w(d) {}
    vec4(const vec3 &v, float d) : x(v.x), y(v.y), z(v.z), w(d) {}
    vec4(const vec2 &v, float c, float d) : x(v.x), y(v.y), z(c), w(d) {}
    vec4(const vec2 &v, const vec2 &u) : x(v.x), y(v.y), z(u.x), w(u.y) {}
    vec3 rgb() const { return vec3(x, y, z); }
    rgb_ref rgb() { return rgb_ref{&x}; }
    vec3 xyz() const { return vec3(x, y, z); }
    vec2 xy() const { return vec2(x, y); }
};
inline vec3::vec3(const vec4 &v) : x(v.x), y(v.y), z(v.z) {}
struct ivec2 {
    int x, y;
    ivec2() : x(0), y(0) {}
    explicit ivec2(int s) : x(s), y(s) {}
    ivec2(int a, int b) : x(a), y(b) {}
    explicit ivec2(const vec2 &v) : x((int)v.x), y((int)v.y) {}
    explicit ivec2(const uvec2 &v);
    ivec2 xy() const { return *this; }
};
struct uvec2 {
    uint x, y;
    uvec2() : x(0), y(0) {}
    explicit uvec2(uint s) : x(s), y(s) {}
    uvec2(uint a, uint b) : x(a), y(b) {}
    explicit uvec2(const ivec2 &v) : x((uint)v.x), y((uint)v.y) {}
};
struct ivec4 {
    int x, y, z, w;
    ivec4() : x(0), y(0), z(0), w(0) {}
    ivec4(int a, int b, int c, int d) : x(a), y(b), z(c), w(d) {}
};
struct uvec3 {
    uint x, y, z;
    uvec3() : x(0), y(0), z(0) {}
    uvec3(uint a, uint b, uint c) : x(a), y(b), z(c) {}
    uvec2 xy() const { return uvec2(x, y); }
};
inline vec2::vec2(const ivec2 &v) : x((float)v.x), y((float)v.y) {}
inline vec2::vec2(const uvec2 &v) : x((float)v.x), y((float)v.y) {}
inline ivec2::ivec2(const uvec2 &v) : x((int)v.x), y((int)v.y) {}

#define NG_V2(op) \
    inline vec2 operator op(vec2 a, vec2 b) { return vec2(a.x op b.x, a.y op b.y); } \
    inline vec2 operator op(vec2 a, float s) { return vec2(a.x op s, a.y op s); } \
    inline vec2 operator op(float s, vec2 a) { return vec2(s op a.x, s op a.y); } \
    inline vec3 operator op(vec3 a, vec3 b) { return vec3(a.x op b.x, a.y op b.y, a.z op b.z); } \
    inline vec3 operator op(vec3 a, float s) { return vec3(a.x op s, a.y op s, a.z op s); } \
    inline vec3 operator op(float s, vec3 a) { return vec3(s op a.x, s op a.y, s op a.z); } \
    inline vec4 operator op(vec4 a, vec4 b) { return vec4(a.x op b.x, a.y op b.y, a.z op b.z, a.w op b.w); } \
    inline vec4 operator op(vec4 a, float s) { return vec4(a.x op s, a.y op s, a.z op s, a.w op s); } \
    inline vec4 operator op(float s, vec4 a) { return vec4(s op a.x, s op a.y, s op a.z, s op a.w); } \
    inline ivec2 operator op(ivec2 a, ivec2 b) { return ivec2(a.x op b.x, a.y op b.y); } \
    inline ivec2 operator op(ivec2 a, int s) { return ivec2(a.x op s, a.y op s); } \
    inline ivec2 operator op(int s, ivec2 a) { return ivec2(s op a.x, s op a.y); } \
    inline uvec2 operator op(uvec2 a, uvec2 b) { return uvec2(a.x op b.x, a.y op b.y); } \
    inline uvec2 operator op(uvec2 a, uint s) { return uvec2(a.x op s, a.y op s); }
NG_V2(+)
NG_V2(-)
NG_V2(*)
NG_V2(/)
#undef NG_V2
inline ivec2 operator>>(ivec2 a, int s) { return ivec2(a.x >> s, a.y >> s); }
inline ivec2 operator<<(ivec2 a, int s) { return ivec2(a.x << s, a.y << s); }
inline vec2 operator-(vec2 a) { return vec2(-a.x, -a.y); }
inline vec3 operator-(vec3 a) { return vec3(-a.x, -a.y, -a.z); }
inline vec4 operator-(vec4 a) { return vec4(-a.x, -a.y, -a.z, -a.w); }
inline ivec2 operator-(ivec2 a) { return ivec2(-a.x, -a.y); }
template <class T, class U> inline T &operator+=(T &a, const U &b) { return a = a + b; }
template <class T, class U> inline T &operator-=(T &a, const U &b) { return a = a - b; }
template <class T, class U> inline T &operator*=(T &a, const U &b) { return a = a * b; }
template <class T, class U> inline T &operator/=(T &a, const U &b) { return a = a / b; }
inline bool operator==(vec2 a, vec2 b) { return a.x == b.x && a.y == b.y; }
inline bool operator!=(vec2 a, vec2 b) { return !(a == b); }
inline bool operator==(vec3 a, vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline bool operator!=(vec3 a, vec3 b) { return !(a == b); }
inline bool operator==(ivec2 a, ivec2 b) { return a.x == b.x && a.y == b.y; }
inline bool operator!=(ivec2 a, ivec2 b) { return !(a == b); }

/* component-wise functions */
#define NG_F2(name, expr) \
    inline vec2 name(vec2 v) { auto f = [](float x) { return expr; }; return vec2(f(v.x), f(v.y)); } \
    inline vec3 name(vec3 v) { auto f = [](float x) { return expr; }; return vec3(f(v.x), f(v.y), f(v.z)); } \
    inline vec4 name(vec4 v) { auto f = [](float x) { return expr; }; return vec4(f(v.x), f(v.y), f(v.z), f(v.w)); }
NG_F2(abs, __builtin_fabsf(x))
NG_F2(floor, __builtin_floorf(x))
NG_F2(fract, x - __builtin_floorf(x))
NG_F2(round, __builtin_nearbyintf(x))
#undef NG_F2
inline vec2 min(vec2 a, vec2 b) { return vec2(min(a.x, b.x), min(a.y, b.y)); }
inline vec2 max(vec2 a, vec2 b) { return vec2(max(a.x, b.x), max(a.y, b.y)); }
inline vec3 min(vec3 a, vec3 b) { return vec3(min(a.x, b.x), min(a.y, b.y), min(a.z, b.z)); }
inline vec3 max(vec3 a, vec3 b) { return vec3(max(a.x, b.x), max(a.y, b.y), max(a.z, b.z)); }
inline vec3 max(vec3 a, float s) { return max(a, vec3(s)); }
inline vec3 exp2(vec3 v) { return vec3(exp2(v.x), exp2(v.y), exp2(v.z)); }
inline ivec2 min(ivec2 a, ivec2 b) { return ivec2(min(a.x, b.x), min(a.y, b.y)); }
inline ivec2 max(ivec2 a, ivec2 b) { return ivec2(max(a.x, b.x), max(a.y, b.y)); }
inline vec2 clamp(vec2 v, vec2 a, vec2 b) { return min(max(v, a), b); }
inline vec2 clamp(vec2 v, float a, float b) { return clamp(v, vec2(a), vec2(b)); }
inline vec3 clamp(vec3 v, vec3 a, vec3 b) { return min(max(v, a), b); }
inline vec3 clamp(vec3 v, float a, float b) { return clamp(v, vec3(a), vec3(b)); }
inline vec3 pow(vec3 a, vec3 b) { return vec3(pow(a.x, b.x), pow(a.y, b.y), pow(a.z, b.z)); }
inline ivec2 clamp(ivec2 v, ivec2 a, ivec2 b) { return min(max(v, a), b); }
inline vec2 mix(vec2 a, vec2 b, float t) { return a + (b - a) * t; }
inline vec3 mix(vec3 a, vec3 b, float t) { return a + (b - a) * t; }
inline vec4 mix(vec4 a, vec4 b, float t) { return a + (b - a) * t; }
inline float dot(vec2 a, vec2 b) { return a.x * b.x + a.y * b.y; }
inline float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float length(vec2 v) { return sqrt(dot(v, v)); }
inline float distance(vec2 a, vec2 b) { return length(a - b); }
inline vec2 normalize(vec2 v) { return v / length(v); }
#define NG_CMP(name, op) \
    inline bvec2 name(vec2 a, vec2 b) { return bvec2(a.x op b.x, a.y op b.y); } \
    inline bvec2 name(ivec2 a, ivec2 b) { return bvec2(a.x op b.x, a.y op b.y); } \
    inline bvec2 name(uvec2 a, uvec2 b) { return bvec2(a.x op b.x, a.y op b.y); } \
    inline bvec3 name(vec3 a, vec3 b) { return bvec3(a.x op b.x, a.y op b.y, a.z op b.z); }
NG_CMP(lessThan, <)
NG_CMP(lessThanEqual, <=)
NG_CMP(greaterThan, >)
NG_CMP(greaterThanEqual, >=)
NG_CMP(equal, ==)
NG_CMP(notEqual, !=)
#undef NG_CMP
inline bvec2 isnan(vec2 v) { return bvec2(isnan(v.x), isnan(v.y)); }
inline bvec2 isinf(vec2 v) { return bvec2(isinf(v.x), isinf(v.y)); }

/* half floats: round to the nearest even, as the GPU's v_cvt_pkrtz is not (it truncates toward zero); the shaders only
 * pack motion, which the console's compiler turns into the round-to-nearest form of packHalf2x16 */
inline uint half_of(float f)
{
    const uint u = floatBitsToUint(f), sign = (u >> 16) & 0x8000u;
    const int e = (int)((u >> 23) & 0xffu) - 127 + 15;
    uint m = u & 0x7fffffu;
    if (((u >> 23) & 0xffu) == 0xffu)
        return sign | 0x7c00u | (m ? 0x200u : 0u);
    if (e >= 31)
        return sign | 0x7c00u;
    if (e <= 0) {
        if (e < -10)
            return sign;
        m |= 0x800000u;
        const uint shift = (uint)(14 - e), half = m >> shift, rest = m & ((1u << shift) - 1u), mid = 1u << (shift - 1u);
        return sign | (half + (rest > mid || (rest == mid && (half & 1u))));
    }
    uint h = sign | ((uint)e << 10) | (m >> 13);
    const uint rest = m & 0x1fffu;
    if (rest > 0x1000u || (rest == 0x1000u && (h & 1u)))
        h++;
    return h;
}
inline float float_of(uint h)
{
    const uint sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
    if (e == 0)
        return (sign ? -1.0f : 1.0f) * (float)m * (1.0f / 16777216.0f);
    if (e == 31)
        return uintBitsToFloat(sign | 0x7f800000u | (m << 13));
    return uintBitsToFloat(sign | ((e - 15 + 127) << 23) | (m << 13));
}
inline uint packHalf2x16(vec2 v) { return half_of(v.x) | (half_of(v.y) << 16); }
inline vec2 unpackHalf2x16(uint u) { return vec2(float_of(u & 0xffffu), float_of(u >> 16)); }

/* ---- images ---- */
/* a texture: w x h texels of four floats (an rgba8 frame holds byte / 255) */
struct sampler2D {
    const vec4 *texels;
    int w, h;
};
inline vec4 texelFetch(const sampler2D &s, ivec2 q, int)
{
    q = clamp(q, ivec2(0), ivec2(s.w - 1, s.h - 1));
    return s.texels[q.y * s.w + q.x];
}
inline vec4 textureLod(const sampler2D &s, vec2 uv, float)
{
    const vec2 g = vec2(uv.x * (float)s.w, uv.y * (float)s.h) - 0.5f;
    const ivec2 i = ivec2(floor(g));
    const vec2 f = g - floor(g);
    const vec4 c00 = texelFetch(s, i, 0), c10 = texelFetch(s, i + ivec2(1, 0), 0);
    const vec4 c01 = texelFetch(s, i + ivec2(0, 1), 0), c11 = texelFetch(s, i + ivec2(1, 1), 0);
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}
inline ivec2 textureSize(const sampler2D &s, int) { return ivec2(s.w, s.h); }
/* an rgba8 storage image */
struct image2D {
    uint8_t *bytes;
    int w, h;
};
inline void imageStore(const image2D &im, ivec2 p, vec4 v)
{
    if (p.x < 0 || p.y < 0 || p.x >= im.w || p.y >= im.h)
        return;
    uint8_t *o = im.bytes + 4 * (p.y * im.w + p.x);
    const float c[4] = { v.x, v.y, v.z, v.w };
    for (int k = 0; k < 4; k++)
        o[k] = (uint8_t)(clamp(c[k], 0.0f, 1.0f) * 255.0f + 0.5f);
}
inline vec4 imageLoad(const image2D &im, ivec2 p)
{
    const uint8_t *o = im.bytes + 4 * (p.y * im.w + p.x);
    return vec4(o[0] / 255.0f, o[1] / 255.0f, o[2] / 255.0f, o[3] / 255.0f);
}
inline ivec2 imageSize(const image2D &im) { return ivec2(im.w, im.h); }

/* what a pass is given (tools/glsl2cpp.py writes each pass's run(), which takes its bindings from here by name) */
struct Env {
    uint32_t *NgSnap, *NgDil, *NgKeys, *NgField, *NgUiBuf, *NgUiState, *NgGuard;
    sampler2D older, newer, motion, depth;
    image2D dst;
    const void *NgMotion, *NgUi;
    size_t NgMotion_size, NgUi_size;
    /* FSR3's passes (tests/host/fsr3_hud_test.cpp): the block, the frames and the tags */
    uint32_t *Tags;
    sampler2D frameA, frameB;
    const void *Fsr3Block;
    size_t Fsr3Block_size;
    /* ... its UI motion and its resolve (tests/host/fsr3_uimo_test.cpp): the masks' buffer, frame B's vectors; the
     * optical flow's field, the game's motion field, frame A's and B's vectors, the added frame */
    uint32_t *Masks;
    sampler2D dm, ofField, gameMvField, dmPrev, dmCurr;
    image2D outImg;
    /* POST's pass (tests/host/post_test.cpp): the frame's block, its own block, the picture read */
    const void *NgFrame, *NgPost;
    size_t NgFrame_size, NgPost_size;
    image2D src;
    /* a pass on a part of its image: run() starts at (x0, y0), not at 0 (and ends at the w, h it is given) */
    int x0, y0;
};

} // namespace glsl

#endif
