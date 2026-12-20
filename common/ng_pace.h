/* ng_pace.h - even flips on a screen with VRR (core/pace.c): the block the loader, the stub and the core share, and
 * the pacer's rules, which the host test shares (tests/host/inject_grid.h, case 6b).
 *
 * What was wrong (1.0.0-beta7 and before). NG has no thread of its own: the flips of a frame of the game (its added
 * frames, then the game's own) go into the game's command buffer together, so the GPU hands them to the system in one
 * burst when the frame is done. A screen with VRR shows a flip when it comes, each at least one frame of its top rate
 * after the one before: the burst is on screen 8.3 ms apart, and its last flip stays up until the next frame's burst.
 * With the game at 30 FPS in 40 to 120 that is 8.3, 8.3 and 16.7 ms again and again: judder, and a screen that reads
 * about 119 Hz, the burst's rate, where it should read three times the game's (testers' reports of beta6 and beta7;
 * ps5-mvfg 0.10 TEST 5R, which they hold against it, has a present thread that times every flip).
 *
 * What NG does now on such a screen. The game's own flip packet shows NG's first added frame (the stub's "show in
 * place", core/stub.c), at the moment the GPU is done with the frame, as before. A thread of NG's inside the game (the
 * pacer) makes the frame's other flips with sceVideoOutSubmitFlip, the game's own frame last, each one gap after the
 * one before: gap = the game's frame time / the frame's flips (ps5-mvfg's even pacing, m3b3/loop_label_inline.inc
 * vrr_ivl_ticks and even_gap). 30 FPS in 40 to 120: 11.1, 11.1 and 11.1 ms, and the screen runs at 90 Hz.
 *
 * The game's frame time: the time from one frame's end on the GPU (NG's end marker) to the next, smoothed by 1/8; a
 * time under half the mode's frame time or over three of them is no sample; held between the mode's frame time and
 * three of them (his vrr_ivl_ticks). The gap is used when it is 1.1 slots or more (a slot: the display frames the mode
 * holds a flip, 8.3 ms in the 120 Hz modes); under that the screen spaces the flips itself and they go at once, as
 * before (his even_gap). A flip whose time has not come when the next frame of the game is done on the GPU is not
 * made: no older frame after a newer one. Without the pacer (the system's functions not found, the thread not made,
 * a screen at a fixed rate, the setting vrr_pace 0) everything is as before.
 *
 * What it rests on, and how it checks that. The next frame's flip packet is with the system before this frame's last
 * flips are made (the game's processor is a frame ahead of the GPU in heavy scenes), and the design needs the system
 * to show a flip the pacer makes ahead of that packet, which the GPU has not reached yet: the PS4's order, and what
 * the flip status' two counts say (flips pending, and of those the ones still waiting for the GPU). No host test can
 * show it, and a system that queued flips in the order they were asked for would show two older frames after a
 * newer one at every frame. So the pacer looks: when the next frame's first flip has just gone up, none of the flips
 * it made for the frame before (each at least a slot and 2 ms ago) may still be waiting. NG_PACE_BEHIND frames in a
 * row that find one waiting: the pacer takes no frame from then on (NG_PACE_ORDER), the flips go as before, and
 * status.txt vrr_pace= says so (the review of 5c6231a, 2026-12-19).
 *
 * The thread runs the core's code, so it must be gone before the core's memory is: it ends when it sees `stop`, and
 * the stub joins it (scePthreadJoin) before it gives the core's memory back.
 *
 * Where it lives. The game's spare data is full but for the 40 bytes between struct ng_live and struct ng_ui: struct
 * ng_pace (the system's functions and where the core's report is) lies there, and the pacer's state and counters,
 * struct ng_pace_report, lie in the core's own memory, where the loader reads them and the stub finds the thread to
 * join. (1.0.0-beta7-test1 had one block of 0x68 bytes at 0xc80, which is struct ng_live's place: the live render's
 * block went over it at every start, so no pacer ran; common/ng_spare.h now holds every block of the spare data in
 * one chain.)
 *
 * One writer per field: L the loader, C the core at the flip (the game's render thread), T the pacer's thread */
#ifndef NG_PACE_H
#define NG_PACE_H

#include <stdint.h>

#define NG_PACE_MAGIC  0x3145434150474e47ull /* "GNGPACE1" */
#define NG_PACE_OFFSET 0xcd8u                /* from struct ng_shared: the 40 bytes between struct ng_live and struct ng_ui */

enum ng_pace_state {
    NG_PACE_NONE,     /* not asked for yet (no screen with VRR seen, or vrr_pace 0) */
    NG_PACE_RUNNING,  /* the thread is there */
    NG_PACE_NO_FN,    /* one of the system's three functions was not found: flips at once, as before */
    NG_PACE_NO_THREAD, /* the system refused the thread (create_rc): flips at once, as before */
    NG_PACE_REFUSED,  /* the system refused NG_PACE_REFUSALS of the thread's flips in a row (last_rc): from then on no
                       * frame goes to it, flips at once as before, for this game's life. The thread idles to the stop */
    NG_PACE_ORDER     /* NG_PACE_BEHIND frames in a row found the flips the thread made for the frame before still
                       * waiting when the next frame's first flip was up (above): the same end as NG_PACE_REFUSED */
};
#define NG_PACE_REFUSALS 4u
#define NG_PACE_BEHIND 8u

/* why the screen counts as one with VRR (struct ng_pace_report vrr) */
enum ng_pace_vrr {
    NG_VRR_NO,    /* a fixed rate, or not known */
    NG_VRR_START, /* the VRR rule at the display measure (common/ng_launch.h ng_display_vrr) */
    NG_VRR_LIVE,  /* the times of the flips shown lie on no raster (core/show.c vrr_look) */
    NG_VRR_SET    /* the setting vrr_pace 2 */
};

/* in the game's spare data */
struct ng_pace {
    uint64_t magic;            /* L  NG_PACE_MAGIC */
    uint64_t fn_submit_flip;   /* L  sceVideoOutSubmitFlip */
    uint64_t fn_thread_create; /* L  scePthreadCreate */
    uint64_t fn_thread_join;   /* L  scePthreadJoin */
    volatile uint64_t report;  /* C  struct ng_pace_report, in the core's memory; 0 = the core has not looked at the
                                *    block yet. The stub clears it at the stop, before the core's memory goes */
};

/* in the core's memory (core/pace.c) */
struct ng_pace_report {
    volatile uint64_t thread;  /* C  the pacer's thread, 0 = none. The stub joins it at the stop and clears it */
    volatile uint64_t fn_step; /* C  the pacer's step (core/pace.c pace_step), for the host test's drawn clock */
    volatile uint32_t state;   /* C  enum ng_pace_state */
    volatile int32_t create_rc; /* C  what scePthreadCreate said */
    volatile uint32_t vrr;     /* C  enum ng_pace_vrr */
    volatile uint32_t frames;  /* C  frames of the game whose flips went to the pacer */
    volatile uint32_t even;    /* T  flips made at their time */
    volatile uint32_t burst;   /* T  flips made at once (a gap under 1.1 slots: the game is as fast as the mode) */
    volatile uint32_t dropped; /* T  flips not made: the next frame of the game was done first */
    volatile uint32_t refused; /* T  flips the system refused (last_rc) */
    volatile int32_t last_rc;  /* T */
    volatile uint32_t gap_us;  /* T  the gap of the last frame, 0 = at once */
    volatile uint32_t frame_us; /* T  the game's frame time the gap is from */
    volatile uint32_t late_max_us; /* T  the latest a flip was made after its time */
    volatile uint32_t beats;   /* T  the thread's loop: it lives */
    volatile uint32_t behind;  /* T  frames that found the frame before's flips still waiting (NG_PACE_ORDER) */
    volatile uint32_t looked;  /* C  the look for a screen with VRR by its flips (core/show.c vrr_look): pairs of flips */
    volatile uint32_t looked_off; /* C  ... of them not a whole number of display frames apart */
    volatile uint32_t looked_sets; /* C  ... sets in a row that count now (4 make a screen with VRR) */
    volatile uint32_t looked_first; /* C  ... reads that found a frame's first flip on screen, or more than 8 flips
                                     *    waiting: not looked at */
};

_Static_assert(sizeof(struct ng_pace) == 40, "struct ng_pace is the 40 bytes between struct ng_live and struct ng_ui");

/* where the loader reads the core's report: struct ng_pace's `report` when it lies whole inside the core's memory
 * (`region`, `region_bytes`: struct ng_shared), else 0 (not there yet, or not the core's) */
static inline uint64_t ng_pace_report_at(const struct ng_pace *p, uint64_t region, uint64_t region_bytes)
{
    const uint64_t at = p->magic == NG_PACE_MAGIC ? p->report : 0;
    if (!at || !region || region_bytes < sizeof(struct ng_pace_report) || (at & 7))
        return 0;
    return at >= region && at - region <= region_bytes - sizeof(struct ng_pace_report) ? at : 0;
}

/* the game's frame time after one more sample (0 = none yet): smoothed by 1/8 either way; a sample under half the
 * mode's frame time (`base`) or over three of them is none */
static inline uint64_t ng_pace_interval(uint64_t interval, uint64_t sample, uint64_t base)
{
    if (sample < base / 2 || sample > base * 3)
        return interval;
    if (!interval)
        return sample;
    return sample > interval ? interval + (sample - interval) / 8 : interval - (interval - sample) / 8;
}

/* ... as the gap is taken from it: between the mode's frame time and three of them; none yet = the mode's */
static inline uint64_t ng_pace_held(uint64_t interval, uint64_t base)
{
    return interval < base ? base : interval > base * 3 ? base * 3 : interval;
}

/* the time from one flip of a frame to the next, `flips` flips a frame (its added frames and the game's own); 0 = the
 * flips go at once: the gap would be under 1.1 slots, where the screen spaces them itself */
static inline uint64_t ng_pace_gap(uint64_t held, uint32_t flips, uint64_t slot)
{
    const uint64_t gap = flips ? held / flips : 0;
    return gap * 10 >= slot * 11 ? gap : 0;
}

#endif
