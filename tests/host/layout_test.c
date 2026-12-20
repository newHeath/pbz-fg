/* layout_test.c - host test of core/layout.h: the borders between the regions of NG's GPU block.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Built once as it is (it must compile and run), then once for each BREAK = 1, 2, ...: core/layout.h included again
 * with one region moved into its neighbour. Each of those must fail to compile (the Makefile checks it), so an assert
 * taken out of core/layout.h fails this test.
 */
#include <stdio.h>

#include "../../core/core.h"

#ifdef BREAK
#if BREAK == 1 /* POST's ring (int2-verify finding 3) */
#undef OFF_TEXT_CODE
#define OFF_TEXT_CODE (OFF_POST + 0x100u + 3u * POST_RING_STEP)
#elif BREAK == 2 /* HDR's code and FSR3's */
#undef OFF_FSR3_CODE
#define OFF_FSR3_CODE (OFF_HDR_END - 0x1000u)
#elif BREAK == 3 /* the debug view's code and MOTION's */
#undef OFF_MOTION_CODE
#define OFF_MOTION_CODE (OFF_CODE5 + 0x1000u)
#elif BREAK == 4 /* more ring places than POST's region holds */
#undef FRAME_RING
#define FRAME_RING 16u
#elif BREAK == 5 /* the intro's picture and FSR3's places */
#undef OFF_TEXT_PICTURE
#define OFF_TEXT_PICTURE (FSR3_END - 0x1000u)
#elif BREAK == 6 /* the intro's picture past the end of NG's GPU block */
#undef TEXT_PICTURE_END
#define TEXT_PICTURE_END (GPU_BYTES_WANT + 0x1000u)
#else
#error "no such BREAK"
#endif
#include "../../core/layout.h"
#endif

int main(void)
{
    printf("ok layout_test\n");
    return 0;
}
