/* pace.c - even flips on a screen with VRR: NG's own thread inside the game (the why and the rules: common/ng_pace.h).
 *
 * show() (the game's render thread, core/show.c) gives every frame of the game it flips on a screen with VRR: the value
 * NG's end marker has when the GPU is done with the frame, and, for a frame whose flips are to be spread, the flips to
 * make after the first, which the game's own flip packet shows. The pacer waits for the marker, then makes each flip
 * at its time. A frame given with no flips went the way every frame went before (its flips in the command buffer):
 * the game is as fast as the mode, the screen spaces them itself. The pacer still takes its marker's time, for the
 * game's frame time, and lets the frame before's flips go if any is still to come.
 *
 * The thread is a thin shell around pace_step(now), which does at most one thing and says when it wants to be called
 * again: the host test runs the step against its drawn clock, without a thread (struct ng_pace_report fn_step).
 *
 * The pacer's state and counters (struct ng_pace_report) are here, in the core's memory: the game's spare data has
 * room only for the functions and for where this is (struct ng_pace `report`: the loader reads it there, and the stub
 * finds the thread to join).
 *
 * Nothing here is called while `stop` is set: the thread ends at it, and the stub joins the thread before the core's
 * memory goes (core/stub.c pace_out). A take-out the stub did not answer (the game was not flipping) ends without
 * that join: the loader clears the shared block, and the thread ends when it finds the block's magic gone (over) */
#include "core.h"
#include "../common/ng_pace.h"
#include "../common/ng_spare.h" /* every block of the game's spare data, in one chain */

typedef int32_t (*submit_fn)(int32_t, int32_t, int32_t, int64_t);
typedef int32_t (*create_fn)(void **, const void *, void *(*)(void *), void *, const char *);
typedef int32_t (*usleep_fn)(uint32_t);
typedef uint64_t (*step_fn)(uint64_t);

#define JOBS 8u
#define FLIPS_MAX 3u
#define QUEUE_FULL ((int32_t)0x80290012) /* sceVideoOutSubmitFlip: the flip queue is full (ps5-mvfg's VO_FLIP_QUEUE_FULL) */

struct job {
    uint32_t epoch, mark, n, flips; /* flips: all of the frame's, the first (the game's packet) too */
    uint32_t index[FLIPS_MAX];
    uint64_t handle, mode, arg, slot;
};
static struct job jobs[JOBS];
static volatile uint32_t given, taken; /* jobs given (show), jobs finished or let go (the pacer) */
static volatile uint32_t epoch;      /* show: a stage that starts or ends lets every job before it go */

/* the pacer's own */
static uint32_t at_flip;        /* the job in hand: its flips made so far */
static int marked;              /* ... its end marker was seen (t0) */
static uint32_t tries;          /* ... tries of the flip in hand while the queue was full */
static uint32_t refusals;       /* flips the system refused in a row (NG_PACE_REFUSALS) */
static uint64_t t0, wait_from;  /* the time its marker was seen; since when the pacer waits for it */
static uint64_t last_t0;        /* the frame before's (0 = no sample from it) */
static volatile uint64_t interval; /* the game's frame time, marker to marker (show reads it: pace_even) */
static uint32_t last_job;
/* the order check (common/ng_pace.h NG_PACE_ORDER) */
static uint32_t cur_made;       /* flips of the job in hand the system took */
static uint64_t cur_at;         /* ... when the last of them was made */
static uint32_t made_n, made_job; /* the same of the job before: how many, and which job it was */
static uint64_t made_at;
static uint32_t behind_run;     /* frames in a row that found such flips still waiting */

static struct ng_pace_report report;
static submit_fn submit; /* the block's, taken when the thread is made: the pacer reads nothing of the spare data */

static struct ng_pace *block(void)
{
    return (struct ng_pace *)((uint8_t *)g + NG_PACE_OFFSET);
}

/* the block is the loader's (its magic): it learns where the report is */
static int linked(void)
{
    struct ng_pace *const b = block();
    if (b->magic != NG_PACE_MAGIC)
        return 0;
    if (b->report != (uint64_t)(uintptr_t)&report)
        b->report = (uint64_t)(uintptr_t)&report;
    return 1;
}

static uint32_t us(uint64_t t)
{
    const uint64_t v = g->tsc_hz ? t * 1000000u / g->tsc_hz : 0;
    return v > 0xffffffffu ? 0xffffffffu : (uint32_t)v;
}

static uint32_t marker(void)
{
    flush(gpu + OFF_DONE2, 4); /* the GPU wrote it: the CPU's copy of the line goes */
    return *(volatile uint32_t *)(gpu + OFF_DONE2);
}

/* the job in hand is over: what was made of it is the order check's for the next */
static void job_done(void)
{
    made_n = cur_made, made_at = cur_at, made_job = taken;
    cur_made = 0;
    at_flip = 0, marked = 0, tries = 0, wait_from = 0;
    taken = taken + 1;
}

static void let_go(struct ng_pace_report *p, const struct job *j)
{
    p->dropped += j->n - at_flip;
    job_done();
}

/* the stop, or the shared block is no longer NG's (the loader cleared it after a take-out the stub did not answer):
 * the thread ends. The magic is read anew each time: nothing else in the core writes or rereads it */
static int over(void)
{
    return g->stop || *(const volatile uint64_t *)&g->magic != NG_SHARED_MAGIC;
}

/* One step at `now`. Returns when it wants the next: the low bit set = at that very time (a flip's), else about then */
static uint64_t pace_step(uint64_t now)
{
    struct ng_pace_report *const p = &report;
    const uint64_t poll = g->tsc_hz / 4000u + 1; /* 250 us */
    if (taken == given) /* nothing in hand (the frame time's samples are of frames in a row: last_job) */
        return (now + poll * 4) & ~1ull;
    const struct job *const j = &jobs[taken % JOBS];
    /* of a stage that ended or started anew: its marker never comes. Or the order check ended the pacing: a flip
     * made now would be the next older frame after a newer one */
    if (j->epoch != epoch || p->state == NG_PACE_ORDER) {
        let_go(p, j);
        last_t0 = 0;
        return now & ~1ull;
    }
    if (!marked) {
        if (!wait_from)
            wait_from = now;
        if ((int32_t)(marker() - j->mark) < 0) {
            if (now - wait_from > g->tsc_hz / 4) { /* a quarter of a second: the frame never ended on the GPU */
                let_go(p, j);
                last_t0 = 0;
            }
            return (now + poll) & ~1ull;
        }
        /* the frame is done on the GPU: its first flip, the game's packet, goes to the system now. Its time on the
         * screen where the flip status has it (a flip that went up in the last 2 ms, by the processor's clock): the
         * marker is seen up to a poll late, and a sleep of the system's can be longer than asked */
        marked = 1, t0 = now;
        uint64_t st[16];
        int fresh = 0; /* the flip status shows a flip that went up in the last 2 ms: this frame's first */
        for (uint32_t i = 0; i < 16; i++)
            st[i] = 0;
        if (g->fn_flip_status && ((flip_status_fn)g->fn_flip_status)((int32_t)j->handle, st) == 0 && st[2] > last_t0 &&
            ng_flip_time_ok(st[2], now, g->tsc_hz) && now - st[2] <= g->tsc_hz / 500u)
            t0 = st[2], fresh = 1;
        /* The order check (common/ng_pace.h). This frame's first flip is up, and its command buffer held no other
         * (j->n: its others are this thread's to make): a flip still waiting that is not one the GPU has yet to
         * reach (the status' word 6: flips pending, and of them those) can only be one this thread made for the
         * frame before. Each of those was made a slot and 2 ms ago or longer, so a system that shows them ahead of
         * the newer packet has shown them */
        if (fresh && j->n && made_n && taken == made_job + 1 && now - made_at > j->slot + g->tsc_hz / 500u) {
            if ((uint32_t)(st[6] >> 32) > (uint32_t)st[6]) {
                p->behind++;
                if (++behind_run >= NG_PACE_BEHIND && p->state == NG_PACE_RUNNING) {
                    p->state = NG_PACE_ORDER; /* show gives no frame from here on (pace_ready) */
                    let_go(p, j);
                    last_t0 = 0;
                    return now & ~1ull;
                }
            } else
                behind_run = 0;
        }
        const uint64_t base = j->slot * j->flips;
        if (last_t0 && taken == last_job + 1)
            interval = ng_pace_interval(interval, t0 - last_t0, base);
        last_t0 = t0, last_job = taken;
        const uint64_t held = ng_pace_held(interval, base);
        p->frame_us = us(held), p->gap_us = us(ng_pace_gap(held, j->flips, j->slot));
    }
    if (!j->n) { /* its flips went with the frame: only its time was wanted */
        job_done();
        return (now + poll) & ~1ull;
    }
    const uint64_t gap = ng_pace_gap(ng_pace_held(interval, j->slot * j->flips), j->flips, j->slot);
    const uint64_t due = t0 + gap * (at_flip + 1);
    /* the next frame of the game is done on the GPU already: its flips come now, and this one's rest is not shown (no
     * older frame after a newer one) */
    if (given - taken > 1) {
        const struct job *const next = &jobs[(taken + 1) % JOBS];
        if (next->epoch == epoch && (int32_t)(marker() - next->mark) >= 0) {
            let_go(p, j);
            return now & ~1ull;
        }
    }
    if (gap && (now | 1) < (due | 1)) /* the low bit is the answer's mark: a time is its other bits */
        return due | 1;
    const int32_t rc = submit((int32_t)j->handle, (int32_t)j->index[at_flip], (int32_t)j->mode, (int64_t)j->arg);
    if (rc == QUEUE_FULL && tries < 8) { /* a millisecond later, eight times; then it counts as refused */
        tries++;
        return (now + poll * 4) & ~1ull;
    }
    tries = 0;
    if (rc != 0) {
        p->refused++, p->last_rc = rc;
        if (++refusals >= NG_PACE_REFUSALS && p->state == NG_PACE_RUNNING)
            p->state = NG_PACE_REFUSED; /* show gives no frame from here on (pace_ready) */
    } else if (gap) {
        refusals = 0;
        cur_made++, cur_at = now;
        const uint32_t late = now > due ? us(now - due) : 0;
        p->even++;
        if (late > p->late_max_us)
            p->late_max_us = late;
    } else {
        refusals = 0;
        cur_made++, cur_at = now;
        p->burst++;
    }
    if (++at_flip < j->n)
        return gap ? (t0 + gap * (at_flip + 1)) | 1 : now & ~1ull;
    job_done();
    return (now + poll) & ~1ull;
}

static void *thread(void *arg)
{
    struct ng_pace_report *const p = arg;
    const usleep_fn nap = (usleep_fn)g->fn_usleep;
    while (!over()) {
        const uint64_t next = pace_step(ticks());
        p->beats++;
        /* his wait, with half his spin (this thread shares the game's cores): a sleep while more than 0.7 ms is left,
         * to 0.5 ms before the time, then the processor's pause. A sleep is 2 ms at most, so the stop is seen within
         * that; a time that is not a flip's is slept to, not spun to. status.txt late_max_ms= is what it gave */
        for (uint64_t t = ticks(); t < (next & ~1ull) && !over(); t = ticks()) {
            const uint64_t left = us((next & ~1ull) - t);
            if (left > 700)
                nap(left - 500 > 2000 ? 2000 : (uint32_t)left - 500);
            else if (!(next & 1)) {
                nap(left > 50 ? (uint32_t)left : 50);
                break;
            } else
                __asm__ volatile("pause");
        }
    }
    return 0;
}

/* show: 1 = the pacer's thread is there and takes frames. The first call that finds the three functions makes it */
int pace_ready(void)
{
    const struct ng_pace *const b = block();
    struct ng_pace_report *const p = &report;
    if (g->stop || !linked()) /* linked: the stub must find the thread before there is one */
        return 0;
    if (p->state == NG_PACE_NONE) {
        p->fn_step = (uint64_t)(uintptr_t)pace_step;
        if (!b->fn_submit_flip || !b->fn_thread_create || !b->fn_thread_join || !g->fn_usleep || !g->tsc_hz) {
            p->state = NG_PACE_NO_FN;
            return 0;
        }
        submit = (submit_fn)b->fn_submit_flip;
        void *made = 0;
        const int32_t rc = ((create_fn)b->fn_thread_create)(&made, 0, thread, p, 0);
        p->create_rc = rc;
        if (rc != 0 || !made) {
            p->state = NG_PACE_NO_THREAD;
            return 0;
        }
        p->thread = (uint64_t)(uintptr_t)made;
        p->state = NG_PACE_RUNNING;
    }
    return p->state == NG_PACE_RUNNING;
}

/* show: 1 = a frame of `flips` flips, each held `slot` ticks by the mode, has its flips spread now: the game's frame
 * time gives a gap of 1.1 slots or more (common/ng_pace.h ng_pace_gap). The pacer decides again when the frame is done
 * on the GPU: one it then finds as fast as the mode has its flips made at once */
int pace_even(uint32_t flips, uint64_t slot)
{
    return ng_pace_gap(ng_pace_held(interval, slot * flips), flips, slot) != 0;
}

/* show: this frame's flips after the first, in order (the game's own last), for when the end marker reads `mark`; n 0 =
 * none, the frame's flips went into the command buffer. `flips`: all of the frame's; `slot`: the ticks the mode holds a
 * flip. 0 = not taken (the pacer is JOBS frames behind: it stands; every job goes, and show makes this frame's flips
 * itself) */
int pace_give(uint32_t mark, uint64_t handle, const uint32_t *index, uint32_t n, uint32_t flips, uint64_t mode,
              uint64_t arg, uint64_t slot)
{
    if (n > FLIPS_MAX)
        return 0;
    if (given - taken >= JOBS - 1) {
        epoch = epoch + 1;
        return 0;
    }
    struct job *const j = &jobs[given % JOBS];
    j->epoch = epoch, j->mark = mark, j->n = n, j->flips = flips;
    for (uint32_t i = 0; i < n; i++)
        j->index[i] = index[i];
    j->handle = handle, j->mode = mode, j->arg = arg, j->slot = slot;
    __asm__ volatile("" ::: "memory"); /* the job is whole before the pacer may read it */
    given = given + 1;
    report.frames += n != 0;
    return 1;
}

/* show: the stage starts, ends or pauses, or the end marker starts anew: every frame given so far goes unflipped */
void pace_reset(void)
{
    epoch = epoch + 1;
}

/* show: the look for a screen with VRR by its flips so far (core/show.c vrr_look), for status.txt */
void pace_looked(uint32_t pairs, uint32_t off, uint32_t sets, uint32_t first)
{
    report.looked = pairs, report.looked_off = off, report.looked_sets = sets, report.looked_first = first;
}

/* show: the screen counts as one with VRR, and why (enum ng_pace_vrr), for status.txt */
void pace_vrr(uint32_t why)
{
    report.vrr = why;
    linked();
}
