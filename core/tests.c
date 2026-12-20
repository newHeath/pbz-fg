/* tests.c - what the stage of NG's own frames proves before it shows any: the copy, the tile test, the frame time.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * show.c calls one of these per frame of the game while g->copy names its step; each one sets the next step.
 */
#include "core.h"

static uint32_t measured, copy_sent_at;

static uint32_t pattern(uint32_t i)
{
    return i * 2654435761u ^ 0x4e473262u;
}

/* NG_COPY_NONE: a pattern into block 2, and its copy into block 3 on the GPU */
void copy_test_send(struct cb_head *cb, uint32_t words, uint32_t now)
{
    if (g->stop)
        return;
    volatile uint32_t *src = (volatile uint32_t *)(uintptr_t)launch->block_at[2];
    for (uint32_t i = 0; i < words; i++)
        src[i] = pattern(i);
    flush((const void *)(uintptr_t)launch->block_at[2], launch->block_bytes);
    if (stage_emit(cb, copy_shader, OFF_CODE2, 0, 1, COPY_WIDTH, copy_height) != 0)
        return;
    copy_sent_at = now;
    g->gpu_busy = 1;
    g->copy = NG_COPY_TEST_SENT;
}

/* NG_COPY_TEST_SENT: every word of the copy compared, then the tile test sent */
void copy_test_check(struct cb_head *cb, uint32_t words, uint32_t done, uint32_t now)
{
    if (done < 1) {
        if (now - copy_sent_at > COPY_TIMEOUT) {
            g->gpu_keep = 1;
            g->gpu_busy = 0;
            g->copy = NG_COPY_STALLED;
        }
        return;
    }
    g->copy_test_flips = now - copy_sent_at;
    flush((const void *)(uintptr_t)launch->block_at[3], launch->block_bytes);
    const volatile uint32_t *dst = (const volatile uint32_t *)(uintptr_t)launch->block_at[3];
    uint32_t wrong = 0, first = 0;
    for (uint32_t i = 0; i < words; i++)
        if (dst[i] != pattern(i) && !wrong++)
            first = i;
    g->copy_wrong = wrong;
    g->copy_first_bad = first;
    g->gpu_busy = 0;
    g->copy = wrong ? NG_COPY_TEST_WRONG : NG_COPY_MEASURE;
    measured = 0;
    mix_base = 1;
    /* the tile test follows in the same frame; its result is reported and stops nothing yet */
    if (!wrong && shown_w && !g->stop && stage_emit(cb, copy_shader, OFF_CODE2, TABLE_TILE, 2, shown_w, shown_h) == 0) {
        copy_sent_at = now;
        mix_base = 2;
        g->gpu_busy = 1;
        g->copy = NG_COPY_TILE_SENT;
    }
}

/* NG_COPY_TILE_SENT: the tile test's result */
void tile_test_check(uint32_t words, uint32_t done, uint32_t now)
{
    if (done < 2) {
        if (now - copy_sent_at > COPY_TIMEOUT) {
            g->gpu_keep = 1;
            g->gpu_busy = 0;
            g->copy = NG_COPY_STALLED;
        }
        return;
    }
    /* block 3 held pattern(i) in every word. Now texel (x, y) of the tiled image must hold what the source
     * has at (x, y) of its rows, and no other word may have changed */
    flush((const void *)(uintptr_t)launch->block_at[3], launch->block_bytes);
    const volatile uint32_t *dst = (const volatile uint32_t *)(uintptr_t)launch->block_at[3];
    uint32_t wrong = 0, first = 0, changed = 0, explained = 0;
    for (uint32_t i = 0; i < words; i++)
        changed += dst[i] != pattern(i);
    for (uint32_t y = 0; y < shown_h; y++)
        for (uint32_t x = 0; x < shown_w; x++) {
            const uint32_t at = (uint32_t)(ng_tiled_offset(shown_w, x, y) / 4), want = pattern(y * shown_w + x);
            if (dst[at] != want) {
                if (!wrong++)
                    first = x | y << 16;
            } else {
                explained += want != pattern(at);
            }
        }
    g->tile_wrong = wrong;
    g->tile_first_bad = first;
    g->tile_stray = changed - explained;
    g->tile_tested = 1;
    if (!wrong && !g->tile_stray && overlay_ok) { /* the display's layout is what NG thinks: it may draw into it */
        overlay_shader = (const struct ngs_header *)ng_probe_overlay;
        copy(gpu + OFF_CODE4, (const uint8_t *)overlay_shader + overlay_shader->header_bytes, overlay_shader->code_bytes);
        flush(gpu + OFF_CODE4, overlay_shader->code_bytes);
        for (uint32_t i = 0; i < 16; i++)
            gpu[OFF_OVERLAY + i] = 0; /* until the first numbers are there */
        flush(gpu + OFF_OVERLAY, 16);
        tables_refresh();
    }
    g->gpu_busy = 0;
    g->copy = NG_COPY_MEASURE;
}

/* The display frame the core runs on and the flip check, from the display measure (vblank_measured) and the mode the
 * start runs now (mode_run): at the measure below, and again at a Frame Rates change while the game runs (core/show.c
 * change_step). The core runs on the measure, or on 119.88 Hz with force_120hz=2, or with force_120hz=1 where a granted
 * 120 Hz shows a screen with VRR: one wait a 120 Hz frame and the other slow, not as an output at 60 Hz gives them, or
 * both waits at the screen's lowest rate (common/ng_launch.h ng_display_taken, ng_display_vrr). With force_120hz=1
 * a granted 120 Hz whose bare vblanks came slow and that the VRR rule did not take is checked by the flips from the
 * stage's first frame on (core/show.c flip_check_look) */
void display_take(void)
{
    const int32_t run = mode_run();
    const uint64_t vblank = ng_display_taken(g->vblank_measured, g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc,
                                             g->tsc_hz, launch, run, g->run_force);
    g->vblank_forced = vblank != g->vblank_measured;
    g->vblank_ticks = vblank;
    /* a screen with VRR: the time grid runs on this frame with no fit and follows the game (core/show.c grid_measure) */
    g->grid_vrr = show_vrr(ng_display_vrr(g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc, g->tsc_hz, launch, run,
                                          g->run_force) ? 1u : 0u);
    if (g->grid_vrr && !g->vblank_forced && ng_display_120hz(vblank, g->tsc_hz) != 1) {
        /* by the setting vrr_pace 2 alone (the rule would have taken 119.88 Hz above): the same frame */
        g->vblank_ticks = ng_vblank_119hz(g->tsc_hz);
        g->vblank_forced = 1;
    }
    g->flip_check_runs = 0, g->flip_check_short = 0, g->flip_check_min = 0;
    g->flip_check = ng_display_check(g->vblank_measured, g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc,
                                     g->tsc_hz, launch, run, g->run_force) ? 1u : 0u;
}

/* The display's frame over two of its own. Each wait and the measure kept, for mode_run (with force_120hz=1 a "no" is
 * overruled only by two answered waits of 120 Hz each), for display_take (the VRR rule takes one wait alone) and for
 * status.txt output_decision=; a start takes it up to NG_VRR_MEASURES times (display_measures); then display_take, the
 * game's own flip rate for the end (rate_restore: the game's own where the profile knows its place, else by the game's
 * frame time base_ticks, measured before), and the output's own status. At the start of frame generation, and after a
 * 120 Hz request while the game runs (core/show.c change_step): where the game's own is not known, an output that went
 * from 60 to 120 Hz gets the restore a start at 120 Hz would measure, so the stage's pauses and the stop do not put a
 * 60 Hz rate back on it */
void display_measure(uint64_t handle)
{
    ((wait_fn)g->fn_wait_vblank)((int32_t)handle);
    const uint64_t v0 = ticks();
    const int32_t w1 = ((wait_fn)g->fn_wait_vblank)((int32_t)handle);
    const uint64_t v1 = ticks();
    const int32_t w2 = ((wait_fn)g->fn_wait_vblank)((int32_t)handle);
    const uint64_t v2 = ticks();
    g->vblank_wait[0] = v1 - v0, g->vblank_wait[1] = v2 - v1;
    g->vblank_wait_rc = w2 ? w2 : w1;
    const uint64_t measured_vblank = (v2 - v0) / 2;
    g->vblank_measured = measured_vblank;
    display_take();
    /* what the game's rate was, for the end: its own where the profile names the place its present keeps it
     * (core/show.c rate_own_take); else display frames per frame of the game, less one (the system knows 0..2), a guess
     * from the game's frame time, which is wrong where the game's frame limit is lifted or the screen has VRR */
    const uint64_t per = measured_vblank ? (g->base_ticks + measured_vblank / 2) / measured_vblank : 2; /* as measured */
    g->rate_restore = per > 3 ? 2 : per ? (int32_t)per - 1 : 0;
    g->rate_restore_own = 0;
    rate_own_take();
    output_look(handle, 1);
}

/* 1 = the measure just taken is one to take again for the VRR rule (common/ng_launch.h ng_display_again) */
int display_again(void)
{
    return ng_display_again(g->vblank_wait[0], g->vblank_wait[1], g->vblank_wait_rc, g->tsc_hz, launch, mode_run(),
                            g->run_force);
}

/* The display measure of a start: display_measure, and again while the VRR rule could take its waits and did not, up
 * to NG_VRR_MEASURES measures. The last measure is the one kept, whether the rule took it or not: each is the display
 * as it measured, and the flip check decides after them as after one. On an output at a fixed rate that is two more
 * measures of three of its frames each, once at the start of frame generation; on a screen with VRR whose first measure
 * the rule takes, none */
void display_measures(uint64_t handle)
{
    uint32_t n = 1;
    display_measure(handle);
    while (n < NG_VRR_MEASURES && display_again())
        display_measure(handle), n++;
    g->vblank_measures = n;
}

/* NG_COPY_MEASURE */
void frame_time_measure(uint64_t handle, uint32_t now, int ours)
{
    /* the game's frame time over MEASURE_FLIPS frames, then the display's over two of its own */
    if (!ours)
        return;
    const uint32_t waiting = flip_status(handle);
    if (waiting > g->queue_base)
        g->queue_base = waiting;
    const uint64_t t = ticks();
    if (!measured++) {
        show_t0 = t;
        return;
    }
    if (measured <= MEASURE_FLIPS)
        return;
    g->base_ticks = (t - show_t0) / MEASURE_FLIPS;
    display_measures(handle); /* and rate_restore, by base_ticks */
    g->rate_rc = rate_ours(handle, show_first_rate(handle)); /* the game's own rate taken first (rate_own_take) */
    if (g->rate_rc != 0) {
        g->copy_detail = -111;
        g->copy = NG_COPY_UNFIT;
        return;
    }
    rate_set = 1;
    flip_status(handle);
    g->shown_start = g->flip_status[0];
    copy_progress_at = now;
    g->gpu_busy = 1; /* from here to show_end(): the stub must leave the core in, it has the flip rate to set back */
    /* Unlocked: no stage; the game's own flips at NG's flip rate 0 (show.c unlocked_flip), shown as paused */
    g->copy = show_unlocked() ? NG_COPY_PAUSED : NG_COPY_SHOWING;
}
