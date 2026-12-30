/* pbzapplystub.c - the upscaler blob for PBZ's direct call (ng_game.direct).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * PBZ calls its TSR through a direct call instruction (0x23b0cf0) and creates its depth and motion images through two
 * FRDGBuilder::CreateTexture calls inside it. The loader redirects the call instruction here and the two CreateTexture
 * calls to the capture blobs (core/pbzcap.c); those store the returned FRDGTexture objects and count the hits. The core
 * reads both descriptors at the display flip. PBZ never invokes the generic
 * render-context callback. fn_after only selects the active generator.
 *
 * Same rules as the other stubs: execute-only code pages, no data, no strings, no compiler-made calls. The one
 * address is the movabs placeholder the loader patches.
 */
#include <stdint.h>

#include "../common/ng_apply.h"

typedef uint64_t (*apply_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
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
    ng_pbz_begin(p);
    volatile uint32_t *mb_amt = 0, *mb_max = 0, *mb_ts = 0;
    uint32_t old_amt = 0, old_max = 0, old_ts = 0;
    if (__atomic_load_n(&p->fn_after, __ATOMIC_ACQUIRE) && !(c & 7) && c >= 0x1000000000ull && c <= 0x20000000000ull - 0x1d40) {
        const volatile int32_t *vr = (const volatile int32_t *)(uintptr_t)(c + 0x1d28ull);
        const int32_t x0 = vr[0], y0 = vr[1], x1 = vr[2], y1 = vr[3];
        if (x0 == 0 && y0 == 0 && x1 >= 640 && x1 <= 2816 && y1 >= 360 && y1 <= 1584) {
            __atomic_store_n(&p->pbz_view, ((uint32_t)x1 << 16) | (uint32_t)y1, __ATOMIC_RELAXED);
            mb_amt = (volatile uint32_t *)(uintptr_t)(c + 0x1ae8ull);
            mb_max = (volatile uint32_t *)(uintptr_t)(c + 0x1aecull);
            old_amt = *mb_amt;
            old_max = *mb_max;
            *mb_amt = 0x3f000000u; /* 0.5f (works with Motion Blur OFF, exact 1/4-px scale -> *4.0 = 1.0x) */
            *mb_max = 0x42c80000u; /* 100.0f (unclamped on fast jumps/combat) */
            const uint64_t fam = *(const volatile uint64_t *)(uintptr_t)(c + 0x1d38ull);
            if (!(fam & 7) && fam >= 0x1000000000ull && fam <= 0x20000000000ull - 0x46c) {
                mb_ts = (volatile uint32_t *)(uintptr_t)(fam + 0x468ull);
                old_ts = *mb_ts;
                *mb_ts = 0x3f800000u; /* 1.0f (exact MotionBlurTimeScale, independent of TargetFPS/DeltaTime) */
            }
        }
    }
    const uint64_t result = ((apply_fn)p->fn_original)(a, b, c, d, e, f);
    if (mb_ts)
        *mb_ts = old_ts;
    if (mb_amt) {
        *mb_amt = old_amt;
        *mb_max = old_max;
    }
    ng_pbz_end(p);
    return result;
}
