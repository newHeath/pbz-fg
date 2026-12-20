/* antilag.h - Anti-Lag: ps5-mvfg's pre-input pacer v3 (native/m3b3/antilag.inc), its arithmetic.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure: no call of the system and nothing of the core. The clock, the sleep and the GPU's end marker come in through
 * struct ng_al_env, so the PC runs it with a fake clock (tests/host/antilag_test.c). core/show.c ties it to the game:
 * the controller's blob (core/padstub.c) calls ng_al_pad_pre, the stage calls ng_al_flip_entry and ng_al_look.
 *
 * What ps5-mvfg measured on the console (its docs/fsr3.md 9.2 to 9.4): the game reads the controller once a frame of
 * its simulation, on a worker thread, while its render thread submits the frame before (Sim(N+1) beside Render(N)).
 * Without a wait the read comes 13 to 18 ms before the GPU has finished the frame before (GPU-bound), or before the
 * frame limit lets the flip go (limit-bound): the input is that much older when it is drawn. v3 sleeps before the
 * read until the read comes just in time:
 *   target = the later of: when the GPU should finish the frame in flight (its cadence, gpu_dt), and when the next
 *            flip may go (the last flip + the frame time the mode aims at)
 *   wake   = target - (the time from the read to the flip, ren_cpu, measured from before the sleep) - 3 ms - extra
 * at most 18 ms, and the simulation always keeps 15 ms of its frame; it wakes at once when the GPU finishes the frame
 * in flight first. A flip that finds the GPU idle after a GPU-bound sleep is a bubble: extra grows 1 ms (up to 6 ms)
 * and comes back down slowly.
 *
 * NG's own (no thread of NG's waits for the GPU for it, as ps5-mvfg's worker does in wait_label): the end of a frame is seen
 * only when NG looks at its end marker: at the flip, at each display frame the stage holds the game, at the read of
 * the controller and at every nap of the sleep (ng_al_look). The end is taken at the last look that did not see it
 * yet: never later than it was, so the prediction is early, never late, and the pacer sleeps less than ps5-mvfg's
 * would, never more. The sleep goes in naps of at most 1 ms (as ps5-mvfg's pace_nap), each with a look.
 */
#ifndef NG_ANTILAG_H
#define NG_ANTILAG_H

#include <stdint.h>

#define NG_AL_BASE_MARGIN_NS 3000000ull  /* 3.0 ms safety lead before the GPU's end or the next flip */
#define NG_AL_MAX_SLEEP_NS   18000000ull /* never more than 18 ms in one frame */
#define NG_AL_MIN_REMAIN_NS  15000000ull /* the simulation always keeps 15 ms of its frame */
#define NG_AL_DEBOUNCE_NS    5000000ull  /* reads within 5 ms of the last wake are the same frame's (other handles) */
#define NG_AL_MAX_EXTRA_NS   6000000ull  /* the bubble margin's ceiling */

struct ng_al {
    uint64_t hz;                    /* ticks of the clock per second */
    volatile uint32_t on;           /* the setting as last applied (ng_al_set) */
    volatile uint32_t lock;         /* over the GPU's cadence and the looks: two threads look */
    /* the GPU's cadence: the last frame seen finished and when, and the time between two */
    uint64_t last_gpu_seq, last_gpu_t, gpu_dt_ns;
    uint32_t look_label;            /* NG's: the end marker at the last look, and when */
    uint64_t look_t;
    /* the controller's reads */
    volatile uint64_t last_wake;    /* the end of the last read's wait (the debounce) */
    uint64_t prev_enter;            /* the last read that counted */
    uint64_t ft_ns;                 /* the time between two reads: the simulation's frame */
    uint64_t ren_cpu_ns;            /* from a read (before its sleep) to the flip of that frame */
    uint64_t extra_ns;              /* the bubble margin, 0 to 6 ms */
    volatile uint64_t last_enter;   /* the last read, before its sleep */
    volatile uint64_t last_sleep_us;
    volatile uint32_t slept_frame, gpu_bound_sleep;
    /* counters */
    uint64_t sleeps, sleep_ns, gpu_limited, fps_limited, early_wakes, bubbles;
};

struct ng_al_env {
    void *ctx;
    uint64_t (*now)(void *ctx);
    uint32_t (*label)(void *ctx);         /* frames of the game the GPU has finished, as the stage counts them */
    void (*nap)(void *ctx, uint32_t us);  /* sleep us microseconds; 0 = a pause of the processor only */
    int (*go_on)(void *ctx);              /* 0 = stop waiting at once: NG stops or pauses */
};

void ng_al_init(struct ng_al *st, uint64_t hz);
/* the setting, as ps5-mvfg's antilag_poll: a change starts the bubble margin anew */
void ng_al_set(struct ng_al *st, int on);
/* the GPU's end marker read at `now`: a newer one is a frame finished since the last look */
void ng_al_look(struct ng_al *st, uint32_t label, uint64_t now);
/* frame seq finished at t (antilag_on_gpu_done) */
void ng_al_gpu_done(struct ng_al *st, uint32_t seq, uint64_t t);
/* the game's flip of the frame after seq_prev enters at t_entry; label_entry = the end marker then, due_flip = when the
 * stage would let it go (0 = not known) (antilag_on_flip_entry) */
void ng_al_flip_entry(struct ng_al *st, uint64_t t_entry, uint64_t seq_prev, uint32_t label_entry, uint64_t due_flip);
/* before the game's read of the controller (antilag_on_pad_pre). active: the stage shows NG's frames now (else only
 * the time of the read is noted); seq: the game's frames the stage has submitted; last_flip, period: when the stage
 * let the last one go, and the frame time the mode aims at (0 = not known). Returns after the sleep */
void ng_al_pad_pre(struct ng_al *st, const struct ng_al_env *env, int active, uint64_t seq, uint64_t last_flip,
                   uint64_t period);

/* ticks to nanoseconds and back, without overflow for any time a game runs */
uint64_t ng_al_ns(const struct ng_al *st, uint64_t from, uint64_t to);
uint64_t ng_al_ticks(const struct ng_al *st, uint64_t ns);

#endif
