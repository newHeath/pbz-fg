/* report.h - see report.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_REPORT_H
#define NG_LOADER_REPORT_H

#include <stddef.h>

#include "sensors.h"

#define NG_REPORT_REQUEST  "/data/ps5-fg-ng/report"   /* a file (or folder) the user makes: one report, then it is removed
                                                       * (also with Write Report Off) */
#define NG_REPORT_SAMPLES  600                        /* sensor samples kept: 10 minutes, one a second */
#define NG_REPORT_MAX_FILE (2u << 20)                 /* one file in the bundle: a longer one gives its last 2 MiB */
#define NG_REPORT_MAX_ALL  (16u << 20)                /* the whole bundle */
#define NG_HEAT_WARN_C     85                         /* the stats' red (ps5-mvfg md_level_col: 70 warm, 85 hot) */

/* one sensor sample (about once a second while the core stays); t = seconds of the console's clock */
void ng_report_sample(const struct ng_sensors *s, long long t);

/* a new game: the hottest values start again (the samples stay) */
void ng_heat_begin(void);

/* the status line when the console runs hot now or ran hot this game; 0 (nothing written) otherwise. NG changes
 * nothing for it: ps5-mvfg has no guard either, only the colours of its stats */
int ng_heat_status(char *out, size_t cap);

/* what a bundle is written for (report.txt's third line, "asked: ..."). NG_REPORT_NONE: no bundle (none due, or no
 * report.zip there) */
enum { NG_REPORT_NONE, NG_REPORT_ASKED, NG_REPORT_PROBLEM, NG_REPORT_ENDED };

struct ng_report_in {
    const char *dir;       /* NG's folder: the files are taken from here and the bundle is written here */
    const char *xml_dir;   /* the players' XML patch files: names and sizes only */
    const char *psp_file;  /* the PS Patch System's file: its size only */
    const char *head;      /* lines the caller knows (console, game profile, preset, hitches), each ending in \n */
    int kind;              /* NG_REPORT_ASKED: Write Report turned On, or the report file (`why` says which). Written by
                            * itself (Write Report On): NG_REPORT_PROBLEM at a start that was refused or went wrong, `why`
                            * says how; NG_REPORT_ENDED at the end of a start NG went into that went well */
    const char *why;
};

/* report.zip in in->dir: report.txt, sensors.txt and NG's own files. The one before becomes report-prev.zip, except
 * that a bundle of a start that went well (NG_REPORT_ENDED) never pushes a bundle of a problem, or one asked for, out
 * of report-prev.zip: with such a one there, a report.zip of a start that went well is replaced in place, whatever the
 * new bundle is. So the last report of a start that went wrong stays through any number of good starts after it, and
 * through a report asked for after them; with none there the two last games are kept. Returns 0, or -1 with the last bundle left as it was. `said`: one line for status.txt about the
 * result */
int ng_report_write(const struct ng_report_in *in, char *said, size_t said_cap);

/* Write Report turned On (the setting report 0, now 1): 1 = a report now, asked for. `seen` keeps the value of the
 * last call: -1 before the first, so a setting found On when the loader starts asks for nothing. `now` -1: the settings
 * could not be read, `seen` stays (the defaults in their place would turn a Write Report Off On). `menu_on` 1: the game's
 * menu showed the row turned Off and On since the last call (loader/gametab.h ng_gametab_turned_on), also when the
 * setting never followed the Off (a menu change reaches the settings at its second equal read): a report now, and the
 * setting's On that may follow at the next call asks for none more */
int ng_report_turned_on(int *seen, int now, int menu_on);

/* the build named in report.txt ("1.0.0-beta5, release build") */
void ng_report_build(const char *build);

/* the notification for the last report written: "report.zip number N was written (time) ...". 0 = none written yet */
int ng_report_note(char *out, size_t cap);

/* the last report's number (report.txt's "report number:"), 0 = none written in this loader's life */
unsigned ng_report_number(void);

struct ng_cfg;

/* report.txt's settings lines: those not at their default ("settings not at their default:", the line the support bot
 * reads) as the game start ran with them (`ran`, read at its launch stop; NULL: no launch stop at this start, `now` is
 * shown), then what changed since that launch (`now`: settings.txt at the last read), the rows that act only at the next
 * start apart. Returns the length written (< cap) */
int ng_report_settings(char *out, size_t cap, const struct ng_cfg *ran, const struct ng_cfg *now);

#endif
