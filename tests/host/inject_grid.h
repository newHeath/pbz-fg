/* inject_grid.h - part of inject_test.c: ps5-mvfg's time grid (core/show.c grid_hold) and the flip rate's reading
 * (rate_look), with the real stub and core on a display that runs in time.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The drawn counter is the clock (a tick a nanosecond, a microsecond for each read of it); the game's own work for a
 * frame and the sleeps of the core move it on; the display's fakes (sim_*) show each flip at a vblank once the GPU is
 * done with its frame. MOTION runs, so 40 to 120 adds two frames. For each mode the same game, with time to spare,
 * runs once with NG's hold on the flip queue alone (pace_grid 0, as before) and once on the grid, and the time from
 * each frame's release to the vblank its own flip went up is compared with what the report on input delay computes
 * (reports/beta1-reports/latency-perf.md: the hold lets a frame go with `queue_base + queue` flips still waiting).
 */

static int grid_clock_us; /* the next start's flip status gives its times in microseconds (sim_clock_us) */
static uint64_t grid_rel[64]; /* the release of each of the game's own flips (its call), the last 64 */
static unsigned grid_rel_n;
static int32_t grid_force, grid_wide; /* the start's force_120hz, flip_wide (struct ng_shared run_force, run_flip_wide) */
static uint64_t grid_waits[2]; /* the next start's two timed waits of the display measure (sim_wait_ns); 0 = as the display runs */
static unsigned grid_waits_n;  /* ... the measures of the start that give them, then as the display runs; 0 = each one */
static uint64_t grid_vrr_ns;   /* the next start's screen with VRR (sim_vrr: its shortest frame); 0 = a fixed raster */
static uint64_t grid_own_at;   /* the next start's place of the game's own flip interval (struct ng_shared rate_own_at) */
static int32_t grid_pace;      /* the next start's vrr_pace, with the pacer's block and the system's stand-ins; 0 = none */

static void grid_begin(uint64_t v_ns, uint64_t gpu_ns)
{
    vblank_spin = 0;
    drawn_tsc_set(1000); /* drawn_tsc = 10^9 */
    sim_v = v_ns, sim_g = gpu_ns, sim_starved = 0, sim_clock_us = grid_clock_us;
    sim_vblank = drawn_tsc / sim_v * sim_v, sim_since = 8, sim_shown = sim_shown_at = 0;
    sim_head = sim_tail = 0, sim_timing = 0;
    sim_delay_sum = sim_delay_n = sim_delay_min = sim_delay_max = 0;
    grid_rel_n = 0;
    memset(sim_wait_ns, 0, sizeof sim_wait_ns);
    for (unsigned n = 0; n < (grid_waits_n ? grid_waits_n : NG_VRR_MEASURES); n++)
        sim_wait_ns[2 * n] = grid_waits[0], sim_wait_ns[2 * n + 1] = grid_waits[1];
    sim_wait_at = grid_waits[0] ? 0 : 3 * SIM_MEASURES;
    sim_vrr = grid_vrr_ns, sim_real_n = 0;
    sim_on = 1;
}

static void grid_end(void)
{
    pace_shared = NULL, pace_sim = NULL;
    sim_on = 0, sim_vrr = 0;
    drawn_tsc_set(0);
}

/* the game works `work_ns` from its last release, then its frame: the upscaler (`cut` 1: with the game's camera cut
 * byte), NG's snapshot, the flip */
static void grid_step_cut(struct scene_run *r, uint64_t work_ns, int cut)
{
    {
        const uint64_t until = drawn_tsc + work_ns;
        pace_run(until); /* the pacer's thread runs while the game works (inject_test.c) */
        drawn_tsc = until;
    }
    const unsigned tail = sim_tail;
    flip_called = 0;
    scene_step(r, 1, cut, 1.0f, -1);
    pace_mark_note(flip_called ? flip_called : drawn_tsc);
    for (unsigned i = tail; i != sim_tail; i++)
        if (sim_q[i % 64].real)
            grid_rel[grid_rel_n++ % 64] = sim_q[i % 64].called;
}
static void grid_step(struct scene_run *r, uint64_t work_ns)
{
    grid_step_cut(r, work_ns, 0);
}

/* a session as motion_start makes it, on the display in time (a vblank every v_ns). Before frame generation the game
 * runs slower than its own flip rate, so no flips wait when it starts; then the hold's limit is the Pro's: every Pro
 * run measured queue_before=2, so 2 + queue 2 = 4. `measured` (0 = as measured) stands for the display frame the
 * console's measure at the start reads: 8.303 to 8.340 ms at 120 Hz and 16.656 to 16.680 at 60 Hz in the runs */
static void grid_start(struct session *t, const char *stub, const char *core, struct ng_launch *l, struct scene_run *r,
                       int32_t mode, uint64_t v_ns, int grid, uint64_t gpu_ns, uint64_t measured)
{
    grid_begin(v_ns, gpu_ns);
    start(t, stub, core);
    t->s->launch_at = (uint64_t)(uintptr_t)l;
    t->s->stay = 1;
    t->s->tsc_hz = 1000000000ull;
    t->s->fn_usleep = (uint64_t)(uintptr_t)fake_usleep;
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = mode, t->s->cfg.pace_grid = grid;
    t->s->cfg.rate_again = NG_DEF_rate_again;
    t->s->run_mode = mode, t->s->run_force = grid_force, t->s->run_flip_wide = grid_wide;
    t->s->rate_own_at = grid_own_at;
    t->s->cfg.vrr_pace = grid_pace;
    pace_sim_set(grid_pace ? t->s : NULL);
    t->s->cfg_set = 1;
    flip_rate = 1, rate_calls = queue_now = 0;
    *r = (struct scene_run){ t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, 1, 1.0f, 0 };
    struct ng_apply *a = r->apply;
    a->magic = NG_APPLY_MAGIC;
    a->words_at[NG_APPLY_MOTION] = 1;
    for (int i = 0; i < 8; i++)
        a->words[NG_APPLY_MOTION][i] = 0x55550000u + (uint32_t)i;
    a->words[NG_APPLY_MOTION][1] = 0xc1d00000u, a->words[NG_APPLY_MOTION][2] = 23u | 63u << 14; /* 96 x 64 */
    a->words_at[NG_APPLY_DEPTH] = 1;
    a->words[NG_APPLY_DEPTH][0] = 0x66660000u;
    for (int i = 0, set = 0; i < 3000 && (t->s->warp_frames < 8 || t->s->copy != NG_COPY_SHOWING); i++) {
        grid_step(r, 40000000);
        if (measured && t->s->vblank_ticks && !set)
            t->s->vblank_ticks = measured, set = 1; /* right after the measure, before anything used it */
    }
    EXPECT(t->s->warp_frames >= 8 && t->s->copy == NG_COPY_SHOWING);
    t->s->queue_base = 2;
}

static void grid_stop(struct session *t, const char *core)
{
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);
    grid_end();
}

/* the mean time from a frame's release to its own flip on screen, over `frames` frames after `settle` */
static double grid_delay(struct scene_run *r, uint64_t work_ns, int settle, int frames)
{
    for (int i = 0; i < settle; i++)
        grid_step(r, work_ns);
    sim_delay_sum = sim_delay_n = sim_delay_min = sim_delay_max = 0;
    sim_timing = 1;
    for (int i = 0; i < frames; i++)
        grid_step(r, work_ns);
    sim_timing = 0;
    return sim_delay_n ? (double)sim_delay_sum / (double)sim_delay_n / 1e6 : 0.0;
}

/* a frame as grid_step with NG's frame before not done on the GPU when the flip comes in: its end marker reads one
 * frame behind at the entry, as on a console whose GPU is still on that frame (status.txt lag_max=1 at every frame of
 * 30 to 60 with the game's heaviest graphics). The stand-in GPU writes the marker at the call, so it is right again
 * after the step. `kind` 0: a frame in motion, 1: with the game's camera cut byte, 2: a still frame (the game does not
 * call its upscaler: a menu) */
static void grid_step_behind(struct session *t, struct scene_run *r, uint64_t work_ns, int kind)
{
    *(volatile uint32_t *)(uintptr_t)(t->s->gpu_base + 0xc0) -= 1;
    if (kind != 2) {
        grid_step_cut(r, work_ns, kind);
        return;
    }
    const uint64_t until = drawn_tsc + work_ns;
    pace_run(until);
    drawn_tsc = until;
    const unsigned tail = sim_tail;
    flip_called = 0;
    scene_step(r, 0, 0, 1.0f, -1);
    pace_mark_note(flip_called ? flip_called : drawn_tsc);
    for (unsigned i = tail; i != sim_tail; i++)
        if (sim_q[i % 64].real)
            grid_rel[grid_rel_n++ % 64] = sim_q[i % 64].called;
}

/* grid_delay with such frames: the mean time from a frame's release to the vblank its own flip went up, ms */
static double grid_delay_behind(struct session *t, struct scene_run *r, uint64_t work_ns, int settle, int frames)
{
    for (int i = 0; i < settle; i++)
        grid_step_behind(t, r, work_ns, 0);
    sim_delay_sum = sim_delay_n = sim_delay_min = sim_delay_max = 0;
    const int timing = sim_timing;
    sim_timing = 1;
    for (int i = 0; i < frames; i++)
        grid_step_behind(t, r, work_ns, 0);
    sim_timing = timing;
    return sim_delay_n ? (double)sim_delay_sum / (double)sim_delay_n / 1e6 : 0.0;
}

/* how far the release `k` frames back lies from a grid of period p that the release `k0` frames back is on (0 = on it) */
static uint64_t grid_off(unsigned k0, unsigned k, uint64_t p)
{
    const uint64_t d = grid_rel[(grid_rel_n - 1 - k) % 64] - grid_rel[(grid_rel_n - 1 - k0) % 64];
    const uint64_t m = d % p;
    return m < p - m ? m : p - m;
}

/* a frame of the game as the system holds it with its own flips alone (Frame Generation Off): its flip call waits
 * while a flip of its own is still queued behind the screen */
static void grid_step_queued(struct scene_run *r, uint64_t work_ns)
{
    grid_step(r, work_ns);
    for (int i = 0; i < 64 && sim_tail - sim_head > 1; i++) {
        drawn_tsc = sim_vblank + sim_v;
        sim_run(drawn_tsc);
    }
}

/* Frame Generation Off from a stage that shows: frames until the stage is ended and `frames` more */
static void grid_fg_off(struct session *t, struct scene_run *r, uint64_t work_ns, int frames)
{
    t->s->cfg.enabled = 0;
    for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
        grid_step(r, work_ns);
    EXPECT(t->s->copy == NG_COPY_PAUSED);
    for (int i = 0; i < frames; i++)
        grid_step_queued(r, work_ns);
}

/* a game on a screen with VRR that the display measure does not see (both of its waits 120 Hz frames), vrr_pace 1,
 * the GPU 9 ms behind the game's flip call; `measured` as grid_start's */
static void grid_start_vrr(struct session *t, const char *stub, const char *core, struct ng_launch *l,
                           struct scene_run *r, int32_t mode, uint64_t slot, uint64_t measured)
{
    grid_force = 1, grid_vrr_ns = slot, grid_pace = 1;
    grid_waits[0] = 8341000, grid_waits[1] = 8342000;
    grid_start(t, stub, core, l, r, mode, slot, 1, 9000000, measured);
    grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
}

/* the screen of the running game is an output at a fixed rate from now on (VRR turned off at the screen) */
static void grid_fixed_now(void)
{
    sim_vrr = 0, sim_vblank = drawn_tsc / sim_v * sim_v, sim_since = 8;
}

static void grid_tests(struct session *t, const char *stub, const char *core, struct ng_launch *l)
{
    struct scene_run r;
    const uint32_t blocks = l->blocks, want = l->display_want;
    for (int i = 4; i < 6; i++)
        if (!l->block_at[i])
            l->block_at[i] = (uint64_t)(uintptr_t)mmap(NULL, l->block_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    l->blocks = 6, l->display_want = 4;

    /* 1. each mode with time to spare: the game's work and the GPU's under the mode's frame time. Before: the hold lets
     * a frame go with 4 flips waiting, so its own flip goes up (4 + added + 1) flips later, each held `hold` vblanks
     * (the report's 7V at 40 to 120). On the grid it goes once the flips before are shown: when the GPU is done, then
     * its added frames, G + added x hold vblanks + the wait for the vblank. The report's difference: */
    static const struct { int32_t mode; uint32_t hz, hold, added; uint64_t work, gpu; const char *name; } cases[] = {
        { 1, 120, 1, 2, 15000000, 15000000, "40 to 120" },
        { 0, 60, 1, 1, 20000000, 20000000, "30 to 60 at 60 Hz" },
        { 0, 120, 2, 1, 20000000, 20000000, "30 to 60 at 120 Hz" },
        { 2, 120, 1, 1, 10000000, 8000000, "60 to 120" },
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        const double v = 1000.0 / cases[c].hz, g = (double)cases[c].gpu / 1e6;
        const double hold = cases[c].hold, added = cases[c].added;
        double delay[2];
        uint64_t period = 0;
        for (int grid = 0; grid < 2; grid++) {
            grid_start(t, stub, core, l, &r, cases[c].mode, 1000000000ull / cases[c].hz, grid, cases[c].gpu, 0);
            /* the grid's display frame: fitted to the times of the game's own flips while NG measured, in at the start */
            EXPECT(t->s->grid_fits == 1 && t->s->grid_vblank + 2 >= 1000000000ull / cases[c].hz &&
                   t->s->grid_vblank <= 1000000000ull / cases[c].hz + 2 && t->s->grid_fit_breaks == 0);
            EXPECT(t->s->added_per_frame == cases[c].added && flip_rate == (int)cases[c].hold - 1);
            grid_delay(&r, cases[c].work, 200, 0); /* from the slow start to the game with time to spare */
            const uint32_t waits0 = t->s->grid_waits, pace0 = t->s->pace_waits, late0 = t->s->grid_late;
            const uint32_t anchors0 = t->s->grid_anchors, checked0 = t->s->rate_checked, other0 = t->s->rate_other;
            delay[grid] = grid_delay(&r, cases[c].work, 0, 400);
            /* the display never without a flip; the flip rate measured every 16 frames, on the grid too, and it is NG's */
            EXPECT(sim_starved == 0 && t->s->rate_checked - checked0 >= 24 && t->s->rate_other == other0 &&
                   t->s->rate_found == (int)cases[c].hold - 1 && t->s->rate_again_calls == 0);
            if (fails)
                printf("  grid %s %d: starved %llu checked %u other %u found %d drains %u fits %u vblank %llu\n", cases[c].name,
                       grid, (unsigned long long)sim_starved, t->s->rate_checked - checked0, t->s->rate_other - other0,
                       t->s->rate_found, t->s->grid_drains, t->s->grid_fits, (unsigned long long)t->s->grid_vblank);
            if (grid) {
                /* every frame waits for its place, none for the flip queue; the releases are one period apart */
                period = t->s->grid_period;
                const uint64_t want_period = (uint64_t)((added + 1) * hold * 1e9 / cases[c].hz + 0.5);
                EXPECT(period + 2 >= want_period && period <= want_period + 2 && t->s->grid_floor_fps == 0);
                EXPECT(t->s->grid_waits - waits0 == 400 && t->s->pace_waits == pace0 && t->s->grid_late == late0 &&
                       t->s->grid_anchors == anchors0 && t->s->grid_drains == 0);
                int off_grid = 0;
                for (unsigned k = 1; k < 60; k++)
                    off_grid += grid_off(60, k, period) > 100000; /* 0.1 ms: the reads between the release and the flip */
                EXPECT(off_grid == 0);
            } else {
                EXPECT(t->s->pace_waits - pace0 >= 400 && t->s->grid_waits == 0); /* held on the queue at each frame */
            }
            grid_stop(t, core);
        }
        const double before = (4 + added + 1) * hold * v, after_lo = g + added * hold * v, after_hi = g + (added + 1) * hold * v;
        const double report = before - (g + (added + 0.5) * hold * v);
        EXPECT(delay[0] > before - hold * v - 0.5 && delay[0] < before + 0.5);
        EXPECT(delay[1] >= after_lo - 0.5 && delay[1] <= after_hi + 0.5);
        EXPECT(delay[0] - delay[1] > report - hold * v && delay[0] - delay[1] < report + hold * v);
        printf("  grid %s: release to its flip %.1f ms before, %.1f ms on the grid (%.1f ms less; the report: %.1f), period %.3f ms\n",
               cases[c].name, delay[0], delay[1], delay[0] - delay[1], report, (double)period / 1e6);
    }

    /* 2. 40 to 120 on the grid: a frame late by less than half a period keeps its place, and the next is on the old
     * grid; one later than that starts a new grid, one period on from it */
    grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
    for (int i = 0; i < 100; i++)
        grid_step(&r, 15000000);
    {
        const uint64_t p = t->s->grid_period;
        const uint32_t late0 = t->s->grid_late, anchors0 = t->s->grid_anchors;
        grid_step(&r, p + p * 3 / 10); /* 0.3 of a period late */
        EXPECT(t->s->grid_late == late0 + 1 && t->s->grid_anchors == anchors0);
        EXPECT(grid_off(1, 0, p) > p * 3 / 10 - 100000 && grid_off(1, 0, p) < p * 3 / 10 + 100000);
        for (int i = 0; i < 10; i++)
            grid_step(&r, 15000000);
        int off_grid = 0;
        for (unsigned k = 0; k < 10; k++)
            off_grid += grid_off(12, k, p) > 100000; /* the grid from before the late frame */
        EXPECT(off_grid == 0 && t->s->grid_late == late0 + 1 && t->s->grid_anchors == anchors0);
        grid_step(&r, p + p * 7 / 10); /* 0.7 of a period late */
        EXPECT(t->s->grid_late == late0 + 1 && t->s->grid_anchors == anchors0 + 1);
        for (int i = 0; i < 10; i++)
            grid_step(&r, 15000000);
        off_grid = 0;
        for (unsigned k = 0; k < 10; k++)
            off_grid += grid_off(10, k, p) > 100000; /* the new grid: from the late frame on */
        EXPECT(off_grid == 0 && grid_off(11, 0, p) > p * 3 / 10 - 100000 && grid_off(11, 0, p) < p * 3 / 10 + 100000);
        if (fails)
            printf("  grid late: late %u anchors %u, off %d, last off the old grid %.3f ms\n", t->s->grid_late - late0,
                   t->s->grid_anchors - anchors0, off_grid, (double)grid_off(11, 0, p) / 1e6);
    }

    /* 3. the frame the game is timed for: while its frame step holds the bytes it ships with (1/30 s), the grid is no
     * faster than 30 FPS (4 vblanks at 120 Hz with 2 added frames); lifted, 3 again */
    {
        static volatile uint32_t step = 0x3d088889u;
        t->s->step_at = (uint64_t)(uintptr_t)&step, t->s->step_stock = 0x3d088889u;
        for (int i = 0; i < 4; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->grid_floor_fps == 30 && t->s->grid_period > 33300000 && t->s->grid_period < 33400000);
        step = 0x39aec33eu; /* lifted */
        for (int i = 0; i < 4; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->grid_floor_fps == 0 && t->s->grid_period > 24900000 && t->s->grid_period < 25100000);
        t->s->step_at = 0;
    }

    /* 4. the flip rate: NG's (0) found while the flips wait back to back, and nothing set again (200 frames); the game
     * sets its own (1), as at each apply of its video settings (the FGNG Graphics tab: graphics30): found, and kept
     * while rate_again is 0 (a choice; the default is 2); with rate_again 2 NG's is back after the next measure, one
     * call, and one call again at each of the game's calls; with rate_again 1 at every frame */
    {
        const uint32_t checked0 = t->s->rate_checked, other0 = t->s->rate_other;
        t->s->cfg.rate_again = 0;
        for (int i = 0; i < 200; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->rate_asked == 0 && t->s->mode_live == 2 && t->s->rate_other == other0 && t->s->rate_again_calls == 0);
        int other = -1; /* status.txt mode_live= (common/ng_inject.h ng_rate_live): NG's rate, as asked */
        EXPECT(ng_rate_live(t->s, &other) == 0 && other == 0);
        fake_set_flip_rate(2, 1); /* the game's own call */
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(flip_rate == 1 && t->s->rate_found == 1 && t->s->rate_other > 0 && t->s->rate_checked > checked0 &&
               t->s->rate_again_calls == 0);
        /* tester issue 7: mode_live= shows the rate found (20 to 60 in 40 to 120 at 120 Hz), said not to be NG's */
        EXPECT(ng_rate_live(t->s, &other) == 1 && other == 1 && t->s->added_per_frame == 2);
        t->s->cfg.rate_again = 2;
        int back = -1;
        for (int i = 0; i < 40 && back < 0; i++) {
            grid_step(&r, 15000000);
            if (flip_rate == 0)
                back = i;
        }
        EXPECT(back >= 0 && back <= 17 && t->s->rate_again_calls == 1 && t->s->rate_again_rc == 0);
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(flip_rate == 0 && t->s->rate_found == 0 && t->s->rate_again_calls == 1 && t->s->mode_live == 2);
        EXPECT(ng_rate_live(t->s, &other) == 0 && other == 0);
        for (int k = 0; k < 3; k++) { /* the game's call again at each apply: NG's back after each, one call each */
            fake_set_flip_rate(2, 1);
            for (int i = 0; i < 50; i++)
                grid_step(&r, 15000000);
        }
        EXPECT(flip_rate == 0 && t->s->rate_again_calls == 4 && t->s->rate_found == 0 && t->s->mode_live == 2);
        if (fails)
            printf("  rate: back after %d, asked %u found %d checked %u other %u again %u\n", back, t->s->rate_asked,
                   t->s->rate_found, t->s->rate_checked, t->s->rate_other, t->s->rate_again_calls);
        const uint32_t calls0 = t->s->rate_again_calls;
        t->s->cfg.rate_again = 1;
        fake_set_flip_rate(2, 1);
        grid_step(&r, 15000000);
        EXPECT(flip_rate == 0 && t->s->rate_again_calls == calls0 + 1 && t->s->rate_again_rc == 0);
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(flip_rate == 0 && t->s->rate_found == 0 && t->s->rate_again_calls == calls0 + 41);
        EXPECT(ng_rate_live(t->s, &other) == 0 && other == 0);
        t->s->cfg.rate_again = NG_DEF_rate_again;
    }

    /* 5. paused and back: the rate reads -1 (not measured) until the stage has measured it again; the grid's fit stays */
    {
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->copy == NG_COPY_PAUSED && t->s->rate_found == 0);
        for (int i = 0; i < 20; i++)
            grid_step(&r, 15000000);
        t->s->cfg.enabled = 1;
        for (int i = 0; i < 20 && t->s->copy != NG_COPY_SHOWING; i++)
            grid_step(&r, 15000000);
        grid_step(&r, 15000000);
        EXPECT(t->s->copy == NG_COPY_SHOWING && t->s->rate_found == -1);
        const uint32_t fits = t->s->grid_fits, waits0 = t->s->grid_waits;
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->rate_found == 0 && t->s->grid_fits == fits && t->s->grid_waits - waits0 >= 30);
    }

    /* 5r. rate_again 2 and a pause: the measures found the game's rate (1) until the stage paused. The stage that comes
     * back sets NG's rate itself (show_rate), so no call follows from a measure made before the pause */
    {
        t->s->cfg.rate_again = 0;
        fake_set_flip_rate(2, 1);
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(flip_rate == 1 && t->s->rate_found == 1);
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
            grid_step(&r, 15000000);
        const uint32_t calls0 = t->s->rate_again_calls;
        t->s->cfg.rate_again = 2, t->s->cfg.enabled = 1;
        for (int i = 0; i < 20 && t->s->copy != NG_COPY_SHOWING; i++)
            grid_step(&r, 15000000);
        for (int i = 0; i < 10; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->copy == NG_COPY_SHOWING && flip_rate == 0 && t->s->rate_again_calls == calls0);
    }

    /* 5s. a long GPU-bound stretch in 40 to 120, at the default (rate_again 2): the game and the GPU at 45 ms a frame
     * (22 FPS) for 400 frames. Its flips go out late and every measure reads rate 1, as if the game had set its own:
     * NG's is set again once, and again only after NG_RATE_RETRY measures in a row that still found another rate (22
     * calls without that wait). The game's own call in the stretch: NG's back within NG_RATE_RETRY + 1 measures. Then a
     * pause right after such a call: the stage that comes back starts without the wait, so the game's call at once after it
     * is answered at the next measure */
    {
        EXPECT(NG_DEF_rate_again == 2 && t->s->cfg.rate_again == 2);
        const uint32_t calls0 = t->s->rate_again_calls, checked0 = t->s->rate_checked;
        sim_g = 45000000;
        for (int i = 0; i < 400; i++)
            grid_step(&r, 45000000);
        const uint32_t slow = t->s->rate_again_calls - calls0;
        EXPECT(slow >= 1 && slow <= 3 && flip_rate == 0 && t->s->rate_checked - checked0 >= 20);
        fake_set_flip_rate(2, 1);
        int back = -1;
        for (int i = 0; i < 200 && back < 0; i++) {
            grid_step(&r, 45000000);
            if (flip_rate == 0)
                back = i;
        }
        EXPECT(back >= 0 && back <= (int)(NG_RATE_RETRY + 1) * 17);
        const uint32_t calls1 = t->s->rate_again_calls;
        for (int i = 0; i < 200 && t->s->rate_again_calls == calls1; i++)
            grid_step(&r, 45000000); /* a call: the wait is NG_RATE_RETRY measures now */
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
            grid_step(&r, 45000000);
        t->s->cfg.enabled = 1;
        for (int i = 0; i < 20 && t->s->copy != NG_COPY_SHOWING; i++)
            grid_step(&r, 45000000);
        fake_set_flip_rate(2, 1);
        int back2 = -1;
        for (int i = 0; i < 100 && back2 < 0; i++) {
            grid_step(&r, 45000000);
            if (flip_rate == 0)
                back2 = i;
        }
        sim_g = 15000000;
        EXPECT(t->s->copy == NG_COPY_SHOWING && back2 >= 0 && back2 <= 2 * 17);
        if (fails)
            printf("  slow: found %d checked %u other %u again %u, the game's call answered after %d, after a pause %d\n",
                   t->s->rate_found, t->s->rate_checked - checked0, t->s->rate_other, slow, back, back2);
    }
    grid_stop(t, core);

    /* 5t. 60 to 120 at 120 Hz, the game and the GPU at 33.3 ms a frame (30 FPS) for 1200 frames, at the default: its
     * late flips read as rate 1, another than NG's 0, at every measure. One call each NG_RATE_RETRY measures at most, each
     * setting the rate NG holds; the game's own call in that stretch is answered within NG_RATE_RETRY + 1 measures */
    {
        grid_start(t, stub, core, l, &r, 2, 1000000000ull / 120, 1, 8000000, 0);
        EXPECT(t->s->cfg.rate_again == 2 && t->s->rate_asked == 0);
        sim_g = 33333333;
        for (int i = 0; i < 100; i++)
            grid_step(&r, 33333333);
        const uint32_t calls0 = t->s->rate_again_calls, checked0 = t->s->rate_checked, other0 = t->s->rate_other;
        for (int i = 0; i < 1200; i++)
            grid_step(&r, 33333333);
        const uint32_t calls = t->s->rate_again_calls - calls0, checked = t->s->rate_checked - checked0;
        EXPECT(checked >= 70 && t->s->rate_other - other0 == checked && calls >= 1 &&
               calls <= checked / NG_RATE_RETRY + 1 && flip_rate == 0);
        fake_set_flip_rate(2, 1);
        int back = -1;
        for (int i = 0; i < 300 && back < 0; i++) {
            grid_step(&r, 33333333);
            if (flip_rate == 0)
                back = i;
        }
        EXPECT(back >= 0 && back <= (int)(NG_RATE_RETRY + 1) * 17);
        if (fails)
            printf("  60 to 120 at 30 FPS: checked %u other %u calls %u, the game's call answered after %d\n", checked,
                   t->s->rate_other - other0, calls, back);
        sim_g = 15000000;
        grid_stop(t, core);
    }

    /* 5u. Unlocked (mode 3): no stage, the game's own flips at NG's rate 0. A game slower than the display (50 FPS at
     * 120 Hz, 25 FPS at 60 Hz) reads as another rate at every measure, as a GPU-bound stretch does in the other modes:
     * NG's rate is set again once each NG_RATE_RETRY measures at most, and stays 0. A game faster than the display (90
     * FPS at 60 Hz) reads NG's rate and nothing is set again. B5-20: the game applies its video settings (its own call,
     * rate 1: 30 FPS at 60 Hz): NG's rate 0 is back within two measures (a measure counts the game's frames in which a
     * flip went up: one in three at 90 FPS on its own 30 FPS rate), one call, under a second; with rate_again 0 it stays
     * the game's.
     * B5-9: Frame Generation Off puts back the game's own rate as the game set it (its interval in its data, the
     * profile's flip_interval), On sets NG's 0 again */
    static const struct { uint32_t hz; uint64_t work; } unl[] = { { 120, 20000000 }, { 60, 40000000 }, { 60, 11000000 } };
    for (unsigned c = 0; c < sizeof unl / sizeof unl[0]; c++) {
        static volatile int32_t interval; /* the game's own, as its present keeps it: 2 = rate 1, its 30 FPS lock */
        interval = 2;
        grid_begin(1000000000ull / unl[c].hz, 8000000);
        start(t, stub, core);
        t->s->launch_at = (uint64_t)(uintptr_t)l;
        t->s->stay = 1;
        t->s->tsc_hz = 1000000000ull;
        t->s->fn_usleep = (uint64_t)(uintptr_t)fake_usleep;
        t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = 3, t->s->cfg.pace_grid = 1;
        t->s->cfg.rate_again = NG_DEF_rate_again;
        t->s->run_mode = 3;
        t->s->rate_own_at = c == 2 ? (uint64_t)(uintptr_t)&interval : 0;
        t->s->cfg_set = 1;
        flip_rate = 1, rate_calls = queue_now = 0;
        r = (struct scene_run){ t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, 1, 1.0f, 0 };
        r.apply->magic = NG_APPLY_MAGIC;
        for (int i = 0; i < 600; i++)
            grid_step(&r, unl[c].work);
        const uint32_t calls = t->s->rate_again_calls, checked = t->s->rate_checked;
        EXPECT(flip_rate == 0 && t->s->extra_flips == 0 && t->s->show_flips > 100 && checked >= 8 &&
               (c < 2 ? calls >= 1 && calls <= checked / NG_RATE_RETRY + 1 && t->s->rate_found == 1
                      : calls == 0 && t->s->rate_found == 0 && t->s->rate_other == 0));
        if (fails)
            printf("  unlocked %u Hz at %.1f ms: rate %d again %u checked %u found %d shown %u\n", unl[c].hz,
                   unl[c].work / 1e6, flip_rate, calls, checked, t->s->rate_found, t->s->show_flips);
        if (c == 2) {
            EXPECT(t->s->rate_restore == 1 && t->s->rate_restore_own == 1);
            fake_set_flip_rate(2, 1); /* the game's apply: its own rate 1 */
            int back = -1;
            for (int i = 0; i < 100 && back < 0; i++) {
                grid_step(&r, unl[c].work);
                if (flip_rate == 0)
                    back = i;
            }
            EXPECT(back >= 0 && (uint64_t)back * unl[c].work < 1000000000ull && t->s->rate_again_calls == calls + 1);
            for (int i = 0; i < 100; i++)
                grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 0 && t->s->rate_again_calls == calls + 1 && t->s->rate_found == 0);
            t->s->cfg.rate_again = 0; /* off: the game's rate stays until frame generation comes back */
            fake_set_flip_rate(2, 1);
            for (int i = 0; i < 100; i++)
                grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 1 && t->s->rate_again_calls == calls + 1);
            t->s->cfg.rate_again = NG_DEF_rate_again;
            for (int i = 0; i < 40; i++)
                grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 0);
            /* Off: the game's own rate as it set it; the game's own value is read at each of NG's calls, so a later
             * interval of the game's (3: 20 FPS at 60 Hz) is the one put back */
            interval = 3;
            const uint32_t calls3 = t->s->rate_again_calls;
            fake_set_flip_rate(2, 2);
            for (int i = 0; i < 200; i++)
                grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 0 && t->s->rate_again_calls == calls3 + 1);
            t->s->cfg.enabled = 0;
            grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 2 && t->s->rate_restore == 2 && t->s->rate_restore_own == 1);
            t->s->cfg.enabled = 1;
            grid_step(&r, unl[c].work);
            EXPECT(flip_rate == 0);
            printf("  Unlocked at 60 Hz, 90 FPS: the game's apply answered after %d frames (%.0f ms); Frame Generation Off "
                   "put back the game's own rate %d\n", back, back * unl[c].work / 1e6, t->s->rate_restore);
        }
        grid_stop(t, core);
    }

    /* 5v. B5-9: a mode with added frames, 40 to 120 at 120 Hz, the game at 25 ms (40 FPS): the rate guessed from its
     * frame time over the display's is 2 (a frame every 3 display frames), not what the game had set (its 30 FPS lock,
     * rate 1). With the game's own place known (flip_interval) the end of the stage and the stop put back rate 1.
     * Frame Generation Off then holds the row's 40 FPS (core/show.c off_flip): NG's rate 2 where the game's own is 1;
     * where the guess is 2 already nothing is set. With off_lock 0 the rate put back stays, as before off_lock */
    for (int c = 0; c < 4; c++) {
        const int own = c & 1, lock = c < 2;
        static volatile int32_t interval;
        interval = 2;
        grid_own_at = own ? (uint64_t)(uintptr_t)&interval : 0;
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        grid_own_at = 0;
        t->s->cfg.off_lock = lock;
        for (int i = 0; i < 100; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->rate_restore_own == (uint32_t)own && t->s->rate_restore == (own ? 1 : 2) && flip_rate == 0);
        EXPECT(t->s->off_rate == -1 && t->s->off_why == NG_OFF_NOT_OFF);
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->copy == NG_COPY_PAUSED && flip_rate == (own ? 1 : 2)); /* the stage's end: the game's own */
        const int calls = rate_calls;
        for (int i = 0; i < 40; i++)
            grid_step_queued(&r, 15000000);
        if (lock && own)
            EXPECT(flip_rate == 2 && t->s->off_rate == 2 && t->s->off_why == NG_OFF_HELD && t->s->off_fps == 40 &&
                   t->s->gpu_busy == 1 && rate_calls == calls + 1 && t->s->mode_live == 0 && t->s->rate_asked == 2);
        else
            EXPECT(flip_rate == (own ? 1 : 2) && t->s->off_rate == -1 && t->s->gpu_busy == 0 && rate_calls == calls &&
                   t->s->off_why == (lock ? NG_OFF_OWN : NG_OFF_SWITCH));
        t->s->cfg.enabled = 1;
        for (int i = 0; i < 20 && t->s->copy != NG_COPY_SHOWING; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->copy == NG_COPY_SHOWING && flip_rate == 0 && t->s->off_rate == -1 && t->s->off_why == NG_OFF_NOT_OFF &&
               t->s->rate_restore == (own ? 1 : 2) && t->s->rate_restore_rc == 0);
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->mode_live == 2 && t->s->rate_asked == 0 && t->s->rate_found == 0 && t->s->added_per_frame == 2);
        printf("  40 to 120, Frame Generation Off, off_lock %d: the game's rate put back %d (%s), held at Off %d\n", lock,
               t->s->rate_restore, own ? "the game's own, as it set it" : "guessed from its frame time",
               lock ? 2 : t->s->rate_restore);
        grid_stop(t, core);
        EXPECT(flip_rate == (own ? 1 : 2));
    }

    /* 5v2. Frame Generation Off holds the game at the row's game rate (off_lock 1, the default), the game's own rate 1
     * known. 40 to 120 at 120 Hz, the game's work 21.8 ms a frame (the tester's PS5 Pro: 45.8 FPS,
     * uneven): its frames go up every third display frame, 40.0 a second, where its own rate 1 gave every second or
     * third. The game's apply of its video settings (its rate 1
     * again) is answered as while the stage shows (rate_again); the stop puts the game's own back */
    {
        static volatile int32_t interval;
        interval = 2;
        grid_own_at = (uint64_t)(uintptr_t)&interval;
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        const uint64_t work = 21800000;
        grid_own_at = 0;
        const struct ng_shared *p = t->s;
        /* off_lock 0 first, the game as before: uneven, above 40 FPS */
        t->s->cfg.off_lock = 0;
        grid_fg_off(t, &r, work, 100);
        uint64_t count0 = sim_shown, at0 = sim_shown_at, t0 = drawn_tsc;
        int uneven = 0;
        for (int i = 0; i < 400; i++) {
            grid_step_queued(&r, work);
            uneven += sim_shown > count0 && sim_shown_at - at0 != (sim_shown - count0) * 2 * sim_v;
            count0 = sim_shown, at0 = sim_shown_at;
        }
        const int uneven0 = uneven;
        const double before = 400.0 * 1e9 / (double)(drawn_tsc - t0);
        EXPECT(flip_rate == 1 && p->off_why == NG_OFF_SWITCH && uneven > 100 && before > 45.0 && before < 47.0);
        t->s->cfg.off_lock = 1;
        for (int i = 0; i < 100; i++)
            grid_step_queued(&r, work);
        const uint32_t other0 = p->rate_other, again0 = p->rate_again_calls;
        count0 = sim_shown, at0 = sim_shown_at, t0 = drawn_tsc, uneven = 0;
        for (int i = 0; i < 400; i++) {
            grid_step_queued(&r, work);
            uneven += sim_shown > count0 && sim_shown_at - at0 != (sim_shown - count0) * 3 * sim_v;
            count0 = sim_shown, at0 = sim_shown_at;
        }
        const double fps = 400.0 * 1e9 / (double)(drawn_tsc - t0);
        EXPECT(flip_rate == 2 && p->off_why == NG_OFF_HELD && p->off_rate == 2 && uneven == 0 && fps > 39.6 && fps < 40.4);
        EXPECT(p->rate_found == 2 && p->rate_other == other0 && p->rate_again_calls == again0 && p->mode_live == 0 &&
               p->rate_asked == 2 && p->copy == NG_COPY_PAUSED && p->extra_flips > 0);
        printf("  40 to 120 at 120 Hz, Frame Generation Off, the game's work 21.8 ms: %.1f FPS at its own rate 1, "
               "%d of 400 frames not 2 display frames (off_lock 0); %.1f FPS, every frame 3 display frames (off_lock 1, "
               "NG's rate 2)\n", before, uneven0, fps);
        /* the game's apply: NG's rate again after a measure, one call */
        fake_set_flip_rate(2, 1);
        int back = -1;
        for (int i = 0; i < 100 && back < 0; i++) {
            grid_step_queued(&r, work);
            if (flip_rate == 2)
                back = i;
        }
        EXPECT(back >= 0 && back <= 2 * 16 && p->rate_again_calls == again0 + 1);
        for (int i = 0; i < 100; i++)
            grid_step_queued(&r, work);
        EXPECT(flip_rate == 2 && p->rate_again_calls == again0 + 1 && p->rate_found == 2);
        t->s->cfg.rate_again = 0; /* off: the game's rate stays */
        fake_set_flip_rate(2, 1);
        for (int i = 0; i < 100; i++)
            grid_step_queued(&r, work);
        EXPECT(flip_rate == 1 && p->rate_again_calls == again0 + 1 && p->off_rate == 2);
        t->s->cfg.rate_again = 1; /* at every frame */
        grid_step_queued(&r, work);
        EXPECT(flip_rate == 2);
        t->s->cfg.rate_again = NG_DEF_rate_again;
        /* the stop while NG's rate holds: the game's own back before the core goes */
        EXPECT(p->gpu_busy == 1);
        grid_stop(t, core);
        EXPECT(flip_rate == 1 && p->rate_restore == 1 && p->rate_restore_rc == 0 && p->gpu_busy == 0);
    }

    /* 5v3. the rate by the row and the output. 30 to 60 on a 120 Hz output: rate 3, every fourth display frame; a
     * system that takes no rate above 2 leaves the game's own, says so, and is not asked again. 60 to 120 at 120 Hz and
     * 30 to 60 at 60 Hz: the game's own rate 1 is the lock, nothing set; with another rate of the game's own (0) NG
     * holds 1 */
    {
        static volatile int32_t interval;
        interval = 2;
        for (int refuse = 0; refuse < 2; refuse++) {
            grid_own_at = (uint64_t)(uintptr_t)&interval;
            grid_start(t, stub, core, l, &r, 0, 1000000000ull / 120, 1, 15000000, 0);
            grid_own_at = 0;
            EXPECT(flip_rate == 1); /* 30 to 60 on 120 Hz: each flip 2 display frames */
            rate_refuse_above = refuse ? 2 : -1;
            grid_fg_off(t, &r, 15000000, 40);
            const int calls = rate_calls;
            for (int i = 0; i < 200; i++)
                grid_step_queued(&r, 15000000);
            if (refuse)
                EXPECT(flip_rate == 1 && t->s->off_rate == -1 && t->s->off_why == NG_OFF_REFUSED && t->s->off_fps == 30 &&
                       t->s->off_rc == (int32_t)0x80290001 && rate_calls == calls && t->s->gpu_busy == 0);
            else
                EXPECT(flip_rate == 3 && t->s->off_rate == 3 && t->s->off_why == NG_OFF_HELD && t->s->off_fps == 30 &&
                       t->s->rate_found == 3 && rate_calls == calls);
            rate_refuse_above = -1;
            t->s->cfg.enabled = 1;
            for (int i = 0; i < 20 && t->s->copy != NG_COPY_SHOWING; i++)
                grid_step(&r, 15000000);
            EXPECT(t->s->copy == NG_COPY_SHOWING && flip_rate == 1);
            grid_stop(t, core);
            EXPECT(flip_rate == 1);
        }
        static const struct { int32_t mode; uint64_t v; int32_t interval, rate; uint32_t why, fps; } rows[] = {
            { 2, 1000000000ull / 120, 2, 1, NG_OFF_OWN, 60 },
            { 2, 1000000000ull / 120, 1, 1, NG_OFF_HELD, 60 },
            { 0, 1000000000ull / 60, 2, 1, NG_OFF_OWN, 30 },
            { 0, 1000000000ull / 60, 1, 1, NG_OFF_HELD, 30 },
        };
        for (unsigned c = 0; c < sizeof rows / sizeof rows[0]; c++) {
            interval = rows[c].interval;
            grid_own_at = (uint64_t)(uintptr_t)&interval;
            grid_start(t, stub, core, l, &r, rows[c].mode, rows[c].v, 1, 8000000, 0);
            grid_own_at = 0;
            t->s->cfg.enabled = 0;
            for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
                grid_step(&r, 8000000);
            const int calls = rate_calls;
            for (int i = 0; i < 40; i++)
                grid_step_queued(&r, 8000000);
            const int held = rows[c].why == NG_OFF_HELD;
            EXPECT(t->s->copy == NG_COPY_PAUSED && flip_rate == rows[c].rate && t->s->off_why == rows[c].why &&
                   t->s->off_fps == rows[c].fps && t->s->off_rate == (held ? rows[c].rate : -1) &&
                   rate_calls == calls + held && t->s->gpu_busy == (uint32_t)held);
            grid_stop(t, core);
            EXPECT(flip_rate == rows[c].interval - 1);
        }
        printf("  Frame Generation Off: 30 to 60 at 120 Hz held by rate 3 (a refusal leaves the game's own, asked once); "
               "60 to 120 at 120 Hz and 30 to 60 at 60 Hz: the game's own rate 1, nothing set\n");
    }

    /* 5v4. never faster than the frame the game is timed for: 40 to 120 at 120 Hz with the game's frame step as it
     * ships (1/30 s) is held at 30 FPS, rate 3; lifted, at 40 FPS, rate 2. A Frame Rates change while Off (mode_now) to
     * 30 to 60: the game's own rate back, then rate 3. Back to 40 to 120 with the 120 Hz request (change_hz 1): the
     * game's own rate is back before the question and the request go, stays through the 2 s, then rate 2. The 120 Hz
     * question alone: the game's own rate at it too. An output where 40 FPS does not divide (100 Hz), and a screen
     * with VRR: no rate of NG's, the game's own */
    {
        static volatile int32_t interval;
        static volatile uint32_t step;
        interval = 2, step = 0x39aec33eu; /* lifted */
        grid_own_at = (uint64_t)(uintptr_t)&interval;
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        t->s->step_at = (uint64_t)(uintptr_t)&step, t->s->step_stock = 0x3d088889u;
        grid_fg_off(t, &r, 15000000, 40);
        EXPECT(flip_rate == 2 && t->s->off_fps == 40);
        step = 0x3d088889u; /* the game's own again */
        grid_step_queued(&r, 15000000);
        EXPECT(flip_rate == 3 && t->s->off_rate == 3 && t->s->off_fps == 30 && t->s->rate_restore_rc == 0);
        step = 0x39aec33eu;
        grid_step_queued(&r, 15000000);
        EXPECT(flip_rate == 2 && t->s->off_rate == 2 && t->s->off_fps == 40);
        t->s->step_at = 0;
        const int calls = rate_calls;
        t->s->change_mode = 0, t->s->change_hz = 0, t->s->change_back_on = 0;
        t->s->change_seq = t->s->change_done + 1;
        for (int i = 0; i < 8; i++)
            grid_step_queued(&r, 15000000);
        EXPECT(t->s->change_done == t->s->change_seq && t->s->change_why == NG_CHANGE_APPLIED && t->s->run_mode == 0 &&
               flip_rate == 3 && t->s->off_rate == 3 && t->s->off_fps == 30 && rate_calls == calls + 2 &&
               t->s->rate_restore == 1 && t->s->rate_restore_rc == 0 && t->s->copy == NG_COPY_PAUSED);
        const struct ng_launch keep = *l;
        {
            l->fn_output_supported = (uint64_t)(uintptr_t)fake_output_supported;
            l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure_output;
            output_offer = 1, output_switch = 0, output_ask_rate = output_request_rate = -1;
            const int asks = output_asks, requests = output_requests, calls2 = rate_calls;
            t->s->change_mode = 1, t->s->change_hz = 1, t->s->change_back_on = 0;
            const uint32_t seq = t->s->change_done + 1;
            t->s->change_seq = seq;
            int waited = 0, other = 0;
            for (int i = 0; i < 400 && t->s->change_done != seq; i++) {
                grid_step_queued(&r, 15000000);
                if (t->s->change_done != seq)
                    waited++, other += flip_rate != 1 || t->s->off_why != NG_OFF_CHANGE || t->s->off_rate != -1;
            }
            EXPECT(t->s->change_done == seq && t->s->change_why == NG_CHANGE_APPLIED && t->s->run_mode == 1 &&
                   output_asks == asks + 1 && output_requests == requests + 1 && output_ask_rate == 1 &&
                   output_request_rate == 1 && waited > 50 && other == 0 && rate_calls == calls2 + 1);
            for (int i = 0; i < 8; i++)
                grid_step_queued(&r, 15000000);
            EXPECT(flip_rate == 2 && t->s->off_rate == 2 && t->s->off_why == NG_OFF_HELD && t->s->off_fps == 40 &&
                   rate_calls == calls2 + 2 && t->s->copy == NG_COPY_PAUSED);
            output_ask_rate = -1;
            t->s->hz_ask_seq = t->s->hz_ask_done + 1;
            for (int i = 0; i < 8; i++)
                grid_step_queued(&r, 15000000);
            EXPECT(t->s->hz_ask_done == t->s->hz_ask_seq && output_asks == asks + 2 && output_ask_rate == 1 &&
                   flip_rate == 2 && t->s->off_rate == 2 && t->s->off_why == NG_OFF_HELD && rate_calls == calls2 + 4);
        }
        grid_stop(t, core);
        EXPECT(flip_rate == 1);
        *l = keep;

        grid_start(t, stub, core, l, &r, 1, 10000000, 1, 15000000, 0); /* 100 Hz */
        grid_own_at = 0;
        {
            const int calls100 = rate_calls;
            grid_fg_off(t, &r, 15000000, 40);
            EXPECT(flip_rate == 1 && t->s->off_rate == -1 && t->s->off_why == NG_OFF_NO_OUTPUT && rate_calls == calls100 + 1 &&
                   t->s->gpu_busy == 0);
        }
        grid_stop(t, core);

        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        grid_force = 1, grid_vrr_ns = 8341675;
        grid_waits[0] = 8319000, grid_waits[1] = 20884000;
        grid_own_at = (uint64_t)(uintptr_t)&interval;
        grid_start(t, stub, core, l, &r, 1, 8341675, 1, 15000000, 0);
        grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_own_at = 0;
        EXPECT(t->s->grid_vrr == 1);
        {
            const int calls_vrr = rate_calls;
            grid_fg_off(t, &r, 15000000, 40);
            EXPECT(flip_rate == 1 && t->s->off_rate == -1 && t->s->off_why == NG_OFF_NO_OUTPUT && rate_calls == calls_vrr + 1 &&
                   t->s->gpu_busy == 0);
        }
        grid_stop(t, core);
        *l = keep;
        printf("  Frame Generation Off: 40 to 120 held at 30 FPS while the frame step is the game's own, at 40 FPS lifted; "
               "30 to 60 picked while Off: rate 3; 40 to 120 picked with the 120 Hz request: the game's own rate at "
               "the request, then rate 2; 100 Hz and a screen with VRR: the game's own rate\n");
    }

    /* 5w. B4-21b: the flip queue's pile one deeper after a GPU-heavy frame. 40 to 120 on the grid with time to spare
     * (the game 15 ms, its GPU frame 15 ms): one frame whose GPU work takes 40 ms misses its vblank, the display shows
     * the flip before once more, and the grid keeps its place, so from then on one flip more waits at every frame's
     * release (pending, the timeline's, 2 -> 4: two vblanks missed) and the release-to-screen time is longer by as many
     * display frames. Nothing
     * else takes it back (the hold acts above queue_base + queue). The drain (core/show.c queue_drain) waits for a
     * moment nobody sees: no drain over 5 s of play without a camera cut; at the first cut the pile goes back to
     * queue_base, the delay is as before, and no display frame goes without a new flip (nothing shown twice or left
     * out). A second latch with no cut at all is drained after DRAIN_LATE_S (10 s), once. (A GPU-bound stretch is left
     * alone by queue_drain's gpu_done, NG's own passes not done at the release; the fakes finish them at once, so that
     * part is the console's to show) */
    {
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        const struct ng_shared *p = t->s;
        const double before = grid_delay(&r, 15000000, 300, 200);
        const uint32_t base_pending = (uint32_t)(p->flip_status[6] >> 32);
        sim_timing = 1;
        const uint64_t starved0 = sim_starved;
        sim_g = 40000000; /* one heavy frame */
        grid_step(&r, 15000000);
        sim_g = 15000000;
        for (int i = 0; i < 4; i++)
            grid_step(&r, 15000000);
        const uint64_t latch_starved = sim_starved - starved0;
        const uint32_t latched = (uint32_t)(p->flip_status[6] >> 32);
        const double held = grid_delay(&r, 15000000, 0, 200); /* 5 s with no cut: no drain */
        const uint32_t still = (uint32_t)(p->flip_status[6] >> 32), drains_held = p->queue_drains;
        sim_timing = 1;
        const uint64_t starved1 = sim_starved;
        grid_step_cut(&r, 15000000, 1); /* a camera cut */
        for (int i = 0; i < 40; i++)
            grid_step(&r, 15000000);
        const uint64_t drain_starved = sim_starved - starved1;
        const uint32_t drained = (uint32_t)(p->flip_status[6] >> 32);
        const double after = grid_delay(&r, 15000000, 0, 200);
        EXPECT(base_pending == p->queue_base && latch_starved >= 1 && latched > base_pending && still == latched &&
               drains_held == 0 && held > before + 7.0);
        EXPECT(p->queue_drains == 1 && p->queue_drains_late == 0 && drain_starved == 0 && drained == base_pending &&
               after < before + 0.5 && after > before - 0.5);
        printf("  grid, a pile deeper after a frame late on the GPU: pending %u -> %u, release to its flip %.1f ms "
               "-> %.1f ms (no drain in 5 s without a camera cut), %.1f ms after the drain at a camera cut (pending %u, %llu "
               "display frames without a new flip)\n", base_pending, latched, before, held, after, drained,
               (unsigned long long)drain_starved);
        /* again, with no cut: drained once after DRAIN_LATE_S, and not again */
        sim_timing = 1;
        sim_g = 40000000;
        grid_step(&r, 15000000);
        sim_g = 15000000;
        for (int i = 0; i < 4; i++)
            grid_step(&r, 15000000);
        const uint64_t starved2 = sim_starved; /* the heavy frame's own missed vblanks before; none from here on */
        int late_at = -1;
        for (int i = 0; i < 600; i++) {
            grid_step(&r, 15000000);
            if (late_at < 0 && p->queue_drains_late)
                late_at = i;
        }
        const uint32_t pending_late = (uint32_t)(p->flip_status[6] >> 32);
        EXPECT(p->queue_drains == 2 && p->queue_drains_late == 1 && late_at >= 390 && late_at <= 420 &&
               sim_starved == starved2 && pending_late == base_pending);
        if (fails)
            printf("  pile: drains %u late %u (at frame %d), pending %u, starved %llu, grid waits %u late %u anchors %u\n",
                   p->queue_drains, p->queue_drains_late, late_at, pending_late,
                   (unsigned long long)(sim_starved - starved2), p->grid_waits, p->grid_late, p->grid_anchors);
        sim_timing = 0;
        grid_stop(t, core);
    }

    /* 5x. 30 to 60 with the GPU still on the frame before when the game's flip comes in (the Quality preset on a PS5
     * Pro: a tester's "huge input delay" on 1.0.0-beta7-test3, 2026-12-18). The game 20 ms, its GPU frame 36 ms, and
     * NG's end marker one frame behind at every flip (grid_step_behind), so queue_drain's gpu_done never holds, as in
     * the console's reports (0 drains in up to 358,747 frames). One frame whose GPU work takes 75 ms misses its
     * vblanks: from then on each frame's first flip waits that many display frames more for the screen after the GPU
     * handed it over, which the flip status tells (first_flip_wait_ms).
     *   a. pace_grid 1, the default: measured and told, never drained. The pile stays over 25 s with a camera cut in
     *      them.
     *   b. pace_grid 2 with Frame Queue 4, which keeps two flips' times more than the margin: nothing is drained.
     *   c. pace_grid 2, Frame Queue 2: no drain before SPARE_RUN frames or without a cut; at a camera cut one display
     *      frame goes, the next once that drain's gap is over and DRAIN_LATE_S more passed with nothing to hide it, until the
     *      first flip waits less than a display frame and a half, and no less than half of one. No display frame goes
     *      without a new flip by it, the pile does not come back, and the delay falls by what the wait fell.
     *   d. Still frames (a menu) are no evidence: with a new pile and an empty run, 700 of them drain nothing; frames
     *      in motion fill the run, and the next still frame hides the drain.
     *   e. A pile back within SPARE_WATCH_S of a drain (a second heavy frame) makes the next one wait twice as long,
     *      and that one too waits for a camera cut once its gap is over (before the review it went at once there).
     *   f. 40 to 120 with the same GPU and the same pile: nothing of this runs.
     *   g. What the flip's time to spare is for, and why 1 is the default: on the console's flip queue (sim_idle_now) a
     *      frame the GPU hands over 13 ms late is not seen while a flip's time is kept (Frame Queue 3: the first flip
     *      waits about 27 ms, as on every console so far), and is seen once it is drained (Frame Queue 2: about 11 ms
     *      left): a flip is lost or a display frame goes without a new one, at every such frame */
    {
        const uint64_t v = 1000000000ull / 60, work = 20000000;
        const uint32_t slot_us = (uint32_t)(v / 1000u), need_us = slot_us * 3 / 2;
        grid_start(t, stub, core, l, &r, 0, v, 1, 20000000, 0);
        const struct ng_shared *p = t->s;
        sim_g = 36000000;
        t->s->cfg.pace_grid = 1;
        const double before = grid_delay_behind(t, &r, work, 200, 100);
        const uint32_t wait0 = p->spare_wait_us, gpu0 = (uint32_t)p->flip_status[6];
        sim_timing = 1;
        sim_g = 75000000; /* one heavy frame */
        grid_step_behind(t, &r, work, 0);
        sim_g = 36000000;
        for (int i = 0; i < 6; i++)
            grid_step_behind(t, &r, work, 0);
        const double piled = grid_delay_behind(t, &r, work, 0, 100);
        const uint32_t wait1 = p->spare_wait_us, piles = (wait1 - wait0 + slot_us / 2) / slot_us;
        EXPECT(p->show_lag_max >= 1 && gpu0 == 2 && wait0 < slot_us && piles >= 1 && piles <= 3 && wait1 >= need_us &&
               wait1 < slot_us * 7 / 2 && piled > before + 16.0);
        /* a. as before: the pile stays */
        for (int i = 0; i < 750; i++)
            grid_step_behind(t, &r, work, i == 100);
        const double stays = grid_delay_behind(t, &r, work, 0, 100);
        EXPECT(p->queue_drains == 0 && p->spare_drains == 0 && p->spare_wait_us + 300 > wait1 &&
               p->spare_wait_us < wait1 + 300 && stays > piled - 0.5 && stays < piled + 0.5);
        /* b. Frame Queue 4 */
        t->s->cfg.pace_grid = 2, t->s->cfg.queue = 4;
        for (int i = 0; i < 750; i++)
            grid_step_behind(t, &r, work, i == 100);
        const double kept = grid_delay_behind(t, &r, work, 0, 100);
        /* the wait with nothing held on the flip queue (Frame Queue 2 holds the pile's frames 3.3 ms each here) */
        const uint32_t wait_b = p->spare_wait_us;
        EXPECT(p->spare_drains == 0 && wait_b + 300 > wait1 && wait_b < wait1 + slot_us / 2 && wait_b < slot_us * 7 / 2);
        /* c. Frame Queue 2 */
        const uint32_t wanted = (wait_b - need_us) / slot_us + 1; /* drains until the wait is below the need */
        t->s->cfg.queue = 2;
        const uint64_t starved0 = sim_starved;
        for (int i = 0; i < 60; i++)
            grid_step_behind(t, &r, work, 0);
        const uint32_t early = p->spare_drains;
        for (int i = 0; i < 40; i++) /* the run is full: nothing to hide a drain yet */
            grid_step_behind(t, &r, work, 0);
        const uint32_t unhidden = p->spare_drains;
        grid_step_behind(t, &r, work, 1); /* a camera cut */
        const uint32_t at_cut = p->spare_drains, late_at_cut = p->spare_drains_late;
        int frames_to_next = -1;
        for (int i = 0; i < 2300; i++) { /* 77 s with no cut: past the watch of the last drain */
            grid_step_behind(t, &r, work, 0);
            if (frames_to_next < 0 && p->spare_drains == 2)
                frames_to_next = i;
        }
        const uint32_t drained = p->spare_drains, wait2 = p->spare_wait_us;
        const double after = grid_delay_behind(t, &r, work, 0, 100);
        const double fell = (double)(wait_b - wait2) / 1000.0, back_to = (double)(wait2 - wait0) / 1000.0;
        EXPECT(early == 0 && unhidden == 0 && at_cut == 1 && late_at_cut == 0 && drained == wanted &&
               p->spare_drains_late == drained - 1 && p->queue_drains == 0 && p->spare_back == 0 &&
               sim_starved == starved0);
        EXPECT(wait2 + 300 > wait_b - drained * slot_us && wait2 < wait_b - drained * slot_us + 300 && wait2 < need_us &&
               wait2 + 50 >= slot_us / 2 && after > before + back_to - 0.5 && after < before + back_to + 0.5 &&
               after < kept - fell + 0.5 && after > kept - fell - 0.5);
        /* the gap of the drain before (DRAIN_GAP_S, 300 frames), then DRAIN_LATE_S (300) with nothing to hide it:
         * before the review the second went 364 frames on, the run full again and 10 s from then */
        EXPECT(drained < 2 || (frames_to_next >= 592 && frames_to_next <= 608));
        printf("  30 to 60, the GPU a frame behind when the flip comes in: release to its flip %.1f ms, the first flip "
               "waits %.1f ms for the screen; after a heavy frame %.1f ms and %.1f ms, and so it stays with pace_grid 1 "
               "(%.1f ms after 25 s) and with 2 and Frame Queue 4 (%.1f ms and %.1f ms); pace_grid 2, Frame Queue 2: %u display frame(s) "
               "drained (the first at a camera cut, the next %d frames on), %.1f ms and %.1f ms, %llu display frames "
               "without a new flip by it\n",
               before, wait0 / 1000.0, piled, wait1 / 1000.0, stays, kept, wait_b / 1000.0, drained, frames_to_next, after,
               wait2 / 1000.0,
               (unsigned long long)(sim_starved - starved0));
        /* d. still frames are no evidence */
        sim_g = 75000000;
        grid_step_behind(t, &r, work, 0);
        sim_g = 36000000;
        for (int i = 0; i < 6; i++)
            grid_step_behind(t, &r, work, 0);
        const uint32_t d_start = p->spare_drains, back_start = p->spare_back;
        for (int i = 0; i < 700; i++)
            grid_step_behind(t, &r, work, 2);
        const uint32_t d_stills = p->spare_drains, wait_stills = p->spare_wait_us;
        for (int i = 0; i < 100; i++)
            grid_step_behind(t, &r, work, 0);
        const uint32_t d_moving = p->spare_drains;
        int stills_to_drain = -1;
        for (int i = 0; i < 8 && stills_to_drain < 0; i++) {
            grid_step_behind(t, &r, work, 2);
            if (p->spare_drains != d_moving)
                stills_to_drain = i;
        }
        const uint32_t d1 = p->spare_drains, late1 = p->spare_drains_late;
        EXPECT(wait_stills >= need_us && d_stills == d_start && d_moving == d_start && stills_to_drain >= 0 &&
               d1 == d_start + 1 && late1 == drained - 1 && p->spare_back == back_start);
        /* e. the pile back within SPARE_WATCH_S of that drain: the next one waits twice as long */
        for (int i = 0; i < 30; i++)
            grid_step_behind(t, &r, work, 0);
        sim_g = 75000000; /* one second after that drain */
        grid_step_behind(t, &r, work, 0);
        sim_g = 36000000;
        int next_at = -1;
        for (int i = 0; i < 1100; i++) { /* a camera cut every 50 frames */
            grid_step_behind(t, &r, work, i % 50 == 49);
            if (next_at < 0 && p->spare_drains != d1)
                next_at = i;
        }
        /* 2 x DRAIN_GAP_S from the drain: 600 frames less the 31 before the heavy frame is frame 569, and the drain
         * is at the first camera cut from there, frame 599, hidden */
        EXPECT(p->spare_back == back_start + 1 && next_at >= 597 && next_at <= 601 && p->spare_drains == d1 + 1 &&
               p->spare_drains_late == late1);
        if (fails)
            printf("  spare: wanted %u, early %u unhidden %u at_cut %u; stills: wait %.1f ms, drains %u -> %u -> %u, %d "
                   "stills to the drain; back %u -> %u, the next drain %d frames after the second heavy frame, wait %.1f ms\n",
                   wanted, early, unhidden, at_cut, wait_stills / 1000.0, d_start, d_stills, d1, stills_to_drain,
                   back_start, p->spare_back, next_at, p->spare_wait_us / 1000.0);
        sim_timing = 0;
        grid_stop(t, core);
        /* f. 40 to 120: the same GPU a frame behind, the same pile: left alone */
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        p = t->s;
        (void)grid_delay_behind(t, &r, 15000000, 200, 100);
        const uint32_t pending_f = (uint32_t)(p->flip_status[6] >> 32);
        sim_g = 40000000;
        grid_step_behind(t, &r, 15000000, 0);
        sim_g = 15000000;
        for (int i = 0; i < 750; i++)
            grid_step_behind(t, &r, 15000000, i % 100 == 99);
        EXPECT((uint32_t)(p->flip_status[6] >> 32) > pending_f && p->spare_drains == 0 && p->queue_drains == 0 &&
               p->spare_back == 0 && p->spare_wait_us == 0xffffffffu); /* and no wait is told outside 30 to 60 */
        grid_stop(t, core);
        /* g. the flip's time to spare and a late frame */
        {
            uint64_t lost[2], starved[2];
            uint32_t wait_g[2], drains_g[2];
            for (int with = 0; with < 2; with++) {
                grid_start(t, stub, core, l, &r, 0, v, 1, 20000000, 0);
                p = t->s;
                sim_g = 26000000;
                t->s->cfg.pace_grid = 2, t->s->cfg.queue = with ? 2 : 3;
                (void)grid_delay_behind(t, &r, work, 200, 100);
                sim_g = 75000000; /* a heavy frame: flips pile up behind the screen */
                grid_step_behind(t, &r, work, 0);
                sim_g = 26000000;
                for (int i = 0; i < 2400; i++) /* 80 s with a camera cut every 100 frames: what is to be drained is */
                    grid_step_behind(t, &r, work, i % 100 == 99);
                wait_g[with] = p->spare_wait_us, drains_g[with] = p->spare_drains;
                sim_idle_now = 1;
                for (int i = 0; i < 100; i++)
                    grid_step_behind(t, &r, work, 0);
                const uint64_t lost0 = sim_lost, starved0 = sim_starved;
                for (int i = 0; i < 2000; i++) { /* 20 frames whose GPU work takes 13 ms longer, 100 frames apart */
                    sim_g = i % 100 == 50 ? 39000000 : 26000000;
                    grid_step_behind(t, &r, work, 0);
                }
                sim_g = 26000000;
                lost[with] = sim_lost - lost0, starved[with] = sim_starved - starved0;
                sim_idle_now = 0;
                grid_stop(t, core);
            }
            printf("  30 to 60, 20 frames 13 ms late on the GPU: with a flip's time kept (the first flip waits %.1f ms, %u "
                   "drained) %llu flips lost and %llu display frames without a new flip; with it drained (%.1f ms, %u "
                   "drained) %llu and %llu\n", wait_g[0] / 1000.0, drains_g[0], (unsigned long long)lost[0],
                   (unsigned long long)starved[0], wait_g[1] / 1000.0, drains_g[1], (unsigned long long)lost[1],
                   (unsigned long long)starved[1]);
            EXPECT(wait_g[0] >= slot_us + 9000 && wait_g[0] < slot_us * 2 && lost[0] == 0 && starved[0] == 0);
            EXPECT(drains_g[1] > drains_g[0] && wait_g[1] < 13000 && wait_g[1] + 50 >= slot_us / 2 && lost[1] + starved[1] >= 20);
        }
    }

    /* 6. the review's cases: the measure at the start reads the display frame 0.1 % off the other side of the snap
     * between 120 and 119.88 Hz. The grid runs on the fitted frame, not on that reading: over 3000 frames at 40 to 120
     * the display never goes without a flip, and the delay stays the grid's, below the hold's alone */
    {
        static const struct { uint64_t v, measured; const char *name; } off[] = {
            { 8333333, 8340000, "120.00 Hz read as 8.340 ms" },
            { 8341675, 8326000, "119.88 Hz read as 8.326 ms" },
        };
        for (unsigned c = 0; c < sizeof off / sizeof off[0]; c++) {
            double delay[2];
            uint64_t starved[2];
            for (int grid = 0; grid < 2; grid++) {
                grid_start(t, stub, core, l, &r, 1, off[c].v, grid, 15000000, off[c].measured);
                EXPECT(t->s->vblank_ticks == off[c].measured && t->s->added_per_frame == 2);
                grid_delay(&r, 15000000, 20, 0); /* from the slow start to the game with time to spare */
                const uint32_t anchors0 = t->s->grid_anchors;
                sim_timing = 1; /* the starved vblanks from here on */
                grid_delay(&r, 15000000, 2580, 0);
                delay[grid] = grid_delay(&r, 15000000, 0, 400);
                starved[grid] = sim_starved;
                if (fails)
                    printf("  grid off: pace_grid %d starved %llu fits %u refused %u vblank %llu drains %u anchors %u late %u waits %u pace %u\n", grid,
                           (unsigned long long)sim_starved, t->s->grid_fits, t->s->grid_fit_refused, (unsigned long long)t->s->grid_vblank,
                           t->s->grid_drains, t->s->grid_anchors, t->s->grid_late, t->s->grid_waits, t->s->pace_waits);
                if (grid)
                    EXPECT(t->s->grid_fits >= 1 && t->s->grid_vblank + 2 >= off[c].v && t->s->grid_vblank <= off[c].v + 2 &&
                           t->s->grid_drains == 0 && t->s->grid_anchors == anchors0);
                grid_stop(t, core);
            }
            EXPECT(starved[0] == 0 && starved[1] == 0 && delay[1] < delay[0] - 10.0);
            printf("  grid %s: release to its flip %.1f ms before, %.1f ms on the grid after 3000 frames, %llu starved\n",
                   off[c].name, delay[0], delay[1], (unsigned long long)starved[1]);
        }
    }

    /* 6b. a screen with VRR: the display measure reads its idle rate (20.873 ms), the flips show 60 Hz; 30 to 60: the
     * hitch recorder's aim (and Anti-Lag's frame time, the same al_period) is the grid's period once the grid runs, the
     * measure's only without it (before: 41.746 ms with the grid too) */
    for (int grid = 0; grid < 2; grid++) {
        grid_start(t, stub, core, l, &r, 0, 1000000000ull / 60, grid, 20000000, 20873000);
        grid_delay(&r, 20000000, 200, 0);
        const struct ng_hitch *h = (const struct ng_hitch *)((const uint8_t *)t->s + NG_HITCH_OFFSET);
        EXPECT(t->s->vblank_ticks == 20873000 && t->s->added_per_frame == 1 &&
               (grid ? t->s->grid_fits >= 1 && h->aim_us == (uint32_t)(t->s->grid_period / 1000u) && h->aim_us > 33300 &&
                           h->aim_us < 33400
                     : h->aim_us == 41746));
        if (fails)
            printf("  grid VRR: pace_grid %d aim %u us, grid period %llu, fits %u refused %u vblank %llu\n", grid, h->aim_us,
                   (unsigned long long)t->s->grid_period, t->s->grid_fits, t->s->grid_fit_refused,
                   (unsigned long long)t->s->grid_vblank);
        grid_stop(t, core);
    }

    /* 6c. Anti-Lag on the grid, 40 to 120 (25 ms a frame): the next flip is due one period after this frame's place on
     * the grid, as ps5-mvfg's (m3b3/antilag.inc g_last_flip_tsc + g_period_ticks), not after its release. A frame 4
     * ms late keeps its place (grid_hold), so the read after it wakes about 4 ms sooner than at an even frame, and the
     * next flip comes on the grid again. Anchored at the late release, that read slept as long as at an even frame */
    {
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 2000000, 0);
        struct ng_pad *pad = (struct ng_pad *)((uint8_t *)t->s + NG_PAD_OFFSET);
        pad->magic = NG_PAD_MAGIC;
        t->s->cfg.anti_lag = 1;
        uint64_t slept[3] = { 0, 0, 0 };
        const uint32_t late0 = t->s->grid_late, anchors0 = t->s->grid_anchors;
        for (int i = 0; i < 303; i++) {
            const uint64_t read = drawn_tsc;
            if (pad->fn_before) /* the game's read of the controller, before its work for the frame */
                ((void (*)(struct ng_pad *, int32_t))(uintptr_t)pad->fn_before)(pad, 1);
            if (i >= 299 && i <= 301)
                slept[i - 299] = drawn_tsc - read;
            /* frame 300 comes 4 ms after its place on the grid: 29 ms after the frame before went */
            grid_step(&r, i == 300 ? 29000000 - (drawn_tsc - grid_rel[(grid_rel_n - 1) % 64]) : 15000000);
        }
        EXPECT(pad->fn_before && t->s->al_state == NG_AL_ON && t->s->grid_late == late0 + 1 &&
               t->s->grid_anchors == anchors0);
        EXPECT(slept[0] > 1000000 && slept[1] > 1000000 && slept[1] < slept[0] + 500000 &&
               slept[2] + 3000000 < slept[1]);
        EXPECT(grid_off(1, 0, 25000000) < 100000); /* the flip after the late one is on the grid */
        if (fails)
            printf("  grid anti-lag: slept %.2f, %.2f, after the late frame %.2f ms; late %u anchors %u\n",
                   slept[0] / 1e6, slept[1] / 1e6, slept[2] / 1e6, t->s->grid_late - late0, t->s->grid_anchors - anchors0);
        t->s->cfg.anti_lag = 0;
        pad->magic = 0;
        grid_stop(t, core);
    }

    /* 6d. the flip check (force_120hz=1, core/show.c flip_check_look) on a screen with VRR: 120 Hz granted, but the
     * measure reads 60 Hz (the display idles at 60 Hz until frames are added), so 40 to 120 adds one frame. Then the
     * screen shows each flip as it comes (a vblank every 1 ms here, so no run is rounded to 120 Hz's vblanks) and the
     * game runs at 35 FPS, its flips at the next vblank: runs of about 14.3 ms a flip. ps5-mvfg's 12.5 ms takes none of
     * them; the start's trial flip_wide=1 (struct ng_shared run_flip_wide) takes them, and the core runs on 119.88 Hz
     * with two added frames */
    {
        const struct ng_launch keep = *l;
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        for (int wide = 0; wide < 2; wide++) {
            grid_force = 1, grid_wide = wide;
            grid_start(t, stub, core, l, &r, 1, 1000000000ull / 60, 0, 2000000, 0);
            grid_force = 0, grid_wide = 0;
            const uint32_t check0 = t->s->flip_check, added0 = t->s->added_per_frame;
            sim_v = 1000000;
            scene_flip_mode = NG_FLIP_MODE_VSYNC;
            for (int i = 0; i < 60; i++)
                grid_step(&r, 28571428);
            scene_flip_mode = 4;
            const uint64_t min_us = t->s->flip_check_min / 1000u;
            EXPECT(check0 == 1 && added0 == 1 && t->s->run_flip_wide == wide &&
                   t->s->flip_check_runs >= (wide ? NG_FLIP_CHECK_RUNS : 20u) &&
                   min_us >= 13500 && min_us < 14600);
            EXPECT(wide ? t->s->flip_check == 2 && t->s->flip_check_short >= NG_FLIP_CHECK_RUNS &&
                              t->s->vblank_ticks == ng_vblank_119hz(t->s->tsc_hz) && t->s->added_per_frame == 2
                        : t->s->flip_check == 1 && t->s->flip_check_short == 0 && t->s->added_per_frame == 1);
            if (fails)
                printf("  flip check, flip_wide %d: check %u (was %u) runs %u short %u shortest %llu us added %u\n",
                       wide, t->s->flip_check, check0, t->s->flip_check_runs, t->s->flip_check_short,
                       (unsigned long long)min_us, t->s->added_per_frame);
            grid_stop(t, core);
        }
        *l = keep;
    }

    /* 6e. the console's case (a PS5 Pro with VRR on, 120 Hz granted, 40 to 120): the display runs at 119.88 Hz while
     * flips come, and the measure's two timed waits are 8.319 ms (a flip of the game's still waiting went up) and
     * 20.884 ms (the screen at its lowest rate while nothing flips), their mean 14.60 ms. By the VRR rule
     * (force_120hz=1, common/ng_launch.h ng_display_vrr) the core runs on 119.88 Hz: two added frames at flip rate 0,
     * no flip check, and the time grid runs on that frame (8.342 ms, a period of 25.0 ms with the game faster than
     * 40 FPS) from the measure on, with no fit (core/show.c grid_measure, grid_vrr), not the mean nor two display
     * frames. With force_120hz=0, the rule from before, the console's 2x start: the mean, one added frame, and the grid
     * fitted to two display frames (16.68 ms, a period of 33.4 ms, as its pace_grid= showed). Then a granted output
     * really at 60 Hz (both waits 16.68 ms): as before, the measure, the flip check, one added frame, the grid fitted.
     * Neither of the two is a screen with VRR for the grid (grid_vrr 0, no game's frame time followed) */
    {
        const struct ng_launch keep = *l;
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        for (int c = 0; c < 3; c++) {
            const uint64_t v = c < 2 ? 8341675 : 16683350;
            grid_force = c == 1 ? 0 : 1;
            grid_waits[0] = c < 2 ? 8319000 : 0, grid_waits[1] = c < 2 ? 20884000 : 0;
            grid_start(t, stub, core, l, &r, 1, v, 1, 15000000, 0);
            grid_force = 0, grid_waits[0] = grid_waits[1] = 0;
            grid_delay(&r, 15000000, 300, 0);
            const struct ng_shared *p = t->s;
            const uint64_t fit = c == 1 ? 2 * v : v; /* the grid's display frame expected */
            const int measure = c < 2 ? ng_display_waits_vrr(p->vblank_wait[0], p->vblank_wait[1], p->vblank_wait_rc, p->tsc_hz) &&
                                            p->vblank_measured > 14550000 && p->vblank_measured < 14700000
                                      : ng_display_120hz(p->vblank_measured, p->tsc_hz) == 0 && !ng_display_waits_vrr(
                                            p->vblank_wait[0], p->vblank_wait[1], p->vblank_wait_rc, p->tsc_hz);
            const int core_ok = c == 0 ? p->vblank_ticks == ng_vblank_119hz(p->tsc_hz) && p->vblank_forced == 1 &&
                                             p->flip_check == 0 && p->added_per_frame == 2
                                       : p->vblank_ticks == p->vblank_measured && p->vblank_forced == 0 &&
                                             p->flip_check == (c == 2 ? 1u : 0u) && p->added_per_frame == 1;
            const int grid_ok = (c == 0 ? p->grid_vrr == 1 && p->grid_fits == 0 && p->grid_fit_refused == 0 &&
                                              p->grid_vblank == ng_vblank_119hz(p->tsc_hz)
                                        : p->grid_vrr == 0 && p->grid_game == 0 && p->grid_fits >= 1) &&
                                p->grid_vblank + fit / 500 >= fit && p->grid_vblank <= fit + fit / 500 &&
                                p->grid_period + p->grid_vblank / 100 >= (p->added_per_frame + 1) * p->grid_vblank &&
                                p->grid_period <= (p->added_per_frame + 1) * p->grid_vblank + p->grid_vblank / 100;
            EXPECT(measure && core_ok && grid_ok && flip_rate == 0 && p->mode_live == 2 && p->copy == NG_COPY_SHOWING);
            if (fails || c < 2)
                printf("  VRR grant %s: waits %.3f and %.3f ms, measured %.3f, runs on %.3f ms, check %u, added %u, grid "
                       "frame %.3f ms (VRR %u), period %.3f ms, fits %u\n", c == 0 ? "(force_120hz=1)" : c == 1 ? "(force_120hz=0)" : "at 60 Hz",
                       p->vblank_wait[0] / 1e6, p->vblank_wait[1] / 1e6, p->vblank_measured / 1e6, p->vblank_ticks / 1e6,
                       p->flip_check, p->added_per_frame, p->grid_vblank / 1e6, p->grid_vrr, p->grid_period / 1e6, p->grid_fits);
            grid_stop(t, core);
        }
        *l = keep;
    }

    /* 6f. the console's VRR starts on a screen with VRR in time (sim_vrr: a flip goes up once its GPU work is done and
     * 8.342 ms after the flip before, on no raster), 40 to 120, 120 Hz granted, force_120hz=1. The measure's waits as the
     * console's: (a) 8.319 and 20.884 ms (the VRR rule's first shape, fix-start3), (b) 20.870 and 20.876 ms, both the
     * screen's lowest rate (its second shape: before, the flip check, 2x for the whole start). Both: 119.88 Hz, no flip
     * check, two added frames, and the grid on 119.88 Hz from the measure on with no fit and no fit refused (the
     * console: fits 0, not_used 84). The game at about 31.5 FPS (its own frame 30.0 to 33.0 ms, a GPU frame of 15 ms):
     * the grid's period follows its slower frames (about 32.3 ms, not 25.0), and its own flips reach the screen at
     * steadier times than with the hold on the flip queue alone (pace_grid 0, the grid the console had: none): 31.7 to
     * 33.0 ms apart, where they were 30.0 to 33.0. Then the game with
     * time to spare (15 ms): the mode's period, 25.0 ms, every frame waiting for its place, as on a fixed 120 Hz; then
     * the game with a rare long frame: the period stays at its usual frames */
    {
        const struct ng_launch keep = *l;
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        static const uint64_t shape[2][2] = { { 8319000, 20884000 }, { 20870000, 20876000 } };
        static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
        for (int c = 0; c < 2; c++) {
            double spread[2] = { 0, 0 }, mean[2] = { 0, 0 };
            for (int grid = 0; grid < 2; grid++) {
                grid_force = 1, grid_vrr_ns = 8341675;
                grid_waits[0] = shape[c][0], grid_waits[1] = shape[c][1];
                grid_start(t, stub, core, l, &r, 1, 8341675, grid, 15000000, 0);
                grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0;
                const struct ng_shared *p = t->s;
                EXPECT(p->vblank_ticks == ng_vblank_119hz(p->tsc_hz) && p->vblank_forced == 1 && p->flip_check == 0 &&
                       p->grid_vrr == 1 && p->added_per_frame == 2);
                for (int i = 0; i < 300; i++)
                    grid_step(&r, work[i % 8]);
                const unsigned n0 = sim_real_n;
                for (int i = 0; i < 200; i++)
                    grid_step(&r, work[i % 8]);
                /* the time between two of the game's own flips on the screen: the frame of the game as shown */
                double sum = 0, lo = 1e9, hi = 0;
                for (unsigned k = sim_real_n - 160; k < sim_real_n; k++) {
                    const double d = (double)(sim_real_at[k % 256] - sim_real_at[(k - 1) % 256]) / 1e6;
                    sum += d, lo = d < lo ? d : lo, hi = d > hi ? d : hi;
                }
                mean[grid] = sum / 160, spread[grid] = hi - lo;
                if (fails)
                    printf("  grid VRR: shown %u vblank %llu fits %u refused %u added %u\n", sim_real_n - n0,
                           (unsigned long long)p->grid_vblank, p->grid_fits, p->grid_fit_refused, p->added_per_frame);
                EXPECT(sim_real_n - n0 >= 198 && sim_real_n - n0 <= 200 && p->grid_vblank == ng_vblank_119hz(p->tsc_hz) &&
                       p->grid_fits == 0 && p->grid_fit_refused == 0 && p->added_per_frame == 2);
                if (grid) /* near the game's longest usual frame (33.0 ms), most frames waiting for their place */
                    EXPECT(p->grid_game > 32000000 && p->grid_game < 33100000 && p->grid_period == p->grid_game &&
                           p->grid_waits > 300);
                printf("  grid on a screen with VRR %s, the game at 30.0 to 33.0 ms, pace_grid %d: its frames shown %.2f ms "
                       "apart (%.2f to %.2f), period %.3f ms, game %.3f ms, waits %u late %u new grids %u\n",
                       c ? "(both waits idle)" : "(one wait 120 Hz)", grid, mean[grid], lo, hi, p->grid_period / 1e6,
                       p->grid_game / 1e6, p->grid_waits, p->grid_late, p->grid_anchors);
                if (grid) { /* the game with time to spare: the mode's period, every frame on its place */
                    for (int i = 0; i < 100; i++)
                        grid_step(&r, 15000000);
                    const uint32_t waits0 = p->grid_waits;
                    for (int i = 0; i < 100; i++)
                        grid_step(&r, 15000000);
                    const uint64_t base = 3 * ng_vblank_119hz(p->tsc_hz);
                    EXPECT(p->grid_period == base && p->grid_game < base && p->grid_waits - waits0 == 100);
                    if (fails)
                        printf("  grid VRR, time to spare: period %.3f game %.3f waits %u\n", p->grid_period / 1e6,
                               p->grid_game / 1e6, p->grid_waits - waits0);
                    /* the game at 32 ms with one frame of 45 ms in 20 (a stall while it streams): the period follows
                     * its usual frames, 32.0 to 33.2 ms, not the hitches (an eighth of each held it at 35.8 ms) */
                    for (int i = 0; i < 600; i++)
                        grid_step(&r, i % 20 == 7 ? 45000000 : 32000000);
                    EXPECT(p->grid_game > 32000000 && p->grid_game < 33200000 && p->grid_period == p->grid_game);
                    if (fails)
                        printf("  grid VRR, hitches: period %.3f game %.3f\n", p->grid_period / 1e6, p->grid_game / 1e6);
                }
                grid_stop(t, core);
            }
            EXPECT(mean[1] > 31.5 && mean[1] < 33.1 && spread[0] > 2.9 && spread[1] < spread[0] / 2);
        }
        *l = keep;
    }

    /* 6b. Even flips on a screen with VRR (core/pace.c, common/ng_pace.h). The rules first; then the game at 30 FPS in
     * 40 to 120 on the screen of 6 (seen at the display measure). vrr_pace 0, as it was: the frame's three flips go up
     * 8.34 ms apart and the last stays until the next frame, 16.6 ms. vrr_pace 1: every flip about 11.1 ms after the
     * one before, two of NG's then the game's own, none left out, none refused. Then the game as fast as the mode: its
     * flips go as before (none through the pacer), 8.34 ms apart; slow again: even again. At the stop the stub joins
     * the pacer's thread before the core's memory goes */
    {
        const uint64_t slot = 8341675;
        EXPECT(ng_pace_gap(33300000, 3, slot) == 11100000 && ng_pace_gap(25025025, 3, slot) == 0 &&
               ng_pace_gap(27600000, 3, slot) == 9200000 && ng_pace_gap(27400000, 3, slot) == 0 &&
               ng_pace_gap(33366700, 2, slot * 2) == 0 && ng_pace_gap(40000000, 2, slot * 2) == 20000000 &&
               ng_pace_gap(33300000, 0, slot) == 0);
        EXPECT(ng_pace_held(0, 25000000) == 25000000 && ng_pace_held(33000000, 25000000) == 33000000 &&
               ng_pace_held(90000000, 25000000) == 75000000 && ng_pace_held(20000000, 25000000) == 25000000);
        EXPECT(ng_pace_interval(0, 33000000, 25000000) == 33000000 && ng_pace_interval(33000000, 41000000, 25000000) == 34000000 &&
               ng_pace_interval(33000000, 25000000, 25000000) == 32000000 &&
               ng_pace_interval(33000000, 12000000, 25000000) == 33000000 && /* half a frame of the mode: no frame time */
               ng_pace_interval(33000000, 76000000, 25000000) == 33000000);  /* a stall */

        { /* where the loader reads the core's report: only inside the core's memory, whole */
            const uint64_t region = 0x20c0e0000ull, bytes = 0x100000;
            struct ng_pace at = { NG_PACE_MAGIC, 1, 2, 3, region + 0x1000 };
            EXPECT(ng_pace_report_at(&at, region, bytes) == region + 0x1000);
            at.report = region + bytes - sizeof(struct ng_pace_report);
            EXPECT(ng_pace_report_at(&at, region, bytes) == at.report);
            at.report += 8; /* its end past the core's */
            EXPECT(ng_pace_report_at(&at, region, bytes) == 0);
            at.report = region - 8;
            EXPECT(ng_pace_report_at(&at, region, bytes) == 0);
            at.report = region + 0x1004; /* no place of a struct */
            EXPECT(ng_pace_report_at(&at, region, bytes) == 0);
            at.report = 0; /* the core has not looked yet */
            EXPECT(ng_pace_report_at(&at, region, bytes) == 0);
            at.report = region + 0x1000;
            EXPECT(ng_pace_report_at(&at, 0, bytes) == 0 && ng_pace_report_at(&at, region, 8) == 0);
            at.magic = 0; /* another block's bytes */
            EXPECT(ng_pace_report_at(&at, region, bytes) == 0);
        }
        const struct ng_launch keep = *l;
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        for (int pace = 0; pace < 2; pace++) {
            grid_force = 1, grid_vrr_ns = slot, grid_pace = pace;
            grid_waits[0] = 8319000, grid_waits[1] = 20884000;
            grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
            grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            const struct ng_pace *b = (const struct ng_pace *)((const uint8_t *)p + NG_PACE_OFFSET);
            EXPECT(p->grid_vrr == 1 && p->added_per_frame == 2);
            for (int i = 0; i < 300; i++)
                grid_step(&r, 33300000);
            double lo, hi;
            const int order = pace_shown(240, &lo, &hi);
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  a screen with VRR, the game at 30 FPS in 40 to 120, vrr_pace %d: its flips %.2f to %.2f ms apart%s\n", pace,
                   lo, hi, pace ? "" : " (as it was)");
            if (!pace) {
                EXPECT(lo > 8.2 && lo < 8.5 && hi > 15.5 && order == 0 && pace_made == 0 && b->magic == 0 && b->report == 0);
            } else {
                /* the core's report is in the core's memory, where the loader looks for it */
                EXPECT(b->report && ng_pace_report_at(b, p->region, p->region_bytes) == b->report);
                if (fails || lo < 10.6 || hi > 11.6)
                    printf("  pacer: state %u vrr %u frames %u even %u at once %u not made %u refused %u gap %u us of %u us late %u us "
                           "steps %d calls %llu\n", k->state, k->vrr, k->frames, k->even, k->burst, k->dropped, k->refused,
                           k->gap_us, k->frame_us, k->late_max_us, pace_steps, (unsigned long long)pace_calls);
                EXPECT(lo > 10.6 && hi < 11.6 && order == 0);
                EXPECT(k->state == NG_PACE_RUNNING && k->vrr == NG_VRR_START && pace_made == 1 && k->thread == 0x7ead &&
                       k->even >= 480 && k->refused == 0 && k->dropped <= 2 && k->late_max_us < 300 &&
                       k->gap_us > 10900 && k->gap_us < 11300 && k->frame_us > 32700 && k->frame_us < 33900);
                EXPECT(p->first_twice == 0);
                /* the game as fast as the mode (15 ms of work, the grid's 25.0 ms): no frame through the pacer */
                for (int i = 0; i < 100; i++)
                    grid_step(&r, 15000000);
                const uint32_t frames0 = k->frames, even0 = k->even;
                for (int i = 0; i < 100; i++)
                    grid_step(&r, 15000000);
                const int order2 = pace_shown(240, &lo, &hi);
                printf("  ... the game as fast as the mode: %.2f to %.2f ms apart, %u frames through the pacer\n", lo, hi,
                       k->frames - frames0);
                EXPECT(k->frames == frames0 && k->even == even0 && lo > 8.2 && hi < 8.5 && order2 == 0 && k->refused == 0);
                /* slow again, with a frame time that moves (30.0 to 33.0 ms): even within the frame, the game's own
                 * frames as far apart as the game makes them */
                static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
                for (int i = 0; i < 300; i++)
                    grid_step(&r, work[i % 8]);
                const int order3 = pace_shown(240, &lo, &hi);
                printf("  ... at 30.0 to 33.0 ms: %.2f to %.2f ms apart, not made %u\n", lo, hi, k->dropped);
                EXPECT(lo > 9.3 && hi < 12.6 && order3 == 0 && k->frames > frames0 + 250 && k->dropped <= 4 && k->refused == 0);
                /* a stall of the game (one frame of 90 ms), then a game suddenly fast: nothing out of order, the
                 * pacer is not left behind */
                grid_step(&r, 90000000);
                for (int i = 0; i < 60; i++)
                    grid_step(&r, i < 30 ? 15000000 : 33300000);
                EXPECT(pace_shown(120, &lo, &hi) == 0 && k->refused == 0 && k->state == NG_PACE_RUNNING);
                for (int i = 0; i < 200; i++)
                    grid_step(&r, 33300000);
                EXPECT(pace_shown(240, &lo, &hi) == 0 && lo > 10.6 && hi < 11.6);
                /* the order check found nothing in all of it, and the display showed no older frame after a newer */
                EXPECT(k->behind == 0 && k->state == NG_PACE_RUNNING && sim_older == 0);
                /* Two things the order check must not take for a wrong order. A frame that comes fast after a slow
                 * one (44.0 and 22.6 ms in turn): the flip status then shows the last flip this thread made for the
                 * frame before, up in the last 2 ms, with the new frame's own flip waiting behind it for the screen's
                 * top rate; that flip was made less than a slot and 2 ms ago, so nothing is judged. And the GPU more
                 * than a frame behind (36 ms): the flip that waits then is the next frame's, which the GPU has yet to
                 * reach, and no flip of this thread's */
                for (int i = 0; i < 200; i++)
                    grid_step(&r, i % 2 ? 22600000 : 44000000);
                const uint32_t behind_alt = k->behind, older_alt = sim_older;
                for (int i = 0; i < 100; i++)
                    grid_step(&r, 33300000);
                sim_g = 36000000;
                for (int i = 0; i < 200; i++)
                    grid_step(&r, 33300000);
                const uint32_t behind_far = k->behind - behind_alt, older_far = sim_older - older_alt;
                const int order_far = pace_shown(240, &lo, &hi);
                sim_g = 15000000;
                printf("  ... 44.0 and 22.6 ms in turn: behind %u, older after newer %u; the GPU 36 ms behind: %.2f to %.2f ms "
                       "apart, behind %u, older after newer %u\n", behind_alt, older_alt, lo, hi, behind_far, older_far);
                EXPECT(behind_alt == 0 && older_alt == 0 && behind_far == 0 && older_far == 0 && order_far == 0 &&
                       k->state == NG_PACE_RUNNING && lo > 10.6 && hi < 11.6);
                for (int i = 0; i < 200; i++) /* settled again for what follows */
                    grid_step(&r, 33300000);
                EXPECT(pace_shown(240, &lo, &hi) == 0 && lo > 10.6 && hi < 11.6 && k->behind == 0 && sim_older == 0);
                /* vrr_pace 0 while it runs (the settings page): the flips as before at once, the frames in hand let
                 * go (the flip that is not told to the pacer resets it), nothing out of order; 1 again: even again */
                const uint32_t frames1 = k->frames, dropped1 = k->dropped;
                t->s->cfg.vrr_pace = 0;
                for (int i = 0; i < 3; i++)
                    grid_step(&r, 33300000);
                const uint32_t frames_off = k->frames;
                for (int i = 0; i < 200; i++)
                    grid_step(&r, 33300000);
                const int order4 = pace_shown(240, &lo, &hi);
                printf("  ... vrr_pace 0 while it runs: %.2f to %.2f ms apart, %u frames to the pacer after the change, %u "
                       "flips of the frames in hand not made\n", lo, hi, k->frames - frames1, k->dropped - dropped1);
                EXPECT(frames_off <= frames1 + 1 && k->frames == frames_off && k->dropped - dropped1 >= 1 &&
                       k->dropped - dropped1 <= 4 && order4 == 0 &&
                       sim_older == 0 && lo > 8.2 && lo < 8.5 && hi > 15.5 && k->state == NG_PACE_RUNNING &&
                       k->refused == 0 && p->grid_vrr == 1);
                t->s->cfg.vrr_pace = 1;
                for (int i = 0; i < 200; i++)
                    grid_step(&r, 33300000);
                const int order5 = pace_shown(240, &lo, &hi);
                printf("  ... vrr_pace 1 again: %.2f to %.2f ms apart, %u frames to the pacer, %d out of order\n", lo, hi,
                       k->frames - frames_off, order5);
                if (order5 || hi > 11.6)
                    printf("  pacer: state %u behind %u older %u even %u not made %u gap %u us of %u us\n", k->state, k->behind,
                           sim_older, k->even, k->dropped, k->gap_us, k->frame_us);
                EXPECT(order5 == 0 && lo > 10.6 && hi < 11.6 && k->frames > frames_off + 150 && k->behind == 0 &&
                       sim_older == 0);
            }
            const int steps = pace_steps;
            grid_stop(t, core);
            /* joined once, no step of the pacer's at or after the stop, and the block forgot the core's memory */
            EXPECT(pace_joined == pace && pace_steps == steps && b->report == 0);
        }

        /* The display measure taken again (core/tests.c display_measures, common/ng_launch.h ng_display_again). A
         * base PS5's start (2026-12-19) measured 20.375 and 20.863 ms on its screen with VRR: neither shape of the
         * rule, so no pacer for that whole game. The next measure finds the screen idle (no new flip comes while the
         * core measures), the rule takes it, and the start runs as one the first measure saw: 119.88 Hz, the pacer,
         * even flips. The same where both waits of the first measure were 120 Hz frames (flips of the game's still
         * waited: a PS5 Pro, 3 starts of 4). Where every measure gives such waits the start is as before this (three
         * measures, the flips decide); vrr_pace 0 measures again all the same (the rule is the frame the core runs on
         * too); an output at a fixed 120 Hz measures three times and is none; force_120hz 0 and 2 and a start the
         * system gave no 120 Hz measure once */
        {
            static const struct { uint64_t w0, w1; unsigned n; int vrr, force, pace, granted; uint32_t measures, seen; } starts[] = {
                { 20375000, 20863000, 1, 1, 1, 1, 1, 2, 1 }, /* the tester's start: the second measure takes it */
                { 8341000, 8342000, 1, 1, 1, 1, 1, 2, 1 },   /* the PS5 Pro's: the same */
                { 20375000, 20863000, 2, 1, 1, 1, 1, 3, 1 }, /* twice such waits: the third measure */
                { 20375000, 20863000, 0, 1, 1, 1, 1, 3, 0 }, /* each measure such waits: not seen at the start */
                { 20375000, 20863000, 1, 1, 1, 0, 1, 2, 1 }, /* vrr_pace 0: measured again, the grid's screen with VRR */
                { 8341000, 8342000, 1, 0, 1, 1, 1, 3, 0 },   /* an output at a fixed 120 Hz: three measures, none */
                { 20375000, 20863000, 1, 1, 0, 1, 1, 1, 0 }, /* force_120hz 0: the rule is not asked, one measure */
                { 20375000, 20863000, 1, 1, 2, 1, 1, 1, 0 }, /* force_120hz 2: the same */
                { 8341000, 8342000, 1, 1, 1, 1, 0, 1, 0 },   /* no 120 Hz from the system: the same */
            };
            for (unsigned c = 0; c < sizeof starts / sizeof starts[0]; c++) {
                const struct ng_launch granted = *l;
                if (!starts[c].granted)
                    l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 0, l->hz_rc = -1;
                grid_force = starts[c].force, grid_vrr_ns = starts[c].vrr ? slot : 0, grid_pace = starts[c].pace;
                grid_waits[0] = starts[c].w0, grid_waits[1] = starts[c].w1, grid_waits_n = starts[c].n;
                grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
                grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_waits_n = 0, grid_pace = 0;
                const struct ng_shared *p = t->s;
                const uint32_t measures = p->vblank_measures, seen = p->grid_vrr, forced = p->vblank_forced;
                const int by_rule = ng_display_vrr(p->vblank_wait[0], p->vblank_wait[1], p->vblank_wait_rc, p->tsc_hz, l, 1,
                                                   starts[c].force);
                *l = granted;
                const double w0 = (double)p->vblank_wait[0] / 1e6, w1 = (double)p->vblank_wait[1] / 1e6;
                EXPECT(measures == starts[c].measures && seen == starts[c].seen && (seen == 1) == (by_rule == 1));
                if (starts[c].seen) /* as a start the first measure saw: 119.88 Hz in the measure's place, two added */
                    EXPECT(forced == 1 && p->vblank_ticks == ng_vblank_119hz(p->tsc_hz) && p->flip_check == 0 &&
                           p->added_per_frame == 2 && w0 > 20.6 && w0 < 21.2 && w1 > 20.6 && w1 < 21.2);
                if (starts[c].seen && starts[c].pace) {
                    const struct ng_pace_report *const k = pace_rep(p);
                    for (int i = 0; i < 300; i++)
                        grid_step(&r, 33300000);
                    double lo, hi;
                    const int order = pace_shown(240, &lo, &hi);
                    EXPECT(k->vrr == NG_VRR_START && k->state == NG_PACE_RUNNING && order == 0 && lo > 10.6 && hi < 11.6 &&
                           k->refused == 0 && k->behind == 0 && sim_older == 0);
                    if (fails)
                        printf("  measured again: pacer state %u vrr %u, flips %.2f to %.2f ms apart, %d out of order\n",
                               k->state, k->vrr, lo, hi, order);
                }
                printf("  a start whose first measure gave %.3f and %.3f ms (%s, force_120hz %d, vrr_pace %d%s; such waits at "
                       "%s): %u measures, the last %.3f and %.3f ms, %s\n", (double)starts[c].w0 / 1e6,
                       (double)starts[c].w1 / 1e6, starts[c].vrr ? "a screen with VRR" : "an output at a fixed 120 Hz",
                       starts[c].force, starts[c].pace, starts[c].granted ? "" : ", no 120 Hz from the system",
                       starts[c].n == 0 ? "each measure" : starts[c].n == 1 ? "the first only" : "the first two", measures, w0,
                       w1, seen ? "a screen with VRR by the rule" : "not one by the rule");
                grid_stop(t, core);
            }
        }

        /* From here to the end of the look's tests the game flips "at the next vblank", as it does on the consoles
         * (status.txt "the game's flip mode 1"): the look counts only frames of that mode */
        scene_flip_mode = NG_FLIP_MODE_VSYNC;
        /* The same screen, not seen at the display measure (both of its waits 120 Hz frames: 3 starts of 4 on a PS5
         * Pro): vrr_pace 0 never sees it; vrr_pace 1 sees it by the times of its flips, within some seconds of play
         * below the mode's rate, and its flips are even from then on; vrr_pace 2 takes it as one from the start. An
         * output at a fixed 120 Hz is never taken for one, vrr_pace 1 */
        for (int pace = 0; pace < 3; pace++) {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            grid_force = 1, grid_vrr_ns = slot, grid_pace = pace;
            grid_waits[0] = 8341000, grid_waits[1] = 8342000;
            grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
            grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            const struct ng_pace *b = (const struct ng_pace *)((const uint8_t *)p + NG_PACE_OFFSET);
            EXPECT(p->grid_vrr == (pace == 2) && p->added_per_frame == 2 && p->vblank_forced == 0);
            int seen_at = -1;
            for (int i = 0; i < 400; i++) {
                grid_step(&r, work[i % 8]);
                if (seen_at < 0 && p->grid_vrr)
                    seen_at = i;
            }
            for (int i = 0; i < 300; i++)
                grid_step(&r, 33300000);
            double lo, hi;
            const int order = pace_shown(240, &lo, &hi);
            const struct ng_pace_report *const k = pace_rep(p);
            EXPECT(pace ? b->report != 0 : b->magic == 0);
            printf("  a screen with VRR not seen at the start, vrr_pace %d: %s (frame %d), its flips %.2f to %.2f ms apart\n",
                   pace, pace ? p->grid_vrr ? "seen" : "NOT seen" : "not looked for", seen_at, lo, hi);
            if (fails)
                printf("  fits %u refused %u state %u vrr %u even %u not made %u\n", p->grid_fits, p->grid_fit_refused,
                       pace ? k->state : 0, pace ? k->vrr : 0, pace ? k->even : 0, pace ? k->dropped : 0);
            if (!pace)
                EXPECT(p->grid_vrr == 0 && seen_at < 0 && lo > 8.2 && lo < 8.5 && hi > 15.5 && order == 0);
            else
                EXPECT(p->grid_vrr == 1 && k->vrr == (pace == 2 ? NG_VRR_SET : NG_VRR_LIVE) && k->state == NG_PACE_RUNNING &&
                       (pace == 2 ? seen_at == 0 : seen_at > 100 && seen_at < 300) && lo > 10.6 && hi < 11.6 && order == 0 &&
                       k->refused == 0 && k->behind == 0 && sim_older == 0);
            grid_stop(t, core);
        }
        /* The same screen over how far the GPU is behind the game's flip call, with the game at 30.0 to 33.0 ms a
         * frame and at 35.0 to 38.0 ms, and with first_twice 0 and 1 (1 is the consoles' default: a game with a
         * display frame to spare flips its first added frame twice until the screen is seen, four flips a frame).
         * The look takes a flip that followed another of its command buffer (core/show.c vrr_look): the next frame's
         * read finds one on screen while the GPU is not too far behind, and the screen is seen within 7 s. Farther
         * behind, each read finds the frame's first flip (or its copy, which has the same buffer), which tells
         * nothing on any screen: it is not looked at, the screen is not seen, and the flips go as up to 1.0.0-beta7
         * (vrr_pace 2 says it then). Printed for each case; the ends are held */
        {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            static const uint64_t lag[] = { 3000000, 9000000, 15000000, 21000000, 27000000 };
            for (int twice = 0; twice < 2; twice++)
                for (int slow = 0; slow < 2; slow++)
                    for (unsigned a = 0; a < 5; a++) {
                        grid_force = 1, grid_vrr_ns = slot, grid_pace = 1;
                        grid_waits[0] = 8341000, grid_waits[1] = 8342000;
                        grid_start(t, stub, core, l, &r, 1, slot, 1, lag[a], 0);
                        grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
                        t->s->cfg.first_twice = twice;
                        const struct ng_shared *p = t->s;
                        int seen_at = -1;
                        for (int i = 0; i < 600; i++) {
                            grid_step(&r, work[i % 8] + (slow ? 5000000 : 0));
                            if (seen_at < 0 && p->grid_vrr)
                                seen_at = i;
                        }
                        const struct ng_pace_report *const k = pace_rep(p);
                        printf("  ... first_twice %d, frames from %d ms, the GPU %2u ms behind: %s (frame %d); %u pairs of "
                               "flips looked at, %u of them off the display's frames, %u flips not looked at, %u copies\n",
                               twice, slow ? 35 : 30, (unsigned)(lag[a] / 1000000), p->grid_vrr ? "seen" : "not seen", seen_at,
                               k->looked, k->looked_off, k->looked_first, p->first_twice);
                        if (lag[a] <= 15000000) /* every case, first_twice's copies too (191 of them until it is seen) */
                            EXPECT(p->grid_vrr == 1 && k->vrr == NG_VRR_LIVE && seen_at > 100 && seen_at < 300 &&
                                   k->looked_off * 2 > k->looked && sim_older == 0 &&
                                   (p->first_twice > 100) == (twice && slow));
                        /* nothing but first flips, or their copies: nothing looked at, nothing seen, nothing changed */
                        if ((lag[a] >= 27000000 && !slow) || (lag[a] >= 21000000 && slow && twice))
                            EXPECT(p->grid_vrr == 0 && k->looked < 10 && k->looked_first > 400 && k->state == NG_PACE_NONE);
                        t->s->cfg.first_twice = 0;
                        grid_stop(t, core);
                    }
        }
        /* An output at a fixed 120 Hz, as the display's queue is drawn everywhere else here (idle 0) and as a console's
         * is when it runs empty (idle 1, sim_idle_now: a flip that finds it empty goes up at once, between two
         * vblanks). The game slower than the mode with frames added; then Frame Generation Off for 50 s with the game
         * slower than the rate that holds it, where every time read is of such a flip and lies on no line (the rule
         * of 1.0.0-beta7-test3 took that for a screen with VRR, for the game's life); then frames added again; then
         * the game at 25 FPS with the GPU 36 ms behind, where every read with frames added finds a frame's first flip
         * (that rule, and the first review's, took this one too). Never a screen with VRR, no thread, no pair of the
         * flips looked at off the display's frames, and the fits go on after the stretch */
        for (int idle = 0; idle < 2; idle++) {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            grid_force = 1, grid_pace = 1;
            sim_idle_now = idle;
            grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
            grid_force = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            const struct ng_pace *b = (const struct ng_pace *)((const uint8_t *)p + NG_PACE_OFFSET);
            for (int i = 0; i < 1200; i++)
                grid_step(&r, i < 600 ? work[i % 8] : i % 20 == 7 ? 45000000 : 26000000 + (uint64_t)(i % 7) * 1000000);
            const struct ng_pace_report *const k = pace_rep(p);
            (void)b;
            const uint32_t fits_on = p->grid_fits, vrr_on = p->grid_vrr;
            t->s->cfg.enabled = 0;
            for (int i = 0; i < 200 && p->copy != NG_COPY_PAUSED; i++)
                grid_step(&r, 33300000);
            EXPECT(p->copy == NG_COPY_PAUSED);
            const uint32_t refused_off0 = p->grid_fit_refused;
            for (int i = 0; i < 1500; i++) /* 33.3 to 37.8 ms: the flips' times drift over the display frame */
                grid_step(&r, 33300000 + (uint64_t)(i % 10) * 500000);
            const uint32_t vrr_off = p->grid_vrr, refused_off = p->grid_fit_refused - refused_off0;
            t->s->cfg.enabled = 1;
            for (int i = 0; i < 200 && p->copy != NG_COPY_SHOWING; i++)
                grid_step(&r, 33300000);
            const uint32_t fits_back0 = p->grid_fits;
            for (int i = 0; i < 600; i++)
                grid_step(&r, work[i % 8]);
            /* the game at 25 FPS with the GPU 36 ms behind its flip call: each frame's first flip comes into an empty
             * queue 4 ms before the next frame's call, which reads the flip status */
            const uint32_t refused_gpu0 = p->grid_fit_refused, fits_gpu0 = p->grid_fits;
            sim_g = 36000000;
            for (int i = 0; i < 1500; i++)
                grid_step(&r, 40000000 + (uint64_t)(i % 5) * 300000);
            sim_g = 15000000;
            const uint32_t vrr_gpu = p->grid_vrr, refused_gpu = p->grid_fit_refused - refused_gpu0, fits_gpu = p->grid_fits - fits_gpu0;
            printf("  ... the game at 25 FPS, the GPU 36 ms behind: %u fits, %u sets on no line, a screen with VRR %s; in "
                   "all %u pairs of flips looked at, %u off the display's frames, %u first flips not looked at\n",
                   fits_gpu, refused_gpu, vrr_gpu ? "SEEN" : "not seen", k->looked, k->looked_off, k->looked_first);
            EXPECT(vrr_gpu == 0 && k->looked > 500 && k->looked_off == 0 && k->looked_sets == 0);
            if (idle) /* the stretch did show what must not pass: sets on no line, and first flips on screen at the reads */
                EXPECT(refused_gpu >= 4 && k->looked_first > 300);
            printf("  a fixed 120 Hz, the display's queue %s: %u fits with frames added; Frame Generation Off for 50 s: %u "
                   "sets of flip times on no line, a screen with VRR %s; %u fits after it\n",
                   idle ? "as a console's when it runs empty" : "as drawn before", fits_on, refused_off,
                   vrr_off || p->grid_vrr ? "SEEN" : "not seen", p->grid_fits - fits_back0);
            if (fails)
                printf("  fixed 120 Hz: vrr %u fits %u refused %u state %u\n", p->grid_vrr, p->grid_fits, p->grid_fit_refused, k->state);
            EXPECT(vrr_on == 0 && vrr_off == 0 && p->grid_vrr == 0 && k->vrr == NG_VRR_NO && k->state == NG_PACE_NONE &&
                   pace_made == 0 && fits_on > 0 && p->grid_fits > fits_back0);
            if (idle) /* the stretch did show what must not pass for a screen with VRR: sets on no line, four and more */
                EXPECT(refused_off >= 4);
            grid_stop(t, core);
            sim_idle_now = 0;
            EXPECT(pace_joined == 0);
        }

        /* An output at a fixed 120 Hz over the GPU's lag (3 to 39 ms) and the game's frame time (27 to 43 ms), both
         * ways of the display's queue, without and with first_twice and pair_drop (the copy of a frame's first flip,
         * and a frame shown without its added frames): 84 games of 10 s. In none of them is one pair of the flips
         * looked at off the display's frames, so nothing ever counts towards a screen with VRR there; and pairs were
         * looked at (the look is not idle on such a screen) */
        for (int idle = 0; idle < 2; idle++) {
            static const uint64_t lag[] = { 3000000, 9000000, 15000000, 21000000, 27000000, 33000000, 39000000 };
            static const uint64_t base[] = { 27000000, 33300000, 41000000 };
            uint32_t looked = 0, off = 0, first = 0, seen = 0, copies = 0, drops = 0;
            for (unsigned a = 0; a < 7; a++)
                for (unsigned f = 0; f < 6; f++) {
                    grid_force = 1, grid_pace = 1;
                    sim_idle_now = idle;
                    grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, lag[a], 0);
                    grid_force = 0, grid_pace = 0;
                    t->s->cfg.first_twice = f >= 3, t->s->cfg.pair_drop = f >= 3;
                    const struct ng_shared *p = t->s;
                    for (int i = 0; i < 300; i++)
                        grid_step(&r, base[f % 3] + (uint64_t)(i % 7) * 400000);
                    const struct ng_pace_report *const k = pace_rep(p);
                    if (p->grid_vrr || k->looked_off)
                        printf("  fixed 120 Hz, idle %d, the GPU %u ms behind, frames from %u ms: vrr %u, %u of %u pairs off\n",
                               idle, (unsigned)(lag[a] / 1000000), (unsigned)(base[f % 3] / 1000000), p->grid_vrr, k->looked_off,
                               k->looked);
                    EXPECT(p->grid_vrr == 0 && k->looked_off == 0 && k->looked_sets == 0 && k->vrr == NG_VRR_NO &&
                           k->state == NG_PACE_NONE);
                    looked += k->looked, off += k->looked_off, first += k->looked_first, seen += p->grid_vrr;
                    copies += p->first_twice, drops += p->pair_drops;
                    t->s->cfg.first_twice = 0, t->s->cfg.pair_drop = 0;
                    grid_stop(t, core);
                    sim_idle_now = 0;
                }
            printf("  a fixed 120 Hz, the GPU 3 to 39 ms behind, the game at 27 to 43 ms a frame, the display's queue %s: %u "
                   "pairs of flips looked at, %u off the display's frames, %u flips not looked at, %u copies of a first "
                   "flip, %u frames without their added frames, a screen with VRR %s\n",
                   idle ? "as a console's when it runs empty" : "as drawn before", looked, off, first, copies, drops,
                   seen ? "SEEN" : "never seen");
            EXPECT(looked > 4000 && off == 0 && seen == 0 && copies > 100);
            EXPECT(pace_joined == 0);
        }

        /* pair_drop on such an output, the console's queue: the GPU 90 ms behind for 6 frames of every 60, so flips
         * pile up, the hold runs out and frames go up without their added frames. Such a frame's one flip is alone
         * in its command buffer: a first flip. It is not a full frame, so neither it nor a flip of the VRR_BACK
         * frames after it is looked at; no pair is off the display's frames */
        {
            grid_force = 1, grid_pace = 1;
            sim_idle_now = 1;
            grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
            grid_force = 0, grid_pace = 0;
            t->s->cfg.pair_drop = 1;
            const struct ng_shared *p = t->s;
            for (int i = 0; i < 900; i++) {
                sim_g = i % 60 < 6 ? 90000000 : 15000000;
                grid_step(&r, 30000000 + (uint64_t)(i % 7) * 400000);
            }
            sim_g = 15000000;
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  a fixed 120 Hz, pair_drop 1, the GPU 90 ms behind for 6 frames of every 60: %u frames without their "
                   "added frames, %u pairs of flips looked at, %u off the display's frames, a screen with VRR %s\n",
                   p->pair_drops, k->looked, k->looked_off, p->grid_vrr ? "SEEN" : "not seen");
            EXPECT(p->pair_drops >= 4 && p->grid_vrr == 0 && k->looked > 300 && k->looked_off == 0 && k->looked_sets == 0);
            t->s->cfg.pair_drop = 0;
            grid_stop(t, core);
            sim_idle_now = 0;
        }
        /* What the look counts is of one screen and one stretch of play (the second review of 2026-12-19). A screen
         * with VRR for 170 frames: three sets that count and 12 pairs or more of the fourth, not yet seen. Then
         *  a. vrr_pace 0 for 40 frames, during which VRR is turned off at the screen; vrr_pace 1 again on what is an
         *     output at a fixed rate now: nothing of what was counted is left, never seen (before, the fourth set was
         *     filled with pairs of the new screen and counted);
         *  b. Frame Generation Off for more than VRR_STALE_S, VRR turned off at the screen in that time, On again:
         *     the count starts anew, never seen */
        for (int how = 0; how < 2; how++) {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            grid_start_vrr(t, stub, core, l, &r, 1, slot, 0);
            const struct ng_shared *p = t->s;
            for (int i = 0; i < 170; i++)
                grid_step(&r, work[i % 8]);
            const uint32_t looked0 = pace_rep(p)->looked, off0 = pace_rep(p)->looked_off, sets0 = pace_rep(p)->looked_sets;
            uint32_t looked1, sets1;
            if (!how) {
                t->s->cfg.vrr_pace = 0;
                for (int i = 0; i < 20; i++)
                    grid_step(&r, work[i % 8]);
                looked1 = pace_rep(p)->looked, sets1 = pace_rep(p)->looked_sets;
                grid_fixed_now();
                for (int i = 0; i < 20; i++)
                    grid_step(&r, work[i % 8]);
                t->s->cfg.vrr_pace = 1;
            } else {
                grid_fg_off(t, &r, 33300000, 50);
                grid_fixed_now();
                for (int i = 0; i < 50; i++)
                    grid_step_queued(&r, 33300000);
                looked1 = pace_rep(p)->looked, sets1 = pace_rep(p)->looked_sets;
                t->s->cfg.enabled = 1;
                for (int i = 0; i < 200 && p->copy != NG_COPY_SHOWING; i++)
                    grid_step(&r, 33300000);
                EXPECT(p->copy == NG_COPY_SHOWING);
            }
            for (int i = 0; i < 400; i++)
                grid_step(&r, work[i % 8]);
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  a screen with VRR for 170 frames (%u pairs, %u off, %u sets), then %s with VRR turned off at the "
                   "screen meanwhile (%u sets in the count at its end); after it %u pairs more, %u of them off, %u sets, "
                   "a screen with VRR %s\n", looked0, off0, sets0,
                   how ? "Frame Generation Off for 3 s" : "vrr_pace 0 for 40 frames", sets1, k->looked - looked0,
                   k->looked_off - off0, k->looked_sets, p->grid_vrr ? "SEEN" : "not seen");
            EXPECT(sets0 == 3 && looked0 >= 156 && looked0 < 192 && off0 * 10 >= looked0 * 9 && looked1 == looked0);
            if (!how)
                EXPECT(sets1 == 0);
            EXPECT(p->grid_vrr == 0 && k->looked > looked0 + 200 && k->looked_off <= off0 + 2 && k->looked_sets == 0 &&
                   k->vrr == NG_VRR_NO);
            grid_stop(t, core);
        }
        /* Where the look counts nothing, on the same screen with the game slower than the mode (each would be seen
         * within 7 s otherwise): a start in 30 to 60, a start whose launch has no answer of the system's on 120 Hz,
         * a game that flips in another mode than "at the next vblank", a game so slow that two flips looked at
         * are more than VRR_BACK display frames apart (80 ms a frame), and a start whose display measure read a
         * frame of 16.68 ms (the system granted 120 Hz, so the mode stays) */
        for (int what = 0; what < 5; what++) {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            static const char *const name[] = { "a start in 30 to 60", "no answer on 120 Hz in the launch", "another flip mode",
                                                "80 ms a frame", "a display frame of 16.68 ms measured" };
            if (what == 1)
                l->hz_asked = 0;
            if (what == 2)
                scene_flip_mode = 4;
            grid_start_vrr(t, stub, core, l, &r, what == 0 ? 0 : 1, slot, what == 4 ? 16680000 : 0);
            const struct ng_shared *p = t->s;
            const uint32_t added = p->added_per_frame;
            for (int i = 0; i < 300; i++)
                grid_step(&r, what == 3 ? 80000000 + (uint64_t)(i % 7) * 1000000 : work[i % 8] + (what == 0 ? 5000000 : 0));
            scene_flip_mode = NG_FLIP_MODE_VSYNC;
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  a screen with VRR, %s (%u added frames a frame): %u pairs of flips looked at, %u flips not looked at, "
                   "a screen with VRR %s\n", name[what], added, k->looked, k->looked_first, p->grid_vrr ? "SEEN" : "not seen");
            /* the slow game's one pair is of the start's frames (40 ms); on a display frame of 16.68 ms the mode adds
             * one frame */
            EXPECT(p->grid_vrr == 0 && k->looked <= (what == 3 ? 2u : 0u) && k->vrr == NG_VRR_NO &&
                   added == (what == 0 || what == 4 ? 1u : 2u));
            grid_stop(t, core);
            l->hz_asked = 2;
        }
        /* The look's two numbers. A game whose frames hold four display frames, one frame in 12 a millisecond longer:
         * one pair in 12 is off, under the VRR_OFF_PAIRS of VRR_PAIRS a set needs: no set counts, not seen. And 90
         * frames at any time apart, then 150 that hold four display frames, in turn: two sets count, the next does
         * not and ends the row, over and over: never VRR_FITS in a row, not seen. (Both are screens with VRR that the
         * look does not see: what it asks for is more than it could, by that much) */
        for (int what = 0; what < 2; what++) {
            static const uint64_t work[8] = { 30000000, 33000000, 31500000, 32250000, 30750000, 32625000, 30375000, 31125000 };
            grid_start_vrr(t, stub, core, l, &r, 1, slot, 0);
            const struct ng_shared *p = t->s;
            uint32_t sets_most = 0;
            for (int i = 0; i < 1200; i++) {
                grid_step(&r, what ? i % 240 < 90 ? work[i % 8] : 4 * slot : 4 * slot + (i % 12 == 5 ? 1000000 : 0));
                sets_most = pace_rep(p)->looked_sets > sets_most ? pace_rep(p)->looked_sets : sets_most;
            }
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  a screen with VRR, %s: %u pairs of flips looked at, %u of them off, at most %u sets in a row, a screen "
                   "with VRR %s\n", what ? "90 frames at any time apart and 150 at four display frames in turn"
                   : "frames of four display frames, one in 12 a millisecond longer", k->looked, k->looked_off, sets_most,
                   p->grid_vrr ? "SEEN" : "not seen");
            if (!what)
                EXPECT(p->grid_vrr == 0 && k->looked > 1000 && k->looked_off > 60 && k->looked_off * 6 < k->looked && sets_most == 0);
            else
                EXPECT(p->grid_vrr == 0 && k->looked > 1000 && k->looked_off > 300 && sets_most >= 2 && sets_most <= 3);
            grid_stop(t, core);
        }
        scene_flip_mode = 4;

        /* The order the pacer rests on, the other way round (pace_strict: the system shows flips in the order they
         * were asked for, so a flip the pacer makes waits behind the next frame's flip packet). Even flips first, as
         * above; from the change on an older frame comes after a newer one at every frame, the pacer finds its own
         * flips still waiting when the next frame's first is up, and after NG_PACE_BEHIND such frames in a row it
         * takes no more: the flips go as before, in order, and status.txt says why */
        {
            grid_force = 1, grid_vrr_ns = slot, grid_pace = 1;
            grid_waits[0] = 8319000, grid_waits[1] = 20884000;
            grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
            grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            for (int i = 0; i < 200; i++)
                grid_step(&r, 33300000);
            double lo, hi;
            const struct ng_pace_report *const k = pace_rep(p);
            EXPECT(pace_shown(240, &lo, &hi) == 0 && k->behind == 0 && k->state == NG_PACE_RUNNING && sim_older == 0);
            pace_strict = 1;
            for (int i = 0; i < 5; i++)
                grid_step(&r, 33300000);
            const unsigned older_early = sim_older;
            const uint32_t behind_early = k->behind, state_early = k->state;
            int off_at = -1;
            for (int i = 0; i < 40; i++) {
                grid_step(&r, 33300000);
                if (off_at < 0 && k->state != NG_PACE_RUNNING)
                    off_at = i + 5;
            }
            const uint32_t frames_off = k->frames;
            const unsigned older_off = sim_older;
            for (int i = 0; i < 300; i++)
                grid_step(&r, 33300000);
            const int order = pace_shown(240, &lo, &hi);
            printf("  a system that shows flips in the order asked for: %u older frames after a newer one in the first 5 "
                   "frames (the pacer found %u frames behind), %u in all until the pacer was off after %d frames; then "
                   "%.2f to %.2f ms apart, in order\n", older_early, behind_early, older_off, off_at, lo, hi);
            EXPECT(older_early >= 3 && behind_early >= 3 && behind_early < NG_PACE_BEHIND && state_early == NG_PACE_RUNNING);
            EXPECT(k->state == NG_PACE_ORDER && k->behind == NG_PACE_BEHIND && off_at >= (int)NG_PACE_BEHIND - 2 &&
                   off_at <= (int)NG_PACE_BEHIND + 3 && older_off <= NG_PACE_BEHIND + 2 && sim_older == older_off &&
                   k->frames == frames_off && order == 0 && lo > 8.2 && lo < 8.5 && hi > 15.5 && k->refused == 0 &&
                   p->grid_vrr == 1);
            pace_strict = 0;
            grid_stop(t, core);
            EXPECT(pace_joined == 1);
        }

        /* The system's functions for the thread not found, or the thread refused: the flips as they were, and
         * status.txt says which */
        for (int c = 0; c < 2; c++) {
            grid_force = 1, grid_vrr_ns = slot, grid_pace = 1;
            grid_waits[0] = 8319000, grid_waits[1] = 20884000;
            pace_no = c + 1;
            grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
            grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            const struct ng_pace *b = (const struct ng_pace *)((const uint8_t *)p + NG_PACE_OFFSET);
            for (int i = 0; i < 200; i++)
                grid_step(&r, 33300000);
            double lo, hi;
            const int order = pace_shown(240, &lo, &hi);
            const struct ng_pace_report *const k = pace_rep(p);
            EXPECT(b->report != 0); /* the core looked at the block and says why there is no thread */
            EXPECT(p->grid_vrr == 1 && k->state == (c ? NG_PACE_NO_THREAD : NG_PACE_NO_FN) && k->frames == 0 && k->thread == 0 &&
                   (c ? k->create_rc == (int32_t)0x80020023 && pace_made == 1 : pace_made == 0) && lo > 8.2 && lo < 8.5 &&
                   hi > 15.5 && order == 0);
            grid_stop(t, core);
            EXPECT(pace_joined == 0);
            pace_no = 0;
        }
        /* The system refuses the thread's flips: after NG_PACE_REFUSALS in a row no frame goes to the pacer any more,
         * the flips are as they were (the two or three frames of the game given until then showed NG's first frame
         * alone); the thread is still joined at the stop */
        {
            grid_force = 1, grid_vrr_ns = slot, grid_pace = 1;
            grid_waits[0] = 8319000, grid_waits[1] = 20884000;
            pace_no = 3;
            grid_start(t, stub, core, l, &r, 1, slot, 1, 15000000, 0);
            grid_force = 0, grid_vrr_ns = 0, grid_waits[0] = grid_waits[1] = 0, grid_pace = 0;
            const struct ng_shared *p = t->s;
            const struct ng_pace *b = (const struct ng_pace *)((const uint8_t *)p + NG_PACE_OFFSET);
            for (int i = 0; i < 200; i++)
                grid_step(&r, 33300000);
            double lo, hi;
            const int order = pace_shown(240, &lo, &hi);
            const struct ng_pace_report *const k = pace_rep(p);
            printf("  the pacer's flips refused: state %u, %u frames given, %u refused (last %#x) in %llu calls; then %.2f to %.2f ms "
                   "apart, %d out of order\n", k->state, k->frames, k->refused, (unsigned)k->last_rc,
                   (unsigned long long)pace_calls, lo, hi, order);
            /* the frames given before the pacer said so still have their flips tried: a few more than the four */
            EXPECT(k->state == NG_PACE_REFUSED && k->refused >= NG_PACE_REFUSALS && k->refused <= NG_PACE_REFUSALS + 6 &&
                   k->last_rc == (int32_t)0x80290001 && k->frames >= 2 && k->frames <= 5 && k->even == 0 &&
                   pace_calls == k->refused && lo > 8.2 && lo < 8.5 && hi > 15.5 && order == 0);
            grid_stop(t, core);
            EXPECT(pace_joined == 1 && b->report == 0); /* joined, and the block forgot the core's memory */
            pace_no = 0;
        }
        *l = keep;
    }

    /* 7. a flip status whose time is not the processor's clock: no fit, no grid, the hold alone as before. Once the
     * times are good the fit comes in the middle of the stage, with the hold's pile of flips waiting: the grid starts
     * when the pile has gone up, and from then on the delay is the grid's */
    {
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 0, 15000000, 0);
        const double before = grid_delay(&r, 15000000, 200, 200);
        grid_stop(t, core);
        grid_clock_us = 1;
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        grid_clock_us = 0;
        EXPECT(t->s->grid_vblank == 0 && t->s->grid_fits == 0 && t->s->grid_fit_breaks > 0);
        const double none = grid_delay(&r, 15000000, 200, 200);
        EXPECT(t->s->grid_waits == 0 && t->s->grid_vblank == 0 && none > before - 0.5 && none < before + 0.5);
        sim_clock_us = 0; /* good times from here */
        sim_timing = 1;
        grid_delay(&r, 15000000, 200, 0);
        const double after = grid_delay(&r, 15000000, 0, 400);
        EXPECT(t->s->grid_fits == 1 && t->s->grid_drains == 1 && after < before - 10.0 && sim_starved <= 1);
        printf("  grid with a late fit: release to its flip %.1f ms the hold alone, %.1f ms with no fit, %.1f ms on the grid "
               "after it, %llu starved\n", before, none, after, (unsigned long long)sim_starved);
        grid_stop(t, core);
    }

    /* 8. registered 10-bit, 10-bit frames (core/hdr.c hdr_hold): until the path settled, the game's flips alone, at the
     * grid's pace (three display frames each at 40 to 120). They are left out of the measure of the flip rate: no rate
     * other than NG's is found (status.txt mode_live= and flip_rate_live=, tester issue 7's readings) */
    {
        const uint64_t attr4 = l->attribute[4];
        scene_fill = 0xc5; /* opaque 10-bit words to the buffer test: top bytes >= 0xc0, not 0xff */
        l->attribute[4] = 0x8100000022000000ull;
        grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 15000000, 0);
        for (int i = 0; i < 100; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->hdr_on == 1 && t->s->hdr_held >= 47 && t->s->hdr_held <= 49 && t->s->rate_other == 0 &&
               t->s->rate_checked >= 4 && t->s->rate_found == 0 && t->s->added_per_frame == 2);
        if (fails)
            printf("  grid, 10-bit: on %u held %u rate found %d checked %u other %u added %u\n", t->s->hdr_on, t->s->hdr_held,
                   t->s->rate_found, t->s->rate_checked, t->s->rate_other, t->s->added_per_frame);
        grid_stop(t, core);
        l->attribute[4] = attr4;
        scene_fill = -1;
    }
    /* 9. a Frame Rates change while the game runs (the switch mode_now; core/show.c change_step) on the display in time:
     * 30 to 60 at 60 Hz on the grid, then 40 to 120 with the 120 Hz request; the display switches a second after it.
     * The core waits its 2 s, measures 120 Hz, takes the grid anew (no fit of 60 Hz kept: it fits 120 Hz from the flips
     * again), and the game's own flip rate for the stage's pauses and the stop is the one a start at 120 Hz measures
     * (rate_restore 2: a frame of the game every 3 display frames, not 1 = every 2 on a 120 Hz output) */
    {
        const struct ng_launch keep = *l;
        l->fn_output_supported = (uint64_t)(uintptr_t)fake_output_supported;
        l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure_output;
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = -1;
        output_offer = 1, output_switch = 1, output_tsc_hz = 1000000000ull;
        grid_start(t, stub, core, l, &r, 0, 1000000000ull / 60, 1, 20000000, 0);
        for (int i = 0; i < 100; i++)
            grid_step(&r, 20000000);
        const uint64_t v60 = 1000000000ull / 60, v120 = 1000000000ull / 120;
        EXPECT(t->s->grid_fits >= 1 && t->s->grid_vblank + 2 >= v60 && t->s->grid_vblank <= v60 + 2 && t->s->rate_restore == 1);
        const int32_t restore60 = t->s->rate_restore;
        t->s->change_mode = 1, t->s->change_hz = 1, t->s->change_back_on = 0;
        const uint32_t seq = t->s->change_done + 1;
        t->s->change_seq = seq;
        uint64_t grid_at_answer = ~0ull;
        for (int i = 0; i < 2000 && t->s->change_done != seq; i++) {
            grid_step(&r, 15000000);
            if (t->s->change_done == seq)
                grid_at_answer = t->s->grid_vblank;
        }
        const uint64_t measured = t->s->vblank_measured;
        EXPECT(t->s->change_done == seq && t->s->change_why == NG_CHANGE_APPLIED && grid_at_answer == 0 &&
               measured + 2 >= v120 && measured <= v120 + 2 && t->s->rate_restore == 2 && t->s->vblank_measures == 1);
        for (int i = 0; i < 300; i++)
            grid_step(&r, 15000000);
        EXPECT(t->s->grid_vblank + 2 >= v120 && t->s->grid_vblank <= v120 + 2 && t->s->added_per_frame == 2 && flip_rate == 0 &&
               t->s->copy == NG_COPY_SHOWING);
        printf("  grid, Frame Rates changed while the game runs: 30 to 60 at 60 Hz -> 40 to 120, measured again %.3f ms, "
               "grid %.3f ms, the game's own rate %d -> %d\n", (double)measured / 1e6, (double)t->s->grid_vblank / 1e6,
               restore60, t->s->rate_restore);
        grid_stop(t, core);
        *l = keep;
        output_switch = 0;
    }
    /* 9b. the same change on a screen with VRR (force_120hz=1): the first measure after the 120 Hz request catches a 120
     * Hz frame beside the screen's lowest rate (8.319 and 20.884 ms, the console's), and a measure after it, with the
     * game's flip held all the while, finds only the lowest rate (20.884 ms twice). The VRR rule takes 119.88 Hz at the
     * first, which is a known rate, so the core measures no more (change_step stops on the display frame it runs on, not
     * on the measure alone): two added frames, no flip check, the grid fitted to 120 Hz. And again (1) with a first
     * measure of two 120 Hz frames (8.341 and 8.342 ms: flips of the game's still waited), a known rate too: the core
     * measures once more, as a start does (core/tests.c display_measures), and the rule takes the lowest rate twice;
     * (2) with such waits at each measure, an output at a fixed 120 Hz: NG_VRR_MEASURES measures, not the 4 of a frame
     * that is no known rate, and the measure is the frame the core runs on */
    for (int again = 0; again < 3; again++) {
        static const struct { uint64_t first[2], then[2]; uint32_t w0, w1, measures, forced; } way[3] = {
            { { 8319000, 20884000 }, { 20884000, 20884000 }, 832, 2088, 1, 1 },
            { { 8341000, 8342000 }, { 20870000, 20876000 }, 2087, 2087, 2, 1 },
            { { 8341000, 8342000 }, { 8341000, 8342000 }, 834, 834, NG_VRR_MEASURES, 0 },
        };
        const struct ng_launch keep = *l;
        l->fn_output_supported = (uint64_t)(uintptr_t)fake_output_supported;
        l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure_output;
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = -1;
        output_offer = 1, output_switch = 1, output_tsc_hz = 1000000000ull;
        grid_force = 1;
        grid_start(t, stub, core, l, &r, 0, 1000000000ull / 60, 1, 20000000, 0);
        grid_force = 0;
        for (int i = 0; i < 100; i++)
            grid_step(&r, 20000000);
        for (unsigned i = 0; i < 2 * SIM_MEASURES; i++) /* (2): the measures it takes, the waits after them as the display runs */
            sim_wait_ns[i] = again == 2 && i >= 2 * NG_VRR_MEASURES ? 0 : i < 2 ? way[again].first[i] : way[again].then[i & 1u];
        sim_wait_at = 0; /* the next measure's waits are the VRR screen's (no wait of the core's comes before it) */
        t->s->change_mode = 1, t->s->change_hz = 1, t->s->change_back_on = 0;
        const uint32_t seq = t->s->change_done + 1;
        t->s->change_seq = seq;
        for (int i = 0; i < 2000 && t->s->change_done != seq; i++)
            grid_step(&r, 15000000);
        const struct ng_shared *p = t->s;
        const int took = p->change_done == seq && p->change_why == NG_CHANGE_APPLIED &&
                         p->vblank_wait[0] / 10000 == way[again].w0 && p->vblank_wait[1] / 10000 == way[again].w1 &&
                         p->vblank_measures == way[again].measures && p->vblank_forced == way[again].forced &&
                         p->vblank_ticks == (way[again].forced ? ng_vblank_119hz(p->tsc_hz) : p->vblank_measured) &&
                         p->flip_check == 0 && p->grid_vrr == way[again].forced;
        for (int i = 0; i < 300; i++)
            grid_step(&r, 15000000);
        const uint64_t v120 = ng_vblank_119hz(p->tsc_hz);
        EXPECT(took && p->added_per_frame == 2 && flip_rate == 0 && p->copy == NG_COPY_SHOWING && p->grid_fits >= 1 &&
               p->grid_vblank + v120 / 500 >= v120 && p->grid_vblank <= v120 + v120 / 500);
        if (fails || !took)
            printf("  grid, Frame Rates changed on a screen with VRR (%d): %u measures, waits %.3f and %.3f ms, runs on %.3f ms, "
                   "forced %u, check %u, added %u, grid %.3f ms\n", again, p->vblank_measures, p->vblank_wait[0] / 1e6,
                   p->vblank_wait[1] / 1e6, p->vblank_ticks / 1e6, p->vblank_forced, p->flip_check, p->added_per_frame,
                   p->grid_vblank / 1e6);
        grid_stop(t, core);
        sim_wait_at = 3 * SIM_MEASURES;
        *l = keep;
        output_switch = 0;
    }
    /* 10. the frame rates (fps_counter) across a pause of the stage: Frame Generation Off for 10 s and On again, 30 to
     * 60. The numbers count from the first frame shown again and the last ones before the pause stay until then.
     * Before, the first numbers after the pause were the few frames since the last ones before it over the whole
     * pause: 1 frame a second or none, shown for half a second */
    {
        grid_start(t, stub, core, l, &r, 0, 1000000000ull / 60, 1, 20000000, 0);
        t->s->cfg.fps_counter = 1;
        for (int i = 0; i < 90; i++)
            grid_step(&r, 33000000);
        const uint32_t game = t->s->fps[0], added = t->s->fps[1];
        EXPECT(t->s->fps[3] == 1 && game >= 20 && game <= 40 && added >= 20 && added <= 40);
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 200 && t->s->copy != NG_COPY_PAUSED; i++)
            grid_step(&r, 33000000);
        EXPECT(t->s->copy == NG_COPY_PAUSED);
        for (int i = 0; i < 300; i++)
            grid_step(&r, 33000000);
        t->s->cfg.enabled = 1;
        uint32_t least[2] = { game, added }, shown = 0;
        for (int i = 0; i < 90; i++) {
            grid_step(&r, 33000000);
            if (t->s->copy != NG_COPY_SHOWING)
                continue;
            shown++;
            least[0] = t->s->fps[0] < least[0] ? t->s->fps[0] : least[0];
            least[1] = t->s->fps[1] < least[1] ? t->s->fps[1] : least[1];
        }
        EXPECT(shown >= 60 && least[0] * 2 >= game && least[1] * 2 >= added && t->s->fps[0] >= 20 && t->s->fps[0] <= 40);
        if (fails)
            printf("  frame rates over a pause: %u + %u before, least %u + %u after it (%u frames shown), %u + %u at the end\n",
                   game, added, least[0], least[1], shown, t->s->fps[0], t->s->fps[1]);
        grid_stop(t, core);
    }
    /* first_twice (common/ng_launch.h ng_first_twice): a game that is slow on its own, its work for a frame counted from
     * NG's release of the frame before, on a fixed 120 Hz display. A copy is a flip more, and each flip takes a display
     * frame. (a) Between the mode's frame time and one display frame more (60 to 120: a game at 40 to 60 FPS; 40 to
     * 120: 30 to 40; 30 to 60 on that output: 20 to 30) there is no display frame for it: no copy, no hold at the flip
     * queue, and the game keeps its own rate. The rule before (a copy from 1.1 x the mode's frame time) made 400
     * copies in 400 frames there and held the game at 25.0 ms where its work took 19 (40.0 FPS for 52.6: a PS5 Pro
     * showed 43 for 50.7), and at 33.3 ms for 28 in 40 to 120. (b) From one display frame more: a copy at every
     * frame, nothing held, the same rate; and on the console's display (sim_idle_now: a flip that finds the queue
     * empty goes up at once and the next covers it unscanned) no first added frame is covered, where without the
     * copies every one is */
    {
        static const struct { int32_t mode; uint64_t work, gpu; int copies; const char *name; } fc[] = {
            { 2, 19000000, 12000000, 0, "60 to 120, the game's work 19.0 ms" }, { 2, 26000000, 12000000, 1, "60 to 120, 26.0 ms" },
            { 1, 28000000, 15000000, 0, "40 to 120, 28.0 ms" },                { 1, 32500000, 15000000, 0, "40 to 120, 32.5 ms" },
            { 1, 33400000, 15000000, 1, "40 to 120, 33.4 ms" },                { 0, 40000000, 15000000, 0, "30 to 60 at 120 Hz, 40 ms" },
            { 0, 52000000, 15000000, 1, "30 to 60 at 120 Hz, 52 ms" },
        };
        const int rate_was = flip_rate;
        for (unsigned c = 0; c < sizeof fc / sizeof fc[0]; c++) {
            double period[2] = { 0, 0 };
            uint64_t lost[2] = { 0, 0 };
            uint32_t copies[2] = { 0, 0 }, waits[2] = { 0, 0 };
            for (int twice = 0; twice < 2; twice++) {
                sim_idle_now = 1;
                grid_start(t, stub, core, l, &r, fc[c].mode, 1000000000ull / 120, 1, fc[c].gpu, 0);
                t->s->queue_base = 0; /* the Pro of the run: queue_before=0 */
                t->s->cfg.first_twice = twice;
                for (int i = 0; i < 100; i++)
                    grid_step(&r, fc[c].work);
                const uint32_t c0 = t->s->first_twice, w0 = t->s->pace_waits;
                const uint64_t rel0 = grid_rel[(grid_rel_n - 1) % 64];
                sim_lost = 0;
                for (int i = 0; i < 400; i++)
                    grid_step(&r, fc[c].work);
                period[twice] = (double)(grid_rel[(grid_rel_n - 1) % 64] - rel0) / 400.0 / 1e6;
                lost[twice] = sim_lost, copies[twice] = t->s->first_twice - c0, waits[twice] = t->s->pace_waits - w0;
                t->s->cfg.first_twice = 0;
                grid_stop(t, core);
                sim_idle_now = 0;
            }
            const double work = (double)fc[c].work / 1e6;
            /* the game's own rate with the switch on as with it off, nothing held at the flip queue */
            EXPECT(period[0] < work + 0.1 && period[1] < work + 0.1 && waits[0] == 0 && waits[1] == 0 && copies[0] == 0);
            EXPECT(lost[0] >= 390); /* without the copies the console's display covers every first added frame */
            if (fc[c].copies)
                EXPECT(copies[1] >= 398 && lost[1] == 0);
            else
                EXPECT(copies[1] == 0);
            if (fails)
                printf("  first_twice, %s: off %.2f ms a frame, %llu first frames covered; on %.2f ms, %u copies, %u held, %llu covered\n",
                       fc[c].name, period[0], (unsigned long long)lost[0], period[1], copies[1], waits[1], (unsigned long long)lost[1]);
        }
        /* a frame the flip queue held gets no copy, and a copy alone holds no frame: the GPU 30 ms behind the game's
         * call, so each call finds the flips of the frame before still waiting */
        {
            uint32_t copies[2], waits[2];
            double period[2];
            for (int twice = 0; twice < 2; twice++) {
                grid_start(t, stub, core, l, &r, 1, 1000000000ull / 120, 1, 30000000, 0);
                t->s->queue_base = 0;
                t->s->cfg.first_twice = twice;
                for (int i = 0; i < 100; i++)
                    grid_step(&r, 36000000);
                const uint32_t c0 = t->s->first_twice, w0 = t->s->pace_waits;
                const uint64_t rel0 = grid_rel[(grid_rel_n - 1) % 64];
                for (int i = 0; i < 400; i++)
                    grid_step(&r, 36000000);
                period[twice] = (double)(grid_rel[(grid_rel_n - 1) % 64] - rel0) / 400.0 / 1e6;
                copies[twice] = t->s->first_twice - c0, waits[twice] = t->s->pace_waits - w0;
                t->s->cfg.first_twice = 0;
                grid_stop(t, core);
            }
            EXPECT(copies[1] > 200 && copies[1] + waits[1] <= 400 && waits[1] <= waits[0] && period[1] < period[0] + 0.05);
            if (fails)
                printf("  first_twice with the GPU 30 ms behind: off %.2f ms a frame, %u held; on %.2f ms, %u copies, %u held\n",
                       period[0], waits[0], period[1], copies[1], waits[1]);
        }
        flip_rate = rate_was;
    }
    /* first_twice's copy is paid for when the game is fast again (core/show.c). A slow spell of 60 frames with a copy
     * at each but the first (one slow frame alone gets none), then the game fast again: the first fast frame is held
     * the copy's time once, and from then on the game's frames reach the screen as soon after its call as after a
     * spell without copies. Without that the copy stayed one flip more behind the screen: 16.7 ms more from the call
     * to the screen in 30 to 60 on a 120 Hz output and 8.3 ms in 60 to 120 for as long as the game ran, 8.3 then 4.2
     * ms in 40 to 120 (a PS5 Pro: the game held at the flip queue once a frame after such a spell, never after one
     * without copies). And one slow frame among fast ones: no copy, nothing to pay */
    {
        static const struct { int32_t mode; uint64_t fast, slow, gpu; const char *name; } pc[] = {
            { 0, 15000000, 52000000, 12000000, "30 to 60 at 120 Hz" }, { 1, 15000000, 36000000, 12000000, "40 to 120" },
            { 2, 12000000, 27000000, 8000000, "60 to 120" },
        };
        const int rate_was = flip_rate;
        for (unsigned c = 0; c < sizeof pc / sizeof pc[0]; c++) {
            double after[2] = { 0, 0 }, later[2] = { 0, 0 };
            uint32_t copies[2] = { 0, 0 }, paid[2] = { 0, 0 }, lone[2] = { 0, 0 };
            for (int twice = 0; twice < 2; twice++) {
                sim_idle_now = 1;
                grid_start(t, stub, core, l, &r, pc[c].mode, 1000000000ull / 120, 1, pc[c].gpu, 0);
                t->s->queue_base = 0;
                t->s->cfg.first_twice = twice;
                grid_delay(&r, pc[c].fast, 300, 0);
                grid_step(&r, pc[c].slow); /* one slow frame alone */
                grid_delay(&r, pc[c].fast, 50, 0);
                lone[0] += t->s->first_twice, lone[1] += t->s->first_twice_paid;
                const uint32_t c0 = t->s->first_twice, p0 = t->s->first_twice_paid;
                for (int i = 0; i < 60; i++)
                    grid_step(&r, pc[c].slow);
                copies[twice] = t->s->first_twice - c0;
                after[twice] = grid_delay(&r, pc[c].fast, 0, 200);
                later[twice] = grid_delay(&r, pc[c].fast, 0, 400);
                paid[twice] = t->s->first_twice_paid - p0;
                t->s->cfg.first_twice = 0;
                grid_stop(t, core);
                sim_idle_now = 0;
            }
            EXPECT(copies[0] == 0 && paid[0] == 0 && copies[1] == 59 && paid[1] == 1 && lone[0] == 0 && lone[1] == 0);
            EXPECT(after[1] < after[0] + 0.3 && later[1] < later[0] + 0.1);
            if (fails)
                printf("  first_twice paid for, %s: after the slow spell %.1f ms from the call to the screen without copies, %.1f ms "
                       "with %u copies (paid for %u); 200 frames on %.1f and %.1f; one slow frame alone: %u copies, %u paid\n",
                       pc[c].name, after[0], after[1], copies[1], paid[1], later[0], later[1], lone[0], lone[1]);
        }
        flip_rate = rate_was;
    }
    /* the payment is what the frame lacks, not a whole display frame (core/show.c). A game whose own time moves around
     * first_twice's limit (a 30 FPS cap in 40 to 120): two frames 0.3 ms over it, one 0.3 ms under, again. The second
     * gets a copy and the third pays for it: 0.3 ms. A whole display frame there was 2.8 ms a frame more in the 120
     * FPS modes and 5.6 ms in 30 to 60 on a 120 Hz output: 8 to 11 % of the game's rate (bsk193's host review of
     * 40b99fc) */
    {
        static const struct { int32_t mode; uint64_t limit, gpu; const char *name; } nc[] = {
            { 1, 4 * (1000000000ull / 120), 15000000, "40 to 120" }, { 2, 3 * (1000000000ull / 120), 12000000, "60 to 120" },
            { 0, 6 * (1000000000ull / 120), 15000000, "30 to 60 at 120 Hz" },
        };
        const int rate_was = flip_rate;
        for (unsigned c = 0; c < sizeof nc / sizeof nc[0]; c++) {
            double period[2] = { 0, 0 };
            uint32_t copies = 0, paid = 0;
            for (int twice = 0; twice < 2; twice++) {
                sim_idle_now = 1;
                grid_start(t, stub, core, l, &r, nc[c].mode, 1000000000ull / 120, 1, nc[c].gpu, 0);
                t->s->queue_base = 0;
                t->s->cfg.first_twice = twice;
                for (int i = 0; i < 99; i++)
                    grid_step(&r, nc[c].limit + (i % 3 == 2 ? -300000 : 300000));
                const uint32_t c0 = t->s->first_twice, p0 = t->s->first_twice_paid;
                const uint64_t rel0 = grid_rel[(grid_rel_n - 1) % 64];
                for (int i = 0; i < 600; i++)
                    grid_step(&r, nc[c].limit + (i % 3 == 2 ? -300000 : 300000));
                period[twice] = (double)(grid_rel[(grid_rel_n - 1) % 64] - rel0) / 600.0 / 1e6;
                if (twice)
                    copies = t->s->first_twice - c0, paid = t->s->first_twice_paid - p0;
                t->s->cfg.first_twice = 0;
                grid_stop(t, core);
                sim_idle_now = 0;
            }
            EXPECT(copies >= 190 && copies <= 210 && paid >= 190 && paid <= 210); /* one of each in three frames */
            EXPECT(period[1] < period[0] + 0.3);
            if (fails)
                printf("  first_twice around the limit, %s: off %.2f ms a frame, on %.2f ms, %u copies, %u paid for\n",
                       nc[c].name, period[0], period[1], copies, paid);
        }
        flip_rate = rate_was;
    }
    l->blocks = blocks, l->display_want = want;
}
