/* fence.h - no write into a game that is on its way out.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Seen on the console: a game that is closing still answers reads and writes for a moment, with memory that is no
 * longer its own (the pause menu's rows read as zeros and went into settings.txt; a console was lost a minute after a
 * close while the loader still wrote its numbers twice a second). The system's list of processes says "alive" for
 * that moment, so it is not the test.
 *
 * The fence: one 8-byte word of NG's own in the game's data (the launch block's magic, there for the game's whole
 * life). Right before each write the loader asks the system's list AND reads the word. A word that is not what NG
 * wrote means the memory went: this write and every later one into that process is refused, and the loader takes the
 * game as ended. So does a game the system lists as gone. A word that cannot be read refuses only that write (counted
 * as unread): one failed read of the debugger call is no proof that the game ended, and the next write asks again. A
 * process without a fence (a game that just started) is written as before.
 */
#ifndef NG_LOADER_FENCE_H
#define NG_LOADER_FENCE_H

#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

struct ng_fence {
    pid_t pid;
    uint64_t at, want;
    int lost;
    unsigned checked, refused; /* how each write went (the system's call or the raw path): loader/access.h */
    unsigned unread;           /* of those refused: the word could not be read (the fence is not lost by that) */
};

typedef int (*ng_fence_rd)(pid_t pid, uint64_t at, void *buf, size_t n);
typedef int (*ng_fence_gone)(pid_t pid);

static inline void ng_fence_clear(struct ng_fence *f)
{
    *f = (struct ng_fence){ 0 };
}

static inline void ng_fence_set(struct ng_fence *f, pid_t pid, uint64_t at, uint64_t want)
{
    *f = (struct ng_fence){ .pid = pid, .at = at, .want = want };
}

/* 1 = the write into `pid` may go */
static inline int ng_fence_ok(struct ng_fence *f, pid_t pid, ng_fence_rd rd, ng_fence_gone gone)
{
    if (!f->at || f->pid != pid)
        return 1;
    uint64_t now = 0;
    if (!f->lost) {
        f->checked++;
        if (gone(pid)) {
            f->lost = 1;
        } else if (rd(pid, f->at, &now, 8) != 0) {
            f->unread++, f->refused++;
            return 0;
        } else if (now != f->want) {
            f->lost = 1;
        }
    }
    if (f->lost)
        f->refused++;
    return !f->lost;
}

/* the status file's line; what snprintf returns (0 when there is no fence) */
static inline int ng_fence_status(char *out, size_t cap, const struct ng_fence *f)
{
    if (!f->at)
        return 0;
    const int n = snprintf(out, cap, "game_writes=%u checked, %u refused (%u with the word unread)%s\n", f->checked,
                           f->refused, f->unread, f->lost ? " (the game's memory went: taken as ended)" : "");
    return n < 0 || (size_t)n >= cap ? 0 : n;
}

#endif
