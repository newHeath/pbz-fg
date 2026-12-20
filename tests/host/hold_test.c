/* hold_test.c - loader/hold.h: how one stop's passes are judged, when the launch stops a game again after a stop that
 * did not hold (never a traced one), and the black box's line and the player's text when it gives up.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../../loader/hold.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

/* a stop as loader/inject.c stop() runs it: `firsts` and `threads` per pass, at most `n` passes (the 500 ms). Returns
 * 0 held, -1 not held; *passes as the stop ended */
static int run_stop(const int *firsts, const int *threads, int n, struct ng_stop_passes *passes)
{
    struct ng_stop_passes p = { 0 };
    for (int i = 0; i < n; i++) {
        ng_stop_pass(&p, firsts[i], firsts[i] ? threads[i] : 0);
        if (p.last == 1) {
            *passes = p;
            return 0;
        }
        if (ng_stop_unreadable(&p))
            break;
    }
    *passes = p;
    return ng_stop_held(&p) ? 0 : -1;
}

static void stop_passes(void)
{
    int first[64], thr[64];
    struct ng_stop_passes p;
    for (int i = 0; i < 64; i++)
        first[i] = 1, thr[i] = -1;
    /* no record read since the SIGSTOP: after NG_STOP_UNREAD passes the first thread's state is taken */
    EXPECT(run_stop(first, thr, 64, &p) == 0 && p.tries == NG_STOP_UNREAD && p.unread == NG_STOP_UNREAD);
    /* one pass read them and saw a thread running, the rest read none: the stop does not hold (the system gives the
     * records, and a thread was seen running), and the 10 unread do not end it early */
    thr[0] = 0;
    EXPECT(run_stop(first, thr, 64, &p) == -1 && p.tries == 64 && p.unread == 63 && p.last == -1);
    /* every thread stopped: held at that pass */
    thr[0] = -1, thr[3] = 1;
    EXPECT(run_stop(first, thr, 64, &p) == 0 && p.tries == 4);
    /* every thread stopped or asleep in the system on the last pass: held as it is */
    for (int i = 0; i < 64; i++)
        thr[i] = i % 2 ? 2 : 0;
    EXPECT(run_stop(first, thr, 64, &p) == 0 && p.last == 2);
    /* the last pass found the first thread running again: not held */
    first[63] = 0;
    EXPECT(run_stop(first, thr, 64, &p) == -1 && p.last == 0 && !p.first && p.tries == 63);
    /* the first thread never stopped (the signal kept from the game): not held, no pass counted */
    for (int i = 0; i < 64; i++)
        first[i] = 0;
    EXPECT(run_stop(first, thr, 64, &p) == -1 && p.tries == 0 && p.unread == 0);
}

/* the launch: a stop that does not hold resumes the game and stops it again, up to NG_HOLD_TRIES stops in the 15 s;
 * a traced game is never stopped again. `holds_from`: the stop (1, 2, ...) that holds (0 = none). Returns the stops
 * made; *ok 1 when one held */
static int launch(int holds_from, int traced, unsigned t, int *ok)
{
    int stops = 0, fails_now = 0;
    for (;;) {
        stops++;
        if (holds_from && stops >= holds_from) {
            *ok = 1;
            return stops;
        }
        fails_now++;
        t += 500;
        if (!ng_hold_again(fails_now, traced, t, 15000)) {
            *ok = 0;
            return stops;
        }
        t += 90;
    }
}

static void launch_tries(void)
{
    int ok;
    EXPECT(launch(1, 0, 0, &ok) == 1 && ok);
    EXPECT(launch(3, 0, 0, &ok) == 3 && ok); /* two stops that did not hold, then one that did */
    EXPECT(launch(4, 0, 0, &ok) == NG_HOLD_TRIES && !ok);
    EXPECT(launch(0, 0, 0, &ok) == NG_HOLD_TRIES && !ok);
    EXPECT(launch(2, 1, 0, &ok) == 1 && !ok); /* traced: refused at the first stop that did not hold */
    EXPECT(launch(3, 0, 14000, &ok) == 1 && !ok); /* the 15 s nearly over: no stop more */
    EXPECT(launch(2, 0, 13800, &ok) == 2 && ok);
    EXPECT(ng_hold_again(1, 0, 0, 15000) && ng_hold_again(2, 0, 0, 15000) && !ng_hold_again(3, 0, 0, 15000));
}

static void texts(void)
{
    char out[400], why[160];
    struct ng_stop_seen s;
    memset(&s, 0, sizeof s);
    s.passes = (struct ng_stop_passes){ 250, 0, 0, 1 };
    s.ms = 500, s.threads = 41, s.running = 2, s.tid = 101234, s.state = 2;
    snprintf(s.name, sizeof s.name, "GameMain");
    s.traced = 1, s.tracer = 77;
    snprintf(s.tracer_name, sizeof s.tracer_name, "onionhen-payload12");
    ng_stop_seen_text(out, sizeof out, 126, 1, &s);
    EXPECT(strstr(out, "launch: pid 126 not held in 1 stop; the last: 500 ms, 250 passes with its first thread stopped (0 "
                       "with the threads' records unread), the last pass found a thread running; 2 of 41 threads not stopped "
                       "at its end, the first thread 101234 \"GameMain\" runnable; traced by pid 77 \"onionhen-payload12\"") ==
           out);
    /* the longest name the record holds: the text still fits status.txt's why */
    const int n = ng_stop_why(why, sizeof why, 1, &s);
    EXPECT(n > 0 && n < (int)sizeof why && strstr(why, "another payload (onionhen-payload12) holds or debugs the game") == why);
    s.tracer_name[0] = 0;
    EXPECT(ng_stop_why(why, sizeof why, 1, &s) < (int)sizeof why && strstr(why, "another payload holds or debugs") == why);
    ng_stop_seen_text(out, sizeof out, 126, 1, &s);
    EXPECT(strstr(out, "; traced (its debugger's pid 77, its name not read)"));
    s.traced = 0, s.running = 1, s.state = 3;
    snprintf(s.wait, sizeof s.wait, "nanslp");
    s.passes = (struct ng_stop_passes){ 0, 0, 0, 0 };
    ng_stop_seen_text(out, sizeof out, 126, 3, &s);
    EXPECT(strstr(out, "not held in 3 stops; the last: 500 ms, 0 passes") && strstr(out, "never found the first thread stopped") &&
           strstr(out, "\"GameMain\" asleep (on nanslp); not traced"));
    EXPECT(ng_stop_why(why, sizeof why, 3, &s) < (int)sizeof why &&
           !strcmp(why, "the game did not stop for NG's launch writes in 3 tries: another payload may hold or debug it while "
                        "it starts. Start the game without it"));
    s.running = -1;
    ng_stop_seen_text(out, sizeof out, 126, 3, &s);
    EXPECT(strstr(out, "no thread record could be read at its end; not traced"));
}

int main(void)
{
    stop_passes();
    launch_tries();
    texts();
    if (fails) {
        printf("hold_test: %d failed\n", fails);
        return 1;
    }
    printf("ok hold_test\n");
    return 0;
}
