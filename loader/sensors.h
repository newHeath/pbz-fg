/* loader/sensors.h - the console's own readings, for the stats on screen and the status file.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NG_SENSORS_H
#define NG_SENSORS_H

struct ng_sensors {
    int cpu_c;    /* CPU temperature, degrees C */
    int soc_c;    /* SoC (GPU side) temperature, degrees C */
    int fan_pct;  /* fan duty, percent of full (not a speed) */
    int cpu_pct;  /* CPU use over all cores, percent */
    int gpu_mhz;  /* GPU clock */
    int power_w;  /* SoC power, watts */
};                /* -1 = the console did not say */

/* Once, before the first sample: finds the system calls. */
void ng_sensors_start(void);

/* One sample. Call it about once a second: CPU use is the share since the call before; after a pause in the calls
 * (more than 5 s: the time between two games) it is -1 once. */
void ng_sensors_sample(struct ng_sensors *out);

#endif
