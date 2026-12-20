/* hitch.c - the hitch recorder, the loader's part: hitches.txt and the summary line of status.txt.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The core puts each real frame's time and what NG was doing into a ring in the game (common/ng_hitch.h, core/hitch.c).
 * Twice a second the loader takes the new entries:
 *   - a hitch (the core's mark: 1.5 times the frame time the mode aims at, or more) is one line of hitches.txt: when
 *     (s from the first frame NG showed), the frame's time, and what NG was doing then;
 *   - every frame goes into the last minute's list (the 1 % low) and into its second (the lowest FPS).
 * hitches.txt starts again with each game; the one before is kept as hitches-prev.txt. It stops growing at
 * NG_HITCH_FILE_MAX: later hitches are counted only. The upscaler's lines (core/scene.c) have their own share on top of
 * that, NG_HITCH_EV_FILE_MAX, so that neither stops the other. Like ps5-mvfg's recorder (m3b3/hitch.inc, by Sword), it changes
 * nothing in the timing.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hitch.h"

static struct {
    int open;                   /* a file was started for this game */
    uint32_t seen;              /* the core's count taken so far */
    uint64_t frames, missed;    /* entries taken; entries written again before they were read */
    uint32_t late, worst_us, aim_us, lines, bytes, full;
    uint32_t flow_only;         /* the core's count of FSR3's frames from the optical flow alone (common/ng_hitch.h) */
    uint32_t sec, sec_n;        /* the second being counted */
    uint64_t sec_us;
    double lowest_fps;          /* 0 = no whole second yet */
    uint32_t newest_ms;
    uint32_t at[NG_HITCH_MINUTE], us[NG_HITCH_MINUTE];
    uint32_t n;                 /* frames in the minute list, all time (the list keeps the last NG_HITCH_MINUTE) */
    uint64_t sum_us;            /* the time of all frames taken (the report's timeline, loader/timeline.c) */
    uint32_t span_worst_us;     /* the slowest frame since ng_hitch_totals was last asked */
    uint32_t ev_seen, ev_lines; /* the upscaler's events (core/scene.c): the core's count taken, lines written */
    uint64_t ev_missed;         /* ... written again before they were read */
    uint32_t ev_bytes, ev_full; /* ... their bytes in the file (their own share), the share is full */
    uint64_t ev_over;           /* ... taken but not written: their share was full */
} H;

/* returns the bytes written (0: none) */
static uint32_t put(const char *path, const char *line, size_t len)
{
    const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0)
        return 0;
    const uint32_t done = write(fd, line, len) == (ssize_t)len ? (uint32_t)len : 0;
    close(fd);
    return done;
}

void ng_hitch_begin(const char *path, const char *prev_path)
{
    memset(&H, 0, sizeof H);
    H.sec = UINT32_MAX;
    rename(path, prev_path); /* no file yet: nothing to keep */
    static const char head[] =
        "# hitches of this game: frames of the game that took 1.5 times the frame time the mode aims at, or more\n"
        "# s from the first frame NG showed | the frame's time | the time aimed at | what NG was doing: MOTION or FSR3\n"
        "# made the added frames (mix = none could: the two game frames mixed); gpu N = NG frames still on the GPU at the\n"
        "# flip; queue = the game was held, flips piled up for the display; scene = a camera cut or a frame without\n"
        "# new motion (menu, pause); memory = NG's memory or the game's display buffers taken anew\n";
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        if (write(fd, head, sizeof head - 1) == (ssize_t)(sizeof head - 1))
            H.bytes = sizeof head - 1;
        close(fd);
    }
    H.open = 1;
}

/* one frame, in order */
static void frame(uint32_t at_ms, uint32_t word, const char *path)
{
    const uint32_t us = word & NG_HITCH_US_MASK;
    H.frames++;
    H.at[H.n % NG_HITCH_MINUTE] = at_ms, H.us[H.n % NG_HITCH_MINUTE] = us, H.n++;
    H.newest_ms = at_ms;
    H.sum_us += us;
    if (us > H.span_worst_us)
        H.span_worst_us = us;
    /* the lowest FPS: frames in one second of the clock over the time they took. A pause has no entry, so it is not
     * counted as a slow second; a second with less than half a second of frames is too little to tell */
    if (at_ms / 1000 != H.sec) {
        if (H.sec != UINT32_MAX && H.sec_us >= 500000) {
            const double fps = (double)H.sec_n * 1e6 / (double)H.sec_us;
            if (H.lowest_fps == 0 || fps < H.lowest_fps)
                H.lowest_fps = fps;
        }
        H.sec = at_ms / 1000, H.sec_n = 0, H.sec_us = 0;
    }
    H.sec_n++, H.sec_us += us;
    if (!(word & NG_HITCH_LATE))
        return;
    static const char *const gen[4] = { "mix", "MOTION", "FSR3", "?" }; /* 3: not written (common/ng_hitch.h) */
    char line[160];
    const uint32_t lag = word >> NG_HITCH_LAG_SHIFT & 3u;
    int n = snprintf(line, sizeof line, "%10.3f s | %7.1f ms | aim %5.1f ms | %s", at_ms / 1000.0, us / 1000.0,
                     H.aim_us / 1000.0, gen[word >> NG_HITCH_GEN_SHIFT & 3u]);
    if (lag)
        n += snprintf(line + n, sizeof line - (size_t)n, " | gpu %u", lag);
    if (word & NG_HITCH_QUEUE)
        n += snprintf(line + n, sizeof line - (size_t)n, " | queue");
    if (word & NG_HITCH_SCENE)
        n += snprintf(line + n, sizeof line - (size_t)n, " | scene");
    if (word & NG_HITCH_MEMORY)
        n += snprintf(line + n, sizeof line - (size_t)n, " | memory");
    n += snprintf(line + n, sizeof line - (size_t)n, "\n");
    if (H.full)
        return;
    if (H.bytes + (uint32_t)n + 96 > NG_HITCH_FILE_MAX) {
        static const char full[] = "# the file is full: later hitches are only counted (status.txt)\n";
        H.bytes += put(path, full, sizeof full - 1);
        H.full = 1;
        return;
    }
    H.bytes += put(path, line, (size_t)n);
    H.lines++;
}

static double fov_value(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* one upscaler event (core/scene.c): a frame of the game whose flip found more than one call of the game's upscaler,
 * a camera cut, or a jump of its field of view of 1/8 or more. One line, with the time as the hitches have it, within
 * the share of the file the upscaler lines have (the hitch lines' cap does not stop them, nor they the hitch lines) */
static void event(uint32_t at_ms, uint32_t fov, uint32_t word, const char *path)
{
    if (H.ev_full) {
        H.ev_over++;
        return;
    }
    char line[640];
    int n = 0;
    if (!H.ev_lines) /* the first of this file: what such a line says */
        n = snprintf(line, sizeof line,
                     "# upscaler = a frame of the game whose flip found more than one call of the game's upscaler, its cut\n"
                     "# byte or another camera cut, or its field of view moved by 1/8 or more: calls, of them with the cut\n"
                     "# byte, the field of view before -> after; own test = on the game's TAA object; cut = taken as a camera cut\n");
    const uint32_t was = word & ~NG_HITCH_EV_FLAGS, calls = word & NG_HITCH_EV_CALLS;
    n += snprintf(line + n, sizeof line - (size_t)n, "%10.3f s | upscaler | calls %u%s | cut byte %u%s | field of view ",
                  at_ms / 1000.0, calls, calls == 3 ? " or more" : "", word >> NG_HITCH_EV_CUTS_SHIFT & 3u,
                  word & NG_HITCH_EV_LAST_CUT ? " (the last call's set)" : "");
    if (was)
        n += snprintf(line + n, sizeof line - (size_t)n, "%.5g -> %.5g", fov_value(was), fov_value(fov));
    else
        n += snprintf(line + n, sizeof line - (size_t)n, "%.5g (none before)", fov_value(fov));
    const double a = fov_value(was), b = fov_value(fov), ma = a < 0 ? -a : a, mb = b < 0 ? -b : b, m = ma > mb ? ma : mb;
    if (was && m > 0 && a - a == 0 && b - b == 0) /* both finite numbers */
        n += snprintf(line + n, sizeof line - (size_t)n, " (%+.1f %%)", (b - a) / m * 100.0);
    n += snprintf(line + n, sizeof line - (size_t)n, "%s%s%s\n", word & NG_HITCH_EV_OWN_TEST ? " | own test" : "",
                  word & NG_HITCH_EV_TRIAL ? " | trial cut" : "", word & NG_HITCH_EV_CUT ? " | cut" : "");
    if (n <= 0 || (size_t)n >= sizeof line)
        return;
    if (H.ev_bytes + (uint32_t)n + 128 > NG_HITCH_EV_FILE_MAX) {
        static const char full[] = "# the upscaler lines' share of the file is full: later ones are only counted (status.txt "
                                   "upscaler_watch=)\n";
        H.ev_bytes += put(path, full, sizeof full - 1);
        H.ev_full = 1;
        H.ev_over++;
        return;
    }
    H.ev_bytes += put(path, line, (size_t)n);
    H.ev_lines++;
}

void ng_hitch_take(const struct ng_hitch *h, const char *path, const char *prev_path)
{
    const uint32_t count = h->count;
    if (!H.open || count < H.seen)
        ng_hitch_begin(path, prev_path);
    H.aim_us = h->aim_us;
    /* the two oldest places may be written again while the loader reads: not used */
    const uint32_t room = NG_HITCH_RING - 2;
    if (count - H.seen > room) {
        H.missed += count - H.seen - room;
        H.seen = count - room;
    }
    uint32_t last_ms = H.newest_ms;
    for (; H.seen != count; H.seen++) {
        const volatile struct ng_hitch_entry *e = &h->e[H.seen % NG_HITCH_RING];
        const uint32_t at = e->at_ms, word = e->word;
        if (H.frames && at < last_ms) { /* not in order: written again meanwhile */
            H.missed++;
            continue;
        }
        frame(at, word, path);
        last_ms = at;
    }
    H.late = h->late, H.worst_us = h->worst_us;
    H.flow_only = h->flow_only;
    /* the upscaler's events, after this read's frames; the same rule for the two oldest places */
    const uint32_t events = h->events;
    if (events < H.ev_seen) /* a core started again */
        H.ev_seen = 0;
    if (events - H.ev_seen > NG_HITCH_EVENTS - 2) {
        H.ev_missed += events - H.ev_seen - (NG_HITCH_EVENTS - 2);
        H.ev_seen = events - (NG_HITCH_EVENTS - 2);
    }
    for (; H.ev_seen != events; H.ev_seen++) {
        const volatile struct ng_hitch_event *e = &h->ev[H.ev_seen % NG_HITCH_EVENTS];
        event(e->at_ms, e->fov, e->word, path);
    }
}

void ng_hitch_events(uint32_t *lines, uint64_t *missed, uint64_t *over)
{
    *lines = H.ev_lines, *missed = H.ev_missed, *over = H.ev_over;
}

void ng_hitch_totals(uint64_t *frames, uint64_t *us, uint32_t *late, uint32_t *worst_us)
{
    *frames = H.frames, *us = H.sum_us, *late = H.late, *worst_us = H.span_worst_us;
    H.span_worst_us = 0;
}

static int slower_first(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}

int ng_hitch_status(char *out, size_t cap)
{
    if (!H.frames) {
        const int n = snprintf(out, cap, "hitches=no frame measured yet\n");
        return n > 0 && (size_t)n < cap ? n : 0;
    }
    /* the 1 % low: the slowest 1 % of the last minute's frames, as frames a second */
    static uint32_t minute[NG_HITCH_MINUTE];
    uint32_t k = 0;
    const uint32_t kept = H.n < NG_HITCH_MINUTE ? H.n : NG_HITCH_MINUTE;
    for (uint32_t i = 0; i < kept; i++) {
        const uint32_t j = (H.n - 1 - i) % NG_HITCH_MINUTE;
        if (H.at[j] + 60000u < H.newest_ms)
            break;
        minute[k++] = H.us[j];
    }
    qsort(minute, k, sizeof minute[0], slower_first);
    const uint32_t slow = k / 100 ? k / 100 : 1;
    double sum = 0;
    for (uint32_t i = 0; i < slow && i < k; i++)
        sum += minute[i];
    const double low = sum > 0 ? slow * 1e6 / sum : 0;
    const int n = snprintf(out, cap,
                           "hitches=%u (frames of the game that took %.1f ms or more: 1.5 x the %.1f ms aimed at), worst %.1f ms, "
                           "1%% low of the last minute %.1f FPS, lowest FPS %.1f (one second), frames %llu, not read in time "
                           "%llu, lines in hitches.txt %u%s\n",
                           H.late, H.aim_us * 1.5 / 1000.0, H.aim_us / 1000.0, H.worst_us / 1000.0, low, H.lowest_fps,
                           (unsigned long long)H.frames, (unsigned long long)H.missed, H.lines, H.full ? " (full)" : "");
    if (n <= 0 || (size_t)n >= cap)
        return 0;
    /* a line of its own: FSR3's count the core keeps in the same block (common/ng_hitch.h flow_only) */
    const int m = snprintf(out + n, cap - (size_t)n,
                           "fsr3_flow_only=%u (game frames whose added frames FSR3 made from the optical flow alone: the "
                           "game's motion vectors of the frame were overwritten, 64 or more bad cells of 57600; read one "
                           "frame later, so a frame the GPU had not done by then is not counted)\n",
                           H.flow_only);
    if (m > 0 && (size_t)m < cap - (size_t)n)
        return n + m;
    out[n] = 0; /* no room for it: the hitches= line alone */
    return n;
}
