/* ng_spare.h - the game's spare data, whole: every block NG keeps there, in the order of their places, each one ending
 * before the next starts.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * NG's blocks lie in 4 KiB of the game's data that the game does not use (struct ng_game shared_at, shared_bytes), each
 * at a fixed place from struct ng_shared. Each block's header checks it against the neighbours its writer thought of.
 * That is not enough: 1.0.0-beta7-test1 put the pacer's block at 0xc80, checked against struct ng_text and struct
 * ng_ui, and 0xc80 is struct ng_live's place. Every build and every host test passed; in the game the live render's
 * block went over the pacer's at every start (no pacer ran), and the loader's writes to the pacer's block went over
 * a live block the game's size entry still read.
 *
 * So: one chain, over all of them. A block that moves is moved here too, or nothing builds; a new block is put in at
 * its place in the order, and the Makefile refuses a NG_..._OFFSET of common/ that this chain does not hold
 * (spare_test). Included by loader/inject.c and core/pace.c, so both compilers read it.
 *
 * No include guard: tests/host/spare_test.c includes it again with one block moved, and that must not compile.
 *
 *   0x000  struct ng_shared          common/ng_inject.h
 *   0x740  struct ng_webqr           common/ng_webqr.h
 *   0x800  struct ng_launch          common/ng_launch.h
 *   0x9c0  struct ng_pad             common/ng_pad.h
 *   0xa00  struct ng_hitch           common/ng_hitch.h
 *   0xc00  struct ng_text            common/ng_text.h
 *   0xc80  struct ng_live            common/ng_live.h
 *   0xcd8  struct ng_pace            common/ng_pace.h
 *   0xd00  struct ng_ui              common/ng_ui.h
 *   0xe00  struct ng_apply           common/ng_apply.h
 *   0xf00  the game patches' words   common/ng_ui.h (NG_SPARE_PATCH_LO, NG_SPARE_PATCH_HI): nothing of NG's
 *   0xf90  struct ng_fx_block        common/ng_fx.h
 *   0x1000 the end
 */
#include "ng_inject.h"
#include "ng_webqr.h"
#include "ng_launch.h"
#include "ng_pad.h"
#include "ng_hitch.h"
#include "ng_text.h"
#include "ng_live.h"
#include "ng_pace.h"
#include "ng_ui.h"
#include "ng_apply.h"
#include "ng_fx.h"

#define NG_SPARE_END 0x1000u /* the game's spare data: 4 KiB */

_Static_assert(sizeof(struct ng_shared) <= NG_WEBQR_OFFSET, "spare data: struct ng_shared runs into struct ng_webqr");
_Static_assert(NG_WEBQR_OFFSET + sizeof(struct ng_webqr) <= NG_LAUNCH_OFFSET, "spare data: struct ng_webqr runs into struct ng_launch");
_Static_assert(NG_LAUNCH_OFFSET + sizeof(struct ng_launch) <= NG_PAD_OFFSET, "spare data: struct ng_launch runs into struct ng_pad");
_Static_assert(NG_PAD_OFFSET + sizeof(struct ng_pad) <= NG_HITCH_OFFSET, "spare data: struct ng_pad runs into struct ng_hitch");
_Static_assert(NG_HITCH_OFFSET + sizeof(struct ng_hitch) <= NG_TEXT_OFFSET, "spare data: struct ng_hitch runs into struct ng_text");
_Static_assert(NG_TEXT_OFFSET + sizeof(struct ng_text) <= NG_LIVE_OFFSET, "spare data: struct ng_text runs into struct ng_live");
_Static_assert(NG_LIVE_OFFSET + sizeof(struct ng_live) <= NG_PACE_OFFSET, "spare data: struct ng_live runs into struct ng_pace");
_Static_assert(NG_PACE_OFFSET + sizeof(struct ng_pace) <= NG_UI_OFFSET, "spare data: struct ng_pace runs into struct ng_ui");
_Static_assert(NG_UI_OFFSET + sizeof(struct ng_ui) <= NG_APPLY_OFFSET, "spare data: struct ng_ui runs into struct ng_apply");
_Static_assert(NG_APPLY_OFFSET + sizeof(struct ng_apply) <= NG_SPARE_PATCH_LO, "spare data: struct ng_apply runs into the game patches' words");
_Static_assert(NG_SPARE_PATCH_LO < NG_SPARE_PATCH_HI && NG_SPARE_PATCH_HI <= NG_FX_OFFSET, "spare data: the game patches' words run into struct ng_fx_block");
_Static_assert(NG_FX_OFFSET + sizeof(struct ng_fx_block) <= NG_SPARE_END, "spare data: struct ng_fx_block runs past the end");
