/* undo.h - what a write into the game that failed leaves there, and how NG's pieces come out of it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every write into the game is read back (loader/access.h). A write whose read-back failed may have gone in all the
 * same: "not written" and "not read back" give the same answer. For a slot the game jumps through (the flip import,
 * the upscaler's entry, the controller read, the register import) that difference is a crash: a blob of NG's whose
 * slot still points at it must never be cleared. So the state of a slot is decided by what it holds, read again
 * (NG_SLOT_READS times), not by the answer of the write: one that holds the game's own value is the game's, one that
 * holds NG's blob is NG's, and one that cannot be read, or holds anything else, is taken as NG's. Its blob then stays
 * for the game's life.
 *
 * The same rule for the writes that come in pairs: the launch's memory budget and frame limit (all or none), the
 * settings the core reads (written again until one went in), the core's stop request (asked again until it went
 * in) and the stub told to pass flips on (the same). Host test: tests/host/undo_test.c.
 */
#ifndef NG_LOADER_UNDO_H
#define NG_LOADER_UNDO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include "../common/ng_game.h"
#include "../common/ng_inject.h"

typedef int (*ng_undo_rd)(pid_t pid, uint64_t at, void *buf, size_t n);
typedef int (*ng_undo_wr)(pid_t pid, uint64_t at, const void *buf, size_t n);

#define NG_SLOT_READS 3

enum ng_slot_state {
    NG_SLOT_GAME,    /* the slot holds the game's own value */
    NG_SLOT_UNKNOWN, /* it cannot be read, or holds neither value: taken as NG's (its blob stays) */
    NG_SLOT_OURS,    /* it holds NG's blob */
};

/* what the slot holds now; a failed read is asked again. 0 = read */
static inline int ng_slot_read(ng_undo_rd rd, pid_t pid, uint64_t slot, uint64_t *now)
{
    for (int i = 0; i < NG_SLOT_READS; i++)
        if (rd(pid, slot, now, 8) == 0)
            return 0;
    return -1;
}

static inline enum ng_slot_state ng_slot_state(ng_undo_rd rd, pid_t pid, uint64_t slot, uint64_t blob, uint64_t original)
{
    uint64_t now = 0;
    if (ng_slot_read(rd, pid, slot, &now) != 0)
        return NG_SLOT_UNKNOWN;
    return now == original ? NG_SLOT_GAME : now == blob ? NG_SLOT_OURS : NG_SLOT_UNKNOWN;
}

/* the slot that held `original` pointed at NG's blob. The write's answer decides only when it went in; else what the
 * slot holds */
static inline enum ng_slot_state ng_slot_hook(ng_undo_rd rd, ng_undo_wr wr, pid_t pid, uint64_t slot, uint64_t blob,
                                              uint64_t original)
{
    if (wr(pid, slot, &blob, 8) == 0)
        return NG_SLOT_OURS;
    return ng_slot_state(rd, pid, slot, blob, original);
}

/* the slot given its `original` back. NG_SLOT_GAME: it holds it now (put back, or it never changed); else the blob
 * must stay: the slot still points at it, cannot be read, or holds another value (a later hook over NG's that may
 * call it). Only a slot that holds NG's blob is written */
static inline enum ng_slot_state ng_slot_unhook(ng_undo_rd rd, ng_undo_wr wr, pid_t pid, uint64_t slot, uint64_t blob,
                                                uint64_t original)
{
    const enum ng_slot_state was = ng_slot_state(rd, pid, slot, blob, original);
    if (was != NG_SLOT_OURS)
        return was;
    if (wr(pid, slot, &original, 8) == 0)
        return NG_SLOT_GAME;
    return ng_slot_state(rd, pid, slot, blob, original);
}

/* the slot given its `original` back right after ng_slot_hook left it NG_SLOT_UNKNOWN, with the game held stopped
 * since `original` was read there: nothing else can have written it, so `original` goes in whatever a read says, and
 * what the slot holds then decides */
static inline enum ng_slot_state ng_slot_back(ng_undo_rd rd, ng_undo_wr wr, pid_t pid, uint64_t slot, uint64_t blob,
                                              uint64_t original)
{
    if (wr(pid, slot, &original, 8) == 0)
        return NG_SLOT_GAME;
    return ng_slot_state(rd, pid, slot, blob, original);
}

/* The launch's changes put back after one of its writes failed (all or none): the frame limit's first `unlocked`
 * places and the memory budget's first `budget` places. Those are the places a write was sent to, the failed one
 * included (it may have gone in all the same; what goes back there was checked against the game before). Returns the
 * writes that failed */
static inline int ng_launch_undo(const struct ng_game *game, ng_undo_wr wr, pid_t pid, uint64_t base, int unlocked,
                                 int budget)
{
    int failed = 0;
    for (int i = unlocked; i-- > 0;)
        failed += wr(pid, base + game->unlock[i].at, game->unlock[i].was, game->unlock[i].bytes) != 0;
    for (int i = 0; i < budget; i++)
        failed += wr(pid, base + game->budget_at[i], &game->budget_value, 8) != 0;
    return failed;
}

/* The flip slot may point at the stub, its core not wanted (loader/inject.c's probe, the game held): the stub must
 * only pass the game's flips on. The state STOPPED, written again until a write or a read says it is there; else the
 * stop request, which the stub honours in any state (core/stub.c: with nothing loaded it only says STOPPED). 1 = the
 * state is STOPPED, 2 = the stop is asked, 0 = neither went in: the core may load */
static inline int ng_stub_quiet(ng_undo_rd rd, ng_undo_wr wr, pid_t pid, uint64_t shared_at)
{
    const uint32_t stopped = NG_ST_STOPPED, one = 1;
    const uint64_t state_at = shared_at + offsetof(struct ng_shared, state), stop_at = shared_at + offsetof(struct ng_shared, stop);
    uint32_t now = 0;
    for (int i = 0; i < NG_SLOT_READS; i++)
        if (wr(pid, state_at, &stopped, sizeof stopped) == 0 || (rd(pid, state_at, &now, sizeof now) == 0 && now == stopped))
            return 1;
    for (int i = 0; i < NG_SLOT_READS; i++)
        if (wr(pid, stop_at, &one, sizeof one) == 0 || (rd(pid, stop_at, &now, sizeof now) == 0 && now == one))
            return 2;
    return 0;
}

/* `now` (n bytes) into the game at `at` when it differs from `sent`, what the game was last given. `sent` follows only
 * a write that went in: a refused one (the fence's word unread, the raw path refused for a moment) is written again
 * the next time. 1 = written */
static inline int ng_send_changed(ng_undo_wr wr, pid_t pid, uint64_t at, const void *now, void *sent, size_t n)
{
    if (!memcmp(now, sent, n) || wr(pid, at, now, n) != 0)
        return 0;
    memcpy(sent, now, n);
    return 1;
}

/* The core asked to stop (struct ng_shared stop = 1), and up to `passes` naps of 20 ms for its answer STOPPED. The
 * request is written again on each pass until it went in: one refused write would leave the core running with nobody
 * asking, its memory and its flip rate kept after the hook is out. A read of the block that fails is read again on the
 * next pass for the same reason: the core answers only some flips after the request, so the first reads come before
 * its answer, and a wait given up at one of them takes the hook out under a core that then never stops. *end: the last
 * read of the shared block that went in (zeros when none did); *asked: the request went in. 1 = the core answered
 * STOPPED */
static inline int ng_stop_wait(ng_undo_rd rd, ng_undo_wr wr, pid_t pid, uint64_t shared_at, unsigned passes,
                               void (*nap)(unsigned ms), struct ng_shared *end, int *asked)
{
    static struct ng_shared read_now;
    const uint32_t one = 1;
    memset(end, 0, sizeof *end);
    *asked = wr(pid, shared_at + offsetof(struct ng_shared, stop), &one, sizeof one) == 0;
    for (unsigned i = 0; i < passes; i++) {
        if (!*asked)
            *asked = wr(pid, shared_at + offsetof(struct ng_shared, stop), &one, sizeof one) == 0;
        nap(20);
        if (rd(pid, shared_at, &read_now, sizeof read_now) != 0)
            continue;
        memcpy(end, &read_now, sizeof read_now);
        if (read_now.state == NG_ST_STOPPED)
            return 1;
    }
    return 0;
}

#endif
