/* timeline.c - the report's timeline: one line a minute of the game, timeline.txt in report.zip.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ps5-mvfg's timeline (m3b3/timeline.inc, by Sword) is the model: one line a minute, so "it got worse after N minutes"
 * shows in a tester's report. His is a file of its own, written as the game runs; NG's stays in the loader's memory
 * (NG_TL_LINES minutes, ten hours, as his TL_MAX_LINES; later minutes are not kept, as there) and is written only into
 * report.zip, as the sensor history is (loader/report.c). Its cost while the game runs: at each of the loader's ticks
 * one look at a clock, and once a minute a copy of counters the core and the loader keep anyway. Nothing in the core,
 * no file written. A new game starts it again; after a game it stays until the next one, for a report made then.
 *
 * Each line covers the minute before it:
 *   min        minutes since the game's first line (his: since the module started)
 *   real, gen  frames of the game shown a second, frames NG added a second (struct ng_shared show_flips, extra_flips;
 *              his real / gen)
 *   frame      the game's frames this minute: their mean time and the slowest, ms (the hitch ring, loader/hitch.c; his
 *              ivl is the interval at the line, smoothed)
 *   hitches    frames of the game that took 1.5 times the frame time aimed at, or more (hitches.txt; his gaps, 1.4)
 *   hold       display frames the game's thread was held on the flip queue (pace_waits; his bp, the flip hook's waits)
 *   full       frames whose hold ran out, and of those the frames shown without their added frames (pace_full,
 *              pair_drops: core/show.c; his drops)
 *   ring       frames of the game shown without NG's work: four of NG's frames were still on the GPU (ring_full; the
 *              nearest to his guard, the waits for a free display buffer)
 *   pending    flips waiting in the system at the line (the core's last reading of the flip status; his pending)
 *   made by    what made the added frames: MOTION, FSR3 or mix (the most frames this minute; none: no frame
 *              was added), ", paused" when the stage was paused at the line (enabled=0)
 *   sensors    SoC temperature, GPU clock and power at the line, the loader's last sample (-1: the console did not say;
 *              his only with the stats overlay on, NG samples while a game runs)
 * Not in NG's line: his disp (a real frame done to on screen: NG takes no time when the GPU ends a frame), his render
 * size (not in the core's block), his timing word (NG has one timing) and the game's flip mode (NG does not read it).
 * A core started again in the same game (its counters lower than before) starts the minute again, with no line.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hitch.h"
#include "timeline.h"

struct snap {
    long long t;
    uint32_t shown, added, hold, full, drops, ring, warp, fsr3, mix, late;
    uint64_t frames, us;
};

static struct line {
    uint32_t min, hitches, hold, full, drops, ring, pending;
    float real, gen, mean_ms, slowest_ms;
    uint8_t made, paused;
    int16_t soc_c, gpu_mhz, power_w;
} lines[NG_TL_LINES];

static struct {
    int based;       /* a first snapshot was taken this game */
    long long t0;    /* the game's first line's clock */
    uint32_t n;      /* lines kept */
    struct snap prev;
} T;

void ng_timeline_begin(void)
{
    memset(&T, 0, sizeof T);
}

/* the counters now; *worst_us: the slowest frame since the last snapshot (loader/hitch.c) */
static struct snap take(const struct ng_shared *s, long long now_ms, uint32_t *worst_us)
{
    struct snap c = { now_ms, s->show_flips, s->extra_flips, s->pace_waits, s->pace_full, s->pair_drops, s->ring_full,
                      s->warp_frames, s->fsr3_generated, s->mix_frames, 0, 0, 0 };
    ng_hitch_totals(&c.frames, &c.us, &c.late, worst_us);
    return c;
}

static int16_t clip16(int v)
{
    return (int16_t)(v < -1 ? -1 : v > 32767 ? 32767 : v);
}

void ng_timeline_take(const struct ng_shared *s, const struct ng_sensors *sn, long long now_ms)
{
    uint32_t worst_us = 0;
    if (!T.based) {
        T.prev = take(s, now_ms, &worst_us);
        T.t0 = now_ms, T.based = 1;
        return;
    }
    if (T.n >= NG_TL_LINES || now_ms - T.prev.t < NG_TL_EVERY_MS)
        return;
    const struct snap c = take(s, now_ms, &worst_us);
    const struct snap *p = &T.prev;
    /* One core's counters never go down: any of those the line subtracts lower than before is a core started again.
     * All of them are looked at: by the line, the new core may have passed the old one's frames shown and added, not
     * yet its ring_full or the time its frames took */
    if (c.shown < p->shown || c.added < p->added || c.warp < p->warp || c.frames < p->frames || c.hold < p->hold ||
        c.late < p->late || c.full < p->full || c.drops < p->drops || c.ring < p->ring || c.fsr3 < p->fsr3 ||
        c.mix < p->mix || c.us < p->us) {
        T.prev = c; /* a core started again: its counters began at 0 */
        return;
    }
    struct line *const x = &lines[T.n];
    const double sec = (double)(now_ms - p->t) / 1000.0;
    const uint32_t frames = (uint32_t)(c.frames - p->frames);
    x->min = (uint32_t)((now_ms - T.t0) / NG_TL_EVERY_MS);
    x->real = (float)((double)(c.shown - p->shown) / sec), x->gen = (float)((double)(c.added - p->added) / sec);
    x->mean_ms = frames ? (float)((double)(c.us - p->us) / frames / 1000.0) : -1.0f;
    x->slowest_ms = frames ? (float)(worst_us / 1000.0) : -1.0f;
    x->hitches = c.late - p->late, x->hold = c.hold - p->hold, x->full = c.full - p->full, x->drops = c.drops - p->drops;
    x->ring = c.ring - p->ring;
    x->pending = s->flip_status_rc == 0 ? (uint32_t)(s->flip_status[6] >> 32) : 0;
    /* warp_frames counts the added frames of both generators; FSR3's are counted apart too */
    const uint32_t fsr3 = c.fsr3 - p->fsr3, mix = c.mix - p->mix, warp = c.warp - p->warp;
    const uint32_t motion = warp > fsr3 ? warp - fsr3 : 0, by[3] = { motion, fsr3, mix };
    uint32_t most = 0;
    x->made = 3; /* none */
    for (uint8_t i = 0; i < 3; i++)
        if (by[i] > most)
            most = by[i], x->made = i;
    x->paused = s->copy == NG_COPY_PAUSED;
    x->soc_c = clip16(sn ? sn->soc_c : -1), x->gpu_mhz = clip16(sn ? sn->gpu_mhz : -1), x->power_w = clip16(sn ? sn->power_w : -1);
    T.n++;
    T.prev = c;
}

int ng_timeline_text(char *out, size_t cap)
{
    if (!T.n)
        return -1;
    static const char *const made[4] = { "MOTION", "FSR3", "mix", "none" };
    int n = snprintf(out, cap,
                     "# one line a minute of this game (ps5-mvfg's timeline); each line covers the minute before it\n"
                     "# min | real / gen: frames of the game shown a second / frames NG added a second | frame: the game's "
                     "frames this minute, mean and slowest, ms | hitches: frames of 1.5 x the frame time aimed at or more "
                     "(hitches.txt) | hold: display frames the game was held on the flip queue | full: frames whose hold ran "
                     "out, dropped: of those, shown without their added frames (pair_drop) | ring: frames shown without "
                     "NG's work (four of NG's frames still on the GPU) | pending: flips waiting at the line | made by: what "
                     "made the added frames (the most this minute; paused: the stage was paused at the line) | SoC C, GPU "
                     "MHz, W at the line (-1 = the console did not say)\n");
    for (uint32_t i = 0; i < T.n && n > 0 && (size_t)n < cap; i++) {
        const struct line *x = &lines[i];
        n += snprintf(out + n, cap - (size_t)n,
                      "%3u min | real %5.1f gen %5.1f | frame %5.1f ms, slowest %6.1f ms | hitches %u | hold %u | full %u, "
                      "dropped %u | ring %u | pending %u | made by %s%s | %d C %d MHz %d W\n",
                      x->min, x->real, x->gen, x->mean_ms, x->slowest_ms, x->hitches, x->hold, x->full, x->drops, x->ring,
                      x->pending, made[x->made], x->paused ? ", paused" : "", x->soc_c, x->gpu_mhz, x->power_w);
    }
    if (T.n >= NG_TL_LINES && n > 0 && (size_t)n < cap)
        n += snprintf(out + n, cap - (size_t)n, "# (%u lines: no more this game)\n", NG_TL_LINES);
    return n > 0 && (size_t)n < cap ? n : -1;
}
