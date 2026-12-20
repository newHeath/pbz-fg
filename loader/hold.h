/* hold.h - the game held stopped for NG's writes: how one stop's passes are judged (loader/inject.c stop), when the
 * launch stops the game again after a stop that did not hold (ng_inject_launch), and what the black box and the player
 * are told when it never holds.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A stop sends SIGSTOP once and then looks at the game every 2 ms for up to 500 ms. A pass counts only when the first
 * thread's record says stopped: its threads' records are asked then. The stop holds when a pass finds every thread
 * stopped, when the last pass finds every thread stopped or asleep in the system where no signal reaches it, or when no
 * pass could read the records at all (the first thread's state is taken then). Else the game runs on, nothing may be
 * written, and the stop is given up.
 *
 * Seen: a game that never holds at its start while another payload is loaded, and holds once that payload is gone.
 * Such a payload may debug the game (traced: the SIGSTOP goes to its debugger, which may let the game go on), resume
 * it with its own SIGCONT, or keep the signal from it. A stop that did not hold leaves the game resumed, so the launch
 * may stop it again: the same resume, pause and new look as for the system's functions not linked yet, up to
 * NG_HOLD_TRIES stops within the launch's 15 s. Never for a traced game: each new SIGSTOP goes to its debugger again,
 * and a stop the debugger made could be taken as NG's hold while the debugger can let the game run at any moment, a
 * walk of the game's modules in the kernel on a running game (crash1.json cause 3). The single stop's 500 ms is not
 * made longer, and nothing is ever written without a hold.
 * Host test: tests/host/hold_test.c.
 */
#ifndef NG_LOADER_HOLD_H
#define NG_LOADER_HOLD_H

#include <stddef.h>
#include <stdio.h>

#define NG_HOLD_TRIES   3   /* the launch's stops of a game that does not hold, the first included */
#define NG_HOLD_TRY_MS  600 /* one more stop and its pause: the stop's 500 ms and the 90 ms before the new look */
#define NG_STOP_UNREAD  10  /* passes with no record read since the SIGSTOP: then the first thread's state is taken */

/* one stop's passes */
struct ng_stop_passes {
    int tries;  /* passes that found the first thread stopped (its threads' records were asked) */
    int unread; /* of them, passes whose records could not be read */
    int last;   /* the last pass: the threads' answer (1 held, 2 stopped or asleep that way, 0 one runs, -1 not read),
                 * 0 when the first thread was not stopped */
    int first;  /* the last pass: 1 = it found the first thread stopped */
};

/* one pass: `first` 1 when the first thread's record says stopped, `threads` the threads' answer then */
static inline void ng_stop_pass(struct ng_stop_passes *p, int first, int threads)
{
    p->last = first ? threads : 0;
    p->first = first != 0;
    p->tries += first != 0;
    p->unread += first && threads == -1;
}

/* 1 = no pass since the SIGSTOP could read the records, NG_STOP_UNREAD of them: the system gives none, so waiting
 * longer tells nothing more. A stop that read them once is judged by them: the system gives them, and the first
 * thread's state alone would let a thread seen running count as held */
static inline int ng_stop_unreadable(const struct ng_stop_passes *p)
{
    return p->last == -1 && p->unread == p->tries && p->tries >= NG_STOP_UNREAD;
}

/* at the stop's end (the last pass did not find every thread stopped): 1 = held all the same, by the last pass (every
 * thread stopped or asleep in the system), or by the first thread's state when no pass could read the records */
static inline int ng_stop_held(const struct ng_stop_passes *p)
{
    return p->last == 2 || (p->last == -1 && p->unread == p->tries);
}

/* What a stop that did not hold saw, read only (loader/inject.c stop_seen): for the black box and the player */
struct ng_stop_seen {
    struct ng_stop_passes passes;
    long long ms;          /* the stop's time */
    int traced;            /* 1 = the game's record says traced (P_TRACED): a debugger is attached to it */
    int tracer;            /* that debugger's process (0 = not given) */
    char tracer_name[20];  /* its name ("" = not read) */
    int threads, running;  /* the game's threads in the records read at the end, and of them not stopped (-1: none read) */
    int tid, state;        /* the first not stopped: its id and state (FreeBSD's S*: 2 runnable, 3 asleep, 6 waiting for
                            * an interrupt, 7 waiting for a lock) */
    char name[24];         /* its name */
    char wait[12];         /* what it sleeps on ("" = nothing) */
};

/* After the launch's stop number `fails` did not hold: 1 = resume the game, pause and stop it again (`t` ms of the
 * launch's `budget` spent). Not for a traced game (above) */
static inline int ng_hold_again(int fails, int traced, unsigned t, unsigned budget)
{
    return fails < NG_HOLD_TRIES && !traced && t + NG_HOLD_TRY_MS <= budget;
}

static inline const char *ng_stop_state_name(int state)
{
    static const char *const names[] = { "?", "being made", "runnable", "asleep", "stopped", "ending",
                                         "waiting for an interrupt", "waiting for a lock" };
    return state >= 0 && state < (int)(sizeof names / sizeof names[0]) ? names[state] : "?";
}

/* the black box's line for the launch that gives up, `stops` stops made: what the last one saw */
static inline int ng_stop_seen_text(char *out, size_t cap, int pid, int stops, const struct ng_stop_seen *s)
{
    char thread[160] = "no thread record could be read at its end";
    if (s->running == 0)
        snprintf(thread, sizeof thread, "all %d threads stopped at its end", s->threads);
    else if (s->running > 0)
        snprintf(thread, sizeof thread, "%d of %d threads not stopped at its end, the first thread %d \"%s\" %s%s%s%s",
                 s->running, s->threads, s->tid, s->name, ng_stop_state_name(s->state), s->wait[0] ? " (on " : "", s->wait,
                 s->wait[0] ? ")" : "");
    char tracer[80] = "not traced";
    if (s->traced && s->tracer_name[0])
        snprintf(tracer, sizeof tracer, "traced by pid %d \"%s\"", s->tracer, s->tracer_name);
    else if (s->traced)
        snprintf(tracer, sizeof tracer, "traced (its debugger's pid %d, its name not read)", s->tracer);
    return snprintf(out, cap, "launch: pid %d not held in %d stop%s; the last: %lld ms, %d passes with its first thread "
                    "stopped (%d with the threads' records unread), the last pass %s; %s; %s", pid, stops,
                    stops == 1 ? "" : "s", s->ms, s->passes.tries, s->passes.unread,
                    !s->passes.tries ? "never found the first thread stopped"
                    : !s->passes.first ? "found the first thread running again"
                    : s->passes.last == 0 ? "found a thread running"
                    : s->passes.last == -1 ? "could not read the records"
                                           : "found the threads stopped or asleep in the system",
                    thread, tracer);
}

/* the player's text (status.txt why=, the notification "not in this game start: ..."), `stops` stops made */
static inline int ng_stop_why(char *out, size_t cap, int stops, const struct ng_stop_seen *s)
{
    if (s->traced && s->tracer_name[0])
        return snprintf(out, cap, "another payload (%s) holds or debugs the game while it starts, so NG could not stop it: "
                        "start the game without that payload", s->tracer_name);
    if (s->traced)
        return snprintf(out, cap, "another payload holds or debugs the game while it starts, so NG could not stop it: start "
                        "the game without that payload");
    return snprintf(out, cap, "the game did not stop for NG's launch writes in %d tr%s: another payload may hold or debug "
                    "it while it starts. Start the game without it", stops, stops == 1 ? "y" : "ies");
}

#endif
