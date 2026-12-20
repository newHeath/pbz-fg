/* budget.h - the game's own count of its GPU memory against its budget, read for a report.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * NG lowers the game's budget of GPU memory at launch by what it takes for itself (struct ng_game budget_at). Games on
 * a base PS5 ended by themselves minutes into a session (tester rows 81 and B5-27), and nothing NG wrote said whether
 * the game was at that budget then: with the live output at the display's size its post chain is 3840 x 2160. The game
 * keeps the count itself: the bytes its budget check adds a request to, the most that count was, and a byte the check
 * sets when a request does not fit (struct ng_game budget_use, proved with the check's code). The loader reads them
 * twice a second, with the read every other tick read uses, and writes nothing:
 *   - status.txt gpu_budget= has the numbers of the last look;
 *   - blackbox.txt gets a line when the most so far grew by NG_BUDGET_STEP since the last line, and when the check's
 *     mark was seen, so the lines before a game's end say how near the budget it was, and when. At most one line every
 *     NG_BUDGET_SAY_TICKS looks (a line due sooner waits for it, with the numbers of its look), and only the first
 *     NG_BUDGET_LINES lines of a game, then every NG_BUDGET_EVERY-th: a count that is not only a high-water mark (one
 *     the game begins anew and fills again) or a mark that comes and goes cannot fill the file, nor write it (with its
 *     fsync) at each look. The next line and status.txt say how many were left out.
 * The game's own code reads the mark and clears it (how often is not known: a look twice a second can miss a refused
 * request), and the most so far counts only requests that fit: a count that ends near the budget is the sign, the mark
 * is the proof when a look catches it. The places were read in a dump, not on a console yet: the lines give the
 * numbers as they are read.
 */
#ifndef NG_LOADER_BUDGET_H
#define NG_LOADER_BUDGET_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../common/ng_game.h"

#define NG_BUDGET_STEP      (256ull << 20) /* the most so far grew by this much: a line (about 20 for a full budget) */
#define NG_BUDGET_SAY_TICKS 20u           /* 10 s: the least time between two lines */
#define NG_BUDGET_LINES     32u           /* lines in one game; from then on one for every NG_BUDGET_EVERY-th due */
#define NG_BUDGET_EVERY     64u

/* a read of the game's memory: 0 = read */
typedef int (*ng_budget_rd)(pid_t pid, uint64_t at, void *buf, size_t n);

/* a new game (loader/main.c run_once, at each game's start): nothing of the last one is kept, its proofs are read
 * again */
void ng_budget_reset(void);

/* One look, at each of the loader's ticks while the core stays in the game `pid`, loaded at `base`, since the game's
 * start (ng_budget_reset). The profile's proofs are read first, once; while one
 * cannot be read the places are not read (asked again at the next look), and when one holds other bytes they are never
 * read in this game. A look whose reads fail changes nothing and says nothing. Returns the length of a line for
 * blackbox.txt in out, 0 = none */
int ng_budget_tick(const struct ng_game *g, pid_t pid, uint64_t base, ng_budget_rd rd, char *out, size_t cap);

/* the line for status.txt (none for a game whose places NG does not know, or before the first look); returns its
 * length */
int ng_budget_status(char *out, size_t cap);

#endif
