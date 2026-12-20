/* access.h - every read and write of the game's memory, and what came of them.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Only the system's debugger call (the SDK's mdbg_copyout and mdbg_copyin) touches the game's memory. The SDK's
 * kernel_proc_copyout and kernel_proc_copyin try that call first as well, and only when it returns an error do they
 * walk the game's page tables themselves, with no lock and no hold on the pages, and copy through the kernel's direct
 * map; and the proc they walk comes from a cache of pid to proc that is never checked again. When the debugger call
 * returns 0 they return 0 at once, also for a short or empty copy (crt1.o, kernel_proc_copyout +0x1f..0x2a): so the
 * raw way is a fallback for an error of the debugger call only, and a short copy is not given to it. Into a game that
 * is closing, such a write can land in memory the system has already given to something else, with no fault at all
 * (work/reports/crash1.json). So a read or a write takes that way only into a game this loader holds stopped
 * (SIGSTOP, every thread as far as inject.c stop() can tell), that the system still lists as alive, and whose proc in the SDK's cache is
 * still the one the system lists (proc_ok): the launch and probe write blocks, their read-backs and the unhook, where
 * the debugger call may refuse a page of the game's code or of its direct memory. Each of the two ways is counted
 * apart.
 *
 * What the rule cannot do: a held stop does not block SIGKILL, and a user process cannot hold another one (no
 * PHOLD). A game closed from the shell while the loader walks its page tables or its list of modules can still be
 * torn down under that walk. Every such walk is asked for right before it (stopped, alive, proc_ok, which also refuses
 * a zombie or a process on its way out), so the window is one walk long, about a millisecond, not closed.
 *
 * A piece of a read that fails is left as it was in the caller's buffer (the pieces before it hold what was read):
 * several callers use the value whatever the answer, and the mark below, or half of a copy, would be taken for the
 * game's.
 *
 * Short copies. The SDK's debugger call returns 0 also when the system copied fewer bytes than asked, or none: its
 * loop stops at the first pass that copied nothing, and the count stays inside the SDK (mdbg_memop is not exported,
 * and mdbg_copyout returns only the system's answer). A copy runs from the first byte on, so a short one leaves the
 * last byte of the buffer as it was. A read therefore puts a known value in that byte first; when the value is still
 * there it reads again with the opposite value, and only a byte that changed both times counts as read. The limit: a
 * copy that skipped bytes in the middle and still copied the last one would not be seen. Every write is read back,
 * with the buffer set to the opposite of what was written, so a read-back that copied nothing cannot look like a
 * write that went in.
 *
 * The fence (fence.h) is asked before each piece of a write. The counts go into status.txt (game_access=).
 */
#ifndef NG_LOADER_ACCESS_H
#define NG_LOADER_ACCESS_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include "fence.h"

typedef int (*ng_access_copyout)(pid_t pid, intptr_t at, void *buf, size_t n);

struct ng_access_os {
    ng_access_copyout copyout;                                            /* mdbg_copyout */
    int (*copyin)(pid_t pid, const void *buf, intptr_t at, size_t n);     /* mdbg_copyin */
    /* kernel_proc_copyout and kernel_proc_copyin: the debugger call again, then the page walk when it gave an error */
    ng_access_copyout raw_copyout;
    int (*raw_copyin)(pid_t pid, const void *buf, intptr_t at, size_t n);
    /* 1 stopped, 0 runs, -1 not listed. The loader's: 1 only for a stop it holds itself (inject.c held_stopped) */
    int (*stopped)(pid_t pid);
    int (*gone)(pid_t pid);                                               /* 1 = gone or on its way out */
    int (*proc_ok)(pid_t pid); /* 1 = the SDK's proc for pid is the one the system lists now (loader/inject.c) */
};

struct ng_access {
    const struct ng_access_os *os;
    struct ng_fence fence;
    /* reads: one count per call, reads_raw one per piece. Writes: one count per piece (a write never crosses a page
     * border in one piece) */
    unsigned reads, read_fails, read_short, reads_raw;
    unsigned writes_system, writes_raw, write_fails;
    unsigned raw_refused; /* pieces the debugger call did not write and the raw way was not allowed for */
    /* the last piece of a write that failed, for the black box: what the debugger call returned and its errno, and
     * whether it said 0 and the piece did not read back */
    int fail_said, fail_errno, fail_back;
    /* Writes by the raw way into a game that runs (not held stopped). Seen on firmware 11.60 (2026-12-09): the
     * debugger call's write fails for every piece, into a stopped game as well, while its read works; with the raw way
     * kept to a held stop, no setting, counter or menu write reached the running game (100 of 100 refused). With this
     * set, a write into the running game takes the raw way when the game is still listed alive and the SDK's proc is
     * the system's, both asked right before the call, and after the fence's word was read. The window in which a game
     * closed from the shell can be torn down under the page walk is one write long. Reads stay as they were */
    int raw_running;
    unsigned writes_raw_running;
};

#define NG_ACCESS_MARK 0xa5u

/* the raw way may be taken for pid now: held stopped, still alive, and the SDK's proc is the system's. Asked right
 * before the call */
static inline int ng_access_raw_ok(const struct ng_access *a, pid_t pid)
{
    return a->os->stopped(pid) == 1 && !a->os->gone(pid) && a->os->proc_ok(pid);
}

/* The range of the core's memory that the map entry change (kernel_mprotect) gets, read back from the game's shared
 * block: 1 when it is the range the loader asked for. Its size is the one the loader wrote (`want`), its start is not 0
 * and is aligned to `align` (a power of two), it does not wrap, and it shares no byte with the game's image [img_lo,
 * img_hi) or the shared block [blk_lo, blk_hi). A damaged block would change protections over a wrong range */
static inline int ng_access_region_ok(uint64_t at, uint64_t bytes, uint64_t want, uint64_t align, uint64_t img_lo,
                                      uint64_t img_hi, uint64_t blk_lo, uint64_t blk_hi)
{
    if (!at || !bytes || bytes != want || (at & (align - 1)) || at + bytes < at)
        return 0;
    return (at + bytes <= img_lo || at >= img_hi) && (at + bytes <= blk_lo || at >= blk_hi);
}

/* one piece within a page by one way: 0 = all of it read, -1 = the call gave an error, -2 = it said 0 but copied
 * short. On a failure the piece is as it was before */
static inline int ng_access_piece(ng_access_copyout copyout, pid_t pid, uint64_t at, uint8_t *dst, size_t k)
{
    uint8_t was[0x1000];
    int got = -1;
    memcpy(was, dst, k);
    dst[k - 1] = (uint8_t)NG_ACCESS_MARK;
    if (copyout(pid, (intptr_t)at, dst, k) != 0)
        goto failed;
    if (dst[k - 1] != (uint8_t)NG_ACCESS_MARK)
        return 0;
    /* the game's byte may be the mark itself: once more with the opposite */
    dst[k - 1] = (uint8_t)~NG_ACCESS_MARK;
    if (copyout(pid, (intptr_t)at, dst, k) != 0)
        goto failed;
    if (dst[k - 1] != (uint8_t)~NG_ACCESS_MARK)
        return 0;
    got = -2;
failed:
    memcpy(dst, was, k);
    return got;
}

/* a read never crosses a page border in one piece. 0 = all of it read. A piece the debugger call gave an error for is
 * read the raw way only under the rule above; a short copy is not (the SDK's raw call would only repeat it). A short
 * piece is counted once */
static inline int ng_access_rd(struct ng_access *a, pid_t pid, uint64_t at, void *buf, size_t n)
{
    uint8_t *dst = buf;
    a->reads++;
    while (n) {
        size_t k = 0x1000 - (size_t)(at & 0xfff);
        if (k > n)
            k = n;
        int got = ng_access_piece(a->os->copyout, pid, at, dst, k);
        if (got == -1 && ng_access_raw_ok(a, pid)) {
            got = ng_access_piece(a->os->raw_copyout, pid, at, dst, k);
            a->reads_raw += got == 0;
        }
        if (got != 0) {
            a->read_short += got == -2;
            a->read_fails++;
            return -1;
        }
        at += k, dst += k, n -= k;
    }
    return 0;
}

/* the piece reads back as written; back[] holds the opposite first */
static inline int ng_access_same(struct ng_access *a, pid_t pid, uint64_t at, const uint8_t *src, size_t k)
{
    uint8_t back[0x1000];
    for (size_t i = 0; i < k; i++)
        back[i] = (uint8_t)~src[i];
    return ng_access_rd(a, pid, at, back, k) == 0 && !memcmp(back, src, k);
}

/* a write never crosses a page border in one piece, and is read back. fence_rd: the caller's read (fence.h) */
static inline int ng_access_wr(struct ng_access *a, ng_fence_rd fence_rd, pid_t pid, uint64_t at, const void *buf, size_t n)
{
    const uint8_t *src = buf;
    while (n) {
        size_t k = 0x1000 - (size_t)(at & 0xfff);
        if (k > n)
            k = n;
        if (!ng_fence_ok(&a->fence, pid, fence_rd, a->os->gone))
            return -1;
        errno = 0;
        const int said = a->os->copyin(pid, src, (intptr_t)at, k);
        const int said_errno = errno;
        int ok = said == 0 && ng_access_same(a, pid, at, src, k);
        a->writes_system += ok;
        if (!ok && said != 0) {
            /* the raw way only after an error of the debugger call (a write it said 0 for and that did not read back
             * would only be repeated by the SDK's raw call), into a game held stopped and still alive, asked right
             * before the call */
            if (ng_access_raw_ok(a, pid)) {
                ok = a->os->raw_copyin(pid, src, (intptr_t)at, k) == 0 && ng_access_same(a, pid, at, src, k);
                a->writes_raw += ok;
            } else if (a->raw_running && !a->os->gone(pid) && a->os->proc_ok(pid)) {
                ok = a->os->raw_copyin(pid, src, (intptr_t)at, k) == 0 && ng_access_same(a, pid, at, src, k);
                a->writes_raw_running += ok;
            } else {
                a->raw_refused++;
            }
        }
        if (!ok) {
            a->write_fails++;
            a->fail_said = said, a->fail_errno = said_errno, a->fail_back = said == 0;
            return -1;
        }
        at += k, src += k, n -= k;
    }
    return 0;
}

/* the status file's line; what snprintf returns (0 when it does not fit). cut: resident ticks cut short because the
 * game was gone or the fence lost */
static inline int ng_access_status(char *out, size_t cap, const struct ng_access *a, unsigned cut)
{
    const int n = snprintf(out, cap,
                           "game_access=reads %u, read failures %u (short %u), pieces read by the raw path %u (game "
                           "stopped), writes by the system's call %u, writes by the raw path %u (game stopped) and %u (game "
                           "running), write failures %u, raw path refused %u, refused by the fence %u (word unread %u), "
                           "ticks cut short %u\n",
                           a->reads, a->read_fails, a->read_short, a->reads_raw, a->writes_system, a->writes_raw,
                           a->writes_raw_running, a->write_fails, a->raw_refused, a->fence.refused, a->fence.unread, cut);
    return n < 0 || (size_t)n >= cap ? 0 : n;
}

#endif
