/* extras.h - see extras.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_EXTRAS_H
#define NG_LOADER_EXTRAS_H

#include <stddef.h>

#include "../common/ng_switch.h"
#include "inject.h"
#include "preset.h"
#include "sensors.h"

/* the console model the presets are read with (NG_MODEL_*): this game start's once its launch stop decided it, else
 * the console as known (state/console.txt) */
int ng_extras_model(void);

struct ng_start_made;

/* At the launch stop, with the game there: what this start is made for (loader/screen.c ng_start_decide), from `now`
 * (the model by the direct memory the loader reads there, NG_MODEL_UNKNOWN when not plausible) and `told` (the game's
 * "is a PS5 Pro" check answers "no" already: the base PS5's side). Keeps state/console.txt (ng_console_decide).
 * Returns the setting `mode` as read with that model */
int ng_extras_launch_start(struct ng_start_made *m, struct ng_cfg *made, const char *settings_path, int now, int told,
                           int screen);

/* The game's "is a PS5 Pro" check as read after the launch stop (ng_inject_result told_now): ng_console_seen */
int ng_extras_told_seen(int told);

/* A new game start: the model is the console as known again until its launch stop */
void ng_extras_new_start(void);

/* After NG's launch hook went into a game that starts now (not one that ran already): ps5-mvfg's Upscaling page at a
 * start, live_taa, live_render and live_output as loader/live.c ng_live_start says */
void ng_extras_launched(void);

/* Twice a second while the core stays (r, s and cfg given), and about once a second while the loader waits for a
 * game (all NULL): the hitch ring, the sensor history, a report when one is asked for (Write Report turned On, or the
 * file /data/ps5-fg-ng/report): a black box line, and a notification with its number when it was written */
void ng_extras_tick(const struct ng_inject_result *r, const struct ng_sensors *s, const struct ng_cfg *cfg);

/* report.zip with the settings `cfg`: NG_REPORT_ASKED from the tick above; by itself at the end of a start (loader/
 * main.c; which starts and `kind`: loader/life.c ng_life_report_due), and for NG_REPORT_PROBLEM why (report.txt says
 * so; loader/report.c decides which bundle stays as report-prev.zip). Returns 0, or -1 with the last bundle left as it
 * was */
int ng_extras_report(const struct ng_cfg *cfg, int kind, const char *why);
/* the build report.txt names ("1.0.0-beta5, release build"), once at the loader's start */
void ng_extras_build(const char *build);

/* the last report's status line (report=...), "" before the first */
const char *ng_extras_report_said(void);

/* the extras' lines for status.txt: preset, hitches, heat, the last report; returns the length written (< cap) */
int ng_extras_status(char *out, size_t cap);

#endif
