/* pbzcap.c - capture the PBZ TSR depth/motion FRDGTexture objects at FRDGBuilder::CreateTexture.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Built twice: PBZCAP_SLOT 0 (depth) and 1 (motion). The loader patches the two call sites to these entries and the
 * movabs block placeholder to struct ng_apply. As in v0.3, only the returned texture object and a hit count are
 * noted here; the T# descriptor is not ready at CreateTexture. The apply blob extracts and validates the descriptors
 * after the TSR wrapper returns. The motion texture's Extent.Y is bumped by 2 (v0.3) so FRenderTargetPool never
 * aliases VelocityFlatten with SceneColor; the core uses the depth image's render height for the snapshot.
 */
#include <stdint.h>

#include "../common/ng_apply.h"

#ifndef PBZCAP_SLOT
#define PBZCAP_SLOT 0
#endif
#if PBZCAP_SLOT == 0
#define PBZCAP_ENTRY ng_pbzcap_depth
#define PBZCAP_APPLY NG_APPLY_DEPTH
#else
#define PBZCAP_ENTRY ng_pbzcap_motion
#define PBZCAP_APPLY NG_APPLY_MOTION
#endif

typedef void *(*create_fn)(void *gb, const void *desc, const uint16_t *name, uint32_t flags);

static inline __attribute__((always_inline)) struct ng_apply *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e50425a43, %0" : "=r"(p)); /* NG_PBZCAP_PLACEHOLDER */
    return (struct ng_apply *)(uintptr_t)p;
}

__attribute__((section(".text.entry"), used))
void *PBZCAP_ENTRY(void *gb, const void *desc, const uint16_t *name, uint32_t flags)
{
    uint64_t fn;
    __asm__ volatile("movabsq $0xdb1360, %0" : "=r"(fn)); /* FRDGBuilder::CreateTexture */
    void *tex;
#if PBZCAP_SLOT == 1
    if (desc) {
        uint8_t dcopy[96];
        const volatile uint8_t *src = (const volatile uint8_t *)desc;
        for (uint32_t i = 0; i < sizeof dcopy; i++)
            dcopy[i] = src[i];
        uint32_t h = (uint32_t)dcopy[0x28] | ((uint32_t)dcopy[0x29] << 8) | ((uint32_t)dcopy[0x2a] << 16) |
                     ((uint32_t)dcopy[0x2b] << 24);
        if (h >= 720u && h <= 1580u) {
            h += 2u;
            dcopy[0x28] = (uint8_t)h;
            dcopy[0x29] = (uint8_t)(h >> 8);
            dcopy[0x2a] = (uint8_t)(h >> 16);
            dcopy[0x2b] = (uint8_t)(h >> 24);
        }
        tex = ((create_fn)fn)(gb, dcopy, name, flags | 1u);
    } else {
        tex = ((create_fn)fn)(gb, desc, name, flags | 1u);
    }
#else
    tex = ((create_fn)fn)(gb, desc, name, flags | 1u);
#endif
    if (tex)
        *((volatile uint8_t *)tex + 25) |= 0x10u; /* FRDGResource::bForceNonTransient (keeps only this texture pooled) */
    struct ng_apply *p = block();
    p->object[PBZCAP_APPLY] = (uint64_t)(uintptr_t)tex;
    p->pbz_hits[PBZCAP_SLOT]++;
    return tex;
}
