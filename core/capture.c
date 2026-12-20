/* capture.c - the debug capture; only in the debug build.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core.h"

#ifdef NG_DEBUG_BUILD
/* --- the debug capture: one working picture (shaders/probe/view) into block 2, for the loader to read out ---
 * Returns 1 when `run` was filled for this frame's list. */
extern const uint8_t ng_probe_view[], ng_probe_view_end[];
static uint32_t capture_seen, capture_value, capture_req_now;
/* the loader reads the finished picture out of block 2 from its own thread, some flips later, and then writes
 * capture_read: block 2 stays the capture's until then, for this many shown flips after the picture is done at most
 * (a loader that went away). Meanwhile the text layer has no copy of the game's frame there, and the added frames of a
 * frame whose older one has NG's text are the game's newer frame as it is (core/text.c text_older_marked) */
#define CAPTURE_KEEP 600u
static uint32_t capture_kept, capture_kept_at;

/* last_block: NG's block with the frame it flipped last (core/show.c: its scan-out buffers take turns, four of them) */
int capture_run(struct run *run, uint32_t index, uint32_t value, uint32_t last_block)
{
    const struct ngs_header *sh = (const struct ngs_header *)ng_probe_view;
    const struct ng_apply *a = (const struct ng_apply *)((const uint8_t *)g + NG_APPLY_OFFSET);
    const uint32_t req = g->capture_req;
    if (req == capture_seen || capture_value || !shown_w || a->magic != NG_APPLY_MAGIC || (a->seq & 1) || !a->calls)
        return 0;
    capture_seen = req;
    struct ng_image plain;
    const struct ngs_binding *b[7];
    for (uint32_t i = 0; i < 7; i++)
        b[i] = ng_shader_binding(sh, i);
    if (ng_shader_check(ng_probe_view, (uint32_t)(ng_probe_view_end - ng_probe_view)) != 0 || !b[0] || !b[1] || !b[2] ||
        !b[3] || !b[4] || !b[5] || !b[6] || b[1]->stride != 48 || b[6]->stride != 48 || b[5]->stride != 32 || sh->table_bytes > 2 * TABLE2_STEP ||
        g->gpu_bytes < OFF_CODE5 + sh->code_bytes || sh->code_bytes > VIEW_CODE_ROOM || sh->address32_hi != shader->address32_hi ||
        ng_image_linear(&plain, NG_FMT_RGBA8, VIEW_W, VIEW_H) != 0 || plain.pitch != VIEW_W || plain.bytes > launch->block_bytes)
        return 0;
    copy(gpu + OFF_CODE5, (const uint8_t *)sh + sh->header_bytes, sh->code_bytes);
    flush(gpu + OFF_CODE5, sh->code_bytes);
    stage_block(OFF_UBO6, VIEW_W, VIEW_H, 0.0f);
    uint8_t *const table = gpu + OFF_TABLE2 + TABLE_VIEW * TABLE2_STEP;
    uint32_t entry[12];
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + OFF_UBO6, UBO_BYTES);
    copy(table + b[0]->offset, entry, 16);
    struct ng_image shown;
    ng_image_tiled(&shown, NG_FMT_RGBA8, shown_w, shown_h);
    /* debug_view 4: the frame NG added one frame ago, in place of the game's */
    shown.address = NG_SW(&cfg, debug_view) == 4 || NG_SW(&cfg, debug_view) == 8 || NG_SW(&cfg, debug_view) == 9 || NG_SW(&cfg, debug_view) >= 11 ? launch->block_at[last_block] : launch->game_buffer[index];
    ng_desc_sampled_image(entry, &shown, NG_NEAREST);
    copy(table + b[1]->offset, entry, 48);
    shown.address = launch->game_buffer[1 - index]; /* the game's frame before this one */
    ng_desc_sampled_image(entry, &shown, NG_BILINEAR);
    copy(table + b[6]->offset, entry, 48);
    for (uint32_t i = 0; i < NG_APPLY_IMAGES; i++) { /* the game's own words for its images: they name the layout
                                                       * and the compression data, which NG cannot know */
        copy(entry, (const void *)a->words[i], 32);
        copy(table + b[2 + i]->offset, entry, 48);
    }
    plain.address = launch->block_at[2];
    ng_desc_storage_image(entry, &plain);
    copy(table + b[5]->offset, entry, 32);
    flush(table, 2 * TABLE2_STEP);
    *run = (struct run){ sh, OFF_CODE5, TABLE_VIEW, VIEW_W, VIEW_H };
    capture_value = value;
    capture_req_now = req;
    g->capture_view = (uint32_t)NG_SW(&cfg, debug_view);
    return 1;
}

/* block 2 holds a picture not read out yet: the text layer does not copy into it (core/text.c) */
int capture_busy(void)
{
    if (capture_kept && (g->capture_read == capture_req_now || (uint32_t)g->show_flips - capture_kept_at >= CAPTURE_KEEP))
        capture_kept = 0;
    return capture_value != 0 || capture_kept;
}

void capture_check(uint32_t done)
{
    if (!capture_value || done < capture_value)
        return;
    flush((const void *)(uintptr_t)launch->block_at[2], (uint64_t)VIEW_W * VIEW_H * 4);
    g->capture_at = launch->block_at[2];
    g->capture_w = VIEW_W, g->capture_h = VIEW_H;
    g->capture_done = capture_req_now;
    capture_value = 0;
    capture_kept = 1, capture_kept_at = (uint32_t)g->show_flips;
}
#endif
