/* ng_ui.h - the game's UI layer: how the loader tells the core where it is, and what the core says back.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game draws its whole UI into one image of its own (GTA VI: 3840 x 2160 RGBA8, premultiplied) and lays it over
 * the frame last. MOTION reads it to know, pixel by pixel, what is UI: ps5-mvfg's exact UI masks (Sword, #138; the
 * search for the layer in the game's draws, #153 by Arctco: its dcbprobe.inc). The image moves in memory between
 * consoles and settings, so it is found in what the game records: the words its render thread writes after its
 * upscaler name descriptor tables, and one of those holds the UI layer's descriptor (the game profile says what that
 * looks like: struct ng_game, ui_desc).
 *
 * The core notes where those words start, on the render thread right after the upscaler (core/motion.c already runs
 * there for its snapshot). The loader, from outside the game, walks them, follows their chain to the next pieces and
 * reads the tables (loader/uiscan.c): a read of memory that is not there fails in the loader instead of crashing the
 * game. It checks that the image itself is readable before it hands its words over.
 *
 * The block sits in the game's spare data after struct ng_apply. One writer per field:
 *   L  the loader    R  the core, on the game's render thread    C  the core, at the flip
 */
#ifndef NG_UI_H
#define NG_UI_H

#include <stdint.h>

#include "ng_apply.h"

#define NG_UI_MAGIC  0x31594c4955474e47ull /* "GNGUILY1" */
/* from struct ng_shared. Not 0xf00: game patches keep their own words in the game's spare data there (the story weather
 * fix at +0xf00 and +0xf02, games/gta6/patches_gen.c; VI-Patch's field of view its percents at +0xf80 and +0xf88) */
#define NG_UI_OFFSET 0xd00u
#define NG_SPARE_PATCH_LO 0xf00u /* +0xf00 .. +0xf90: the patches' words, nothing of NG's */
#define NG_SPARE_PATCH_HI 0xf90u
#define NG_UI_STARTS 4u
#define NG_UI_GEN_BUSY 0x80000000u         /* in gen while the loader writes new words: the core reads none then */
#define NG_UI_WIDTH  3840u                  /* the layer's size: the core reads it only when the words say this */
#define NG_UI_HEIGHT 2160u

/* where the render thread's words went on after the game's upscaler, in one frame */
struct ng_ui_start {
    uint64_t at;     /* the first word after the upscaler (and NG's snapshot) */
    uint32_t words;  /* to the end of that piece of the command buffer */
    uint32_t frame;  /* the note's number */
};

struct ng_ui {
    uint64_t magic;                 /* L  NG_UI_MAGIC: the game has a UI layer and the loader looks for it */
    volatile uint32_t gen;          /* L  a new number = new `words` (all 0 = the layer is gone: do not read it).
                                     *    NG_UI_GEN_BUSY set while the words are being written */
    volatile uint32_t known;        /* L  1 = these words were confirmed in an earlier session: the masks are on at
                                     *    once, and this session's self-checks go on (core/ui.c) */
    volatile uint32_t words[8];     /* L  the layer's descriptor, as the game's draws have it */
    volatile uint32_t gen_want;     /* L  `want` as the loader read it before the walk these words came from: the core
                                     *    takes them only while its `want` is still that (a walk that began before the
                                     *    core dropped the layer may have found the old image) */
    volatile uint32_t scans;        /* L  walks of the game's words so far */
    volatile uint32_t links;        /* L  pieces of command buffer the last walk read */
    volatile uint32_t tables;       /* L  descriptor tables the last walk read */
    volatile uint32_t note_seq;     /* R  odd while `start` is being written */
    struct ng_ui_start start[NG_UI_STARTS]; /* R  the last frames' starts, by note number % NG_UI_STARTS */
    volatile uint32_t want;         /* C  a new number = the core dropped the layer (the game made its images anew) */
    volatile uint32_t used_gen;     /* C  the gen in use, 0 = none */
    volatile uint32_t on;           /* C  1 = the resolves use the masks */
    volatile uint32_t unsure;       /* C  checks that neither agreed nor disagreed (core/ui.c DISAGREE_OFF): they
                                     *    change nothing */
    volatile uint32_t checks, agree, few, disagree; /* C  the self-check's answers */
    volatile uint32_t last_points;  /* C  the last check: grid points in B's opaque mask (the low 16 bits), of them
                                     *    255 in B (the high 16): ng_ui_points */
    volatile uint32_t drops;        /* C  layers in use that the core dropped, by the reason, a byte each (255 at most):
                                     *    NG_UI_DROP_* */
    volatile int32_t last_r;        /* C  ... and the brightness correlation, x 1000 */
    volatile uint32_t mask_frames;  /* C  game frames the mask pass ran in */
    volatile uint32_t motion_frames; /* C  game frames UI motion ran in */
    volatile uint32_t hud;          /* C  the HUD check's last answer (bit 0 minimap, 1 compass, 2 the Large
                                     *    minimap panel, 8 = none yet) */
    volatile uint32_t tiles[4];     /* C  UI motion, all frames: tiles with UI, moving, unsure, list overflows */
    volatile uint32_t no_room;      /* C  layers named whose buffer could not be taken (MOTION ran on without masks) */
    volatile uint32_t hud_frames[6]; /* C  MOTION's game frames with added frames, by the HUD rules they ran: the exact masks,
                                     *    none (hud 2), 10-bit by the minimap's place, hud 1 always, no layer in use
                                     *    (the minimap's rings by its place), the HUD check's answer */
    volatile uint32_t exact_gaps;   /* C  of them: the masks on (the self-check agrees) but not both there that frame */
    volatile uint32_t exact_drops;  /* C  times the exact masks went from in use to not in use between two such frames */
    volatile uint32_t drop_note;    /* C  the render thread's notes done (note_seq / 2) when the core last dropped the
                                     *    layer; written first, then drop_want, then `want` */
    volatile uint32_t drop_want;    /* C  the `want` that drop set: drop_note is of that drop only while the two match.
                                     *    The loader then walks the notes made since the drop (one more to spare), not
                                     *    only those made since its own poll saw it (a menu closed between two polls) */
};

/* why the core dropped a layer it had in use (struct ng_ui drops: byte NG_UI_DROP_x) */
enum {
    NG_UI_DROP_REMADE, /* the game made its images or its display buffers anew */
    NG_UI_DROP_MENU,   /* the game stopped calling its upscaler (a menu, a loading screen) */
    NG_UI_DROP_REST,   /* the generator rested, ended or skipped frames */
    NG_UI_DROP_UNSURE, /* the self-check stayed without agreement while the masks were off: the loader looks again */
};

static inline uint32_t ng_ui_drop_count(uint32_t drops, uint32_t why)
{
    return drops >> (why * 8u) & 0xffu;
}

/* the last check's points: which 0 = in B's opaque mask, 1 = of them 255 in B */
static inline uint32_t ng_ui_points(uint32_t last_points, int which)
{
    return which ? last_points >> 16 : last_points & 0xffffu;
}

_Static_assert(sizeof(struct ng_ui) <= 0x100, "struct ng_ui must fit the spare data");
/* struct ng_text (0xc00) ends before NG_UI_OFFSET: common/ng_text.h asserts it (it includes this file) */
_Static_assert(NG_UI_OFFSET + sizeof(struct ng_ui) <= NG_APPLY_OFFSET, "struct ng_ui runs into struct ng_apply");
_Static_assert(NG_APPLY_OFFSET + sizeof(struct ng_apply) <= NG_SPARE_PATCH_LO, "struct ng_apply runs into the patches' words");

#endif
