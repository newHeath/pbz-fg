/* extras.c - the loader's extras from ps5-mvfg that need no hook in the game: the hitch recorder (loader/hitch.c),
 * the presets (loader/preset.c), the tester's report and the heat warning (loader/report.c), the report's timeline
 * (loader/timeline.c). This file only joins them to the loader's loop (main.c calls the three functions of extras.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../common/ng_game.h"
#include "blackbox.h"
#include "extras.h"
#include "gametab.h"
#include "hitch.h"
#include "life.h"
#include "live.h"
#include "patch.h"
#include "report.h"
#include "screen.h"
#include "timeline.h"
#include "web.h"

int64_t sceKernelGetDirectMemorySize(void);

#define NG_DIR       "/data/ps5-fg-ng"
#define NG_SETTINGS_PATH NG_DIR "/settings.txt"
#define NG_CONSOLE_PATH NG_DIR "/state/console.txt" /* "pro" or "base": the console, once known (loader/screen.c) */

static int in_game;
static long long sampled_at;
static const struct ng_game *game_seen;
static char report_said[160];
static struct ng_console_start console; /* this game start's, decided at its launch stop (ng_extras_launch_start) */
static struct ng_cfg launch_cfg;        /* the settings this game start ran with, read at its launch stop (valid while
                                         * console.decided) */
static int known = NG_MODEL_UNKNOWN; /* the console as known in this loader's life */

int ng_extras_model(void)
{
    /* At a game's launch stop the model is read with the game there and decided for that start (loader/screen.c
     * ng_console_decide): the presets of that start follow it while the game runs. Else (no game yet, or a start NG
     * made no launch in) the console as known: this process's reading when it is plausible, which before a game runs
     * it is not (seen 2026-12-09), else state/console.txt. Asked again while it is not known */
    if (console.decided)
        return console.start;
    if (known == NG_MODEL_UNKNOWN) {
        known = ng_patch_model((long long)sceKernelGetDirectMemorySize());
        if (known == NG_MODEL_UNKNOWN)
            known = ng_console_read(NG_CONSOLE_PATH);
        else
            (void)ng_console_keep(NG_CONSOLE_PATH, known); /* not kept: asked again at the next loader start */
    }
    return known;
}

int ng_extras_launch_start(struct ng_start_made *m, struct ng_cfg *made, const char *settings_path, int now, int told,
                           int screen)
{
    const int mode = ng_start_decide(m, made, &console, NG_CONSOLE_PATH, settings_path, now, told, screen);
    launch_cfg = *m->cfg;
    if (console.model != NG_MODEL_UNKNOWN)
        known = console.model;
    return mode;
}

int ng_extras_told_seen(int told)
{
    return ng_console_seen(&console, told);
}

void ng_extras_new_start(void)
{
    console.decided = 0; /* the console as known, until this start's launch stop decides */
}

static int settings_now(struct ng_cfg *cfg);

void ng_extras_launched(void)
{
    /* ps5-mvfg's Upscaling page at a game's start: native unless kept (loader/live.c). His Pro started on the game's
     * TAA (upscaler 4) is switched to live_taa=1 at 720p: left out until a console run proves the live render */
    struct ng_cfg c;
    if (settings_now(&c) == 0)
        ng_live_start(&c, NG_SETTINGS_PATH);
}

/* the settings file as it is now, the preset applied (the defaults when there is none): for the report and for Write
 * Report while no game runs */
static int settings_now(struct ng_cfg *cfg)
{
    return ng_settings_load(NG_SETTINGS_PATH, cfg, ng_extras_model()) < 0 ? -1 : 0;
}

static int report_seen = -1; /* the setting report at the last tick (report.h ng_report_turned_on) */

int ng_extras_report(const struct ng_cfg *cfg, int kind, const char *why)
{
    static char head[4096];
    const int model = ng_extras_model();
    int n = snprintf(head, sizeof head, "console: %s (direct memory %lld MiB)%s\n",
                     model == NG_MODEL_PRO ? "PS5 Pro" : model == NG_MODEL_BASE ? "base PS5" : "not known",
                     (long long)sceKernelGetDirectMemorySize() >> 20,
                     console.decided && console.told ? ", the base PS5's side: the game was told base PS5 by another tool" : "");
    for (unsigned i = 0; i < ng_game_count; i++)
        if (!game_seen || ng_games[i] == game_seen)
            n += snprintf(head + n, sizeof head - (size_t)n, "game profile: %s %s, game version %s%s\n", ng_games[i]->name,
                          ng_games[i]->title_id, ng_games[i]->version,
                          game_seen ? " (found in this run)" : " (NG knows it; no game seen in this run yet)");
    /* the settings this start ran with (its launch stop's), and what changed in settings.txt since: a row that acts
     * only at the next start, changed during the game, did not act in it */
    if (n > 0 && (size_t)n < sizeof head)
        n += ng_report_settings(head + n, sizeof head - (size_t)n, console.decided ? &launch_cfg : NULL, cfg);
    if (n > 0 && (size_t)n < sizeof head)
        n += ng_extras_status(head + n, sizeof head - (size_t)n);
    const struct ng_report_in in = { NG_DIR, NG_PATCH_XML_DIR, NG_PATCH_PSP_FILE, head, kind, why };
    return ng_report_write(&in, report_said, sizeof report_said);
}

const char *ng_extras_report_said(void)
{
    return report_said;
}

void ng_extras_tick(const struct ng_inject_result *r, const struct ng_sensors *s, const struct ng_cfg *cfg)
{
    ng_preset_output_hdr(r && r->shared.hdr_on); /* the presets follow the output (loader/preset.c) */
    if (!r)
        in_game = 0;
    else {
        if (!in_game) {
            ng_hitch_begin(NG_HITCH_PATH, NG_HITCH_PREV_PATH);
            ng_heat_begin();
            ng_timeline_begin();
            in_game = 1;
        }
        ng_hitch_take(&r->hitch, NG_HITCH_PATH, NG_HITCH_PREV_PATH);
        struct timespec mono;
        clock_gettime(CLOCK_MONOTONIC, &mono);
        ng_timeline_take(&r->shared, s, (long long)mono.tv_sec * 1000 + mono.tv_nsec / 1000000);
        if (r->game)
            game_seen = r->game;
    }
    const long long now = (long long)time(NULL);
    if (s && now != sampled_at) {
        ng_report_sample(s, now);
        sampled_at = now;
    }
    /* a report asked for: the file /data/ps5-fg-ng/report (removed), or Write Report turned On (the setting stays) */
    struct ng_cfg idle;
    int read = 1;
    if (!cfg) {
        read = settings_now(&idle) == 0; /* not read: the defaults, for the report file's bundle */
        cfg = &idle;
    }
    const int by_file = unlink(NG_REPORT_REQUEST) == 0 || rmdir(NG_REPORT_REQUEST) == 0;
    /* Write Report turned Off and On in the menu counts also when the row was On again before the setting followed the
     * Off (loader/gametab.h ng_gametab_turned_on: a menu change reaches the settings at its second equal read) */
    /* ... and Off and On on the settings page inside one tick (loader/web.h): asked every tick, so an Off this tick's
     * read sees is not counted twice */
    const int menu_on = ng_gametab_turned_on("report") | ng_web_report_asked();
    if (!ng_report_turned_on(&report_seen, read ? NG_SW(cfg, report) : -1, menu_on) && !by_file)
        return;
    const char *const asked = by_file ? "the file /data/ps5-fg-ng/report"
                                      : "Write Report turned On (Tools in FGNG's tab of the game's Settings, or the "
                                        "settings page)";
    char note[200];
    if (ng_extras_report(cfg, NG_REPORT_ASKED, asked) == 0 && ng_report_note(note, sizeof note) > 0) {
        ng_bb("report asked for (%s): number %u written", by_file ? "the report file" : "Write Report turned On",
              ng_report_number());
        ng_note(NG_NOTE_ALWAYS, "%s", note);
    } else {
        ng_bb("report asked for (%s): %.*s", by_file ? "the report file" : "Write Report turned On",
              (int)strcspn(report_said, "\n"), report_said);
    }
}

void ng_extras_build(const char *build)
{
    ng_report_build(build);
}

/* a part's length kept inside cap: a part cut short by snprintf returns more than it wrote */
static int add(int n, int part, size_t cap)
{
    if (part < 0)
        part = 0;
    return (size_t)n + (size_t)part >= cap ? (int)cap - 1 : n + part;
}

int ng_extras_status(char *out, size_t cap)
{
    if (!console.decided)
        console.model = ng_extras_model();
    int n = add(0, ng_console_status(out, cap, &console), cap);
    n = add(n, ng_preset_status(out + n, cap - (size_t)n), cap);
    n = add(n, ng_settings_file_status(out + n, cap - (size_t)n), cap);
    n = add(n, ng_hitch_status(out + n, cap - (size_t)n), cap);
    n = add(n, ng_heat_status(out + n, cap - (size_t)n), cap);
    n = add(n, ng_live_status(out + n, cap - (size_t)n), cap);
    if (report_said[0] && (size_t)n + strlen(report_said) < cap)
        n += snprintf(out + n, cap - (size_t)n, "%s", report_said);
    return n;
}
