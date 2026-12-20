/* restart.c - see restart.h. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "restart.h"

enum { WHEN_LIVE, WHEN_START };

static const struct row {
    struct ng_restart_row r;
    size_t offset;
} rows[] = {
#undef NG_MENU
#define NG_SWITCH(name, cls, def, min, max, shader, text)
#define NG_MENU(name, label, text, values, when) { { #name, label, WHEN_##when }, offsetof(struct ng_cfg, name) },
#include "../switches/switches.def"
#undef NG_MENU
#undef NG_SWITCH
};
enum { ROWS = sizeof rows / sizeof rows[0] };
_Static_assert(ROWS <= NG_RESTART_ROWS, "NG_RESTART_ROWS holds every row of FGNG Settings");

const struct ng_restart_row *ng_restart_rows(unsigned *n)
{
    static struct ng_restart_row out[ROWS];
    for (unsigned i = 0; i < ROWS; i++)
        out[i] = rows[i].r;
    *n = ROWS;
    return out;
}

static int32_t value(const struct ng_cfg *cfg, unsigned i)
{
    int32_t v;
    memcpy(&v, (const char *)cfg + rows[i].offset, sizeof v);
    return v;
}

void ng_restart_begin(struct ng_restart *r, const struct ng_cfg *start)
{
    memset(r, 0, sizeof *r);
    r->on = 1;
    r->start = *start;
    for (unsigned i = 0; i < ROWS; i++)
        r->seen[i] = value(start, i);
    r->changed_ms = -1;
}

void ng_restart_started(struct ng_restart *r, const char *name, int32_t v)
{
    for (unsigned i = 0; i < ROWS; i++)
        if (!strcmp(rows[i].r.name, name))
            memcpy((char *)&r->start + rows[i].offset, &v, sizeof v);
}

int ng_restart_look(struct ng_restart *r, const struct ng_cfg *now, int (*live)(const struct ng_cfg *, const char *),
                    int (*pending)(const struct ng_cfg *, const char *), long long ms)
{
    if (!r->on)
        return 0;
    int changed = 0, moved = 0;
    r->pending = 0;
    for (unsigned i = 0; i < ROWS; i++) {
        const int32_t v = value(now, i);
        if (v != r->seen[i])
            r->seen[i] = v, moved = 1;
        const int held = pending && pending(now, rows[i].r.name) == 1;
        const int lv = live ? live(now, rows[i].r.name) : -2;
        int w;
        if (held)
            w = 0;
        else if (lv >= 0)
            w = lv == 1;
        else
            w = (rows[i].r.start || lv == -1) && v != value(&r->start, i);
        r->pending |= held;
        r->live[i] = lv == 1 && !held;
        if (w != r->waits[i]) {
            r->waits[i] = (uint8_t)w, changed = 1;
            if (!w)
                r->told[i] = 0;
        }
    }
    if (moved)
        r->changed_ms = ms;
    return changed;
}

int ng_restart_settled(const struct ng_restart *r, long long ms)
{
    return r->on && (r->changed_ms < 0 || ms - r->changed_ms >= NG_RESTART_SETTLE_MS);
}

int ng_restart_note(struct ng_restart *r, long long ms, char *out, size_t cap)
{
    if (!cap || !r->on || r->pending || (r->changed_ms >= 0 && ms - r->changed_ms < NG_RESTART_QUIET_MS))
        return 0;
    out[0] = 0;
    unsigned named = 0;
    size_t n = 0;
    for (unsigned i = 0; i < ROWS; i++) {
        if (!r->waits[i] || r->told[i])
            continue;
        r->told[i] = 1;
        const int k = n < cap ? snprintf(out + n, cap - n, "%s%s", named ? ", " : "", rows[i].r.label) : 0;
        if (k > 0)
            n = n + (size_t)k < cap ? n + (size_t)k : cap - 1;
        named++;
    }
    if (!named)
        return 0;
    const int k = n < cap ? snprintf(out + n, cap - n, ": your change%s take%s effect at the next game start.",
                                     named == 1 ? "" : "s", named == 1 ? "s" : "") : 0;
    if (k < 0 || n + (size_t)k >= cap) /* too long: the count, and status.txt restart_wait= names them */
        snprintf(out, cap, "%u settings changed: they take effect at the next game start.", named);
    r->notes++;
    return 1;
}

int ng_restart_waits(const struct ng_restart *r, const char *name)
{
    for (unsigned i = 0; r->on && i < ROWS; i++)
        if (!strcmp(rows[i].r.name, name))
            return r->waits[i];
    return 0;
}

int ng_restart_status(const struct ng_restart *r, char *out, size_t cap)
{
    if (!cap)
        return 0;
    size_t n = 0;
#define PUT(...) \
    do { \
        const int k_ = n < cap ? snprintf(out + n, cap - n, __VA_ARGS__) : 0; \
        n = k_ > 0 && n + (size_t)k_ < cap ? n + (size_t)k_ : n; \
    } while (0)
    out[0] = 0;
    if (!r->on) {
        PUT("restart_wait=not known: no game start yet\n");
        return (int)n;
    }
    PUT("restart_wait=");
    unsigned any = 0;
    for (unsigned i = 0; i < ROWS; i++)
        if (r->waits[i]) {
            PUT("%s%s (%s=%d, this start %d%s)", any ? ", " : "", rows[i].r.label, rows[i].r.name, (int)r->seen[i],
                (int)value(&r->start, i), r->live[i] ? "; its live write was refused: patch_live=" : "");
            any++;
        }
    PUT("%s; %u notification%s\n", any ? "" : "none: every row takes effect in this start", r->notes,
        r->notes == 1 ? "" : "s");
#undef PUT
    return (int)n;
}
