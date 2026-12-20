/* ng_pad.h - NG on the game's controller read, for Anti-Lag (core/antilag.c).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game reads the controller through its import of scePadReadState, once a frame of its simulation, on its
 * worker threads (ps5-mvfg docs/fsr3.md 9.2: Sim(N+1) reads it while the render thread submits frame N). ps5-mvfg
 * points that import's slot at its own function (native/m3b3/menu.inc menu_pad_hook) and runs its pre-input pacer
 * there, before the read (native/m3b3/antilag.inc). NG points the slot at a small blob in the game's code padding
 * (core/padstub.c): it calls the core's function, when the core has given one, then the system's own read. The
 * block below sits in the game's spare data between struct ng_launch and the hitch ring.
 *
 *   L   written by the loader before the hook is set
 *   P   written by the blob, on the game's threads that read the controller
 *   C   written by the core; the stub (core/stub.c) sets fn_before to 0 at the stop
 */
#ifndef NG_PAD_H
#define NG_PAD_H

#include <stdint.h>

#define NG_PAD_MAGIC  0x3144415050474e47ull /* "GNGPPAD1" */
#define NG_PAD_OFFSET 0x9c0u                /* from struct ng_shared */

struct ng_pad {
    uint64_t magic;             /* L */
    uint64_t fn_original;       /* L  the system's scePadReadState: the blob always ends in it */
    volatile uint64_t calls;    /* P */
    volatile uint64_t fn_before; /* C  0, or the core's function the blob calls before the read, with this block and the
                                 *    read's controller handle */
    volatile uint32_t busy;     /* P  threads inside fn_before now (more than one thread may read the controller) */
    uint32_t pad;
};

/* the blob: the loader patches the address of struct ng_pad over this value */
#define NG_PADSTUB_PLACEHOLDER 0x5a5a474e3344505aull

#endif
