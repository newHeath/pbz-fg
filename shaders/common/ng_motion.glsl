// ng_motion.glsl - what every MOTION pass shares: its block, and how its buffers are laid out.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MOTION makes the frame at time t between two game frames, A (older, t = 0) and B (newer, t = 1), from the game's
// own motion vectors. Convention, as the game gives them: B(x) = A(x + s * m(x / s)), m in render pixels, pointing
// from B back to A; s = shown width / render width. Depth is reversed (larger = nearer), metres = NEAR / depth.
//
// The passes, in order (the method is ps5-mvfg's, by Sword):
//   snap     B's motion and depth copied while the game's upscaler reads them (the game reuses that memory later)
//   clear    the keys and the field's level 0 emptied; in a game frame's first added frame (prep) also B's motion
//            dilated (each texel the nearest of its 3x3) into a copy every added frame's scatter reads
//   scatter  each of B's texels moved to where it is at time t, twice: first only its depth as a key (the nearest
//            wins), then the winners' motion into the field
//   down/up  a pyramid over the field: holes (what B hides) take the motion of the background beside them
//   holes    a hole that A does not show with its filled motion looks further
//   resolve  the frame at the shown size: two samples, A's tested for being hidden
//
// Buffers are plain rows of 32-bit words, sized for the live render size (ng.render_size); nothing is laid out for
// a largest size.
//   snapshot  two words a texel: motion (two half floats), depth (a float). Two slots: B's and A's.
//   dilated   B's snapshot, each texel the motion and depth (never below 0) of the nearest of its 3x3 (clear.comp)
//   keys     one word a texel: 0 = nothing was scattered here (a hole), else the depth's bits + 1
//   field     two words a cell: motion, and the depth with its two lowest bits replaced by the cell's state.
//             Level 0 has the render size; each further level half of it, rounded up.
#ifndef NG_MOTION_GLSL
#define NG_MOTION_GLSL

layout(set = 0, binding = 0, std140) uniform NgMotion {
    ivec2 render_size;  // the size the game renders at now
    ivec2 display_size; // the size that is shown
    float t;            // the generated frame's time, 0..1
    uint  cur;          // where B's snapshot slot starts, in words
    uint  prev;         // where A's starts (holds A only with FLAG_PREV)
    uint  flags;
    ivec2 fine_size;    // pyramid passes: the finer level
    uint  fine;         //   where it starts in the field, in words
    uint  reach;        // pyramid up at level 0: where level 6 starts (cells of 64 x 64 texels: up.comp's reach)
    ivec2 coarse_size;  // pyramid passes: the coarser level
    uint  coarse;
    uint  pad1;
} ng;

const uint FLAG_PREV = 1u;    // A's snapshot is there: the tests against A's depth and motion can run
const uint FLAG_COUNTER = 2u; // NG's counter is drawn into the game's frames: its box is not warped
const uint FLAG_LEVEL0 = 4u;  // pyramid up: the finer level is level 0
const uint FLAG_REAL = 8u;    // no generating (a cut, a menu): the nearer game frame as it is (scene.glsl)
const uint FLAG_VIEW = 16u;   // debug build: show the resolve's decisions in place of the picture
const uint FLAG_SAME = 32u;   // the setting same_place 1: the two same-place rules everywhere (the resolve: "pixels the
                              // game's vectors do not describe"); without it and FLAG_SAME_UNKNOWN, nowhere
// bits 8..15: the debug view (FLAG_VIEW). From bit 16 the setting pan_fix (core/motion.c): NG's own fast-pan fixes,
// each on its own bit so that the console can compare it with ps5-mvfg's rule (the resolve, fill.glsl)
const uint FLAG_PASS_HOLD = 0x10000u; // the hold (hold.glsl) not for a thin thing passing over a still place
const uint FLAG_PASS_EDGE = 0x20000u; // the shadow's edge rule (3) not there
const uint FLAG_PASS_LIKE = 0x40000u; // "the sample like this place" (rule 5) not there
const uint FLAG_SKY_BAND = 0x80000u;  // the sky's no-motion vector starts no exit band and carries no gradient
const uint FLAG_PASS_UI = 0x100000u;  // the UI rules by the mark (6 to 9) not there
// from bit 21 (core/motion_flags.h)
const uint FLAG_SAME_UNKNOWN = 0x200000u; // same_place 2: the two same-place rules where the UI is not known (nostillmean)
const uint FLAG_HOLD_EDGE = 0x400000u;  // hold_fix 1: the hold's half-way test (hold.glsl) only with both its places inside
const uint FLAG_HOLD_DARK = 0x800000u;  // hold_fix 2: the hold's tests on means also need one side clearly darker
const uint FLAG_HOLD_ALWAYS = 0x1000000u; // hold_fix 4: the hold without the travel cue (ng_hud.glsl drive_hold)
const uint FLAG_HOLD_LONE = 0x4000000u; // hold_fix 8: one sample only, far off the place: held over textured road too, by the pixel and the means (hold.glsl)
const uint FLAG_HOLD_DIM = 0x8000000u;  // hold_fix 16: the hold's tests on means in the dark by a share of the light (hold.glsl)
const uint FLAG_HOLD_PIXEL = 0x10000000u; // hold_fix 32: the hold's test on the pixel's samples also needs one side clearly darker
const uint FLAG_PASS_RING = 0x2000000u; // pan_fix 64: the dilation's ring takes the motion of what is seen there (fill.glsl)
const uint FLAG_PBZ_POLAR = 0x40000000u; // PBZ MotionBlur.VelocityFlatten (R11G11B10_FLOAT polar -> Cartesian B->A)
const uint FLAG_PBZ_MFSR = 0x80000000u;  // PBZ PS5 Pro PSSR SIE_MFSRVelocityBuffer (PF_G16R16F NDC -> Cartesian B->A)

const float NEAR = 0.05;
const uint EMPTY = 0u, FILLED = 1u, SCATTERED = 2u; // a field cell's state

float metres(float d) { return d > 0.0 ? NEAR / d : 1e5; }

// a field cell's second word
uint cell_word(float depth, uint state) { return (floatBitsToUint(max(depth, 0.0)) & ~3u) | state; }
float cell_depth(uint w) { return uintBitsToFloat(w & ~3u); }
uint cell_state(uint w) { return w & 3u; }

#endif
