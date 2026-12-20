/* screen.c - what NG knows of the screen from one game start to the next: does it offer 120 Hz output.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The modes 40 to 120 and 60 to 120 need a 120 Hz screen. The system answers that only inside the game, at its first
 * registration of its scan-out buffers (core/regstub.c asks there, at every start), and that is after the launch stop,
 * where the game's frame limit is lifted and the mode's patches (the upscaler's and graphics' autos) go in. The loader
 * cannot ask before: the question needs the game's video output, and the payload SDK has no call for the loader. So:
 *   - the answers are kept here (state/screen.txt), and the next start uses them: a 120 Hz mode on a screen that
 *     offered none starts as 30 to 60 (ng_mode_launch: no frame limit lifted, no 120 Hz asked, the autos as for 30 to
 *     60). The question is still put at that start, so a 120 Hz screen plugged in since is found and the start after
 *     it gets its mode again. A "yes" is kept at once. A start's "none" is kept as a "no" only when the question, put
 *     again once frame generation runs, says none too (ng_screen_start_keep): the start's question is put at the
 *     game's first registration, while the screen's link may not be settled (a TV on another input, the console's
 *     120 Hz output off for a while), and one such answer must not make the next start a 30 to 60 one whatever Frame
 *     Rates says; the second comes minutes later, with the game in front of the player;
 *   - a Frame Rates change while the game runs to a mode that needs 120 Hz (the row, or Preset setting it) puts the
 *     question at that moment (ng_hz_ask_*): a "none" sets the setting back, to the mode before it or to 30 to 60
 *     where that one needs 120 Hz too, with one notification, and is kept; a "yes" is kept and the setting stays;
 *   - at a start with no such knowledge (the first, or a screen changed since), the answer makes the start run as 30
 *     to 60 all the same (common/ng_launch.h ng_mode_run_why, which the core shows by), unless with force_120hz=1 the
 *     core's display measure finds 120 Hz all the same (NG_RUN_NO_MEASURED); the game's frame limit stays lifted
 *     unless the trial switch limit_back puts it back, by the answer alone (loader/inject.c ng_mode_run,
 *     ng_screen_step_back), and the autos stay as the mode set them until the next start.
 *   - an error code from the system's question is no answer about the screen (ng_screen_answer): this start runs as
 *     30 to 60 by it (common/ng_launch.h ng_launch_120hz), and nothing is kept, so the next start is made as the
 *     starts before decided. The same at a question while the game runs: nothing kept, nothing set back.
 * ps5-mvfg's AUTO learns the screen the same way (IsOutputSupported at its bring-up, m3b3/menu.inc menu_hz_apply) and
 * its first-install preset takes effect at the next launch.
 * The setting `mode` is changed only by a "none" to a change the player made while the game runs, never by a start's
 * answer: the player's choice stays, the status line and a notification say why this start runs another one.
 * A Frame Rates change while the game runs (the switch mode_now=1; ps5-mvfg's Mode takes effect at once) is decided
 * here too (ng_change_*), and loader/main.c mode_change carries it out: the core asks for 120 Hz and takes the mode
 * (core/show.c change_step), then the game's frame limit follows what the start runs now. To or from Unlocked, and the
 * upscaler's and graphics' autos (code patches of the launch), wait for the next start.
 */
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../common/ng_inject.h"
#include "../common/ng_patch.h"
#include "preset.h"
#include "screen.h"

static const char *mode_name(int mode)
{
    return mode == 1 ? "40 to 120" : mode == 2 ? "60 to 120" : mode == 3 ? "Unlocked" : "30 to 60";
}

int ng_screen_read(const char *path)
{
    char text[256];
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NG_SCREEN_UNKNOWN;
    const ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0)
        return NG_SCREEN_UNKNOWN;
    text[n] = 0;
    for (const char *p = text; (p = strstr(p, "hz120=")) != NULL; p += 6)
        if (p == text || p[-1] == '\n')
            return p[6] == '1' && (p[7] == '\n' || !p[7]) ? 1 : p[6] == '0' && (p[7] == '\n' || !p[7]) ? 0 : NG_SCREEN_UNKNOWN;
    return NG_SCREEN_UNKNOWN;
}

int ng_screen_answer(const struct ng_launch *l)
{
    if (!l || l->magic != NG_LAUNCH_MAGIC || l->hz_asked != 2 || l->hz_supported < 0)
        return NG_SCREEN_UNKNOWN; /* an error code: the system refused the question, which says nothing of the screen */
    return l->hz_supported > 0;
}

int ng_screen_keep(const char *path, int said, int *kept)
{
    if (said != 0 && said != 1)
        return 0;
    if (*kept == said)
        return 0;
    char text[300], tmp[300];
    const int n = snprintf(text, sizeof text,
                           "# what the screen offered when NG asked it (loader/screen.c): 120 Hz output 1 = yes, 0 = no\n"
                           "hz120=%d\n", said);
    if (n <= 0 || (size_t)n >= sizeof text || snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return -1;
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    const ssize_t w = write(fd, text, (size_t)n);
    close(fd);
    if (w != n || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    *kept = said;
    return 1;
}

int ng_screen_start_keep(const struct ng_screen_run *s)
{
    const int now = ng_screen_answer(s->l);
    if (now == 1 || ng_screen_measured(s) == 1)
        return NG_START_KEEP_YES;
    return now == 0 && s->kept != 0 && ng_mode_asks_120hz(s->mode) ? NG_START_KEEP_AGAIN : NG_START_KEEP_NOTHING;
}

/* a time of the core's in ms, for printing only */
static double ms_of(const struct ng_screen_seen *v, uint64_t ticks)
{
    return v->tsc_hz ? (double)ticks * 1000.0 / (double)v->tsc_hz : 0.0;
}

int ng_screen_measured(const struct ng_screen_run *s)
{
    const struct ng_screen_seen *v = &s->seen;
    return ng_display_120hz_sure(v->measured, v->wait[0], v->wait[1], v->wait_rc, v->tsc_hz);
}

/* the mode this start runs and why (common/ng_launch.h ng_mode_run_why); with no launch of NG's, the mode as set and
 * why -1 */
static int screen_run(const struct ng_screen_run *s, int *why)
{
    if (s->launch < 0) {
        *why = -1;
        return s->mode;
    }
    /* as the core decides (core/core.h mode_run): the answer, the display measure, force_120hz and the frame limit put
     * back or not, both as at the start */
    return ng_mode_run_why(s->mode, s->l, ng_screen_measured(s), s->force, s->limit_back <= 0, why);
}

int ng_screen_mode(const struct ng_screen_run *s)
{
    int why;
    return screen_run(s, &why);
}

int ng_screen_launch_known(int known, int force)
{
    return force >= 2 && known == 0 ? NG_SCREEN_UNKNOWN : known;
}

/* 1 = the start's "no" still waits for the core's display measure (ng_mode_run_waits): it is not in, and it will come */
static int screen_waits(const struct ng_screen_run *s)
{
    return ng_mode_run_waits(s->mode, s->l, s->force, s->limit_back <= 0) && !s->seen.measured && !s->no_measure;
}

int ng_screen_status(char *out, size_t cap, const struct ng_screen_run *s)
{
    const struct ng_launch *l = s->l;
    int why;
    const int now = ng_screen_answer(l), run = screen_run(s, &why);
    static const char *const said[] = { "no", "yes" };
    char asked[96];
    if (s->launch < 0 || !l)
        snprintf(asked, sizeof asked, "no launch of NG's at this start");
    else if (l->magic == NG_LAUNCH_MAGIC && l->hz_asked == 2 && l->hz_supported < 0)
        snprintf(asked, sizeof asked, "the question failed (%#x): nothing kept", (unsigned)l->hz_supported);
    else if (now == NG_SCREEN_UNKNOWN)
        snprintf(asked, sizeof asked, "not answered (the system's video functions not found, or no call seen)");
    else if (l->hz_want == 1)
        snprintf(asked, sizeof asked, "offered %#x, 120 Hz requested: answer %#x", (unsigned)l->hz_supported, (unsigned)l->hz_rc);
    else
        snprintf(asked, sizeof asked, "offered %#x, not requested", (unsigned)l->hz_supported);
    int n = snprintf(out, cap, "screen_120hz=%s (this start: %s; known at the launch: %s)\n",
                     now == NG_SCREEN_UNKNOWN ? (s->known == NG_SCREEN_UNKNOWN ? "not known" : said[s->known]) : said[now],
                     asked, s->known == NG_SCREEN_UNKNOWN ? "not known" : said[s->known]);
    if (n <= 0 || (size_t)n >= cap)
        return 0;
    const char *const from = s->by_preset ? "the preset's" : "set in settings.txt or the game's menu";
    int m;
    if (run == s->mode) {
        char tail[160] = "";
        if (why == NG_RUN_FORCED)
            snprintf(tail, sizeof tail, "; forced by force_120hz=2, whatever the system and the display measure say");
        else if (why == NG_RUN_NO_MEASURED)
            snprintf(tail, sizeof tail, "; the system said no (offered %#x, answer %#x), but the display measures %.2f ms a "
                     "frame: the output is 120 Hz", (unsigned)l->hz_supported, (unsigned)l->hz_rc, ms_of(&s->seen, s->seen.measured));
        m = snprintf(out + n, cap - (size_t)n, "mode_run=%d (%s): as set (%s)%s\n", run, mode_name(run), from, tail);
    } else if (why == NG_RUN_MADE_FOR_60) {
        char tail[160] = "";
        if (now == 1)
            snprintf(tail, sizeof tail, ". It offers 120 Hz now: the next start is made for the mode set");
        else if (now == 0)
            snprintf(tail, sizeof tail, ". It offers none at this start either: the next start is made for 30 to 60 too");
        else if (l->hz_asked == 2)
            snprintf(tail, sizeof tail, ". The question failed at this start (%#x): nothing kept, the next start is made "
                     "for 30 to 60 too and asks again", (unsigned)l->hz_supported);
        m = snprintf(out + n, cap - (size_t)n,
                     "mode_run=%d (%s) for this start: mode=%d (%s, %s) needs a 120 Hz screen, and this screen offered none "
                     "when asked before, so the start was made for 30 to 60 (frame limit, upscaler and graphics)%s\n", run,
                     mode_name(run), s->mode, mode_name(s->mode), from, tail);
    } else if (why == NG_RUN_NO || why == NG_RUN_LIMIT_BACK) {
        const char *back = s->limit_back > 0 ? "the game's frame limit is back"
                           : s->limit_back < 0 ? "the game's frame limit could NOT be put back (it stays lifted)"
                           : s->unlock > 0 ? "the game's frame limit stays lifted (limit_back=0)"
                                           : "the game's frame limit was not lifted";
        char said_no[64];
        if (l->hz_supported < 0)
            snprintf(said_no, sizeof said_no, "the system's question failed (answer %#x)", (unsigned)l->hz_supported);
        else if (l->hz_supported == 0)
            snprintf(said_no, sizeof said_no, "this screen offers none (answer %#x)", (unsigned)l->hz_supported);
        else
            snprintf(said_no, sizeof said_no, "the system refused it (answer %#x)", (unsigned)l->hz_rc);
        /* the next start: made for 30 to 60 once the "none" is kept, by the question put again (ng_screen_start_keep) */
        const char *next = now != 0          ? ""
                           : s->kept == 0    ? ", which is made for 30 to 60"
                           : s->kept == 1 && s->again == 2
                               ? ", which is made for the mode set: the screen offered 120 Hz when asked again"
                           : s->again < 0 ? ", which is made for the mode set and asks again (the question put again got "
                                            "no answer)"
                                          : ", which is made for 30 to 60 only if the question put again once frame "
                                            "generation runs says none too";
        m = snprintf(out + n, cap - (size_t)n,
                     "mode_run=%d (%s) for this start: mode=%d (%s, %s) needs a 120 Hz screen, and %s. Since the answer "
                     "came: %s; the upscaler and graphics stay as for %s until the next start%s\n",
                     run, mode_name(run), s->mode, mode_name(s->mode), from, said_no, back, mode_name(s->mode), next);
    } else { /* NG_RUN_NONE_SLOW */
        m = snprintf(out + n, cap - (size_t)n,
                     "mode_run=%d (%s) for this start: mode=%d (%s, %s) needs a 120 Hz screen, and the display measures "
                     "%.2f ms a frame: the core shows as 30 to 60 (no answer from the system: the frame limit stays as "
                     "the launch set it)\n",
                     run, mode_name(run), s->mode, mode_name(s->mode), from, s->display_ms);
    }
    if (m <= 0 || (size_t)m >= cap - (size_t)n)
        return 0;
    return n + m;
}

int ng_screen_note(char *out, size_t cap, const struct ng_screen_run *s)
{
    int why;
    const int run = screen_run(s, &why);
    if (run == s->mode || !ng_mode_asks_120hz(s->mode))
        return 0;
    const struct ng_launch *l = s->l;
    if (screen_waits(s)) /* the display measure may still find 120 Hz (NG_RUN_NO_MEASURED) */
        return -1;
    const int now = ng_screen_answer(l), failed = l->hz_asked == 2 && l->hz_supported < 0;
    if (why == NG_RUN_MADE_FOR_60 && now == 1)
        snprintf(out, cap, "Frame Rates %s runs as %s FPS at this start: the screen had no 120 Hz at the starts before. It "
                 "offers 120 Hz now: %s FPS from the next game start.", mode_name(s->mode), mode_name(run),
                 mode_name(s->mode));
    else if (why == NG_RUN_MADE_FOR_60 && failed)
        snprintf(out, cap, "Frame Rates %s runs as %s FPS at this start: the screen had no 120 Hz at the starts before, and "
                 "the question failed now. The next game start asks again.", mode_name(s->mode), mode_name(run));
    else if (why == NG_RUN_MADE_FOR_60)
        snprintf(out, cap, "Frame Rates %s runs as %s FPS: this screen offered no 120 Hz at this start and the ones before. "
                 "Each game start asks it again.", mode_name(s->mode), mode_name(run));
    else if ((why == NG_RUN_NO || why == NG_RUN_LIMIT_BACK) && l->hz_want == 1 && l->hz_supported > 0)
        snprintf(out, cap, "%s FPS: the system refused 120 Hz output (%#x), so the game runs at %s FPS.", mode_name(s->mode),
                 (unsigned)l->hz_rc, mode_name(run));
    else if (failed)
        snprintf(out, cap, "%s FPS: the question for 120 Hz output failed (%#x), so the game runs at %s FPS at this start. "
                 "The next game start asks again.", mode_name(s->mode), (unsigned)l->hz_supported, mode_name(run));
    else
        snprintf(out, cap, "%s FPS needs a 120 Hz screen, and this one offers none: the game runs at %s FPS.",
                 mode_name(s->mode), mode_name(run));
    return 1;
}

int ng_screen_again_note(char *out, size_t cap, const struct ng_screen_run *s)
{
    if (!ng_mode_asks_120hz(s->mode) || ng_screen_mode(s) == s->mode)
        return 0;
    return snprintf(out, cap, "The screen offers 120 Hz now: %s FPS from the next game start.", mode_name(s->mode)) > 0;
}

/* --- the system's 120 Hz question alone while the game runs --- */

int ng_hz_ask_next(struct ng_hz_ask *a, int want, int can_put, long long now)
{
    if (a->kind != NG_HZ_ASK_NONE) {
        if (can_put && now - a->at <= NG_HZ_ASK_WAIT_MS)
            return NG_HZ_NEXT_WAIT; /* given up at once once NG's core is out: no answer can come */
        a->was = a->kind, a->kind = NG_HZ_ASK_NONE;
        a->late++;
        if (a->was == NG_HZ_ASK_CHANGE)
            a->last = want; /* the setting stays as set */
        return NG_HZ_NEXT_LATE;
    }
    if (a->last < 0) {
        a->last = want; /* the start's own setting: the start's question decides for it */
    } else if (want != a->last) {
        const int from = a->last;
        a->last = want;
        if (ng_mode_asks_120hz(want)) {
            if (!can_put) {
                a->was = NG_HZ_ASK_CHANGE;
                a->cannot++;
                return NG_HZ_NEXT_CANNOT;
            }
            a->kind = NG_HZ_ASK_CHANGE, a->from = from, a->at = now;
            a->asked++;
            return NG_HZ_NEXT_ASK;
        }
    }
    if (a->start_due && !can_put) { /* the start's question put again cannot come: nothing kept */
        a->start_due = 0;
        a->was = NG_HZ_ASK_START;
        a->cannot++;
        return NG_HZ_NEXT_CANNOT;
    }
    if (a->start_due) {
        a->start_due = 0;
        a->kind = NG_HZ_ASK_START, a->at = now;
        a->asked++;
        return NG_HZ_NEXT_ASK;
    }
    return NG_HZ_NEXT_NONE;
}

int ng_hz_ask_answer(struct ng_hz_ask *a, int want, int put, int32_t offered, double ms, int *to)
{
    a->was = a->kind, a->kind = NG_HZ_ASK_NONE;
    a->answered++;
    a->put = put, a->offered = put ? offered : 0, a->ms = ms;
    const int change = a->was == NG_HZ_ASK_CHANGE;
    if (!put || offered < 0) {
        a->failed++;
        if (change)
            a->last = want;
        return NG_HZ_SAID_FAILED;
    }
    if (offered == 0 && a->force == 1 && a->measured == 1) { /* the display runs 120 Hz all the same */
        a->overruled++;
        if (change)
            a->last = want;
        return NG_HZ_SAID_YES;
    }
    if (change && offered == 0 && ng_mode_asks_120hz(want) && a->force < 2) {
        /* the start's own rule for a screen that offers none: the mode before, or 30 to 60 where it needs 120 Hz too */
        *to = ng_mode_launch(a->from, 0);
        a->last = *to;
        a->backs++;
        a->back_from = want, a->back_to = *to, a->back_rc = 0, a->back_was = a->from;
        return NG_HZ_SAID_BACK;
    }
    if (change)
        a->last = want;
    return offered > 0 ? NG_HZ_SAID_YES : NG_HZ_SAID_NONE;
}

int ng_hz_ask_holds(const struct ng_hz_ask *a, int want)
{
    return a->kind != NG_HZ_ASK_NONE || (a->last >= 0 && want != a->last);
}

int ng_hz_ask_note(char *out, size_t cap, const struct ng_hz_ask *a)
{
    if (!a->backs)
        return 0;
    char too[64] = ""; /* the mode before needs 120 Hz as well: why the row is not back at it */
    if (a->back_was != a->back_to && ng_mode_asks_120hz(a->back_was))
        snprintf(too, sizeof too, ", as %s needs one too", mode_name(a->back_was));
    return snprintf(out, cap, "%s FPS needs a 120 Hz screen, and this one offers none: %s Frame Rates to %s%s.",
                    mode_name(a->back_from), a->back_rc == 0 ? "FGNG set" : "set", mode_name(a->back_to), too) > 0;
}

int ng_hz_ask_status(char *out, size_t cap, const struct ng_hz_ask *a)
{
    static const char *const kinds[] = { "none", "a Frame Rates change", "the start's question put again" };
    char last[160] = "none yet";
    if (a->answered)
        snprintf(last, sizeof last, "%s: %s%#x in %.1f ms", kinds[a->was], a->put ? "answer " : "not put (the system's "
                 "function not found), ", (unsigned)a->offered, a->ms);
    char back[96] = "";
    if (a->backs)
        snprintf(back, sizeof back, "; last set back: %d (%s) to %d (%s)%s", a->back_from, mode_name(a->back_from),
                 a->back_to, mode_name(a->back_to), a->back_rc == 0 ? "" : ", settings.txt NOT written");
    char overruled[96] = "";
    if (a->overruled)
        snprintf(overruled, sizeof overruled, ", none taken as 120 Hz by the display measure %d", a->overruled);
    const int n = snprintf(out, cap, "hz_question=asked %d, answered %d (failed or not put %d), no answer %d, not put "
                           "(NG not in the game) %d, set back %d%s%s; last: %s%s\n", a->asked, a->answered, a->failed,
                           a->late, a->cannot, a->backs, overruled, a->kind ? " (one waits)" : "", last, back);
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* --- a Frame Rates change while the game runs (the switch mode_now) --- */

int ng_change_next(const struct ng_change *c, int want, int running, int now)
{
    if (c->asked >= 0)
        return NG_CHANGE_NEXT_WAIT;
    if (want == running || want < 0 || want > 3)
        return NG_CHANGE_NEXT_NONE;
    if (!now)
        return NG_CHANGE_NEXT_START;
    if (want == 3 || running == 3)
        return NG_CHANGE_NEXT_UNLOCKED;
    if (want == c->refused)
        return NG_CHANGE_NEXT_REFUSED;
    return NG_CHANGE_NEXT_ASK;
}

void ng_change_ask(struct ng_change *c, const struct ng_screen_run *s, int want)
{
    c->asked = want;
    c->from = s->mode;
    /* 120 Hz is asked for where the mode needs it and the output is not known to be 120 Hz: never asked at this
     * start (hz_want 0, or 2 at a start made for 30 to 60), refused, or no answer (common/ng_launch.h) */
    c->hz = ng_mode_asks_120hz(want) && (ng_launch_120hz(s->l) != 1 || ng_screen_measured(s) != 1);
    /* the launch block's answer was at the game's first registration; a game mode (PBZ's Performance) can set the
     * output to 60 after it, so the display measure says whether 120 Hz is really there now */
}

int ng_change_answer(struct ng_change *c, struct ng_screen_run *s, const struct ng_shared *p, int by_preset)
{
    const int want = c->asked;
    c->asked = -1;
    c->why = p->change_why;
    if (c->why != NG_CHANGE_APPLIED) {
        c->refused = want, c->refused_mode = want, c->refused_bytes = p->change_bytes;
        return 0;
    }
    c->refused = -1;
    c->applied++;
    c->last_from = c->from, c->last_to = want, c->last_did = p->change_did;
    c->last_offer = s->l ? s->l->hz_supported : 0, c->last_rc = s->l ? s->l->hz_rc : -1;
    c->last_hz_ms = p->tsc_hz ? (double)p->change_hz_ticks * 1000.0 / (double)p->tsc_hz : 0.0;
    s->mode = want, s->by_preset = by_preset;
    if (ng_mode_asks_120hz(want) && s->l) /* as the core decided it (core/show.c change_step) */
        s->limit_back = ng_mode_change_back(want, s->l, s->force, s->back_on);
    return 1;
}

int ng_change_limit(const struct ng_screen_run *s, int run)
{
    if (!ng_mode_lifts(s->mode))
        return 0; /* 30 to 60: the game's own, as at a start made for it */
    return run == s->mode || s->limit_back <= 0 ? 1 : 0;
}

void ng_change_refusal_clear(struct ng_change *c, int want)
{
    if (c->refused >= 0 && want != c->refused)
        c->refused = -1; /* the setting changed since: asked again when it comes back */
}

int ng_change_note(char *out, size_t cap, const struct ng_change *c, const struct ng_screen_run *s)
{
    if (c->why == NG_CHANGE_MEMORY)
        return snprintf(out, cap, "%s FPS: not enough memory free for FSR3's second added frame now, so the game stays at "
                        "%s FPS until Frame Rates is changed again or the next game start.", mode_name(c->refused_mode),
                        mode_name(ng_screen_mode(s))) > 0;
    if (c->why == NG_CHANGE_NOT_LIVE)
        return snprintf(out, cap, "%s FPS takes effect at the next game start.", mode_name(c->refused_mode)) > 0;
    if (ng_screen_note(out, cap, s) == 1)
        return 1;
    return snprintf(out, cap, "Frame Rates: %s FPS now.", mode_name(ng_screen_mode(s))) > 0;
}

/* the last change's 120 Hz part, from what the core did (struct ng_shared change_did), not from what was asked */
static void change_hz_said(char *out, size_t cap, const struct ng_change *c)
{
    if (!(c->last_did & NG_CHANGE_DID_ASKED))
        snprintf(out, cap, "no 120 Hz request");
    else if (!(c->last_did & NG_CHANGE_DID_REQUEST))
        snprintf(out, cap, "120 Hz asked: the screen offers none (%#x), no request (%.1f ms in the game's flip)",
                 (unsigned)c->last_offer, c->last_hz_ms);
    else
        snprintf(out, cap, "120 Hz requested (answer %#x, %.1f ms in the game's flip), %s", (unsigned)c->last_rc,
                 c->last_hz_ms, c->last_did & NG_CHANGE_DID_MEASURED ? "the display measured again 2 s later"
                                                                     : "the display was 120 Hz already, not measured again");
}

static const char *limit_said(int act, int rc)
{
    if (act == 1)
        return rc > 0 ? "the game's frame limit lifted" : rc == 0 ? "the game's frame limit lifted already"
                                                                  : "the game's frame limit could NOT be lifted";
    return rc > 0 ? "the game's frame limit back" : rc == 0 ? "the game's own frame limit in place already"
                                                            : "the game's frame limit could NOT be put back";
}

int ng_change_status(char *out, size_t cap, const struct ng_change *c, const struct ng_screen_run *s, int want, int now)
{
    const int running = s->mode, run = ng_screen_mode(s);
    char last[512] = "", hz[160];
    if (c->applied) {
        change_hz_said(hz, sizeof hz, c);
        snprintf(last, sizeof last, "; last applied while the game runs (%d so far): %s to %s, the added frames and the "
                 "flip rate from the stage's next start, %s, %s; the upscaler and graphics autos stay as made at the game "
                 "start until the next start", c->applied, mode_name(c->last_from), mode_name(c->last_to), hz,
                 limit_said(c->last_act, c->last_act_rc));
    }
    char head[200];
    switch (ng_change_next(c, want, running, now)) {
    case NG_CHANGE_NEXT_WAIT:
        snprintf(head, sizeof head, "%s asked of the core, waiting", mode_name(c->asked));
        break;
    case NG_CHANGE_NEXT_ASK:
        snprintf(head, sizeof head, "%s set, %s runs: to be asked of the core", mode_name(want), mode_name(run));
        break;
    case NG_CHANGE_NEXT_START:
        snprintf(head, sizeof head, "%s set, %s runs: waits for the next game start (mode_now=0)", mode_name(want),
                 mode_name(run));
        break;
    case NG_CHANGE_NEXT_UNLOCKED:
        snprintf(head, sizeof head, "%s set, %s runs: to or from Unlocked waits for the next game start", mode_name(want),
                 mode_name(run));
        break;
    case NG_CHANGE_NEXT_REFUSED:
        if (c->why == NG_CHANGE_MEMORY)
            snprintf(head, sizeof head, "%s refused: FSR3 needs %llu MiB for two added frames, not free; %s runs until "
                     "Frame Rates is changed again or the next game start", mode_name(want),
                     (unsigned long long)(c->refused_bytes >> 20), mode_name(run));
        else
            snprintf(head, sizeof head, "%s refused by the core; %s runs until Frame Rates is changed again or the next "
                     "game start", mode_name(want), mode_name(run));
        break;
    default:
        snprintf(head, sizeof head, "no change waits: %s set, %s runs (mode_now=%d)", mode_name(want), mode_name(run), now);
        break;
    }
    const int n = snprintf(out, cap, "mode_change=%s%s\n", head, last);
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* 1 = the core runs on 119.88 Hz by the VRR rule (common/ng_launch.h ng_display_vrr, as core/tests.c display_take
 * decides it with the mode this start runs) */
static int screen_vrr(const struct ng_screen_run *s, int run)
{
    const struct ng_screen_seen *v = &s->seen;
    return v->forced && ng_display_vrr(v->wait[0], v->wait[1], v->wait_rc, v->tsc_hz, s->l, run, s->force);
}

/* 1 = the measure's waits are both at the lowest rate of a screen with VRR (common/ng_launch.h ng_display_waits_idle,
 * the VRR rule's second shape), 0 = not; the rule's first shape is one wait a 120 Hz frame (ng_display_waits_vrr) */
static int screen_idle(const struct ng_screen_seen *v)
{
    return ng_display_waits_idle(v->wait[0], v->wait[1], v->wait_rc, v->tsc_hz);
}

/* the measure's waits, the shorter and the longer, in ms */
static double wait_short_ms(const struct ng_screen_seen *v)
{
    return ms_of(v, v->wait[0] < v->wait[1] ? v->wait[0] : v->wait[1]);
}
static double wait_long_ms(const struct ng_screen_seen *v)
{
    return ms_of(v, v->wait[0] < v->wait[1] ? v->wait[1] : v->wait[0]);
}

/* status.txt output_decision=: the DISAGREE case (the system granted 120 Hz, NG's bare vblank measure says a frame of 10
 * ms or more): what it does to the start, what the measure most likely was, and what force_120hz does about it */
static void output_disagree(char *buf, size_t cap, const struct ng_screen_run *s)
{
    const struct ng_screen_seen *v = &s->seen;
    const double at = ms_of(v, v->measured);
    /* one wait a 120 Hz frame and the other slow, or both at a VRR screen's lowest rate, both answered: what the VRR
     * rule takes (force_120hz=1) */
    const int idle = screen_idle(v), vrr = idle || ng_display_waits_vrr(v->wait[0], v->wait[1], v->wait_rc, v->tsc_hz);
    const int sixty = !vrr && at >= 16.0 && at <= 17.5; /* 59.94 or 60 Hz: an output at 60 Hz */
    char flips[200] = "";
    if (vrr && s->force == 0)
        snprintf(flips, sizeof flips, "; force_120hz=1 takes 119.88 Hz from such a measure (the VRR rule)");
    else if (v->flip_check == 1 && v->flip_runs)
        snprintf(flips, sizeof flips, "; the flips are timed (force_120hz=1): %u runs so far, the shortest %.2f ms a flip, "
                 "%u of them at %.1f ms or less (120 Hz is taken at %u)", v->flip_runs, ms_of(v, v->flip_min), v->flip_short,
                 ng_flip_limit_us(s->flip_wide) / 1000.0, NG_FLIP_CHECK_RUNS);
    else if (v->flip_check == 1)
        snprintf(flips, sizeof flips, "; the flips are timed (force_120hz=1): no run timed yet");
    else if (!sixty && s->force == 0)
        snprintf(flips, sizeof flips, "; force_120hz=1 times the flips while the game's ask for the next vblank and takes 120 "
                 "Hz from runs at %.1f ms a flip or less, which no 60 Hz output shows", ng_flip_limit_us(s->flip_wide) / 1000.0);
    char what[200];
    if (idle)
        snprintf(what, sizeof what, "its waits are both a screen with VRR at its lowest rate while nothing flips (%.2f and "
                 "%.2f ms, 20.6 to 21.2 ms: no output at a fixed 60 or 120 Hz ends a wait there)", wait_short_ms(v),
                 wait_long_ms(v));
    else if (vrr)
        snprintf(what, sizeof what, "its waits are a 120 Hz frame (%.2f ms) and one of 10 ms or more (%.2f ms; about "
                 "20.9 ms is a screen with VRR at its lowest rate while nothing flips)", wait_short_ms(v), wait_long_ms(v));
    else
        snprintf(what, sizeof what, "%s", sixty ? "a frame of about 16.68 ms is an output at 60 Hz in spite of the grant"
                                                : "its waits are of no shape the VRR rule takes (neither a 120 Hz frame, nor "
                                                  "both a screen with VRR at its lowest rate, about 20.9 ms)");
    snprintf(buf, cap, "DISAGREE: the system granted 120 Hz, but the display measures %.2f ms a frame, so %s; %s%s", at,
             s->mode == 1 ? "40 to 120 adds 1 frame to each frame of the game, not 2"
                          : "the time grid and Anti-Lag run on that frame (60 to 120 adds 1 frame either way)",
             what, flips);
}

/* status.txt output_decision=: which case this start was (ng_mode_run_why's `why`, worded here and nowhere decided),
 * with what the display showed where the case is the mode as set. `plain` is ng_display_120hz of the measure alone */
static const char *output_case(char *buf, size_t cap, const struct ng_screen_run *s, int why, int plain)
{
    const struct ng_screen_seen *v = &s->seen;
    const double at = ms_of(v, v->measured);
    switch (why) {
    case NG_RUN_AS_SET:
        return "the mode set asks for no 120 Hz output";
    case NG_RUN_MADE_FOR_60:
        return "30 to 60: the start was made for 30 to 60 (no 120 Hz when the screen was asked before: state/screen.txt)";
    case NG_RUN_LIMIT_BACK:
        return "30 to 60: the system said no, and limit_back put the game's frame limit back";
    case NG_RUN_NO:
        if (screen_waits(s))
            return "30 to 60 so far: the system said no; the display measure decides (one at 120 Hz gives the mode as set)";
        if (s->force == 1)
            return "30 to 60: the system said no, and the display measure does not overrule it (only one at 120 Hz with both "
                   "waits answered and each 120 Hz alone does)";
        snprintf(buf, cap, "30 to 60: the system said no (force_120hz=%d: no display measure overrules it)", s->force);
        return buf;
    case NG_RUN_NONE_SLOW:
        return "30 to 60: no answer from the system, and the display measures a frame of 10 ms or more";
    case NG_RUN_NO_MEASURED:
        return "120 Hz by the measure: the system said no, the display measures 120 Hz with both waits answered and each "
               "120 Hz (force_120hz=1; ps5-mvfg decides by the measure too)";
    default:
        break;
    }
    if (why < 0)
        return "no launch of NG's at this start: the mode as set";
    if (!v->measured)
        return "as set so far: the display is not measured yet (frame generation not started)";
    if (screen_vrr(s, s->mode) && screen_idle(v)) /* every case from here on runs the mode as set */
        snprintf(buf, cap, "120 Hz: granted by the system, and the measure shows a screen with VRR: both waits its lowest "
                 "rate while nothing flips (%.2f and %.2f ms; 20.6 to 21.2 ms, where no output at a fixed 60 or 120 Hz "
                 "ends a wait), so the core runs on 119.88 Hz, not on their mean of %.2f ms (the VRR rule, both waits "
                 "idle, force_120hz=1)", wait_short_ms(v), wait_long_ms(v), at);
    else if (screen_vrr(s, s->mode))
        snprintf(buf, cap, "120 Hz: granted by the system, and the measure shows a screen with VRR: one wait a 120 Hz frame "
                 "(%.2f ms), the other 10 ms or more (%.2f ms; about 20.9 ms is its lowest rate while nothing flips), so "
                 "the core runs on 119.88 Hz, not on their mean of %.2f ms (the VRR rule, force_120hz=1)", wait_short_ms(v), wait_long_ms(v), at);
    else if (v->forced)
        snprintf(buf, cap, "as set, the display taken as 119.88 Hz by force_120hz=%d: the measure said %.2f ms a frame",
                 s->force, at);
    else if (why == NG_RUN_FORCED)
        snprintf(buf, cap, "as set, forced by force_120hz=2 (the system's answer not 120 Hz)");
    else if (why == NG_RUN_NONE)
        snprintf(buf, cap, "as set: no answer from the system, the display measures %.2f ms a frame", at);
    else if (v->flip_check == 2) /* NG_RUN_GRANTED from here on */
        snprintf(buf, cap, "120 Hz: granted by the system and shown by the flips (force_120hz=1: %u runs at %.1f ms a flip or "
                 "less, the shortest %.2f ms); the bare vblanks of the measure came %.2f ms apart (as a screen with VRR gives "
                 "them while nothing flips)", v->flip_short, ng_flip_limit_us(s->flip_wide) / 1000.0,
                 ms_of(v, v->flip_min), at);
    else if (plain == 1)
        return "120 Hz: granted by the system and measured";
    else if (plain == 0)
        output_disagree(buf, cap, s);
    else
        snprintf(buf, cap, "120 Hz: granted by the system; the display measures %.2f ms a frame, neither 60 nor 120 Hz", at);
    return buf;
}

int ng_screen_output(char *out, size_t cap, const struct ng_screen_run *s)
{
    const struct ng_launch *l = s->l;
    const struct ng_screen_seen *v = &s->seen;
    int why;
    const int run = screen_run(s, &why);
    const int plain = ng_display_120hz(v->measured, v->tsc_hz);
    char buf[512], sys[128], disp[320], flips[200], added[64]; /* disp: its longest line is 266 characters */
    const char *c = output_case(buf, sizeof buf, s, why, plain);
    if (s->launch < 0 || !l || l->magic != NG_LAUNCH_MAGIC)
        snprintf(sys, sizeof sys, "no launch block");
    else if (l->hz_asked != 2)
        snprintf(sys, sizeof sys, "not answered (asked %u)", l->hz_asked);
    else if (l->hz_want == 1)
        snprintf(sys, sizeof sys, "offered %#x, request answer %#x", (unsigned)l->hz_supported, (unsigned)l->hz_rc);
    else
        snprintf(sys, sizeof sys, "offered %#x, not requested (%s)", (unsigned)l->hz_supported,
                 l->hz_want == 2 ? "no 120 Hz at the starts before" : "the start's mode asks none");
    if (!v->measured) {
        snprintf(disp, sizeof disp, "not measured yet");
    } else {
        char rc[72] = "";
        if (v->wait_rc) /* a refused wait is not measured again: one or the other */
            snprintf(rc, sizeof rc, ", a wait refused %#x", (unsigned)v->wait_rc);
        else if (v->measures > 1) /* the VRR rule took none before it, or the frame was no known rate (ng_display_again) */
            snprintf(rc, sizeof rc, ", the last of %u measures", v->measures);
        snprintf(disp, sizeof disp, "measured %.3f ms (waits %.3f and %.3f ms%s): %s%s", ms_of(v, v->measured),
                 ms_of(v, v->wait[0]), ms_of(v, v->wait[1]), rc,
                 plain == 1 ? "120 Hz" : plain == 0 ? "not 120 Hz" : "neither 60 nor 120 Hz",
                 screen_vrr(s, run) && screen_idle(v) ? "; run on 8.342 ms (119.88 Hz) by the VRR rule (both waits a screen "
                                                       "with VRR at its lowest rate)"
                 : screen_vrr(s, run) ? "; run on 8.342 ms (119.88 Hz) by the VRR rule (one wait a 120 Hz frame)"
                 : v->forced        ? "; run on 8.342 ms (119.88 Hz) by force_120hz=2"
                 : v->flip_check == 2 ? "; run on 8.342 ms (119.88 Hz) from the flips" : "");
    }
    if (v->flip_check == 0)
        snprintf(flips, sizeof flips, "not timed");
    else
        snprintf(flips, sizeof flips, "%s: %u runs of two flips or more, %u at %.1f ms a flip or less, the shortest %.3f ms; "
                 "the game's flip mode %u%s", v->flip_check == 2 ? "120 Hz shown" : "timing", v->flip_runs, v->flip_short,
                 ng_flip_limit_us(s->flip_wide) / 1000.0, ms_of(v, v->flip_min), v->flip_mode,
                 v->flip_mode == NG_FLIP_MODE_VSYNC ? " (at the next vblank)" : " (not at the next vblank: no run is timed)");
    if (v->mode_live && v->added)
        snprintf(added, sizeof added, "%u (%ux)", v->added, v->added + 1);
    else
        snprintf(added, sizeof added, "none yet");
    const int n = snprintf(out, cap,
                           "output_decision=%s; system: %s; display: %s; flip check: %s; HDR %s; force_120hz=%d; frames "
                           "added to each frame of the game: %s\n",
                           c, sys, disp, flips, v->hdr ? "on (10-bit)" : "off", s->force, added);
    if (n <= 0 || (size_t)n >= cap)
        return 0;
    int m;
    if (v->output_read < 0)
        m = snprintf(out + n, cap - (size_t)n, "output_status=not read: output_read was 0 when NG went into the game, or "
                     "sceVideoOutGetResolutionStatus was not found\n");
    else if (!v->output_read)
        m = snprintf(out + n, cap - (size_t)n, "output_status=not read (output_read=0)\n");
    else if (!v->out_reads)
        m = snprintf(out + n, cap - (size_t)n, "output_status=not read yet (at the display measure, then about every 20 s)\n");
    else
        m = snprintf(out + n, cap - (size_t)n,
                     "output_status=at the display measure: answer %#x refresh id %u %ux%u; last: answer %#x refresh id %u "
                     "%ux%u; reads %u, refresh changed %u times (the system's own refresh id: 13 = 119.88 Hz, 3 = 59.94 Hz)\n",
                     (unsigned)v->out_rc[0], v->out_refresh[0], v->out_w[0], v->out_h[0], (unsigned)v->out_rc[1],
                     v->out_refresh[1], v->out_w[1], v->out_h[1], v->out_reads, v->out_changes);
    if (m <= 0 || (size_t)m >= cap - (size_t)n)
        return 0;
    return n + m;
}

int ng_screen_grid(char *out, size_t cap, int vrr, double game_ms)
{
    const int n = vrr ? snprintf(out, cap, "(the display frame the grid runs on: 119.88 Hz with no fit, a screen with VRR "
                                 "by the VRR rule, output_decision=) game_ms=%.3f (the game's own frame time, which the "
                                 "period follows there, from the mode's frame time to three of them; 0 = not measured "
                                 "yet) ", game_ms)
                      : snprintf(out, cap, "(the display frame the grid runs on, fitted to the times of the shown flips; "
                                 "0 = not measured yet: no grid) ");
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* the line added_why= as it is made: its parts after "added_why=", the first part's code the head */
struct added_line {
    char *out;
    size_t cap;
    int n;    /* bytes written; -1 = it did not fit */
    int head; /* enum ng_added_why, -1 = no part yet */
};

static void added_part(struct added_line *a, int code, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void added_part(struct added_line *a, int code, const char *fmt, ...)
{
    if (a->n < 0)
        return;
    const int k = snprintf(a->out + a->n, a->cap - (size_t)a->n, "%s", a->head < 0 ? "added_why=" : "; also: ");
    if (k <= 0 || (size_t)k >= a->cap - (size_t)a->n) {
        a->n = -1;
        return;
    }
    a->n += k;
    va_list ap;
    va_start(ap, fmt);
    const int m = vsnprintf(a->out + a->n, a->cap - (size_t)a->n, fmt, ap);
    va_end(ap);
    if (m <= 0 || (size_t)m >= a->cap - (size_t)a->n) {
        a->n = -1;
        return;
    }
    a->n += m;
    if (a->head < 0)
        a->head = code;
}

/* Words what the core and the launch decided (ng_mode_run_why, ng_display_adds_two); decides nothing. NG's scan-out
 * buffers are not among them: the launch asks for 4 and the blob takes all or none, so a stage that shows has 4 */
int ng_screen_added(char *out, size_t cap, const struct ng_screen_run *s, int *head)
{
    const struct ng_screen_seen *v = &s->seen;
    struct added_line a = { out, cap, 0, -1 };
    int why;
    const int run = screen_run(s, &why);
    const int two = ng_display_adds_two(v->vblank, v->tsc_hz);
    char buf[512], flips[200];
    if (!v->mode_live)
        added_part(&a, NG_ADDED_NOT_YET, "none yet: no frame of NG's shown (frame generation not started, paused before "
                   "its first frame, or Unlocked)");
    if (ng_mode_asks_120hz(s->mode) && run == 0)
        added_part(&a, NG_ADDED_RUN, "%s set, the start runs 30 to 60 (output_decision=: %s)", mode_name(s->mode),
                   output_case(buf, sizeof buf, s, why, ng_display_120hz(v->measured, v->tsc_hz)));
    if (v->mode_live == 2 && !two) {
        if (v->flip_check == 1)
            snprintf(flips, sizeof flips, "the flips are timed: %u runs, %u at %.1f ms a flip or less of the %u that take "
                     "120 Hz, the shortest %.2f ms; the game's flip mode %u%s", v->flip_runs, v->flip_short,
                     ng_flip_limit_us(s->flip_wide) / 1000.0, NG_FLIP_CHECK_RUNS, ms_of(v, v->flip_min), v->flip_mode,
                     v->flip_mode == NG_FLIP_MODE_VSYNC ? "" : " (not at the next vblank: no run is timed)");
        else
            snprintf(flips, sizeof flips, "no flip check (force_120hz=%d)", s->force);
        /* which wait of the measure the VRR rule could have taken (common/ng_launch.h ng_display_vrr) */
        char waits[128];
        if (v->wait_rc)
            snprintf(waits, sizeof waits, "a wait refused %#x", (unsigned)v->wait_rc);
        else if (ng_display_waits_vrr(v->wait[0], v->wait[1], v->wait_rc, v->tsc_hz))
            snprintf(waits, sizeof waits, "one a 120 Hz frame, which the VRR rule takes with force_120hz=1 and 120 Hz granted");
        else if (screen_idle(v))
            snprintf(waits, sizeof waits, "both a screen with VRR at its lowest rate, which the VRR rule takes with "
                     "force_120hz=1 and 120 Hz granted");
        else if (ng_display_120hz(v->wait[0], v->tsc_hz) == 1 || ng_display_120hz(v->wait[1], v->tsc_hz) == 1)
            snprintf(waits, sizeof waits, "one a 120 Hz frame, but the two as an output at 60 Hz gives them with a wait "
                     "gone wrong, which the VRR rule does not take");
        else
            snprintf(waits, sizeof waits, "neither a 120 Hz frame");
        added_part(&a, NG_ADDED_DISPLAY, "40 to 120 adds 1 frame, not 2: the display frame the core runs on is %.2f ms, "
                   "10 ms or more, the measure's, of waits %.3f and %.3f ms, %s (%s)", ms_of(v, v->vblank),
                   ms_of(v, v->wait[0]), ms_of(v, v->wait[1]), waits, flips);
    }
    if (v->mode_live == 2 && two && v->added == 1)
        added_part(&a, NG_ADDED_MIX, "40 to 120 adds 1 frame, not 2: the last frame of the game had the mix, none of the "
                   "generator's (%u of %u frames of the game so far; why the generator made none: upscaler_hooked=%d, "
                   "fsr3=state %u, motion_memory=%llu)", v->mix, v->shown, v->upscaler_hooked, v->fsr3_state,
                   (unsigned long long)v->motion_memory);
    /* a measure, not a cause: a flip late for the GPU or the game reads slower (core/show.c rate_look), so a game
     * slower than the mode reads a slower rate too */
    if (v->mode_live && v->rate_other)
        added_part(&a, NG_ADDED_RATE, "the flips read rate %d, NG set %u (a game slower than the mode reads so too; "
                   "flip_rate_live=)", (int)v->rate_found, v->rate_asked);
    if (v->mode_live && ng_mode_lifts(s->launch) && (s->unlock < 0 || s->limit_back > 0 || v->floor_fps == 30))
        added_part(&a, NG_ADDED_LIMIT, "the game's frame limit holds the game at 30 FPS: %s (frame_limit=, pace_grid= "
                   "floor_fps=%u)", s->unlock < 0 ? "its places were not as expected at the launch: not lifted"
                   : s->limit_back > 0 ? "put back after the system's no (limit_back=1)"
                   : "lifted at the launch, but the game's frame step reads its own 1/30 s now", v->floor_fps);
    /* the rule that put 119.88 Hz in the measure's place, where one did (core/tests.c display_take, core/show.c
     * flip_check_take) */
    const char *taken = screen_vrr(s, run) && screen_idle(v) ? "; the display frame taken as 119.88 Hz by the VRR rule: "
                                                               "both waits of the measure a screen with VRR at its "
                                                               "lowest rate, output_decision="
                        : screen_vrr(s, run) ? "; the display frame taken as 119.88 Hz by the VRR rule: one wait of the "
                                               "measure a 120 Hz frame, output_decision="
                        : v->forced        ? "; the display frame taken as 119.88 Hz by force_120hz=2"
                        : v->flip_check == 2 ? "; the display frame taken as 119.88 Hz from the flips"
                                             : "";
    if (a.head < 0)
        added_part(&a, NG_ADDED_AS_SET, "as set: %s, %u added to each frame of the game (%ux%s)",
                   mode_name((int)v->mode_live - 1), v->added, v->added + 1, taken);
    if (a.n < 0 || (size_t)a.n + 1 >= cap)
        return 0;
    out[a.n++] = '\n', out[a.n] = 0;
    if (head)
        *head = a.head;
    return a.n;
}

int ng_screen_added_log(struct ng_added_log *g, int head)
{
    const int held = head == g->next;
    g->next = head;
    if (!held || head == g->head)
        return 0;
    g->head = head;
    return g->lines++ < NG_ADDED_LOGS;
}

int ng_screen_step_back(uint8_t put[4], const uint8_t have[4], const uint8_t lifted[4], int32_t n)
{
    if (n < 1 || n > 240)
        return -1;
    const float step = 1.0f / (float)n; /* the game's own: vcvtsi2ss, then vdivss of 1.0f (games/gta6/game.c) */
    memcpy(put, &step, 4);
    if (!memcmp(have, put, 4))
        return 0;
    return memcmp(have, lifted, 4) ? -1 : 1;
}

int ng_screen_step_lift(const uint8_t have[4], const uint8_t lifted[4], const uint8_t stock[4], int32_t n)
{
    uint8_t own[4];
    if (!memcmp(have, lifted, 4))
        return 0;
    return !memcmp(have, stock, 4) || ng_screen_step_back(own, have, lifted, n) == 0 ? 1 : -1;
}

int ng_screen_off_holds(double frame_ms, double wait0_ms, double wait1_ms, int32_t rate, int32_t n)
{
    if (n < 1 || n > 240 || rate < 0 || rate > 3 || frame_ms < 4.0 || frame_ms > 17.5)
        return 0;
    /* a steady output: each of the measure's two waits one display frame (a screen with VRR idles slower, and the
     * frame forced to 119.88 Hz on an output that waits 60 Hz frames is not what the game's rate runs on) */
    if (wait0_ms < frame_ms - 1.0 || wait0_ms > frame_ms + 1.0 || wait1_ms < frame_ms - 1.0 || wait1_ms > frame_ms + 1.0)
        return 0;
    /* the game's shortest frame under its own rate against its step: 2 frames of 59.94 Hz are 33.37 ms, 1/30 s 33.33 */
    return (double)(rate + 1) * frame_ms >= 1000.0 / (double)n - 0.25;
}

int ng_screen_off_lock(char *out, size_t cap, uint32_t why, int32_t rate, uint32_t fps, double display_ms, int32_t rc)
{
    int n;
    switch (why) {
    case NG_OFF_NOT_OFF:
        n = snprintf(out, cap, "not Off");
        break;
    case NG_OFF_HELD:
        n = snprintf(out, cap, "held at %u FPS: NG's flip rate %d, a frame of the game every %d display frames of %.3f ms",
                     fps, (int)rate, (int)rate + 1, display_ms);
        break;
    case NG_OFF_OWN:
        n = snprintf(out, cap, "the game's own flip rate gives the row's %u FPS on this output: nothing set", fps);
        break;
    case NG_OFF_NO_OUTPUT:
        n = snprintf(out, cap, "none: this output cannot lock the row's game rate (a screen with VRR, an output rate that "
                     "does not divide, or no steady measure): the game's own flip rate");
        break;
    case NG_OFF_UNLOCKED:
        n = snprintf(out, cap, "none: started as Unlocked");
        break;
    case NG_OFF_SWITCH:
        n = snprintf(out, cap, "none: off_lock=0");
        break;
    case NG_OFF_REFUSED:
        n = snprintf(out, cap, "none: the system refused the flip rate for %u FPS (answer %#x): the game's own flip rate",
                     fps, (unsigned)rc);
        break;
    case NG_OFF_CHANGE:
        n = snprintf(out, cap, "none while a Frame Rates change or the 120 Hz question runs: the game's own flip rate");
        break;
    default:
        n = snprintf(out, cap, "?");
    }
    return n > 0 && (size_t)n < cap ? n : 0;
}

int ng_screen_off_kept(char *out, size_t cap, int32_t rate, uint32_t fps)
{
    const int n = rate >= 0 ? snprintf(out, cap, "NG's while Frame Generation is Off: the game is held at %u FPS by NG's "
                                       "flip rate %d (off_lock=), its time follows the time its frames take", fps, (int)rate)
                            : snprintf(out, cap, "NG's while Frame Generation is Off: the game's own flip rate is not a "
                                       "30 FPS lock on this output");
    return n > 0 && (size_t)n < cap ? n : 0;
}

int ng_screen_off_step(int off, int unlock, int limit_back, int off_back)
{
    const int lifted = unlock > 0 && limit_back <= 0; /* NG's step is meant to be in the game */
    if (off) /* Off: the game as it ships; a put back that failed is tried again */
        return lifted && off_back <= 0 ? NG_OFF_STEP_BACK : NG_OFF_STEP_NONE;
    return lifted && off_back > 0 ? NG_OFF_STEP_LIFT : NG_OFF_STEP_NONE;
}

/* --- the console's model --- */

int ng_console_read(const char *path)
{
    char said[16] = "";
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NG_MODEL_UNKNOWN;
    const ssize_t n = read(fd, said, sizeof said - 1);
    close(fd);
    if (n <= 0)
        return NG_MODEL_UNKNOWN;
    return !strncmp(said, "pro", 3) ? NG_MODEL_PRO : !strncmp(said, "base", 4) ? NG_MODEL_BASE : NG_MODEL_UNKNOWN;
}

int ng_console_keep(const char *path, int model)
{
    if ((model != NG_MODEL_PRO && model != NG_MODEL_BASE) || ng_console_read(path) == model)
        return 0;
    char tmp[300];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return -1;
    const char *text = model == NG_MODEL_PRO ? "pro\n" : "base\n";
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    const ssize_t w = write(fd, text, strlen(text));
    close(fd);
    if (w != (ssize_t)strlen(text) || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 1;
}

int ng_console_told_base(const uint8_t check[16])
{
    static const uint8_t no[3] = { 0x31, 0xc0, 0xc3 }; /* xor eax, eax; ret */
    return !memcmp(check, no, sizeof no);
}

int ng_console_decide(struct ng_console_start *c, const char *path, int now, int told)
{
    const int wrote = c->decided ? c->wrote : 0; /* a second launch stop of the same start (the lookups waited) */
    const int late = c->decided ? c->told_late : 0;
    c->decided = 1;
    c->now = now;
    c->kept = ng_console_read(path);
    c->model = now != NG_MODEL_UNKNOWN ? now : c->kept;
    c->told = told != 0;
    c->start = c->told ? NG_MODEL_BASE : c->model;
    c->told_late = late && !c->told;
    c->wrote = ng_console_keep(path, now);
    if (!c->wrote)
        c->wrote = wrote;
    return c->start;
}

int ng_console_seen(struct ng_console_start *c, int told)
{
    if (!c->decided || c->told || c->told_late || told != 1)
        return 0;
    c->told_late = 1;
    return 1;
}

int ng_start_decide(struct ng_start_made *m, struct ng_cfg *made, struct ng_console_start *c, const char *console_path,
                    const char *settings_path, int now, int told, int screen)
{
    m->model = ng_console_decide(c, console_path, now, told); /* state/console.txt when `now` is not plausible */
    m->told = c->told;
    m->skipped = ng_settings_load(settings_path, m->cfg, m->model);
    m->mode = NG_SW(m->cfg, mode), m->by_preset = ng_preset_sets("mode");
    *made = *m->cfg;
    made->mode = ng_mode_launch(m->mode, screen);
    return m->mode;
}

static const char *model_name(int model)
{
    return model == NG_MODEL_PRO ? "PS5 Pro" : model == NG_MODEL_BASE ? "base PS5" : "not known";
}

int ng_console_status(char *out, size_t cap, const struct ng_console_start *c)
{
    int n;
    if (!c->decided)
        n = snprintf(out, cap, "console=%s (no launch stop at this start: the console as known before it)\n", model_name(c->model));
    else if (c->told && c->model != NG_MODEL_BASE)
        n = snprintf(out, cap, "console=%s, the game was told base PS5 by another tool: NG takes the base PS5's side\n",
                     model_name(c->model));
    else
        n = snprintf(out, cap, "console=%s (%s%s)%s\n", model_name(c->model),
                     c->now != NG_MODEL_UNKNOWN ? "read at the game's start"
                     : c->kept != NG_MODEL_UNKNOWN ? "not readable at the game's start: state/console.txt"
                                                  : "not readable at the game's start, no state/console.txt",
                     c->wrote > 0 ? ", kept in state/console.txt" : c->wrote < 0 ? ", state/console.txt could NOT be written" : "",
                     c->model == NG_MODEL_UNKNOWN ? ": the presets take it as a base PS5"
                     : c->told ? "; the game's Pro check answers \"no\" too" : "");
    /* told after the launch stop: the presets, the patches and the mode were made for the side the stop decided */
    if (n > 0 && (size_t)n < cap && c->decided && c->told_late) {
        out[--n] = 0;
        const int more = snprintf(out + n, cap - (size_t)n, "%s\n", c->start == NG_MODEL_PRO
                                  ? "; the game was told base PS5 by another tool only after NG's launch stop: this start "
                                    "keeps the PS5 Pro's side (presets, patches, mode) while the game runs as a base PS5"
                                  : "; the game's Pro check answers \"no\" too (another tool's write after NG's launch stop)");
        n = more > 0 ? n + more : -1;
    }
    return n > 0 && (size_t)n < cap ? n : 0;
}
