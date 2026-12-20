/* ng_hitch.h - the hitch recorder's ring: each real frame's time and what NG was doing, in the game's spare data.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * C  written by the core at the game's flip (core/hitch.c), no waits: the entry first, then `count`.
 * The loader reads the block twice a second (loader/hitch.c) and writes /data/ps5-fg-ng/hitches.txt. It reads
 * `count` first; the two oldest places of the ring may be written again while it reads, so it does not use them.
 * The block lives NG_HITCH_OFFSET from struct ng_shared: after struct ng_launch (0x800 .. 0x9a8) and struct ng_pad
 * (0x9c0 .. 0x9e8), before the text
 * layer's block (0xc00), struct ng_ui (0xd00), struct ng_apply (0xe00), the game patches' words (0xf00 .. 0xf90) and
 * struct ng_fx_block (0xf90).
 * It starts zeroed; the core zeroes it again at its first frame.
 *
 * After the frames' ring, a smaller one of the upscaler's events (core/scene.c, the same rules: the entry first, then
 * `events`): frames of the game whose flip found more than one call of the game's upscaler, the game's cut byte, a
 * jump of the field of view, or the trial cut (the setting scope_cut). The loader writes each as a line of
 * hitches.txt with its time, so they can be laid over a recording.
 *
 * Last, one count of FSR3's (core/fsr3.c): the game frames whose added frames it made from the optical flow alone,
 * the game's motion vectors of that frame being overwritten. It is here, not in struct ng_shared, because the loader
 * reads this block with the frames it belongs to; status.txt's hitches= line gives it.
 */
#ifndef NG_HITCH_H
#define NG_HITCH_H

#include <stdint.h>

#include "ng_apply.h"
#include "ng_launch.h"
#include "ng_pad.h"
#include "ng_text.h"
#include "ng_ui.h"

#define NG_HITCH_OFFSET 0xa00u /* from struct ng_shared */
#define NG_HITCH_RING   48u    /* entries: more than half a second at 60 frames of the game a second */

/* an entry's word */
#define NG_HITCH_US_MASK  0x3fffffu /* the frame's time in microseconds, at most 4.19 s */
#define NG_HITCH_GEN_SHIFT 22       /* 2 bits: 0 = no generator (the two frames mixed), 1 MOTION, 2 FSR3; 3 is not used */
#define NG_HITCH_LAG_SHIFT 24       /* 2 bits: NG frames still on the GPU at the flip, at most 3 */
#define NG_HITCH_QUEUE   (1u << 26) /* the game's thread was held: flips piled up in the display's queue */
#define NG_HITCH_SCENE   (1u << 27) /* a camera cut, or a frame without new motion (a menu, a pause) */
#define NG_HITCH_MEMORY  (1u << 28) /* NG's work memory was taken anew, or the game registered its display buffers anew */
#define NG_HITCH_LATE    (1u << 29) /* a hitch: 1.5 times the frame time the mode aims at, or more */

struct ng_hitch_entry {
    uint32_t at_ms; /* from the first frame NG showed in this game */
    uint32_t word;
};

#define NG_HITCH_EVENTS 8u /* the upscaler's events: rare (a scope, a cut), a few in a row at most */

/* an upscaler event's word: the flags below in the low byte, the field of view of the flip before in the rest (the bits
 * of a float with its low 8 bits rounded off: 15 bits of its fraction, enough to read a jump); 0 = none before */
#define NG_HITCH_EV_CALLS    3u        /* calls of the upscaler since the flip before, at most 3 */
#define NG_HITCH_EV_CUTS_SHIFT 2       /* 2 bits: of those, calls with the game's cut byte set, at most 3 */
#define NG_HITCH_EV_LAST_CUT (1u << 4) /* the last call's cut byte was set */
#define NG_HITCH_EV_TRIAL    (1u << 5) /* the trial cut (scope_cut) took this frame as a camera cut */
#define NG_HITCH_EV_OWN_TEST (1u << 6) /* the last call was on the game's TAA object: the game's own field of view test ran */
#define NG_HITCH_EV_CUT      (1u << 7) /* this frame of the game was taken as a camera cut, by any of the tests */
#define NG_HITCH_EV_FLAGS    0xffu

struct ng_hitch_event {
    uint32_t at_ms; /* as in struct ng_hitch_entry */
    uint32_t fov;   /* the field of view the last call gave, the bits of a float */
    uint32_t word;
};

struct ng_hitch {
    volatile uint32_t count;     /* C  entries written so far */
    volatile uint32_t late;      /* C  hitches so far (also those the loader did not read in time) */
    volatile uint32_t worst_us;  /* C  the longest frame so far */
    volatile uint32_t aim_us;    /* C  the frame time the mode aims at now; 0 = not known yet */
    volatile struct ng_hitch_entry e[NG_HITCH_RING];
    volatile uint32_t events;    /* C  upscaler events written so far */
    volatile struct ng_hitch_event ev[NG_HITCH_EVENTS];
    volatile uint32_t flow_only; /* C  FSR3: game frames so far whose added frames came from the optical flow alone
                                  *    (64 or more of the prep's 57,600 cells had no usable motion vector: the
                                  *    resolve's mvCorruptCur, shaders/fsr3/fi_resolve.comp), as the CPU read the
                                  *    count one frame later. A frame the GPU had not done by then is not in it */
};

_Static_assert(NG_LAUNCH_OFFSET + sizeof(struct ng_launch) <= NG_HITCH_OFFSET, "struct ng_launch runs into struct ng_hitch");
_Static_assert(NG_LAUNCH_OFFSET + sizeof(struct ng_launch) <= NG_PAD_OFFSET, "struct ng_launch runs into struct ng_pad");
_Static_assert(NG_PAD_OFFSET + sizeof(struct ng_pad) <= NG_HITCH_OFFSET, "struct ng_pad runs into struct ng_hitch");
_Static_assert(NG_HITCH_OFFSET + sizeof(struct ng_hitch) <= NG_TEXT_OFFSET, "struct ng_hitch runs into the text layer's block");
_Static_assert(NG_HITCH_OFFSET + sizeof(struct ng_hitch) <= NG_UI_OFFSET, "struct ng_hitch runs into struct ng_ui");
_Static_assert(NG_HITCH_OFFSET + sizeof(struct ng_hitch) <= NG_SPARE_PATCH_LO, "struct ng_hitch runs into the patches' words");
_Static_assert(NG_HITCH_OFFSET + sizeof(struct ng_hitch) <= NG_APPLY_OFFSET, "struct ng_hitch runs into struct ng_apply");

#endif
