/* loader/text.h - the loader's side of the text on screen (common/ng_text.h): what it tells the core.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NG_LOADER_TEXT_H
#define NG_LOADER_TEXT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "../common/ng_text.h"
#include "sensors.h"

/* the block the loader writes into the game (loader/inject.c): filled by main.c */
extern struct ng_text ng_text_block;

/* a new block: the version and this start's patch counts (after the launch applied them) */
void ng_text_begin(const char *version);

/* the console's readings, once a second */
void ng_text_sensors(const struct ng_sensors *s);

/* a write into the game's memory (loader/inject.c's wr): 0 = done */
typedef int (*ng_text_wr)(pid_t pid, uint64_t at, const void *buf, size_t n);

/* the block has its place in the game's spare data of `shared_bytes` (the profile's) */
static inline int ng_text_fits(uint32_t shared_bytes)
{
    return NG_TEXT_OFFSET + sizeof(struct ng_text) <= shared_bytes;
}

/* the block's place cleared: on every way out once the game was written to, whether or not the block went in (the
 * core may have been there; a later attach takes the spare data only when it is all zero). 0 = cleared or no place */
static inline int ng_text_clear(pid_t pid, uint64_t shared_at, uint32_t shared_bytes, ng_text_wr wr)
{
    static const uint8_t zero[sizeof(struct ng_text)];
    if (!ng_text_fits(shared_bytes))
        return 0;
    return wr(pid, shared_at + NG_TEXT_OFFSET, zero, sizeof zero);
}

/* the status file's lines about the text layer, from the core's counters (a copy of the block); what snprintf returns.
 * At most NG_TEXT_STATUS_MAX bytes with the NUL: the longest reason with every counter at 10 digits makes 507 */
#define NG_TEXT_STATUS_MAX 520
static inline int ng_text_status(char *out, size_t cap, const struct ng_text *t)
{
    static const char *const end[] = {
        "", "intro=0", "the game's world, before the logo was shown",
        "the time limit, the game's own pictures never gave way to black",
        "no measurement of the picture", "the game's own picture", "the game's world", "the time limit",
        "the time limit without the upscaler's hook",
        "the game's 10-bit frames, whose depth NG decides only once frame generation runs",
        "the time limit, with only black and never a picture of the game's"
    };
    _Static_assert(sizeof end / sizeof *end == NG_INTRO_END_COUNT, "a reason of enum ng_intro_end has no wording");
    if (t->magic != NG_TEXT_MAGIC)
        return snprintf(out, cap, "text=no block (the profile has no room for it, or it was not written)\n");
    /* the intro: not over; over without the logo shown; or shown, and whether the game's picture came under it */
    char intro[160];
    const char *why = t->intro_end < NG_INTRO_END_COUNT ? end[t->intro_end] : "?";
    if (t->intro_end == NG_INTRO_NOT_YET)
        snprintf(intro, sizeof intro, "not over yet");
    else if (!t->intro_shown_ms)
        snprintf(intro, sizeof intro, "ended by %s, never shown", why);
    else if (t->intro_black_ms)
        snprintf(intro, sizeof intro, "ended by %s, shown %u ms, black until %u ms after NG could draw", why, t->intro_shown_ms,
                 t->intro_black_ms);
    else
        snprintf(intro, sizeof intro, "ended by %s, shown %u ms, no picture of the game's under it", why,
                 t->intro_shown_ms);
    /* where the logo could first draw: while frame generation waited (the core went in early for it, loader/main.c), or
     * only with frame generation. Not after 10-bit frames while it waited: the core was in early, and drew nothing */
    const char *when = t->intro_end == NG_INTRO_OFF || t->intro_end == NG_INTRO_DEPTH ? ""
                       : t->intro_early ? "; NG could draw before frame generation (the core went in early)"
                                        : "; NG could draw only with frame generation";
    /* the measurements: the last and the first (NG's first look) */
    char lit[64];
    if (t->intro_first)
        snprintf(lit, sizeof lit, "lit %u of 1000 (first look %u of 1000)", (unsigned)t->intro_lit,
                 (unsigned)t->intro_first - 1u);
    else
        snprintf(lit, sizeof lit, "lit %u of 1000", (unsigned)t->intro_lit);
    char trace[NG_INTRO_TRACE * 5 + 1];
    int tn = 0;
    for (uint32_t i = 0; i < NG_INTRO_TRACE; i++)
        tn += t->intro_trace[i] ? snprintf(trace + tn, sizeof trace - (size_t)tn, " %u", ((unsigned)t->intro_trace[i] - 1u) * 4u)
                                : snprintf(trace + tn, sizeof trace - (size_t)tn, " -");
    return snprintf(out, cap,
                    "text=frames %u skipped %u intro %u banner %u hold %u stats %u mark %u menu_hides %u\n"
                    "text_intro=%s, %s%s\n"
                    "text_intro_trace=lit of 1000 each %u s from the first look:%s\n",
                    t->frames, t->skipped, t->intro, t->banner, t->hold, t->stats.seq, (unsigned)t->mark_frames,
                    (unsigned)t->menu_hides, intro, lit, when, NG_INTRO_TRACE_MS / 1000u, trace);
}

#endif
