/* hitch.c - the hitch recorder, the core's part: each real frame's time and what NG was doing, into a small ring in
 * the game's spare data (common/ng_hitch.h). Called once per frame of the game that NG showed with added frames, at
 * the end of its flip (show.c). No waits, no system calls: a few reads of the shared block and one entry written.
 *
 * ps5-mvfg's recorder (m3b3/hitch.inc, by Sword) is the model. There a hitch is a flip shown 1.5 refreshes late or
 * more, seen by a sampler thread. NG has no such thread, so here it is a frame of the game that took 1.5 times the
 * frame time the mode aims at, or more: on a fixed display grid that frame stayed on screen at least one refresh
 * longer. Only frames that follow one another are measured: after a pause or a skipped frame the next one only
 * starts the clock again.
 */
#include "core.h"
#include "../common/ng_hitch.h"

static uint64_t last_t, last_flips, mem_seen;
static uint32_t waits_seen, scenes_seen, started;
static uint32_t flow_frames; /* hitch_flow_only's calls */

/* FSR3 (core/fsr3.c): one more game frame whose added frames came from the optical flow alone. The block's count is
 * written with the next frame's entry */
void hitch_flow_only(void)
{
    flow_frames++;
}

/* t: the frame's time stamp (ticks); gen: 0 mix, 1 MOTION, 2 FSR3; lag: NG frames still on the GPU; period:
 * the frame time the stage aims at, in ticks (core/show.c al_period: the time grid's period where it runs, else
 * (added + 1) flips each held by the flip rate show_rate set when the stage started, ps5-mvfg's g_hold2; not the
 * setting `mode` now, which a player may have changed since) */
void hitch_note(uint64_t t, uint32_t gen, uint32_t lag, uint64_t period)
{
    struct ng_hitch *const h = (struct ng_hitch *)((uint8_t *)g + NG_HITCH_OFFSET);
    const uint64_t flips = g->flips, hz = g->tsc_hz;
    const uint64_t mem = g->motion_base ^ g->motion_bytes ^ g->uimask_base ^ g->fsr3_bytes ^ (launch ? launch->expand_calls : 0);
    const uint32_t waits = g->pace_waits, scenes = g->scene_cuts + g->scene_stale;
    if (!started) { /* a loader that ended without clearing it may have left numbers there */
        h->count = h->late = h->worst_us = h->aim_us = 0;
        started = 1;
    }
    h->flow_only = flow_frames;
    if (last_t && hz && flips == last_flips + 1 && t > last_t) {
        const uint64_t us = (t - last_t) * 1000000u / hz, aim = period * 1000000u / hz;
        const int late = aim && us * 2 >= aim * 3;
        const uint32_t word = (uint32_t)(us > NG_HITCH_US_MASK ? NG_HITCH_US_MASK : us) | (gen & 3u) << NG_HITCH_GEN_SHIFT |
                              (lag > 3 ? 3u : lag) << NG_HITCH_LAG_SHIFT | (waits != waits_seen ? NG_HITCH_QUEUE : 0) |
                              (scenes != scenes_seen ? NG_HITCH_SCENE : 0) | (mem != mem_seen ? NG_HITCH_MEMORY : 0) |
                              (late ? NG_HITCH_LATE : 0);
        const uint32_t n = h->count;
        h->e[n % NG_HITCH_RING].at_ms = (uint32_t)((t - show_t0) * 1000u / hz);
        h->e[n % NG_HITCH_RING].word = word;
        h->count = n + 1; /* after the entry: volatile stores keep their order, and so does the processor */
        h->late += (uint32_t)late;
        if (us > h->worst_us)
            h->worst_us = (uint32_t)(us > 0xffffffffu ? 0xffffffffu : us);
        h->aim_us = (uint32_t)aim;
    }
    last_t = t, last_flips = flips, mem_seen = mem, waits_seen = waits, scenes_seen = scenes;
}

/* an upscaler event (core/scene.c) into its own ring after the frames' ring: when (ms from the first frame NG showed, 0
 * before it), the field of view the last call gave, the event's word (common/ng_hitch.h NG_HITCH_EV_*). Returns the
 * time written */
static uint32_t events_started;
uint32_t hitch_ms(void)
{
    const uint64_t now = ticks(), hz = g->tsc_hz;
    return show_t0 && hz && now > show_t0 ? (uint32_t)((now - show_t0) * 1000u / hz) : 0;
}

uint32_t hitch_event(uint32_t fov, uint32_t word)
{
    struct ng_hitch *const h = (struct ng_hitch *)((uint8_t *)g + NG_HITCH_OFFSET);
    const uint32_t at = hitch_ms();
    if (!events_started) { /* as the frames' ring: numbers a loader left there are not this core's */
        h->events = 0;
        events_started = 1;
    }
    const uint32_t n = h->events;
    h->ev[n % NG_HITCH_EVENTS].at_ms = at;
    h->ev[n % NG_HITCH_EVENTS].fov = fov;
    h->ev[n % NG_HITCH_EVENTS].word = word;
    h->events = n + 1; /* after the entry, as in hitch_note */
    return at;
}
