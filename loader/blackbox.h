/* blackbox.h - the loader's log that survives a console crash.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Seen on the console: the console died about a minute after a game close, and the loader's own files ended some
 * 30 s before the death. They are written without fsync, so the system's cache lost their last lines with the console
 * (runs/crash1-forensics/NOTES.md). This log is written in another way: each line is a file open (append), one write,
 * fsync and close. A line that the loader wrote is on the disk before the loader does the next thing.
 *
 * Each line is written BEFORE the action it names ("about to ..."), so after a crash the last line names what the
 * loader was doing when the console went down. A line: the milliseconds on a clock that does not go back (since the
 * console started), the wall clock as the console has it (UTC), the text.
 *
 * It stays small: at NG_BB_LIMIT bytes the file becomes blackbox-prev.txt (the one before is dropped) and a new one
 * begins. It is in both builds: a crash with the release build needs the same evidence. The loader writes a few dozen
 * lines per game start, and while a game runs only where something of NG's or of the game's changed that a report
 * needs with its time: the live render's steps and the L3+R3 effect's memory (loader/live.c), the UI masks' turns
 * (loader/uiscan.h), the kept FGNG Graphics rows (loader/gametab.h), the game's count of its GPU memory when it grew
 * (loader/budget.h). Each of them is limited in its own file.
 */
#ifndef NG_LOADER_BLACKBOX_H
#define NG_LOADER_BLACKBOX_H

#include <stddef.h>

#define NG_BB_FILE  "blackbox.txt"
#define NG_BB_PREV  "blackbox-prev.txt"
#define NG_BB_LIMIT (64u * 1024u)

/* the files go into dir (NG's folder); before this, and with an empty dir, ng_bb writes nothing */
void ng_bb_init(const char *dir);
/* one line, with the two clocks before it and a line end after it; at most about 400 characters of text */
void ng_bb(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* the same line without the fsync, for the moments when the loader must not wait for the disk: while a game races to
 * its first register call, and while the loader holds a game stopped (each fsync can take tens of ms while the game
 * loads). The line is in the file, and on the disk with the next ng_bb line (an fsync writes all of the file); a
 * crash before that can lose it. Each stopped window has one ng_bb line before its first write that names the plan,
 * and one after the game was resumed */
void ng_bb_nosync(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* the milliseconds the lines carry (CLOCK_MONOTONIC) */
long long ng_bb_ms(void);

/* host tests: another size limit (0 = NG_BB_LIMIT) */
void ng_bb_limit(size_t bytes);

#endif
