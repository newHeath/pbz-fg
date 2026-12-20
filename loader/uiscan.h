/* uiscan.h - see uiscan.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_UISCAN_H
#define NG_LOADER_UISCAN_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../common/ng_game.h"
#include "../common/ng_ui.h"

#define NG_UI_REMEMBER_PATH "/data/ps5-fg-ng/state/uimask-ok.txt"

/* reads and writes of the game's memory (loader/inject.c's rd and wr): 0 = done */
typedef int (*ng_ui_rw)(pid_t pid, uint64_t at, void *buf, size_t n);
typedef int (*ng_ui_wr)(pid_t pid, uint64_t at, const void *buf, size_t n);

struct ng_ui_scan_stats {
    uint32_t links, tables, packets, words; /* words: of command buffer read */
};

/* Walk the game's command words from `at` (words long) and the pieces they chain to; find a descriptor of the
 * game's UI layer in the tables their user data names. 1: found, its words in out. */
int ng_ui_scan(const struct ng_game *game, pid_t pid, ng_ui_rw rd, uint64_t at, uint32_t words, uint32_t out[8],
               struct ng_ui_scan_stats *stats);

/* the layer's address from its words, 0 = not a layer of this game */
uint64_t ng_ui_layer_at(const struct ng_game *game, const uint32_t w[8]);

/* How often a poll walks the game's words and writes into its block. A game that is closing, or that draws no UI
 * layer, is left alone: after NG_UI_MISSES_MAX walks in a row that found nothing, the walks come only every
 * NG_UI_LOOK_EVERY polls, and the walk counters are written only when they changed (or, when only the number of
 * walks moved, every NG_UI_REFRESH_EVERY polls). A poll with no note to walk, or a note half written, is not a walk;
 * the count of walks that found nothing starts over when the layer is taken back (its image gone). */
#define NG_UI_LOOK_EVERY    20u /* polls (about 10 s) between walks while the layer is known, and while it is not
                                 * found after NG_UI_MISSES_MAX walks in a row: a layer that shows up late (after a
                                 * loading screen or a menu) is still found within 10 s, and a game without one costs
                                 * one walk in 10 s instead of two a second */
#define NG_UI_MISSES_MAX    20u /* walks in a row that found nothing (about 10 s of polls) before the walks slow down */
#define NG_UI_REFRESH_EVERY 20u /* polls between writes of the walk counters when only the number of walks moved */

/* the walk counters of struct ng_ui (scans, links, tables, in that order there): one write of 12 bytes */
struct ng_ui_counts {
    uint32_t scans, links, tables;
};

/* 1 = this poll (numbered from 1) walks the game's words: the core dropped the layer (again), the layer is not known
 * and fewer than NG_UI_MISSES_MAX walks in a row found nothing (misses), or it is every NG_UI_LOOK_EVERY'th poll */
int ng_ui_walk_due(uint32_t poll, int have, int again, uint32_t misses);
/* 1 = this poll writes the counters: they differ from what was last written, and the last walk's pieces or tables
 * changed, or it is every NG_UI_REFRESH_EVERY'th poll. Counters that equal what was written are never written */
int ng_ui_counts_due(uint32_t poll, const struct ng_ui_counts *now, const struct ng_ui_counts *written);

/* the loader's side of struct ng_ui. begin: once, before the core runs (1 = the game has a UI layer and the block is
 * written); poll: twice a second while the core stays, with a copy of the block in `copy` for the status file.
 * remember: the file of layers confirmed in earlier sessions (NULL: none) */
int ng_ui_begin(const struct ng_game *game, pid_t pid, uint64_t block_at, ng_ui_wr wr);
/* forget everything of the last game's search (the resident loader, before each game) */
void ng_ui_reset(void);
void ng_ui_poll(const struct ng_game *game, pid_t pid, uint64_t block_at, ng_ui_rw rd, ng_ui_wr wr, const char *remember,
                struct ng_ui *copy);

/* Between two polls, every other tick of the loader (40 ms): 1 = poll now, not at the poll's turn (the next ng_ui_poll
 * is then a quick one: not counted as a poll, and a walk of it that finds nothing is not counted before the search
 * slows down). The core dropped the layer (its `want` moved: one read of 4 bytes says so), or the search after a drop
 * has not found it yet. Before, the layer the game shows again after a menu, a loading screen or a rest of the
 * generator was named at the next poll or the ones after it: 0.6 to 2.9 s without the masks each time in the testers'
 * reports of 1.0.0-beta7 (90 of their 172 turns off were such drops). Now the first note the render thread makes past
 * the drop is walked within 40 ms. A quick poll with no note to walk (a menu) reads the block and nothing else; one
 * that walks and finds nothing uses up one of NG_UI_QUICK_WALKS, and with those gone the search goes on at the polls */
#define NG_UI_QUICK_WALKS 50u
int ng_ui_quick(pid_t pid, uint64_t block_at, ng_ui_rw rd);

/* The masks on or off (struct ng_ui on, the core's self-check: off after disagreeing checks with no agreeing one
 * between, on after two agreeing, on at once for a remembered layer, and off while other new words wait for their
 * checks; core/ui.c DISAGREE_OFF) since the last call: one line for blackbox.txt in
 * out, with the self-check's answers since the turn before, the last check and the layer's words in use, so a report
 * shows why the masks went off in a game (the status file keeps only the last check). u: the last poll's copy. Returns
 * its length, 0 = no turn, or a turn past NG_UI_TURN_LINES that is not every NG_UI_TURN_EVERY'th (blackbox.txt stays
 * small: masks that turn on and off all game long give a line now and then). ng_ui_status's turns= counts them all */
#define NG_UI_TURN_LINES 16u
#define NG_UI_TURN_EVERY 64u /* the line of turn NG_UI_TURN_LINES says so (uiscan.c) */
int ng_ui_turn(const struct ng_ui *u, char *out, size_t cap);

/* status lines about it, into out; returns what snprintf returns */
int ng_ui_status(char *out, size_t cap, const struct ng_ui *u);

#endif
