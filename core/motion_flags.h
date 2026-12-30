/* motion_flags.h - MOTION's rule flags from the settings, for its block's `flags` (shaders/common/ng_motion.glsl).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Shared by core/motion.c and the host test that runs the MOTION shaders on the PC (tests/host/motion_test.cpp), so
 * that the test sets the very bits the core sets for a setting. Plain C, no state.
 *   same_place  0 = ps5-mvfg's two same-place rules nowhere (NG's beta1), 1 = everywhere (his default), 2 = where the
 *               UI is not known (his nostillmean)
 *   hold_fix    bits: 1 = the hold's half-way test only with both its places 9 px inside the screen, 2 = the hold's
 *               tests on means also need one side 20 % darker (both bsk193's, shaders/motion/hold.glsl), 4 = the hold
 *               without the travel cue, everywhere (ps5-mvfg's holdalways), 8 = one sample only and far off the
 *               place: held over textured road too, by the pixel's test and the one on means (NG's own),
 *               16 = the hold's tests on means in the dark by a
 *               share of the light: the contact shadow under the car (NG's own), 32 = the hold's test on the pixel's
 *               own samples also needs one side 20 % darker (NG's own)
 *   pan_fix     NG's fast-pan fixes, its bits 1 to 16 and 64 (32 is FSR3's: core/fsr3.c)
 *   hud_fix     the HUD rules' bits, for the UI block's `flags` (shaders/common/ng_hud.glsl; core/ui.c):
 *               4 = ps5-mvfg's element boxes (his default with 10-bit frames, so NG's), 2 = the HUD check's
 *               "minimap up" held, 8 = his nearhudskip, 16 = the compass held by its box with 10-bit frames (his
 *               FSR3 rule in MOTION's resolve)
 */
#ifndef NG_MOTION_FLAGS_H
#define NG_MOTION_FLAGS_H

#include <stdint.h>

#define MOTION_FLAG_SAME       32u
#define MOTION_FLAG_PAN_SHIFT  16u
#define MOTION_FLAG_PAN_BITS   31u
#define MOTION_FLAG_SAME_UNKNOWN 0x200000u
#define MOTION_FLAG_HOLD_EDGE  0x400000u
#define MOTION_FLAG_HOLD_DARK  0x800000u
#define MOTION_FLAG_HOLD_ALWAYS 0x1000000u
#define MOTION_FLAG_PASS_RING  0x2000000u /* pan_fix 64 */
#define MOTION_FLAG_HOLD_LONE  0x4000000u /* hold_fix 8 */
#define MOTION_FLAG_HOLD_DIM   0x8000000u /* hold_fix 16 */
#define MOTION_FLAG_HOLD_PIXEL 0x10000000u /* hold_fix 32 */
#define MOTION_FLAG_PBZ_POLAR  0x40000000u /* PBZ MotionBlur.VelocityFlatten polar decode */
#define MOTION_FLAG_PBZ_MFSR   0x80000000u /* PBZ PS5 Pro PSSR SIE_MFSRVelocityBuffer Cartesian NDC decode */

static inline uint32_t motion_rule_flags(int32_t same_place, int32_t hold_fix, int32_t pan_fix)
{
    return (same_place == 1 ? MOTION_FLAG_SAME : same_place == 2 ? MOTION_FLAG_SAME_UNKNOWN : 0u) |
           ((hold_fix & 1) ? MOTION_FLAG_HOLD_EDGE : 0u) | ((hold_fix & 2) ? MOTION_FLAG_HOLD_DARK : 0u) |
           ((hold_fix & 4) ? MOTION_FLAG_HOLD_ALWAYS : 0u) | ((hold_fix & 8) ? MOTION_FLAG_HOLD_LONE : 0u) |
           ((hold_fix & 16) ? MOTION_FLAG_HOLD_DIM : 0u) | ((hold_fix & 32) ? MOTION_FLAG_HOLD_PIXEL : 0u) |
           ((pan_fix & 64) ? MOTION_FLAG_PASS_RING : 0u) |
           ((uint32_t)pan_fix & MOTION_FLAG_PAN_BITS) << MOTION_FLAG_PAN_SHIFT;
}

/* the UI block's flags (shaders/common/ng_hud.glsl's UI_*; core/ui.c asserts its own are the same) */
#define MOTION_UI_EXACT        2u
#define MOTION_UI_HUD          16u
#define MOTION_UI_BOXES        64u
#define MOTION_UI_MAP_HOLD     512u
#define MOTION_UI_NEARHUD_SKIP 1024u
#define MOTION_UI_COMPASS_BOX  4096u
/* the setting hud_fix's bits (switches/switches.def) */
#define HUD_FIX_HOLD    2u
#define HUD_FIX_BOXES   4u
#define HUD_FIX_NEARHUD 8u
#define HUD_FIX_COMPASS 16u

/* the flags hud_fix adds to the UI block's `flags` (the others already set): ten = 10-bit display buffers.
 *   4: ps5-mvfg's element boxes only where his run them and NG's rules by the game's UI mark cannot (10-bit buffers
 *      have no mark), only with the HUD rules on, and only while the exact masks do not hold the UI (his exact masks
 *      drop the boxes too: mvfg.comp's hud_mask). With 8-bit buffers nothing: the boxes showed as rectangles in fast
 *      pans there, and ps5-mvfg took them out
 *   2: the HUD check's "minimap up" held (NG's own)
 *   8: with the exact masks, the resolve's HUD corners skipped again (his nearhudskip, the undo of his TEST 5Y). With
 *      them the off-screen rule, the motion check on A and the exit band's seam work run in the top rows and the
 *      corner beside the minimap too; without them they are skipped either way
 *  16: the compass held by its box, where the element boxes run and for their reason (10-bit buffers have no mark for
 *      the 8-bit resolve's rule per pixel; with the exact masks the UI is held by them) */
static inline uint32_t motion_hud_flags(int32_t hud_fix, int ten, uint32_t flags)
{
    const uint32_t fix = (uint32_t)hud_fix;
    return ((fix & HUD_FIX_HOLD) ? MOTION_UI_MAP_HOLD : 0u) |
           ((fix & HUD_FIX_BOXES) && ten && (flags & MOTION_UI_HUD) && !(flags & MOTION_UI_EXACT) ? MOTION_UI_BOXES
                                                                                                 : 0u) |
           ((fix & HUD_FIX_NEARHUD) ? MOTION_UI_NEARHUD_SKIP : 0u) |
           ((fix & HUD_FIX_COMPASS) && ten && (flags & MOTION_UI_HUD) && !(flags & MOTION_UI_EXACT) ? MOTION_UI_COMPASS_BOX
                                                                                                   : 0u);
}

#endif
