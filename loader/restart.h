/* restart.h - the rows of FGNG Settings whose change waits for the next game start: which wait, one notification for
 * each burst of changes, and status.txt's line. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A row waits when its setting is not what the game runs with:
 *   - a row that takes effect at the next game start (switches/switches.def NG_MENU ... START; its title carries the mark
 *     and its description says so): its value differs from the one this start ran with. The mode Frame Rates runs is
 *     given apart (ng_restart_started), as a change the core applied while the game runs (mode_now=1) moves it;
 *   - a row whose game patches go in and out while the game runs (loader/patch.c ng_patch_live): its live write was
 *     refused (another tool's bytes, the game could not be held, VI-Patch's ultrawide in for the field of view), or this
 *     start has no live writes: then as a row of the first kind;
 *   - no other row (it takes effect at once).
 * A row whose state is not settled yet (`pending`: a live write due, the 120 Hz question about a Frame Rates change not
 * answered) does not wait yet. The notification names the rows that began to wait since the last one, once the settings
 * stayed the same for NG_RESTART_QUIET_MS and nothing is pending: a player who steps a row through several values gets
 * one. A row back at the value the game runs with leaves the list, and is named again when it waits again.
 * Called from loader/main.c's tick (the menu rows' tick has read the rows before). Host test: tests/host/extras_test.c.
 */
#ifndef NG_LOADER_RESTART_H
#define NG_LOADER_RESTART_H

#include <stddef.h>
#include <stdint.h>

#include "../common/ng_switch.h"

#define NG_RESTART_ROWS     64
#define NG_RESTART_SETTLE_MS 1000 /* the settings the same this long: a held write may go (ng_restart_settled) */
#define NG_RESTART_QUIET_MS  1500 /* and this long, nothing pending: the notification goes */

struct ng_restart {
    int on;                          /* ng_restart_begin was called at this start */
    struct ng_cfg start;             /* the settings this start runs with */
    int32_t seen[NG_RESTART_ROWS];   /* each row's value at the last look */
    uint8_t waits[NG_RESTART_ROWS];  /* the row waits now */
    uint8_t told[NG_RESTART_ROWS];   /* a notification named it since it began to wait */
    uint8_t live[NG_RESTART_ROWS];   /* it waits because its live write was refused */
    int pending;                     /* a row was pending at the last look */
    long long changed_ms;            /* the last look that found a row's value changed (-1: none yet) */
    unsigned notes;                  /* notifications made */
};

/* the rows of FGNG Settings in switches.def's order: the setting, the row's title without the mark, 1 = it takes effect
 * at the next start. `n` gets how many */
struct ng_restart_row {
    const char *name, *label;
    int start;
};
const struct ng_restart_row *ng_restart_rows(unsigned *n);

/* At a start, with the settings it runs with */
void ng_restart_begin(struct ng_restart *r, const struct ng_cfg *start);

/* What the game runs with for one setting changed while it runs (the Frame Rates mode the core applied) */
void ng_restart_started(struct ng_restart *r, const char *name, int32_t value);

/* Each tick. live(cfg, name): -2 = no live game patches for this row, -1 = none at this start (as a row that takes
 * effect at the next start), 0 = in the game or a live write due, 1 = refused; pending(cfg, name): 1 = not settled.
 * Returns 1 when a row's wait changed */
int ng_restart_look(struct ng_restart *r, const struct ng_cfg *now, int (*live)(const struct ng_cfg *, const char *),
                    int (*pending)(const struct ng_cfg *, const char *), long long ms);

/* 1 = the settings stayed the same NG_RESTART_SETTLE_MS since the last change (a held write may go) */
int ng_restart_settled(const struct ng_restart *r, long long ms);

/* The notification, when one is due: the rows that began to wait in this burst. 1 = `out` holds it (those rows count as
 * told), 0 = none */
int ng_restart_note(struct ng_restart *r, long long ms, char *out, size_t cap);

/* 1 = the row of setting `name` waits now */
int ng_restart_waits(const struct ng_restart *r, const char *name);

/* status.txt restart_wait=: the rows that wait, each with its value at the last look and this start's; returns the
 * length */
int ng_restart_status(const struct ng_restart *r, char *out, size_t cap);

#endif
