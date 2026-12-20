/* util.c - the helpers every part of the core uses: memory, the shared block, NG's words and tables.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core.h"

/* --- small helpers (no libc here) --- */
void copy(void *dst, const void *src, uint64_t n)
{
    volatile uint8_t *d = dst;
    const uint8_t *s = src;
    for (uint64_t i = 0; i < n; i++)
        d[i] = s[i];
}

/* push what the CPU wrote out of its cache, so the GPU reads it (and so a later CPU read sees the GPU's bytes) */
void flush(const void *at, uint64_t n)
{
    const uint8_t *p = (const uint8_t *)((uintptr_t)at & ~(uintptr_t)63);
    const uint8_t *const end = (const uint8_t *)at + n;
    for (; p < end; p += 64)
        __asm__ volatile("clflush (%0)" : : "r"(p) : "memory");
    __asm__ volatile("mfence" : : : "memory");
}

int fail(uint32_t why, int64_t detail)
{
    g->detail = detail;
    g->fail = why;
    g->state = NG_ST_FAILED;
    rate_back(); /* the core is not called again: the game's own frame rate */
    return -1;
}

/* NG's words into the game's command buffer, before the game's own flip packet. 0, or it has called fail() */
int put(struct cb_head *cb, const uint32_t *words, uint32_t count)
{
    if (cb->bottom > cb->up || cb->up > cb->down) {
        fail(NG_FAIL_CMD_SPACE, -2);
        return -1;
    }
    uint32_t *const at = ((cb_nop_fn)g->fn_cb_nop)(cb, count);
    const int64_t moved = at ? cb->up - at : -1;
    g->nop_delta = (int32_t)(moved - count);
    if (!at || (moved != count && moved != count + 1)) {
        fail(NG_FAIL_CMD_SPACE, moved); /* the space stays a no-op: harmless */
        return -1;
    }
    copy(at, words, (uint64_t)count * 4);
    if (moved == count + 1)
        at[count] = 0xffff1000u; /* a one-word no-op */
    return 0;
}

uint64_t ticks(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

uint64_t table2(uint32_t which)
{
    return (uint64_t)(uintptr_t)gpu + OFF_TABLE2 + which * TABLE2_STEP;
}

/* table `which`: `sh` has the frame block at binding 0 and `count` images from binding 1 on, the last one written */
void table2_write(uint32_t which, const struct ngs_header *sh, uint64_t ubo, const struct ng_image *images, uint32_t count)
{
    uint8_t *const table = gpu + OFF_TABLE2 + which * TABLE2_STEP;
    uint32_t entry[8];
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + ubo, UBO_BYTES);
    copy(table + ng_shader_binding(sh, 0)->offset, entry, 16);
    for (uint32_t i = 0; i < count; i++) {
        ng_desc_storage_image(entry, &images[i]);
        copy(table + ng_shader_binding(sh, 1 + i)->offset, entry, 32);
    }
    flush(table, TABLE2_STEP);
}

void stage_block_sizes(uint32_t at, uint32_t render_w, uint32_t render_h, uint32_t width, uint32_t height, float phase)
{
    struct frame_block block = { (int32_t)render_w, (int32_t)render_h, (int32_t)width, (int32_t)height, phase, 0, { 0 } };
    ng_cfg_shader_block(&cfg, block.sw, 10);
    copy(gpu + at, &block, sizeof block);
    flush(gpu + at, sizeof block);
}

void stage_block(uint32_t at, uint32_t width, uint32_t height, float phase)
{
    struct frame_block block = { (int32_t)width, (int32_t)height, (int32_t)width, (int32_t)height, phase, 0, { 0 } };
    ng_cfg_shader_block(&cfg, block.sw, 10);
    copy(gpu + at, &block, sizeof block);
    flush(gpu + at, sizeof block);
}

/* the same in two steps, for a frame that has more to put in between: the barrier and the runs, then the marker */
int stage_emit_begin(struct cb_head *cb, const struct run *runs, uint32_t count, uint32_t value)
{
    uint32_t words[NG_BARRIER_WORDS + 3 * NG_DISPATCH_MAX_WORDS];
    struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    ng_emit_barrier(&w, base + OFF_FENCE2, value);
    for (uint32_t i = 0; i < count && i < 3; i++)
        if (ng_emit_dispatch(&w, runs[i].sh, base + runs[i].code_at, table2(runs[i].table),
                             ng_groups(runs[i].width, runs[i].sh->workgroup[0]),
                             ng_groups(runs[i].height, runs[i].sh->workgroup[1])) != 0) {
            fail(NG_FAIL_CMD_SPACE, -3);
            return -1;
        }
    return put(cb, words, (uint32_t)(w.at - words));
}

int stage_emit_end(struct cb_head *cb, uint32_t value)
{
    uint32_t words[NG_DONE_WORDS];
    struct ng_words w = { words, words + NG_DONE_WORDS, 0 };
    ng_emit_done(&w, (uint64_t)(uintptr_t)gpu + OFF_DONE2, value);
    return put(cb, words, (uint32_t)(w.at - words));
}

int stage_emit_runs(struct cb_head *cb, const struct run *runs, uint32_t count, uint32_t value)
{
    uint32_t words[NG_BARRIER_WORDS + 3 * NG_DISPATCH_MAX_WORDS + NG_DONE_WORDS];
    struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    ng_emit_barrier(&w, base + OFF_FENCE2, value); /* what the game drew is in memory before NG reads it */
    for (uint32_t i = 0; i < count && i < 3; i++)
        if (ng_emit_dispatch(&w, runs[i].sh, base + runs[i].code_at, table2(runs[i].table),
                             ng_groups(runs[i].width, runs[i].sh->workgroup[0]),
                             ng_groups(runs[i].height, runs[i].sh->workgroup[1])) != 0) {
            fail(NG_FAIL_CMD_SPACE, -3);
            return -1;
        }
    ng_emit_done(&w, base + OFF_DONE2, value);
    return put(cb, words, (uint32_t)(w.at - words));
}

int stage_emit(struct cb_head *cb, const struct ngs_header *sh, uint32_t code_at, uint32_t which, uint32_t value,
                      uint32_t width, uint32_t height)
{
    const struct run one = { sh, code_at, which, width, height };
    return stage_emit_runs(cb, &one, 1, value);
}
