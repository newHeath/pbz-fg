/* layout.h - the borders between the regions of NG's GPU block (core/core.h) that no single file of the core owns.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Each file asserts that its own places fit its region; these say that neighbouring regions do not overlap. Included
 * at the end of core.h's layout. No include guard: tests/host/layout_test.c includes it again with one constant
 * moved, and that must not compile (a region running into the next one's code is a GPU fault on the console).
 */
_Static_assert(OFF_CODE5 >= OFF_IMAGE + PROBE_SIZE * PROBE_SIZE * 4u, "the debug view's code runs into the probe's image");
_Static_assert(OFF_CODE5 + VIEW_CODE_ROOM <= OFF_MOTION_CODE && VIEW_CODE_ROOM >= 0x2000u,
               "the debug view's code runs into MOTION's");
_Static_assert(OFF_POST + 0x100u + FRAME_RING * POST_RING_STEP <= OFF_TEXT_CODE, "POST's ring runs into the text layer's code");
_Static_assert(OFF_HDR_END <= OFF_FSR3_CODE, "HDR's code runs into FSR3's");
_Static_assert(FSR3_END <= OFF_TEXT_PICTURE, "FSR3's places run into the intro's picture");
_Static_assert(OFF_TEXT_PICTURE < TEXT_PICTURE_END && TEXT_PICTURE_END <= GPU_BYTES_WANT,
               "the intro's picture runs out of NG's GPU block");
