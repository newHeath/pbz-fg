/* live.h - see live.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_LIVE_H
#define NG_LOADER_LIVE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../common/ng_apply.h"
#include "../common/ng_game.h"
#include "../common/ng_live.h"
#include "../common/ng_switch.h"

/* the loader's ways into the game (inject.c); the tests give their own */
struct ng_live_io {
    pid_t pid;
    uint64_t base;
    int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n);
    int (*wr)(pid_t pid, uint64_t at, const void *buf, size_t n);
    /* a write by the system's debugger call only, never by the page-table way (loader/access.h): the heat haze's
     * image, an address three pointers away in the game's GPU memory */
    int (*wr_sys)(pid_t pid, uint64_t at, const void *buf, size_t n);
    int (*hold)(void);              /* the game stopped: 0 = held (then resume() follows) */
    void (*resume)(void);
    void (*wait_ms)(unsigned ms);
    void (*note)(const char *line); /* a line for the black box, or NULL */
};

/* The probe's stop, the game held, before the upscaler's blob and its block go in. which: the upscaler in use (the
 * profile's index, -1 = none it knows). block_at: struct ng_live in the spare data; fx_at: struct ng_fx_block there;
 * stub_at: where the size blob goes. Checks the profile's proofs and the size entry; writes struct ng_live (the entry
 * is not changed here), struct ng_fx_block (the L3+R3 effect's places, or none) and, in `a`, the texture LOD bias's
 * places. Returns 1 = the live render can be used in this run */
int ng_live_begin(const struct ng_game *g, const struct ng_live_io *io, int which, uint64_t block_at, uint64_t fx_at,
                  uint64_t stub_at, struct ng_apply *a);

/* Twice a second while the core stays: the settings live_taa, live_render, live_output and lod_bias; the heat haze's
 * input after a reset that went through NG's blob (haze_fix); the core's record of the L3+R3 effect's fix. apply_at:
 * struct ng_apply in the game; a: its last copy */
void ng_live_tick(const struct ng_game *g, const struct ng_live_io *io, const struct ng_cfg *cfg, uint64_t apply_at,
                  const struct ng_apply *a);

/* NG's core is about to be asked to stop: where the core's L3+R3 effect fix has its own memory under the effect's
 * colour image, or taken for it and not in yet (core/fx.c), it is asked to put the game's back and give its own back
 * first (struct ng_fx_block leave), up to 1.5 s */
void ng_live_leave(const struct ng_live_io *io);

/* NG leaves, the game still running: back to the size the game started with, through its reset (a few seconds at
 * most). Returns 1 = nothing of the live render is left that needs the size entry */
int ng_live_end(const struct ng_game *g, const struct ng_live_io *io, uint64_t apply_at);

/* The same leave, inside the stop that takes NG's hooks out (the game held): the size entry back when the game's
 * images are at the size it started with; the game's own LOD bias mode back. Returns what may be cleared: the
 * upscaler's piece of this run (NG_LIVE_FREE_PIECE) and struct ng_live (NG_LIVE_FREE_BLOCK). While the size entry points
 * into this run's piece, neither (they stay for the game's life, passing the size the images were made with); while it
 * points at an earlier run's blob, that blob's struct ng_live stays. Called for every probe that got that far, whatever
 * this run did with the size entry */
#define NG_LIVE_FREE_PIECE 1
#define NG_LIVE_FREE_BLOCK 2
int ng_live_unhook(const struct ng_game *g, const struct ng_live_io *io, uint64_t apply_at);

/* At each game's start, before it draws: ps5-mvfg's start of the Upscaling page. live_keep = 0: the lines live_taa,
 * live_render and live_output of the settings file set to 0 where they are not 0. His PS5 Pro started on the game's
 * TAA (live_taa = 1, live_render = 2) is left out until a console run proves the live render. cfg: the settings as
 * they are now. Returns the lines written, -1 when the file could not be written */
int ng_live_start(const struct ng_cfg *cfg, const char *settings_path);

/* the lines for status.txt; returns the length written (< cap) */
int ng_live_status(char *out, size_t cap);

/* The loader stays from game to game (loader/main.c run_once): each game's status starts with no line of the game
 * before. ng_live_start and ng_live_begin clear only at a start NG launched and at a probe that hooks the upscaler;
 * a game NG leaves alone (too late, no room, another mod, a start gone wrong before) has neither */
void ng_live_reset(void);

#endif
