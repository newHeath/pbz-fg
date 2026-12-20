/* inject.h - see inject.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_INJECT_H
#define NG_LOADER_INJECT_H

#include <sys/types.h>

#include "../common/ng_game.h"
#include "../common/ng_inject.h"
#include "../common/ng_launch.h"
#include "../common/ng_apply.h"
#include "../common/ng_pad.h"
#include "../common/ng_hitch.h"
#include "../common/ng_pace.h"
#include "../common/ng_ui.h"
#include "../common/ng_text.h"
#include "../common/ng_webqr.h"

#define NG_CAPTURE_PATH "/data/ps5-fg-ng/capture.raw"

/* The loader's two long waits (for a game to start; between two looks at the core while it stays in the game): what
 * the loader does in place of each sleep there, for `ms` (loader/web.c serves the settings page). NULL = it sleeps.
 * Not asked in the stops of the game's start, nor while the core is handed over: those keep their plain sleeps */
extern void (*ng_inject_idle)(unsigned ms);
/* The settings page's address for the screen (common/ng_webqr.h, the setting web_qr), as the loader has it now: it
 * goes into the game with the settings while the core stays, when it changed. All zero = none */
extern struct ng_webqr ng_webqr_block;

enum ng_inject_code {
    NG_INJ_OK,            /* the core ran; the probe's numbers are in `shared` */
    NG_INJ_NO_GAME,       /* nothing was touched */
    NG_INJ_OTHER_VERSION, /* nothing was touched */
    NG_INJ_BUSY,          /* nothing was touched */
    NG_INJ_NO_ROOM,       /* nothing was touched */
    NG_INJ_NO_SYMBOL,     /* nothing was touched */
    NG_INJ_INTERNAL,      /* nothing was touched */
    NG_INJ_WRITE,         /* a write failed; the flip slot was not changed */
    NG_INJ_CORE,          /* the stub or the core stopped; the hook was taken out */
    NG_INJ_GAME_GONE,     /* the game ended meanwhile */
    NG_INJ_TOO_LATE,      /* launch only: the game was already running (nothing was touched), or registered before the
                           * hook was in */
    NG_INJ_LEFT,          /* launch only: the loader chose to leave this start alone (loader/life.c); nothing was touched */
};

struct ng_inject_result {
    const struct ng_game *game; /* the profile that matched, or NULL */
    char why[160];              /* one sentence for the status file when the code is not OK */
    int stopped_clean;          /* 1 = the stub answered the stop request */
    int hooked;                 /* 1 = the flip slot still points at the stub (taking it out failed) */
    int core_in;                /* 1 = the flip slot was set: NG's core went into the game (stays 1 after the end) */
    uint64_t stub_at;
    struct ng_shared shared;    /* the last copy read from the game */
    /* the game's upscaler as found, addresses from the game's base: the object in use, its table, the table's
     * apply entry; which = index into the profile's upscalers when all three are as the profile says, else -1 */
    uint64_t upscaler_object, upscaler_table, upscaler_apply;
    int upscaler_which;
    int apply_hooked;           /* 1 = the upscaler's table entry points at NG's blob (0 again after the end) */
    int live;                   /* 1 = the live render can be used in this run (loader/live.c) */
    struct ng_apply apply;      /* the last copy read from the game */
    int pad_hooked;             /* 1 = the game's controller read points at NG's blob, for Anti-Lag (0 again after the end) */
    int early;                  /* 1 = the core went in with frame generation held (`held`), for the intro's logo */
    int early_free;             /* 1 = then frame generation was let come */
    int told_now;               /* the game's "is a PS5 Pro" check in the probe's stops: 1 = it answers "no" (another
                                 * tool's write, loader/screen.c ng_console_told_base), 0 = not, -1 = not read */
    int place_lost;             /* 1 = then the place held for the upscaler's and the controller's blobs was another
                                 * tool's (written meanwhile): neither went in (loader/place.h) */
    char pad_why[64];           /* why it does not ("" = it does) */
    struct ng_pad pad;          /* the last copy read from the game */
    unsigned captures;          /* debug build: working pictures written to NG_CAPTURE_PATH so far */
    int ui_on;                  /* 1 = the game has a UI layer and the loader looks for it (loader/uiscan.c) */
    struct ng_ui ui;            /* the last copy read from the game */
    struct ng_text text;        /* the last copy of the text layer's block read from the game (magic 0: none) */
    struct ng_hitch hitch;      /* the last copy read from the game (loader/hitch.c) */
    struct ng_pace pace;        /* ... (core/pace.c: even flips on a screen with VRR): the block in the spare data */
    struct ng_pace_report pace_report; /* ... and the core's report, read from the core's memory (all 0: not read yet) */
    int pace_report_read;              /* ... 1 = the last read of it went through (0: what is here is an older read's) */
};

struct ng_launch_result {
    const struct ng_game *game;
    char why[160];
    int hooked;                 /* 1 = the game's register import points at NG's blob (it stays for the game's life) */
    int already;                /* 1 = it was in this game from an earlier run of the loader */
    pid_t pid;                  /* the game's process (0 = none was found), and when it started (-1 = not known) */
    long long pid_start;
    int wrote;                  /* 1 = the game was stopped for NG's launch writes: some of them may be in it */
    uint64_t stub_at;
    int budget_places;          /* places where the game's memory budget was lowered (0 = none: no memory taken) */
    unsigned waited_ms;         /* from the game's process being there to the hook being in */
    int unlock;                 /* the game's frame limit: 0 = not asked, 1 = lifted, -1 = its places are not as expected,
                                 * 2 = its frame step alone lifted while the game runs (ng_inject_limit_live) */
    unsigned step_relifts;      /* with unlock 2: the game put its own frame step back, NG's written again
                                 * (ng_inject_limit_hold) */
    int limit_back;             /* lifted, and the screen gave no 120 Hz: 1 = the game's own limit is back (the profile's
                                 * unlock_data), -1 = it could not be put back, 0 = not tried (no such start, or the
                                 * switch limit_back is 0) */
    int32_t step_count;         /* N of the game's frame step (the profile's step_count), read only while the frame limit
                                 * is lifted: -1 = not read (yet) */
    int off_back;               /* the row Frame Generation Off (ng_inject_limit_off): 1 = the game's own frame step is
                                 * back for it, -1 = it could not be put back, 0 = neither */
    uint64_t base;              /* the game's image base, 0 = not known */
    int mode_launch;            /* the mode the start was made for (ng_mode_launch); -1 = no launch stop (a game NG's
                                 * launch block was in already: the caller's guess) */
    struct ng_launch launch;    /* the last copy read from the game */
};

/* Wait up to `wait_seconds` for a supported game to start, put the launch blob on its register import before
 * the game registers its scan-out buffers, and wait for that call. With a game already running: reads the
 * launch block NG left there, if any, and writes nothing. `waiting` is called about once a second while no game
 * runs; when it returns non-zero the wait ends with NG_INJ_NO_GAME. `starting` is called once a game has started,
 * before anything is written into it; when it returns 0 the start is left alone (NG_INJ_LEFT). `decide` is called in
 * the launch stop, the game held and nothing written yet: with the console's model as this process reads it there
 * (NG_MODEL_*, by the direct memory: plausible only with the game running) and told_base 1 when the game's "is a PS5
 * Pro" check (struct ng_game pro_check) answers "no" already; it returns the setting `mode` as read now (the preset
 * applied for that console). screen: what the screen offered at the last start (loader/screen.c, NG_SCREEN_UNKNOWN
 * when not known). The start is made for ng_mode_launch(mode, screen) (r->mode_launch; -1 = no launch stop): ng_mode_lifts and ng_mode_asks_120hz (common/ng_launch.h) say
 * whether the game's frame limit is lifted and 120 Hz output asked for. When the answer says the output is not 120 Hz
 * (ng_mode_run) and `step_back` (the switch limit_back) is 1, the game's frame limit is put back before this returns
 * (r->limit_back). With the frame limit lifted, N of the game's frame step is read (r->step_count), read only. */
int ng_inject_launch(struct ng_launch_result *r, unsigned wait_seconds, int (*waiting)(void), int (*starting)(void),
                     int (*decide)(int model, int told_base), int screen, int step_back);

/* N of the game's frame step read again, read only, while the frame limit is lifted and N was not read yet (it can be
 * read only once the game made the object that holds it). Returns r->step_count */
int32_t ng_inject_step_count(struct ng_launch_result *r);

/* A start the launch left alone (r->pid, r->game: left by the caller's choice, too late, no room in the code padding):
 * only the game's close fix (loader/patch.c ng_patch_apply_alone), once its program is mapped, the game held for that
 * one write. Not in a game that carries ps5-mvfg's marks (it has its own). write 0: read only, nothing held or written
 * (loader/patch.c ng_patch_state_alone). Returns 1 applied, 2 already in place, 0 not in (the game's own byte: write
 * 0 only), 3 refused or not read (why) */
int ng_inject_closefix(const struct ng_launch_result *r, int write, char *why, size_t cap);

/* Put the core into the running game, wait for the probe's 100 runs and the stage after it, take the hook out
 * again. With `tick`: the core stays and shows extra frames; `tick` is called twice a second with the last copy
 * of the shared block in `r` and may change `cfg` (the game gets it); it returns 1 to end.
 * With `held` (NULL = the whole way at once): the core goes in for the intro's logo only (struct ng_shared fg_hold 1),
 * with the flip's hook alone; held() is asked twice a second: 0 = wait, 1 = the waits are over (then, in one stop, the
 * upscaler's and the controller's hooks go in and frame generation comes), -1 = end (the stop file). The flip must be
 * linked (ng_inject_flip_linked) */
int ng_inject_probe(struct ng_inject_result *r, const char *image_path, struct ng_cfg *cfg,
                    int (*tick)(struct ng_inject_result *r, struct ng_cfg *cfg), int (*held)(void));

/* This start's setting mode (the one the start was made for), its switches force_120hz and flip_wide and its launch's
 * struct ng_launch_result limit_back, as the loader took them at the start (loader/main.c): every probe of the start
 * gives them to the core (struct ng_shared run_mode, run_force, run_limit_back, run_flip_wide), which decides its mode
 * (and its flip check's limit) by them as loader/screen.c ng_screen_mode (and its texts) do, not by a settings.txt, a
 * menu row or the Web Settings Page changed since (the settings the probe sends each tick).
 * Also after a Frame Rates change the core applied while the game runs (loader/main.c mode_change), for a later probe of
 * the start. No change waits after it (ng_inject_change) */
void ng_inject_run_set(int32_t mode, int force, int32_t limit_back, int flip_wide);

/* A Frame Rates change while the game runs (the switch mode_now; loader/main.c mode_change): the probe's resident loop
 * writes it into the shared block (struct ng_shared change_*) once the core answered any change before; a probe again
 * within the start asks it of its own core. The mode, 1 = ask for 120 Hz output first, the switch limit_back at the
 * start (the core decides its run_limit_back by it: common/ng_launch.h ng_mode_change_back) */
void ng_inject_change(int32_t mode, uint32_t hz, int32_t back_on);

/* 1 once the core answered the change (struct ng_shared change_done, change_why in the next copy the tick gets), with
 * `launch` the launch block as read then (the core's 120 Hz request writes hz_*); 0 = not yet */
int ng_inject_change_answered(struct ng_launch *launch);

/* The system's 120 Hz question alone while the game runs (loader/main.c hz_question; core/show.c hz_ask_step): the
 * probe's resident loop writes a new struct ng_shared hz_ask_seq once the core answered the question before; a probe
 * again within the start asks it of its own core. ng_inject_hz_drop forgets one the loader gave up on (an answer that
 * comes later is not taken) */
void ng_inject_hz_ask(void);
void ng_inject_hz_drop(void);

/* 1 once the core answered: put (0 = the system's function not found), the system's answer, the ticks it took; 0 = not
 * yet */
int ng_inject_hz_answered(int32_t *put, int32_t *offered, uint64_t *ticks);

/* The game's frame limit while the game runs (ps5-mvfg's live_step, m3b3/loop_label_inline.inc: of the limit's places
 * only the frame step matters while frame generation runs, and it is data): lift 1 = NG's step (the profile's
 * unlock_data `now`) over the game's own (its stock one, or 1 / N where limit_back put it back), r->unlock 2 when the
 * launch had not lifted it, r->limit_back 0; lift 0 = the game's own back where NG lifted it (step_back, 1 / N: r->limit_back).
 * Nothing is written over a value NG does not know (loader/screen.c ng_screen_step_lift), and nothing with the game
 * held. 1 = written, 0 = it is so already, -1 = not (r->unlock -1 at the launch: left as it is) */
int ng_inject_limit_live(struct ng_launch_result *r, int lift);

/* Each tick while the frame step is lifted live at a start whose launch did not lift it (r->unlock 2, r->limit_back 0):
 * there the game's own stores to the step are not taken out (the launch writes those code places only), so where the
 * game put its own value back NG's goes in again and r->step_relifts counts it, as ps5-mvfg's live_step writes at each
 * poll (he never saw the game do it). 1 = written again, 0 = nothing to do, -1 = a value NG does not know: left */
int ng_inject_limit_hold(struct ng_launch_result *r);

/* Each tick, the row Frame Generation (`off` 1 = Off): Off gives the game as it ships, so where NG's frame step is in
 * the game (lifted at the launch or while the game runs, not put back) the game's own goes back (step_back, 1 / N), and
 * at On NG's goes in again where the start still lifts it (a Frame Rates change while Off may have put the game's own
 * back for good: then it stays). The flip rate at Off is the core's (core/show.c off_flip). Data only,
 * as ng_inject_limit_live, nothing with the game held; ng_inject_limit_hold leaves a step put back here alone.
 * Returns 1 = put back, 2 = lifted again, -1 = could not be put back (once: it is tried again at each tick, quietly),
 * 0 = nothing to do (r->off_back says the state) */
int ng_inject_limit_off(struct ng_launch_result *r, int off);

/* 1 = the game `pid`'s flip import is linked to the system (the PLT links at the first call: before it the slot points
 * into the game, and the probe would refuse it as a hook). Read only */
int ng_inject_flip_linked(pid_t pid);

/* A few writes while the game runs (loader/main.c live_writes: the live patches, FGNG's row descriptions): the game
 * `pid` (started at `start`) held as for the launch's writes, fn(arg) run, the game resumed. 0 = fn ran; -1 = it did not
 * (why): the game is gone or traced (a debugger may let it run at any moment: loader/hold.h), or did not hold */
int ng_inject_held(pid_t pid, long long start, void (*fn)(void *arg), void *arg, char *why, size_t cap);

/* The pause image's hook (loader/gametab.c) out when the loader ends without the held stop at the core's end (it
 * stopped before the core went in, or that stop could not hold the game): the game `pid` (started at `start`, -1 = not
 * known) held for it, as there. Nothing when the hook is not in or the game is gone */
void ng_inject_image_out(pid_t pid, long long start);

/* the system's side for loader/life.c and main.c: a supported game's process (0 = none; a game that is closing is
 * none); when a process started (-1 =
 * no such process); other processes by name, their first 16 characters (ended with end_them); this loader's name */
pid_t ng_inject_game(void);
/* 1 = this process is gone, or on its way out (a zombie, or exiting), as every access into the game asks it */
int ng_inject_gone(pid_t pid);
long long ng_inject_proc_start(pid_t pid);
/* 1 = the kernel's record of this process is stale for this loader (NG_INJ_INTERNAL "...stale..."): no later try in
 * this game can change that, only a new loader */
int ng_inject_stale(pid_t pid);
int ng_inject_named(const char *name, int end_them);
void ng_inject_set_name(const char *name);
/* the loader's rights (the debugger's authid and caps), as the launch takes them: at the loader's start, before
 * loader/life.c looks at other processes (ps5-mvfg raise_rights) */
void ng_inject_rights(void);

/* the status file's lines about the reads and writes into the game: the fence's (loader/fence.h, none without a
 * fence) and game_access= (loader/access.h); returns the length written */
int ng_inject_access_status(char *out, size_t cap);
/* the reader for the game's watch line (loader/patch.c ng_patch_watch): its own counts (game_access_watch=), no black
 * box line for a failed read */
int ng_inject_watch_rd(pid_t pid, uint64_t at, void *buf, size_t n);

#endif
