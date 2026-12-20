// fsr3_block.glsl - the block every FSR3 pass reads at binding 0 (core/fsr3.c, struct fsr3_block).
// SPDX-License-Identifier: MIT
//
// In ps5-mvfg (Sword) these values were the passes' push constants (native/m3b3/fsr3.inc, struct fsr3_push). NG's
// GPU layer hands values to a shader only through a block, so the same fields, in the same order, are a std140
// block named `pc`: the shaders' bodies stay as they were. Every other binding is one higher than in ps5-mvfg.
#ifndef FSR3_BLOCK_GLSL
#define FSR3_BLOCK_GLSL

layout(set = 0, binding = 0, std140) uniform Fsr3Block
{
    uint flags;
    uint level;
    uint num_levels;
    uint dir;
    float t;
    uint w;
    uint h;
    uint seq;
    uint rw; // fi_mv_prep: the render size; up.comp: the finer level's size
    uint rh;
    uint pass; // which pass the block is for (core/fsr3.c P_*): read by the PC test, not by the shaders
    // NG: the resolve's UI masks (core/ui.c via core/fsr3.c): where B's and A's planes start in the masks' buffer, in
    // words, and core/ui.c's UI_* flags for this frame. All 0 while no masks are in use
    uint mask_b;
    uint mask_a;
    uint ui;
} pc;

// The luma pyramid is R8 UNORM here (ps5-mvfg: R8_UINT; NG's GPU layer has no 8-bit integer format). A value k of
// 0..255 is stored as k / 255 and read back exactly.
uint luma_at(sampler2D s, ivec2 q) { return uint(texelFetch(s, q, 0).x * 255.0 + 0.5); }
vec4 luma_px(uint l) { return vec4(float(l) / 255.0, 0.0, 0.0, 0.0); }

#endif
