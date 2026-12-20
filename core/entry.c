/* entry.c - the core's way in: it places itself, takes its GPU memory, and routes every flip of the game.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The stub calls ng_core_entry once, then core_flip before every flip of the game. core_flip hands each frame to
 * the stage that runs: the probe (probe.c), then NG's own frames (show.c).
 */
#include "core.h"

struct ng_shared *g;
uint8_t *gpu;
const struct ngs_header *shader;
struct ng_cfg cfg;

/* --- self-relocation: the image is linked at 0 and runs wherever the stub put it --- */
struct rela {
    uint64_t offset, info;
    int64_t addend;
};
extern const struct rela __rela_start[], __rela_end[] __attribute__((visibility("hidden")));
extern uint8_t __image_base[] __attribute__((visibility("hidden")));

static void relocate(void)
{
    uint8_t *const base = __image_base;
    for (const struct rela *r = __rela_start; r < __rela_end; r++)
        if ((uint32_t)r->info == 8) /* R_X86_64_RELATIVE */
            *(uint64_t *)(base + r->offset) = (uint64_t)(uintptr_t)(base + r->addend);
}

/* the loader's request (struct ng_shared flush_req): push the bytes it wrote into NG's menu block out of the CPU's
 * cache, so the GPU reads them. Only bytes inside the menu block the launch block names; any other request is not
 * answered, and the loader then never lets the game use what it wrote */
static void menu_flush(void)
{
    const uint32_t req = g->flush_req;
    if (req == g->flush_done)
        return;
    const struct ng_launch *l = (const struct ng_launch *)(uintptr_t)g->launch_at;
    const uint64_t at = g->flush_at, n = g->flush_bytes;
    if (!l || l->magic != NG_LAUNCH_MAGIC || !l->menu_at || !n || n > l->menu_bytes || at < l->menu_at ||
        at - l->menu_at > l->menu_bytes - n)
        return;
    flush((const void *)(uintptr_t)at, n);
    g->flush_done = req;
}

/* called by the stub on the game's thread before every flip of the game; a = the game's command buffer */
static uint64_t core_flip(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    if (g->state != NG_ST_RUNNING || !a)
        return 0;
    menu_flush();
    const uint32_t now = (uint32_t)g->flips;
    if (g->probe == NG_PROBE_SENT) {
        const uint32_t run = g->probe_runs;
        flush(gpu + OFF_DONE, 4);
        if (*(volatile uint32_t *)(gpu + OFF_DONE) >= run + 1) {
            g->probe_wait_flips = now - sent_at;
            flush(gpu + OFF_IMAGE, PROBE_SIZE * PROBE_SIZE * 4); /* nothing the CPU still holds of the image */
            verify((float)run / (float)NG_PROBE_RUNS);
            last_done = now;
            g->gpu_busy = 0;
        } else if (now - sent_at > PROBE_TIMEOUT) {
            g->probe = NG_PROBE_TIMEOUT; /* and no further run */
            g->gpu_keep = 1;
            g->gpu_busy = 0;
        }
        return 0;
    }
    if (g->probe_runs >= NG_PROBE_RUNS && g->probe_pass == NG_PROBE_RUNS && launch) {
        pbz_apply_extract((struct ng_apply *)((uint8_t *)g + NG_APPLY_OFFSET));
        show(a, b, c, d, e, f, now);
        /* the game's own flip stays as it is, or shows NG's first added frame while the pacer makes the frame's other
         * flips, the game's frame last (core/pace.c) */
        return show_place();
    }
    if (!g->stop && g->probe != NG_PROBE_TIMEOUT && g->probe_runs < NG_PROBE_RUNS && now - last_done >= 2)
        send((struct cb_head *)(uintptr_t)a, g->probe_runs);
    return 0;
}

/* called once by the stub on the game's thread. Returns 0, or it has called fail() */
__attribute__((visibility("default"))) int ng_core_entry(struct ng_shared *s)
{
    relocate();
    g = s;
    if (s->magic != NG_SHARED_MAGIC || s->abi != NG_ABI_VERSION)
        return -2;
    if (!s->fn_alloc_direct || !s->fn_map_direct || !s->fn_cb_nop)
        return -3;
    ng_cfg_defaults(&cfg);

    const uint32_t file_bytes = (uint32_t)(ng_probe_fill_end - ng_probe_fill);
    const int checked = ng_shader_check(ng_probe_fill, file_bytes);
    shader = (const struct ngs_header *)ng_probe_fill;
    if (checked != 0 || shader->code_bytes > OFF_IMAGE - OFF_CODE || shader->table_bytes > OFF_UBO - OFF_TABLE)
        return fail(NG_FAIL_SHADER, checked);
    const struct ngs_binding *b_frame = ng_shader_binding(shader, 0), *b_dst = ng_shader_binding(shader, 1);
    if (!b_frame || b_frame->type != NGS_UNIFORM_BUFFER || !b_dst || b_dst->type != NGS_STORAGE_IMAGE)
        return fail(NG_FAIL_SHADER, -100);

    int64_t phys = 0;
    int32_t rc = -1;
    /* A running game has taken nearly all direct memory: a 2 MiB-aligned block was refused on the first console
     * run (0x80020023). So ask in steps, from the tidiest request to the one the old code is known to get
     * (type 12, page-aligned). The step that worked is reported: it tells which request a game still grants. */
    static const struct { uint32_t align; int32_t type; } ask[] = {
        {GPU_ALIGN, 0}, {GPU_ALIGN_MIN, 0}, {GPU_ALIGN, 12}, {GPU_ALIGN_MIN, 12}};
    s->direct_free_rc = 1;
    if (s->fn_avail_direct) {
        int64_t free_at = 0;
        uint64_t free_bytes = 0;
        s->direct_free_rc = ((avail_fn)s->fn_avail_direct)(0, (int64_t)s->direct_end, GPU_ALIGN_MIN, &free_at, &free_bytes);
        s->direct_free = free_bytes;
    }
    uint32_t step = 0, tries = 0;
    uint64_t gpu_bytes = GPU_BYTES_WANT;
    for (; tries < 8 && rc != 0; tries++) { /* the second round asks for the least the probe can run in */
        step = tries % 4u;
        gpu_bytes = tries < 4 ? GPU_BYTES_WANT : GPU_BYTES_MIN;
        if (s->direct_free_rc == 0 && s->direct_free < gpu_bytes + GPU_RESERVE) {
            rc = NG_NO_ROOM; /* never the game's last memory */
            continue;
        }
        rc = ((alloc_fn)s->fn_alloc_direct)(0, (int64_t)s->direct_end, gpu_bytes, ask[step].align, ask[step].type, &phys);
    }
    if (rc != 0)
        return fail(NG_FAIL_GPU_ALLOC, rc);
    s->gpu_alloc_step = tries;
    void *at = 0;
    rc = ((map_fn)s->fn_map_direct)(&at, gpu_bytes, 0x33, 0, phys, ask[step].align);
    if (rc != 0 || !at) {
        if (s->fn_release_direct)
            ((release_fn)s->fn_release_direct)(phys, gpu_bytes);
        return fail(NG_FAIL_GPU_MAP, rc);
    }
    s->gpu_phys = (uint64_t)phys;
    s->gpu_bytes = gpu_bytes;
    gpu = at;
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    s->gpu_base = base;
    if ((uint32_t)(base >> 32) != shader->address32_hi || (uint32_t)((base + gpu_bytes - 1) >> 32) != shader->address32_hi)
        return fail(NG_FAIL_GPU_WINDOW, (int64_t)(base >> 32));

    /* fence, shader code, resource table: written once */
    *(volatile uint64_t *)(gpu + OFF_FENCE) = 0;
    *(volatile uint64_t *)(gpu + OFF_DONE) = 0;
    copy(gpu + OFF_CODE, (const uint8_t *)shader + shader->header_bytes, shader->code_bytes);
    struct ng_image image;
    if (ng_image_linear(&image, NG_FMT_RGBA8, PROBE_SIZE, PROBE_SIZE) != 0 || image.bytes > gpu_bytes - OFF_IMAGE)
        return fail(NG_FAIL_SHADER, -101);
    image.address = base + OFF_IMAGE;
    uint32_t entry[8];
    ng_desc_uniform_buffer(entry, base + OFF_UBO, UBO_BYTES);
    copy(gpu + OFF_TABLE + b_frame->offset, entry, 16);
    ng_desc_storage_image(entry, &image);
    copy(gpu + OFF_TABLE + b_dst->offset, entry, 32);
    flush(gpu, OFF_CODE + shader->code_bytes);

    copy_setup(s);
    s->probe = NG_PROBE_IDLE;
    s->core_flip = (uint64_t)(uintptr_t)core_flip;
    return 0;
}
