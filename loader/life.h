/* life.h - the resident loader's life between game starts: one loader at a time, which starts it leaves alone, the
 * skip after a start that went wrong, the system's notifications, the status of the game before.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ps5-mvfg's methods (Sword: native/one/ps5fg.c and locks.inc, native/auto/ps5fg_auto.c), in one place:
 *   one loader         the lock "<pid> <start time>" (a pid counts only while it runs and started then) and the process
 *                      name. A newer loader replaces an older one while no game runs (the older one sees a lock that
 *                      is not its own and ends; a verified one that does not is ended); with a game running it refuses.
 *                      A loader built before int3 has neither: with no lock and no name found, the stop file is made
 *                      once and waited on (not ps5-mvfg's; life.c older_ended)
 *   left alone         auto_launch = 0 (ps5-mvfg's Auto-launch OFF, here for one start: set back to 1 in settings.txt
 *                      at that start), ps5-mvfg running (it hooks the same start), and the one start after a start
 *                      that went wrong (ps5-mvfg's GUARD): nothing is written into the game
 *   skip marker        state/unhealthy: made before NG writes into a start, removed once NG_HEALTHY_FLIPS frames
 *                      were shown or the start ended well; still there at the next start (the loader or the console
 *                      went down meanwhile, or the start went wrong) = that start is left alone, the next one tries
 *   notifications      the system's pop-up, as ps5-mvfg sends them; a text already shown within NG_NOTE_REPEAT_S is
 *                      not shown again, and at most NG_NOTE_BURST within NG_NOTE_WINDOW_S
 *   status-prev.txt    status.txt of the game before, kept when a new game's status begins
 * The system calls come through struct ng_life_os (loader/main.c), so tests/host/life_test.c runs all of it on the PC.
 */
#ifndef NG_LOADER_LIFE_H
#define NG_LOADER_LIFE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../common/ng_game.h"
#include "report.h"

struct ng_cfg;

#define NG_PROC_NAME      "ps5-fg-ng.elf"  /* this loader's name in the system's list (a payload manager shows it) */
#define NG_LIFE_LOCK      "state/loader.pid"
#define NG_LIFE_UNHEALTHY "state/unhealthy"
#define NG_LIFE_STOP      "stop"           /* the stop file: every loader ends on it, also one built before int3 */
#define NG_LIFE_OLD_WAIT_MS      8000u     /* how long a loader built before int3 gets to take the stop file (it sleeps 5 s after a game) */
#define NG_LIFE_OLD_GAME_WAIT_MS 60000u    /* the same with a game running (it may be in that game's start) */
#define NG_LIFE_OLD_END_MS       10000u    /* then: its core out of a running game, its files written */
#define NG_HEALTHY_FLIPS  300u             /* frames shown that make a start a good one (ps5-mvfg HEALTHY_GEN) */
#define NG_DEBUGGER_PORT  744              /* ps5debug's port (ps5-mvfg DBG_PORT) */
#define NG_NOTE_REPEAT_S  300
#define NG_NOTE_WINDOW_S  30
#define NG_NOTE_BURST     3
/* ps5-mvfg's own processes and lock files (its folder given to ng_life_init) */
#define NG_MVFG_NAME      "ps5-mvfg.elf"
#define NG_MVFG_AUTO_NAME "auto-ps5-mvfg.elf"

struct ng_life_os {
    long long (*now)(void);                       /* seconds, on a clock that does not go back */
    void (*nap)(unsigned ms);
    long long (*proc_start)(pid_t pid);           /* when the process started, -1 = no such process */
    int (*named)(const char *name, int end_them); /* other processes of this name (16 characters), ended when asked */
    int (*end)(pid_t pid);                        /* end a process; 0 = done */
    pid_t (*game)(void);                          /* a supported game's process, 0 = none */
    void (*send)(const char *text);               /* the system's notification */
    /* the loader's rights (the debugger's authid and caps, loader/inject.c), taken by ng_life_init before any look at
     * another process: ps5-mvfg raises them before its find_game, kill_named and locks (ps5fg.c raise_rights). Without
     * them the game's process may not be seen, and an older loader that is in a running game would be ended */
    void (*rights)(void);
};

/* dir: NG's folder (it makes dir/state); settings: NG's settings file (loader/preset.c), where ng_life_start sets
 * auto_launch back to 1; mvfg_dir: ps5-mvfg's folder, for its lock files; version for the texts */
void ng_life_init(const char *dir, const char *settings, const char *mvfg_dir, const struct ng_life_os *os, pid_t self,
                  const char *version);

/* --- one loader --- */
/* At the loader's start: 1 = this loader is the one (an older one replaced, if any), 0 = refused (notified). With no
 * lock and no loader by name, the stop file is made once for a loader built before int3 (life.c older_ended) */
int ng_life_take(void);
/* 1 when a newer loader took the lock: this one ends (asked while it waits) */
int ng_life_replaced(void);
/* at the end: the lock goes when it is this loader's */
void ng_life_drop(void);

/* --- game starts --- */
enum ng_life_go {
    NG_LIFE_GO,           /* NG goes in; the skip marker is made */
    NG_LIFE_LEFT_SETTING, /* auto_launch = 0: for this start only (set back to 1); a skip marker goes with it */
    NG_LIFE_LEFT_MVFG,    /* ps5-mvfg runs; a skip marker goes with it */
    NG_LIFE_LEFT_SKIP,    /* the start before went wrong: this one is left alone, the marker removed */
};
/* A game is starting and nothing is written yet: what to do. Each "left" is notified; `why` gets the sentence.
 * auto_launch = 0 leaves this start alone and is set back to 1 in settings.txt (ng_settings_once: when the file cannot
 * be written, one start is left alone for that file and the next goes in, while this loader runs). taken_over: not a
 * start but a game NG launched, found running by a loader sent again: auto_launch, which is for the next start, is not
 * looked at (ps5-mvfg and the skip marker are) */
int ng_life_start(const struct ng_cfg *cfg, int taken_over, char *why, size_t cap);
/* The core goes into the game only after NG's own launch: a fresh start, or NG's launch block an earlier loader left
 * (launch_code NG_INJ_OK). A game past its start (NG_INJ_TOO_LATE), a start left alone or refused gets nothing
 * written: without NG's launch block the core cannot show a frame of its own anyway */
int ng_life_core_may_go(int launch_code);
/* 1 = a start that ended without NG and is told so (loader/main.c say_why): refused at the launch (NG_INJ_TOO_LATE,
 * NG_INJ_BUSY, NG_INJ_NO_ROOM, ...), or launched and the core did not start (code not OK, the game still there, no
 * stop file). Not a start with no game, a game gone, or one left alone (that one said its own) */
int ng_life_refused(int launch_code, int code, int stop_asked);
/* What report.zip is written for by itself at this start's end (loader/report.c), while Write Report is On (`on`, the
 * setting report as settings.txt has it at the start's end). Off: NG_REPORT_NONE, nothing at all (the report file
 * still asks for one).
 * NG_REPORT_PROBLEM: refused (ng_life_refused), went wrong (ng_life_unhealthy: went_wrong), or left alone:
 * - because ps5-mvfg runs (NG_LIFE_LEFT_MVFG), at the first such start of this loader's life only (`mvfg_before`: such
 *   starts before this one), not again at every game start while it runs;
 * - because the start before went wrong (NG_LIFE_LEFT_SKIP), at this loader's first start only (`starts_before`: its
 *   game starts before this one). There the marker is from a loader or console that went down (a crash found at the
 *   next start), or from a start under the loader before, whose own report becomes report-prev.zip. Later in the same
 *   loader's life the start that went wrong wrote its report already.
 * NG_REPORT_ENDED: every other start NG's launch went into (NG_INJ_OK), at its end: the game closed, or the stop file.
 * NG_REPORT_NONE for the rest: auto_launch = 0 (the player's choice), a start with no game, and a game that was already
 * running when the loader came (NG_INJ_TOO_LATE, `hooked` 0: NG wrote nothing) */
int ng_life_report_due(int on, int launch_code, int code, int hooked, int stop_asked, int left_go, int went_wrong,
                       unsigned starts_before, unsigned mvfg_before);
/* 1 = FGNG's tab in a game whose core did not start or ended follows settings.txt until the game closes
 * (loader/main.c wait_closed): the rows were added at this start (`added`: loader/gametab.c ng_gametab_added), and NG
 * did not leave the start alone (a game left alone is not written to, as its pause image's hook) */
int ng_life_tab_follows(int launch_code, int added);
/* while the core stays: the frames NG showed so far (show_flips), and the game's frames that passed the core
 * (game_flips). At NG_HEALTHY_FLIPS the marker goes; the first good start of this loader's life is notified. With frame
 * generation switched off (enabled = 0) NG shows no frame of its own, so the game's frames count: ps5-mvfg's launcher
 * judges such a session by real frames (ps5fg_auto.c: run_flips with gens0), not as a start that went wrong.
 * The notification names `cfg`'s generator.
 * `also`: sentences added to it ("" or NULL: none) */
void ng_life_shown(unsigned long long show_flips, unsigned long long game_flips, const struct ng_cfg *cfg,
                   const char *also);
/* 1 = ng_life_shown with these counts sends the notification now: the loader makes its `also` only then */
int ng_life_note_due(unsigned long long show_flips, unsigned long long game_flips, const struct ng_cfg *cfg);
/* 1 = a start that went wrong (the next one is left alone): the core went in and failed (core_failed), or was stopped
 * not cleanly, or its run ended before NG_HEALTHY_FLIPS shown frames (and before ng_life_shown found it good): the
 * game closed, or the core went out while the game ran on (a stage that did not fit or was refused); or,
 * without the core, the game ended (game_ended) in a start where NG's launch writes went in (launch_wrote) */
int ng_life_unhealthy(int core_in, int core_failed, unsigned long long show_flips, int stop_asked, int stopped_clean,
                      int launch_wrote, int game_ended);
/* the skip marker ng_life_start made, and its rename, put on the disk (fsync of it and of its directory). Called by
 * the launch with the game held stopped, before its first write: a console lost in that stop or after it keeps the
 * marker. 1 = synced now, 0 = nothing to do, -1 = it failed */
int ng_life_sync(void);
/* the start is over: the marker made again (with why) when it went wrong, else removed; on the disk before it returns */
void ng_life_end(int unhealthy, const char *why);

/* --- the other mods --- */
/* other processes of ps5-mvfg, by name or by a live lock of its own; 0 = none. ng_life_start's text names the first
 * found (its process name, or the pid of its lock) */
int ng_life_mvfg_running(void);
/* [at, at + bytes) of the game: 1 = all zero, 0 = a byte in use (*first, if given: its offset from at), -1 = a read
 * failed (not "in use": nothing is known of it) */
int ng_life_zero(pid_t pid, uint64_t at, uint32_t bytes, int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n),
                 uint32_t *first);
/* the refusal when the game's spare data is not free (under 160 bytes, struct ng_inject_result why): `state` -1 or 0
 * from ng_life_zero, `addr` the image offset of the first byte in use, `mod` a mod ng_life_mark named (NULL = none),
 * `after_launch` 1 at the probe (NG's launch found that data zero: bytes there now came after it) */
void ng_life_spare_why(int state, uint32_t addr, const char *mod, int after_launch, char *why, size_t cap);
/* the first of the game's marks (struct ng_game marks) that its memory holds: the mod's name, or NULL */
const char *ng_life_mark(const struct ng_game *game, pid_t pid, uint64_t base,
                         int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n));

/* --- notifications --- */
enum { NG_NOTE_INFO, NG_NOTE_ALWAYS }; /* INFO: not shown with ng_life_quiet(1) (intro = 0, a debug build's switch);
                                        * refusals are ALWAYS */
void ng_note(int kind, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void ng_life_quiet(int quiet);

/* --- status --- */
/* status.txt is moved to status-prev.txt unless it is only a waiting status, one of a start left alone, or one that
 * names no game (game=none). 1 = moved */
int ng_life_keep_prev(void);
/* port taken by another process (tested by binding it, as ps5-mvfg: the debugger never sees NG) */
int ng_life_port_taken(int port);
void ng_life_debugger(int waited_s); /* for the status: NG waited this long for a debugger's tool (-1: no debugger) */
/* the loader's lines for status.txt; returns the length written (< cap) */
int ng_life_status(char *out, size_t cap);

/* --- the waits after the launch, while the core is in early for the logo ---
 * After its launch the game first shows a black screen (the intro skipped: skip_intro). Frame generation goes in only
 * after the waits: 10 s for the game to link the rest of its imports and begin to draw, then, while a debugger payload
 * runs (ps5debug's port taken), the setting debugger_wait (ps5-mvfg's DBG_WAIT_S: such a tool writes into the game when
 * its world appears, and his module's memory, shaders and hooks at that moment crashed the game). With intro=1 the core
 * goes in as soon as the game's flip is linked, draws only the logo, and frame generation waits (struct ng_shared
 * fg_hold) for the end of these same waits, counted from the launch's end (loader/main.c) */
#define NG_LIFE_DRAW_WAIT_MS 10000
enum { NG_HOLD_DRAW, NG_HOLD_DEBUGGER, NG_HOLD_OVER };
enum { NG_EARLY_NOT_ASKED, NG_EARLY_OFF, NG_EARLY_NOT_FRESH, NG_EARLY_UNLINKED, NG_EARLY_IN, NG_EARLY_ENDED, NG_EARLY_STOPPED,
       NG_EARLY_NOT_IN };
struct ng_life_hold {
    long long t0_ms;    /* the launch's end */
    long long until_ms; /* the end of the wait going on */
    int stage;          /* NG_HOLD_* */
    int debugger_s;     /* -1 = no debugger payload seen at the end of the 10 s, else the seconds waited for it */
    int early;          /* NG_EARLY_*: what the core did */
    long long in_ms;    /* after t0: the core's hook went in early (-1 = not) */
    long long free_ms;  /* after t0: frame generation was let come (-1 = not) */
    char why[160];      /* NG_EARLY_NOT_IN: why the core did not go in (the probe's answer) */
};
void ng_life_hold_begin(struct ng_life_hold *h, long long now_ms);
/* once in a while (the loader's 500 ms): 0 = waiting, 1 = the waits are over, 2 = a debugger payload runs: waiting
 * h->debugger_s more seconds from now (ng_life_debugger told). taken: ng_life_port_taken, asked once at the end of the
 * 10 s; debugger_s: the setting debugger_wait */
int ng_life_hold_step(struct ng_life_hold *h, long long now_ms, int (*taken)(int port), int debugger_s);
/* status.txt: the line core_early=. Returns the length written (< cap) */
int ng_life_hold_status(char *out, size_t cap, const struct ng_life_hold *h);

/* --- the game before, still in the system's list after it closed ---
 * The loader waits up to 3 s after a game closed for its process to leave the system's list (loader/main.c wait_left).
 * One still listed then is followed: the system may not start the game again until it has gone, which is its state, not
 * NG's. status.txt last_game_closing= says so while it lasts, then that it left; one notification a game, at the next
 * start seen or 10 s after the close */
enum { NG_CLOSING_NONE, NG_CLOSING_STILL, NG_CLOSING_LEFT };
/* the process still listed (pid 0: none, the text cleared), when it started, and when the game closed */
void ng_life_closing_begin(pid_t pid, long long start, long long closed_ms);
/* once in a while, and at a game start (at_start): 1 when its state changed (to still closing, or to left), so that a
 * status that shows it is written anew */
int ng_life_closing_check(long long now_ms, int at_start);
/* status.txt last_game_closing= ("" = nothing to say) */
const char *ng_life_closing(void);

/* --- status.txt while the loader waits for a game (loader/main.c waiting) ---
 * The wait calls ng_life_wait_status_due about once a second, with the status as it would be written now: 1 = write
 * it. It is due while this wait has not written one yet (a write that failed is tried again at the next call), when
 * `closing_changed` (the game before's close changed), and when it differs from the text last written and that write
 * was NG_LIFE_WAIT_STATUS_MS ago or more: what it reports (the settings page's requests and settings set, a report
 * written) is never older than that in the file, and an idle loader writes nothing and wakes no more often.
 * ng_life_wait_status_written: the text asked about last is in the file. ng_life_wait_status_new: a game started, the
 * next wait writes its status at its first call */
#define NG_LIFE_WAIT_STATUS_MS 3000
int ng_life_wait_status_due(const char *text, size_t n, long long now_ms, int closing_changed);
void ng_life_wait_status_written(long long now_ms);
void ng_life_wait_status_new(void);

/* host tests */
void ng_life_reset(void);

#endif
