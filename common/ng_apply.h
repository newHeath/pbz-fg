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
    uint32_t pbz_direct;       /* L  set before the first PBZ frame */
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
    union {
        uint64_t fov_object;    /* L  generic upscaler only */
        struct {
            uint32_t pbz_epoch; /* A  odd while TSR is producing the pair */
            uint32_t pbz_view;  /* A  active width in high 16 bits, height in low 16 */
        };
    };
    uint32_t fov_last;          /* L  their place in it: the last field of view, the limit 4 bytes on */
    volatile uint32_t pbz_diag_dim; /* C  PBZ extract last seen (width << 16) | height on mismatch */
    /* the texture LOD bias below the output (ps5-mvfg's Texture detail AUTO, by Sword: m3b3/lod_bias.inc). The game's
     * apply reads the mode in its object at each call: 0 no bias, 1 one made from the render and output widths, 2 a
     * value of its own; when the bias changes it re-makes its samplers itself. With lod_want the blob writes 1 right
     * before the game's function, on the same thread, only for fov_object and only while the render is narrower than
     * the output; else it puts the game's own mode back (only if it wrote one). A game mode above 2 at the first
     * write: nothing is written for the game's life (lod_refused).
     * PBZ never runs the generic LOD path and reuses these 16 bytes for RHI pin diagnostics (core/pbz.c). */
    union {
        struct {
            uint16_t lod_mode;          /* L  the mode's place in fov_object, 0 = none (nothing written) */
            uint16_t lod_sizes;         /* L  the render width's place in it; the output width 8 bytes on */
            volatile uint8_t lod_want;  /* L  1 = AUTO (the setting lod_bias) */
            volatile uint8_t lod_active; /* A  1 = the blob's mode is in, the game's own is in lod_saved */
            volatile uint16_t lod_writes; /* A */
            volatile uint32_t lod_saved; /* A */
            volatile uint32_t lod_refused; /* A  the game's mode + 1 when it was not 0 to 2, else 0 */
        };
        struct {
            volatile uint16_t pbz_pins_active;    /* C  currently held entries in core/pbz.c pins[32] */
            volatile uint16_t pbz_pins_peak;      /* C  high-water mark of active pin entries */
            volatile uint16_t pbz_pins_last_ref;  /* C  completed/unsubmitted entries held at refcount==1 */
            volatile uint16_t pbz_pins_cas_retry; /* C  saturating refcount CAS retries */
            volatile uint32_t pbz_pins_overflow;  /* C  pin acquisitions refused because pins[32] was full */
            volatile uint32_t pbz_pins_last_held; /* C  times a pin entered refcount==1 retention */
        };
    };
    /* PBZ uses the generic object's space for render-thread staging and publishes
     * completed (depth, motion, view) pairs into words[NG_APPLY_COLOUR] (32 unused
     * bytes on PBZ, since words_at[NG_APPLY_COLOUR] stays 0) guarded by pbz_epoch
     * during the ~5 ns commit in ng_pbz_end(), so the flip thread never races
     * ng_pbz_begin() of the next frame. */
    volatile uint32_t pbz_hits[2]; /* A  staging hits for the in-flight TSR call */
};

_Static_assert(NG_APPLY_OFFSET + sizeof(struct ng_apply) <= 0x1000, "struct ng_apply must fit the spare data");

struct ng_pbz_pub {
    volatile uint64_t depth;
    volatile uint64_t motion;
    volatile uint32_t view;
    volatile uint32_t seq;
    volatile uint64_t prev_depth; /* previous published depth; prev motion in object[0], prev view in fov_limit */
};
_Static_assert(sizeof(struct ng_pbz_pub) <= sizeof(((struct ng_apply *)0)->words[NG_APPLY_COLOUR]),
               "ng_pbz_pub must fit in words[NG_APPLY_COLOUR]");

static inline __attribute__((always_inline)) struct ng_pbz_pub *ng_pbz_pub_slot(struct ng_apply *a)
{
    return (struct ng_pbz_pub *)(uintptr_t)&a->words[NG_APPLY_COLOUR][0];
}

/* A single TSR/PSSR producer. Staging fields are reset at entry without touching the
 * last published snapshot in ng_pbz_pub_slot(). On exit, the prior pair shifts to the
 * backup slot and the new (depth, motion, view) pair commits in ~5 ns under pbz_epoch. */
static inline __attribute__((always_inline)) void ng_pbz_begin(struct ng_apply *a)
{
    a->pbz_hits[0] = 0;
    a->pbz_hits[1] = 0;
    a->pbz_view = 0;
}

static inline __attribute__((always_inline)) void ng_pbz_end(struct ng_apply *a)
{
    if (a->pbz_hits[0] && a->pbz_hits[1]) {
        const uint64_t d = a->object[NG_APPLY_DEPTH], m = a->object[NG_APPLY_MOTION];
        if (d && m) {
            struct ng_pbz_pub *pub = ng_pbz_pub_slot(a);
            const uint32_t ep = __atomic_load_n(&a->pbz_epoch, __ATOMIC_RELAXED);
            __atomic_store_n(&a->pbz_epoch, ep + 1u, __ATOMIC_RELEASE);
            __asm__ volatile("" ::: "memory");
            pub->prev_depth = pub->depth;
            a->object[NG_APPLY_COLOUR] = pub->motion;
            a->fov_limit = pub->view;
            pub->depth = d;
            pub->motion = m;
            pub->view = a->pbz_view;
            pub->seq = (ep >> 1) + 1u;
            __atomic_store_n(&a->pbz_epoch, ep + 2u, __ATOMIC_RELEASE);
        }
    }
}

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

/* the PBZ CreateTexture capture stubs: the loader patches struct ng_apply and CreateTexture over these */
#define NG_PBZCAP_PLACEHOLDER        0x5a5a474e50425a43ull
#define NG_PBZCAP_CREATE_PLACEHOLDER 0x5a5a474e50424354ull

/* the PBZ PS5 Pro PSSR (SIE_MFSR) stub placeholders and ViewRect mode bit */
#define NG_PBZMFSR_PLACEHOLDER       0x5a5a474e4d465352ull
#define NG_PBZMFSR_ORIG_PLACEHOLDER  0x5a5a474e4d464f52ull
#define NG_PBZ_VIEW_MFSR             0x80000000u

#endif
