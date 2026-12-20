/* spare_test.c - host test of common/ng_spare.h: the chain over NG's blocks in the game's spare data.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Built once as it is (it must compile and run), then once for each BREAK = 1, 2, ...: common/ng_spare.h included
 * again with one block moved onto a neighbour. Each of those must fail to compile, by a static assert (the Makefile
 * checks it), so a link taken out of the chain fails this test. The Makefile also refuses a NG_..._OFFSET of common/
 * that the chain does not hold: a new block cannot be left out of it.
 */
#include <stdio.h>

#include "../../common/ng_spare.h"

#ifdef BREAK
#if BREAK == 1 /* 1.0.0-beta7-test1: the pacer's block at the live render's place */
#undef NG_PACE_OFFSET
#define NG_PACE_OFFSET NG_LIVE_OFFSET
#elif BREAK == 2 /* the pacer's block where it would end inside struct ng_ui */
#undef NG_PACE_OFFSET
#define NG_PACE_OFFSET (NG_UI_OFFSET - 32u)
#elif BREAK == 3 /* the controller's block inside the hitch ring */
#undef NG_PAD_OFFSET
#define NG_PAD_OFFSET (NG_HITCH_OFFSET - 8u)
#elif BREAK == 4 /* the launch block inside the settings page's */
#undef NG_LAUNCH_OFFSET
#define NG_LAUNCH_OFFSET (NG_WEBQR_OFFSET + 8u)
#elif BREAK == 5 /* the effect's block past the end of the spare data */
#undef NG_FX_OFFSET
#define NG_FX_OFFSET (NG_SPARE_END - 8u)
#elif BREAK == 6 /* the upscaler's block inside the game patches' words */
#undef NG_APPLY_OFFSET
#define NG_APPLY_OFFSET (NG_SPARE_PATCH_LO - 8u)
#else
#error "no such BREAK"
#endif
#include "../../common/ng_spare.h"
#endif

int main(void)
{
    printf("ok spare_test: the pacer's block at %#x, %u bytes, after struct ng_live's end %#x and before struct ng_ui at %#x\n",
           NG_PACE_OFFSET, (unsigned)sizeof(struct ng_pace), (unsigned)(NG_LIVE_OFFSET + sizeof(struct ng_live)), NG_UI_OFFSET);
    return 0;
}
