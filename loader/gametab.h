/* gametab.h - FGNG's rows in the game's own Settings menu (pause menu > Settings): put in at the game's start, then
 * kept in step with settings.txt. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Where: a tab "FGNG Settings" of its own, the rows under their section headers (switches.def NG_SECTION); the first
 * rows_base in the game's image, the rest in NG's menu block once the loader has filled it and written the code's word
 * MENU. With the DEBUG switch menu_page = 1 the image's rows at the top of the game's Display tab instead, no tab hook
 * and no menu block (a console trial). The tab piece also adds a second tab "FGNG Graphics" with the game's own
 * Graphics page (menu_graphics: a DEBUG switch with default 1, so always in the release build); the loader turns it on
 * while the game runs, only after it has read the game's row pool and found room, and only after the game's words
 * that take the rows of no use on a PS5 off that page and give some rows their range are in (route NG_GT_PRUNE; the
 * DEBUG switch menu_graphics_all = 1 puts the game's bytes back: every row).
 *
 * Order in the loader:
 *   1. ng_gametab_prepare (main, before the launch): the settings the rows start with
 *   2. ng_gametab_launch (inject, the game stopped, after the game's patches): every piece all or none through the
 *      patch applier: the texts and records (static data), the row blocks and their values, the code at a place found
 *      in the code padding that leaves NG's own pieces their places, the hooks last. If anything is not as expected
 *      nothing is written and status.txt says why. Then the launch block asks the blob for NG's menu block. With
 *      menu_graphics = 1, on its own after that: the patch for a larger row pool, only while the game has not made its
 *      pool yet
 *   3. ng_gametab_poll (often, from the launch on): until the game has built FGNG's page, and right after each build,
 *      the rows get the settings and nothing is read from them; they are written only when FGNG's hook still jumps
 *      to its code on a read before and a read after the rows' reads (a game whose memory is going reads as zeros).
 *      Also the menu block, one step a poll: taken by the blob -> checked, filled, read back -> MENU written once the
 *      Settings menu is closed and the pool holds every row (any refusal leaves MENU 0 and the image's rows working)
 *   4. ng_gametab_tick (main's tick): a row changed in the menu (the same new value on two ticks in a row; a tick
 *      where more than 2 rows changed since the tick before is left) -> the settings and settings.txt; settings.txt
 *      changed from outside -> the row. Also the game's row pool, read for status.txt, and with menu_graphics = 1 the
 *      second tab turned on when the pool has room and the Settings menu is closed (or off again when a build of the
 *      Graphics page took more rows than counted, or the setting says 0).
 *      ng_gametab_rows_tick (main's wait_closed, until the game closes, after a start whose core did not start or
 *      ended): FGNG's rows only, both ways as the tick; no step of the menu block, the second tab or the pause image
 *   5. ng_gametab_status (main): lines for status.txt
 *   6. ng_gametab_image_out (inject, in the held stop at the core's end, or in a stop of its own when the loader
 *      ends without that stop): the pause image's hooks taken out
 *
 * The pause menu's image (pause_image, read at the game's start; no row): with 1 or 2, in the launch stop after the
 * rest and on its own, the code's word IMG_MODE and a jump at the game's texture lookup into the piece img_hook, all or
 * none and only where the lookup's first bytes are as the game ships them. 1, the proof: the piece asks the game for
 * one of the pause menu's icons in place of its VI mark. 2: the piece answers the VI with NG's own texture object, which
 * the tick builds in NG's menu block once the pause menu's dictionary is loaded and its VI texture is as NG read it on
 * the console (a check that fails on two ticks in a row refuses it, and the VI stays), and publishes it once NG's core
 * has flushed it out of the CPU's cache. With 2 a second hook, at the game's quad maker, goes in with the first in the
 * same write (IMG_MODE 3) where the game's code for it is as NG read it: the piece qm_hook scales the quad that shows
 * NG's image at each build, to 200 % in a release build (in the debug build pause_image_scale, 200 by default, 100 =
 * no second hook); where it is not, the mark shows at the VI's own size. status.txt pause_image= says what it did and how often the piece answered, and with the
 * scale pause_image_trace= what the two pieces saw
 */
#ifndef NG_LOADER_GAMETAB_H
#define NG_LOADER_GAMETAB_H

#include <stddef.h>
#include <stdint.h>

#include "../common/ng_game.h"
#include "../common/ng_gametab.h"
#include "patch.h"

struct ng_cfg;

void ng_gametab_prepare(const struct ng_cfg *cfg, const char *settings_path);

/* stub_bytes, apply_bytes: NG's two pieces the probe places in the code padding later (inject.c); the rows' code
 * leaves them their places */
void ng_gametab_launch(const struct ng_game *game, const struct ng_patch_io *io, uint32_t stub_bytes, uint32_t apply_bytes);

/* The launch stop plans NG's pieces in the code padding together (loader/inject.c, loader/patch.c ng_patch_plan_pad):
 * the bytes of the rows' code it plans for (0 = no rows at this start: no table, game_menu = 0, another mod's tab), and
 * then the place it planned (0 = none, why says so). The next ng_gametab_launch takes that place, no search of its own */
uint32_t ng_gametab_code_bytes(const struct ng_game *game, const struct ng_patch_io *io);
void ng_gametab_plan(uint32_t code_at, const char *why);

/* the loader was sent again while the game runs: takes the rows over when an earlier run put them in; a row's text
 * object may hold its own description or its second one (ng_gametab_wait_texts), and the row's state is taken with it */
void ng_gametab_attach(const struct ng_game *game, const struct ng_patch_io *io);

/* another mod's settings tab at NG's places (VI-Patch's "Unlock hidden settings"): a sentence for the user, or NULL */
const char *ng_gametab_other_mod(const struct ng_game *game, const struct ng_patch_io *io);

/* what ng_gametab_poll found. ng_gametab_tick reads the rows only after NG_GT_POLL_BUILT and returns at once
 * after anything else */
enum ng_gametab_poll_result {
    NG_GT_POLL_OFF,      /* no rows in this game */
    NG_GT_POLL_REFUSED,  /* the counter could not be read or dropped, or FGNG's hook did not answer: the game is
                          * closing, nothing written */
    NG_GT_POLL_SETTINGS, /* not built yet, or built again: the rows got the settings (or already showed them) */
    NG_GT_POLL_BUILT,    /* built, and not again since the last look: the rows may hold the player's changes */
};

enum ng_gametab_poll_result ng_gametab_poll(void);

/* The console's model (common/ng_patch.h NG_MODEL_*) for the rows' defaults: the game's Restore Default and Restore
 * All put a row of FGNG Settings back to the preset's value on this model, or NG's default (loader/preset.c
 * ng_preset_defaults). 0 = not known (as a base PS5) */
void ng_gametab_model(int model);

/* returns 1 when a row changed in the menu changed cfg */
int ng_gametab_tick(struct ng_cfg *cfg);
int ng_gametab_rows_tick(struct ng_cfg *cfg);

/* An ON/OFF row of FGNG's tab whose turning On is an act (Write Report writes a report then): 1 = since the last call,
 * a look of the live menu found it Off and a later one On. A menu change reaches the settings only at its second equal
 * read (nothing is written on a value read once), so an Off the player turned On again within about a second never
 * reaches them: this sees it. Looks: each tick's, and ng_gametab_watch's between ticks, which reads the rows asked for
 * here. A row NG wrote (the settings in it) is not the player's turn. 0 for a row not in this game's tab */
int ng_gametab_turned_on(const char *name);

/* Between two ticks while the core stays (every 40 ms, loader/inject.c): the rows asked for by ng_gametab_turned_on,
 * read only, as the tick reads them (the page not built again since, FGNG's hook answering before and after) */
void ng_gametab_watch(void);

/* The rows whose change waits for the next game start (`waits(name)` 1: loader/restart.c) show their second
 * description (struct ng_gametab_row wait_text), the others their own; only rows that have one, once NG's menu block is
 * live. ng_gametab_wait_due: 1 = a row shows the other one and a held write was not refused for it (no game access).
 * ng_gametab_wait_texts: the game must be held (loader/inject.c ng_inject_held): each such row's text object's string
 * pointer moved, only where it holds one of the row's two; returns the rows moved. ng_gametab_wait_refused: the game
 * could not be held (`why`): not tried again until a row asks for the other description */
int ng_gametab_wait_due(int (*waits)(const char *name));
int ng_gametab_wait_texts(int (*waits)(const char *name));
void ng_gametab_wait_refused(int (*waits)(const char *name), const char *why);

/* Forget Graphics Changes (the setting graphics_forget): every gfx_ line of the settings file `settings` left out, the
 * start's mark gfx__ps5preset with them, so the next game start has the game's own values on FGNG Graphics. A game
 * running now keeps the values it has (the game does not keep them over a restart). No game or tab needed. Returns the
 * rows' lines left out (0: none), or -1 when the file could not be read or written (8 KiB or more): then it is as it
 * was. status.txt game_graphics_kept= counts the times */
int ng_gametab_forget(const char *settings);

/* Forget Graphics Changes turned On (its row, or the settings page): the setting goes back to 0 in the settings file
 * (so the row shows Off again: ng_settings_once, with `once`) and cfg's with it, and the FGNG Graphics lines go
 * (ng_gametab_forget). Returns 1 with a blackbox.txt line in bb and a notification in note that say how many (or that
 * the file could not be written: then nothing is forgotten), 0 when there is nothing to do: the setting is 0, or the
 * same unwritable file asked already (once->stuck). loader/main.c writes the two */
struct ng_once; /* loader/preset.h */
int ng_gametab_forget_step(struct ng_cfg *cfg, const char *settings, struct ng_once *once, char *bb, size_t bb_cap,
                           char *note, size_t note_cap);

int ng_gametab_status(char *out, size_t cap);

/* FGNG Graphics' kept rows, for blackbox.txt: the next line the last tick made, into out; returns its length, 0 = no
 * more. A line each time NG's apply of the kept rows is asked for at a game's start (each row: the word the game had
 * and the kept one; "(reset)" marks a row the game applies only inside its device reset), when the game took it, when
 * the device reset for it is asked for, when a change of the player's is kept or forgotten, when a kept row's write
 * into the pending settings failed (how many rows went in before it, and which one failed: the apply is not asked for
 * then), and when the game is seen holding a change of its own for its device reset. status.txt game_graphics_kept= has the counts but no times: with
 * these lines a report shows whether a game ended right after NG's apply at its start, or after the game's own apply
 * in the menu, where NG wrote nothing. Called after each tick until it returns 0 (loader/main.c) */
int ng_gametab_said(char *out, size_t cap);

/* How ng_gametab_tick holds the game for the kept rows' writes that must not meet a write of the game's (its pending
 * settings set to its applied ones, loader/gametab.c gx_c2_level; the rows and the request byte, gx_rows_apply):
 * held(fn, arg, why, cap) holds the game, runs fn(arg) and resumes it, 0 = fn ran, else fn did not run and why says
 * why not (loader/inject.c ng_inject_held). Without one, or when the hold cannot be had, the first write is not made
 * (a black box line says so) and the rows are written with the game running */
void ng_gametab_holder(int (*held)(void (*fn)(void *arg), void *arg, char *why, size_t cap));

/* The game's Settings menu, by its row pool (read only, now): 1 open (rows in use), 0 closed, -1 not known (no table for
 * this game, the pool not made yet or not as NG reads it, the game going). The Settings screen takes its rows from the
 * pool and gives them back when it closes (docs/ARCHITECTURE.md; status.txt game_menu_pool=: 56 in use in the menu, 0
 * after it on the owner's Pro). For the settings card (common/ng_webqr.h menu) */
int ng_gametab_menu_open(void);

/* The game held stopped (the core's end): the pause image's hooks out. IMG_MODE 0 first (from then on both pieces pass
 * everything), then the game's bytes at each site, only where it holds NG's (read up to NG_SLOT_READS times,
 * loader/undo.h). The pieces and NG's object stay for the game's life. Returns 1 out, 0 nothing to do, -1 one left in */
int ng_gametab_image_out(void);
/* 1 = the pause image's hook is in this game and not taken out yet */
int ng_gametab_image_in(void);

/* host tests */
void ng_gametab_reset(void);
int ng_gametab_added(void);
uint32_t ng_gametab_code_at(void);

#endif
