/* timeline.h - see timeline.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_TIMELINE_H
#define NG_LOADER_TIMELINE_H

#include <stddef.h>

#include "../common/ng_inject.h"
#include "sensors.h"

#define NG_TL_LINES    600u   /* minutes kept for a game: ten hours, as ps5-mvfg's TL_MAX_LINES */
#define NG_TL_EVERY_MS 60000  /* one line a minute */

/* a new game: the lines of the game before go */
void ng_timeline_begin(void);

/* the loader's tick (twice a second): s = the core's block as last read, sn = the last sensor sample, now_ms = a clock
 * that does not go back. Once a minute it keeps one line; nothing else, and nothing written to a file */
void ng_timeline_take(const struct ng_shared *s, const struct ng_sensors *sn, long long now_ms);

/* timeline.txt for report.zip: its head and every line kept. The length, or -1 when no line was kept */
int ng_timeline_text(char *out, size_t cap);

#endif
