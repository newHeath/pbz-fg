/* antilag.c - Anti-Lag: ps5-mvfg's pre-input pacer v3, its arithmetic. See antilag.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Each function is ps5-mvfg's of the same name in native/m3b3/antilag.inc, step by step, with its numbers; what is NG's
 * own is said where it is.
 */
#include "antilag.h"

#define NS_PER_S 1000000000ull

uint64_t ng_al_ns(const struct ng_al *st, uint64_t from, uint64_t to)
{
    const uint64_t d = to - from, hz = st->hz;
    return hz ? d / hz * NS_PER_S + d % hz * NS_PER_S / hz : 0;
}

uint64_t ng_al_ticks(const struct ng_al *st, uint64_t ns)
{
    return ns / NS_PER_S * st->hz + ns % NS_PER_S * st->hz / NS_PER_S;
}

static void lock(struct ng_al *st)
{
    while (__atomic_exchange_n(&st->lock, 1u, __ATOMIC_ACQUIRE))
#if defined(__aarch64__)
        __asm__ volatile("yield");
#else
        __asm__ volatile("pause");
#endif
}

static void unlock(struct ng_al *st)
{
    __atomic_store_n(&st->lock, 0u, __ATOMIC_RELEASE);
}

void ng_al_init(struct ng_al *st, uint64_t hz)
{
    volatile uint8_t *const b = (volatile uint8_t *)st; /* byte by byte: no compiler-made memset in the core */
    for (uint32_t i = 0; i < sizeof *st; i++)
        b[i] = 0;
    st->hz = hz;
    st->gpu_dt_ns = 33366000ull;  /* ps5-mvfg's starting values: 30 frames a second */
    st->ft_ns = 33366000ull;
    st->ren_cpu_ns = 13000000ull; /* read -> flip, as measured on the console (fsr3.md 9.2: 13.2 ms) */
}

void ng_al_set(struct ng_al *st, int on)
{
    if ((uint32_t)(on != 0) != st->on) {
        st->extra_ns = 0;
        __atomic_store_n(&st->on, (uint32_t)(on != 0), __ATOMIC_RELEASE);
    }
}

/* with the lock held */
static void gpu_done(struct ng_al *st, uint32_t seq, uint64_t now)
{
    if (st->last_gpu_seq != 0 && (uint64_t)seq == st->last_gpu_seq + 1 && now > st->last_gpu_t) {
        const uint64_t dt_ns = ng_al_ns(st, st->last_gpu_t, now);
        if (dt_ns >= 5000000ull && dt_ns <= 100000000ull)
            st->gpu_dt_ns = (st->gpu_dt_ns * 3ull + dt_ns) / 4ull;
    }
    st->last_gpu_seq = seq;
    st->last_gpu_t = now;
}

void ng_al_gpu_done(struct ng_al *st, uint32_t seq, uint64_t t)
{
    lock(st);
    gpu_done(st, seq, t);
    unlock(st);
}

/* NG's own: ps5-mvfg's worker waits for each frame's end and stamps it (wait_label); NG only looks now and then. A
 * frame that ended since the last look ended after it: the last look's time is the end taken (never later than the
 * true end). A look older than the last (two threads) or a marker that went back (a new stage) changes nothing */
void ng_al_look(struct ng_al *st, uint32_t label, uint64_t now)
{
    lock(st);
    if (!st->look_t) {
        st->look_label = label, st->look_t = now;
    } else if (now >= st->look_t && (int32_t)(label - st->look_label) >= 0) {
        if (label != st->look_label)
            gpu_done(st, label, st->look_t);
        st->look_label = label, st->look_t = now;
    } else if ((int32_t)(label - st->look_label) < -16) {
        st->look_label = label, st->look_t = now; /* far behind: the stage started anew, its marker with it */
        st->last_gpu_seq = 0;
    }
    unlock(st);
}

void ng_al_flip_entry(struct ng_al *st, uint64_t t_entry, uint64_t seq_prev, uint32_t label_entry, uint64_t due_flip)
{
    /* read (before its sleep) -> flip of that frame, so ren_cpu never shrinks when the pacer sleeps */
    const uint64_t enter_t = __atomic_load_n(&st->last_enter, __ATOMIC_ACQUIRE);
    if (enter_t != 0 && t_entry >= enter_t) {
        const uint64_t cpu_ns = ng_al_ns(st, enter_t, t_entry);
        if (cpu_ns >= 4000000ull && cpu_ns <= 25000000ull)
            st->ren_cpu_ns = (st->ren_cpu_ns * 7ull + cpu_ns) / 8ull;
    }
    if (st->slept_frame) {
        const int past_grid = due_flip == 0 || t_entry >= due_flip;
        if (st->gpu_bound_sleep && past_grid && seq_prev > 0 && (int32_t)(label_entry - (uint32_t)seq_prev) >= 0) {
            st->bubbles++; /* the GPU went idle before this flip: wake earlier */
            st->extra_ns += 1000000ull;
            if (st->extra_ns > NG_AL_MAX_EXTRA_NS)
                st->extra_ns = NG_AL_MAX_EXTRA_NS;
        } else if (st->extra_ns > 0) {
            st->extra_ns = st->extra_ns > 40000ull ? st->extra_ns - 40000ull : 0;
        }
        st->slept_frame = 0;
        st->gpu_bound_sleep = 0;
    }
}

void ng_al_pad_pre(struct ng_al *st, const struct ng_al_env *env, int active, uint64_t seq, uint64_t last_flip,
                   uint64_t period)
{
    const uint64_t now = env->now(env->ctx);
    st->last_sleep_us = 0;
    if (!active) {
        __atomic_store_n(&st->last_enter, now, __ATOMIC_RELEASE);
        return;
    }
    /* another read within 5 ms of the last wake: the same frame (never one across a flip) */
    const uint64_t prev_wake = __atomic_load_n(&st->last_wake, __ATOMIC_ACQUIRE);
    if (prev_wake != 0 && now >= prev_wake && ng_al_ns(st, prev_wake, now) < NG_AL_DEBOUNCE_NS)
        return;
    /* read to read: the simulation's frame */
    if (st->prev_enter != 0 && now > st->prev_enter) {
        const uint64_t ft_ns = ng_al_ns(st, st->prev_enter, now);
        if (ft_ns >= 10000000ull && ft_ns <= 80000000ull)
            st->ft_ns = (st->ft_ns * 7ull + ft_ns) / 8ull;
    }
    st->prev_enter = now;
    __atomic_store_n(&st->last_enter, now, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&st->on, __ATOMIC_ACQUIRE) || seq == 0) {
        __atomic_store_n(&st->last_wake, now, __ATOMIC_RELEASE);
        return;
    }

    const uint32_t lbl_now = env->label(env->ctx);
    ng_al_look(st, lbl_now, now);
    lock(st);
    const uint64_t gpu_seq = st->last_gpu_seq, gpu_t = st->last_gpu_t, gpu_dt_ns = st->gpu_dt_ns;
    unlock(st);

    /* 1. when the GPU should finish frame seq, the one in flight */
    uint64_t pred_gpu_done = 0;
    const int64_t in_flight = (int64_t)seq - (int64_t)lbl_now;
    if (in_flight >= 1 && gpu_seq != 0 && seq > gpu_seq && seq - gpu_seq <= 3 && now >= gpu_t &&
        ng_al_ns(st, gpu_t, now) < 150000000ull && gpu_dt_ns >= 5000000ull && gpu_dt_ns <= 100000000ull)
        pred_gpu_done = gpu_t + ng_al_ticks(st, gpu_dt_ns * (seq - gpu_seq));
    /* 2. when the next flip may go */
    uint64_t due_flip = 0;
    if (last_flip != 0 && period != 0 && now >= last_flip && ng_al_ns(st, last_flip, now) < 150000000ull)
        due_flip = last_flip + period;

    /* the later deadline binds; wake just in time for it */
    const int gpu_binding = pred_gpu_done > due_flip;
    const uint64_t target_flip = gpu_binding ? pred_gpu_done : due_flip;
    const uint64_t lead_ticks = ng_al_ticks(st, st->ren_cpu_ns + NG_AL_BASE_MARGIN_NS + st->extra_ns);
    /* the simulation keeps 15 ms of its frame */
    uint64_t cap_ns = st->ft_ns > NG_AL_MIN_REMAIN_NS ? st->ft_ns - NG_AL_MIN_REMAIN_NS : 0;
    if (cap_ns > NG_AL_MAX_SLEEP_NS)
        cap_ns = NG_AL_MAX_SLEEP_NS;

    if (cap_ns > 0 && target_flip > lead_ticks && target_flip - lead_ticks > now) {
        uint64_t wake = target_flip - lead_ticks;
        const uint64_t max_wake = now + ng_al_ticks(st, cap_ns);
        if (wake > max_wake)
            wake = max_wake;
        int early = 0;
        for (;;) {
            const uint64_t t = env->now(env->ctx);
            if (t >= wake || !__atomic_load_n(&st->on, __ATOMIC_ACQUIRE) || !env->go_on(env->ctx))
                break;
            const uint32_t lbl = env->label(env->ctx);
            ng_al_look(st, lbl, t);
            if (gpu_binding && (int32_t)(lbl - (uint32_t)seq) >= 0) {
                early = 1; /* the GPU finished first: now */
                break;
            }
            const uint64_t left_ns = ng_al_ns(st, t, wake);
            if (left_ns > 1500000ull) {
                const uint64_t us = (left_ns - 1000000ull) / 1000ull;
                env->nap(env->ctx, us > 1000ull ? 1000u : (uint32_t)us); /* NG's: naps of 1 ms at most, each a look */
            } else {
                env->nap(env->ctx, 0);
            }
        }
        const uint64_t done = env->now(env->ctx);
        const uint64_t slept_ns = ng_al_ns(st, now, done);
        st->early_wakes += (uint64_t)early;
        st->last_sleep_us = slept_ns / 1000ull;
        __atomic_store_n(&st->last_wake, done, __ATOMIC_RELEASE);
        st->sleeps++;
        st->sleep_ns += slept_ns;
        st->slept_frame = 1;
        st->gpu_bound_sleep = (uint32_t)gpu_binding;
        if (gpu_binding)
            st->gpu_limited++;
        else
            st->fps_limited++;
    } else {
        __atomic_store_n(&st->last_wake, now, __ATOMIC_RELEASE);
    }
}
