// fsr3_mvc.glsl - where FSR3's MV-corruption counters are in the tags: fi_mv_prep.comp counts and clears them,
// fi_resolve.comp reads them (mvCorruptCur, mvCorruptPrv).
// SPDX-License-Identifier: MIT
//
// ps5-mvfg (Sword) has them in tags 224..226, a ring of 3 by the frame's tag: the prep of a frame counts the frame's
// bad cells into the frame's word and clears the next frame's. His prep runs in the flip's own block, so the word it
// clears is one no resolve reads any more. NG's prep runs on the game's render thread, a frame ahead of the flip
// (core/fsr3.c): the GPU may run the prep of frame N + 1 before the resolve of frame N's flip. In a ring of 3 the word
// that prep clears is frame N - 1's, which that resolve still reads: after a frame with overwritten motion, the next
// flip took that frame's vectors for good ones. NG's ring has 4 words, tags 228..231: the word a prep clears is
// neither of the two the flip before it reads. With the render thread one frame ahead (what the 3 dm slots stand on
// too) every flip reads what ps5-mvfg's order gives it.
//
// Valid C++ as well as GLSL: tests/host/fsr3_hud_test.cpp runs mvc_tag as the shaders do.
#ifndef FSR3_MVC_GLSL
#define FSR3_MVC_GLSL

const uint MVC_TAG = 228u; // 228..231; 227 is the stats panel's votes, 224..226 (ps5-mvfg's counters) are not used

// The counter of the frame with tag `frame`. The prep with pc.seq makes frame pc.seq + 1: it counts into
// mvc_tag(pc.seq + 1) and clears mvc_tag(pc.seq + 2); the resolve with pc.seq reads mvc_tag(pc.seq) and
// mvc_tag(pc.seq - 1)
uint mvc_tag(uint frame) { return MVC_TAG + (frame & 3u); }

#endif
