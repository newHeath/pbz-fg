/* ng_live.h - the render size and the output changed while the game runs (ps5-mvfg's Upscaling page, by Sword:
 * m3b3/upscale_live.inc).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game's own TAA upscaler sets its two scales (render, post chain) in one entry of its table of functions (the
 * game profile's live.size_slot). The game calls it at its size setup, which its device reset runs again, and at every
 * size query. While the setting live_taa is on, the loader points that entry at a small blob (core/sizestub.c, placed
 * after the upscaler's blob, core/applystub.c) that calls the game's function first and then puts the mode's scales
 * over what it stored. A new mode is taken only inside the game's reset, so the queries before it keep the sizes the
 * game's images were made with, and inside it the size setup, the upscaler and the re-made images all see the new
 * mode together. The loader asks for the reset as the game's own setter does: one byte (loader/live.c).
 *
 *   L   written by the loader
 *   B   written by the blob, on any thread of the game that asks for the sizes
 */
#ifndef NG_LIVE_H
#define NG_LIVE_H

#include <stdint.h>

#include "ng_text.h"
#include "ng_ui.h"

#define NG_LIVE_MAGIC  0x314556494c474e5aull /* "ZNGLIVE1" */
#define NG_LIVE_OFFSET 0xc80u                /* from struct ng_shared: after struct ng_text, before struct ng_ui */

/* the scales as the game stores them (floats): its own 2/3 (2560 x 1440 of the 3840-wide display), 1.0 (4K), and
 * ps5-mvfg's two lower renders, 1/2 (1920 x 1080) and 1/3 (1280 x 720) */
#define NG_LIVE_TWO_THIRDS 0x3f2aaaabu
#define NG_LIVE_ONE        0x3f800000u
#define NG_LIVE_HALF       0x3f000000u
#define NG_LIVE_THIRD      0x3eaaaaabu

struct ng_live {
    uint64_t magic;                   /* L */
    uint64_t fn_original;             /* L  the game's own function: the blob always calls it first */
    uint64_t object;                  /* L  the upscaler whose scales the blob changes; any other passes as it is */
    uint64_t in_reset;                /* L  the game's byte that is 1 while its device reset runs */
    uint32_t scales;                  /* L  the render scale's place in the object; the post chain's is 4 bytes on */
    uint32_t top;                     /* L  the render scale the game started with: never a larger one (images made
                                       *    once at the start are that size); 0 = not read yet, nothing changed */
    volatile uint64_t want;           /* L  the mode: render scale (float bits; 0 = as the game started) | the post
                                       *    chain's << 32 (0 = as the game started) */
    volatile uint64_t applied;        /* B  the mode the game's images are made with: `want`, taken inside a reset */
    volatile uint64_t calls;          /* B  every call */
    volatile uint64_t reset_calls;    /* B  the calls inside a reset */
    volatile uint32_t latches;        /* B  modes taken */
    volatile uint32_t last_render;    /* B  the object's two scales after the last call inside a reset */
    volatile uint32_t last_post;
    volatile uint32_t pad;
};

_Static_assert(NG_TEXT_OFFSET + sizeof(struct ng_text) <= NG_LIVE_OFFSET, "struct ng_text runs into struct ng_live");
_Static_assert(NG_LIVE_OFFSET + sizeof(struct ng_live) <= NG_UI_OFFSET, "struct ng_live runs into struct ng_ui");

/* the blob: the loader patches the address of struct ng_live over this value */
#define NG_SIZESTUB_PLACEHOLDER 0x5a5a474e5a49535aull

/* where the size blob starts in the upscaler's piece of code: after the upscaler's blob, on a 64-byte border */
static inline uint32_t ng_live_stub_offset(uint32_t applystub_bytes)
{
    return (applystub_bytes + 63u) & ~63u;
}

#endif
