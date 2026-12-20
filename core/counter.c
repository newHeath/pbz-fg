/* counter.c - the frame-rate counter: the numbers the overlay shader draws into the game's frame.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "core.h"

static uint64_t counter_t0, counter_from[3];

/* the stage comes back after a pause (core/show.c): the next numbers count from its first frame shown again. The
 * stage's counts stand still in a pause, so numbers over a time that has the pause in it would read as a frame or
 * two a second. Until the new ones, half a second later, the last ones before the pause stay */
void counter_restart(void)
{
    counter_t0 = 0;
}

/* the counter's numbers, twice a second: frames of the game, frames NG added, frames the display showed (the system's
 * count of flips, without first_twice's copies: core/show.c) */
void counter_update(uint64_t t)
{
    if (!counter_t0 || t - counter_t0 < g->tsc_hz / 2) {
        if (!counter_t0)
            counter_t0 = t, counter_from[0] = g->show_flips, counter_from[1] = g->extra_flips, counter_from[2] = g->flip_status[0] - g->first_twice;
        return;
    }
    const uint64_t dt = t - counter_t0, now[3] = { g->show_flips, g->extra_flips, g->flip_status[0] - g->first_twice };
    int32_t value[4] = { 0 };
    for (int i = 0; i < 3; i++) {
        value[i] = (int32_t)(((now[i] - counter_from[i]) * g->tsc_hz + dt / 2) / dt);
        g->fps[i] = (uint32_t)value[i];
        counter_from[i] = now[i];
    }
    counter_t0 = t;
    copy(gpu + OFF_OVERLAY, value, sizeof value);
    flush(gpu + OFF_OVERLAY, sizeof value);
}
