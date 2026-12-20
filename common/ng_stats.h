/* ng_stats.h - the console's readings the stats block on screen prints (setting `fps_counter` 2 and 3).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader samples them once a second (loader/sensors.c: the game's process may not make these calls) and writes
 * them into struct ng_text (common/ng_text.h); the core prints them in the layout of ps5-mvfg's stats overlay
 * (menu_draw.h md_render_stats, by Sword). A value below 0 is not known and is printed as "--"; so is everything
 * while `seq` is 0 (nothing written yet: the block starts zeroed). All fields: L, written by the loader.
 */
#ifndef NG_STATS_H
#define NG_STATS_H

#include <stdint.h>

struct ng_stats {
    volatile uint32_t seq;     /* rises with each sample; 0 = none yet */
    volatile int32_t cpu_c;    /* CPU temperature, degrees C */
    volatile int32_t soc_c;    /* SoC (GPU side) temperature, degrees C */
    volatile int32_t fan_pct;  /* fan duty, percent */
    volatile int32_t cpu_pct;  /* CPU use over all cores, percent */
    volatile int32_t gpu_mhz;  /* GPU clock */
    volatile int32_t power_w;  /* SoC power, watts */
};

/* the colours of a reading (ps5-mvfg's md_level_col): warm from the first value, hot from the second */
#define NG_STATS_TEMP_WARM 70
#define NG_STATS_TEMP_HOT  85
#define NG_STATS_FAN_WARM  70
#define NG_STATS_FAN_HOT   90

#endif
