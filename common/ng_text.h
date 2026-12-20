/* ng_text.h - what the loader and the core share for the text on screen: the stats, the banner, the intro.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The block lives in the game's spare data with struct ng_shared, NG_TEXT_OFFSET further on: after struct ng_launch
 * (0x800 .. 0x988) and before struct ng_ui of the UI masks (0xd00), so also clear of struct ng_apply (0xe00) and of the
 * two game patches' words at 0xf00 .. 0xf90 (common/ng_ui.h).
 * The loader writes it before the flip hook is set, the stats again each second, and clears its place at the end and
 * when the hook could not be set, whether or not it went in. The core writes its C fields only into a block the loader
 * wrote (the magic): else the game's spare data there stays zero for a later attach.
 *
 *   L   written by the loader
 *   C   written by the core
 */
#ifndef NG_TEXT_SHARED_H
#define NG_TEXT_SHARED_H

#include <stdint.h>

#include "ng_apply.h"
#include "ng_launch.h"
#include "ng_stats.h"
#include "ng_ui.h"

#define NG_TEXT_MAGIC  0x31545854474e5350ull /* "PSNGTXT1" */
#define NG_TEXT_OFFSET 0xc00u               /* from struct ng_shared */
#define NG_TEXT_HOLD_S 12u                  /* the loader keeps a stopped stage's core at most this long for its banner */

/* what the banner says (core/textinfo.c has the words). Each is shown once a session */
enum ng_text_banner {
    NG_BANNER_NONE,
    NG_BANNER_START,         /* the version, the frame rates and the generator */
    NG_BANNER_FSR3_MEMORY,   /* FSR3 was chosen, the game had too little memory free: MOTION runs */
    NG_BANNER_FSR3_4K,       /* FSR3 was chosen, the output is not 4K: MOTION runs */
    NG_BANNER_FSR3_UNUSABLE, /* FSR3 was chosen, its shaders do not fit: MOTION runs */
    NG_BANNER_HDR_PAUSED,    /* the game's HDR changed without a new registration: paused (core/hdr.c) */
    NG_BANNER_NO_MOTION,     /* the game's upscaler is not hooked: the frames are only mixed */
    NG_BANNER_NO_120HZ,      /* a 120 Hz mode was chosen, the output is not 120 Hz */
    NG_BANNER_REFUSED,       /* the system took no added frame: frame generation stopped */
    NG_BANNER_RATE,          /* the system refused the frame rate: frame generation did not start */
    NG_BANNER_COUNT
};

/* why the intro ended (core/textinfo.c ti_intro_step; the loader's status line names them, loader/text.h) */
#define NG_INTRO_TRACE 12u /* 48 s: one each NG_INTRO_TRACE_MS */
#define NG_INTRO_TRACE_MS 4000u
enum ng_intro_end {
    NG_INTRO_NOT_YET,
    NG_INTRO_OFF,           /* intro=0 */
    NG_INTRO_WORLD_FIRST,   /* the game's world ran before the logo was shown (NG came in late, or during its first
                             * look): no logo */
    NG_INTRO_PICTURE_FIRST, /* the game's own pictures never gave way to black (TI_LIT_RUNS measurements in a row)
                             * while NG looked: no logo */
    NG_INTRO_UNMEASURED,    /* no measurement of the picture came back: no logo */
    NG_INTRO_PICTURE,       /* shown, then the game's own picture came */
    NG_INTRO_WORLD,         /* shown, then the game's world ran */
    NG_INTRO_TIME,          /* shown for the time limit */
    NG_INTRO_BLIND,         /* shown for the short time limit: the upscaler's hook is not in, the world cannot be seen */
    NG_INTRO_DEPTH,         /* frame generation waited (the core went in early) and the game's frames are registered
                             * 10-bit, a depth NG decides only once the stage shows: no logo */
    NG_INTRO_BLACK_ONLY,    /* only black was measured while NG looked, never the game's own picture before it: no
                             * logo (the logo comes on the black after the game's loading screens) */
    NG_INTRO_END_COUNT
};

struct ng_text {
    uint64_t magic;            /* L  NG_TEXT_MAGIC; 0 = no block: the core shows no version and no patch counts */
    char version[32];          /* L  NG's version, ends in 0 */
    uint32_t patches_on;       /* L  the game's own patches in at this start (applied now or there already) */
    uint32_t patches_refused;  /* L  ... asked for but not applied */
    uint32_t xml_on;           /* L  players' XML entries in */
    uint32_t xml_refused;      /* L */
    struct ng_stats stats;     /* L  once a second while the core stays */
    volatile uint32_t hold;    /* C  1 = the stage ended and its banner is on screen: the loader leaves the core in
                                *    (at most NG_TEXT_HOLD_S), it stops it when this is 0 */
    volatile uint32_t frames;  /* C  frames the text layer was drawn into */
    volatile uint32_t skipped; /* C  frames it was left out of: its tables were still in use */
    volatile uint8_t intro;    /* C  the intro's state: 0 waits, 1 looks at the picture, 2 shown, 3 fading, 4 over */
    volatile uint8_t banner;   /* C  enum ng_text_banner on screen now */
    volatile uint8_t intro_end;       /* C  enum ng_intro_end */
    volatile uint8_t intro_early;     /* C  1 = the text layer could first draw while frame generation waited for the
                                       *    loader (the core went in early for the logo, struct ng_shared fg_hold) */
    volatile uint8_t intro_trace[NG_INTRO_TRACE]; /* C  1 + a quarter of the measurement in each 4 s from the first
                                                   *    look (the game's loading screens take tens of seconds); 0 = none */
    volatile uint32_t intro_shown_ms; /* C  how long the logo was up before it faded; 0 = never */
    volatile uint32_t intro_black_ms; /* C  from the first frame the text layer could draw to the first measurement
                                       *    of the game's own picture while the logo was up: when the black the logo
                                       *    came on (after the game's loading screens) ended; 0 = none seen */
    volatile uint16_t intro_lit;      /* C  the last measurement under the logo (clear of its outline): texels not
                                       *    black, per 1000 (two bytes: the struct is full, its last two are menu_hides) */
    volatile uint16_t intro_first;    /* C  1 + intro_lit of the first measurement (the first look); 0 = none */
    volatile uint16_t mark_frames;    /* C  frames that got NG's mark in place of the game's VI (pause_mark), held at
                                       *    65535 */
    volatile uint16_t menu_hides;     /* C  times the counter (fps_counter) went away for a menu (core/text.c in_menu),
                                       *    held at 65535: one a menu the player opens or a loading screen; many more
                                       *    in play is the counter blinking where the game's upscaler calls come in
                                       *    bursts */
};

_Static_assert(NG_LAUNCH_OFFSET + sizeof(struct ng_launch) <= NG_TEXT_OFFSET, "struct ng_launch runs into struct ng_text");
_Static_assert(NG_TEXT_OFFSET + sizeof(struct ng_text) <= NG_UI_OFFSET, "struct ng_text runs into struct ng_ui");
_Static_assert(NG_TEXT_OFFSET + sizeof(struct ng_text) <= NG_APPLY_OFFSET, "struct ng_text runs into struct ng_apply");
_Static_assert(NG_TEXT_OFFSET + sizeof(struct ng_text) <= NG_SPARE_PATCH_LO || NG_TEXT_OFFSET >= NG_SPARE_PATCH_HI,
               "struct ng_text runs into the game patches' words");

#endif
