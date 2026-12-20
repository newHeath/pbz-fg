/* pbzapplystub.c - the upscaler blob for PBZ's direct call (ng_game.direct).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * PBZ calls its TSR through a direct call instruction (0x23b0cf0) and creates its depth and motion images through two
 * FRDGBuilder::CreateTexture calls inside it. The loader redirects the call instruction here and the two CreateTexture
 * calls to the capture blobs (core/pbzcap.c); those store the returned FRDGTexture objects and count the hits. The core
 * reads their T# descriptors at the flip (core/pbz.c), when they are ready, and this blob calls the core's after-apply
 * (the snapshot) as the generic applystub does for a game with an upscaler table.
 *
 * Same rules as the other stubs: execute-only code pages, no data, no strings, no compiler-made calls. The one
 * address is the movabs placeholder the loader patches.
 */
#include <stdint.h>

#include "../common/ng_apply.h"

typedef uint64_t (*apply_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef void (*after_fn)(struct ng_apply *, uint64_t);

#define THREAD_CONTEXT 0x28u /* the render thread keeps its context's address this far below its thread pointer */

static inline __attribute__((always_inline)) struct ng_apply *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e3341505a, %0" : "=r"(p)); /* NG_APPLYSTUB_PLACEHOLDER */
    return (struct ng_apply *)(uintptr_t)p;
}

__attribute__((section(".text.entry"), used))
uint64_t ng_pbzapplystub(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    struct ng_apply *p = block();
    /* the capture stubs write words[]/object[] while words_at is 0: the core reads none of them */
    p->words_at[NG_APPLY_MOTION] = 0;
    p->words_at[NG_APPLY_DEPTH] = 0;
    p->pbz_hits[0] = 0;
    p->pbz_hits[1] = 0;
    const uint64_t result = ((apply_fn)p->fn_original)(a, b, c, d, e, f);
    if (p->pbz_hits[0] && p->pbz_hits[1]) {
        /* the core reads the descriptors from these objects at the flip (core/pbz.c) */
        p->cut = 0;
        p->fov = 0;
    }
    p->calls++;
    p->busy++;
    __asm__ volatile("mfence" : : : "memory"); /* busy is seen before fn_after is read */
    const uint64_t after = p->fn_after;
    if (after) {
        uint64_t self;
        __asm__ volatile("movq %%fs:0, %0" : "=r"(self));
        ((after_fn)after)(p, *(const volatile uint64_t *)(uintptr_t)(self - THREAD_CONTEXT));
    }
    p->busy--;
    return result;
}
