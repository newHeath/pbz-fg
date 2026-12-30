/* pbzmfsrstub.c - native PS5 Pro PSSR (SIE_MFSR) upscaler blob for PBZ (ng_game.direct.mfsr_*).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * On PS5 Pro, PBZ routes temporal upscaling through FSIE_MFSRUpscaler::AddPasses (vtable slot 0xbb9a500 -> 0x832de60)
 * instead of UE5 TSR (0x233553b -> 0x23b0cf0). The loader redirects that vtable entry here and redirects the
 * SIE_MFSRVelocityBuffer CreateTexture call (0x832e18f) to pbzcap_motion.
 *
 * ABI of FSIE_MFSRUpscaler::AddPasses:
 *   rdi = FOutputs* (sret)
 *   rsi = FSIE_MFSRUpscaler* this
 *   rdx = FRDGBuilder& GraphBuilder
 *   rcx = const FViewInfo& View
 *   r8  = const ITemporalUpscaler::FInputs& PassInputs
 *         +0x28: SceneColor.ViewRect (int32 x0, y0, x1, y1)
 *         +0x38: SceneDepth.Texture (FRDGTextureRef)
 *
 * Same rules as the other stubs: execute-only code pages, no data, no strings, no compiler-made calls.
 */
#include <stdint.h>

#include "../common/ng_apply.h"

typedef uint64_t (*mfsr_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static inline __attribute__((always_inline)) struct ng_apply *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e4d465352, %0" : "=r"(p)); /* NG_PBZMFSR_PLACEHOLDER */
    return (struct ng_apply *)(uintptr_t)p;
}

static inline __attribute__((always_inline)) uint64_t orig_fn(void)
{
    uint64_t fn;
    __asm__ volatile("movabsq $0x5a5a474e4d464f52, %0" : "=r"(fn)); /* NG_PBZMFSR_ORIG_PLACEHOLDER */
    return fn;
}

__attribute__((section(".text.entry"), used))
uint64_t ng_pbzmfsrstub(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    struct ng_apply *p = block();
    ng_pbz_begin(p);
    if (!(e & 7) && e >= 0x100000ull && e <= 0x7fffffffff00ull) {
        const uint64_t depth = *(const volatile uint64_t *)(uintptr_t)(e + 0x38ull);
        if (!(depth & 7) && depth >= 0x1000000000ull && depth <= 0x20000000000ull - 0x40) {
            *((volatile uint8_t *)(uintptr_t)depth + 25) |= 0x10u; /* FRDGResource::bForceNonTransient */
            p->object[NG_APPLY_DEPTH] = depth;
            p->pbz_hits[0] = 1u;
        }
        const volatile int32_t *vr = (const volatile int32_t *)(uintptr_t)(e + 0x28ull);
        const int32_t x0 = vr[0], y0 = vr[1], x1 = vr[2], y1 = vr[3];
        if (x0 == 0 && y0 == 0 && x1 >= 640 && x1 <= 3840 && y1 >= 360 && y1 <= 2160)
            p->pbz_view = ((uint32_t)x1 << 16) | (uint32_t)y1 | NG_PBZ_VIEW_MFSR;
    }
    const uint64_t result = ((mfsr_fn)orig_fn())(a, b, c, d, e, f);
    ng_pbz_end(p);
    return result;
}
