/* hitch.h - see hitch.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_HITCH_H
#define NG_LOADER_HITCH_H

#include <stddef.h>
#include <stdint.h>

#include "../common/ng_hitch.h"

#define NG_HITCH_PATH      "/data/ps5-fg-ng/hitches.txt"
#define NG_HITCH_PREV_PATH "/data/ps5-fg-ng/hitches-prev.txt"
#define NG_HITCH_FILE_MAX  (256u << 10) /* past this the hitches are only counted */
#define NG_HITCH_EV_FILE_MAX (64u << 10) /* the upscaler lines' own share of the file, on top: past it they are only counted */
#define NG_HITCH_MINUTE    4096u        /* frames kept for the 1 % low: a minute at 60 frames of the game a second */

/* A new game: the last game's file becomes prev_path, a new one is started at path */
void ng_hitch_begin(const char *path, const char *prev_path);

/* The block as last read from the game (twice a second): new entries in order, one line in `path` per hitch. A count
 * lower than before is a core started again: a new file, as with ng_hitch_begin */
void ng_hitch_take(const struct ng_hitch *h, const char *path, const char *prev_path);

/* This game's frames taken so far, the time they took (us), the hitches the core counted, and the slowest frame since
 * the call before (then 0 again): the report's timeline (loader/timeline.c) */
void ng_hitch_totals(uint64_t *frames, uint64_t *us, uint32_t *late, uint32_t *worst_us);

/* the upscaler's events (core/scene.c) written to hitches.txt as lines so far in this game, those the core wrote
 * again before they were read, and those not written because the upscaler lines' share of the file was full */
void ng_hitch_events(uint32_t *lines, uint64_t *missed, uint64_t *over);

/* the summary line for status.txt (hitches=), and after it the line of FSR3's count the core keeps in the same block
 * (fsr3_flow_only=, common/ng_hitch.h); returns the length written (< cap) */
int ng_hitch_status(char *out, size_t cap);

#endif
