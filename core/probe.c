/* probe.c - the NG core, milestone M1: the probe.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What the probe does, and nothing else: it runs one compute shader (shaders/probe/fill) that was
 * compiled on the PC, into an image of its own, through NG's own GPU words placed in the game's command buffer.
 * Then it reads the image back and compares every pixel with what the shader must have written. It does this
 * NG_PROBE_RUNS times with a changing input and counts. It shows nothing and changes nothing the game draws.
 *
 * A pass proves: PC-compiled shader code runs on this console; the resource table, the uniform buffer and the
 * image descriptor are right; the dispatch words are right; the barrier works; taking space in the game's
 * command buffer works; the memory and cache rules are right.
 */
#include "core.h"

uint32_t sent_at, last_done;

/* what shaders/probe/fill.comp stores at (x, y), as 8-bit RGBA */
static uint32_t expected(uint32_t x, uint32_t y, float phase)
{
    const float scale = ((x >> 6) ^ (y >> 6)) & 1 ? 1.0f : 0.5f;
    const float c[4] = { ((float)x + 0.5f) / (float)PROBE_SIZE, ((float)y + 0.5f) / (float)PROBE_SIZE, phase, 1.0f };
    uint32_t out = 0;
    for (int i = 0; i < 4; i++)
        out |= (uint32_t)(c[i] * scale * 255.0f + 0.5f) << (8 * i);
    return out;
}

void verify(float phase)
{
    const uint8_t *image = gpu + OFF_IMAGE;
    uint32_t wrong = 0, max_diff = g->probe_max_diff, first = 0, got1 = 0, want1 = 0;
    for (uint32_t y = 0; y < PROBE_SIZE; y++)
        for (uint32_t x = 0; x < PROBE_SIZE; x++) {
            const uint8_t *p = image + ((uint64_t)y * PROBE_SIZE + x) * 4;
            const uint32_t got = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
            const uint32_t want = expected(x, y, phase);
            uint32_t worst = 0;
            for (int i = 0; i < 4; i++) {
                const int a = (int)(got >> (8 * i) & 0xff), b = (int)(want >> (8 * i) & 0xff);
                const uint32_t diff = (uint32_t)(a > b ? a - b : b - a);
                if (diff > worst)
                    worst = diff;
            }
            if (worst > max_diff)
                max_diff = worst;
            if (worst > 1 && !wrong++) { /* 1 = the last bit of rounding */
                first = x | y << 16;
                got1 = got;
                want1 = want;
            }
        }
    g->probe_max_diff = max_diff;
    g->probe_runs++;
    if (wrong) {
        g->probe_wrong_pixels = wrong;
        g->probe_first_bad = first;
        g->probe_got = got1;
        g->probe_want = want1;
        g->probe = NG_PROBE_WRONG;
    } else {
        g->probe_pass++;
        g->probe = NG_PROBE_PASS;
    }
}

void send(struct cb_head *cb, uint32_t run)
{
    /* inputs: the frame block, and an image that holds anything but the answer */
    struct frame_block block = { PROBE_SIZE, PROBE_SIZE, PROBE_SIZE, PROBE_SIZE, (float)run / (float)NG_PROBE_RUNS, 0, { 0 } };
    ng_cfg_shader_block(&cfg, block.sw, 10);
    copy(gpu + OFF_UBO, &block, sizeof block);
    flush(gpu + OFF_UBO, sizeof block);
    volatile uint32_t *image = (volatile uint32_t *)(gpu + OFF_IMAGE);
    for (uint32_t i = 0; i < PROBE_SIZE * PROBE_SIZE; i++)
        image[i] = 0x55555555u;
    flush(gpu + OFF_IMAGE, PROBE_SIZE * PROBE_SIZE * 4);

    uint32_t words[NG_DISPATCH_MAX_WORDS + NG_BARRIER_WORDS + NG_DONE_WORDS];
    struct ng_words w = { words, words + sizeof words / sizeof words[0], 0 };
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    if (ng_emit_dispatch(&w, shader, base + OFF_CODE, base + OFF_TABLE, ng_groups(PROBE_SIZE, shader->workgroup[0]),
                         ng_groups(PROBE_SIZE, shader->workgroup[1])) != 0) {
        fail(NG_FAIL_CMD_SPACE, -1);
        return;
    }
    ng_emit_barrier(&w, base + OFF_FENCE, run + 1); /* not needed for one dispatch; here so the probe tests it */
    ng_emit_done(&w, base + OFF_DONE, run + 1);
    const uint32_t count = (uint32_t)(w.at - words);

    if (put(cb, words, count) != 0)
        return;
    sent_at = (uint32_t)g->flips;
    g->gpu_busy = 1;
    g->probe = NG_PROBE_SENT;
}
