/* reset.c - the one writer of the game's device reset request (common/ng_game.h ng_live_places reset_pending).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Two parts of the loader ask the game for its device reset: the live render (loader/live.c, the upscaler's images
 * made again) and FGNG Graphics' kept rows (loader/gametab.c, a row the game applies only inside its reset). Both go
 * through here, so the byte has one owner and one rule: the game's own setter stores 1 only while the renderer is up
 * (0x3F712D5..0x3F712E4, games/gta6/game.c), and the reset clears it when it has run (0x852FDB0).
 */
#include "reset.h"

int ng_reset_request(pid_t pid, uint64_t base, const struct ng_live_places *v,
                     int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n),
                     int (*wr)(pid_t pid, uint64_t at, const void *buf, size_t n))
{
    uint8_t up = 0, pending = 1, in_reset = 1;
    if (!v->reset_pending || rd(pid, base + v->renderer_up, &up, 1) != 0 ||
        rd(pid, base + v->reset_pending, &pending, 1) != 0 || rd(pid, base + v->in_reset, &in_reset, 1) != 0)
        return -1;
    if (pending || in_reset)
        return 2;
    if (up != 1)
        return 0;
    const uint8_t one = 1;
    return wr(pid, base + v->reset_pending, &one, 1) == 0 ? 1 : -1;
}
