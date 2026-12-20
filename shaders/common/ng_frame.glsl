// ng_frame.glsl - the per-frame constant block every NG shader sees. Included by every pass.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The render size is a run-time value here, not a compile-time constant: one compiled shader serves every
// render size, so the shaders are compiled once, on the PC.
#ifndef NG_FRAME_GLSL
#define NG_FRAME_GLSL

#include "ng_switches.glsl"

// binding 0 of every pass. Not a push constant: NG's GPU layer has one way to hand values to a shader.
layout(set = 0, binding = 0, std140) uniform NgFrame {
    ivec2 render_size;  // the size the game rendered at
    ivec2 display_size; // the size that is shown
    float phase;        // where the generated frame sits between the two game frames, 0..1
    int   reset;        // 1 = the two game frames are not related
    NG_SWITCH_BLOCK_FIELDS
} ng;

#endif
