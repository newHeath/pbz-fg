/* ng_apply.h - what NG learns from the game's upscaler each frame.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game runs its upscaler once a frame through an entry of the upscaler's table of functions (the game
 * profile says which). That call gets the frame's colour, depth and motion images. The loader points the entry
 * at a small blob (core/applystub.c) that notes how the game describes those three images to the GPU, then
 * runs the game's own function. The block below sits in the game's spare data after struct ng_launch.
 *
 *   L   written by the loader before the hook is set
 *   A   written by the blob, on the game's render thread
 */
#ifndef NG_APPLY_H
#define NG_APPLY_H

#include <stdint.h>

#define NG_APPLY_MAGIC  0x31594c5050414e47ull /* "GNAPPLY1" */
#define NG_APPLY_OFFSET 0xe00u                /* from struct ng_shared */

enum { NG_APPLY_COLOUR, NG_APPLY_DEPTH, NG_APPLY_MOTION, NG_APPLY_IMAGES };

struct ng_apply {
    uint64_t magic;            /* L */
    uint64_t fn_original;      /* L  the game's own function: the blob always ends in it */
    volatile uint64_t calls;   /* A */
    volatile uint32_t seq;     /* A  odd while the fields below are being written */
    volatile uint32_t cut;     /* A  the game's "the camera jumped" byte for this frame */
    volatile uint32_t fov;     /* A  the field of view, the bits of a float */
    volatile uint32_t pad;
    volatile uint64_t object[NG_APPLY_IMAGES];   /* A  the game's image objects, 0 = none given */
    volatile uint64_t words_at[NG_APPLY_IMAGES]; /* A  where the game keeps each image's 8 descriptor words */
    volatile uint32_t words[NG_APPLY_IMAGES][8]; /* A  those words: address, format, size, layout */
    volatile uint64_t fn_after; /* C  0, or the core's function the blob calls after the game's own, with this block
                                 *    and the render thread's context (see core/motion.c, the snapshot) */
    volatile uint32_t busy;     /* A  not 0 while the blob may be inside fn_after */
    volatile uint32_t pbz_diag; /* C  PBZ extract status: b0..7 depth, b8..15 motion, b16..31 last fmt */
    /* camera cuts (core/scene.c), the game's own test as ps5-mvfg makes it (Sword, mvview.inc): a new history when
     * the byte `cut` is set, or when the field of view moved more than the upscaler's limit from its last one. The
     * last one is read before the game's function overwrites it; the blob has no floating point, the core compares */
    volatile uint32_t cuts;     /* A  calls with `cut` set, all of them (two calls in one frame of the game miss none) */
    volatile uint32_t fov_read; /* A  1 = the two below are this call's (the upscaler called is the one at fov_object) */
    volatile uint32_t fov_was;  /* A  the upscaler's last field of view before this call, the bits of a float */
    volatile uint32_t fov_limit; /* A  the upscaler's limit for a jump of it, the bits of a float */
    uint64_t fov_object;        /* L  the upscaler object that keeps those two, 0 = none (no field of view test) */
    uint32_t fov_last;          /* L  their place in it: the last field of view, the limit 4 bytes on */
    volatile uint32_t pbz_diag_dim; /* C  PBZ extract last seen (width << 16) | height on mismatch */
    /* the texture LOD bias below the output (ps5-mvfg's Texture detail AUTO, by Sword: m3b3/lod_bias.inc). The game's
     * apply reads the mode in its object at each call: 0 no bias, 1 one made from the render and output widths, 2 a
     * value of its own; when the bias changes it re-makes its samplers itself. With lod_want the blob writes 1 right
     * before the game's function, on the same thread, only for fov_object and only while the render is narrower than
     * the output; else it puts the game's own mode back (only if it wrote one). A game mode above 2 at the first
     * write: nothing is written for the game's life (lod_refused) */
    uint16_t lod_mode;          /* L  the mode's place in fov_object, 0 = none (nothing written) */
    uint16_t lod_sizes;         /* L  the render width's place in it; the output width 8 bytes on */
    volatile uint8_t lod_want;  /* L  1 = AUTO (the setting lod_bias) */
    volatile uint8_t lod_active; /* A  1 = the blob's mode is in, the game's own is in lod_saved */
    volatile uint16_t lod_writes; /* A */
    volatile uint32_t lod_saved; /* A */
    volatile uint32_t lod_refused; /* A  the game's mode + 1 when it was not 0 to 2, else 0 */
    /* A game whose upscaler is called directly (ng_game.direct): the two CreateTexture capture stubs write the
     * image's words[] and object[] directly while words_at is 0, then count the hit; the apply blob puts the words_at
     * pointers and the seqlock back after the game's upscaler returns. 0 = depth, 1 = motion. */
    volatile uint32_t pbz_hits[2]; /* A  captured for this call */
};

_Static_assert(NG_APPLY_OFFSET + sizeof(struct ng_apply) <= 0x1000, "struct ng_apply must fit the spare data");

#ifndef NG_APPLY_MID_COPY
#define NG_APPLY_MID_COPY(a) ((void)(a)) /* tests/host/apply_test.c: a call of the blob in the middle of the copy */
#endif

/* The motion and depth images' 16 descriptor words (motion first) as one call of the blob wrote them, read on another
 * thread than the blob's: seq before the copy and after it, even and the same (a seqlock). The blob may run its whole
 * odd-to-even write while the words are copied; a copy that mixes two calls' words passes a test of seq after it, and
 * gives a descriptor of the new address with the old size or layout. x86 keeps loads in order with loads, so the
 * compiler's barriers are enough. 1 = `words` describes both images; 0 = none given, or the blob wrote meanwhile (the
 * next flip reads again) */
static inline int ng_apply_words(const struct ng_apply *a, uint32_t words[16])
{
    const uint32_t seq = a->seq;
    __asm__ volatile("" ::: "memory");
    for (int i = 0; i < 8; i++)
        words[i] = a->words[NG_APPLY_MOTION][i];
    NG_APPLY_MID_COPY(a);
    for (int i = 0; i < 8; i++)
        words[8 + i] = a->words[NG_APPLY_DEPTH][i];
    const int given = a->words_at[NG_APPLY_MOTION] && a->words_at[NG_APPLY_DEPTH];
    __asm__ volatile("" ::: "memory");
    return !(seq & 1) && a->seq == seq && given && words[0] && words[8];
}

/* the blob: the loader patches the address of struct ng_apply over this value */
#define NG_APPLYSTUB_PLACEHOLDER 0x5a5a474e3341505aull

/* the PBZ CreateTexture capture stubs: the loader patches the address of struct ng_apply over this */
#define NG_PBZCAP_PLACEHOLDER 0x5a5a474e50425a43ull

#endif
