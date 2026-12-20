/* inject_scene.h - part of inject_test.c: scene changes (core/scene.c) with the real stub and core.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game's upscaler is played as its blob would note it (calls, the cut byte, the field of view with the
 * upscaler's last one and its limit). A script of frames - ordinary, a camera cut by the byte, a small turn of the
 * zoom, a jump of the field of view, a menu (no calls), the way back - runs with one added frame (t = 1/2) and with
 * two (t = 1/3, 2/3), for each value of the setting `scenes`. After every frame of the game the resolves the
 * stand-in GPU ran are checked: warped or not, mixed or not, their times, which of NG's buffers each wrote, that
 * those were flipped in that order before the game's own, and what they hold (the stand-in writes the nearer game
 * frame for FLAG_REAL, as shaders/motion/scene.glsl does).
 */

enum { EXP_WARP, EXP_REAL, EXP_MIX };

struct scene_run {
    struct session *t;
    struct ng_launch *l;
    const char *core;
    struct ng_apply *apply;
    uint32_t frame, added;
    float fov_last;
    int bad;
};

static uint32_t scene_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static int scene_fill = -1; /* >= 0: every frame of the game this byte (the HDR pause's test, inject_text.h) */
static uint64_t scene_flip_mode = 4; /* the game's flip mode (sceAgcDcbSetFlip's); NG_FLIP_MODE_VSYNC: flip check */
static int scene_pssr; /* 1 = the upscaler called is not the TAA object: the blob reads no last field of view (fov_read 0) */

static uint8_t scene_value(uint32_t frame)
{
    return (uint8_t)(frame * 37u + 11u);
}

/* one frame of the game: maybe its upscaler (and NG's snapshot after it), then its flip; the resolves checked */
static void scene_step(struct scene_run *r, int calls, int cut, float fov, int expect)
{
    static uint8_t context[0x12700] __attribute__((aligned(16)));
    static uint32_t render_words[256];
    struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *render_cb = (void *)(context + 0x12610);
    struct session *t = r->t;
    struct ng_apply *a = r->apply;
    const uint64_t index = r->frame & 1u;
    uint8_t *const newer = (uint8_t *)(uintptr_t)r->l->game_buffer[index];
    memset(newer, scene_fill >= 0 ? scene_fill : scene_value(r->frame), r->l->block_bytes);
    const uint8_t va = scene_value(r->frame - 1), vb = scene_value(r->frame);
    for (int k = 0; k < calls; k++) { /* as core/applystub.c notes it; more than one: the same call again */
        a->seq++;
        a->cut = (uint32_t)cut;
        a->fov = scene_bits(fov);
        a->cuts += cut != 0;
        a->fov_read = !scene_pssr;
        if (!scene_pssr) {
            a->fov_was = scene_bits(r->fov_last);
            a->fov_limit = scene_bits(0.05f);
        }
        a->seq++;
        a->calls++;
        r->fov_last = fov; /* the game's function keeps this one */
        a->busy++;
        if (a->fn_after) {
            render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
            ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)a->fn_after)(a, (uint64_t)(uintptr_t)context);
        }
        a->busy--;
    }
    flip_n = 0, resolve_n = 0;
    const int passes0 = motion_passes;
    t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
    t->stub((uint64_t)(uintptr_t)&t->dcb, 2, index, scene_flip_mode, 5, 6);
    if (t->s->state == NG_ST_LOADED && !t->s->go) {
        mprotect((void *)(uintptr_t)t->s->region, t->s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
        t->s->go = 1;
    }
    /* a GPU kept some frames behind (gpu_lag) counts every frame of the game, also one NG put nothing into */
    if ((gpu_lag || t->dcb.up != t->dcb_words) && gpu_take(t->dcb_words, t->dcb.up) < 0)
        fails++;
    r->frame++;
    if (expect < 0)
        return; /* not checked (before MOTION runs) */
    const uint32_t c = r->added;
    int bad = resolve_n != (int)c || flip_n != (int)c + 1 || last_index != index;
    for (uint32_t j = 0; j < c && !bad; j++) {
        const float want_t = (float)(j + 1) / (float)(c + 1);
        const uint32_t f = resolve_flags[j];
        bad += resolve_t[j] < want_t - 1e-6f || resolve_t[j] > want_t + 1e-6f;
        bad += expect == EXP_WARP ? (f & 8u) != 0 : expect == EXP_REAL ? (f & 72u) != 8u : (f & 72u) != 72u;
        /* the j-th of NG's flips shows the j-th resolve's picture */
        const uint32_t shown = (uint32_t)flip_log[j] - r->l->first_index;
        bad += shown >= 4 || r->l->block_at[ng_launch_shown(shown)] != resolve_dst[j];
        if (!bad && expect != EXP_WARP) {
            const uint8_t got = *(const uint8_t *)(uintptr_t)resolve_dst[j];
            const uint8_t want = expect == EXP_REAL ? (want_t < 0.5f ? va : vb) : (uint8_t)(va + (vb - (float)va) * want_t + 0.5f);
            bad += got != want;
        }
    }
    if (expect != EXP_WARP)
        bad += motion_passes != passes0; /* nothing of MOTION runs but the resolve */
    if (bad) {
        printf("FAIL scene: frame %u added %u expect %d: resolves %d flips %d flags %#x %#x t %.3f %.3f\n", r->frame - 1, c,
               expect, resolve_n, flip_n, resolve_flags[0], resolve_flags[1], resolve_t[0], resolve_t[1]);
        fails++;
        r->bad++;
    }
}

static void scene_session(struct session *t, const char *stub, const char *core, struct ng_launch *l, uint32_t added,
                          int32_t scenes)
{
    start(t, stub, core);
    t->s->launch_at = (uint64_t)(uintptr_t)l;
    t->s->stay = 1;
    t->s->tsc_hz = 3000000000ull; /* a display frame of the stand-in is far under 10 ms: 120 Hz */
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1;
    t->s->cfg.mode = t->s->run_mode = added == 2 ? 1 : 0;
    t->s->cfg.scenes = scenes;
    t->s->cfg_set = 1;
    flip_rate = 1, rate_calls = queue_now = 0;
    struct scene_run r = { t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, added, 1.0f, 0 };
    struct ng_apply *a = r.apply;
    a->magic = NG_APPLY_MAGIC;
    a->words_at[NG_APPLY_MOTION] = 1;
    uint32_t words[8];
    for (int i = 0; i < 8; i++)
        words[i] = 0x33330000u + (uint32_t)i;
    words[1] = 0xc1d00000u, words[2] = 23u | 63u << 14; /* 96 x 64 */
    memcpy((void *)a->words[NG_APPLY_MOTION], words, 32);
    a->words_at[NG_APPLY_DEPTH] = 1;
    a->words[NG_APPLY_DEPTH][0] = 0x44440000u;
    /* until MOTION warps: the tests of the path, the measuring, the work memory, the first snapshots */
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= 8 && t->s->added_per_frame == added);
    /* the debug build's GPU time (core/motion.c stamps_read): frames read back RING frames later, every stamp in order
     * (this stand-in's clock rises by 1000 a stamp), the field and the resolve in each; the release build writes none */
    if (debug_flavour)
        EXPECT(t->s->mo_gpu_frames > 0 && t->s->mo_gpu_bad == 0 && t->s->mo_gpu[NG_MO_GPU_FIELD] > 0 &&
               t->s->mo_gpu[NG_MO_GPU_RESOLVE] >= 1000ull * t->s->mo_gpu_frames && t->s->mo_gpu_span > 0);
    else
        EXPECT(t->s->mo_gpu_frames == 0 && t->s->mo_gpu[NG_MO_GPU_RESOLVE] == 0);
    const uint32_t cuts0 = t->s->scene_cuts, fov0 = t->s->scene_cuts_fov, stale0 = t->s->scene_stale;
    const uint32_t real0 = t->s->scene_real, mix0 = t->s->scene_mix;
    const int cut_real = scenes == 0, menu_real = scenes != 1;

    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    scene_step(&r, 1, 1, 1.0f, cut_real ? EXP_REAL : EXP_WARP); /* B starts a cut: its byte */
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);                       /* A started it: ordinary */
    scene_step(&r, 1, 0, 1.02f, EXP_WARP);                      /* the zoom moved, under the game's limit */
    scene_step(&r, 1, 0, 1.5f, cut_real ? EXP_REAL : EXP_WARP); /* the field of view jumped: a cut */
    scene_step(&r, 1, 0, 1.5f, EXP_WARP);
    scene_step(&r, 1, 0, __builtin_nanf(""), EXP_WARP);         /* not a number: no cut, as the game's own test */
    scene_step(&r, 1, 0, 1.5f, EXP_WARP);
    /* a menu: the game stops calling its upscaler. The first flip without a call may be timing (not stale yet),
     * but B has no snapshot: the nearer frame whatever the setting. From the second on: stale */
    scene_step(&r, 0, 0, 0, EXP_REAL);
    scene_step(&r, 0, 0, 0, menu_real ? EXP_REAL : EXP_MIX);
    scene_step(&r, 0, 0, 0, menu_real ? EXP_REAL : EXP_MIX);
    scene_step(&r, 0, 0, 0, menu_real ? EXP_REAL : EXP_MIX);
    scene_step(&r, 1, 0, 1.5f, menu_real ? EXP_REAL : EXP_WARP); /* back: A is still the menu */
    scene_step(&r, 1, 0, 1.5f, EXP_WARP);
    scene_step(&r, 1, 0, 1.5f, EXP_WARP);

    EXPECT(t->s->scene_cuts - cuts0 == 2 && t->s->scene_cuts_fov - fov0 == 1 && t->s->scene_stale - stale0 == 3);
    EXPECT(t->s->scene_real - real0 == (uint32_t)(scenes == 0 ? 2 + 3 + 1 : scenes == 2 ? 3 + 1 : 0));
    EXPECT(t->s->scene_mix - mix0 == (uint32_t)(scenes == 1 ? 3 : 0));
    if (r.bad || fails)
        printf("  scene session: added %u scenes %d: cuts %u fov %u stale %u real %u mix %u\n", added, scenes,
               t->s->scene_cuts - cuts0, t->s->scene_cuts_fov - fov0, t->s->scene_stale - stale0, t->s->scene_real - real0,
               t->s->scene_mix - mix0);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);
}

/* The upscaler's watch (core/scene.c): calls per flip and the cut byte counted at every flip of the game while the
 * stage shows, whatever the generator and whatever show() does with the flip. None of these may give a flip with
 * "more" than one call, nor a cut: the first stage start, a full ring (frames of the game shown as they are), a stage
 * paused and started again (with a cut while paused), MOTION then FSR3 (here it cannot run at this size: MOTION again
 * after the switch's drain) then MOTION. Then a frame with two calls, with and without snap_once (one snapshot for each
 * frame of the game), and the trial cut scope_cut on an upscaler without the game's own field of view test (PSSR) */
static void watch_session(struct session *t, const char *stub, const char *core, struct ng_launch *l)
{
    start(t, stub, core);
    t->s->launch_at = (uint64_t)(uintptr_t)l;
    t->s->stay = 1;
    t->s->tsc_hz = 3000000000ull;
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = 0;
    t->s->run_mode = 0;
    t->s->cfg_set = 1;
    flip_rate = 1, rate_calls = queue_now = 0;
    struct scene_run r = { t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, 1, 1.0f, 0 };
    scene_pssr = 1;
    struct ng_apply *a = r.apply;
    const struct ng_hitch *h = (const struct ng_hitch *)((const uint8_t *)t->s + NG_HITCH_OFFSET);
    a->magic = NG_APPLY_MAGIC;
    a->words_at[NG_APPLY_MOTION] = 1;
    uint32_t words[8];
    for (int i = 0; i < 8; i++)
        words[i] = 0x77770000u + (uint32_t)i;
    words[1] = 0xc1d00000u, words[2] = 23u | 63u << 14; /* 96 x 64 */
    memcpy((void *)a->words[NG_APPLY_MOTION], words, 32);
    a->words_at[NG_APPLY_DEPTH] = 1;
    a->words[NG_APPLY_DEPTH][0] = 0x88880000u;
    /* the first stage start: the upscaler was called at every flip from the first, long before the stage */
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= 8 && t->s->copy == NG_COPY_SHOWING);
    EXPECT(t->s->apply_steps[2] == 0 && t->s->apply_steps[1] > 8 && t->s->scene_cuts == 0 && t->s->watch_byte_cuts == 0);
    const uint32_t one0 = t->s->apply_steps[1];

    /* a full ring: six frames of the game shown as they are, their calls counted at their own flips */
    const uint32_t full0 = t->s->ring_full;
    gpu_hold = 1;
    for (int i = 0; i < 10; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    gpu_hold = 0;
    EXPECT(t->s->ring_full - full0 == 6 && gpu_release() == 0);
    for (int i = 0; i < 20; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->apply_steps[2] == 0 && t->s->apply_steps[1] - one0 == 30 && t->s->scene_cuts == 0);

    /* paused and started again, with a camera cut while paused: not this frame's when the stage is back. The stage
     * goes while the game calls its upscaler no more (a menu: the last flips counted are stale), and the calls are back
     * before it starts again: the flip it starts in is counted as its own (one call), with no verdict of the flips
     * before the pause (no stale frame shown as it is) */
    t->s->cfg.enabled = 0, t->s->cfg_set = 1;
    const uint32_t stale0 = t->s->scene_stale;
    for (int i = 0; i < 30 && t->s->copy == NG_COPY_SHOWING; i++)
        scene_step(&r, i < 2, 0, 1.0f, -1);
    EXPECT(t->s->copy == NG_COPY_PAUSED && t->s->scene_stale > stale0);
    for (int i = 0; i < 5; i++)
        scene_step(&r, 1, i == 2, 1.0f, -1);
    const uint32_t warps0 = t->s->warp_frames, real0 = t->s->scene_real, one1 = t->s->apply_steps[1];
    const uint32_t zero1 = t->s->apply_steps[0], stale1 = t->s->scene_stale;
    t->s->cfg.enabled = 1, t->s->cfg_set = 1;
    int start_counted = -1;
    for (int i = 0; i < 300 && t->s->warp_frames < warps0 + 8; i++) {
        scene_step(&r, 1, 0, 1.0f, -1);
        if (start_counted < 0 && t->s->copy == NG_COPY_SHOWING)
            start_counted = (int)(t->s->apply_steps[1] - one1);
    }
    EXPECT(start_counted == 1 && t->s->apply_steps[0] == zero1 && t->s->scene_stale == stale1 && t->s->scene_real == real0);
    EXPECT(t->s->warp_frames >= warps0 + 8 && t->s->apply_steps[2] == 0 && t->s->scene_cuts == 0 && t->s->watch_byte_cuts == 0);

    /* MOTION, then FSR3 (not at this size: after the switch's drain MOTION runs again), then MOTION */
    t->s->cfg.generator = 1, t->s->cfg_set = 1;
    for (int i = 0; i < 60; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    t->s->cfg.generator = 0, t->s->cfg_set = 1;
    const uint32_t warps1 = t->s->warp_frames;
    for (int i = 0; i < 300 && t->s->warp_frames < warps1 + 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= warps1 + 8 && t->s->apply_steps[2] == 0 && t->s->scene_cuts == 0 && t->s->watch_byte_cuts == 0);
    EXPECT(t->s->watch_fov_jumps == 0 && t->s->watch_trial_cuts == 0 && t->s->snap_extra == 0 && h->events == 0);
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);

    /* two calls in one frame of the game: without snap_once the second snapshot goes in too (counted), and that frame's
     * added frame is the nearer game frame (which snapshot is B's is not known); with it, one snapshot, a warped frame */
    const uint32_t snaps0 = t->s->snaps;
    scene_step(&r, 2, 0, 1.0f, EXP_REAL);
    EXPECT(t->s->snaps - snaps0 == 2 && t->s->snap_extra == 1 && t->s->snap_extra_refused == 0 && t->s->apply_steps[2] == 1);
    EXPECT(h->events == 1 && (h->ev[0].word & NG_HITCH_EV_CALLS) == 2 && !(h->ev[0].word & NG_HITCH_EV_CUT));
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    t->s->cfg.snap_once = 1, t->s->cfg_set = 1;
    scene_step(&r, 1, 0, 1.0f, EXP_WARP); /* the setting is read at the flip: from the next frame's calls on */
    scene_step(&r, 2, 0, 1.0f, EXP_WARP);
    EXPECT(t->s->snaps - snaps0 == 5 && t->s->snap_extra == 2 && t->s->snap_extra_refused == 1 && t->s->apply_steps[2] == 2);
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    EXPECT(t->s->snaps - snaps0 == 6);
    t->s->cfg.snap_once = 0, t->s->cfg_set = 1;

    /* the trial cut, on PSSR (fov_read 0): off, a jump of the field of view is counted, nothing else */
    const uint32_t cuts0 = t->s->scene_cuts, ev0 = h->events;
    scene_step(&r, 1, 0, 0.33f, EXP_WARP);
    EXPECT(t->s->watch_fov_jumps == 1 && t->s->watch_fov_jumps_own == 0 && t->s->watch_trial_cuts == 0 &&
           t->s->scene_cuts == cuts0 && h->events == ev0 + 1);
    EXPECT(t->s->jump_was == scene_bits(1.0f) && t->s->jump_now == scene_bits(0.33f) &&
           !(t->s->jump_word & (NG_HITCH_EV_CUT | NG_HITCH_EV_TRIAL | NG_HITCH_EV_OWN_TEST)));
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    t->s->cfg.scope_cut = 25, t->s->cfg_set = 1;
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    scene_step(&r, 1, 0, 0.33f, EXP_REAL); /* a scope: the byte stays 0, the field of view a third */
    EXPECT(t->s->watch_trial_cuts == 1 && t->s->scene_cuts == cuts0 + 1 && (t->s->jump_word & NG_HITCH_EV_TRIAL) &&
           (t->s->jump_word & NG_HITCH_EV_CUT));
    scene_step(&r, 1, 0, 0.33f, EXP_WARP);                 /* A started it: ordinary */
    scene_step(&r, 1, 0, 0.32f, EXP_WARP);                 /* 3 %: neither a cut nor a jump */
    scene_step(&r, 1, 0, 0.315f, EXP_WARP);
    scene_step(&r, 1, 0, __builtin_nanf(""), EXP_WARP);    /* not a number: never a cut */
    scene_step(&r, 1, 0, 0.33f, EXP_WARP);                 /* nor from one */
    scene_step(&r, 1, 0, 0.0f, EXP_WARP);                  /* 0: never a cut */
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);                  /* nor from it */
    scene_step(&r, 1, 0, __builtin_inff(), EXP_WARP);      /* infinite: never a cut */
    scene_step(&r, 1, 0, 1.0f, EXP_WARP);
    scene_step(&r, 1, 0, 0.95f, EXP_WARP);                 /* 5 %: a jump to count, under the trial's 25 % */
    EXPECT(t->s->watch_trial_cuts == 1 && t->s->scene_cuts == cuts0 + 1 && t->s->watch_fov_jumps == 4);
    /* ... the last jump, but no line of hitches.txt (under 1/8): the lines are the two jumps and the trial cut */
    EXPECT(h->events == ev0 + 3 && t->s->jump_now == scene_bits(0.95f) && !(t->s->jump_word & NG_HITCH_EV_CUT));
    scene_step(&r, 1, 1, 0.3f, EXP_REAL); /* the game's byte: its cut, not the trial's */
    EXPECT(t->s->watch_trial_cuts == 1 && t->s->watch_byte_cuts == 1 && t->s->scene_cuts == cuts0 + 2 &&
           !(t->s->jump_word & NG_HITCH_EV_TRIAL) && (t->s->jump_word & NG_HITCH_EV_CUT) &&
           (t->s->jump_word >> NG_HITCH_EV_CUTS_SHIFT & 3u) == 1);
    /* scope_cut under 4: a trial cut on a move under 1/32, no jump to count, is still the last reading (and a line) */
    t->s->cfg.scope_cut = 2, t->s->cfg_set = 1;
    scene_step(&r, 1, 0, 0.3f, EXP_WARP); /* the setting is read at the flip */
    scene_step(&r, 1, 0, 0.291f, EXP_REAL); /* 3 % */
    EXPECT(t->s->watch_trial_cuts == 2 && t->s->scene_cuts == cuts0 + 3 && t->s->watch_fov_jumps == 5 &&
           t->s->jump_was == scene_bits(0.3f) && t->s->jump_now == scene_bits(0.291f) &&
           (t->s->jump_word & NG_HITCH_EV_TRIAL) && (t->s->jump_word & NG_HITCH_EV_CUT) && h->events == ev0 + 5);
    t->s->cfg.scope_cut = 25, t->s->cfg_set = 1;
    /* on the TAA object (fov_read 1) the game's own test decides, not the trial */
    scene_pssr = 0;
    scene_step(&r, 1, 0, 0.3f, EXP_WARP);
    scene_step(&r, 1, 0, 1.0f, EXP_REAL);
    EXPECT(t->s->watch_trial_cuts == 2 && t->s->scene_cuts == cuts0 + 4 && (t->s->jump_word & NG_HITCH_EV_OWN_TEST) &&
           t->s->watch_fov_jumps_own == 1);
    t->s->cfg.scope_cut = 0, t->s->cfg_set = 1;
    EXPECT(t->s->apply_steps[2] == 2 && h->events - ev0 == 6);
    if (fails)
        printf("  watch: more %u one %u cuts %u byte %u jumps %u own %u trial %u extra %u/%u events %u\n", t->s->apply_steps[2],
               t->s->apply_steps[1], t->s->scene_cuts, t->s->watch_byte_cuts, t->s->watch_fov_jumps,
               t->s->watch_fov_jumps_own, t->s->watch_trial_cuts, t->s->snap_extra, t->s->snap_extra_refused, h->events);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);
}

static void scene_tests(struct session *t, const char *stub, const char *core, struct ng_launch *l)
{
    /* four of NG's scan-out buffers (blocks 0, 1, 4, 5): two added frames need them */
    const uint32_t blocks = l->blocks, want = l->display_want;
    for (int i = 4; i < 6; i++)
        if (!l->block_at[i])
            l->block_at[i] = (uint64_t)(uintptr_t)mmap(NULL, l->block_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    l->blocks = 6, l->display_want = 4;
    for (uint32_t added = 1; added <= 2; added++)
        for (int32_t scenes = 0; scenes <= 2; scenes++)
            scene_session(t, stub, core, l, added, scenes);
    watch_session(t, stub, core, l);
    l->blocks = blocks, l->display_want = want;
}
