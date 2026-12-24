/* pbz.c - Phantom Blade Zero's TSR image descriptors at the flip.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * PBZ's direct hook (ng_game.direct) captures the FRDGTexture objects the TSR function creates; it cannot read their
 * T# descriptors at CreateTexture (they are not ready). v0.3 scanned them at the flip. The core does the same here:
 * in core_flip, before show() asks MOTION/FSR3 what the frame's images are, the two objects are scanned for the T#
 * descriptors with the depth/motion format and the words are copied into the apply block. The generic upscaler table
 * path fills words[] itself; its pbz_hits stay 0, so this does nothing for it.
 */
#include "core.h"
#include "fx.h"

typedef int32_t (*vq_fn)(const void *, int32_t, void *, uint64_t);

/* what v0.3 checked with msync: the pointer is in a readable mapping of the game's heap/GPU range */
static int ptr_ok(uint64_t p, uint32_t len)
{
    if (!g->fn_virtual_query || p < 0x1000000000ull || p >= 0x20000000000ull || (p & 3u))
        return 0;
    struct ng_fx_vq q;
    if (((vq_fn)g->fn_virtual_query)((const void *)(uintptr_t)p, 0, &q, sizeof q) != 0)
        return 0;
    if (p < q.start || p >= q.end || (uint64_t)len > q.end - p)
        return 0;
    return (q.prot & 1) != 0;
}

/* v0.3's pin: keep the RHI texture alive while the next frame's snapshot still names it */
static uint64_t pinned[32];
static uint32_t pins;
static int direct_seen;

static void pin_rhi(uint64_t rhi)
{
    for (uint32_t i = 0; i < pins; i++)
        if (pinned[i] == rhi)
            return;
    if (pins >= 32u)
        return;
    const int32_t cur = *(const volatile int32_t *)(uintptr_t)(rhi + 8);
    if (cur >= 1 && cur <= 64) {
        __atomic_fetch_add((int32_t *)(uintptr_t)(rhi + 8), 1, __ATOMIC_RELAXED);
        pinned[pins++] = rhi;
    }
}

/* extract status codes stored in ng_apply.pbz_diag (b0..7 depth, b8..15 motion):
 * 0=not run, 1=ok, 2=rdg ptr_ok fail, 3=rhi ptr_ok fail, 4=no T#, 5=bad base, 6=bad dims, 7=bad fmt, 8=no vq */
static int extract(uint64_t rdg, uint32_t want_fmt, volatile uint32_t out[8],
                   uint8_t *why_out, uint16_t *fmt_out, uint32_t *dim_out)
{
    if (!g->fn_virtual_query) {
        *why_out = 8u;
        return 0;
    }
    if (!ptr_ok(rdg, 64)) {
        *why_out = 2u;
        return 0;
    }
    const uint8_t *t = (const uint8_t *)(uintptr_t)rdg;
    const uint64_t rhi = *(const volatile uint64_t *)(t + 0x10);
    if (!ptr_ok(rhi, 512)) {
        *why_out = 3u;
        return 0;
    }
    const volatile uint32_t *u32 = (const volatile uint32_t *)(uintptr_t)rhi;
    uint8_t best_why = 4u;
    uint16_t best_fmt = 0u;
    uint32_t best_dim = 0u;
    for (int dw = 16; dw + 8 <= 128; dw += 2) {
        const volatile uint32_t *d = u32 + dw;
        const uint32_t tp = d[3] >> 28;
        if (tp != 9u && tp != 10u)
            continue;
        const uint64_t base_a = ((uint64_t)d[0] << 8) | ((uint64_t)(d[1] & 0xffu) << 40);
        const uint32_t width = (((d[2] & 0x3fffu) << 2) | (d[1] >> 30)) + 1u;
        const uint32_t height = ((d[2] >> 14) & 0xffffu) + 1u;
        const uint32_t fmt = (d[1] >> 20) & 0x1ffu;
        if ((base_a & 0xfffull) || base_a < 0x1000000000ull || base_a >= 0x20000000000ull) {
            if (best_why < 5u)
                best_why = 5u;
            continue;
        }
        if (width < 1280u || width > 2816u || height < 720u || height > 1584u) {
            if (best_why < 6u) {
                best_why = 6u;
                best_fmt = (uint16_t)fmt;
                best_dim = (width << 16) | (height & 0xffffu);
            }
            continue;
        }
        if (fmt != want_fmt) {
            if (best_why < 7u) {
                best_why = 7u;
                best_fmt = (uint16_t)fmt;
                best_dim = (width << 16) | (height & 0xffffu);
            }
            continue;
        }
        pin_rhi(rhi);
        for (int i = 0; i < 8; i++)
            out[i] = d[i];
        *why_out = 1u;
        *fmt_out = (uint16_t)fmt;
        *dim_out = (width << 16) | (height & 0xffffu);
        return 1;
    }
    *why_out = best_why;
    if (best_fmt)
        *fmt_out = best_fmt;
    if (best_dim)
        *dim_out = best_dim;
    return 0;
}

/* 1 = this game uses the PBZ direct hook (the core's snapshot must go into the game's DCB at the flip, because the
 * TSR wrapper call site has no GTA VI-style render-thread context) */
int pbz_direct_mode(void)
{
    return direct_seen;
}

void pbz_apply_extract(struct ng_apply *a)
{
    if (!a || a->magic != NG_APPLY_MAGIC || !a->pbz_hits[0] || !a->pbz_hits[1])
        return;
    direct_seen = 1;
    if (a->words_at[NG_APPLY_DEPTH] && a->words_at[NG_APPLY_MOTION])
        return; /* already extracted for this call */
    uint8_t d_why = 0, m_why = 0;
    uint16_t seen_fmt = 0;
    uint32_t seen_dim = 0;
    const int d_ok = extract(a->object[NG_APPLY_DEPTH], 29u, a->words[NG_APPLY_DEPTH], &d_why, &seen_fmt, &seen_dim);
    const int m_ok = d_ok ? extract(a->object[NG_APPLY_MOTION], 36u, a->words[NG_APPLY_MOTION], &m_why, &seen_fmt, &seen_dim) : 0;
    a->pbz_diag = (uint32_t)d_why | ((uint32_t)m_why << 8) | ((uint32_t)seen_fmt << 16);
    if (seen_dim)
        a->pbz_diag_dim = seen_dim;
    if (!d_ok || !m_ok)
        return;
    a->seq++; /* odd while the pointers are written */
    a->words_at[NG_APPLY_MOTION] = (uint64_t)(uintptr_t)&a->words[NG_APPLY_MOTION][0];
    a->words_at[NG_APPLY_DEPTH] = (uint64_t)(uintptr_t)&a->words[NG_APPLY_DEPTH][0];
    a->seq++; /* even: the core may copy */
}
