/* life.c - the resident loader's life between game starts (see life.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/ng_switch.h"
#include "blackbox.h"
#include "inject.h"
#include "life.h"
#include "preset.h"

static struct {
    char dir[160], mvfg_dir[160], settings[200];
    const struct ng_life_os *os;
    pid_t self;
    long long self_start;
    const char *version;
    char instance[200]; /* status: one loader */
    char start[260];    /* status: this game start */
    char skip[260];     /* status: what the next start does */
    char mvfg_found[32]; /* ng_life_mvfg_running: what it found (a process name, or the pid of a lock) */
    int quiet, good_said, healthy_now, debugger;
    int marker_unsynced; /* the skip marker is written but maybe not on the disk yet (ng_life_sync) */
    struct ng_once auto_once; /* auto_launch=0 set back to 1 (ng_life_start): stuck while settings.txt cannot be written */
    unsigned sent, held;
    char last[200];
    struct {
        long long t;
        uint32_t sum;
    } recent[8];        /* texts shown, for NG_NOTE_REPEAT_S */
    unsigned recent_n;
    long long burst[NG_NOTE_BURST]; /* when the last NG_NOTE_BURST were shown */
    unsigned burst_n;
    struct { /* the game before, still listed after its close (ng_life_closing_*) */
        pid_t pid;
        long long start, closed_ms;
        int state, said;
        char text[200];
    } closing;
    struct { /* status.txt while the loader waits (ng_life_wait_status_*): the text of the last write (FNV-1a), its
              * time, and whether this wait wrote one; the hash of the text asked about last */
        uint64_t hash, due;
        long long at;
        int written;
    } wait;
} L;

static void path(char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/%s", L.dir, name);
}

static int read_text(const char *p, char *buf, size_t cap)
{
    const int fd = open(p, O_RDONLY);
    if (fd < 0)
        return -1;
    const ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = 0;
    return (int)n;
}

/* the file p and the rename that made it on the disk: fsync of the file, then of its directory. 0 = both done */
static int sync_file(const char *p)
{
    char dir[200];
    snprintf(dir, sizeof dir, "%s", p);
    char *slash = strrchr(dir, '/');
    if (slash)
        *slash = 0;
    int ok = 1;
    int fd = open(p, O_RDONLY);
    ok = fd >= 0 && fsync(fd) == 0 && ok;
    if (fd >= 0)
        close(fd);
    fd = open(slash ? dir : ".", O_RDONLY);
    ok = fd >= 0 && fsync(fd) == 0 && ok;
    if (fd >= 0)
        close(fd);
    return ok ? 0 : -1;
}

/* sync: the file and its rename are on the disk before it returns (sync_file) */
static int write_text_sync(const char *p, const char *text, int sync)
{
    char tmp[200];
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    const size_t len = strlen(text);
    const int ok = write(fd, text, len) == (ssize_t)len && (!sync || fsync(fd) == 0);
    close(fd);
    if (!ok || rename(tmp, p) != 0) {
        unlink(tmp);
        return -1;
    }
    return sync ? sync_file(p) : 0;
}

static int write_text(const char *p, const char *text)
{
    return write_text_sync(p, text, 0);
}

void ng_life_reset(void)
{
    memset(&L, 0, sizeof L);
}

void ng_life_init(const char *dir, const char *settings, const char *mvfg_dir, const struct ng_life_os *os, pid_t self,
                  const char *version)
{
    ng_life_reset();
    snprintf(L.dir, sizeof L.dir, "%s", dir);
    snprintf(L.settings, sizeof L.settings, "%s", settings);
    snprintf(L.mvfg_dir, sizeof L.mvfg_dir, "%s", mvfg_dir ? mvfg_dir : "");
    L.os = os, L.self = self, L.version = version ? version : "";
    os->rights(); /* first: every look at a process below and in ng_life_take needs them (life.h) */
    L.self_start = os->proc_start(self);
    L.debugger = -1;
    char p[200];
    path(p, sizeof p, "state");
    mkdir(p, 0777);
    char why[200];
    path(p, sizeof p, NG_LIFE_UNHEALTHY);
    if (read_text(p, why, sizeof why) >= 0) /* left by a loader that went down with its start, or by the last start */
        snprintf(L.skip, sizeof L.skip, "left alone: %.200s", why);
    snprintf(L.instance, sizeof L.instance, "starting");
}

/* --- one loader: ps5-mvfg's locks.inc. A lock is "<pid> <start>"; it counts only while that pid runs and started
 * at that time (pids are reused after a restart; the lock file is not removed by one) --- */
static pid_t lock_owner(const char *p, int need_start)
{
    char b[64];
    if (read_text(p, b, sizeof b) <= 0)
        return 0;
    long long pid = 0, start = -1;
    const int n = sscanf(b, "%lld %lld", &pid, &start);
    if (n < 1 || pid <= 0)
        return 0;
    const long long s = L.os->proc_start((pid_t)pid);
    if (s < 0 || (n >= 2 && s != start) || (need_start && n < 2))
        return 0;
    return (pid_t)pid;
}

static int lock_write(const char *p)
{
    char line[64];
    snprintf(line, sizeof line, "%d %lld\n", (int)L.self, L.self_start);
    return write_text(p, line);
}

/* A loader built before int3 keeps no lock file and gives itself no name in the list, so neither finds it. It ends on
 * the stop file, which it looks for about once a second while it waits for a game, while its core runs in one, and
 * while a game it took is open. So the stop file is made: when somebody else removes it, such a loader is there and
 * ends now (from a running game it first takes its core out, a few seconds), and this one waits NG_LIFE_OLD_END_MS
 * before it goes on. When nobody removes it in NG_LIFE_OLD_WAIT_MS (NG_LIFE_OLD_GAME_WAIT_MS with a game running: an
 * older loader in the middle of a game start looks for the file only after that start) it is taken away again.
 * The limit (README): an older loader that is longer than that in a game start does not see it. 1 = one ended */
static int older_ended(void)
{
    char stop[200];
    path(stop, sizeof stop, NG_LIFE_STOP);
    unlink(stop); /* one made before this loader was sent is not for it */
    const unsigned wait = L.os->game() > 0 ? NG_LIFE_OLD_GAME_WAIT_MS : NG_LIFE_OLD_WAIT_MS;
    ng_bb("about to make the stop file for a loader built before int3 (it has no lock and no name); waiting up to %u ms",
          wait);
    if (write_text(stop, "") != 0)
        return 0;
    int taken = 0;
    for (unsigned t = 0; t < wait && !taken; t += 250) {
        L.os->nap(250);
        taken = access(stop, F_OK) != 0;
    }
    if (!taken && unlink(stop) == 0) { /* still there: nobody looks for it */
        ng_bb("nobody took the stop file: no older loader");
        return 0;
    }
    ng_bb("an older loader took the stop file and ends: about to wait %u ms for it", NG_LIFE_OLD_END_MS);
    for (unsigned t = 0; t < NG_LIFE_OLD_END_MS; t += 500)
        L.os->nap(500);
    return 1;
}

int ng_life_take(void)
{
    char lock[200], before[64];
    path(lock, sizeof lock, NG_LIFE_LOCK);
    const pid_t old = lock_owner(lock, 0);
    const int others = L.os->named(NG_PROC_NAME, 0);
    if ((old <= 0 || old == L.self) && !others) {
        lock_write(lock); /* first: a loader sent after this one finds it while it waits below */
        if (older_ended())
            snprintf(L.instance, sizeof L.instance, "replaced a loader built before int3 (it took the stop file)");
        else
            snprintf(L.instance, sizeof L.instance, "the only one");
        return 1;
    }
    /* with a game running the older one may be in it: it stays (ps5-mvfg refuses a send while the game runs) */
    if (L.os->game() > 0) {
        snprintf(L.instance, sizeof L.instance, "refused: another NG loader (pid %d) is with the running game", (int)old);
        ng_note(NG_NOTE_ALWAYS, "FGNG already runs with this game (sent before, or by an autoload), so this copy ends. "
                                "To replace it, close the game and send FGNG again.");
        return 0;
    }
    const int had = read_text(lock, before, sizeof before);
    lock_write(lock); /* the older one sees a lock that is not its own and ends (ng_life_replaced) */
    for (int i = 0; old > 0 && old != L.self && i < 12 && L.os->proc_start(old) >= 0; i++)
        L.os->nap(500);
    if (old > 0 && old != L.self && L.os->proc_start(old) >= 0) {
        if (L.os->game() > 0) { /* a game started meanwhile: the older one may be hooking it */
            if (had > 0)
                write_text(lock, before);
            snprintf(L.instance, sizeof L.instance, "refused: the older loader (pid %d) took a game that started", (int)old);
            ng_note(NG_NOTE_ALWAYS, "a game started while the loader before was being replaced: that one stays, this one "
                                    "ends.");
            return 0;
        }
        L.os->end(old);
        L.os->nap(300);
    }
    /* one by name: its lock lost or overwritten. With no game running it only waits (ps5-mvfg kill_named) */
    if (L.os->game() <= 0)
        L.os->named(NG_PROC_NAME, 1);
    if (old > 0 && old != L.self)
        snprintf(L.instance, sizeof L.instance, "replaced the loader sent before (pid %d)", (int)old);
    else
        snprintf(L.instance, sizeof L.instance, "replaced a loader found by its name");
    return 1;
}

int ng_life_replaced(void)
{
    char lock[200];
    path(lock, sizeof lock, NG_LIFE_LOCK);
    const pid_t p = lock_owner(lock, 0);
    return p > 0 && p != L.self;
}

void ng_life_drop(void)
{
    char lock[200];
    path(lock, sizeof lock, NG_LIFE_LOCK);
    if (lock_owner(lock, 0) == L.self)
        unlink(lock);
}

/* --- game starts --- */
int ng_life_mvfg_running(void)
{
    const int plain = L.os->named(NG_MVFG_NAME, 0), autoload = L.os->named(NG_MVFG_AUTO_NAME, 0);
    int n = plain + autoload;
    L.mvfg_found[0] = 0;
    if (n)
        snprintf(L.mvfg_found, sizeof L.mvfg_found, "%s", autoload ? NG_MVFG_AUTO_NAME : NG_MVFG_NAME);
    static const char *const locks[] = { "state/auto.pid", "state/armed.pid" }; /* its launcher, its armed payload */
    char p[240];
    for (unsigned i = 0; L.mvfg_dir[0] && i < sizeof locks / sizeof locks[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", L.mvfg_dir, locks[i]);
        const pid_t owner = lock_owner(p, 1); /* with its start time only: an old lock may name a pid in use again */
        if (owner > 0 && !n++)
            snprintf(L.mvfg_found, sizeof L.mvfg_found, "pid %d", (int)owner);
    }
    return n;
}

int ng_life_zero(pid_t pid, uint64_t at, uint32_t bytes, int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n),
                 uint32_t *first)
{
    uint8_t page[0x1000];
    for (uint32_t done = 0; done < bytes; done += sizeof page) {
        const uint32_t k = bytes - done < sizeof page ? bytes - done : (uint32_t)sizeof page;
        if (rd(pid, at + done, page, k) != 0)
            return -1;
        for (uint32_t i = 0; i < k; i++)
            if (page[i]) {
                if (first)
                    *first = done + i;
                return 0;
            }
    }
    return 1;
}

void ng_life_spare_why(int state, uint32_t addr, const char *mod, int after_launch, char *why, size_t cap)
{
    if (state < 0)
        snprintf(why, cap, "the game's spare data could not be read. Close the game and start it again");
    else if (mod && !after_launch)
        snprintf(why, cap, "%.40s is in this game: NG and it cannot run together. Start the game again without it", mod);
    else if (mod)
        snprintf(why, cap, "%.40s went into this game after NG's launch: NG and it cannot run together. Start the game "
                           "again without it", mod);
    else if (!after_launch)
        snprintf(why, cap, "another payload or a PS Patch System patch uses the game's spare data (at %#x): nothing was "
                           "written. Start the game without them", addr);
    else
        snprintf(why, cap, "another payload or a PS Patch System patch wrote into the game's spare data (at %#x) after "
                           "NG's launch. Start the game without them", addr);
}

int ng_life_start(const struct ng_cfg *cfg, int taken_over, char *why, size_t cap)
{
    char marker[200], was[200];
    path(marker, sizeof marker, NG_LIFE_UNHEALTHY);
    int go = NG_LIFE_GO;
    why[0] = 0;
    /* auto_launch=0 is for one start: set back to 1 in the file at once (ng_settings_set: a .tmp file and a rename, as
     * the loader's other settings writes), so the next start has NG and its tab again. A file that cannot be written
     * gives one start left alone, not one at every start: the same file asks for nothing more (ng_settings_once) */
    const int off = !taken_over && !NG_SW(cfg, auto_launch);
    if (off && ng_settings_once(L.settings, "auto_launch", 1, &L.auto_once)) {
        go = NG_LIFE_LEFT_SETTING;
        snprintf(why, cap, "Auto-Launch is Off: FGNG is off for this start only%s",
                 L.auto_once.stuck ? "; Auto-Launch could not be set On again (settings.txt cannot be written), FGNG "
                                     "goes into the next start while this loader runs"
                                   : ", and Auto-Launch is On again for the next start");
    } else if (ng_life_mvfg_running()) {
        go = NG_LIFE_LEFT_MVFG;
        snprintf(why, cap, "ps5-mvfg is running (%.19s): this game start is without FGNG. Take ps5-mvfg out of your "
                           "payload manager's autoload, restart the console", L.mvfg_found);
    } else if (read_text(marker, was, sizeof was) >= 0 && unlink(marker) == 0) {
        go = NG_LIFE_LEFT_SKIP;
        snprintf(why, cap, "NG did not run properly last time (%.160s): this game start runs without it, the next one "
                           "tries again", was[0] ? was : "no reason kept");
    }
    if (go != NG_LIFE_GO) {
        snprintf(L.start, sizeof L.start, "left as it is: %.230s", why);
        /* a start left alone for the setting or for ps5-mvfg is the start without NG that the skip marker asks for: the
         * marker of the start before goes with it. Kept, it left the start after this one alone as well (two starts
         * without FGNG for Auto-Launch Off, which promises one), with "NG did not run properly last time" said of a
         * start NG was never in */
        if (go != NG_LIFE_LEFT_SKIP)
            unlink(marker);
        L.skip[0] = 0;
        ng_note(NG_NOTE_ALWAYS, "%s.", why);
        return go;
    }
    /* before the first write: a loader or console that goes down with this start leaves it for the next start. Put on
     * the disk by ng_life_sync, inside the launch's stop: here the game races to its first register call */
    L.marker_unsynced = write_text(marker, "the loader or the console went down while NG was in the game") == 0;
    L.healthy_now = 0;
    snprintf(L.start, sizeof L.start, "NG goes in%s", off ? " although auto_launch=0: settings.txt cannot be written, "
                                                            "and this loader left a start alone for it already" : "");
    return go;
}

int ng_life_sync(void)
{
    if (!L.marker_unsynced)
        return 0;
    char marker[200];
    path(marker, sizeof marker, NG_LIFE_UNHEALTHY);
    if (sync_file(marker) != 0)
        return -1;
    L.marker_unsynced = 0;
    return 1;
}

int ng_life_core_may_go(int launch_code)
{
    return launch_code == NG_INJ_OK;
}

int ng_life_refused(int launch_code, int code, int stop_asked)
{
    if (launch_code == NG_INJ_TOO_LATE)
        return 1;
    if (launch_code != NG_INJ_OK)
        return launch_code != NG_INJ_NO_GAME && launch_code != NG_INJ_GAME_GONE && launch_code != NG_INJ_LEFT;
    return code != NG_INJ_OK && code != NG_INJ_GAME_GONE && code != NG_INJ_NO_GAME && !stop_asked;
}

int ng_life_report_due(int on, int launch_code, int code, int hooked, int stop_asked, int left_go, int went_wrong,
                       unsigned starts_before, unsigned mvfg_before)
{
    /* Write Report Off: none by itself. A game already running when the loader came: NG did nothing, and the last
     * game's report stays */
    if (!on || (launch_code == NG_INJ_TOO_LATE && !hooked))
        return NG_REPORT_NONE;
    if (went_wrong || ng_life_refused(launch_code, code, stop_asked) ||
        (launch_code == NG_INJ_LEFT && ((left_go == NG_LIFE_LEFT_MVFG && !mvfg_before) ||
                                        (left_go == NG_LIFE_LEFT_SKIP && !starts_before))))
        return NG_REPORT_PROBLEM;
    return launch_code == NG_INJ_OK ? NG_REPORT_ENDED : NG_REPORT_NONE;
}

int ng_life_tab_follows(int launch_code, int added)
{
    return added && launch_code != NG_INJ_LEFT;
}

/* the start found good with these counts, and not found so before (life.h ng_life_shown) */
static int healthy_reached(unsigned long long show_flips, unsigned long long game_flips, const struct ng_cfg *cfg)
{
    const int off = !NG_SW(cfg, enabled); /* generation switched off: the game's frames count (life.h) */
    return (off ? game_flips : show_flips) >= NG_HEALTHY_FLIPS && !L.healthy_now;
}

int ng_life_note_due(unsigned long long show_flips, unsigned long long game_flips, const struct ng_cfg *cfg)
{
    return healthy_reached(show_flips, game_flips, cfg) && !L.good_said;
}

void ng_life_shown(unsigned long long show_flips, unsigned long long game_flips, const struct ng_cfg *cfg,
                   const char *also)
{
    if (!healthy_reached(show_flips, game_flips, cfg))
        return;
    char marker[200];
    path(marker, sizeof marker, NG_LIFE_UNHEALTHY);
    unlink(marker);
    L.healthy_now = 1;
    if (L.good_said++)
        return;
    static const char *const gen[] = { "MOTION", "FSR3" };
    static const char *const mode[] = { "30 to 60", "40 to 120", "60 to 120" };
    const int g = NG_SW(cfg, generator), m = NG_SW(cfg, mode);
    const char *const sp = also && also[0] ? " " : "", *const more = also ? also : "";
    if (!NG_SW(cfg, enabled))
        ng_note(NG_NOTE_INFO, "NG is in the game; frame generation is switched off (enabled=0).%s%s", sp, more);
    else if (m == 3) /* Unlocked: no added frames (core/show.c unlocked_flip) */
        ng_note(NG_NOTE_INFO, "the game's frame rate is unlocked (no added frames).%s%s", sp, more);
    else
        ng_note(NG_NOTE_INFO, "frame generation is on (%s, %s FPS).%s%s", g >= 0 && g < 2 ? gen[g] : "?",
                m >= 0 && m < 3 ? mode[m] : "?", sp, more);
}

int ng_life_unhealthy(int core_in, int core_failed, unsigned long long show_flips, int stop_asked, int stopped_clean,
                      int launch_wrote, int game_ended)
{
    /* without the core: only the launch pieces went in, or nothing. They forward to the game, but a launch patch that
     * brings the game down must not be written again at every start: a game that ended before the core went in, in a
     * start where NG wrote, is a start that went wrong (int3-verify) */
    if (!core_in)
        return launch_wrote && game_ended;
    if (core_failed)
        return 1;
    if (stop_asked)
        return !stopped_clean;
    return show_flips < NG_HEALTHY_FLIPS && !L.healthy_now; /* found good while it ran: also with generation off */
}

void ng_life_end(int unhealthy, const char *why)
{
    char marker[200];
    path(marker, sizeof marker, NG_LIFE_UNHEALTHY);
    if (!unhealthy) {
        unlink(marker);
        L.skip[0] = 0;
        return;
    }
    write_text_sync(marker, why && why[0] ? why : "the start went wrong", 1); /* the game is over: no race to keep */
    L.marker_unsynced = 0;
    snprintf(L.skip, sizeof L.skip, "left alone: %.200s", why && why[0] ? why : "the start went wrong");
}

const char *ng_life_mark(const struct ng_game *game, pid_t pid, uint64_t base,
                         int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n))
{
    for (unsigned i = 0; i < sizeof game->marks / sizeof game->marks[0] && game->marks[i].mod; i++) {
        uint64_t v = 0;
        if (rd(pid, base + game->marks[i].at, &v, 8) == 0 && (game->marks[i].magic ? v == game->marks[i].magic : v != 0))
            return game->marks[i].mod;
    }
    return NULL;
}

/* --- notifications --- */
void ng_life_quiet(int quiet)
{
    L.quiet = quiet;
}

void ng_note(int kind, const char *fmt, ...)
{
    if (!L.os || (kind == NG_NOTE_INFO && L.quiet))
        return;
    char text[512];
    const int k = snprintf(text, sizeof text, "PS5 FGNG: ");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text + k, sizeof text - (size_t)k, fmt, ap);
    va_end(ap);
    uint32_t sum = 2166136261u;
    for (const char *c = text; *c; c++)
        sum = (sum ^ (uint8_t)*c) * 16777619u;
    const long long now = L.os->now();
    for (unsigned i = 0; i < sizeof L.recent / sizeof L.recent[0] && i < L.recent_n; i++)
        if (L.recent[i].sum == sum && now - L.recent[i].t < NG_NOTE_REPEAT_S) {
            L.held++;
            return;
        }
    if (L.burst_n >= NG_NOTE_BURST && now - L.burst[L.burst_n % NG_NOTE_BURST] < NG_NOTE_WINDOW_S) {
        L.held++; /* the oldest of the last NG_NOTE_BURST is younger than the window */
        return;
    }
    L.recent[L.recent_n % (sizeof L.recent / sizeof L.recent[0])].t = now;
    L.recent[L.recent_n % (sizeof L.recent / sizeof L.recent[0])].sum = sum;
    L.recent_n++;
    L.burst[L.burst_n % NG_NOTE_BURST] = now;
    L.burst_n++;
    L.sent++;
    snprintf(L.last, sizeof L.last, "%s", text + k);
    L.os->send(text);
}

/* --- status --- */
int ng_life_keep_prev(void)
{
    char st[200], prev[200], b[1024];
    path(st, sizeof st, "status.txt");
    path(prev, sizeof prev, "status-prev.txt");
    if (read_text(st, b, sizeof b) <= 0)
        return 0;
    /* a status of no game (waiting, or stopped after a wait no game came in: game=none), or of a start left alone,
     * is not kept: the game before it stays in status-prev.txt */
    if (strstr(b, "\nstate=waiting-for-game\n") || strstr(b, "\nstate=left-alone\n") || strstr(b, "\ngame=none\n"))
        return 0;
    return rename(st, prev) == 0;
}

int ng_life_port_taken(int port)
{
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return 0;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    const int r = bind(s, (const struct sockaddr *)&a, sizeof a);
    const int e = errno;
    close(s);
    return r != 0 && e == EADDRINUSE;
}

void ng_life_debugger(int waited_s)
{
    L.debugger = waited_s;
}

int ng_life_status(char *out, size_t cap)
{
    char dbg[64] = "none seen at the core's start";
    if (L.debugger >= 0)
        snprintf(dbg, sizeof dbg, "port %d taken: NG waited %d s", NG_DEBUGGER_PORT, L.debugger);
    const int n = snprintf(out, cap,
                           "loader=pid %d, %s\n"
                           "loader_start=%s\n"
                           "next_start=%s\n"
                           "debugger=%s\n"
                           "notifications=%u shown, %u held back (the same text within %d s, or more than %d in %d s)%s%s\n",
                           (int)L.self, L.instance, L.start[0] ? L.start : "no game start yet",
                           L.skip[0] ? L.skip : "NG goes in", dbg, L.sent, L.held, NG_NOTE_REPEAT_S, NG_NOTE_BURST,
                           NG_NOTE_WINDOW_S, L.last[0] ? "; last: " : "", L.last);
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* --- the waits after the launch, while the core is in early for the logo --- */

void ng_life_hold_begin(struct ng_life_hold *h, long long now_ms)
{
    memset(h, 0, sizeof *h);
    h->t0_ms = now_ms;
    h->until_ms = now_ms + NG_LIFE_DRAW_WAIT_MS;
    h->debugger_s = -1;
    h->in_ms = h->free_ms = -1;
}

int ng_life_hold_step(struct ng_life_hold *h, long long now_ms, int (*taken)(int port), int debugger_s)
{
    if (h->stage == NG_HOLD_OVER)
        return 1;
    if (now_ms < h->until_ms)
        return 0;
    if (h->stage == NG_HOLD_DRAW && taken(NG_DEBUGGER_PORT)) { /* as loader/main.c debugger_wait */
        h->debugger_s = debugger_s;
        ng_life_debugger(debugger_s);
        if (debugger_s > 0) {
            h->stage = NG_HOLD_DEBUGGER;
            h->until_ms = now_ms + debugger_s * 1000ll;
            return 2;
        }
    }
    h->stage = NG_HOLD_OVER;
    return 1;
}

int ng_life_hold_status(char *out, size_t cap, const struct ng_life_hold *h)
{
    char waits[64] = "10 s";
    if (h->debugger_s > 0)
        snprintf(waits, sizeof waits, "10 s, then %d s for a debugger payload", h->debugger_s);
    int n;
    switch (h->early) {
    case NG_EARLY_OFF:
        n = snprintf(out, cap, "core_early=no: intro=0, the core went in after the waits\n");
        break;
    case NG_EARLY_NOT_FRESH:
        n = snprintf(out, cap, "core_early=no: not a game start NG launched\n");
        break;
    case NG_EARLY_UNLINKED:
        n = snprintf(out, cap, "core_early=no: the game's flip was not linked within 10 s of the launch, the core went in "
                               "after the waits\n");
        break;
    case NG_EARLY_IN:
        n = snprintf(out, cap, "core_early=in %lld ms after the launch for the logo; frame generation held until %lld ms "
                               "(the waits: %s)\n", h->in_ms, h->free_ms, waits);
        break;
    case NG_EARLY_ENDED:
        n = snprintf(out, cap, "core_early=in %lld ms after the launch for the logo; the core ended before frame generation "
                               "came (its probe try 0)\n", h->in_ms);
        break;
    case NG_EARLY_STOPPED:
        n = snprintf(out, cap, "core_early=in %lld ms after the launch for the logo; the stop file came before frame "
                               "generation\n", h->in_ms);
        break;
    case NG_EARLY_NOT_IN:
        n = snprintf(out, cap, "core_early=no: the game's flip was linked %lld ms after the launch, but the core did not "
                               "go in: %s\n", h->in_ms, h->why[0] ? h->why : "no reason given");
        break;
    default:
        n = snprintf(out, cap, "core_early=no: no core at this start\n");
        break;
    }
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* --- the game before, still in the system's list --- */

void ng_life_closing_begin(pid_t pid, long long start, long long closed_ms)
{
    memset(&L.closing, 0, sizeof L.closing);
    L.closing.pid = pid, L.closing.start = start, L.closing.closed_ms = closed_ms;
}

int ng_life_wait_status_due(const char *text, size_t n, long long now_ms, int closing_changed)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)text[i]) * 0x100000001b3ull;
    L.wait.due = h;
    return !L.wait.written || closing_changed ||
           (h != L.wait.hash && now_ms - L.wait.at >= NG_LIFE_WAIT_STATUS_MS);
}

void ng_life_wait_status_written(long long now_ms)
{
    L.wait.written = 1, L.wait.hash = L.wait.due, L.wait.at = now_ms;
}

void ng_life_wait_status_new(void)
{
    L.wait.written = 0;
}

int ng_life_closing_check(long long now_ms, int at_start)
{
    if (L.closing.pid <= 0 || !L.os)
        return 0;
    const pid_t pid = L.closing.pid;
    const int was = L.closing.state;
    const long long now = L.os->proc_start(pid);
    const long long secs = (now_ms - L.closing.closed_ms) / 1000;
    if (now < 0 || (L.closing.start >= 0 && now != L.closing.start)) { /* gone at last, or its number another process's */
        snprintf(L.closing.text, sizeof L.closing.text, "pid %d left the system's process list about %lld s after the game "
                 "closed", (int)pid, secs);
        ng_bb("game pid %d has left the process list, about %lld s after the game closed", (int)pid, secs);
        L.closing.pid = 0, L.closing.state = NG_CLOSING_LEFT;
        return 1;
    }
    snprintf(L.closing.text, sizeof L.closing.text, "pid %d is still closing %lld s after the game closed%s: the system may "
             "not start the game again until it has gone", (int)pid, secs, at_start ? ", at the next start" : "");
    L.closing.state = NG_CLOSING_STILL;
    if (!L.closing.said && (at_start || secs >= 10)) {
        L.closing.said = 1;
        ng_bb("game pid %d still in the process list %lld s after the game closed%s", (int)pid, secs,
              at_start ? ", at the next start" : "");
        ng_note(NG_NOTE_ALWAYS, "the last game's process is still closing (%lld s after it closed). If the game does not "
                                "start, wait, or restart the console: this is the system's state, not NG's.", secs);
    }
    return was != NG_CLOSING_STILL;
}

const char *ng_life_closing(void)
{
    return L.closing.text;
}
