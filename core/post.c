/* post.c - POST: what is done to each game frame before it is shown and before the generator reads it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Sharpening and the colour presets (shaders/post/sharpen), with the settings `sharpen` and `color`; with both at
 * 0 nothing runs. Done once, to the game's frame in its own scan-out buffer: the frame is copied to a block of
 * NG's and sharpened back into place. So the frame that is shown and the two frames the generator reads are the
 * same pictures, and an added frame needs no pass of its own (ps5-mvfg's "sharpened once").
 *
 * What the GPU reads is written anew each frame into one of RING places, as in motion.c.
 *
 * With 10-bit buffers the frame has no UI mark, and the sharpening leaves the minimap's box alone by its place. The
 * panel has two sizes (the game's Settings > UI > Minimap Size); the pass takes the size the generator's HUD rules
 * use, the HUD check's held vote: the generator that adds this game frame's frames tells its check's last answer
 * (post_hud_answer, from core/ui.c for MOTION and core/fsr3.c for FSR3), and the pass's own block says Large or not
 * (shaders/post/sharpen.comp NgPost). ps5-mvfg's post pass reads the check's tag itself; NG's CPU reads the word, so
 * the pass binds no memory of a generator that may have stopped.
 */
#include "core.h"

extern const uint8_t ng_post_sharpen[], ng_post_sharpen_end[];

#define RING FRAME_RING /* core.h: core/show.c keeps fewer frames in flight */
enum { T_COPY, T_SHARPEN };

static const struct ngs_header *sharpen;
static uint32_t state; /* 0 = not looked at, 1 = usable, 2 = not usable */
static uint32_t frame_no, barrier_no;

/* the HUD check's answer word (shaders/common/ng_hud.glsl: (frame << HUD_SHIFT) | bits; tests/host/hud_test.c holds
 * these to its values) */
#define HUD_LARGE 4u
#define HUD_SHIFT 5u
#define HUD_SEQ 0x07ffffffu
/* The word is the GPU's, read by the CPU: the check of the game frame before has run, or the GPU is up to
 * FRAME_RING - 1 frames behind (core/show.c). An answer older than that is of a check that no longer runs */
#define HUD_AGE FRAME_RING
#define POST_BLOCK 0x80u /* NgPost in a ring place, after the frame's block (UBO_BYTES); 16 bytes */
static uint32_t hud_large, hud_flip;

/* The generator that plans this game frame's added frames: its HUD check's answer word as the CPU reads it now, and
 * the frame number its check will write for this game frame. Before post_emit in the same flip (core/show.c picks
 * the generator first) */
void post_hud_answer(uint32_t word, uint32_t frame)
{
    hud_large = ((frame - (word >> HUD_SHIFT)) & HUD_SEQ) <= HUD_AGE && (word & HUD_LARGE) != 0;
    hud_flip = (uint32_t)g->flips;
}

static uint32_t ring_at(uint32_t ring)
{
    return OFF_POST + 0x100 + ring * POST_RING_STEP;
}

/* table `which` of ring place `ring`: the block, the image read, the image written */
static uint64_t table_write(uint32_t ring, uint32_t which, const struct ngs_header *sh, uint64_t from, uint64_t to)
{
    uint8_t *const table = gpu + ring_at(ring) + 0x100 + which * TABLE2_STEP;
    uint32_t entry[8];
    struct ng_image image;
    ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + ring_at(ring), UBO_BYTES);
    copy(table + ng_shader_binding(sh, 0)->offset, entry, 16);
    ng_image_tiled(&image, sh == sharpen ? hdr_format() : NG_FMT_RGBA8, shown_w, shown_h); /* the copy: bytes as they are */
    image.address = from;
    ng_desc_storage_image(entry, &image);
    copy(table + ng_shader_binding(sh, 1)->offset, entry, 32);
    image.address = to;
    ng_desc_storage_image(entry, &image);
    copy(table + ng_shader_binding(sh, 2)->offset, entry, 32);
    flush(table, TABLE2_STEP);
    return (uint64_t)(uintptr_t)table;
}

static int pass(struct cb_head *cb, const struct ngs_header *sh, uint64_t code, uint64_t table)
{
    uint32_t words[NG_BARRIER_WORDS + NG_DISPATCH_MAX_WORDS];
    struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
    ng_emit_barrier(&w, (uint64_t)(uintptr_t)gpu + OFF_POST, ++barrier_no); /* it reads what the step before wrote */
    if (ng_emit_dispatch(&w, sh, code, table, ng_groups(shown_w, sh->workgroup[0]), ng_groups(shown_h, sh->workgroup[1])) != 0) {
        fail(NG_FAIL_CMD_SPACE, -5);
        return -1;
    }
    return put(cb, words, (uint32_t)(w.at - words));
}

/* The passes for the game's frame in its buffer `index`, before anything else of NG's reads it.
 * 0 (also when there is nothing to do), or -1 after fail(). */
int post_emit(struct cb_head *cb, uint32_t index)
{
    if ((!NG_SW(&cfg, sharpen) && !NG_SW(&cfg, color)) || !overlay_shader || state == 2)
        return 0; /* overlay_shader: set when the tile test passed, so the display's layout is proven */
    /* as ps5-mvfg's post (post_rcas.inc hdr_settled) and NG's FSR3: not while the buffer test may change the path.
     * The pass would read the frame in one encoding and the next frames in the other: colours off for the answers'
     * time (dev issue #10: a green shift for a while with HDR output, then normal) */
    if (hdr_pending())
        return 0;
    if (!state) {
        state = 2;
        sharpen = (const struct ngs_header *)ng_post_sharpen;
        const struct ngs_binding *b0, *b1, *b2;
        if (ng_shader_check(ng_post_sharpen, (uint32_t)(ng_post_sharpen_end - ng_post_sharpen)) != 0 ||
            !(b0 = ng_shader_binding(sharpen, 0)) || !(b1 = ng_shader_binding(sharpen, 1)) || !(b2 = ng_shader_binding(sharpen, 2)) ||
            b0->stride != 16 || b1->stride != 32 || b2->stride != 32 || sharpen->table_bytes > TABLE2_STEP ||
            sharpen->code_bytes > OFF_POST - OFF_POST_CODE || sharpen->address32_hi != shader->address32_hi ||
            g->gpu_bytes < OFF_POST + 0x100 + RING * POST_RING_STEP || launch->blocks < 4)
            return 0;
        copy(gpu + OFF_POST_CODE, (const uint8_t *)sharpen + sharpen->header_bytes, sharpen->code_bytes);
        flush(gpu + OFF_POST_CODE, sharpen->code_bytes);
        *(volatile uint64_t *)(gpu + OFF_POST) = 0; /* the barrier's fence: its wait reads all 64 bits */
        flush(gpu + OFF_POST, 8);
        state = 1;
    }
    const uint32_t ring = frame_no++ % RING;
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    stage_block(ring_at(ring), shown_w, shown_h, 0.0f); /* with the settings' values */
    const uint64_t t_copy = table_write(ring, T_COPY, copy_shader, launch->game_buffer[index], launch->block_at[3]);
    const uint64_t t_sharpen = table_write(ring, T_SHARPEN, sharpen, launch->block_at[3], launch->game_buffer[index]);
    const struct ngs_header *sh = sharpen;
    uint64_t code = base + OFF_POST_CODE;
    hdr_shader(sharpen, &sh, &code); /* its 10-bit variant with 10-bit buffers (core/hdr.c) */
    /* the 10-bit variant's own block (binding 3, which the 8-bit shader does not have: core/hdr.c checked its place
     * in the table): the minimap is the Large one by the answer a generator gave in this flip, else the Default one */
    const struct ngs_binding *const b3 = sh != sharpen ? ng_shader_binding(sh, 3) : 0;
    if (b3) {
        const uint32_t block[4] = { hud_flip == (uint32_t)g->flips && hud_large, (uint32_t)pbz_direct_mode(), 0, 0 };
        uint8_t *const table = (uint8_t *)(uintptr_t)t_sharpen;
        uint32_t entry[4];
        copy(gpu + ring_at(ring) + POST_BLOCK, block, sizeof block);
        flush(gpu + ring_at(ring) + POST_BLOCK, sizeof block);
        ng_desc_uniform_buffer(entry, base + ring_at(ring) + POST_BLOCK, sizeof block);
        copy(table + b3->offset, entry, 16);
        flush(table, TABLE2_STEP);
    }
    if (pass(cb, copy_shader, base + OFF_CODE2, t_copy) != 0 || pass(cb, sh, code, t_sharpen) != 0)
        return -1;
    g->post_frames++;
    return 0;
}
