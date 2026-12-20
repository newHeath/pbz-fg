/* reset.h - see reset.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_RESET_H
#define NG_LOADER_RESET_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../common/ng_game.h"

/* The game's device reset asked for, as its own setter does: 1 into reset_pending, only while the renderer is up and
 * no reset is asked for or running (each byte read just before). Returns 1 = asked, 2 = not asked: one is asked for or
 * running already, 0 = not asked: the renderer is not up, -1 = a read or the write failed */
int ng_reset_request(pid_t pid, uint64_t base, const struct ng_live_places *v,
                     int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n),
                     int (*wr)(pid_t pid, uint64_t at, const void *buf, size_t n));

#endif
