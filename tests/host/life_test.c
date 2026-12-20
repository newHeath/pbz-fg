/* life_test.c - host test of the resident loader's life (loader/life.c) against a stand-in system: one loader at a
 * time, the starts left alone, the skip after a start that went wrong, the notifications and their limits, the status
 * of the game before, the debugger's port, other mods' marks, and that a game past its start gets no core.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   life_test <empty scratch folder>
 */
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../common/ng_switch.h"
#include "../../loader/inject.h"
#include "../../loader/life.h"
#include "../../loader/preset.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

/* --- the stand-in system --- */
static struct proc {
    pid_t pid;
    long long start;
    const char *name;
    int alive;
    int exits_after_naps; /* > 0: it ends by itself after this many naps (an older loader that saw the lock) */
} procs[8];
static unsigned nprocs;
static long long clock_s;
static pid_t game_pid;
static int game_after_naps; /* > 0: a game starts after this many naps */
static unsigned naps, ended;
static void (*nap_hook)(void); /* a loader built before int3, as the stand-in has it (test_old_loader) */
static char sent[16][512];
static unsigned nsent;

static struct proc *proc(pid_t pid)
{
    for (unsigned i = 0; i < nprocs; i++)
        if (procs[i].pid == pid && procs[i].alive)
            return &procs[i];
    return NULL;
}

static long long os_now(void)
{
    return clock_s;
}

static void os_nap(unsigned ms)
{
    (void)ms;
    naps++;
    for (unsigned i = 0; i < nprocs; i++)
        if (procs[i].exits_after_naps > 0 && --procs[i].exits_after_naps == 0)
            procs[i].alive = 0;
    if (game_after_naps > 0 && --game_after_naps == 0)
        game_pid = 900;
    if (nap_hook)
        nap_hook();
}

/* the loader's rights (life.h ng_life_os.rights): every look at another process before them counts in `blind` */
static int rights_on;
static unsigned rights_calls, blind;

static void os_rights(void)
{
    rights_on = 1;
    rights_calls++;
}

static long long os_start(pid_t pid)
{
    blind += !rights_on;
    const struct proc *p = proc(pid);
    return p ? p->start : -1;
}

static int os_named(const char *name, int end_them)
{
    blind += !rights_on;
    int n = 0;
    for (unsigned i = 0; i < nprocs; i++)
        if (procs[i].alive && procs[i].pid != 100 && procs[i].name && !strncmp(procs[i].name, name, 16)) {
            n++;
            if (end_them)
                procs[i].alive = 0, ended++;
        }
    return n;
}

static int os_end(pid_t pid)
{
    blind += !rights_on;
    struct proc *p = proc(pid);
    if (!p)
        return -1;
    p->alive = 0;
    ended++;
    return 0;
}

static pid_t os_game(void)
{
    blind += !rights_on;
    return game_pid;
}

static void os_send(const char *text)
{
    if (nsent < 16)
        snprintf(sent[nsent], sizeof sent[0], "%s", text);
    nsent++;
}

static const struct ng_life_os os = { os_now, os_nap, os_start, os_named, os_end, os_game, os_send, os_rights };

static char dir[256], mvfg[300];

static const char *at(const char *name)
{
    static char p[2][400];
    static int k;
    k ^= 1;
    snprintf(p[k], sizeof p[k], "%s/%s", dir, name);
    return p[k];
}

static void put(const char *p, const char *text)
{
    FILE *f = fopen(p, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static int text_of(const char *p, char *buf, size_t cap)
{
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    const size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

static int exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

/* a fresh system: this loader (pid 100, started at 5000), no game, nothing sent */
static void fresh(void)
{
    memset(procs, 0, sizeof procs);
    procs[0] = (struct proc){ 100, 5000, NG_PROC_NAME, 1, 0 };
    nprocs = 1;
    clock_s = 1000, game_pid = 0, game_after_naps = 0, naps = ended = nsent = 0;
    nap_hook = NULL;
    rights_on = 0, rights_calls = 0; /* a loader just sent: its rights are not raised yet (blind counts all along) */
    unlink(at(NG_LIFE_LOCK));
    unlink(at(NG_LIFE_UNHEALTHY));
    ng_life_init(dir, at("settings.txt"), mvfg, &os, 100, "ng-test");
}

/* --- one loader --- */
static void test_one_loader(void)
{
    char t[128];
    /* alone: the lock is "<pid> <start>" */
    fresh();
    EXPECT(ng_life_take() == 1 && text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "100 5000\n"));
    /* the rights first, as ps5-mvfg (raise_rights before find_game, kill_named, the locks): without them the game may
     * not be seen, and an older loader in a running game would be ended (int3-verify) */
    EXPECT(rights_calls == 1 && blind == 0);
    EXPECT(!ng_life_replaced());
    ng_life_drop();
    EXPECT(!exists(at(NG_LIFE_LOCK)));

    /* an older loader waiting, no game: it sees the lock is not its own and ends by itself; nothing is ended by force */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 4000, NG_PROC_NAME, 1, 2 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    EXPECT(ng_life_take() == 1 && ended == 0 && naps >= 2);
    EXPECT(text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "100 5000\n"));
    {
        char st[1024];
        EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "loader=pid 100, replaced the loader sent before (pid 77)\n"));
    }

    /* the older one does not end: with no game it is ended (ps5-mvfg: a verified lock may be ended) */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 4000, NG_PROC_NAME, 1, 0 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    EXPECT(ng_life_take() == 1 && ended == 1 && !proc(77));

    /* with a game running the older one stays and this one refuses: the lock unchanged, one notification */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 4000, NG_PROC_NAME, 1, 0 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    game_pid = 900;
    EXPECT(ng_life_take() == 0 && ended == 0 && proc(77));
    EXPECT(text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "77 4000\n"));
    EXPECT(nsent == 1 && strstr(sent[0], "PS5 FGNG: FGNG already runs with this game (sent before, or by an autoload)"));

    /* a game starts while the older one is being replaced: the lock goes back to it, this one refuses */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 4000, NG_PROC_NAME, 1, 0 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    game_after_naps = 3;
    EXPECT(ng_life_take() == 0 && ended == 0 && proc(77));
    EXPECT(text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "77 4000\n"));

    /* a lock whose pid runs again after a restart (another start time) names nobody; a loader found only by its name
     * is ended while no game runs */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 1234, "something", 1, 0 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    EXPECT(ng_life_take() == 1 && ended == 0 && proc(77));
    fresh();
    procs[nprocs++] = (struct proc){ 78, 4100, NG_PROC_NAME, 1, 0 };
    EXPECT(ng_life_take() == 1 && ended == 1 && !proc(78));

    /* the older one's side: a newer loader wrote the lock, so it is replaced and leaves the lock alone */
    fresh();
    EXPECT(ng_life_take() == 1);
    procs[nprocs++] = (struct proc){ 101, 6000, NG_PROC_NAME, 1, 0 }; /* sent later */
    put(at(NG_LIFE_LOCK), "101 6000\n");
    EXPECT(ng_life_replaced());
    ng_life_drop();
    EXPECT(text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "101 6000\n"));
}

/* --- a loader built before int3: no lock, no name; it ends on the stop file --- */
static int old_looks_after; /* naps until it looks for the stop file; 0 = there is none */
static unsigned old_took;

static void old_loader(void)
{
    if (old_looks_after > 0 && --old_looks_after == 0 && unlink(at(NG_LIFE_STOP)) == 0)
        old_took++;
}

static void test_old_loader(void)
{
    char st[1024], t[64];
    /* none there: the stop file is made, waited on NG_LIFE_OLD_WAIT_MS, and taken away again; nothing is ended */
    fresh();
    put(at(NG_LIFE_STOP), ""); /* one from before this loader: not for it, and not taken as an older loader's answer */
    EXPECT(ng_life_take() == 1 && !exists(at(NG_LIFE_STOP)) && ended == 0);
    EXPECT(naps == NG_LIFE_OLD_WAIT_MS / 250);
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "loader=pid 100, the only one\n"));
    EXPECT(text_of(at(NG_LIFE_LOCK), t, sizeof t) > 0 && !strcmp(t, "100 5000\n"));

    /* one there: it takes the file after 2 s; this one waits NG_LIFE_OLD_END_MS for it to end, then goes on */
    fresh();
    nap_hook = old_loader, old_looks_after = 8, old_took = 0;
    EXPECT(ng_life_take() == 1 && old_took == 1 && !exists(at(NG_LIFE_STOP)));
    EXPECT(naps == 8 + NG_LIFE_OLD_END_MS / 500);
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "replaced a loader built before int3"));

    /* with a game running it may be in that game's start: it gets NG_LIFE_OLD_GAME_WAIT_MS */
    fresh();
    game_pid = 900;
    nap_hook = old_loader, old_looks_after = NG_LIFE_OLD_WAIT_MS / 250 + 20, old_took = 0;
    EXPECT(ng_life_take() == 1 && old_took == 1 && !exists(at(NG_LIFE_STOP)));
    fresh();
    game_pid = 900;
    EXPECT(ng_life_take() == 1 && naps == NG_LIFE_OLD_GAME_WAIT_MS / 250 && !exists(at(NG_LIFE_STOP)));

    /* a loader of int3 or later, found by its lock or name, is replaced as before: no stop file is made */
    fresh();
    procs[nprocs++] = (struct proc){ 77, 4000, NG_PROC_NAME, 1, 2 };
    put(at(NG_LIFE_LOCK), "77 4000\n");
    nap_hook = old_loader, old_looks_after = 1, old_took = 0;
    EXPECT(ng_life_take() == 1 && old_took == 0 && !exists(at(NG_LIFE_STOP)) && naps < 12);
    old_looks_after = 0;
}

/* --- game starts --- */
static void test_starts(void)
{
    struct ng_cfg cfg;
    char why[300], t[300], st[2048];
    ng_cfg_defaults(&cfg);
    EXPECT(NG_SW(&cfg, auto_launch) == 1 && NG_SW(&cfg, debugger_wait) == 25);

    /* auto_launch = 0 (the row Auto-Launch Off, written by the menu): this start left alone, notified, the skip marker
     * of the start before used up by it (it is the start without NG), and auto_launch set back to 1 in settings.txt,
     * every other line as it was: the next start goes in */
    static const char *const left_said = "PS5 FGNG: Auto-Launch is Off: FGNG is off for this start only, and Auto-Launch "
                                         "is On again for the next start.";
    char settings[400], file[400];
    snprintf(settings, sizeof settings, "%s", at("settings.txt"));
    fresh();
    put(at(NG_LIFE_UNHEALTHY), "the start before went wrong");
    put(settings, "# NG settings file version 2. mine\nsharpen=40\nauto_launch=0\n#color=0\n");
    EXPECT(ng_settings_load(settings, &cfg, 0) == 0 && cfg.auto_launch == 0);
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SETTING &&
           !strcmp(why, "Auto-Launch is Off: FGNG is off for this start only, and Auto-Launch is On again for the next "
                        "start"));
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)) && nsent == 1 && !strcmp(sent[0], left_said));
    EXPECT(ng_life_status(st, sizeof st) > 0 && !strstr(st, "left alone: "));
    EXPECT(text_of(settings, file, sizeof file) > 0 &&
           !strcmp(file, "# NG settings file version 2. mine\nsharpen=40\nauto_launch=1\n#color=0\n"));
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "\nloader_start=left as it is: Auto-Launch is Off: FGNG is off "
                                                           "for this start only, and Auto-Launch is On again for the next start\n"));
    EXPECT(ng_settings_load(settings, &cfg, 0) == 0 && cfg.auto_launch == 1 && cfg.sharpen == 40);
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO && why[0] == 0); /* one start without FGNG, not two */
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "\nloader_start=NG goes in\n"));
    /* the write lost (the console went down before it reached the disk) or the loader sent again with Off in the file:
     * the next start of that loader is left alone and the file set back then */
    fresh();
    put(settings, "auto_launch=0\n");
    EXPECT(ng_settings_load(settings, &cfg, 0) == 0 && cfg.auto_launch == 0);
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SETTING && nsent == 1 && !strcmp(sent[0], left_said));
    EXPECT(text_of(settings, file, sizeof file) > 0 && !strcmp(file, "auto_launch=1\n"));
    /* a loader sent again while a game NG launched runs (taken over): no new start, Off stays for the next one */
    fresh();
    put(settings, "auto_launch=0\n");
    EXPECT(ng_settings_load(settings, &cfg, 0) == 0 && cfg.auto_launch == 0);
    EXPECT(ng_life_start(&cfg, 1, why, sizeof why) == NG_LIFE_GO && nsent == 0);
    EXPECT(text_of(settings, file, sizeof file) > 0 && !strcmp(file, "auto_launch=0\n"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SETTING); /* the next start */
    /* settings.txt cannot be written (here its temporary file's name is taken by a folder): the start is left alone all
     * the same and says so, and the same file leaves no further start alone: the next one goes in, status.txt says why.
     * The file changed (the menu at that start, or the player): Off is taken again, for one start */
    fresh();
    put(settings, "auto_launch=0\n");
    char tmp[420];
    snprintf(tmp, sizeof tmp, "%s.tmp", settings);
    EXPECT(mkdir(tmp, 0777) == 0);
    EXPECT(ng_settings_load(settings, &cfg, 0) == 0 && cfg.auto_launch == 0);
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SETTING && nsent == 1 &&
           !strcmp(sent[0], "PS5 FGNG: Auto-Launch is Off: FGNG is off for this start only; Auto-Launch could not be set "
                            "On again (settings.txt cannot be written), FGNG goes into the next start while this loader runs."));
    EXPECT(text_of(settings, file, sizeof file) > 0 && !strcmp(file, "auto_launch=0\n"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO && nsent == 1);
    EXPECT(ng_life_status(st, sizeof st) > 0 &&
           strstr(st, "\nloader_start=NG goes in although auto_launch=0: settings.txt cannot be written, and this loader "
                      "left a start alone for it already\n"));
    ng_life_end(0, ""); /* that start went well */
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    ng_life_end(0, "");
    put(settings, "auto_launch=0\nsharpen=40\n");
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SETTING);
    rmdir(tmp);
    /* no settings.txt: the defaults, Auto-Launch On; nothing is written */
    fresh();
    unlink(settings);
    EXPECT(ng_settings_load(settings, &cfg, 0) == -1 && cfg.auto_launch == 1);
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO && nsent == 0 && !exists(settings));
    ng_cfg_defaults(&cfg);

    /* ps5-mvfg by its process name, then by a live lock of its own with its start time; a lock without one is not
     * enough (an older build's lock may name a pid in use again) */
    fresh();
    procs[nprocs++] = (struct proc){ 50, 300, NG_MVFG_AUTO_NAME, 1, 0 };
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_MVFG && strstr(why, "ps5-mvfg is running") &&
           strstr(why, "(auto-ps5-mvfg.elf)") && strstr(why, "autoload") && strlen(why) < 160);
    fresh();
    procs[nprocs++] = (struct proc){ 51, 301, "eboot.bin", 1, 0 };
    put(at("mvfg/state/auto.pid"), "51\n");
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    put(at("mvfg/state/auto.pid"), "51 301\n");
    put(at(NG_LIFE_UNHEALTHY), "the start before went wrong"); /* a skip marker: this start is its start without NG */
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_MVFG && strstr(why, "(pid 51)") && strlen(why) < 160);
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)));
    unlink(at("mvfg/state/auto.pid"));

    /* a start NG goes into makes the marker before anything is written; at NG_HEALTHY_FLIPS it goes, and the first
     * good start of the loader's life is notified once */
    fresh();
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO && why[0] == 0 && exists(at(NG_LIFE_UNHEALTHY)));
    /* the launch puts the marker on the disk in its stop: once, and the marker stays as it was */
    EXPECT(ng_life_sync() == 1 && ng_life_sync() == 0 && exists(at(NG_LIFE_UNHEALTHY)));
    ng_life_shown(NG_HEALTHY_FLIPS - 1, 99999, &cfg, "");
    EXPECT(exists(at(NG_LIFE_UNHEALTHY)) && nsent == 0);
    ng_life_shown(NG_HEALTHY_FLIPS, NG_HEALTHY_FLIPS, &cfg, "");
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)) && nsent == 1 && strstr(sent[0], "frame generation is on (MOTION, 30 to 60 FPS)"));
    ng_life_end(ng_life_unhealthy(1, 0, NG_HEALTHY_FLIPS + 5, 0, 0, 0, 0), "x");
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)));
    clock_s += 1000;
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    EXPECT(!ng_life_note_due(NG_HEALTHY_FLIPS * 2, NG_HEALTHY_FLIPS * 2, &cfg)); /* once a life: nothing to make */
    ng_life_shown(NG_HEALTHY_FLIPS * 2, NG_HEALTHY_FLIPS * 2, &cfg, "");
    EXPECT(nsent == 1); /* once a life */
    /* the notification names the setting's generator and ends with `also`; it is due once, at NG_HEALTHY_FLIPS, and
     * the loader makes `also` only then (ng_life_note_due) */
    static const struct {
        int32_t generator;
        const char *also, *want;
    } gens[] = {
        { 0, "XML Patches: 1 of 2 applied.", "frame generation is on (MOTION, 30 to 60 FPS). XML Patches: 1 of 2 applied." },
        { 1, NULL, "frame generation is on (FSR3, 30 to 60 FPS)." },
        { 0, "", "frame generation is on (MOTION, 30 to 60 FPS)." },
    };
    for (unsigned i = 0; i < sizeof gens / sizeof gens[0]; i++) {
        fresh();
        cfg.generator = gens[i].generator;
        EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
        EXPECT(!ng_life_note_due(NG_HEALTHY_FLIPS - 1, NG_HEALTHY_FLIPS * 10, &cfg) &&
               ng_life_note_due(NG_HEALTHY_FLIPS, NG_HEALTHY_FLIPS, &cfg));
        ng_life_shown(NG_HEALTHY_FLIPS, NG_HEALTHY_FLIPS, &cfg, gens[i].also);
        const size_t sl = nsent ? strlen(sent[0]) : 0, wl = strlen(gens[i].want); /* it ends with it */
        const int ok = nsent == 1 && sl >= wl && !strcmp(sent[0] + sl - wl, gens[i].want) &&
                       !ng_life_note_due(NG_HEALTHY_FLIPS + 1, NG_HEALTHY_FLIPS + 1, &cfg);
        EXPECT(ok);
        if (!ok)
            printf("  generator %d: \"%s\"\n", gens[i].generator, nsent ? sent[0] : "(none)");
    }
    cfg.generator = 0;
    /* Unlocked (mode 3): the game's frames NG passed make the start good; the note names no frame generation */
    fresh();
    cfg.mode = 3;
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    ng_life_shown(NG_HEALTHY_FLIPS, NG_HEALTHY_FLIPS, &cfg, "XML Patches: 1 of 2 applied.");
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)) && nsent == 1 &&
           strstr(sent[0], "frame rate is unlocked (no added frames). XML Patches: 1 of 2 applied.") &&
           !strstr(sent[0], "frame generation is on"));
    cfg.mode = 0;
    /* frame generation switched off (enabled = 0) for the whole session: NG shows nothing of its own, so the game's
     * frames that passed the core count, as ps5-mvfg's launcher with gens0 (run_flips); the end is then no start that
     * went wrong. With it on, the game's frames alone do not make a start good (int3-verify) */
    fresh();
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    ng_life_shown(5, NG_HEALTHY_FLIPS * 10, &cfg, "");
    EXPECT(exists(at(NG_LIFE_UNHEALTHY)) && nsent == 0);
    cfg.enabled = 0;
    ng_life_shown(5, NG_HEALTHY_FLIPS - 1, &cfg, "");
    EXPECT(exists(at(NG_LIFE_UNHEALTHY)) && nsent == 0);
    ng_life_shown(5, NG_HEALTHY_FLIPS, &cfg, "XML Patches: 1 of 1 applied.");
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)) && nsent == 1 &&
           strstr(sent[0], "frame generation is switched off (enabled=0). XML Patches: 1 of 1 applied."));
    EXPECT(ng_life_unhealthy(1, 0, 5, 0, 0, 0, 0) == 0 && ng_life_unhealthy(1, 1, 5, 0, 0, 0, 0) == 1);
    ng_life_end(ng_life_unhealthy(1, 0, 5, 0, 0, 0, 0), "x");
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)));
    cfg.enabled = 1;
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO); /* a new start: not good until it shows */
    EXPECT(ng_life_unhealthy(1, 0, 5, 0, 0, 0, 0) == 1);

    /* a start that went wrong: the marker keeps why; the next start is left alone and says it, the one after goes */
    ng_life_end(ng_life_unhealthy(1, 1, 0, 0, 0, 0, 0), "the core stopped: reason 3");
    EXPECT(text_of(at(NG_LIFE_UNHEALTHY), t, sizeof t) > 0 && !strcmp(t, "the core stopped: reason 3"));
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "next_start=left alone: the core stopped: reason 3\n"));
    clock_s += 1000;
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SKIP && strstr(why, "did not run properly last time (the core stopped"));
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)) && strstr(sent[nsent - 1], "the next one tries again"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);

    /* a loader (or the console) that went down with its start leaves the marker: the next loader's first start skips */
    fresh();
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    ng_life_init(dir, at("settings.txt"), mvfg, &os, 100, "ng-test"); /* a new loader */
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "next_start=left alone: the loader or the console went down"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SKIP);

    /* what counts as a start that went wrong */
    EXPECT(ng_life_unhealthy(0, 0, 0, 0, 0, 0, 0) == 0);                    /* the core never went in */
    EXPECT(ng_life_unhealthy(1, 1, 99999, 0, 1, 0, 0) == 1);                /* the core failed */
    EXPECT(ng_life_unhealthy(1, 0, 10, 1, 1, 0, 0) == 0);                   /* stopped by the stop file, cleanly */
    EXPECT(ng_life_unhealthy(1, 0, 99999, 1, 0, 0, 0) == 1);                /* stopped, not cleanly */
    EXPECT(ng_life_unhealthy(1, 0, NG_HEALTHY_FLIPS - 1, 0, 0, 0, 0) == 1); /* the game ended early */
    EXPECT(ng_life_unhealthy(1, 0, NG_HEALTHY_FLIPS, 0, 0, 0, 0) == 0);
    /* without the core: the game ended in a start where NG's launch writes went in (a launch patch that brings the game
     * down is not repeated at every start); not when NG wrote nothing, or the game still runs (int3-verify) */
    EXPECT(ng_life_unhealthy(0, 0, 0, 0, 0, 1, 1) == 1);
    EXPECT(ng_life_unhealthy(0, 0, 0, 0, 0, 0, 1) == 0);
    EXPECT(ng_life_unhealthy(0, 0, 0, 0, 0, 1, 0) == 0);
    EXPECT(ng_life_unhealthy(0, 0, 0, 1, 0, 1, 0) == 0); /* the stop file with the core not in: the game runs on */
    /* with the core in, the rules above decide, whatever the launch wrote */
    EXPECT(ng_life_unhealthy(1, 0, NG_HEALTHY_FLIPS, 0, 0, 1, 1) == 0);
    fresh();
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO && exists(at(NG_LIFE_UNHEALTHY)));
    ng_life_end(ng_life_unhealthy(0, 0, 0, 0, 0, 1, 1), "the game ended before NG's core went in, after NG's launch writes");
    EXPECT(text_of(at(NG_LIFE_UNHEALTHY), t, sizeof t) > 0 && strstr(t, "before NG's core went in"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_LEFT_SKIP && strstr(why, "before NG's core went in"));
    EXPECT(ng_life_start(&cfg, 0, why, sizeof why) == NG_LIFE_GO);
    ng_life_end(ng_life_unhealthy(0, 0, 0, 0, 0, 0, 1), "x"); /* nothing written: the marker goes */
    EXPECT(!exists(at(NG_LIFE_UNHEALTHY)));

    /* a game past its start, a start left alone or refused: no core (nothing written) */
    EXPECT(ng_life_core_may_go(NG_INJ_OK) == 1);
    EXPECT(!ng_life_core_may_go(NG_INJ_TOO_LATE) && !ng_life_core_may_go(NG_INJ_LEFT) && !ng_life_core_may_go(NG_INJ_BUSY) &&
           !ng_life_core_may_go(NG_INJ_NO_ROOM) && !ng_life_core_may_go(NG_INJ_OTHER_VERSION) &&
           !ng_life_core_may_go(NG_INJ_NO_SYMBOL) && !ng_life_core_may_go(NG_INJ_WRITE) && !ng_life_core_may_go(NG_INJ_NO_GAME));

    /* a start that ended without NG and is told so (main.c say_why), and the report written by itself at its end */
    EXPECT(ng_life_refused(NG_INJ_TOO_LATE, NG_INJ_NO_GAME, 0) && ng_life_refused(NG_INJ_TOO_LATE, NG_INJ_NO_GAME, 1));
    EXPECT(!ng_life_refused(NG_INJ_LEFT, NG_INJ_NO_GAME, 0) && !ng_life_refused(NG_INJ_NO_GAME, NG_INJ_NO_GAME, 0) &&
           !ng_life_refused(NG_INJ_GAME_GONE, NG_INJ_NO_GAME, 0));
    static const int launch_refused[] = { NG_INJ_BUSY, NG_INJ_NO_ROOM, NG_INJ_OTHER_VERSION, NG_INJ_NO_SYMBOL,
                                          NG_INJ_INTERNAL, NG_INJ_WRITE, NG_INJ_CORE };
    for (unsigned i = 0; i < sizeof launch_refused / sizeof launch_refused[0]; i++)
        EXPECT(ng_life_refused(launch_refused[i], NG_INJ_NO_GAME, 0) && ng_life_refused(launch_refused[i], NG_INJ_NO_GAME, 1));
    EXPECT(!ng_life_refused(NG_INJ_OK, NG_INJ_OK, 0) && !ng_life_refused(NG_INJ_OK, NG_INJ_GAME_GONE, 0) &&
           !ng_life_refused(NG_INJ_OK, NG_INJ_NO_GAME, 0));
    EXPECT(ng_life_refused(NG_INJ_OK, NG_INJ_CORE, 0) && ng_life_refused(NG_INJ_OK, NG_INJ_NO_ROOM, 0) &&
           ng_life_refused(NG_INJ_OK, NG_INJ_BUSY, 0) && !ng_life_refused(NG_INJ_OK, NG_INJ_CORE, 1));
    /* due, Write Report On (the first argument): a problem's at a start refused, gone wrong, left alone for ps5-mvfg
     * at the first such start of the loader's life only (not at every start while it runs), or for the skip marker at
     * the loader's first start only (a later one follows a start that wrote its report already); a good start's at the
     * end of every other start NG's launch went into; none for auto_launch = 0 or a start with no game. The last two
     * arguments: the loader's game starts before this one, and those ps5-mvfg took */
    EXPECT(ng_life_report_due(1, NG_INJ_OK, NG_INJ_OK, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_ENDED &&
           ng_life_report_due(1, NG_INJ_OK, NG_INJ_OK, 0, 0, NG_LIFE_GO, 1, 1, 0) == NG_REPORT_PROBLEM);
    EXPECT(ng_life_report_due(1, NG_INJ_BUSY, NG_INJ_NO_GAME, 0, 0, NG_LIFE_GO, 0, 1, 0) == NG_REPORT_PROBLEM &&
           ng_life_report_due(1, NG_INJ_OK, NG_INJ_CORE, 0, 0, NG_LIFE_GO, 0, 1, 1) == NG_REPORT_PROBLEM &&
           ng_life_report_due(1, NG_INJ_OK, NG_INJ_CORE, 0, 1, NG_LIFE_GO, 0, 1, 0) == NG_REPORT_ENDED);
    EXPECT(ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_SETTING, 0, 0, 0) == NG_REPORT_NONE &&
           ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_MVFG, 0, 0, 0) == NG_REPORT_PROBLEM &&
           ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_MVFG, 0, 3, 0) == NG_REPORT_PROBLEM &&
           ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_MVFG, 0, 3, 1) == NG_REPORT_NONE &&
           ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_SKIP, 0, 0, 0) == NG_REPORT_PROBLEM &&
           ng_life_report_due(1, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_SKIP, 0, 1, 0) == NG_REPORT_NONE);
    /* the game closed while the core ran (the usual end of a good game), and a game that closed before NG's launch */
    EXPECT(ng_life_report_due(1, NG_INJ_NO_GAME, NG_INJ_NO_GAME, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_NONE &&
           ng_life_report_due(1, NG_INJ_GAME_GONE, NG_INJ_NO_GAME, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_NONE &&
           ng_life_report_due(1, NG_INJ_OK, NG_INJ_GAME_GONE, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_ENDED);
    /* a game already running when the loader came: none (NG wrote nothing); came too late after the hook: one */
    EXPECT(ng_life_report_due(1, NG_INJ_TOO_LATE, NG_INJ_NO_GAME, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_NONE &&
           ng_life_report_due(1, NG_INJ_TOO_LATE, NG_INJ_NO_GAME, 1, 0, NG_LIFE_GO, 0, 1, 0) == NG_REPORT_PROBLEM);
    /* Write Report Off: none at all, a problem's neither */
    EXPECT(ng_life_report_due(0, NG_INJ_OK, NG_INJ_GAME_GONE, 0, 0, NG_LIFE_GO, 0, 0, 0) == NG_REPORT_NONE &&
           ng_life_report_due(0, NG_INJ_OK, NG_INJ_OK, 0, 0, NG_LIFE_GO, 1, 1, 0) == NG_REPORT_NONE &&
           ng_life_report_due(0, NG_INJ_BUSY, NG_INJ_NO_GAME, 0, 0, NG_LIFE_GO, 0, 1, 0) == NG_REPORT_NONE &&
           ng_life_report_due(0, NG_INJ_LEFT, NG_INJ_NO_GAME, 0, 0, NG_LIFE_LEFT_SKIP, 0, 0, 0) == NG_REPORT_NONE);
    /* the tab follows settings.txt after a start without NG's core: only when it was added, never in a start left alone */
    EXPECT(ng_life_tab_follows(NG_INJ_OK, 1) && ng_life_tab_follows(NG_INJ_TOO_LATE, 1) &&
           !ng_life_tab_follows(NG_INJ_OK, 0) && !ng_life_tab_follows(NG_INJ_LEFT, 1) && !ng_life_tab_follows(NG_INJ_LEFT, 0));
}

/* --- notifications --- */
static void test_notes(void)
{
    fresh();
    ng_note(NG_NOTE_ALWAYS, "one %d", 1);
    EXPECT(nsent == 1 && !strcmp(sent[0], "PS5 FGNG: one 1"));
    ng_note(NG_NOTE_ALWAYS, "one %d", 1); /* the same text again: held back */
    EXPECT(nsent == 1);
    ng_note(NG_NOTE_ALWAYS, "two");
    ng_note(NG_NOTE_ALWAYS, "three");
    ng_note(NG_NOTE_ALWAYS, "four"); /* a fourth within NG_NOTE_WINDOW_S: held back */
    EXPECT(nsent == 3);
    clock_s += NG_NOTE_WINDOW_S;
    ng_note(NG_NOTE_ALWAYS, "four");
    EXPECT(nsent == 4 && !strcmp(sent[3], "PS5 FGNG: four"));
    clock_s += 100;
    ng_note(NG_NOTE_ALWAYS, "one 1"); /* within NG_NOTE_REPEAT_S still */
    EXPECT(nsent == 4);
    clock_s += NG_NOTE_REPEAT_S;
    ng_note(NG_NOTE_ALWAYS, "one 1");
    EXPECT(nsent == 5);
    /* quiet (intro = 0): the informing ones go, refusals stay */
    clock_s += 1000;
    ng_life_quiet(1);
    ng_note(NG_NOTE_INFO, "ready");
    ng_note(NG_NOTE_ALWAYS, "refused");
    EXPECT(nsent == 6 && !strcmp(sent[5], "PS5 FGNG: refused"));
    char st[2048];
    EXPECT(ng_life_status(st, sizeof st) > 0 && strstr(st, "notifications=6 shown, 3 held back") && strstr(st, "; last: refused\n"));
}

/* --- status-prev.txt --- */
static void test_prev(void)
{
    char t[256];
    fresh();
    unlink(at("status-prev.txt"));
    put(at("status.txt"), "version=v\nbuild=release\nstate=waiting-for-game\nwhy=start the game now\n");
    EXPECT(ng_life_keep_prev() == 0 && !exists(at("status-prev.txt")));
    put(at("status.txt"), "version=v\nbuild=release\nstate=stopped\ncode=8\n");
    EXPECT(ng_life_keep_prev() == 1 && !exists(at("status.txt")) && text_of(at("status-prev.txt"), t, sizeof t) > 0 &&
           strstr(t, "state=stopped"));
    put(at("status.txt"), "version=v\nbuild=release\nstate=left-alone\n"); /* a start left alone: the game before stays */
    EXPECT(ng_life_keep_prev() == 0 && text_of(at("status-prev.txt"), t, sizeof t) > 0 && strstr(t, "state=stopped"));
    /* stopped after a wait in which no game started (10 minutes idle, or the loader stopped while it waited): it names
     * no game, the game before stays (before, it went over status-prev.txt) */
    put(at("status.txt"), "version=v\nbuild=release\ngame=none\nstate=stopped\ncode=1\n");
    EXPECT(ng_life_keep_prev() == 0 && text_of(at("status-prev.txt"), t, sizeof t) > 0 && strstr(t, "code=8"));
}

/* --- the debugger's port, tested by binding it --- */
static void test_port(void)
{
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        printf("note life_test: no socket here, the port test is not run\n");
        return;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    socklen_t len = sizeof a;
    if (bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 1) != 0 || getsockname(s, (struct sockaddr *)&a, &len) != 0) {
        printf("note life_test: cannot bind here, the port test is not run\n");
        close(s);
        return;
    }
    const int port = ntohs(a.sin_port);
    EXPECT(ng_life_port_taken(port) == 1);
    close(s);
    EXPECT(ng_life_port_taken(port) == 0);
}

/* --- the waits after the launch while the core is in early for the logo: the same as without it (10 s, then
 * debugger_wait while ps5debug's port is taken), counted from the launch's end; the port asked once --- */
static int port_asked, port_said;
static int port_stand_in(int port)
{
    port_asked += port == NG_DEBUGGER_PORT;
    return port_said;
}

static void test_hold(void)
{
    struct ng_life_hold h;
    char line[256];
    /* no debugger payload: over at 10 s after the launch, not before */
    port_asked = port_said = 0;
    ng_life_hold_begin(&h, 5000);
    int over_at = -1;
    for (long long ms = 5000; ms <= 40000 && over_at < 0; ms += 500)
        if (ng_life_hold_step(&h, ms, port_stand_in, 25) == 1)
            over_at = (int)ms;
    EXPECT(over_at == 15000 && port_asked == 1 && h.debugger_s == -1 && h.stage == NG_HOLD_OVER);
    EXPECT(ng_life_hold_step(&h, 99000, port_stand_in, 25) == 1 && port_asked == 1);
    /* a debugger payload: 10 s, then debugger_wait more */
    port_asked = 0, port_said = 1;
    ng_life_hold_begin(&h, 0);
    int said = 0;
    over_at = -1;
    for (long long ms = 0; ms <= 60000 && over_at < 0; ms += 500) {
        const int r = ng_life_hold_step(&h, ms, port_stand_in, 25);
        said += r == 2;
        if (r == 1)
            over_at = (int)ms;
    }
    EXPECT(over_at == 35000 && said == 1 && port_asked == 1 && h.debugger_s == 25);
    /* debugger_wait=0: the port is taken but nothing more is waited */
    port_asked = 0;
    ng_life_hold_begin(&h, 0);
    EXPECT(ng_life_hold_step(&h, 9999, port_stand_in, 0) == 0 && ng_life_hold_step(&h, 10000, port_stand_in, 0) == 1 &&
           h.debugger_s == 0 && port_asked == 1);
    /* the status line says what the core did */
    ng_life_hold_begin(&h, 0);
    h.early = NG_EARLY_IN, h.in_ms = 1500, h.debugger_s = 25, h.free_ms = 35000;
    EXPECT(ng_life_hold_status(line, sizeof line, &h) > 0 &&
           !strcmp(line, "core_early=in 1500 ms after the launch for the logo; frame generation held until 35000 ms (the "
                         "waits: 10 s, then 25 s for a debugger payload)\n"));
    h.early = NG_EARLY_UNLINKED;
    EXPECT(ng_life_hold_status(line, sizeof line, &h) > 0 && strstr(line, "core_early=no: the game's flip was not linked"));
    /* the flip linked, but the probe stopped before the core went in (no room in the code padding): not "in" */
    h.early = NG_EARLY_NOT_IN, h.in_ms = 511;
    snprintf(h.why, sizeof h.why, "no free place of 1912 bytes in the game's code padding for the flip stub");
    EXPECT(ng_life_hold_status(line, sizeof line, &h) > 0 &&
           !strcmp(line, "core_early=no: the game's flip was linked 511 ms after the launch, but the core did not go in: no "
                         "free place of 1912 bytes in the game's code padding for the flip stub\n"));
    for (int e = NG_EARLY_NOT_ASKED; e <= NG_EARLY_NOT_IN; e++) {
        h.early = e;
        EXPECT(ng_life_hold_status(line, sizeof line, &h) > 0 && !strncmp(line, "core_early=", 11));
    }
}

/* --- other mods' marks: read only, the first that matches names the mod --- */
static uint8_t game_mem[0x3000];
static int game_rd(pid_t pid, uint64_t where, void *buf, size_t n)
{
    (void)pid;
    if (where < 0x10000 || where - 0x10000 + n > sizeof game_mem)
        return -1;
    memcpy(buf, game_mem + (where - 0x10000), n);
    return 0;
}

static void test_marks(void)
{
    static const struct ng_game g = { .name = "test",
                                      .marks = { { "ps5-mvfg (its launch hook)", 0x0000, 0x6765526d46355350ull },
                                                 { "VI-Patch (its settings tab)", 0x1200, 0 } } };
    const uint64_t base = 0x10000, mvfg_magic = 0x6765526d46355350ull, other = 0x1234;
    memset(game_mem, 0, sizeof game_mem);
    EXPECT(ng_life_mark(&g, 1, base, game_rd) == NULL);
    memcpy(game_mem, &other, 8); /* not ps5-mvfg's magic */
    EXPECT(ng_life_mark(&g, 1, base, game_rd) == NULL);
    memcpy(game_mem, &mvfg_magic, 8);
    EXPECT(ng_life_mark(&g, 1, base, game_rd) && strstr(ng_life_mark(&g, 1, base, game_rd), "ps5-mvfg"));
    memset(game_mem, 0, 8);
    game_mem[0x1203] = 1;
    EXPECT(ng_life_mark(&g, 1, base, game_rd) && strstr(ng_life_mark(&g, 1, base, game_rd), "VI-Patch"));
    /* the real profile names both */
    extern const struct ng_game ng_game_gta6;
    EXPECT(ng_game_gta6.marks[0].mod && strstr(ng_game_gta6.marks[0].mod, "ps5-mvfg") && ng_game_gta6.marks[0].at == ng_game_gta6.other_fg_at);
    EXPECT(ng_game_gta6.marks[2].mod && strstr(ng_game_gta6.marks[2].mod, "VI-Patch"));

    /* the game's spare data: all zero, a byte in use (where), or not read (not "in use"); across a page border whole */
    uint32_t first = 7;
    memset(game_mem, 0, sizeof game_mem);
    EXPECT(ng_life_zero(1, base, 0x2000, game_rd, &first) == 1 && first == 7);
    game_mem[0x10] = 1;
    EXPECT(ng_life_zero(1, base, 0x2000, game_rd, &first) == 0 && first == 0x10);
    game_mem[0x10] = 0, game_mem[0x1ff0] = 0xcc;
    EXPECT(ng_life_zero(1, base + 0x800, 0x2000, game_rd, &first) == 0 && first == 0x17f0);
    EXPECT(ng_life_zero(1, base + 0x800, 0x1000, game_rd, NULL) == 1);
    EXPECT(ng_life_zero(1, base + 0x2800, 0x1000, game_rd, &first) == -1); /* past the stand-in game: a read fails */
    /* the refusal texts: under 160 bytes (struct ng_inject_result why), true for the moment they are said */
    char why[400];
    static const char *const mods[] = { NULL, "ps5-mvfg (its frame generation)" };
    for (int state = -1; state <= 0; state++)
        for (int m = 0; m < 2; m++)
            for (int after = 0; after < 2; after++) {
                ng_life_spare_why(state, 0xe7c7f00, mods[m], after, why, sizeof why);
                EXPECT(strlen(why) < 160 && !strstr(why, "since it started"));
                if (state < 0)
                    EXPECT(strstr(why, "could not be read") && !strstr(why, "another") && !strstr(why, "ps5-mvfg"));
                else if (mods[m])
                    EXPECT(strstr(why, mods[m]) && (after ? strstr(why, "after NG's launch") != NULL : !strstr(why, "after")));
                else
                    EXPECT(strstr(why, "(at 0xe7c7f00)") && strstr(why, "another payload or a PS Patch System patch") &&
                           !strstr(why, "frame generation") && (after ? strstr(why, "after NG's launch") != NULL
                                                                     : strstr(why, "nothing was written") != NULL));
            }
}

/* the game before still listed after its close (loader/main.c wait_left): last_game_closing= says so, one notification,
 * and the change to "left" is a change of its own, so that the waiting status is written anew (beta1 review: it kept
 * saying "still closing" after the process had gone) */
static void test_closing(void)
{
    fresh();
    EXPECT(ng_life_closing_check(0, 0) == 0 && !ng_life_closing()[0]); /* nothing followed */
    procs[nprocs++] = (struct proc){ 300, 7000, "eboot.bin", 1, 0 };
    ng_life_closing_begin(300, 7000, 10000);
    EXPECT(ng_life_closing_check(13000, 0) == 1 && strstr(ng_life_closing(), "pid 300 is still closing 3 s after the game "
                                                                            "closed: the system may not start") && nsent == 0);
    EXPECT(ng_life_closing_check(14000, 0) == 0); /* still closing: no change, the status stays as written */
    EXPECT(ng_life_closing_check(21000, 0) == 0 && nsent == 1 && strstr(sent[0], "still closing (11 s after it closed)"));
    EXPECT(ng_life_closing_check(22000, 0) == 0 && nsent == 1); /* one notification a game */
    procs[nprocs - 1].alive = 0;
    EXPECT(ng_life_closing_check(25000, 0) == 1 &&
           !strcmp(ng_life_closing(), "pid 300 left the system's process list about 15 s after the game closed"));
    EXPECT(ng_life_closing_check(26000, 0) == 0 && strstr(ng_life_closing(), "left")); /* said once, kept */
    /* its number another process's now: it left */
    procs[nprocs++] = (struct proc){ 301, 8000, "eboot.bin", 1, 0 };
    ng_life_closing_begin(301, 7999, 10000);
    EXPECT(ng_life_closing_check(11000, 0) == 1 && strstr(ng_life_closing(), "pid 301 left"));
    /* still there at the next start: notified at once */
    ng_life_closing_begin(301, 8000, 10000);
    EXPECT(ng_life_closing_check(12000, 1) == 1 && strstr(ng_life_closing(), "2 s after the game closed, at the next start") &&
           nsent == 2);
    /* the next game's close: nothing said until it is followed again */
    ng_life_closing_begin(0, -1, 0);
    EXPECT(!ng_life_closing()[0] && ng_life_closing_check(13000, 0) == 0);
}

/* status.txt while the loader waits (loader/main.c waiting, about once a second): written at the wait's start, then
 * only when what it says changed, and then at most every NG_LIFE_WAIT_STATUS_MS (tester run: the web= line stayed at
 * "0 requests" through a whole wait); a write that failed is tried again; a game start makes the next wait write at
 * once. `wrote`: the caller's write went through */
static int wait_due(const char *text, long long now, int closing_changed, int wrote)
{
    const int due = ng_life_wait_status_due(text, strlen(text), now, closing_changed);
    if (due && wrote)
        ng_life_wait_status_written(now);
    return due;
}

static void test_wait_status(void)
{
    const char *a = "state=waiting-for-game\nweb=... 0 requests, 0 settings set\n";
    const char *b = "state=waiting-for-game\nweb=... 3 requests, 1 settings set\n";
    const char *c = "state=waiting-for-game\nweb=... 4 requests, 1 settings set\n";
    ng_life_reset();
    EXPECT(wait_due(a, 100000, 0, 0) == 1);  /* the wait's first look; the write failed */
    EXPECT(wait_due(a, 101000, 0, 1) == 1);  /* tried again at the next call, and written */
    EXPECT(wait_due(a, 102000, 0, 1) == 0);  /* the same: nothing written */
    EXPECT(wait_due(a, 500000, 0, 1) == 0);  /* idle for long: still nothing */
    EXPECT(wait_due(b, 501000, 0, 1) == 1);  /* changed, the last write long ago: at once */
    EXPECT(wait_due(c, 502000, 0, 1) == 0);  /* changed again 1 s later: waits */
    EXPECT(wait_due(c, 503999, 0, 1) == 0);
    EXPECT(wait_due(c, 504000, 0, 0) == 1);  /* NG_LIFE_WAIT_STATUS_MS after the last write; that write failed */
    EXPECT(wait_due(c, 505000, 0, 1) == 1);  /* so the file is still b's: tried again */
    EXPECT(wait_due(c, 508000, 0, 1) == 0);
    EXPECT(wait_due(c, 508500, 1, 1) == 1);  /* the game before's close changed: at once */
    EXPECT(wait_due(c, 509000, 0, 1) == 0);
    ng_life_wait_status_new();               /* a game came and went: the next wait's first look writes */
    EXPECT(wait_due(c, 509500, 0, 1) == 1 && wait_due(c, 510000, 0, 1) == 0);
    ng_life_reset();                         /* the host tests' reset clears it too */
    EXPECT(wait_due(c, 510500, 0, 1) == 1);
    EXPECT(NG_LIFE_WAIT_STATUS_MS == 3000);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: life_test <empty folder>\n");
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[1]);
    snprintf(mvfg, sizeof mvfg, "%s/mvfg", dir);
    mkdir(dir, 0777);
    mkdir(mvfg, 0777);
    char p[400];
    snprintf(p, sizeof p, "%s/state", mvfg);
    mkdir(p, 0777);
    test_one_loader();
    test_old_loader();
    test_starts();
    test_notes();
    test_prev();
    test_port();
    test_hold();
    test_marks();
    test_closing();
    test_wait_status();
    EXPECT(blind == 0); /* no look at another process before the rights, in any case above */
    printf("%s life_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
