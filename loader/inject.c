/* inject.c - the loader's side of getting the core into a running game (milestone M1: the probe).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Order, and what is checked before anything is written into the game:
 *   1. the game runs and a profile matches its title
 *   2. the flip import stub is a "jmp through slot" and the slot is the profile's
 *   3. the slot holds an address outside the game (the system's flip function): nobody hooked it
 *   4. the shared block and its neighbour are all zero: no frame generation is in this game
 *   5. the code padding has a free place for the stub
 *   6. every system function the stub and the core call was found
 * Only then: the core image file, the shared block, the stub, and last the slot (the game stopped meanwhile).
 * Every write is read back. After the probe the slot gets its old value again.
 */
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "../common/ng_abi.h"
#include "../common/ng_debug.h"
#include "../common/ng_fx.h"
#include "../common/ng_game.h"
#include "../common/ng_inject.h"
#include "../common/ng_spare.h" /* every block of the game's spare data, in one chain */
#include "gametab.h"
#include "hold.h"
#include "inject.h"
#include "access.h"
#include "blackbox.h"
#include "budget.h"
#include "life.h"
#include "live.h"
#include "web.h"
#include "patch.h"
#include "screen.h"
#include "uiscan.h"
#include "place.h"
#include "text.h"
#include "undo.h"

#define AUTHID_DEBUGGER 0x4800000000010003ull

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);
int64_t sceKernelGetDirectMemorySize(void);
uint64_t sceKernelGetTscFrequency(void);

extern const unsigned char ng_stub_bin[], ng_regstub_bin[], ng_applystub_bin[], ng_sizestub_bin[], ng_padstub_bin[], ng_core_img[];
extern const unsigned char ng_pbzapplystub_bin[], ng_pbzcap_depth_bin[], ng_pbzcap_motion_bin[], ng_pbzmfsrstub_bin[];
extern const unsigned ng_stub_bin_len, ng_regstub_bin_len, ng_applystub_bin_len, ng_sizestub_bin_len, ng_padstub_bin_len, ng_core_img_len;
extern const unsigned ng_pbzapplystub_bin_len, ng_pbzcap_depth_bin_len, ng_pbzcap_motion_bin_len, ng_pbzmfsrstub_bin_len;

#define APPLY_PIECE_MAX 0x800u /* the largest upscaler's piece (PBZ: apply blob, size blob, two capture blobs) */

/* the upscaler's piece of code: its blob, then the size blob of the live render (common/ng_live.h), and for a game
 * whose upscaler is called directly (ng_game.direct) the two CreateTexture capture blobs */
static const uint8_t *apply_blob(const struct ng_game *game)
{
    return game->direct.call ? ng_pbzapplystub_bin : ng_applystub_bin;
}
static unsigned apply_blob_len(const struct ng_game *game)
{
    return game->direct.call ? ng_pbzapplystub_bin_len : ng_applystub_bin_len;
}
static unsigned apply_cap_depth_off(const struct ng_game *game)
{
    return (ng_live_stub_offset(apply_blob_len(game)) + ng_sizestub_bin_len + 63u) & ~63u;
}
static unsigned apply_cap_motion_off(const struct ng_game *game)
{
    return (apply_cap_depth_off(game) + ng_pbzcap_depth_bin_len + 63u) & ~63u;
}
static unsigned apply_mfsr_off(const struct ng_game *game)
{
    return (apply_cap_motion_off(game) + ng_pbzcap_motion_bin_len + 63u) & ~63u;
}
static unsigned apply_piece_len(const struct ng_game *game)
{
    unsigned n = ng_live_stub_offset(apply_blob_len(game)) + ng_sizestub_bin_len;
    if (game->direct.call)
        n = game->direct.mfsr_slot ? apply_mfsr_off(game) + ng_pbzmfsrstub_bin_len
                                   : apply_cap_motion_off(game) + ng_pbzcap_motion_bin_len;
    return n;
}

/* the upscaler's piece and the controller's blob (core/padstub.c) share one place in the code padding, the
 * controller's on the next aligned byte after the piece: the rows of the game's menu keep clear of all of it with the
 * search they already make for the upscaler's (loader/gametab.c) */
static uint32_t pad_blob_at(const struct ng_game *game)
{
    return (apply_piece_len(game) + NG_PLACE_ALIGN - 1) / NG_PLACE_ALIGN * NG_PLACE_ALIGN;
}

static uint32_t apply_room(const struct ng_game *game)
{
    return pad_blob_at(game) + ng_padstub_bin_len;
}

/* the launch's plan for the probe's two pieces (ng_inject_launch): their places held in the launch stop; the probe of
 * the same game takes them while they still hold only NG's held bytes, else it searches as before */
static struct {
    pid_t pid;
    long long start;
    struct ng_place_hold stub, apply;
    int pad_room;
} planned;

static void sleep_ms(unsigned ms)
{
    usleep(ms * 1000u);
}

void (*ng_inject_idle)(unsigned ms);
struct ng_webqr ng_webqr_block;
_Static_assert(sizeof(struct ng_shared) <= NG_WEBQR_OFFSET, "struct ng_shared runs into struct ng_webqr (common/ng_webqr.h)");

/* a sleep in one of the two long waits (loader/inject.h ng_inject_idle) */
static void idle_ms(unsigned ms)
{
    if (ng_inject_idle)
        ng_inject_idle(ms);
    else
        sleep_ms(ms);
}

/* --- reading and writing the game: only through the system's debugger call; the raw way only into a game held
 * stopped (loader/access.h) --- */
static int held_stopped(pid_t pid);
static int gone(pid_t pid);
static int proc_ok(pid_t pid);
static const struct ng_access_os access_os = { mdbg_copyout, mdbg_copyin, kernel_proc_copyout, kernel_proc_copyin,
                                               held_stopped, gone, proc_ok };
static struct ng_access acc = { .os = &access_os, .raw_running = 1 }; /* its fence (loader/fence.h): no write into a game on its way out */
/* the UI layer's reads (loader/uiscan.c), counted apart: many of them probe pointers that may lead nowhere, and fail
 * by design. Not in acc's counts, and not the black box's first failed read */
static struct ng_access ui_acc = { .os = &access_os };
static unsigned ticks_cut; /* resident ticks cut short: the game was gone or the fence lost (status: game_access=) */

/* the last write, for the black box when the game is found gone (loader/blackbox.h) */
static struct {
    uint64_t at;
    size_t n;
    long long ms;
    int ok;
} last_wr;

/* Once the core's hook is in (watch_pid), a failed read asks the system at once whether the game is gone. A game seen
 * gone (gone_pid) is read and written no more: the loops that are running then (the UI walk, the menu rows) get
 * failures without a single access into it */
static pid_t watch_pid, gone_pid;
static int watch_failed; /* the first failed read after the hand-over is in the black box */

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    if (ng_access_rd(&acc, pid, at, buf, n) == 0)
        return 0;
    if (pid != watch_pid)
        return -1;
    const int is_gone = gone(pid);
    if (!watch_failed++ || is_gone)
        ng_bb("game pid %d: a read of %zu bytes at %#llx failed (%u reads short so far); the game is %s", (int)pid, n,
              (unsigned long long)at, acc.read_short, is_gone ? "gone" : "still listed");
    if (is_gone)
        gone_pid = pid;
    return -1;
}

/* rd for the UI layer: the same rules, its own counts (ui_acc), no black box line */
static int ui_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    return ng_access_rd(&ui_acc, pid, at, buf, n) == 0 ? 0 : -1;
}

/* rd for the live render (loader/live.c): the same rules, its own counts, no black box line. Its pointers (the heat
 * haze's image three pointers away) may lead nowhere for a moment while the game re-makes its images */
static struct ng_access live_acc = { .os = &access_os };

static int live_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    return ng_access_rd(&live_acc, pid, at, buf, n) == 0 ? 0 : -1;
}

/* rd for the game's own count of its GPU memory (loader/budget.c): the same rules, its own counts, no black box line,
 * so the live render's counts (game_access_live=) stay its own */
static struct ng_access budget_acc = { .os = &access_os };

static int budget_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    return ng_access_rd(&budget_acc, pid, at, buf, n) == 0 ? 0 : -1;
}

/* rd for the game's watch line (loader/patch.c ng_patch_watch: weather=): the same rules, its own counts, no black box
 * line. It follows the game's heap pointers, which may lead nowhere for a moment while a save loads */
static struct ng_access watch_acc = { .os = &access_os };

int ng_inject_watch_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    return ng_access_rd(&watch_acc, pid, at, buf, n) == 0 ? 0 : -1;
}

/* the heat haze's image is written by the system's debugger call only: its access never takes the page-table way
 * (a stop it does not count as held, no write into a running game), which would ignore the page protection that
 * ps5-mvfg checks there (loader/live.c). The fence is asked for each call, as for every write */
static int never_held(pid_t pid)
{
    (void)pid;
    return 0;
}
static const struct ng_access_os sys_only_os = { mdbg_copyout, mdbg_copyin, kernel_proc_copyout, kernel_proc_copyin,
                                                 never_held, gone, proc_ok };
static struct ng_access sys_acc = { .os = &sys_only_os };

static int live_wr_sys(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    if (pid == gone_pid || !ng_fence_ok(&acc.fence, pid, live_rd, gone))
        return -1;
    return ng_access_wr(&sys_acc, live_rd, pid, at, buf, n) == 0 ? 0 : -1;
}

/* the game ended: gone or on its way out, or the fence's word was read and is not NG's any more (a word that could not
 * be read is no proof: loader/fence.h). From then on nothing goes into it */
static int game_ended(pid_t pid)
{
    if (pid != gone_pid && ((acc.fence.lost && acc.fence.pid == pid) || gone(pid)))
        gone_pid = pid;
    return pid == gone_pid;
}

int ng_inject_access_status(char *out, size_t cap)
{
    const int a = ng_fence_status(out, cap, &acc.fence);
    const int b = ng_access_status(out + a, cap - (size_t)a, &acc, ticks_cut);
    const size_t room = cap - (size_t)a - (size_t)b;
    const int c = room ? snprintf(out + a + b, room, "game_access_ui=reads %u, read failures %u (the UI layer's and the frame "
                                  "step count's pointer probes: some fail by design)\n", ui_acc.reads, ui_acc.read_fails) : 0;
    const size_t at = (size_t)a + (size_t)b + (c > 0 && (size_t)c < room ? (size_t)c : 0), left = cap - at;
    const int d = left ? snprintf(out + at, left, "game_access_live=reads %u, read failures %u; the heat haze's writes by the "
                                  "system's call %u pieces, failed %u (the page-table way not used)\n", live_acc.reads,
                                  live_acc.read_fails, sys_acc.writes_system, sys_acc.write_fails) : 0;
    const size_t at2 = at + (d > 0 && (size_t)d < left ? (size_t)d : 0), left2 = cap - at2;
    const int e = left2 && watch_acc.reads ? snprintf(out + at2, left2, "game_access_watch=reads %u, read failures %u (the "
                                                      "status watch line's, read only: a pointer of the game may lead "
                                                      "nowhere while a save loads)\n", watch_acc.reads,
                                                      watch_acc.read_fails) : 0;
    const size_t at3 = at2 + (e > 0 && (size_t)e < left2 ? (size_t)e : 0), left3 = cap - at3;
    const int f = left3 && budget_acc.reads ? snprintf(out + at3, left3, "game_access_budget=reads %u, read failures %u "
                                                       "(the game's count of its GPU memory, read only)\n",
                                                       budget_acc.reads, budget_acc.read_fails) : 0;
    return (int)at3 + (f > 0 && (size_t)f < left3 ? f : 0);
}

/* a write never crosses a page border in one piece, and is read back. Into a fenced game (one whose core may run:
 * loader/fence.h) each piece is checked right before it goes */
static int wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    if (pid == gone_pid)
        return -1;
    last_wr.at = at, last_wr.n = n, last_wr.ms = ng_bb_ms();
    last_wr.ok = ng_access_wr(&acc, rd, pid, at, buf, n) == 0;
    return last_wr.ok ? 0 : -1;
}

/* The word for the game's Settings menu (common/ng_webqr.h menu and menu_beat), 25 times a second in the resident
 * loop: the game's row pool read while the settings card (web_qr) or the counter (fps_counter, hidden in that menu
 * and the game's others: core/text.c in_menu) is on (loader/web.c ng_web_menu_wanted; loader/gametab.c
 * ng_gametab_menu_open), kept by ng_web_menu_look (loader/web.c) and written into the game, both bytes in one write,
 * when it says so; a write that was refused is tried again at the next look */
static void webqr_menu(pid_t pid, uint64_t shared_at, const struct ng_cfg *cfg, struct ng_web_menu *m, int *pending,
                       struct ng_webqr *sent)
{
    const int on = ng_web_menu_wanted(cfg);
    const int open = on ? ng_gametab_menu_open() : -1;
    if (!ng_web_menu_look(m, on, open) && !*pending)
        return;
    ng_webqr_block.menu = m->menu, ng_webqr_block.menu_beat = m->beat;
    const uint8_t both[2] = { m->menu, m->beat };
    _Static_assert(offsetof(struct ng_webqr, menu_beat) == offsetof(struct ng_webqr, menu) + 1, "menu and menu_beat in one write");
    *pending = wr(pid, shared_at + NG_WEBQR_OFFSET + offsetof(struct ng_webqr, menu), both, 2) != 0;
    if (!*pending)
        sent->menu = m->menu, sent->menu_beat = m->beat; /* ng_send_changed then finds the block as the game has it */
}

/* one black box line for the game found gone: what said so, and the last write before */
static void bb_gone(pid_t pid, const char *where)
{
    ng_bb("game pid %d gone (%s%s): the last write before was %zu bytes at %#llx, %s, %lld ms ago", (int)pid, where,
          acc.fence.lost ? ", the fence was lost" : "", last_wr.n, (unsigned long long)last_wr.at,
          last_wr.ok ? "it went in" : "it failed", last_wr.ms ? ng_bb_ms() - last_wr.ms : -1ll);
}

static int stopped(pid_t pid)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    static unsigned char buf[8192]; /* the system's record can be larger than the SDK's struct */
    size_t len = sizeof buf;
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return -1;
    const struct kinfo_proc *ki = (const struct kinfo_proc *)buf;
    return ki->ki_pid == pid ? ki->ki_stat == SSTOP : -1;
}

/* the process this loader holds stopped now: set by stop() when it held it, cleared by resume() */
static pid_t held_pid;

/* the raw way's test (loader/access.h): stopped() for a stop this loader holds only. A game stopped by someone else
 * (a debugger, the system) counts as running */
static int held_stopped(pid_t pid)
{
    return pid > 0 && pid == held_pid ? stopped(pid) : 0;
}

/* The game's process is gone, or on its way out. Asked each half second while the core stays: a read of the
 * game's memory is not a test for this (seen: after the game was closed the reads still answered, with what
 * was there before, and the loader stayed "running" until a stop file was made). */
static int gone(pid_t pid)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    static unsigned char buf[8192];
    size_t len = sizeof buf;
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return 1;
    const struct kinfo_proc *ki = (const struct kinfo_proc *)buf;
    return ki->ki_pid != pid || ki->ki_stat == SZOMB || (ki->ki_flag & P_WEXIT) != 0;
}

/* stopped() reads one record, and its state is the first thread's only (FreeBSD fill_kinfo_proc). It shows SSTOP as
 * soon as SIGSTOP is sent, also for a thread asleep in the system where no signal reaches it (the disk read of a module
 * the game loads), or waiting for a lock of the system: such a thread runs on in the system when it wakes, and only
 * then stops. So the game counts as held when every thread's record says SSTOP and none sleeps that way. 1 = held,
 * 2 = every thread stopped or asleep that way (*deep of them, *what the first's wait), 0 = a thread runs, -1 = the
 * records could not be read */
static int threads_held(pid_t pid, int *deep, char *what, size_t cap)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD, (int)pid };
    size_t len = 0;
    *deep = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return -1;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc)) {
        free(buf);
        return -1;
    }
    int held = 1;
    for (uint8_t *p = buf; held && p + sizeof(struct kinfo_proc) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize < (int)sizeof(struct kinfo_proc) || ki->ki_pid != pid) {
            held = -1;
            break;
        }
        if (ki->ki_stat != SSTOP) {
            held = 0;
        } else if ((ki->ki_kiflag & KI_LOCKBLOCK) ||
                   (ki->ki_wmesg[0] && (!(ki->ki_tdflags & TDF_SINTR) || (ki->ki_tdflags & TDF_SBDRY)))) {
            if (!(*deep)++)
                snprintf(what, cap, "%.16s", ki->ki_wmesg[0] ? ki->ki_wmesg : "a lock");
        }
        p += ki->ki_structsize;
    }
    free(buf);
    return held == 1 && *deep ? 2 : held;
}

/* What the last stop that did not hold saw (loader/hold.h), read before its SIGCONT: the launch's black box line and
 * its text for the player when it gives up */
static struct ng_stop_seen stop_seen;

/* the record of process `pid` (KERN_PROC_PID) into buf; NULL when it cannot be read */
static const struct kinfo_proc *proc_record(pid_t pid, unsigned char *buf, size_t cap)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    size_t len = cap;
    if (pid <= 0 || sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return NULL;
    const struct kinfo_proc *ki = (const struct kinfo_proc *)buf;
    return ki->ki_pid == pid ? ki : NULL;
}

/* stop_seen for a stop of `pid` that did not hold: whether the game is traced and by whom (P_TRACED, ki_tracer: the
 * PS5's system may leave the tracer out), and its threads as the stop leaves them. Reads only */
static void stop_seen_take(pid_t pid, const struct ng_stop_passes *passes, long long ms)
{
    static unsigned char buf[8192]; /* the system's record can be larger than the SDK's struct */
    struct ng_stop_seen *s = &stop_seen;
    memset(s, 0, sizeof *s);
    s->passes = *passes, s->ms = ms, s->running = -1;
    const struct kinfo_proc *ki = proc_record(pid, buf, sizeof buf);
    if (ki) {
        s->traced = (ki->ki_flag & P_TRACED) != 0;
        s->tracer = ki->ki_tracer;
    }
    const struct kinfo_proc *tr = s->traced ? proc_record(s->tracer, buf, sizeof buf) : NULL;
    if (tr)
        snprintf(s->tracer_name, sizeof s->tracer_name, "%.19s", tr->ki_comm);
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD, (int)pid };
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return;
    len += len / 4;
    uint8_t *all = malloc(len);
    if (!all || sysctl(mib, 4, all, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc)) {
        free(all);
        return;
    }
    s->running = 0;
    for (uint8_t *p = all; p + sizeof(struct kinfo_proc) <= all + len;) {
        const struct kinfo_proc *t = (const struct kinfo_proc *)p;
        if (t->ki_structsize < (int)sizeof(struct kinfo_proc) || t->ki_pid != pid)
            break;
        s->threads++;
        if (t->ki_stat != SSTOP && !s->running++) {
            s->tid = t->ki_tid, s->state = t->ki_stat;
            snprintf(s->name, sizeof s->name, "%.16s", t->ki_tdname);
            snprintf(s->wait, sizeof s->wait, "%.8s", t->ki_wmesg);
        }
        p += t->ki_structsize;
    }
    free(all);
    if (!s->threads)
        s->running = -1;
}

/* SIGSTOP, then up to 500 ms until every thread is held (threads_held). A thread that still sleeps in the system after
 * that (a wait of a driver that lasts) does not keep NG out of the game: the game counts as held then, with one black
 * box line. When the thread records cannot be read, they are asked again within the 500 ms (the game may be making
 * threads meanwhile); only when no try could read them is the first thread's state taken, as before. The end looks at
 * the last pass only: a pass that saw the game run again counts as not held (loader/hold.h). A stop that does not hold
 * leaves stop_seen, read before its SIGCONT */
static int stop(pid_t pid)
{
    static pid_t said_pid;
    /* the PS5 was seen to give no thread records at all (2026-12-09, firmware 11.60): each stop then took 2.2 s, the
     * calls themselves being slow. After NG_STOP_UNREAD tries with none read since the SIGSTOP, the first thread's state
     * is taken, here and in every later stop of this loader's life. A stop that read the records once is judged by them
     * to its end (ng_stop_unreadable) */
    static int no_records;
    memset(&stop_seen, 0, sizeof stop_seen);
    stop_seen.running = -1;
    if (kill(pid, SIGSTOP) != 0)
        return -1;
    struct ng_stop_passes p = { 0 };
    int deep = 0;
    char what[20] = "";
    const long long t0 = ng_bb_ms();
    while (ng_bb_ms() - t0 < 500) {
        const int first = stopped(pid) == 1;
        if (first && no_records) {
            held_pid = pid;
            return 0;
        }
        ng_stop_pass(&p, first, first ? threads_held(pid, &deep, what, sizeof what) : 0);
        if (p.last == 1) {
            held_pid = pid;
            return 0;
        }
        if (ng_stop_unreadable(&p))
            break;
        sleep_ms(2);
    }
    if (ng_stop_held(&p)) {
        if (said_pid != pid && p.last == 2)
            ng_bb_nosync("pid %d: after 500 ms %d of its threads still sleep in the system where no signal reaches them "
                         "(the first: %s): held as it is", (int)pid, deep, what);
        else if (p.last == -1 && !no_records)
            ng_bb_nosync("pid %d: its threads' records could not be read (%d tries, %lld ms): held by its first thread's "
                         "state, now and in later stops", (int)pid, p.tries, ng_bb_ms() - t0);
        if (p.last == -1)
            no_records = 1;
        said_pid = pid;
        held_pid = pid;
        return 0;
    }
    stop_seen_take(pid, &p, ng_bb_ms() - t0);
    kill(pid, SIGCONT);
    return -1;
}

static void resume(pid_t pid)
{
    if (pid == held_pid)
        held_pid = 0;
    for (int i = 0; i < 10; i++) {
        kill(pid, SIGCONT);
        sleep_ms(4);
        if (stopped(pid) == 0)
            break;
    }
}

/* The game held stopped for a write block. 0: stopped, still alive, and still the process that started at `start`
 * (-1: not known). Else it was resumed and nothing may be written: NG_INJ_GAME_GONE when it ended or is on its way out
 * (or its number is another process's now), NG_INJ_WRITE when it runs on but did not stop in time (a thread still ran
 * after 500 ms: stop()). A game that runs on is not reported as ended (crash1.json change 11). The start time is
 * asked before SIGSTOP as well: a number that is another process's now gets no signal at all */
static int hold(pid_t pid, long long start)
{
    if (start >= 0 && ng_inject_proc_start(pid) != start)
        return NG_INJ_GAME_GONE;
    if (stop(pid) == 0 && !gone(pid) && (start < 0 || ng_inject_proc_start(pid) == start))
        return 0;
    resume(pid);
    return gone(pid) || (start >= 0 && ng_inject_proc_start(pid) != start) ? NG_INJ_GAME_GONE : NG_INJ_WRITE;
}

/* --- finding the game --- */
static pid_t find_game(const struct ng_game **game)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return 0;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return 0;
    }
    pid_t found = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t info;
        memset(&info, 0, sizeof info);
        /* a game that is closing (a zombie, or on its way out: the same test as gone()) is no game: nothing is read
         * from it, and the loader does not take it for the next start */
        const int closing = ki->ki_stat == SZOMB || (ki->ki_flag & P_WEXIT) != 0;
        if (!closing && strstr(ki->ki_comm, "eboot") && sceKernelGetAppInfo(ki->ki_pid, &info) == 0)
            for (unsigned g = 0; g < ng_game_count; g++) {
                /* the title is looked for anywhere in the record: its layout differs between firmwares */
                const size_t n = strlen(ng_games[g]->title_id);
                for (size_t o = 0; o + n <= sizeof info; o++)
                    if (!memcmp((const char *)&info + o, ng_games[g]->title_id, n)) {
                        found = ki->ki_pid;
                        *game = ng_games[g];
                    }
            }
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}

int ng_inject_gone(pid_t pid)
{
    return pid <= 0 || gone(pid);
}

pid_t ng_inject_game(void)
{
    const struct ng_game *game = NULL;
    const pid_t pid = find_game(&game);
    return pid > 0 ? pid : 0;
}

/* when pid's process started (-1: no such process); *closing: a zombie or on its way out (gone()'s test), from the
 * same record; *is_stopped (may be NULL): its state is SSTOP (stopped()'s test) */
static long long proc_start_stop(pid_t pid, int *closing, int *is_stopped)
{
    *closing = 1;
    if (is_stopped)
        *is_stopped = 0;
    if (pid <= 0)
        return -1;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
    static unsigned char buf[8192]; /* the system's record can be larger than the SDK's struct */
    size_t len = sizeof buf;
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len < sizeof(struct kinfo_proc))
        return -1;
    const struct kinfo_proc *ki = (const struct kinfo_proc *)buf;
    if (ki->ki_pid != pid)
        return -1;
    *closing = ki->ki_stat == SZOMB || (ki->ki_flag & P_WEXIT) != 0;
    if (is_stopped)
        *is_stopped = ki->ki_stat == SSTOP;
    return (long long)ki->ki_start.tv_sec * 1000000ll + (long long)ki->ki_start.tv_usec;
}

static long long proc_start(pid_t pid, int *closing)
{
    return proc_start_stop(pid, closing, NULL);
}

long long ng_inject_proc_start(pid_t pid)
{
    int closing;
    return proc_start(pid, &closing);
}

/* the process proc_ok refused after its walk (its pid and start): asked no more, and the launch ends at once */
static pid_t refused_pid;
static long long refused_start = -1;

static int proc_refused(pid_t pid)
{
    int closing;
    return pid > 0 && pid == refused_pid && proc_start(pid, &closing) == refused_start;
}

int ng_inject_stale(pid_t pid)
{
    return proc_refused(pid);
}

/* The SDK's kernel_get_proc keeps pid -> proc in a cache of 100 and never checks an entry again; the raw way, the map
 * entry change and every kernel_dynlib_* call walk the proc it gives. A pid this loader looked up for an earlier game
 * and that a new process has now would give the old proc. So right before those calls the proc is looked for in the
 * system's list of processes (allproc, the way the SDK walks it) and must be the one the cache gives. A proc found good
 * stays good while the process with that start time runs (the cache entry is changed only for another process); a
 * process found not good stays refused, with no walk again (the cache entry is not changed for it either). Every call,
 * the fast one too, refuses a zombie or a process on its way out, from the same record as its start time: it is asked
 * right before each kernel walk (loader/access.h: the window that stays). A walk that did not find the pid at all (a
 * read of the kernel failed, or the walk's limit) is no proof of a stale entry: refused this time only, not remembered.
 * held: inside a stop this loader holds (symbol(), the map entry change), the game must also still be stopped by it;
 * a close (SIGKILL ends the stop) or a stray SIGCONT is seen there one step before the process is on its way out */
static int proc_check(pid_t pid, int held)
{
    static pid_t ok_pid, unfound_pid;
    static int unfound_walks; /* walks in a row that did not find unfound_pid */
    static long long ok_start = -1;
    static intptr_t ok_proc;
    int closing = 1, is_stopped = 0;
    const long long start = proc_start_stop(pid, &closing, &is_stopped);
    if (start < 0 || closing || (pid == refused_pid && start == refused_start))
        return 0;
    if (held && (pid != held_pid || !is_stopped))
        return 0;
    const intptr_t cached = kernel_get_proc(pid);
    if (!cached)
        return 0;
    if (pid == ok_pid && start == ok_start && cached == ok_proc)
        return 1;
    intptr_t p = 0, found = 0;
    if (kernel_copyout(KERNEL_ADDRESS_ALLPROC, &p, sizeof p) != 0)
        p = 0;
    for (int i = 0; p && !found && i < 4096; i++) {
        int32_t at = 0;
        if (kernel_copyout(p + KERNEL_OFFSET_PROC_P_PID, &at, sizeof at) != 0)
            break;
        if (at == (int32_t)pid)
            found = p;
        else if (kernel_copyout(p, &p, sizeof p) != 0) /* p_list.le_next */
            break;
    }
    if (found && found == cached) {
        ok_pid = pid, ok_start = start, ok_proc = cached;
        return 1;
    }
    if (!found) { /* once per pid in the black box, without fsync: the launch wait asks again in 10 ms */
        if (unfound_pid != pid)
            ng_bb_nosync("pid %d: not found in the system's list of processes this time (a kernel read failed, or the "
                         "walk's limit): no kernel access to it now", (int)pid);
        unfound_walks = unfound_pid == pid ? unfound_walks + 1 : 1;
        unfound_pid = pid;
        if (unfound_walks >= 3) /* three walks in a row that end the same way: no fourth, the refusal stays */
            refused_pid = pid, refused_start = start;
        return 0;
    }
    refused_pid = pid, refused_start = start;
    ng_bb("pid %d: the SDK's proc for it (%#llx) is not the one the system lists (%#llx): no kernel access to it",
          (int)pid, (unsigned long long)cached, (unsigned long long)found);
    return 0;
}

static int proc_ok(pid_t pid)
{
    return proc_check(pid, 0);
}

/* proc_ok inside a stop this loader holds: the game also still stopped (proc_check) */
static int proc_held(pid_t pid)
{
    return proc_check(pid, 1);
}

/* the reason when proc_ok refused the game: a new loader has a fresh cache */
#define NG_STALE_WHY "the loader's kernel record of this game's process is stale (an earlier process had its number): " \
                     "nothing was written. Send the loader again"

/* ps5-mvfg's kill_named (locks.inc): the list's name field may cut a longer name, so 16 characters are compared */
int ng_inject_named(const char *name, int end_them)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return 0;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return 0;
    }
    int n = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        if (ki->ki_pid != getpid() && !strncmp(ki->ki_comm, name, 16) && (!end_them || kill(ki->ki_pid, SIGKILL) == 0))
            n++;
        p += ki->ki_structsize;
    }
    free(buf);
    return n;
}

/* the name a payload manager lists, and how a newer loader finds this one (ps5-mvfg proc_set_name) */
void ng_inject_set_name(const char *name)
{
    (void)syscall(SYS_thr_set_name, -1, name);
}

/* each kernel_dynlib_* call walks the game's list of modules in the kernel: proc_ok right before each (alive, not on
 * its way out, the SDK's proc the system's), as proc_held: called only in a stop this loader holds, and the game must
 * still be stopped */
static uint64_t symbol(pid_t pid, const char *const *libs, const char *name, const char *nid)
{
    for (int i = 0; libs[i]; i++) {
        uint32_t handle = 0;
        if (!proc_held(pid))
            return 0;
        if (kernel_dynlib_handle(pid, libs[i], &handle) != 0)
            continue;
        if (!proc_held(pid))
            return 0;
        intptr_t at = kernel_dynlib_dlsym(pid, handle, name);
        if (!at && nid && proc_held(pid))
            at = kernel_dynlib_resolve(pid, handle, nid);
        if (at)
            return (uint64_t)at;
    }
    return 0;
}

/* The game's import of the controller read (the profile's pad_stub, pad_slot), checked as the probe checks the flip's:
 * a "jmp through slot" where the profile says, through that slot, which holds an address outside the game. Returns the
 * slot's address and its value in *original, or 0 with r->pad_why saying why. hook: the debug build's pad_hook as read
 * when the core went in (1 in a release build); 0 = the slot is left alone, for the PC test kit's own input there */
static uint64_t pad_import(struct ng_inject_result *r, const struct ng_game *game, pid_t pid, uint64_t base, int hook,
                           uint64_t *original)
{
    uint8_t jump[6];
    int32_t rel = 0;
    if (!hook) {
        snprintf(r->pad_why, sizeof r->pad_why, "left alone at this start (pad_hook=0, for the PC test kit)");
        return 0;
    }
    snprintf(r->pad_why, sizeof r->pad_why, "%s", game->pad_stub ? "" : "not known for this game");
    if (!game->pad_stub)
        return 0;
    if (rd(pid, base + game->pad_stub, jump, 6) != 0 || jump[0] != 0xff || jump[1] != 0x25) {
        snprintf(r->pad_why, sizeof r->pad_why, "its import is not where version %s has it", game->version);
        return 0;
    }
    memcpy(&rel, jump + 2, 4);
    if (base + game->pad_stub + 6 + (int64_t)rel != base + game->pad_slot) {
        snprintf(r->pad_why, sizeof r->pad_why, "its import uses another slot than version %s", game->version);
        return 0;
    }
    if (rd(pid, base + game->pad_slot, original, 8) != 0 || !*original) {
        snprintf(r->pad_why, sizeof r->pad_why, "its slot cannot be read or is empty");
        return 0;
    }
    if (*original >= base && *original < base + game->image_end) {
        snprintf(r->pad_why, sizeof r->pad_why, "it is hooked already (another mod is in this game)");
        return 0;
    }
    return base + game->pad_slot;
}

static uint64_t fnv(const uint8_t *p, size_t n)
{
    uint64_t sum = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++)
        sum = (sum ^ p[i]) * 1099511628211ull;
    return sum;
}

/* 1 = all zero, 0 = a byte in use, -1 = a read failed (loader/life.c ng_life_zero) */
static int all_zero(pid_t pid, uint64_t at, uint32_t bytes)
{
    return ng_life_zero(pid, at, bytes, rd, NULL);
}

/* The game's spare data from `at` is not free: `state` and `first` as loader/life.c ng_life_zero gave them (-1 a read
 * failed, 0 a byte in use at at + first). The refusal (loader/life.c ng_life_spare_why) goes into why, and one black
 * box line has the first byte in use and 16 bytes from it, so another tool's can be told apart in report.zip. Returns
 * NG_INJ_BUSY, or NG_INJ_INTERNAL when it could not be read (not "in use": nothing is known) */
static int spare_refused(pid_t pid, uint64_t base, uint64_t at, int state, uint32_t first, const char *mod,
                         int after_launch, char *why, size_t cap)
{
    uint8_t b[16] = { 0 };
    const int got = state == 0 && rd(pid, at + first, b, sizeof b) == 0;
    ng_bb_nosync("%s: the game's spare data at %#llx: %s; %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
                 "%02x %02x %02x%s", after_launch ? "probe" : "launch", (unsigned long long)(at + first - base),
                 state < 0 ? "a read failed" : "the first byte in use", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8],
                 b[9], b[10], b[11], b[12], b[13], b[14], b[15], got ? "" : " (not read)");
    ng_life_spare_why(state, (uint32_t)(at + first - base), mod, after_launch, why, cap);
    return state < 0 ? NG_INJ_INTERNAL : NG_INJ_BUSY;
}

/* the game's spare data from `at`, `bytes` long: 1 = free, else 0 with the refusal (spare_refused) in why and *code */
static int spare_free(pid_t pid, uint64_t base, uint64_t at, uint32_t bytes, const char *mod, int after_launch, char *why,
                      size_t cap, int *code)
{
    uint32_t first = 0;
    const int state = ng_life_zero(pid, at, bytes, rd, &first);
    if (state == 1)
        return 1;
    *code = spare_refused(pid, base, at, state, first, mod, after_launch, why, cap);
    return 0;
}

/* a place the launch planned (struct planned) that the probe may take: it still holds only NG's held bytes, or it is
 * all zero again (an earlier probe try's end cleared NG's bytes there) */
static int planned_free(const struct ng_place_hold *h, pid_t pid)
{
    if (ng_place_still_held(h, pid, rd))
        return 1;
    return h->piece && all_zero(pid, h->at, h->piece) == 1 && (!h->pad || all_zero(pid, h->at + h->pad_from, h->pad) == 1);
}

#define STOP(code, ...) \
    do { \
        snprintf(r->why, sizeof r->why, __VA_ARGS__); \
        return (code); \
    } while (0)

static void rights(void)
{
    static const uint8_t caps[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                      0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    if (kernel_get_ucred_authid(getpid()) != AUTHID_DEBUGGER) {
        kernel_set_ucred_authid(getpid(), AUTHID_DEBUGGER);
        kernel_set_ucred_caps(getpid(), caps);
    }
}

void ng_inject_rights(void)
{
    rights();
}

static const char *const kernel_libs[] = { "libkernel.sprx", "libkernel_sys.sprx", "libkernel_web.sprx", NULL };

/* --- launch: memory and scan-out buffers, taken while the game starts (common/ng_launch.h) ---
 * Checked before anything is written: the register import is a "jmp through slot" with the profile's slot; the
 * slot is linked and holds an address outside the game; the spare data is all zero (a game that just started and
 * carries no frame generation); the padding has a free place; the four system functions were found. */
static const char *const video_libs[] = { "libSceVideoOut.sprx", NULL };

/* N of the game's frame step (the profile's step_count), read only through two pointers of the game: -1 = not read.
 * `read` is rd at the launch and ui_rd later (a failure there is no news: the object may not be made yet) */
static int32_t step_count(const struct ng_game *game, pid_t pid, uint64_t base, int (*read)(pid_t, uint64_t, void *, size_t))
{
    uint64_t p = 0, q = 0;
    int32_t n = -1;
    if (!game || !game->step_count.at || !base || read(pid, base + game->step_count.at, &p, 8) != 0 || !p ||
        read(pid, p + game->step_count.next, &q, 8) != 0 || !q || read(pid, q + game->step_count.off, &n, 4) != 0)
        return -1;
    return n < 0 ? -1 : n;
}

int ng_inject_closefix(const struct ng_launch_result *r, int write, char *why, size_t cap)
{
    const pid_t pid = r->pid;
    const struct ng_game *game = r->game;
    if (pid <= 0 || !game) {
        snprintf(why, cap, "no game process");
        return 3;
    }
    /* the game's program mapped (a start left alone is seen as early as the launch's): its base, then its register
     * import readable, as the launch's look waits for them; up to 15 s */
    uint64_t base = 0;
    int mapped = 0;
    for (unsigned t = 0; t < 15000 && !mapped; t += 10) {
        if (gone(pid)) {
            snprintf(why, cap, "the game ended first");
            return 3;
        }
        if (!base && proc_ok(pid))
            base = (uint64_t)kernel_dynlib_mapbase_addr(pid, 0);
        else if (!base && proc_refused(pid)) {
            snprintf(why, cap, "%s", NG_STALE_WHY);
            return 3;
        }
        uint8_t b[6];
        mapped = base && rd(pid, base + game->register_stub, b, sizeof b) == 0;
        if (!mapped)
            sleep_ms(10);
    }
    if (!mapped) {
        snprintf(why, cap, "the game's program could not be read in 15 s");
        return 3;
    }
    const struct ng_patch_io io = { pid, base, rd, wr };
    if (!write) /* read only: whether the fix is in (another tool's, or a game that ships with it) */
        return ng_patch_state_alone(game, &io, why, cap);
    /* ps5-mvfg in this game (a start NG came too late for): its own close fix, nothing of NG's */
    const char *mod = ng_life_mark(game, pid, base, rd);
    if (mod && !strncmp(mod, "ps5-mvfg", 8)) {
        snprintf(why, cap, "%s is in this game: it has its own close fix", mod);
        return 3;
    }
    /* one byte, all or none by the patch's own check (the game's byte or the patch's), with the game held */
    ng_bb("closefix_left: about to stop pid %d for the game's close fix", (int)pid);
    const int held = hold(pid, r->pid_start);
    if (held != 0) {
        snprintf(why, cap, "%s", held == NG_INJ_GAME_GONE ? "the game ended first" : "the game could not be stopped for it");
        return 3;
    }
    const int rc = ng_patch_apply_alone(game, &io, why, cap);
    resume(pid);
    ng_bb("closefix_left: pid %d resumed, the close fix %s", (int)pid,
          rc == 1 ? "applied" : rc == 2 ? "already in place" : "refused");
    return rc;
}

int32_t ng_inject_step_count(struct ng_launch_result *r)
{
    if (r->step_count < 0 && r->unlock > 0 && r->game && r->base && r->pid > 0 && !gone(r->pid))
        r->step_count = step_count(r->game, r->pid, r->base, ui_rd);
    return r->step_count;
}

/* The game's own frame limit back, while the game runs (the switch limit_back): the profile's unlock_data place, which
 * is data the game reads at each frame and no longer writes itself (the other places of `unlock` stay: they only take
 * its writes out). Written as the game's own writers store it, 1.0f / N (loader/screen.c ng_screen_step_back), and
 * only over NG's own bytes. 1 = back, -1 = not */
static const struct ng_patch *step_place(const struct ng_game *game)
{
    const struct ng_patch *p = NULL;
    if (game->unlock_data) {
        for (int i = 0; i < 4 && game->unlock[i].at && !p; i++)
            p = game->unlock[i].at == game->unlock_data ? &game->unlock[i] : NULL;
    } else if (game->unlock[0].at) {
        /* PBZ's .unlock has the game's two 1/30 code places and no separate data place: the start already holds NG's
         * 1/60 there, so the live change confirms that place rather than returning "could not be lifted" */
        p = &game->unlock[0];
    }
    return p && p->bytes == 4 ? p : NULL;
}

static int step_back(const struct ng_game *game, pid_t pid, uint64_t base, int32_t n)
{
    const struct ng_patch *p = step_place(game);
    uint8_t have[4], put[4];
    if (!p || rd(pid, base + p->at, have, 4) != 0)
        return -1;
    const int act = ng_screen_step_back(put, have, p->now, n);
    if (act <= 0)
        return act == 0 ? 1 : -1;
    if (wr(pid, base + p->at, put, 4) != 0 || rd(pid, base + p->at, have, 4) != 0 || memcmp(have, put, 4))
        return -1;
    return 1;
}

int ng_inject_limit_live(struct ng_launch_result *r, int lift)
{
    const struct ng_game *game = r->game;
    const struct ng_patch *p = game ? step_place(game) : NULL;
    if (!p || !r->base || r->pid <= 0 || r->unlock < 0 || gone(r->pid))
        return -1; /* unlock -1: its places were not as expected at the launch, left as they are */
    if (!lift) {
        if (!r->unlock || r->limit_back > 0)
            return 0; /* not lifted, or back already */
        r->limit_back = step_back(game, r->pid, r->base, ng_inject_step_count(r));
        return r->limit_back;
    }
    if (r->unlock > 0 && r->limit_back <= 0)
        return 0; /* lifted (a put back that failed left it lifted) */
    /* the step holds the game's own (the stock one, or 1 / N where limit_back put it back) or NG's already; nothing is
     * written over another value (loader/screen.c ng_screen_step_lift) */
    uint8_t have[4];
    if (rd(r->pid, r->base + p->at, have, 4) != 0)
        return -1;
    const int act = ng_screen_step_lift(have, p->now, p->was, ng_inject_step_count(r));
    if (act < 0 || (act > 0 && (wr(r->pid, r->base + p->at, p->now, 4) != 0 || rd(r->pid, r->base + p->at, have, 4) != 0 ||
                                memcmp(have, p->now, 4))))
        return -1;
    r->unlock = r->unlock ? r->unlock : 2;
    r->limit_back = 0;
    r->off_back = 0; /* NG's step is in: Frame Generation Off puts the game's own back again at the next tick */
    return act;
}

int ng_inject_limit_hold(struct ng_launch_result *r)
{
    const struct ng_patch *p = r->game ? step_place(r->game) : NULL;
    uint8_t have[4];
    if (r->unlock != 2 || r->limit_back != 0 || r->off_back > 0 || !p || !r->base || r->pid <= 0 || gone(r->pid) ||
        rd(r->pid, r->base + p->at, have, 4) != 0)
        return 0;
    const int act = ng_screen_step_lift(have, p->now, p->was, ng_inject_step_count(r));
    if (act <= 0)
        return act;
    if (wr(r->pid, r->base + p->at, p->now, 4) != 0)
        return -1;
    r->step_relifts++;
    return 1;
}

int ng_inject_limit_off(struct ng_launch_result *r, int off)
{
    const int act = ng_screen_off_step(off, r->unlock, r->limit_back, r->off_back);
    if (!off)
        r->off_back = 0; /* On: nothing of Off's stays to undo after this */
    if (!act)
        return 0;
    const struct ng_patch *p = r->game ? step_place(r->game) : NULL;
    if (act == NG_OFF_STEP_BACK) {
        const int was = r->off_back;
        r->off_back = p && r->base && r->pid > 0 && !gone(r->pid) ? step_back(r->game, r->pid, r->base, ng_inject_step_count(r))
                                                                   : -1;
        return r->off_back > 0 ? 1 : was < 0 ? 0 : -1;
    }
    /* NG_OFF_STEP_LIFT: NG's step over the game's own (its stock one, or 1 / N), never over another value */
    uint8_t have[4];
    if (!p || !r->base || r->pid <= 0 || gone(r->pid) || rd(r->pid, r->base + p->at, have, 4) != 0)
        return -1;
    const int lift = ng_screen_step_lift(have, p->now, p->was, ng_inject_step_count(r));
    if (lift < 0 || (lift > 0 && (wr(r->pid, r->base + p->at, p->now, 4) != 0 || rd(r->pid, r->base + p->at, have, 4) != 0 ||
                                  memcmp(have, p->now, 4))))
        return -1;
    return 2;
}

int ng_inject_launch(struct ng_launch_result *r, unsigned wait_seconds, int (*waiting)(void), int (*starting)(void),
                     int (*decide)(int model, int told_base), int screen, int step_back_on)
{
    memset(r, 0, sizeof *r);
    r->step_count = -1;
    r->mode_launch = -1; /* decided in the launch stop */
    rights();
    /* a new game: fenced once its launch block is known to be there; the counts are this game's */
    acc = (struct ng_access){ .os = &access_os, .raw_running = 1 };
    ui_acc = (struct ng_access){ .os = &access_os };
    watch_acc = (struct ng_access){ .os = &access_os };
    live_acc = (struct ng_access){ .os = &access_os };
    budget_acc = (struct ng_access){ .os = &access_os };
    sys_acc = (struct ng_access){ .os = &sys_only_os };
    ticks_cut = 0;
    watch_pid = gone_pid = 0, watch_failed = 0;
    last_wr.n = 0, last_wr.ms = 0;

    const struct ng_game *game = NULL;
    pid_t pid = find_game(&game);
    if (pid > 0) { /* already running: only what an earlier run left there can be used */
        r->game = game, r->pid = pid, r->pid_start = ng_inject_proc_start(pid);
        ng_bb("launch: a game runs already, pid %d: about to read NG's launch block in it", (int)pid);
        const uint64_t base = proc_ok(pid) ? (uint64_t)kernel_dynlib_mapbase_addr(pid, 0) : 0;
        if (base && rd(pid, base + game->shared_at + NG_LAUNCH_OFFSET, &r->launch, sizeof r->launch) == 0 &&
            r->launch.magic == NG_LAUNCH_MAGIC) {
            r->already = r->hooked = 1;
            ng_gametab_attach(game, &(struct ng_patch_io){ pid, base, rd, wr });
            return NG_INJ_OK;
        }
        memset(&r->launch, 0, sizeof r->launch);
        STOP(NG_INJ_TOO_LATE, "the game was already running: NG takes its memory only while the game starts");
    }
    for (unsigned i = 0; pid <= 0 && i < wait_seconds * 1000u / 30u; i++) {
        if (waiting && i % 32 == 0 && waiting()) /* about once a second: the caller's status, and its way to end the wait */
            STOP(NG_INJ_NO_GAME, "stopped while it waited for the game");
        idle_ms(30);
        pid = find_game(&game);
    }
    if (pid <= 0)
        STOP(NG_INJ_NO_GAME, "no supported game was started in %u s", wait_seconds);
    r->game = game, r->pid = pid, r->pid_start = ng_inject_proc_start(pid);
    ng_bb("launch: game process seen, pid %d (%s)", (int)pid, game->name);
    if (starting && !starting()) /* the loader leaves this start alone (loader/life.c): nothing is written */
        STOP(NG_INJ_LEFT, "this game start is left as it is");
    if (!game->register_stub || !game->display_bytes)
        STOP(NG_INJ_OTHER_VERSION, "the profile of this game has no register import");

    /* the game's program is mapped and linked within moments; until then reads fail or show an unlinked slot. Of the
     * kernel only the base address is asked here. The system's functions are looked up with the game held stopped,
     * right before the writes: a lookup walks the game's list of modules in the kernel with no lock, and while the game
     * starts that list changes (crash1.json cause 3). When one is not there yet, the game is resumed and the look
     * begins again (`look`), within the same 15 s. The lines up to the stop are written without fsync: the game races
     * to its first register call meanwhile (loader/blackbox.h) */
    uint64_t base = 0, original = 0, slot = 0;
    struct ng_launch l;
    memset(&l, 0, sizeof l);
    int ready = 0, shape_ok = 0, foreign = 0, hold_fails = 0;
    unsigned t = 0;
    ng_bb_nosync("launch: about to look for the register import in pid %d", (int)pid);
look:
    for (ready = 0; t < 15000 && !ready; t += 10) {
        sleep_ms(10);
        if (gone(pid)) {
            bb_gone(pid, "while it started");
            STOP(NG_INJ_GAME_GONE, "the game ended while it started");
        }
        if (!base && proc_ok(pid))
            base = (uint64_t)kernel_dynlib_mapbase_addr(pid, 0);
        else if (!base && proc_refused(pid)) /* not asked again each 10 ms: no answer would change */
            STOP(NG_INJ_INTERNAL, NG_STALE_WHY);
        if (!base)
            continue;
        uint8_t jump[6];
        int32_t rel;
        if (rd(pid, base + game->register_stub, jump, 6) != 0)
            continue;
        memcpy(&rel, jump + 2, 4);
        shape_ok = jump[0] == 0xff && jump[1] == 0x25 &&
                   base + game->register_stub + 6 + (int64_t)rel == base + game->register_slot;
        if (!shape_ok)
            continue; /* not there yet, or another version: the loop's end tells */
        slot = base + game->register_slot;
        if (rd(pid, slot, &original, 8) != 0 || !original)
            continue;
        /* into the game's own code: another mod's launch hook is there before NG's (ps5-mvfg's is in the padding) */
        foreign = original >= base && original < base + game->image_end;
        if (foreign)
            continue;
        ready = 1;
    }
    r->waited_ms = t;
    if (!ready) {
        if (base && !shape_ok)
            STOP(NG_INJ_OTHER_VERSION, "the register import is not where version %s has it", game->version);
        if (foreign) {
            const char *mod = ng_life_mark(game, pid, base, rd);
            STOP(NG_INJ_BUSY, "another mod hooked this game's start before NG (%s): NG and it cannot both take it. Start the "
                 "game again without it", mod ? mod : "its hook is in the game's code padding; ps5-mvfg does this");
        }
        STOP(NG_INJ_NO_SYMBOL, "the game did not link its register import in 15 s");
    }

    const uint64_t shared_at = base + game->shared_at;
    if (NG_LAUNCH_OFFSET + sizeof l > game->shared_bytes)
        STOP(NG_INJ_INTERNAL, "the launch block does not fit the profile");
    {
        uint64_t spare_at = shared_at;
        uint32_t first = 0;
        int state = ng_life_zero(pid, spare_at, game->shared_bytes, rd, &first);
        if (state == 1)
            spare_at = base + game->other_fg_at, state = ng_life_zero(pid, spare_at, game->other_fg_bytes, rd, &first);
        if (state != 1) { /* in use (the mod named, when known), or not read: this one read decides */
            const char *other = state == 0 ? ng_gametab_other_mod(game, &(struct ng_patch_io){ pid, base, rd, wr }) : NULL;
            if (other)
                STOP(NG_INJ_BUSY, "%s", other);
            const char *mod = state == 0 ? ng_life_mark(game, pid, base, rd) : NULL;
            return spare_refused(pid, base, spare_at, state, first, mod, 0, r->why, sizeof r->why);
        }
    }
    const uint32_t pad_bytes = game->pad_hi - game->pad_lo;
    uint8_t *pad = malloc(pad_bytes);
    if (!pad || rd(pid, base + game->pad_lo, pad, pad_bytes) != 0) {
        free(pad);
        STOP(NG_INJ_INTERNAL, "the game's code padding cannot be read");
    }
    /* NG's pieces in the code padding, planned together before any of them is written (loader/patch.c
     * ng_patch_plan_pad): the launch blob, the flip stub and the upscaler's piece the probe writes later, and the menu's
     * code. One at a time (before), the launch blob could take the room the flip stub needed (beta1: a padding partly in
     * use, "no free place of 1912 bytes"). The places of the probe's two are held in the stop below. With no room for
     * all, Anti-Lag's blob goes first when that keeps the menu's code at the level the menu's code out reaches, else the
     * menu's code (the rows stay out), then the blob; with no room for the other three nothing is written: frame generation is off for this start and the
     * game runs as it ships */
    const struct ng_patch_io pio = { pid, base, rd, wr };
    struct ng_place_piece pc[NG_PLACE_PIECES] = { { "launch blob", ng_regstub_bin_len, 0 },
                                                  { "flip stub", ng_stub_bin_len, 0 },
                                                  { "upscaler piece", apply_room(game), 0 },
                                                  { "menu code", ng_gametab_code_bytes(game, &pio), 0 } };
    const uint32_t menu_asked = pc[3].bytes;
    char menu_why[200] = "";
    /* the fallbacks (which of the menu's code and Anti-Lag's blob goes first) and the places kept clear of the XML
     * lines and the built-in patches: loader/patch.c */
    const int planned_level = ng_patch_plan_launch(game, pad, pc, apply_piece_len(game), menu_why, sizeof menu_why);
    free(pad);
    if (planned_level < 0)
        STOP(NG_INJ_NO_ROOM, "%s: the game runs as it ships", ng_patch_pad_room());
    const int pad_room = pc[2].bytes == apply_room(game);
    const uint32_t place = pc[0].at;
    const uint64_t stub_at = base + place;

    /* the game's memory budget: every place must hold the known value, and the game must not have used it yet
     * (it reads it after it registered its buffers) */
    int budget_n = 0, budget_ok = game->budget_value != 0;
    for (; budget_n < 12 && game->budget_at[budget_n]; budget_n++) {
        uint64_t v = 0;
        if (rd(pid, base + game->budget_at[budget_n], &v, 8) != 0 || v != game->budget_value)
            budget_ok = 0;
    }
    if (!budget_n)
        budget_ok = 0;

    l.magic = NG_LAUNCH_MAGIC;
    l.fn_register = original;
    l.direct_end = (uint64_t)sceKernelGetDirectMemorySize();
    l.block_bytes = game->display_bytes;
    /* no room made in the game: nothing is taken, unless the profile says the game's own startup hook can spare the
     * blocks (PBZ, v0.3's four) */
    l.blocks_want = game->launch_blocks ? (game->launch_blocks > NG_LAUNCH_BLOCKS ? NG_LAUNCH_BLOCKS : game->launch_blocks)
                                        : budget_ok ? NG_LAUNCH_BLOCKS : 0;
    l.display_want = NG_LAUNCH_SHOWN;

    uint8_t stub[0x1000];
    if (ng_regstub_bin_len > sizeof stub)
        STOP(NG_INJ_INTERNAL, "the launch blob inside the loader is too large");
    memcpy(stub, ng_regstub_bin, ng_regstub_bin_len);
    const uint64_t placeholder = NG_REGSTUB_PLACEHOLDER, launch_at = shared_at + NG_LAUNCH_OFFSET;
    int patched = 0;
    for (unsigned i = 0; i + 8 <= ng_regstub_bin_len; i++)
        if (!memcmp(stub + i, &placeholder, 8)) {
            memcpy(stub + i, &launch_at, 8);
            patched++;
        }
    if (patched != 1)
        STOP(NG_INJ_INTERNAL, "the launch blob inside the loader is damaged");

    /* a game that is gone once stopped is ending; one that does not stop in time runs on: nothing is written either
     * way, and only the first is reported as ended (crash1.json change 11). One that runs on was resumed: it is
     * stopped again after the look below, as for the system's functions not linked yet, up to NG_HOLD_TRIES stops
     * within the 15 s, never when it is traced (loader/hold.h) */
    ng_bb_nosync("launch: about to stop pid %d for the lookups and the launch writes", (int)pid);
    const long long stop_t0 = ng_bb_ms();
    const int held = hold(pid, r->pid_start);
    if (held == NG_INJ_GAME_GONE) {
        bb_gone(pid, "at the stop for the launch writes");
        STOP(NG_INJ_GAME_GONE, "the game ended while it started (it was gone at the stop for the write)");
    }
    if (held != 0) {
        hold_fails++;
        t += (unsigned)(ng_bb_ms() - stop_t0);
        if (ng_hold_again(hold_fails, stop_seen.traced, t, 15000)) {
            ng_bb_nosync("launch: pid %d did not stop in time (%d of %d): resumed, about to try again", (int)pid,
                         hold_fails, NG_HOLD_TRIES);
            sleep_ms(90);
            t += 90;
            goto look;
        }
        char line[512];
        ng_stop_seen_text(line, sizeof line, (int)pid, hold_fails, &stop_seen);
        ng_bb("%s", line);
        ng_bb("launch: pid %d did not stop in time and runs on: nothing written", (int)pid);
        ng_stop_why(r->why, sizeof r->why, hold_fails, &stop_seen);
        return NG_INJ_WRITE;
    }
    /* The console and the mode this start is made for, now that the game runs (the caller: the settings, the preset,
     * the patches' settings): the direct memory this process reads is the console's only with a game there, and the
     * game's "is a PS5 Pro" check shows whether another tool told it "base PS5" (read only: NG writes nothing there).
     * Asked again in each stop of this launch (the look below may resume the game and stop it again) */
    uint8_t check[16];
    const int model = ng_patch_model((long long)l.direct_end);
    const int told = game->pro_check && rd(pid, base + game->pro_check, check, sizeof check) == 0 && ng_console_told_base(check);
    const int mode = decide ? decide(model, told) : 0;
    /* common/ng_launch.h: a 120 Hz mode on a screen known to offer none starts as 30 to 60 (hz_want 2 says so) */
    const int run = ng_mode_launch(mode, screen);
    const int lift = ng_mode_lifts(run), hz120 = ng_mode_asks_120hz(run);
    r->mode_launch = run;
    /* a mode above 30 FPS or Unlocked: the game's frame limit lifted (every place as expected, or none); 120 Hz asked
     * for in the two modes that add frames at 120 */
    int unlock_n = 0, unlock_ok = lift;
    for (; unlock_ok && unlock_n < 4 && game->unlock[unlock_n].at; unlock_n++) {
        uint8_t have[8];
        const struct ng_patch *p = &game->unlock[unlock_n];
        if (rd(pid, base + p->at, have, p->bytes) != 0 || memcmp(have, p->was, p->bytes))
            unlock_ok = 0;
    }
    unlock_ok = unlock_ok && unlock_n;
    /* its two functions are looked up below, in every mode: the blob asks the screen at each start */
    l.hz_want = hz120 ? 1u : ng_mode_asks_120hz(mode) ? 2u : 0u;
    r->unlock = lift ? (unlock_ok ? 1 : -1) : 0;
    /* the one line with fsync while the game is held (it also puts the lines above on the disk): the whole plan */
    ng_bb("launch: stopped; console %s%s, mode %d, made for %d; about to look up the system's functions and the video "
          "output's (120 Hz %s), then write the launch block at %#llx, the launch blob at %#llx, the memory budget (%d "
          "places), the frame limit (%d places), the patches, the menu rows and the register slot at %#llx",
          model == NG_MODEL_PRO ? "PS5 Pro" : model == NG_MODEL_BASE ? "base PS5" : "not known (state/console.txt)",
          told ? ", the game was told base PS5 by another tool" : "", mode, run,
          hz120 ? "asked for" : l.hz_want == 2 ? "not asked: the screen had none at the starts before" : "not asked",
          (unsigned long long)launch_at, (unsigned long long)stub_at,
          budget_ok ? budget_n : 0, unlock_ok ? unlock_n : 0, (unsigned long long)slot);
    /* the skip marker on the disk before the first write (loader/life.c): not earlier, the game raced then */
    if (ng_life_sync() < 0)
        ng_bb_nosync("launch: the skip marker could not be put on the disk");
    if (proc_ok(pid)) { /* the kernel's record of the game is the system's: else nothing is looked up and found */
        if (!l.fn_alloc_direct)
            l.fn_alloc_direct = symbol(pid, kernel_libs, "sceKernelAllocateDirectMemory", NULL);
        if (!l.fn_map_direct)
            l.fn_map_direct = symbol(pid, kernel_libs, "sceKernelMapDirectMemory", NULL);
        if (!l.fn_munmap)
            l.fn_munmap = symbol(pid, kernel_libs, "sceKernelMunmap", NULL);
        if (!l.fn_release_direct)
            l.fn_release_direct = symbol(pid, kernel_libs, "sceKernelReleaseDirectMemory", NULL);
        if (!l.fn_output_supported)
            l.fn_output_supported = symbol(pid, video_libs, "sceVideoOutIsOutputSupported", NULL);
        if (!l.fn_configure_output)
            l.fn_configure_output = symbol(pid, video_libs, "sceVideoOutConfigureOutput", NULL);
    }
    if (gone(pid)) { /* closed during the lookups (a held stop does not block SIGKILL): nothing written */
        resume(pid);
        bb_gone(pid, "during the lookups in the launch stop");
        STOP(NG_INJ_GAME_GONE, "the game ended while it started (during the lookups)");
    }
    if (!l.fn_alloc_direct || !l.fn_map_direct || !l.fn_munmap || !l.fn_release_direct) {
        ng_bb_nosync("launch: not all of the system's memory functions are there yet (alloc %d map %d unmap %d release "
                     "%d): about to resume pid %d, nothing written", !!l.fn_alloc_direct, !!l.fn_map_direct,
                     !!l.fn_munmap, !!l.fn_release_direct, (int)pid);
        resume(pid);
        if (t >= 15000)
            STOP(NG_INJ_NO_SYMBOL, "the game did not link the system's memory functions in 15 s");
        sleep_ms(90); /* not a stop every 10 ms while the game starts */
        t += 90;
        goto look; /* the found ones stay in l */
    }
    r->wrote = 1; /* from here on NG's pieces may be in the game (loader/life.c: the skip marker) */
    int ok = wr(pid, launch_at, &l, sizeof l) == 0 && wr(pid, stub_at, stub, ng_regstub_bin_len) == 0;
    if (ok && l.fn_configure_output) {
        /* find the game's GOT slots for the system video functions: SetFlipRate is the game's 60/120 selector in the
         * video output path; log its slot and the ConfigureOutput slot */
        const uint64_t set_rate = symbol(pid, video_libs, "sceVideoOutSetFlipRate", NULL);
        uint64_t set_rate_slot = 0;
        const uint64_t lo = base + game->register_slot - 0x40000, hi = base + game->flip_slot + 0x40000;
        for (uint64_t a = lo; a < hi; a += 8) {
            uint64_t v = 0;
            if (rd(pid, a, &v, 8) == 0 && (v == l.fn_configure_output || (set_rate && v == set_rate))) {
                if (set_rate && v == set_rate && !set_rate_slot)
                    set_rate_slot = a;
                ng_bb_nosync("launch: GOT at %#llx -> %#llx (%s)", (unsigned long long)a, (unsigned long long)v,
                             v == l.fn_configure_output ? "ConfigureOutput" : "SetFlipRate");
            }
        }
        if (set_rate)
            ng_bb_nosync("launch: sceVideoOutSetFlipRate at %#llx", (unsigned long long)set_rate);
        /* force 120 Hz after the prologue, at the mode-consuming mov rdx,r13 (fn+0x4c): only when a 120 Hz mode is
         * requested, and only if the bytes at fn+0x4c match the expected FW 13.60 sequence (or an earlier NG jump to
         * this same cave). The system library is shared/persistent across launches, so never write blindly on other
         * firmwares. */
        if (hz120) {
            static const uint8_t orig11[11] = { 0x4c, 0x89, 0xea, 0x4c, 0x89, 0xe1, 0x4d, 0x89, 0xf8, 0xff, 0xd0 };
            const uint64_t fn = l.fn_configure_output;
            const uint64_t cave_at = (base + game->pad_hi - 0x40) & ~15ull; /* the end of the code padding, clear of the stubs */
            if (cave_at + 0x20 <= base + game->pad_hi) {
                static const uint8_t head[13] = { 0xba, 0x0f, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xe1, 0x4d, 0x89, 0xf8, 0xff, 0xd0 };
                uint8_t have[11], cave[18], patch[11];
                const int32_t back_rel = (int32_t)((int64_t)(fn + 0x57) - (int64_t)(cave_at + 18));
                const int32_t to_cave = (int32_t)((int64_t)cave_at - (int64_t)(fn + 0x4c + 5));
                memcpy(cave, head, sizeof head);
                cave[13] = 0xe9;
                memcpy(cave + 14, &back_rel, 4);
                patch[0] = 0xe9;
                memcpy(patch + 1, &to_cave, 4);
                memset(patch + 5, 0x90, 6);
                if (rd(pid, fn + 0x4c, have, sizeof have) != 0) {
                    ng_bb_nosync("launch: could not read %#llx+0x4c; 120 Hz trampoline skipped",
                                 (unsigned long long)fn);
                } else if (memcmp(have, orig11, sizeof orig11) != 0 && memcmp(have, patch, sizeof patch) != 0) {
                    ng_bb_nosync("launch: %#llx+0x4c bytes %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x do not match; 120 Hz trampoline skipped",
                                 (unsigned long long)fn, have[0], have[1], have[2], have[3], have[4], have[5], have[6],
                                 have[7], have[8], have[9], have[10]);
                } else if (wr(pid, cave_at, cave, sizeof cave) == 0 && wr(pid, fn + 0x4c, patch, sizeof patch) == 0) {
                    ng_bb_nosync("launch: forced 120 Hz after the prologue at %#llx (cave %#llx)",
                                 (unsigned long long)fn, (unsigned long long)cave_at);
                } else {
                    ng_bb_nosync("launch: could not write the 120 Hz trampoline at %#llx (cave %#llx)",
                                 (unsigned long long)fn, (unsigned long long)cave_at);
                }
            } else {
                ng_bb_nosync("launch: no room for the 120 Hz cave after the padstub (cave %#llx, pad end %#llx)",
                             (unsigned long long)cave_at, (unsigned long long)(base + game->pad_hi));
            }
            /* In 120 Hz modes, block the game from re-applying a 60/30 Hz flip rate through its SetFlipRate GOT slot
             * (UE5 Performance mode sets rate=1 on 120 Hz, which caps 2x FG to 30->60). NG calls fn_set_flip_rate
             * directly so NG's own rate control and restore stay unaffected. */
            if (set_rate && set_rate_slot && cave_at + 0x30 <= base + game->pad_hi) {
                const uint64_t rcave_at = cave_at + 0x20;
                uint8_t rcave[14] = { 0x31, 0xf6, 0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xe0 };
                memcpy(rcave + 4, &set_rate, 8);
                if (wr(pid, rcave_at, rcave, sizeof rcave) == 0 && wr(pid, set_rate_slot, &rcave_at, 8) == 0)
                    ng_bb_nosync("launch: hooked SetFlipRate GOT at %#llx -> %#llx (force rate=0 in 120 Hz mode)",
                                 (unsigned long long)set_rate_slot, (unsigned long long)rcave_at);
                else
                    ng_bb_nosync("launch: could not hook SetFlipRate GOT at %#llx", (unsigned long long)set_rate_slot);
            }
            /* PBZ native 120 Hz switch (FAgcViewport): in Performance/Quality mode PBZ skips its own
             * sceVideoOutSetConfigureOptionsDefault + sceVideoOutConfigureOutput(handle, 15, &opt) path because
             * desired_hz != 120. Force cl=1 (at +0x7b7e2d3) and nop jne set_60hz (at +0x7b7e310) when hz120 is on. */
            if (game->direct.call) {
                static const uint8_t was1[3] = { 0x0f, 0x94, 0xc1 }, now1[3] = { 0xb1, 0x01, 0x90 };
                static const uint8_t was2[2] = { 0x75, 0x69 }, now2[2] = { 0x90, 0x90 };
                static const uint8_t was3[6] = { 0x41, 0xbf, 0x01, 0x00, 0x00, 0x00 };
                static const uint8_t now3[6] = { 0x41, 0xbf, 0x0f, 0x00, 0x00, 0x00 };
                uint8_t cur1[3], cur2[2], cur3[6];
                if (rd(pid, base + 0x7b7e2d3, cur1, 3) == 0 && rd(pid, base + 0x7b7e310, cur2, 2) == 0 &&
                    (memcmp(cur1, was1, 3) == 0 || memcmp(cur1, now1, 3) == 0) &&
                    (memcmp(cur2, was2, 2) == 0 || memcmp(cur2, now2, 2) == 0) &&
                    wr(pid, base + 0x7b7e2d3, now1, 3) == 0 && wr(pid, base + 0x7b7e310, now2, 2) == 0)
                    ng_bb_nosync("launch: patched PBZ native 120 Hz switch (+0x7b7e2d3, +0x7b7e310)");
                else
                    ng_bb_nosync("launch: PBZ native 120 Hz switch bytes did not match; skipped");
                if (rd(pid, base + 0x7b88896, cur3, 6) == 0 &&
                    (memcmp(cur3, was3, 6) == 0 || memcmp(cur3, now3, 6) == 0) &&
                    wr(pid, base + 0x7b88896, now3, 6) == 0)
                    ng_bb_nosync("launch: patched PBZ Set120HzOutput (+0x7b88896: mode 1 -> 15)");
                else
                    ng_bb_nosync("launch: PBZ Set120HzOutput bytes did not match; skipped");
            }
        }
    }
    uint64_t now = 0;
    ok = ok && rd(pid, slot, &now, 8) == 0 && now == original;
    if (ok && budget_ok)
        ng_bb_nosync("launch: about to lower the memory budget (%d places)", budget_n);
    /* *_tried: the places a write was sent to. One that failed may have gone in all the same (loader/undo.h), so the
     * put-back below covers it too */
    int budget_tried = 0, unlock_tried = 0;
    for (int i = 0; ok && budget_ok && i < budget_n; i++) {
        budget_tried = i + 1;
        ok = wr(pid, base + game->budget_at[i], &game->budget_lowered, 8) == 0;
        r->budget_places += ok;
    }
    if (ok && unlock_ok)
        ng_bb_nosync("launch: about to lift the frame limit (%d places)", unlock_n);
    int unlocked = 0;
    for (int i = 0; ok && unlock_ok && i < unlock_n; i++) {
        unlock_tried = i + 1;
        ok = wr(pid, base + game->unlock[i].at, game->unlock[i].now, game->unlock[i].bytes) == 0;
        unlocked += ok;
    }
    /* the register slot before the patches and the rows (the game is held: nothing runs until the resume), so that a
     * slot that is not NG's takes none of them in. A slot whose write did not read back is decided by what it holds
     * (loader/undo.h): one that may point at the blob keeps the launch's writes, as the blob may take the memory the
     * budget made room for */
    enum ng_slot_state slot_in = NG_SLOT_GAME;
    if (ok) {
        ng_bb_nosync("launch: about to set the register slot at %#llx (hook in)", (unsigned long long)slot);
        slot_in = ng_slot_hook(rd, wr, pid, slot, stub_at, original);
        if (slot_in == NG_SLOT_UNKNOWN && ng_slot_back(rd, wr, pid, slot, stub_at, original) == NG_SLOT_GAME)
            slot_in = NG_SLOT_GAME;
        if (slot_in == NG_SLOT_UNKNOWN)
            ng_bb_nosync("launch: the register slot did not read back as written and could not be put back: taken as "
                         "hooked, the launch's writes stay");
        ok = slot_in != NG_SLOT_GAME;
    }
    if (!ok && (unlock_tried || budget_tried)) { /* all or none: the frame limit and the budget as the game had them */
        const int undo_failed = ng_launch_undo(game, wr, pid, base, unlock_tried, budget_tried);
        ng_bb_nosync("launch: a write failed: the frame limit (%d places, %d in) and the memory budget (%d places, %d in) "
                     "put back%s", unlock_tried, unlocked, budget_tried, r->budget_places,
                     undo_failed ? ", NOT all of them" : "");
        r->budget_places = 0;
    }
    /* the places planned for the probe's flip stub and upscaler's piece: held with NG_PLACE_HELD bytes (loader/place.h)
     * before the patches, so that neither a patch nor another tool's search takes them; no XML line and no built-in
     * patch may change any planned place, the menu's code's included (loader/patch.c keep_hit, apply_one). The probe
     * takes them while they still are held, else it searches */
    memset(&planned, 0, sizeof planned);
    if (ok) {
        planned.pid = pid, planned.start = r->pid_start, planned.pad_room = pad_room;
        planned.stub = (struct ng_place_hold){ base + pc[1].at, pc[1].bytes, 0, 0, 0, 0 };
        planned.apply = (struct ng_place_hold){ base + pc[2].at, pad_room ? pad_blob_at(game) : apply_piece_len(game), pad_blob_at(game),
                                                pad_room ? ng_padstub_bin_len : 0, 0, 0 };
        ng_bb_nosync("launch: about to hold the places planned for the flip stub at %#llx and the upscaler's piece at "
                     "%#llx (the menu's code %#x)", (unsigned long long)planned.stub.at,
                     (unsigned long long)planned.apply.at, pc[3].at);
        if (ng_place_hold(&planned.stub, pid, wr) != 0 || ng_place_hold(&planned.apply, pid, wr) != 0)
            ng_bb_nosync("launch: the planned places could not all be held: the probe searches again");
    }
    /* the game's own patches and the players' XML patches, in the same stop, only with NG's hook in (some are made for
     * NG's mode); each all or none (loader/patch.c) */
    if (ok) {
        ng_bb_nosync("launch: about to write the game patches and the XML patches");
        ng_patch_launch(game, &(struct ng_patch_io){ pid, base, rd, wr }, (long long)l.direct_end, r->budget_places, place,
                        ng_regstub_bin_len);
    }
    /* FGNG's rows in the game's Settings menu: the same stop, all or none, clear of the places the probe's two pieces
     * will take (loader/gametab.c) */
    if (ok) {
        ng_bb_nosync("launch: about to write FGNG's rows into the game's Settings menu");
        if (menu_asked) /* the place planned with the others (after decide(): ng_gametab_prepare clears it) */
            ng_gametab_plan(pc[3].at, menu_why);
        ng_gametab_launch(game, &(struct ng_patch_io){ pid, base, rd, wr }, ng_stub_bin_len, apply_room(game));
    }
    ng_bb_nosync("launch: about to resume pid %d (writes %s)", (int)pid, ok ? "all in" : "failed, the slot unchanged");
    resume(pid);
    ng_bb("launch: resumed pid %d (the lines of the stop are on the disk with this one)", (int)pid);
    if (!ok)
        STOP(NG_INJ_WRITE, "a write into the game failed; the register slot was not changed and the launch's changes "
             "were put back");
    r->hooked = 1;
    r->stub_at = stub_at;
    ng_bb_nosync("launch: waiting for the game's register call");

    /* the game's first register call comes within seconds. If none comes, the game registered before the hook
     * was in: the blob stays (it only forwards), and this start of the game runs without NG's memory. */
    for (int i = 0; i < 1500; i++) { /* 30 s */
        sleep_ms(20);
        if (gone(pid)) { /* asked each pass: no menu row write (gametab) and no read into a game on its way out */
            bb_gone(pid, "while NG waited for its register call");
            STOP(NG_INJ_GAME_GONE, "the game ended while it started");
        }
        ng_gametab_poll();
        if (rd(pid, launch_at, &r->launch, sizeof r->launch) != 0)
            continue;
        if (r->launch.calls)
            break;
    }
    if (!r->launch.calls)
        STOP(NG_INJ_TOO_LATE, "the game did not register its scan-out buffers in 30 s after the hook: it was too late");
    ng_bb("launch: register call seen (calls %u)", r->launch.calls);
    /* the call is counted when it begins; with the 120 Hz request in it (the screen changes its mode) it takes
     * seconds to end. Then a second call can follow at once (11.60) */
    for (int i = 0; i < 500 && !r->launch.expanded && !r->launch.fallback; i++) { /* 10 s */
        sleep_ms(20);
        if (rd(pid, launch_at, &r->launch, sizeof r->launch) != 0 && gone(pid)) {
            bb_gone(pid, "while its register call ran");
            STOP(NG_INJ_GAME_GONE, "the game ended while it started");
        }
    }
    sleep_ms(200);
    rd(pid, launch_at, &r->launch, sizeof r->launch);
    ng_bb("launch: done (calls %u, blocks %u, expanded %u, fallback %u, 120 Hz: asked %u offered %#x answer %#x)",
          r->launch.calls, r->launch.blocks, r->launch.expanded, r->launch.fallback, r->launch.hz_asked,
          (unsigned)r->launch.hz_supported, (unsigned)r->launch.hz_rc);
    /* a 120 Hz mode, and the screen gave no 120 Hz: this start runs as 30 to 60 (the core by the same answer), so the
     * game's own frame limit comes back. The mode's other launch patches (the upscaler's and graphics' autos) are in
     * the game's code and stay until its next start, which is made for 30 to 60 (loader/screen.c) */
    r->base = base;
    if (r->unlock > 0 && !gone(pid)) { /* read only: what the game's own writers divide by (status frame_step_count=) */
        r->step_count = step_count(game, pid, base, rd);
        ng_bb("launch: the game's frame step count N %d (-1: not read yet)", (int)r->step_count);
    }
    /* the switch limit_back (off by default): N is not in the dump, so the game's own step is not known to be 1/30 */
    if (r->unlock > 0 && ng_mode_run(run, &r->launch) == 0 && game->unlock_data && !gone(pid)) {
        if (!step_back_on) {
            ng_bb("launch: no 120 Hz output: the game's frame limit stays lifted (limit_back=0)");
        } else {
            ng_bb_nosync("launch: no 120 Hz output: about to put the game's frame limit back (1 / %d)", (int)r->step_count);
            r->limit_back = step_back(game, pid, base, r->step_count);
            ng_bb("launch: the game's frame limit %s", r->limit_back > 0 ? "is back" : "could NOT be put back");
        }
    }
    return NG_INJ_OK;
}

/* the live render's ways into the game (loader/live.c): its writes go in with the game held, as the probe's own */
static pid_t live_pid;
static long long live_pid_start;

static int live_hold(void)
{
    return hold(live_pid, live_pid_start);
}

static void live_resume(void)
{
    resume(live_pid);
}

static void live_note(const char *line)
{
    ng_bb("%s", line);
}

int ng_inject_held(pid_t pid, long long start, void (*fn)(void *arg), void *arg, char *why, size_t cap)
{
    static unsigned char buf[8192];
    const struct kinfo_proc *ki = pid > 0 ? proc_record(pid, buf, sizeof buf) : NULL;
    if (pid <= 0 || game_ended(pid) || !ki) {
        snprintf(why, cap, "the game is not there");
        return -1;
    }
    if (ki->ki_flag & P_TRACED) { /* its debugger may let it run at any moment (loader/hold.h) */
        snprintf(why, cap, "a debugger is attached to the game, so NG cannot hold it");
        return -1;
    }
    const int held = hold(pid, start);
    if (held != 0) {
        snprintf(why, cap, "%s", held == NG_INJ_GAME_GONE ? "the game ended" : "the game could not be held");
        return -1;
    }
    fn(arg);
    resume(pid);
    return 0;
}

void ng_inject_image_out(pid_t pid, long long start)
{
    if (pid <= 0 || !ng_gametab_image_in() || gone(pid))
        return;
    ng_bb("about to stop pid %d to take the pause image's hook out (the loader ends without the core's stop)", (int)pid);
    if (hold(pid, start) == 0) { /* any other answer: hold() resumed the game, or sent it no signal */
        if (!gone(pid))
            ng_gametab_image_out();
        ng_bb_nosync("about to resume pid %d (the pause image's hook out)", (int)pid);
        resume(pid);
    }
}

int ng_inject_flip_linked(pid_t pid)
{
    const struct ng_game *game = NULL;
    if (pid <= 0 || find_game(&game) != pid || gone(pid) || !proc_ok(pid))
        return 0;
    const uint64_t base = (uint64_t)kernel_dynlib_mapbase_addr(pid, 0);
    uint64_t now = 0;
    if (!base || rd(pid, base + game->flip_slot, &now, 8) != 0 || !now)
        return 0;
    return now < base || now >= base + game->image_end; /* the lazy link points into the game until the first call */
}

/* the game's "is a PS5 Pro" check as it is now (r->told_now), in a stop */
static void pro_told(struct ng_inject_result *r, const struct ng_game *game, pid_t pid, uint64_t base)
{
    uint8_t check[16];
    if (!game->pro_check || rd(pid, base + game->pro_check, check, sizeof check) != 0)
        return;
    const int told = ng_console_told_base(check);
    if (told && r->told_now != 1)
        ng_bb_nosync("probe: the game's \"is a PS5 Pro\" check answers \"no\" (another tool's write)");
    r->told_now = told;
}

/* a 5-byte `call rel32` at `site` that calls `target`, and whether that is what the game holds there */
static void call_enc(uint64_t site, uint64_t target, uint8_t out[5])
{
    out[0] = 0xe8;
    const int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(site + 5));
    memcpy(out + 1, &rel, 4);
}

static int call_is(pid_t pid, uint64_t site, uint64_t target, uint8_t was[5])
{
    uint8_t now[5], want[5];
    if (rd(pid, site, now, 5) != 0)
        return 0;
    call_enc(site, target, want);
    if (memcmp(now, want, 5) != 0)
        return 0;
    memcpy(was, now, 5);
    return 1;
}

/* the upscaler in use: read only, for the report and its hook */
static void upscaler_find(struct ng_inject_result *r, const struct ng_game *game, pid_t pid, uint64_t base)
{
    r->upscaler_which = -1;
    if (game->direct.call) {
        uint8_t now[5], want[5];
        r->upscaler_apply = game->upscaler[0].apply;
        r->upscaler_object = r->upscaler_table = 0;
        call_enc(base + game->direct.call, base + game->upscaler[0].apply, want);
        if (rd(pid, base + game->direct.call, now, 5) == 0)
            r->upscaler_which = memcmp(now, want, 5) == 0 ? 0 : -1;
        else
            r->upscaler_which = 0; /* a read of code can fail here: the held probe checks it again */
        return;
    }
    if (!game->upscaler_active)
        return;
    uint64_t object = 0, table = 0, apply = 0;
    if (rd(pid, base + game->upscaler_active, &object, 8) == 0 && object > base && rd(pid, object, &table, 8) == 0 &&
        table > base && rd(pid, table + 8ull * game->upscaler_slot, &apply, 8) == 0) {
        r->upscaler_object = object - base, r->upscaler_table = table - base, r->upscaler_apply = apply - base;
        for (int i = 0; i < 2; i++)
            if (r->upscaler_object == game->upscaler[i].object && r->upscaler_table == game->upscaler[i].table &&
                r->upscaler_apply == game->upscaler[i].apply)
                r->upscaler_which = i;
    }
}

/* Anti-Lag: the controller read the slot must hold (ps5-mvfg: libScePad's NID YndgXqQVV7c). Only in a stop: a lookup
 * walks the game's list of modules. 0 = the slot is not hooked (r->pad_why says why) */
static uint64_t pad_check(struct ng_inject_result *r, pid_t pid, uint64_t pad_slot, uint64_t pad_original)
{
    static const char *const pad_libs[] = { "libScePad.sprx", NULL };
    const uint64_t pad_read = pad_slot ? symbol(pid, pad_libs, "scePadReadState", "YndgXqQVV7c") : 0;
    if (pad_slot && pad_read != pad_original) {
        snprintf(r->pad_why, sizeof r->pad_why, "%s", pad_read ? "its slot does not hold the system's scePadReadState"
                                                                : "the system's scePadReadState was not found");
        return 0;
    }
    return pad_slot;
}

/* the hooks frame generation needs beyond the flip's: the upscaler's entry (with the UI layer's notes) and the
 * controller read. In a stop, the core's flip hook in */
struct hooks {
    const struct ng_game *game;
    pid_t pid;
    uint64_t base, shared_at, apply_at, apply_stub_at, pad_at, pad_stub_at;
    const struct ng_live_io *live;
    uint64_t pad_slot, pad_original;     /* in: the controller read's slot, checked (0 = none) */
    uint64_t apply_slot, apply_original; /* out */
    /* the direct upscaler's code patches (ng_game.direct): what the game held, for the end */
    int apply_direct, apply_mfsr_on;
    uint8_t apply_call_was[5], apply_depth_was[5], apply_motion_was[5], apply_branch_was[2], apply_mfsr_motion_was[5];
    uint64_t apply_cvar_shadow[11];
    uint32_t apply_cvar_was[11][2];
    int apply_cvar_on[11];
    int32_t run_mode;
    int apply_transient_on;         /* r.RDG.TransientAllocator direct int, if written */
    uint32_t apply_transient_was;
    struct ng_place_hold taken;          /* NG's bytes at apply_stub_at (held early, or the blobs): the end clears them */
};

/* build the upscaler's piece: its apply blob, then the size blob of the live render, then for a direct upscaler the
 * two CreateTexture capture blobs. The placeholders of every blob are patched with the block addresses. 1 = every
 * required placeholder was found once. */
static int apply_piece_build(const struct ng_game *game, uint64_t block_at, uint64_t live_at, uint64_t create_at,
                             uint64_t mfsr_orig_at, uint8_t *blob, size_t cap, unsigned *size_off, unsigned *depth_off,
                             unsigned *motion_off, unsigned *mfsr_off)
{
    const unsigned len = apply_piece_len(game);
    const unsigned ab_len = apply_blob_len(game);
    const uint64_t mark = NG_APPLYSTUB_PLACEHOLDER, size_mark = NG_SIZESTUB_PLACEHOLDER,
                     cap_mark = NG_PBZCAP_PLACEHOLDER, create_mark = NG_PBZCAP_CREATE_PLACEHOLDER,
                     mfsr_mark = NG_PBZMFSR_PLACEHOLDER, mfsr_orig_mark = NG_PBZMFSR_ORIG_PLACEHOLDER;
    int marks = 0, size_marks = 0;
    if (len > cap)
        return 0;
    memset(blob, 0, len);
    memcpy(blob, apply_blob(game), ab_len);
    for (unsigned i = 0; i + 8 <= ab_len; i++)
        if (!memcmp(blob + i, &mark, 8)) {
            memcpy(blob + i, &block_at, 8);
            marks++;
        }
    *size_off = ng_live_stub_offset(ab_len);
    memcpy(blob + *size_off, ng_sizestub_bin, ng_sizestub_bin_len);
    for (unsigned i = 0; i + 8 <= ng_sizestub_bin_len; i++)
        if (!memcmp(blob + *size_off + i, &size_mark, 8)) {
            memcpy(blob + *size_off + i, &live_at, 8);
            size_marks++;
        }
    *depth_off = *motion_off = *mfsr_off = 0;
    if (game->direct.call) {
        *depth_off = apply_cap_depth_off(game);
        *motion_off = apply_cap_motion_off(game);
        memcpy(blob + *depth_off, ng_pbzcap_depth_bin, ng_pbzcap_depth_bin_len);
        memcpy(blob + *motion_off, ng_pbzcap_motion_bin, ng_pbzcap_motion_bin_len);
        int dm = 0, mm = 0, dc = 0, mc = 0;
        for (unsigned i = 0; i + 8 <= ng_pbzcap_depth_bin_len; i++) {
            if (!memcmp(blob + *depth_off + i, &cap_mark, 8)) {
                memcpy(blob + *depth_off + i, &block_at, 8);
                dm++;
            } else if (!memcmp(blob + *depth_off + i, &create_mark, 8)) {
                memcpy(blob + *depth_off + i, &create_at, 8);
                dc++;
            }
        }
        for (unsigned i = 0; i + 8 <= ng_pbzcap_motion_bin_len; i++) {
            if (!memcmp(blob + *motion_off + i, &cap_mark, 8)) {
                memcpy(blob + *motion_off + i, &block_at, 8);
                mm++;
            } else if (!memcmp(blob + *motion_off + i, &create_mark, 8)) {
                memcpy(blob + *motion_off + i, &create_at, 8);
                mc++;
            }
        }
        if (dm != 1 || mm != 1 || dc != 1 || mc != 1)
            return 0;
        if (game->direct.mfsr_slot) {
            *mfsr_off = apply_mfsr_off(game);
            memcpy(blob + *mfsr_off, ng_pbzmfsrstub_bin, ng_pbzmfsrstub_bin_len);
            int fb = 0, fo = 0;
            for (unsigned i = 0; i + 8 <= ng_pbzmfsrstub_bin_len; i++) {
                if (!memcmp(blob + *mfsr_off + i, &mfsr_mark, 8)) {
                    memcpy(blob + *mfsr_off + i, &block_at, 8);
                    fb++;
                } else if (!memcmp(blob + *mfsr_off + i, &mfsr_orig_mark, 8)) {
                    memcpy(blob + *mfsr_off + i, &mfsr_orig_at, 8);
                    fo++;
                }
            }
            if (fb != 1 || fo != 1)
                return 0;
        }
    }
    return marks == 1 && size_marks == 1;
}

/* a TAutoConsoleVariable<float>: +0x10 points at its two current values. 1 = written, 0 = already that, -1 = not
 * touched. The old values are kept for the end. */
static int cvar_set(pid_t pid, uint64_t object, uint32_t bits, uint64_t *shadow_out, uint32_t old_out[2])
{
    uint64_t shadow = 0;
    uint32_t old[2];
    if (rd(pid, object + 0x10, &shadow, 8) != 0 || !shadow || rd(pid, shadow, old, sizeof old) != 0)
        return -1;
    *shadow_out = shadow;
    old_out[0] = old[0], old_out[1] = old[1];
    if (old[0] == bits && old[1] == bits)
        return 0;
    if (wr(pid, shadow, &bits, 4) != 0 || wr(pid, shadow + 4, &bits, 4) != 0)
        return -1;
    return 1;
}

/* Keep base-PS5 PBZ 60->120 (mode_live == 3 only; 30->60, 40->120 and PS5 Pro untouched) GPU budget & safe
 * TAutoConsoleVariable tuning. Saves originals on first write, restores when leaving mode_live == 3, and publishes
 * the active SecondaryScreenPercentage scale in ng_apply.fov_was so motion shaders match GetSecondaryViewRectSize(). */
static void pbz_drs_tick(pid_t pid, uint64_t base, uint64_t apply_at, int want_cuts)
{
    static pid_t last_pid;
    static uint32_t last_seen[8], orig[8];
    static uint8_t orig_ok[8];
    static int have_seen, applied_now;
    static uint32_t last_fov_bits = ~0u;
    if (pid != last_pid) {
        last_pid = pid;
        have_seen = 0;
        applied_now = 0;
        last_fov_bits = ~0u;
        memset(orig_ok, 0, sizeof orig_ok);
    }
    /* All TAutoConsoleVariable heap-shadow *(obj+0x10) offsets:
     * 0: r.DynamicRes.FrameTimeBudget (float -> 13.5)
     * 1: r.SecondaryScreenPercentage.GameViewport (float -> 70.0)
     * 2: r.HairStrands.Shadow.CastShadowWhenNonVisible (int -> 0)
     * 3: r.Lumen.ScreenProbeGather.ShortRangeAO.DownsampleFactor (int -> 4)
     * 4: r.Lumen.ScreenProbeGather.ShortRangeAO.BentNormal (int -> 0)
     * 5: r.Lumen.ScreenProbeGather.Temporal.MaxRayDirections (int -> 4)
     * 6: r.Nanite.ShadowRaster.PixelsPerEdgeScaling (float -> 150.0)
     * 7: r.SeparateTranslucencyScreenPercentage (float -> 85.0) */
    static const uint32_t objs[8] = {
        0xbe3e840u, 0xbe43ff0u, 0xbd4a790u,
        0xbd7cd50u, 0xbd7cd80u, 0xbd7aac8u,
        0xbd932e0u, 0xbde6930u
    };
    static const uint32_t want[8] = {
        0x41580000u, /* 13.5f */
        0x428c0000u, /* 70.0f (2688x1512 TSR, ~1796x1014 internal) */
        0u,          /* HairStrands.Shadow.CastShadowWhenNonVisible = 0 */
        4u,          /* SRAO DownsampleFactor = 4 */
        0u,          /* SRAO BentNormal = 0 */
        4u,          /* MaxRayDirections = 4 */
        0x43160000u, /* 150.0f Nanite.ShadowRaster.PixelsPerEdgeScaling */
        0x42aa0000u  /* 85.0f SeparateTranslucencyScreenPercentage */
    };
    if (!want_cuts) {
        if (applied_now) {
            uint32_t restored = 0;
            for (int i = 0; i < 8; i++) {
                uint64_t sh = 0;
                if (orig_ok[i] && rd(pid, base + objs[i] + 0x10, &sh, 8) == 0 && sh &&
                    wr(pid, sh, &orig[i], 4) == 0 && wr(pid, sh + 4, &orig[i], 4) == 0)
                    restored |= (1u << i);
            }
            ng_bb("pbz-120: restored original CVars (mask=0x%x)", restored);
            applied_now = 0;
            have_seen = 0;
        }
        if (last_fov_bits != 0u) {
            const uint32_t zero = 0u;
            if (wr(pid, apply_at + offsetof(struct ng_apply, fov_was), &zero, 4) == 0)
                last_fov_bits = 0u;
        }
        return;
    }
    uint64_t sh[8] = { 0 };
    uint32_t cur[8] = { 0 };
    for (int i = 0; i < 8; i++) {
        uint32_t pair[2] = { 0, 0 };
        if (rd(pid, base + objs[i] + 0x10, &sh[i], 8) == 0 && sh[i] && rd(pid, sh[i], pair, sizeof pair) == 0) {
            cur[i] = pair[0];
            if (!orig_ok[i]) {
                orig[i] = pair[0];
                orig_ok[i] = 1;
            }
        }
    }
    uint32_t reapplied = 0;
    for (int i = 0; i < 8; i++) {
        if (sh[i] && cur[i] != want[i] && wr(pid, sh[i], &want[i], 4) == 0 && wr(pid, sh[i] + 4, &want[i], 4) == 0) {
            cur[i] = want[i];
            reapplied |= (1u << i);
            applied_now = 1;
        }
    }
    const uint32_t sec_bits = (sh[1] && cur[1] == want[1]) ? 0x3f333333u : 0u; /* 0.70f when SSP=70% active */
    if (sec_bits != last_fov_bits &&
        wr(pid, apply_at + offsetof(struct ng_apply, fov_was), &sec_bits, 4) == 0)
        last_fov_bits = sec_bits;
    if (!have_seen || reapplied || memcmp(cur, last_seen, sizeof cur) != 0) {
        float b = 0, sec = 0, nsh = 0, stp = 0;
        memcpy(&b, &cur[0], 4);
        memcpy(&sec, &cur[1], 4);
        memcpy(&nsh, &cur[6], 4);
        memcpy(&stp, &cur[7], 4);
        ng_bb("pbz-120 (re=0x%x): Bud=%.2f Sec=%.1f HairSh=%u | SRAO=%u/%u MR=%u NanSh=%.0f SepTr=%.0f",
              reapplied, b, sec, cur[2], cur[3], cur[4], cur[5], nsh, stp);
        memcpy(last_seen, cur, sizeof cur);
        have_seen = 1;
    }
}

/* the upscaler's direct call: patch the call, the two CreateTexture calls, the motion-blur branch and the CVars */
static int pbz_direct_hook(struct ng_inject_result *r, struct hooks *h)
{
    if (access("/data/ps5-fg-ng/pbz-no-direct", F_OK) == 0) {
        ng_bb_nosync("probe: PBZ direct skipped (/data/ps5-fg-ng/pbz-no-direct)");
        return 0;
    }
    const int no_cvars = access("/data/ps5-fg-ng/pbz-no-cvars", F_OK) == 0;
    const struct ng_game *const game = h->game;
    const pid_t pid = h->pid;
    const uint64_t call_site = h->base + game->direct.call;
    const uint64_t depth_site = h->base + game->direct.depth_call;
    const uint64_t motion_site = h->base + game->direct.motion_call;
    const uint64_t create = h->base + game->direct.create_texture;
    const uint64_t call_original = h->base + game->upscaler[0].apply;
    uint8_t call_was[5], depth_was[5], motion_was[5], branch_was[2];
    if (!call_is(pid, call_site, call_original, call_was) || !call_is(pid, depth_site, create, depth_was) ||
        !call_is(pid, motion_site, create, motion_was)) {
        ng_bb_nosync("probe: PBZ direct: a call site is not the game's (call %#llx depth %#llx motion %#llx)",
                     (unsigned long long)call_site, (unsigned long long)depth_site, (unsigned long long)motion_site);
        return 0;
    }
    if (game->direct.branch_at &&
        (rd(pid, h->base + game->direct.branch_at, branch_was, 2) != 0 ||
         memcmp(branch_was, game->direct.branch_was, 2) != 0)) {
        ng_bb_nosync("probe: PBZ direct: the motion-blur branch at %#llx is not the game's",
                     (unsigned long long)(h->base + game->direct.branch_at));
        return 0;
    }
    uint8_t blob[APPLY_PIECE_MAX];
    unsigned size_off = 0, depth_off = 0, motion_off = 0, mfsr_off = 0;
    const uint64_t mfsr_orig = game->direct.mfsr_orig ? h->base + game->direct.mfsr_orig : 0;
    if (!apply_piece_build(game, h->apply_at, h->shared_at + NG_LIVE_OFFSET, create, mfsr_orig, blob, sizeof blob,
                           &size_off, &depth_off, &motion_off, &mfsr_off)) {
        ng_bb_nosync("probe: PBZ direct: the apply piece's placeholders did not match");
        return 0;
    }
    struct ng_apply a;
    memset(&a, 0, sizeof a);
    a.magic = NG_APPLY_MAGIC;
    a.fn_original = call_original;
    a.pbz_direct = 1;
    if (wr(pid, h->apply_at, &a, sizeof a) != 0)
        return 0;
    h->taken.piece = apply_piece_len(game);
    h->taken.piece_in = 1;
    if (wr(pid, h->apply_stub_at, blob, apply_piece_len(game)) != 0) {
        static const struct ng_apply none;
        (void)wr(pid, h->apply_at, &none, sizeof none);
        ng_bb_nosync("probe: PBZ direct: the apply piece could not be written at %#llx",
                     (unsigned long long)h->apply_stub_at);
        return 0;
    }
    uint8_t now[5];
    int wrote_call = 0, wrote_depth = 0, wrote_motion = 0, wrote_branch = !game->direct.branch_at || no_cvars;
    call_enc(call_site, h->apply_stub_at, now);
    if (wr(pid, call_site, now, 5) == 0)
        wrote_call = 1;
    call_enc(depth_site, h->apply_stub_at + depth_off, now);
    if (wrote_call && wr(pid, depth_site, now, 5) == 0)
        wrote_depth = 1;
    call_enc(motion_site, h->apply_stub_at + motion_off, now);
    if (wrote_depth && wr(pid, motion_site, now, 5) == 0)
        wrote_motion = 1;
    if (!no_cvars && wrote_motion && game->direct.branch_at &&
        wr(pid, h->base + game->direct.branch_at, game->direct.branch_now, 2) == 0)
        wrote_branch = 1;
    if (!wrote_call || !wrote_depth || !wrote_motion || !wrote_branch) {
        if (wrote_branch)
            (void)wr(pid, h->base + game->direct.branch_at, branch_was, 2);
        if (wrote_motion)
            (void)wr(pid, motion_site, motion_was, 5);
        if (wrote_depth)
            (void)wr(pid, depth_site, depth_was, 5);
        if (wrote_call)
            (void)wr(pid, call_site, call_was, 5);
        uint8_t back[5];
        int safe = rd(pid, call_site, back, 5) == 0 && !memcmp(back, call_was, 5) &&
                   rd(pid, depth_site, back, 5) == 0 && !memcmp(back, depth_was, 5) &&
                   rd(pid, motion_site, back, 5) == 0 && !memcmp(back, motion_was, 5) &&
                   (!game->direct.branch_at ||
                    (rd(pid, h->base + game->direct.branch_at, back, 2) == 0 &&
                     !memcmp(back, game->direct.branch_was, 2)));
        if (safe) {
            static const struct ng_apply none;
            (void)wr(pid, h->apply_at, &none, sizeof none);
        } else {
            ng_bb_nosync("probe: PBZ direct: a code patch failed and could not be put back");
            /* a site still points at the piece: keep the block and leave the hook counted as in */
            h->apply_direct = 1;
            h->apply_slot = call_site;
            h->apply_original = call_original;
            memcpy(h->apply_call_was, call_was, 5);
            memcpy(h->apply_depth_was, depth_was, 5);
            memcpy(h->apply_motion_was, motion_was, 5);
            memcpy(h->apply_branch_was, branch_was, 2);
            r->apply_hooked = 1;
        }
        return 0;
    }
    const uint32_t cvar_value[11] = {
        0u, 0u, 0xbf800000u, 3500u, 0u, 1u, 1u, 1u,
        0u, 0u, 0u,
    };
    const uint32_t cvar_object[11] = {
        0u /* r.TSR.AsyncCompute left at stock (2) for RDNA2 async compute overlap */,
        game->direct.cvar_mb_amount,
        game->direct.cvar_mb_max, 0u /* r.RenderTargetPoolMin left at stock to avoid FrameBuffer OOM */,
        game->direct.cvar_maxfps, game->direct.cvar_sync_interval,
        game->direct.cvar_vsync, game->direct.cvar_ui_alpha_mask,
        0u, 0u, 0u,
    };
    const int force_no_transient = access("/data/ps5-fg-ng/pbz-no-transient", F_OK) == 0;
    for (int i = 0; i < 11; i++) {
        h->apply_cvar_on[i] = -1;
        if (!no_cvars && cvar_object[i])
            h->apply_cvar_on[i] = cvar_set(pid, h->base + cvar_object[i], cvar_value[i], &h->apply_cvar_shadow[i],
                                           h->apply_cvar_was[i]);
        if (!no_cvars && cvar_object[i] && h->apply_cvar_on[i] < 0)
            ng_bb_nosync("probe: PBZ direct: CVar %d at %#llx was not set", i, (unsigned long long)(h->base + cvar_object[i]));
    }
    h->apply_transient_on = 0;
    if (!no_cvars && force_no_transient && game->direct.cvar_rdg_transient) {
        uint32_t was = 0;
        if (rd(pid, h->base + game->direct.cvar_rdg_transient, &was, 4) == 0) {
            const uint32_t zero = 0;
            h->apply_transient_was = was;
            h->apply_transient_on = wr(pid, h->base + game->direct.cvar_rdg_transient, &zero, 4) == 0 ? 1 : -1;
        } else {
            h->apply_transient_on = -1;
        }
        if (h->apply_transient_on < 0)
            ng_bb_nosync("probe: PBZ direct: r.RDG.TransientAllocator at %#llx was not set",
                         (unsigned long long)(h->base + game->direct.cvar_rdg_transient));
        else
            ng_bb_nosync("probe: PBZ direct: r.RDG.TransientAllocator=0 (/data/ps5-fg-ng/pbz-no-transient)");
    } else if (!no_cvars) {
        ng_bb_nosync("probe: PBZ direct: r.RenderTargetPoolMin + r.RDG.TransientAllocator left at stock (per-texture bForceNonTransient)");
    }
    if (no_cvars)
        ng_bb_nosync("probe: PBZ direct: branch/CVars skipped (/data/ps5-fg-ng/pbz-no-cvars)");
    memcpy(h->apply_call_was, call_was, 5);
    memcpy(h->apply_depth_was, depth_was, 5);
    memcpy(h->apply_motion_was, motion_was, 5);
    if (game->direct.branch_at)
        memcpy(h->apply_branch_was, branch_was, 2);
    h->apply_direct = 1;
    h->apply_mfsr_on = 0;
    if (game->direct.mfsr_slot && game->direct.mfsr_orig && game->direct.mfsr_motion_call && mfsr_off) {
        const uint64_t mfsr_slot = h->base + game->direct.mfsr_slot;
        const uint64_t mfsr_motion_site = h->base + game->direct.mfsr_motion_call;
        uint64_t slot_was = 0;
        uint8_t mfsr_motion_was[5];
        if (rd(pid, mfsr_slot, &slot_was, 8) == 0 && slot_was == mfsr_orig &&
            call_is(pid, mfsr_motion_site, create, mfsr_motion_was)) {
            const uint64_t stub_ptr = h->apply_stub_at + mfsr_off;
            uint8_t mfsr_now[5];
            call_enc(mfsr_motion_site, h->apply_stub_at + motion_off, mfsr_now);
            if (wr(pid, mfsr_motion_site, mfsr_now, 5) == 0) {
                if (wr(pid, mfsr_slot, &stub_ptr, 8) == 0) {
                    memcpy(h->apply_mfsr_motion_was, mfsr_motion_was, 5);
                    h->apply_mfsr_on = 1;
                    ng_bb_nosync("probe: PBZ PSSR (SIE_MFSR) hooked at vtable %#llx (stub %#llx, velocity %#llx)",
                                 (unsigned long long)mfsr_slot, (unsigned long long)stub_ptr,
                                 (unsigned long long)mfsr_motion_site);
                } else {
                    (void)wr(pid, mfsr_motion_site, mfsr_motion_was, 5);
                    ng_bb_nosync("probe: PBZ PSSR vtable write failed at %#llx (TSR hook still active)",
                                 (unsigned long long)mfsr_slot);
                }
            }
        } else {
            ng_bb_nosync("probe: PBZ PSSR sites did not match (slot %#llx=%#llx want %#llx)",
                         (unsigned long long)mfsr_slot, (unsigned long long)slot_was, (unsigned long long)mfsr_orig);
        }
    }
    h->apply_slot = call_site;
    h->apply_original = call_original;
    r->apply_hooked = 1;
    ng_bb_nosync("probe: PBZ direct upscaler hooked at %#llx (original %#llx, depth capture %#llx, motion capture %#llx)",
                 (unsigned long long)call_site, (unsigned long long)call_original,
                 (unsigned long long)(h->apply_stub_at + depth_off),
                 (unsigned long long)(h->apply_stub_at + motion_off));
    return 1;
}

/* put a 5-byte call site back to what the game held; 0 = the game's, -1 = neither the game's nor NG's (left alone) */
static int call_unhook(pid_t pid, uint64_t site, uint64_t stub, const uint8_t was[5])
{
    uint8_t now[5], want[5];
    if (rd(pid, site, now, 5) != 0)
        return -1;
    if (!memcmp(now, was, 5))
        return 0;
    call_enc(site, stub, want);
    if (memcmp(now, want, 5) != 0)
        return -1;
    if (wr(pid, site, was, 5) != 0)
        return -1;
    return rd(pid, site, now, 5) == 0 && !memcmp(now, was, 5) ? 0 : -1;
}

/* the direct upscaler's code patches out. 1 = every site is the game's again (the piece may be cleared) */
static int pbz_direct_unhook(pid_t pid, struct hooks *h)
{
    const struct ng_game *const game = h->game;
    int ok = 1;
    if (call_unhook(pid, h->base + game->direct.call, h->apply_stub_at, h->apply_call_was) != 0)
        ok = 0;
    if (call_unhook(pid, h->base + game->direct.depth_call, h->apply_stub_at + apply_cap_depth_off(game),
                    h->apply_depth_was) != 0)
        ok = 0;
    if (call_unhook(pid, h->base + game->direct.motion_call, h->apply_stub_at + apply_cap_motion_off(game),
                    h->apply_motion_was) != 0)
        ok = 0;
    if (h->apply_mfsr_on && game->direct.mfsr_slot) {
        const uint64_t mfsr_slot = h->base + game->direct.mfsr_slot;
        const uint64_t mfsr_orig = h->base + game->direct.mfsr_orig;
        const uint64_t stub_ptr = h->apply_stub_at + apply_mfsr_off(game);
        uint64_t cur_slot = 0;
        if (rd(pid, mfsr_slot, &cur_slot, 8) != 0)
            ok = 0;
        else if (cur_slot == stub_ptr) {
            if (wr(pid, mfsr_slot, &mfsr_orig, 8) != 0)
                ok = 0;
        } else if (cur_slot != mfsr_orig)
            ok = 0;
        if (call_unhook(pid, h->base + game->direct.mfsr_motion_call, h->apply_stub_at + apply_cap_motion_off(game),
                        h->apply_mfsr_motion_was) != 0)
            ok = 0;
    }
    if (game->direct.branch_at) {
        uint8_t now[2];
        if (rd(pid, h->base + game->direct.branch_at, now, 2) != 0)
            ok = 0;
        else if (!memcmp(now, game->direct.branch_now, 2)) {
            if (wr(pid, h->base + game->direct.branch_at, h->apply_branch_was, 2) != 0)
                ok = 0;
        } else if (memcmp(now, h->apply_branch_was, 2) != 0)
            ok = 0;
    }
    for (int i = 0; i < 11; i++)
        if (h->apply_cvar_on[i] > 0 && h->apply_cvar_shadow[i]) {
            (void)wr(pid, h->apply_cvar_shadow[i], &h->apply_cvar_was[i][0], 4);
            (void)wr(pid, h->apply_cvar_shadow[i] + 4, &h->apply_cvar_was[i][1], 4);
        }
    if (h->apply_transient_on > 0 && game->direct.cvar_rdg_transient &&
        wr(pid, h->base + game->direct.cvar_rdg_transient, &h->apply_transient_was, 4) != 0)
        ok = 0;
    return ok;
}

static void hooks_in(struct ng_inject_result *r, struct hooks *h)
{
    const struct ng_game *const game = h->game;
    const pid_t pid = h->pid;
    uint64_t now = 0;
    if (game->direct.call) {
        if (r->upscaler_which >= 0)
            (void)pbz_direct_hook(r, h);
        if (r->apply_hooked)
            r->ui_on = ng_ui_begin(game, pid, h->shared_at + NG_UI_OFFSET, wr);
    } else if (r->upscaler_which >= 0 && apply_piece_len(game) <= APPLY_PIECE_MAX) {
        uint8_t blob[APPLY_PIECE_MAX];
        unsigned size_off = 0, depth_off = 0, motion_off = 0, mfsr_off = 0;
        const uint64_t live_at = h->shared_at + NG_LIVE_OFFSET;
        const int built = apply_piece_build(game, h->apply_at, live_at, 0, 0, blob, sizeof blob, &size_off, &depth_off,
                                            &motion_off, &mfsr_off);
        h->apply_slot = h->base + r->upscaler_table + 8ull * game->upscaler_slot;
        h->apply_original = h->base + r->upscaler_apply;
        struct ng_apply a;
        memset(&a, 0, sizeof a);
        a.magic = NG_APPLY_MAGIC;
        a.fn_original = h->apply_original;
        for (int i = 0; i < 2 && !a.fov_object; i++) /* camera cuts by the field of view: core/scene.c */
            if (game->upscaler[i].fov_last)
                a.fov_object = h->base + game->upscaler[i].object, a.fov_last = game->upscaler[i].fov_last;
        /* the live render's block, and in `a` the LOD bias's places, when the game's code is as NG knows it */
        if (built)
            r->live = ng_live_begin(game, h->live, r->upscaler_which, live_at, h->shared_at + NG_FX_OFFSET,
                                    h->apply_stub_at + size_off, &a);
        ng_bb_nosync("probe: about to hook the upscaler's entry at %#llx (live render %s)", (unsigned long long)h->apply_slot,
                     r->live ? "usable" : "not used");
        int block_in = 0;
        if (built && rd(pid, h->apply_slot, &now, 8) == 0 && now == h->apply_original &&
            wr(pid, h->apply_at, &a, sizeof a) == 0) {
            block_in = 1;
            if (h->taken.piece < apply_piece_len(game))
                h->taken.piece = apply_piece_len(game);
            h->taken.piece_in = 1; /* cleared at the end, whatever the write below did */
            /* the entry is NG's whenever it may point at the blob (loader/undo.h): its blob is never cleared under it */
            if (wr(pid, h->apply_stub_at, blob, apply_piece_len(game)) == 0) {
                enum ng_slot_state in = ng_slot_hook(rd, wr, pid, h->apply_slot, h->apply_stub_at, h->apply_original);
                if (in == NG_SLOT_UNKNOWN &&
                    (in = ng_slot_back(rd, wr, pid, h->apply_slot, h->apply_stub_at, h->apply_original)) != NG_SLOT_GAME)
                    ng_bb_nosync("probe: the upscaler's entry did not read back as written and could not be put back: "
                                 "taken as hooked, its blob stays");
                r->apply_hooked = in != NG_SLOT_GAME;
            }
        }
        /* the block went in and the hook did not (the blob's write failed, or the entry is the game's again): the block
         * out again. Its magic alone tells the core that the upscaler is hooked (core/text.c, motion.c, scene.c), and
         * a hooked game whose calls never count is one that draws no world: the settings card over the game and no
         * counter, for the game's life. The entry is the game's here, so no blob reads the block */
        if (block_in && !r->apply_hooked) {
            static const struct ng_apply none;
            if (wr(pid, h->apply_at, &none, sizeof none) != 0)
                ng_bb_nosync("probe: the upscaler's hook did not go in and its block could not be cleared: the core "
                             "takes the game as hooked");
        }
        /* the game's UI layer: the core notes where the render thread's words go on, this loader looks there */
        if (r->apply_hooked)
            r->ui_on = ng_ui_begin(game, pid, h->shared_at + NG_UI_OFFSET, wr);
    }
    /* the controller read, for Anti-Lag: its blob only calls the core's function once the core gives one */
    if (h->pad_slot && ng_padstub_bin_len <= 0x80) {
        uint8_t blob[0x80];
        const uint64_t mark = NG_PADSTUB_PLACEHOLDER;
        int marks = 0;
        memcpy(blob, ng_padstub_bin, ng_padstub_bin_len);
        for (unsigned i = 0; i + 8 <= ng_padstub_bin_len; i++)
            if (!memcmp(blob + i, &mark, 8)) {
                memcpy(blob + i, &h->pad_at, 8);
                marks++;
            }
        struct ng_pad p;
        memset(&p, 0, sizeof p);
        p.magic = NG_PAD_MAGIC;
        p.fn_original = h->pad_original;
        ng_bb_nosync("probe: about to hook the controller read at %#llx", (unsigned long long)h->pad_slot);
        if (marks == 1 && rd(pid, h->pad_slot, &now, 8) == 0 && now == h->pad_original && wr(pid, h->pad_at, &p, sizeof p) == 0) {
            h->taken.pad = ng_padstub_bin_len, h->taken.pad_in = 1;
            if (wr(pid, h->pad_stub_at, blob, ng_padstub_bin_len) == 0) {
                enum ng_slot_state in = ng_slot_hook(rd, wr, pid, h->pad_slot, h->pad_stub_at, h->pad_original);
                if (in == NG_SLOT_UNKNOWN &&
                    (in = ng_slot_back(rd, wr, pid, h->pad_slot, h->pad_stub_at, h->pad_original)) != NG_SLOT_GAME)
                    ng_bb_nosync("probe: the controller read's slot did not read back as written and could not be put back: "
                                 "taken as hooked, its blob stays");
                r->pad_hooked = in != NG_SLOT_GAME; /* as the upscaler's entry */
            }
        }
        if (!r->pad_hooked)
            snprintf(r->pad_why, sizeof r->pad_why, "a write into the game failed");
    } else if (h->pad_slot) {
        snprintf(r->pad_why, sizeof r->pad_why, "its blob does not fit");
    }
}

/* a Frame Rates change while the game runs (ng_inject_change): written by the probe's resident loop. seq 0 = not
 * written yet */
static struct { int pending; int32_t mode, back_on; uint32_t hz, seq; struct ng_launch launch; int answered; } change;
void ng_inject_change(int32_t mode, uint32_t hz, int32_t back_on)
{
    change.pending = 1, change.mode = mode, change.hz = hz, change.back_on = back_on, change.seq = 0;
    change.answered = 0;
}

int ng_inject_change_answered(struct ng_launch *launch)
{
    if (!change.answered)
        return 0;
    *launch = change.launch;
    change.answered = 0;
    return 1;
}

/* the 120 Hz question alone (ng_inject_hz_ask): written by the probe's resident loop. seq 0 = not written yet */
static struct { int pending; uint32_t seq; int answered; int32_t put, offered; uint64_t ticks; } hz_q;
void ng_inject_hz_ask(void)
{
    hz_q.pending = 1, hz_q.seq = 0, hz_q.answered = 0;
}

void ng_inject_hz_drop(void)
{
    hz_q.pending = 0, hz_q.seq = 0, hz_q.answered = 0;
}

int ng_inject_hz_answered(int32_t *put, int32_t *offered, uint64_t *ticks)
{
    if (!hz_q.answered)
        return 0;
    *put = hz_q.put, *offered = hz_q.offered, *ticks = hz_q.ticks;
    hz_q.answered = 0;
    return 1;
}

static int32_t run_mode, run_force, run_limit_back, run_flip_wide; /* ng_inject_run_set */
void ng_inject_run_set(int32_t mode, int force, int32_t limit_back, int flip_wide)
{
    ng_bb("run_set: mode %d force %d limit_back %d flip_wide %d", mode, force, limit_back, flip_wide);
    run_mode = mode, run_force = force, run_limit_back = limit_back, run_flip_wide = flip_wide;
    change.pending = 0, change.seq = 0, change.answered = 0; /* the values in force: no change waits (a new start, or
                                                              * the change answered: loader/main.c mode_change) */
    change.mode = mode, change.hz = 0, change.back_on = 0; /* not the old change's mode: the core's change_step must not
                                                              * re-apply a previous 60 to 120 at this start */
}

int ng_inject_probe(struct ng_inject_result *r, const char *image_path, struct ng_cfg *cfg,
                    int (*tick)(struct ng_inject_result *r, struct ng_cfg *cfg), int (*held)(void))
{
    memset(r, 0, sizeof *r);
    r->told_now = -1;
    const int pad_hook = NG_SW(cfg, pad_hook); /* as the core goes in, also for a hook put in later (held) */
    /* a probe again within the same start: its core's change_seq and change_done start at 0, so a change written to the
     * core before (seq) is not that core's. One still waiting is asked of this core (the resident loop below) */
    change.seq = 0, change.answered = 0;
    hz_q.seq = 0, hz_q.answered = 0; /* the same for the 120 Hz question */

    rights();

    /* 1 */
    const struct ng_game *game = NULL;
    const pid_t pid = find_game(&game);
    if (pid <= 0)
        STOP(NG_INJ_NO_GAME, "no supported game is running");
    r->game = game;
    const long long pid_start = ng_inject_proc_start(pid); /* the stops below check that the pid is still this game */
    ng_bb("probe: game pid %d: about to read its flip import and spare data", (int)pid);
    const uint64_t base = !gone(pid) && proc_ok(pid) ? (uint64_t)kernel_dynlib_mapbase_addr(pid, 0) : 0;
    if (!base && proc_refused(pid))
        STOP(NG_INJ_INTERNAL, NG_STALE_WHY);
    if (!base)
        STOP(NG_INJ_NO_GAME, "the game's base address is not known to the system");
    live_pid = pid, live_pid_start = pid_start;
    const struct ng_live_io live = { pid, base, live_rd, wr, live_wr_sys, live_hold, live_resume, sleep_ms, live_note };

    /* 2 */
    uint8_t jump[6];
    int32_t rel;
    if (rd(pid, base + game->flip_stub, jump, 6) != 0 || jump[0] != 0xff || jump[1] != 0x25)
        STOP(NG_INJ_OTHER_VERSION, "the flip import is not where version %s has it", game->version);
    memcpy(&rel, jump + 2, 4);
    if (base + game->flip_stub + 6 + (int64_t)rel != base + game->flip_slot)
        STOP(NG_INJ_OTHER_VERSION, "the flip import uses another slot than version %s", game->version);

    /* 3 */
    const uint64_t slot = base + game->flip_slot;
    uint64_t original = 0;
    if (rd(pid, slot, &original, 8) != 0 || !original)
        STOP(NG_INJ_OTHER_VERSION, "the flip slot cannot be read or is empty");
    if (original >= base && original < base + game->image_end) {
        uint64_t was = 0; /* NG's own shared block there: an earlier loader's core, its loader ended while the game ran */
        if (rd(pid, base + game->shared_at, &was, 8) == 0 && was == NG_SHARED_MAGIC)
            STOP(NG_INJ_BUSY, "an earlier FGNG core is still in this game (its loader was ended while the game ran). Close "
                 "the game and start it again");
        STOP(NG_INJ_BUSY, "the game's flip is already hooked (another frame generation or mod is in this game)");
    }

    /* 3b: the game's import of the controller read, for Anti-Lag (common/ng_pad.h), as the flip's above. Not as the
     * profile says: NG runs without Anti-Lag, and status.txt game_pad= says why */
    uint64_t pad_original = 0;
    /* early: at frame generation's release */
    uint64_t pad_slot = held ? 0 : pad_import(r, game, pid, base, pad_hook, &pad_original);

    /* 4 */
    const uint64_t shared_at = base + game->shared_at;
    if (sizeof(struct ng_shared) > NG_LAUNCH_OFFSET || NG_LAUNCH_OFFSET + sizeof(struct ng_launch) > game->shared_bytes ||
        NG_FX_OFFSET + sizeof(struct ng_fx_block) > game->shared_bytes)
        STOP(NG_INJ_INTERNAL, "the shared block does not fit the profile");
    uint64_t magic = 0;
    if (rd(pid, shared_at, &magic, 8) != 0)
        STOP(NG_INJ_INTERNAL, "the game's spare data cannot be read");
    /* NG's own block from an earlier probe in this game is fine: its hook is out (check 3), it is written anew */
    uint64_t launch_magic = 0;
    if (rd(pid, shared_at + NG_LAUNCH_OFFSET, &launch_magic, 8) != 0)
        STOP(NG_INJ_INTERNAL, "the game's spare data cannot be read");
    /* names the mod in a refusal below; with NG's own block there its words are no mark */
    const char *mod = magic == NG_SHARED_MAGIC ? NULL : ng_life_mark(game, pid, base, rd);
    /* the launch found all of it zero (at this start, or at the earlier loader's): bytes in use now came after it */
    {
        int code = NG_INJ_BUSY;
        if ((magic != NG_SHARED_MAGIC &&
             !spare_free(pid, base, shared_at, NG_LAUNCH_OFFSET, mod, 1, r->why, sizeof r->why, &code)) ||
            (launch_magic != NG_LAUNCH_MAGIC && !spare_free(pid, base, shared_at + NG_LAUNCH_OFFSET,
                                                            game->shared_bytes - NG_LAUNCH_OFFSET, mod, 1, r->why,
                                                            sizeof r->why, &code)) ||
            !spare_free(pid, base, base + game->other_fg_at, game->other_fg_bytes, mod, 1, r->why, sizeof r->why, &code))
            return code;
    }

    /* 5 */
    const uint32_t pad_bytes = game->pad_hi - game->pad_lo;
    uint8_t *pad = malloc(pad_bytes);
    if (!pad || rd(pid, base + game->pad_lo, pad, pad_bytes) != 0) {
        free(pad);
        STOP(NG_INJ_INTERNAL, "the game's code padding cannot be read");
    }
    /* a place for each blob (the flip stub, the upscaler's): the ones the launch planned and held, while they still hold
     * only NG's held bytes or are zero again (planned_free); else a search, as before the plan (the free stretches are
     * short once patches are in) */
    const int plan_ours = planned.pid == pid && planned.start == pid_start && planned.stub.piece;
    ng_patch_mark_pad(game, pad, ng_stub_bin_len);
    uint32_t place = 0;
    int apply_planned = 0;
    if (plan_ours && planned_free(&planned.stub, pid))
        place = (uint32_t)(planned.stub.at - base);
    else
        place = ng_place(game, pad, ng_stub_bin_len);
    uint32_t apply_place = 0;
    int pad_room = 1;
    if (place) {
        memset(pad + (place - game->pad_lo), 0xcc, ng_stub_bin_len); /* taken, for the second search */
        if (plan_ours && planned_free(&planned.apply, pid)) {
            apply_place = (uint32_t)(planned.apply.at - base);
            pad_room = planned.pad_room, apply_planned = 1;
        } else {
            apply_place = ng_place(game, pad, apply_room(game));
            if (!apply_place) { /* the upscaler's piece alone: frame generation keeps its place, Anti-Lag goes */
                apply_place = ng_place(game, pad, apply_piece_len(game));
                pad_room = 0;
            }
        }
        if (apply_place && !pad_room && pad_slot) {
            pad_slot = 0;
            snprintf(r->pad_why, sizeof r->pad_why, "no room for its blob in the game's code padding");
        }
    }
    free(pad);
    /* an earlier run's live render block stays while the game's size entry points into that run's piece, which stays
     * in the padding for the game's life (loader/live.c): there may be no room for a second piece then */
    uint64_t live_magic = 0;
    const int live_kept = rd(pid, shared_at + NG_LIVE_OFFSET, &live_magic, 8) == 0 && live_magic == NG_LIVE_MAGIC;
    if (!place || !apply_place) { /* what is in the way: NG's own XML writes are not "other mods" */
        char in_way[96];
        /* the padding as it is now, named (padding= is the launch's: the room found then was taken since) */
        uint8_t *raw = malloc(pad_bytes);
        if (raw && rd(pid, base + game->pad_lo, raw, pad_bytes) == 0)
            ng_patch_pad_probe(game, raw);
        free(raw);
        /* the missing piece's planned place was not free any more (planned_free above): written since the launch */
        ng_patch_room_why(game, plan_ours && (!place || !apply_planned), in_way, sizeof in_way);
        STOP(NG_INJ_NO_ROOM, "no free place of %u bytes in the game's code padding for the %s (%s)",
             place ? apply_piece_len(game) : ng_stub_bin_len, place ? "upscaler's piece" : "flip stub",
             live_kept ? "an earlier run's live render piece stays there for the game's life: start the game again"
                       : in_way);
    }
    const uint64_t stub_at = base + place, apply_stub_at = base + apply_place, apply_at = shared_at + NG_APPLY_OFFSET;
    const uint64_t pad_stub_at = apply_stub_at + pad_blob_at(game), pad_at = shared_at + NG_PAD_OFFSET;

    /* the upscaler in use (read only). Early (`held`: the core goes in for the intro's logo, frame generation waits):
     * its object and the controller's import are read at the release, the game may not have made them yet */
    r->upscaler_which = -1;
    if (!held)
        upscaler_find(r, game, pid, base);
    r->early = held != NULL;

    /* 6: the system's functions are looked up in the stop below, before the writes: a lookup walks the game's list of
     * modules in the kernel with no lock, so only while the game is held (crash1.json cause 3) */
    const struct ng_core_head *head = (const struct ng_core_head *)ng_core_img;
    if (ng_core_img_len < sizeof *head || head->magic != NG_CORE_MAGIC || head->image_bytes != ng_core_img_len)
        STOP(NG_INJ_INTERNAL, "the core image inside the loader is damaged");
    struct ng_shared s;
    struct ng_pace pace; /* core/pace.c: the system's functions for it, looked up with the others below */
    memset(&pace, 0, sizeof pace);
    memset(&s, 0, sizeof s);
    s.magic = NG_SHARED_MAGIC;
    s.abi = NG_ABI_VERSION;
    s.fn_flip = original;
    if (launch_magic == NG_LAUNCH_MAGIC) {
        s.launch_at = shared_at + NG_LAUNCH_OFFSET;
        if (!acc.fence.at || acc.fence.pid != pid) /* from here on every write is checked against this word */
            ng_fence_set(&acc.fence, pid, shared_at + NG_LAUNCH_OFFSET, NG_LAUNCH_MAGIC);
    }
    s.stay = tick != NULL;
    s.fg_hold = held != NULL; /* the probe, the tests and the logo only, until the loader's waits are over */
    s.tsc_hz = sceKernelGetTscFrequency();
    memcpy((void *)&s.cfg, cfg, sizeof s.cfg);
    s.cfg_set = 1;
    s.run_mode = run_mode, s.run_force = run_force, s.run_limit_back = run_limit_back; /* the start's, for the core's mode_run */
    ng_bb("probe: shared mode %d force %d limit_back %d flip_wide %d change_mode %d seq %u done %u",
          s.run_mode, s.run_force, s.run_limit_back, s.run_flip_wide, s.change_mode, s.change_seq, s.change_done);
    s.run_flip_wide = run_flip_wide; /* and for its flip check */
    s.direct_end = (uint64_t)sceKernelGetDirectMemorySize();
    s.region_bytes = (head->memory_bytes + 0x1ffff) & ~0x1ffffull;
    s.image_bytes = head->image_bytes;
    s.entry_offset = head->entry_offset;
    s.hdr_test = NG_HDR_TEST_NONE; /* no answer of the buffer test yet (0 would read as 8-bit: core/hdr.c) */
    for (int i = 0; i < 4 && game->unlock[i].at; i++) /* the game's frame step, for the core's time grid (core/show.c) */
        if (game->unlock_data && game->unlock[i].at == game->unlock_data && game->unlock[i].bytes == 4) {
            s.step_at = base + game->unlock_data;
            memcpy(&s.step_stock, game->unlock[i].was, 4);
        }
    s.rate_own_at = game->flip_interval ? base + game->flip_interval : 0; /* the game's own flip rate (core/show.c) */
    if (strlen(image_path) >= sizeof s.image_path)
        STOP(NG_INJ_INTERNAL, "the core image path is too long");
    strcpy(s.image_path, image_path);
    s.state = NG_ST_ARMED;

    /* the core image, as a file the game reads itself */
    FILE *f = fopen(image_path, "wb");
    if (!f || fwrite(ng_core_img, 1, ng_core_img_len, f) != ng_core_img_len || fclose(f) != 0)
        STOP(NG_INJ_INTERNAL, "cannot write %s", image_path);
    const uint64_t image_sum = fnv(ng_core_img, ng_core_img_len);

    /* the stub with the shared block's address in it */
    uint8_t *stub = malloc(ng_stub_bin_len);
    if (!stub)
        STOP(NG_INJ_INTERNAL, "no memory");
    memcpy(stub, ng_stub_bin, ng_stub_bin_len);
    const uint64_t placeholder = NG_STUB_PLACEHOLDER;
    int patched = 0;
    for (unsigned i = 0; i + 8 <= ng_stub_bin_len; i++)
        if (!memcmp(stub + i, &placeholder, 8)) {
            memcpy(stub + i, &shared_at, 8);
            patched++;
        }
    if (patched != 1) {
        free(stub);
        STOP(NG_INJ_INTERNAL, "the stub inside the loader is damaged");
    }

    /* into the game: shared block, stub, then the slot. From the slot write on, the game runs NG's code. A game that
     * is gone once stopped is ending; one that does not stop in time runs on: nothing is written either way, and only
     * the first is reported as ended (crash1.json change 11) */
    ng_bb("probe: about to stop pid %d for the lookups and the core's writes", (int)pid);
    const int held_now = hold(pid, pid_start);
    if (held_now != 0) {
        free(stub);
        if (held_now == NG_INJ_GAME_GONE) {
            bb_gone(pid, "at the stop for the core's writes");
            STOP(NG_INJ_GAME_GONE, "the game ended (it was gone at the stop for the write)");
        }
        ng_bb("probe: pid %d did not stop in time and runs on: nothing written", (int)pid);
        STOP(NG_INJ_WRITE, "the game could not be stopped for the core's writes, so nothing was written");
    }
    /* the one line with fsync while the game is held: the whole plan (loader/blackbox.h) */
    ng_bb("probe: stopped; about to look up the system's functions, then write the text block, the shared block at "
          "%#llx, the flip stub at %#llx and the flip slot at %#llx%s",
          (unsigned long long)shared_at, (unsigned long long)stub_at, (unsigned long long)slot,
          held ? ", then hold the place of the upscaler's and the controller's blobs"
          : r->upscaler_which >= 0 ? ", then hook the upscaler's entry" : "");
    if (proc_ok(pid)) { /* the kernel's record of the game is the system's: else nothing is looked up and found */
        static const char *const agc_libs[] = { "libSceAgc.sprx", NULL };
        s.fn_alloc_direct = symbol(pid, kernel_libs, "sceKernelAllocateDirectMemory", NULL);
        s.fn_map_direct = symbol(pid, kernel_libs, "sceKernelMapDirectMemory", NULL);
        s.fn_avail_direct = symbol(pid, kernel_libs, "sceKernelAvailableDirectMemorySize", NULL); /* optional */
        s.fn_munmap = symbol(pid, kernel_libs, "sceKernelMunmap", NULL);
        s.fn_release_direct = symbol(pid, kernel_libs, "sceKernelReleaseDirectMemory", NULL);
        s.fn_open = symbol(pid, kernel_libs, "open", NULL);
        s.fn_read = symbol(pid, kernel_libs, "read", NULL);
        s.fn_close = symbol(pid, kernel_libs, "close", NULL);
        s.fn_cb_nop = symbol(pid, agc_libs, "sceAgcCbNop", "LtTouSCZjHM");
        s.fn_flip_status = symbol(pid, video_libs, "sceVideoOutGetFlipStatus", NULL); /* these three: optional, for M2c */
        s.fn_set_flip_rate = symbol(pid, video_libs, "sceVideoOutSetFlipRate", NULL);
        s.fn_wait_vblank = symbol(pid, video_libs, "sceVideoOutWaitVblank", NULL);
        /* optional, read only: the output's own refresh rate for status.txt output_status=, looked up only with the
         * switch output_read at 1 (no lookup more in this stop otherwise) */
        if (NG_SW(cfg, output_read))
            s.fn_resolution_status = symbol(pid, video_libs, "sceVideoOutGetResolutionStatus", NULL);
        /* Anti-Lag: its sleep, and the controller read the slot must hold */
        s.fn_usleep = symbol(pid, kernel_libs, "sceKernelUsleep", NULL);
        /* optional: even flips on a screen with VRR (core/pace.c, common/ng_pace.h): a thread of NG's in the game
         * that makes a frame's flips at their times, and the join that ends it before the core's memory goes. One not
         * found: no thread, the flips go at once as before (status.txt vrr_pace=) */
        pace.fn_submit_flip = symbol(pid, video_libs, "sceVideoOutSubmitFlip", NULL);
        pace.fn_thread_create = symbol(pid, kernel_libs, "scePthreadCreate", NULL);
        pace.fn_thread_join = symbol(pid, kernel_libs, "scePthreadJoin", NULL);
        /* optional: the L3+R3 effect's fix after a live render-size change (core/fx.c), and PBZ's direct-hook T#
         * scan (core/pbz.c, which validates the game's texture pointers): only for a game that needs it */
        if (game->live.fx.render[0] || game->direct.call)
            s.fn_virtual_query = symbol(pid, kernel_libs, "sceKernelVirtualQuery", NULL);
        pad_slot = pad_check(r, pid, pad_slot, pad_original);
    }
    if (gone(pid)) { /* closed during the lookups (a held stop does not block SIGKILL): nothing written */
        resume(pid);
        free(stub);
        bb_gone(pid, "during the lookups in the probe stop");
        STOP(NG_INJ_GAME_GONE, "the game ended (during the lookups for the core's writes)");
    }
    if (!s.fn_alloc_direct || !s.fn_map_direct || !s.fn_munmap || !s.fn_release_direct || !s.fn_open || !s.fn_read || !s.fn_close || !s.fn_cb_nop) {
        ng_bb_nosync("probe: a system function was not found: about to resume pid %d, nothing written", (int)pid);
        if (plan_ours) { /* the launch's held places back to zero, where they hold only NG's bytes (a next try takes them) */
            ng_place_clear(&planned.stub, pid, rd, wr, 1);
            ng_place_clear(&planned.apply, pid, rd, wr, 1);
        }
        resume(pid);
        free(stub);
        ng_bb("probe: resumed pid %d", (int)pid);
        STOP(NG_INJ_NO_SYMBOL, "a system function was not found: alloc %d map %d unmap %d release %d open %d read %d close %d cb_nop %d",
             !!s.fn_alloc_direct, !!s.fn_map_direct, !!s.fn_munmap, !!s.fn_release_direct, !!s.fn_open, !!s.fn_read, !!s.fn_close, !!s.fn_cb_nop);
    }
    /* the game's "is a PS5 Pro" check again (the launch stop read it first): a tool that writes it after NG's launch
     * stop, as the PS Patch System may, is seen here; read only (loader/screen.c ng_console_seen) */
    pro_told(r, game, pid, base);
    /* the text block (version, patch counts) first: the core reads it once its tile test passed */
    const uint64_t text_at = shared_at + NG_TEXT_OFFSET;
    const int text = ng_text_fits(game->shared_bytes) && wr(pid, text_at, &ng_text_block, sizeof ng_text_block) == 0;
    /* the pacer's block: before the shared block, which arms the stub. Not written: no magic, no pacer. Its place is
     * its own (common/ng_spare.h): the live render's block, which may be an earlier run's that the game's size entry
     * still reads, is not touched by it */
    pace.magic = NG_PACE_MAGIC;
    if (NG_PACE_OFFSET + sizeof pace > game->shared_bytes || wr(pid, shared_at + NG_PACE_OFFSET, &pace, sizeof pace) != 0)
        ng_bb_nosync("probe: the pacer's block was not written: flips at once on every screen");
    int ok = wr(pid, shared_at, &s, sizeof s) == 0 && wr(pid, stub_at, stub, ng_stub_bin_len) == 0;
    uint64_t now = 0;
    ok = ok && rd(pid, slot, &now, 8) == 0 && now == original; /* still untouched */
    /* the flip slot: decided by what it holds when its write did not read back (loader/undo.h). One that may point at
     * the stub is put back; the shared block says STOPPED first, so a flip that enters the stub meanwhile only goes on
     * to the game's (no memory taken, no core loaded). One that cannot be put back keeps the stub for the game's life */
    int slot_kept = 0, quiet = 0;
    if (ok) {
        ng_bb_nosync("probe: about to set the flip slot at %#llx (core in)", (unsigned long long)slot);
        enum ng_slot_state in = ng_slot_hook(rd, wr, pid, slot, stub_at, original);
        if (in == NG_SLOT_UNKNOWN) {
            quiet = ng_stub_quiet(rd, wr, pid, shared_at);
            in = ng_slot_back(rd, wr, pid, slot, stub_at, original);
            ng_bb_nosync("probe: the flip slot did not read back as written: %s (the stub told to pass through: %s)",
                         in == NG_SLOT_GAME ? "put back" : "it could NOT be put back, the stub stays",
                         quiet == 1 ? "state STOPPED" : quiet == 2 ? "stop asked" : "NOT told, the core may load");
            if (in != NG_SLOT_GAME) {
                slot_kept = 1;
                r->hooked = 1;
                r->stub_at = stub_at;
            }
            in = NG_SLOT_GAME; /* not hooked as NG's either way: the core does not start */
        }
        ok = in == NG_SLOT_OURS;
    }
    /* the upscaler's entry and the controller read. Early: at frame generation's release (below); their place is held
     * until then (loader/place.h), so that a tool that writes into the game meanwhile finds it taken */
    struct hooks hk = {
        .game = game, .pid = pid, .base = base, .shared_at = shared_at, .apply_at = apply_at,
        .apply_stub_at = apply_stub_at, .pad_at = pad_at, .pad_stub_at = pad_stub_at, .live = &live,
        .pad_slot = pad_room ? pad_slot : 0, .pad_original = pad_original,
        .run_mode = run_mode,
        .taken = { apply_stub_at, 0, pad_blob_at(game), 0, 0, 0 },
    };
    if (apply_planned) /* the launch's hold there: the end clears what of it no blob took (loader/place.h) */
        hk.taken.piece = planned.apply.piece, hk.taken.pad = planned.apply.pad;
    if (ok && !held)
        hooks_in(r, &hk);
    if (ok && held) {
        hk.taken.piece = pad_room ? pad_blob_at(game) : apply_piece_len(game);
        hk.taken.pad = pad_room ? ng_padstub_bin_len : 0;
        if (ng_place_hold(&hk.taken, pid, wr) != 0)
            ng_bb_nosync("probe: the place for the upscaler's and the controller's blobs at %#llx could not be held",
                         (unsigned long long)apply_stub_at);
    }
    if (!ok) { /* the slot was not changed: the text block goes again, and the pacer's block with it (both lie in the
                * half of the spare data a later attach without a launch block wants empty, or it takes them for
                * another payload's); the rest stays as a later attach takes it */
        static const struct ng_pace no_pace;
        ng_text_clear(pid, shared_at, game->shared_bytes, wr);
        if (NG_PACE_OFFSET + sizeof no_pace <= game->shared_bytes)
            wr(pid, shared_at + NG_PACE_OFFSET, &no_pace, sizeof no_pace);
    }
    ng_bb_nosync("probe: about to resume pid %d (writes %s)", (int)pid,
                 ok ? "all in" : slot_kept ? "failed, the flip slot may point at the stub" : "failed, the flip slot unchanged");
    resume(pid);
    free(stub);
    if (!ok) {
        ng_bb("probe: resumed pid %d (the lines of the stop are on the disk with this one)", (int)pid);
        if (slot_kept && !quiet)
            STOP(NG_INJ_WRITE, "a write failed; the flip slot may point at NG's stub, not told to pass flips on: the "
                 "core may load and run unstopped until the game ends");
        if (slot_kept)
            STOP(NG_INJ_WRITE, "a write into the game failed; the flip slot may still point at NG's stub, which only "
                 "passes the game's flips on and stays for the game's life");
        STOP(NG_INJ_WRITE, "a write into the game failed; the flip slot was not changed");
    }
    r->hooked = r->core_in = 1;
    r->stub_at = stub_at;
    watch_pid = pid;
    ng_bb("probe: resumed with the core's hook in; waiting for the stub to load the core");

    /* the hand-over: the stub loads the image, the loader makes it executable; then the probe's 100 runs */
    int code = NG_INJ_OK, misses = 0, resident = 0, kept = 0, hold_fails = 0;
    int holding = held != NULL, hold_pass = 0, free_fails = 0; /* early: frame generation waits for held() */
    uint32_t capture_req = 0;
    struct ng_stats stats_sent; /* the stats as the game has them: written again only when they changed */
    memcpy(&stats_sent, (const void *)&ng_text_block.stats, sizeof stats_sent);
    struct ng_cfg cfg_sent; /* the settings as the game has them: written with the shared block above */
    memcpy(&cfg_sent, (const void *)&s.cfg, sizeof cfg_sent);
    /* the settings page's address as the game has it: not known (an earlier loader may have left one), so the first
     * tick writes this loader's, a block of zeros too */
    struct ng_webqr webqr_sent;
    memset(&webqr_sent, 0xff, sizeof webqr_sent);
    struct ng_web_menu webqr_look = { NG_WEBQR_MENU_UNKNOWN, ng_webqr_block.menu_beat, 0, 0 }; /* this game's */
    int webqr_pending = 0;
    int unreadable = 0; /* the loop ended on reads that failed with the game not listed as ended yet (below) */
    for (int i = 0; i < 7500; i++) { /* 150 s in all */
        if (resident)
            idle_ms(20); /* the core stays: the loader's own time (the settings page) */
        else
            sleep_ms(20);
        /* each pass, before any read or write: the game's process gone or on its way out, or the fence's word gone.
         * Nothing to take out then (crash1.json change 3) */
        if (game_ended(pid)) {
            bb_gone(pid, resident ? "the core was resident" : "during the probe");
            snprintf(r->why, sizeof r->why, resident ? "the game ended" : "the game ended during the probe");
            r->shared = s;
            return NG_INJ_GAME_GONE;
        }
        if (i % 25 == 0)
            ng_gametab_poll();
        if (rd(pid, shared_at, &s, sizeof s) != 0) {
            if (game_ended(pid)) { /* the process is gone: nothing to take out */
                bb_gone(pid, "a read of the shared block failed");
                snprintf(r->why, sizeof r->why, "the game ended during the probe");
                return NG_INJ_GAME_GONE;
            }
            if (++misses > 50) { /* in a row: about 1 s */
                /* at a close the reads can fail for longer than that before the system lists the game as on its way
                 * out (crash1.json, 09:02): up to 3 s more for that, asked every 20 ms, before the core is taken as
                 * failed. Nothing is read or written meanwhile */
                int ended = 0;
                for (int w = 0; w < 150 && !ended; w++) {
                    sleep_ms(20);
                    ended = game_ended(pid);
                }
                if (ended) {
                    bb_gone(pid, "the game's memory could not be read any more");
                    snprintf(r->why, sizeof r->why, resident ? "the game ended" : "the game ended during the probe");
                    return NG_INJ_GAME_GONE; /* r->shared: the last copy a tick took (s may hold part of a failed read) */
                }
                code = NG_INJ_CORE;
                unreadable = 1;
                snprintf(r->why, sizeof r->why, "the game's memory could not be read any more");
                break;
            }
            continue;
        }
        misses = 0;
        if (s.state == NG_ST_LOADED && !s.go) {
            if (s.image_sum != image_sum) {
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "the game read a different core image than the loader wrote");
                break;
            }
            /* the range the map entry change gets is checked against what this loader wrote (loader/access.h
             * ng_access_region_ok): a damaged block must not change the protection of a wrong part of the game's map */
            const uint64_t region_bytes = (head->memory_bytes + 0x1ffff) & ~0x1ffffull;
            if (!ng_access_region_ok(s.region, s.region_bytes, region_bytes, 0x20000, base, base + game->image_end,
                                     shared_at, shared_at + game->shared_bytes)) {
                ng_bb("probe: the core's memory at %#llx (%#llx bytes) is not the range the loader asked for: not made "
                      "executable", (unsigned long long)s.region, (unsigned long long)s.region_bytes);
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "the core's memory is not where the loader asked for it");
                break;
            }
            /* kernel_mprotect changes the game's map entry with no lock of the system's: only into a game held
             * stopped and still alive, whose proc in the SDK's cache is the system's, and the core's first word read
             * back after it (crash1.json change 8). A game that does not stop in time runs on: tried again on a later
             * pass, three times, then the core is taken out the usual way (the stop request and the unhook below) */
            ng_bb("probe: the core is loaded; about to stop pid %d to make its memory at %#llx executable", (int)pid,
                  (unsigned long long)s.region);
            const int held_core = hold(pid, pid_start);
            if (held_core == NG_INJ_GAME_GONE) {
                bb_gone(pid, "at the stop for the core's memory");
                snprintf(r->why, sizeof r->why, "the game ended during the probe");
                r->shared = s;
                return NG_INJ_GAME_GONE;
            }
            if (held_core != 0) {
                ng_bb("probe: pid %d did not stop in time for the core's memory (%d of 3)", (int)pid, hold_fails + 1);
                if (++hold_fails < 3)
                    continue;
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "the game could not be stopped to make the core's memory executable");
                break;
            }
            ng_bb_nosync("probe: stopped; about to make the core's memory executable");
            uint64_t first = 0;
            const int made = proc_held(pid) &&
                             kernel_mprotect(pid, (intptr_t)s.region, region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
            const int seen = made && rd(pid, s.region, &first, 8) == 0 && first == head->magic;
            /* the word that lets the core run goes in within the same stop: the system's debugger call was seen to
             * refuse this write into the running game (2026-12-09, firmware 11.60), its result was not looked at, and
             * the pass came back here without end, with the game stopped most of the time */
            const uint32_t go = 1;
            const int told = seen && wr(pid, shared_at + offsetof(struct ng_shared, go), &go, sizeof go) == 0;
            ng_bb_nosync("probe: about to resume pid %d (memory made executable %d, read back %d, told to go %d)", (int)pid,
                         made, seen, told);
            resume(pid);
            ng_bb("probe: resumed pid %d", (int)pid);
            if (!seen) {
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, made ? "the core's memory could not be read back after it was made executable"
                                                     : "the core's memory could not be made executable");
                break;
            }
            if (!told) {
                ng_bb("probe: the core could not be told to go (the system's call said %d, errno %d, read back failed %d)",
                      acc.fail_said, acc.fail_errno, acc.fail_back);
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "the core could not be told to go: a write into the game failed");
                break;
            }
            ng_bb("probe: the core is told to go (writes by the system's call %u, by the raw path %u)", acc.writes_system,
                  acc.writes_raw);
        }
        if (s.state == NG_ST_FAILED)
            break;
        if (s.state == NG_ST_RUNNING && s.probe == NG_PROBE_TIMEOUT)
            break;
        if (tick && s.state == NG_ST_RUNNING && (s.copy == NG_COPY_SHOWING || s.copy == NG_COPY_PAUSED)) {
            /* the core stays: this loop is the loader's whole life now. The settings go to the game when they change */
            i = 0;
            if (!resident)
                ng_bb("probe: the core runs and stays (resident)");
            ++resident;
            if (resident % 2 == 0) { /* the Settings menu, for the card and the counter (core/text.c in_menu) */
                webqr_menu(pid, shared_at, cfg, &webqr_look, &webqr_pending, &webqr_sent);
                ng_gametab_watch(); /* Write Report turned Off and On between two ticks (loader/gametab.h) */
            }
            /* the game's UI layer (loader/uiscan.h): its poll twice a second, and at once when the core dropped the
             * layer or the search after a drop is still on (ng_ui_quick), so the masks are back a few frames after a
             * menu and not at the next poll or later */
            if (r->ui_on && (resident % 25 == 0 || (resident % 2 && ng_ui_quick(pid, shared_at + NG_UI_OFFSET, ui_rd)))) {
                ng_ui_poll(game, pid, shared_at + NG_UI_OFFSET, ui_rd, wr, NG_UI_REMEMBER_PATH, &r->ui);
                char turn[640];
                if (ng_ui_turn(&r->ui, turn, sizeof turn) > 0)
                    ng_bb("%s", turn); /* the masks on or off: why, for a report (loader/uiscan.h) */
            }
            if (resident % 25)
                continue;
            r->shared = s;
            if (r->apply_hooked)
                rd(pid, apply_at, &r->apply, sizeof r->apply);
            if (r->pad_hooked)
                rd(pid, pad_at, &r->pad, sizeof r->pad);
            if (r->apply_hooked)
                ng_live_tick(game, &live, cfg, apply_at, &r->apply); /* the live render, LOD bias, heat haze */
            if (r->apply_hooked && game->direct.call) {
                const int want_cuts = r->shared.mode_live == 3 &&
                                      ng_patch_model((long long)s.direct_end) == NG_MODEL_BASE;
                pbz_drs_tick(pid, base, apply_at, want_cuts);
            }
            { /* the game's own count of its GPU memory, for a report (loader/budget.h): read only, by its own reader
               * (its own counts, game_access_budget=; a failed read is no black box line and ends nothing) */
                char said[400];
                if (ng_budget_tick(game, pid, base, budget_rd, said, sizeof said) > 0)
                    ng_bb("%s", said);
            }
            rd(pid, shared_at + NG_HITCH_OFFSET, &r->hitch, sizeof r->hitch); /* loader/hitch.c */
            r->pace_report_read = 0;
            if (rd(pid, shared_at + NG_PACE_OFFSET, &r->pace, sizeof r->pace) == 0) { /* core/pace.c, for status.txt */
                const uint64_t at = ng_pace_report_at(&r->pace, s.region, s.region_bytes); /* in the core's memory */
                if (at)
                    r->pace_report_read = rd(pid, at, &r->pace_report, sizeof r->pace_report) == 0;
            }
            if (change.seq && s.change_done == change.seq) { /* the core answered: with the launch block as it is now */
                if (rd(pid, s.launch_at, &change.launch, sizeof change.launch) == 0)
                    change.pending = 0, change.seq = 0, change.answered = 1;
            }
            if (hz_q.seq && s.hz_ask_done == hz_q.seq) { /* the core answered the 120 Hz question */
                hz_q.put = s.hz_ask_put, hz_q.offered = s.hz_ask_offered, hz_q.ticks = s.hz_ask_ticks;
                hz_q.pending = 0, hz_q.seq = 0, hz_q.answered = 1;
            }
            { /* the frames the core laid the settings card out on, for status.txt (loader/main.c web_qr_panel=) */
                uint32_t laid = 0;
                if (rd(pid, shared_at + NG_WEBQR_OFFSET + offsetof(struct ng_webqr, frames), &laid, sizeof laid) == 0)
                    ng_webqr_block.frames = laid;
            }
            if (tick(r, cfg))
                break;
            /* tick() took its time (files, sensors): asked again before the writes */
            if (game_ended(pid)) {
                ticks_cut++;
                bb_gone(pid, "after a tick, before its writes");
                snprintf(r->why, sizeof r->why, "the game ended");
                r->shared = s;
                return NG_INJ_GAME_GONE;
            }
            /* the game's Settings menu looked at with the settings tick() read, before they go in: a web_qr or
             * fps_counter that came on finds this game's menu in the block, not the "not known" of while both were 0 */
            webqr_menu(pid, shared_at, cfg, &webqr_look, &webqr_pending, &webqr_sent);
            /* the settings when they differ from what the game was last given: a write that was refused is asked
             * again on the next tick (loader/undo.h) */
            ng_send_changed(wr, pid, shared_at + offsetof(struct ng_shared, cfg), cfg, &cfg_sent, sizeof cfg_sent);
            if (change.pending && !change.seq && s.change_seq == s.change_done) {
                /* the change's fields first, the new sequence number last: the core takes none before it (loader/main.c
                 * mode_change) */
                const uint32_t seq = s.change_done + 1;
                const uint64_t seq_at = shared_at + offsetof(struct ng_shared, change_seq);
                uint32_t seq_now = 0;
                if (wr(pid, shared_at + offsetof(struct ng_shared, change_mode), &change.mode, 4) == 0 &&
                    wr(pid, shared_at + offsetof(struct ng_shared, change_back_on), &change.back_on, 4) == 0 &&
                    wr(pid, shared_at + offsetof(struct ng_shared, change_hz), &change.hz, 4) == 0 &&
                    (wr(pid, seq_at, &seq, 4) == 0 || (rd(pid, seq_at, &seq_now, 4) == 0 && seq_now == seq)))
                    change.seq = seq; /* a write said refused that took all the same: not written twice */
            }
            if (hz_q.pending && !hz_q.seq && s.hz_ask_seq == s.hz_ask_done) { /* the 120 Hz question: one number */
                const uint32_t seq = s.hz_ask_done + 1;
                const uint64_t seq_at = shared_at + offsetof(struct ng_shared, hz_ask_seq);
                uint32_t seq_now = 0;
                if (wr(pid, seq_at, &seq, 4) == 0 || (rd(pid, seq_at, &seq_now, 4) == 0 && seq_now == seq))
                    hz_q.seq = seq;
            }
            /* the settings page's address for the screen, when it changed: the seq the game has out first (0: the core
             * shows no card, and its second read of the seq differs from any first one), then the text and modules,
             * then the head with the new seq, each only once the one before went in, so that a core that sees the new
             * seq finds them (core/text.c qr_step). With the old seq left in while they change, a core that read
             * between the two writes took the new modules with the old side as that seq's. Its last word is the core's */
            {
                const size_t tail = offsetof(struct ng_webqr, addr), end = offsetof(struct ng_webqr, frames);
                const uint8_t *const now = (const uint8_t *)&ng_webqr_block;
                uint8_t *const sent = (uint8_t *)&webqr_sent;
                int tail_in = !memcmp(now + tail, sent + tail, end - tail);
                if (!tail_in) {
                    const uint32_t none = 0;
                    if (!webqr_sent.seq ||
                        wr(pid, shared_at + NG_WEBQR_OFFSET + offsetof(struct ng_webqr, seq), &none, 4) == 0) {
                        webqr_sent.seq = 0;
                        tail_in = ng_send_changed(wr, pid, shared_at + NG_WEBQR_OFFSET + tail, now + tail, sent + tail,
                                                  end - tail);
                    }
                }
                if (tail_in)
                    ng_send_changed(wr, pid, shared_at + NG_WEBQR_OFFSET, now, sent, tail);
            }
            if (text) {
                /* only when they changed (about once a second, with the sensors): most ticks write nothing here */
                ng_send_changed(wr, pid, text_at + offsetof(struct ng_text, stats), (const void *)&ng_text_block.stats,
                                &stats_sent, sizeof stats_sent);
                rd(pid, text_at, &r->text, sizeof r->text); /* the core's counters, for the status file */
            }
            /* debug build: the setting `capture` asks the core for a working picture; when it is there the loader
             * reads it out of the game and writes it as a file (16 bytes: width, height, view, number; then RGBA) */
            if (NG_SW(cfg, capture) && !capture_req) {
                capture_req = s.capture_done + 1;
                wr(pid, shared_at + offsetof(struct ng_shared, capture_req), &capture_req, sizeof capture_req);
            } else if (capture_req && s.capture_done == capture_req) {
                const uint32_t head[4] = { s.capture_w, s.capture_h, s.capture_view, r->captures + 1 };
                const size_t bytes = (size_t)s.capture_w * s.capture_h * 4;
                uint8_t *picture = bytes && bytes <= 64u << 20 ? malloc(bytes) : NULL;
                FILE *out = picture && rd(pid, s.capture_at, picture, bytes) == 0 ? fopen(NG_CAPTURE_PATH ".tmp", "wb") : NULL;
                if (out) {
                    const int good = fwrite(head, 1, sizeof head, out) == sizeof head && fwrite(picture, 1, bytes, out) == bytes;
                    if (fclose(out) == 0 && good)
                        rename(NG_CAPTURE_PATH ".tmp", NG_CAPTURE_PATH);
                }
                free(picture);
                /* the picture is out: block 2 goes back to the core's text layer (core/capture.c) */
                wr(pid, shared_at + offsetof(struct ng_shared, capture_read), &capture_req, sizeof capture_req);
                capture_req = 0;
                r->captures++; /* also when it could not be written: the setting goes back to 0 either way */
            }
            continue;
        }
        /* a stage that ended with its reason on screen: the core stays until the banner is over (it clears hold) */
        if (text && s.state == NG_ST_RUNNING && !s.stop &&
            (s.copy == NG_COPY_REFUSED || (s.copy == NG_COPY_UNFIT && s.copy_detail == -111)) &&
            kept < (int)NG_TEXT_HOLD_S * 50) {
            uint32_t hold = 0;
            if (rd(pid, text_at + offsetof(struct ng_text, hold), &hold, sizeof hold) == 0 && hold) {
                kept++;
                if (kept % 2 == 0) /* the core still draws: the settings card still goes with the Settings menu */
                    webqr_menu(pid, shared_at, cfg, &webqr_look, &webqr_pending, &webqr_sent);
                continue;
            }
        }
        if (s.state == NG_ST_RUNNING && s.probe_runs >= 100) {
            /* with launch memory and a probe that passed, M2b follows: wait for its end too */
            const int more = s.launch_at && s.probe_pass == 100 &&
                             (s.copy == NG_COPY_NONE || s.copy == NG_COPY_TEST_SENT || s.copy == NG_COPY_TILE_SENT || s.copy == NG_COPY_MEASURE ||
                              s.copy == NG_COPY_SHOWING || s.copy == NG_COPY_HELD);
            if (!more)
                break;
        }
        /* The core went in early for the intro's logo: frame generation waits for the loader's waits after the launch
         * (held(): 10 s, and debugger_wait while a debugger payload runs, loader/life.c). Then, in one stop, the hooks
         * the normal way puts in with the flip's (the upscaler's entry, the UI layer, the controller read) and the word
         * that lets frame generation come. The core's own memory was taken at its load (before the game's world); the
         * flip rate, the stage and the generators' memory come only after this */
        if (holding) {
            i = 0; /* the 150 s count from the release */
            if (++hold_pass % 25)
                continue;
            ng_gametab_poll(); /* the menu rows, as in the loader's waits */
            const int h = held();
            if (h < 0) {
                snprintf(r->why, sizeof r->why, "the stop file was made while frame generation waited");
                break;
            }
            if (h == 0)
                continue;
            upscaler_find(r, game, pid, base);
            if (pad_room || !pad_hook) /* pad_hook=0: pad_import says so, not the room */
                hk.pad_slot = pad_import(r, game, pid, base, pad_hook, &hk.pad_original);
            else
                snprintf(r->pad_why, sizeof r->pad_why, "no room for its blob in the game's code padding");
            ng_bb("probe: the loader's waits are over; about to stop pid %d to hook the upscaler (%s) and the controller "
                  "read, and let frame generation come", (int)pid, r->upscaler_which >= 0 ? "known" : "not known");
            const int held_free = hold(pid, pid_start);
            if (held_free == NG_INJ_GAME_GONE) {
                bb_gone(pid, "at the stop for frame generation's hooks");
                snprintf(r->why, sizeof r->why, "the game ended while frame generation waited");
                r->shared = s;
                return NG_INJ_GAME_GONE;
            }
            if (held_free != 0) {
                ng_bb("probe: pid %d did not stop in time for frame generation's hooks (%d of 3)", (int)pid, free_fails + 1);
                if (++free_fails < 3)
                    continue;
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "the game could not be stopped for frame generation's hooks");
                break;
            }
            if (proc_ok(pid))
                hk.pad_slot = pad_check(r, pid, hk.pad_slot, hk.pad_original);
            else
                hk.pad_slot = 0;
            pro_told(r, game, pid, base);
            /* the place held since the core went in: still NG's bytes, or another tool wrote there meanwhile (then
             * neither blob goes in, and nothing of it is cleared at the end) */
            if (ng_place_still_held(&hk.taken, pid, rd)) {
                hooks_in(r, &hk);
            } else {
                r->place_lost = 1;
                if (hk.pad_slot)
                    snprintf(r->pad_why, sizeof r->pad_why, "its place was written by another tool meanwhile");
                ng_bb_nosync("probe: the place held for the upscaler's and the controller's blobs at %#llx was written "
                             "meanwhile (another tool): neither is hooked, frame generation comes without them",
                             (unsigned long long)apply_stub_at);
            }
            const uint32_t zero = 0;
            const int freed = wr(pid, shared_at + offsetof(struct ng_shared, fg_hold), &zero, sizeof zero) == 0;
            ng_bb_nosync("probe: about to resume pid %d (upscaler hooked %d, controller hooked %d, frame generation let "
                         "come %d)", (int)pid, r->apply_hooked, r->pad_hooked, freed);
            resume(pid);
            ng_bb("probe: resumed pid %d", (int)pid);
            if (!freed) {
                code = NG_INJ_CORE;
                snprintf(r->why, sizeof r->why, "frame generation could not be let come: a write into the game failed");
                break;
            }
            holding = 0, r->early_free = 1;
            continue;
        }
    }
    if (!unreadable) /* else the last copy a tick took stays: s may hold part of a failed read (as at the return above) */
        r->shared = s;
    if (r->apply_hooked)
        rd(pid, apply_at, &r->apply, sizeof r->apply);
    if (r->pad_hooked)
        rd(pid, pad_at, &r->pad, sizeof r->pad);
    if (text)
        rd(pid, text_at, &r->text, sizeof r->text);
    if (code == NG_INJ_OK && s.state == NG_ST_FAILED) {
        code = NG_INJ_CORE;
        snprintf(r->why, sizeof r->why, "the core stopped: reason %u, detail %lld", s.fail, (long long)s.detail);
    } else if (code == NG_INJ_OK && s.state != NG_ST_RUNNING) {
        code = NG_INJ_CORE;
        snprintf(r->why, sizeof r->why, "the core did not start in 150 s (state %u, flips seen %llu)", s.state,
                 (unsigned long long)s.flips);
    }

    /* ask the stub to stop: it waits for the GPU, gives the core's memory and the GPU memory back to the game
     * and answers STOPPED. A game that does not flip (paused by the system) never answers: then the memory
     * stays taken until the game ends, and the status file says so. */
    if (game_ended(pid)) {
        bb_gone(pid, "before the stop request");
        /* the core's own end stays the reason. Reads that failed until the wait above gave up are not one: the system
         * was only slower than that wait to list a game that was closing, and a core taken as failed keeps the skip
         * marker, so the next start would be left alone after a game that ran well (loader/life.c) */
        if (code != NG_INJ_OK && !unreadable)
            return code;
        snprintf(r->why, sizeof r->why, "the game ended");
        return NG_INJ_GAME_GONE;
    }
    /* the L3+R3 effect's own memory (core/fx.c): the game's back under its image while the core still runs */
    if (r->apply_hooked)
        ng_live_leave(&live);
    {
        static struct ng_shared end;
        int asked = 0;
        ng_bb("probe: about to ask the core to stop (code %d)", code);
        r->stopped_clean = ng_stop_wait(rd, wr, pid, shared_at, 150, sleep_ms, &end, &asked); /* 3 s, asked again */
        if (end.magic) { /* a read of the block went in */
            r->shared.released = end.released;
            r->shared.release_rc = end.release_rc;
        }
        if (!asked)
            ng_bb("probe: the stop request could not be written into the game in 3 s (the system's call said %d, errno "
                  "%d, read back failed %d): the core was never asked, its memory stays taken", acc.fail_said,
                  acc.fail_errno, acc.fail_back);
    }

    /* the live render back to the size the game started with, while the game still runs (loader/live.c) */
    if (r->apply_hooked)
        ng_live_end(game, &live, apply_at);

    /* take the hook out: the slot gets its old value. A thread of the game may be inside the stub at that
     * moment, so its bytes stay for a while: a flip takes milliseconds. Then the stub's place and the shared
     * block are cleared, so the game's padding and spare data are as they were. The upscaler's piece and the live
     * render's block stay when the size entry still points into the piece (the game's images are at another size than
     * the one it started with): for the game's life */
    int live_free = 0;
    ng_bb("probe: about to stop pid %d to take the hook out (stopped clean %d)", (int)pid, r->stopped_clean);
    if (hold(pid, pid_start) == 0) { /* any other answer: hold() resumed the game, or sent it no signal */
        if (!gone(pid)) {
            /* the pause image's hook (pause_image): its site gets the game's bytes; its piece stays in FGNG's code */
            ng_gametab_image_out();
            live_free = ng_live_unhook(game, &live, apply_at);
            /* a slot is out only when it holds the game's value again; one that cannot be read, or that holds NG's
             * blob after a write that did not read back, keeps its blob (loader/undo.h) */
            if (ng_slot_unhook(rd, wr, pid, slot, stub_at, original) == NG_SLOT_GAME)
                r->hooked = 0;
            if (r->apply_hooked) {
                if (hk.apply_direct) {
                    if (pbz_direct_unhook(pid, &hk))
                        r->apply_hooked = 0;
                } else if (ng_slot_unhook(rd, wr, pid, hk.apply_slot, apply_stub_at, hk.apply_original) == NG_SLOT_GAME)
                    r->apply_hooked = 0;
            }
            if (r->pad_hooked && ng_slot_unhook(rd, wr, pid, hk.pad_slot, pad_stub_at, hk.pad_original) == NG_SLOT_GAME)
                r->pad_hooked = 0;
        }
        ng_bb_nosync("probe: about to resume pid %d (flip hook out %d, upscaler hook out %d, controller hook out %d)",
                     (int)pid, !r->hooked, !r->apply_hooked, !r->pad_hooked);
        resume(pid);
    }
    if (!r->hooked && !r->apply_hooked && !r->pad_hooked) {
        sleep_ms(500);
        static const uint8_t zero[0x1000];
        ng_bb("probe: about to stop pid %d to clear NG's pieces", (int)pid);
        if (hold(pid, pid_start) == 0) {
            wr(pid, stub_at, zero, ng_stub_bin_len);
            /* the upscaler's piece and the controller's blob: only what this run put there (loader/place.h) */
            ng_place_clear(&hk.taken, pid, rd, wr, live_free & NG_LIVE_FREE_PIECE);
            if (live_free & NG_LIVE_FREE_BLOCK)
                wr(pid, shared_at + NG_LIVE_OFFSET, zero, sizeof(struct ng_live));
            if (live_free != (NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK))
                ng_bb_nosync("probe: the game's size entry points at a blob of NG's (the live render): its piece %s, its "
                             "block stays", live_free & NG_LIVE_FREE_PIECE ? "is an earlier run's" : "stays");
            /* the two blocks the blobs read: only when this run wrote them, as their blobs. A blob an earlier try in
             * this game could not take out (its hook counted as left, nothing cleared then) still reads its block: this
             * try found the entry not the game's and hooked nothing, so all three flags are 0 here, and a block
             * cleared under that blob sends the game's next call to address 0 */
            if (hk.taken.piece_in)
                wr(pid, apply_at, zero, sizeof(struct ng_apply));
            if (hk.taken.pad_in)
                wr(pid, pad_at, zero, sizeof(struct ng_pad));
            wr(pid, shared_at + NG_UI_OFFSET, zero, sizeof(struct ng_ui));
            wr(pid, shared_at + NG_HITCH_OFFSET, zero, sizeof(struct ng_hitch));
            /* the pacer's block, its own 40 bytes. The stub joined its thread at a stop it answered; after one it
             * did not answer the thread ends by itself, at the shared block's magic gone below (core/pace.c over) */
            wr(pid, shared_at + NG_PACE_OFFSET, zero, sizeof(struct ng_pace));
            wr(pid, shared_at + NG_FX_OFFSET, zero, sizeof(struct ng_fx_block));
            wr(pid, shared_at, zero, sizeof s);
            wr(pid, shared_at + NG_WEBQR_OFFSET, zero, sizeof(struct ng_webqr)); /* written or not, as the text block */
            ng_text_clear(pid, shared_at, game->shared_bytes, wr); /* whether or not the block went in */
            ng_bb_nosync("probe: cleared; about to resume pid %d", (int)pid);
            resume(pid);
        } /* else hold() resumed it (stopped but gone, or not stopped), or its number is another process's: nothing
           * written */
    }
    if (unreadable && game_ended(pid)) { /* listed as ended only now, some seconds on: as above */
        bb_gone(pid, "after the stop request");
        snprintf(r->why, sizeof r->why, "the game ended");
        return NG_INJ_GAME_GONE;
    }
    return code;
}
