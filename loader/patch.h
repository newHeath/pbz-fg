/* patch.h - the game's own patches and the players' XML patches, applied at the game's start.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Order in the loader:
 *   1. ng_patch_prepare (main, before the launch): the settings (with settings.txt's xml_<id> and patch_<id> lines),
 *      the XML files read; ng_patch_decide (main, in the launch stop): the settings and the model as decided there
 *   2. ng_patch_mark_pad (inject, before a stub is placed): every place a patch writes in the code padding is
 *      marked taken in the loader's copy, so NG's stubs keep clear of it
 *   3. ng_patch_launch (inject, the game stopped, after NG's own writes): the optional patches a patch_<id>=1 line asks
 *      for, then the game's rules pick the patches; each one all or none, then the XML entries all or none each
 *   4. ng_patch_live (main's tick, the game held by inject's ng_inject_held): the patches of the game's live table go in
 *      and out as the settings change while the game runs, all or none each; a refusal waits for the next start
 *   5. ng_patch_status (main): one line per patch for status.txt; the details go to the log file
 */
#ifndef NG_LOADER_PATCH_H
#define NG_LOADER_PATCH_H

#include <stddef.h>
#include <stdint.h>
#include <strings.h>
#include <sys/types.h>

#include "../common/ng_game.h"
#include "../common/ng_patch.h"

struct ng_cfg;

#define NG_PATCH_XML_DIR  "/data/ps5-fg-ng/patches"
#define NG_PATCH_PSP_FILE "/data/user/patches/xml_prospero/PPSA38500.xml" /* the PS Patch System's own file */
#define NG_PATCH_LOG      "/data/ps5-fg-ng/patches.txt"

/* ps5-mvfg's limits for players' files */
#define NG_PATCH_FILES      16
#define NG_PATCH_FILE_BYTES (1u << 20)
#define NG_PATCH_ENTRIES    64
#define NG_PATCH_RANGES     512      /* lines of players' entries written at one start */
#define NG_PATCH_UNDO_BYTES (64u * 1024u)
#define NG_PATCH_UNDO_LINES 256u
#define NG_PATCH_CHOICES    128      /* xml_<id> lines of settings.txt read, and as many patch_<id> lines */

/* reading and writing the game: the loader's own functions (inject.c); each write is read back */
struct ng_patch_io {
    pid_t pid;
    uint64_t base;
    int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n);
    int (*wr)(pid_t pid, uint64_t at, const void *buf, size_t n);
};

/* psp_file: the PS Patch System's file for the game (its entries are applied only with xml_patches = 2, or one by one
 * with its line in settings.txt). settings_path: settings.txt, whose lines xml_<id>=0 or 1 turn one entry off or on
 * whatever xml_patches 1 or 2 says (ps5-mvfg's xml-<id> switches; xml_patches 0 is none at all). NULL = none */
void ng_patch_prepare(const struct ng_cfg *cfg, const char *xml_dir, const char *psp_file, const char *log_path,
                      const char *settings_path);

/* The older lines patch_<id>=1 for an optional patch that a setting decides now (common/ng_patch.h struct
 * ng_patch_switch): while `text` (settings.txt) has no line for that setting and it is 0, it takes the value of its
 * first patch whose line is 1, so the game's menu row shows what the line turns on. After the settings were read */
void ng_patch_alias(struct ng_cfg *cfg, const char *text, unsigned len);
void ng_patch_alias_file(struct ng_cfg *cfg, const char *path);

/* At the launch stop, after ng_patch_prepare: the settings as read with the console known (the preset applied, the
 * mode this start is made for) and the model the rules see (NG_MODEL_*: the base PS5's when told_base, the game's "is
 * a PS5 Pro" check answering "no" already). Without it the rules see the model by the direct memory and the settings
 * ng_patch_prepare was given */
void ng_patch_decide(const struct ng_cfg *cfg, int model, int told_base);

/* pad: the loader's copy of game->pad_lo .. pad_hi. Marks (non-zero) the places patches write, as many kinds as
 * still leave `bytes` for a stub: built-in patches always, then this start's XML entries, then every entry of the
 * PS Patch System's file (it writes the ones switched on in its own settings after NG's launch hook) */
void ng_patch_mark_pad(const struct ng_game *game, uint8_t *pad, uint32_t bytes);

/* At the launch stop: NG's pieces (loader/place.h struct ng_place_piece, `n` of them) planned together in the padding
 * `raw` (game->pad_lo .. pad_hi as read). Each mark level of ng_patch_mark_pad (the PS Patch System's entries, this
 * start's XML entries, the built-in patches, then none) is tried with every piece; at each level first with every
 * known piece of other mods kept clear, then only with those that are there. Returns the level used (3 = every mark
 * ... 0 = none), -1 when the pieces do not fit together (every `at` 0; ng_patch_pad_room says what is in the way). Its
 * padding= line (the used runs, named; the free stretches; NG's places) goes to status.txt and patches.txt */
struct ng_place_piece;
int ng_patch_plan_pad(const struct ng_game *game, const uint8_t *raw, struct ng_place_piece *p, unsigned n);
const char *ng_patch_pad_room(void);

/* The launch's plan: ng_patch_plan_pad with NG_PLACE_PIECES pieces (0 the launch blob, 1 the flip stub, 2 the
 * upscaler's piece with Anti-Lag's blob, 3 the menu's code), and its fallbacks: with no room for all, Anti-Lag's blob
 * is left out (p[2].bytes cut to piece_alone) when that keeps the menu's code at no lower level than the menu's code
 * left out would reach; else the menu's code (p[3].bytes 0, menu_why says so), then Anti-Lag's blob. Returns the level used, the planned places kept clear of the XML lines and
 * the built-in patches (ng_patch_keep_pad); -1 = no room even so: nothing is kept, and the launch writes nothing
 * (ng_patch_pad_room says why) */
int ng_patch_plan_launch(const struct ng_game *game, const uint8_t *raw, struct ng_place_piece *p, uint32_t piece_alone,
                         char *menu_why, size_t cap);
/* the bytes of the places kept by ng_patch_keep_pad (host tests) */
uint32_t ng_patch_keep_bytes(void);

/* The probe found no room after the launch's plan (its held places were written meanwhile): the used runs of the
 * padding as it read it (`raw`, unmarked), named as in padding=, for status.txt padding_at_probe=. Returns that text */
const char *ng_patch_pad_probe(const struct ng_game *game, const uint8_t *raw);

/* The places planned for NG's pieces at this start: no XML line may change them (as the launch blob's), and a built-in
 * patch with a line there stays out at this start (ng_patch_planned_out). Before ng_patch_launch; ng_patch_prepare
 * clears them */
void ng_patch_keep_pad(const struct ng_place_piece *p, unsigned n);

/* bytes of the code padding the XML entries NG applied at this start hold */
uint32_t ng_patch_pad_xml(const struct ng_game *game);

/* The probe found no free place for a piece (inject.c NO_ROOM): what is in the way, for its why (64 bytes or more).
 * planned_lost 1: the launch planned that piece's place and it is not free any more, so another tool wrote there (the
 * player's XML entries never go on a planned place); else the XML entries' bytes, or where status.txt says more */
void ng_patch_room_why(const struct ng_game *game, int planned_lost, char *out, size_t cap);

/* The game must be stopped. direct_bytes: the console's direct memory; budget_places: what NG's launch lowered;
 * stub_at, stub_bytes: NG's launch blob, which no XML line may touch */
void ng_patch_launch(const struct ng_game *game, const struct ng_patch_io *io, long long direct_bytes, int budget_places,
                     uint32_t stub_at, uint32_t stub_bytes);

/* The built-in patches ng_patch_launch refused at this start because a line of theirs is on a place planned for NG's
 * pieces (only at plan level 0: no room clear of the patches' places): their names, ", " between them, in `out`.
 * Returns how many (0 = none) */
int ng_patch_planned_out(char *out, size_t cap);

/* One patch that is not in the game's table (loader/gametab.c), by the same rules: every line holds `was` or `now`,
 * all or none, put back on a failure; refused when it shares bytes with a built-in patch in at this start. The
 * game must be stopped. Returns 1 applied, 2 already, 3 refused (why) */
int ng_patch_apply_def(const struct ng_patch_io *io, const struct ng_patch_def *d, char *why, size_t cap);

/* the lines for status.txt; returns the length written (< cap), 0 when nothing fits */
int ng_patch_status(char *out, size_t cap);

/* The game's watch line for status.txt (common/ng_patch.h watch: weather= for GTA VI), read only, through the launch's
 * reads; nothing when the launch did not run. ended: the game has gone, nothing is read and the last reading stays with
 * its age. The caller asks about once a minute while the core is in */
void ng_patch_watch(long long now_ms, int ended, int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n));

/* The game's patch for a start NG otherwise leaves alone (common/ng_patch.h `alone`: the close fix), by
 * ng_patch_apply_def's rules, the game stopped. Returns 1 applied, 2 already, 3 refused (why) */
int ng_patch_apply_alone(const struct ng_game *game, const struct ng_patch_io *io, char *why, size_t cap);
/* The same patch's state, read only: 2 in already (not NG's at this start), 0 the game's own bytes, 3 neither or not
 * read (why) */
int ng_patch_state_alone(const struct ng_game *game, const struct ng_patch_io *io, char *why, size_t cap);

/* While the game runs, after ng_patch_launch: the patches that go in and out live (common/ng_patch.h struct
 * ng_patch_live), brought to what `cfg` asks, through the launch's reads and writes. ng_patch_live_due: 1 = one of them
 * is not as cfg asks and was not refused for that state (no game access). ng_patch_live: the game must be held; every
 * patch to go out first, then every one to go in, each all or none (loader/patch.c). A refused one is not tried again
 * until its setting asks for the other state, and its row waits for the next start. Returns how many went in or out;
 * `said` gets one line for the black box. ng_patch_live_refused: the game could not be held (`why`): every patch due is
 * refused so */
int ng_patch_live_due(const struct ng_cfg *cfg);
int ng_patch_live(const struct ng_cfg *cfg, char *said, size_t cap);
/* patches.txt with what ng_patch_live said: after the game runs again, never while it is held */
void ng_patch_live_log(void);
void ng_patch_live_refused(const struct ng_cfg *cfg, const char *why);
/* 1 = the setting `name` has live patches in some game's table */
int ng_patch_live_row(const char *name);
/* The setting `name` as cfg has it: 1 = what it asks waits for the next start (its live write was refused), 0 = in the
 * game, a live write is due, or the launch itself refused it with the row as it is (the start ran so; not tried while
 * the game runs until the row asks for the other state); -1 = no live writes at this start (the launch did not apply
 * the patches). A patch the launch put in by its own line patch_<id> (not by the row) is not taken out until the row's
 * value differs from the launch's */
int ng_patch_live_waits(const struct ng_cfg *cfg, const char *name);

/* 1 = what ng_patch_prepare read changed since: settings.txt, the PS Patch System's file, the folder's XML files (one
 * added, taken away or changed). The loader prepares again in its wait for the game (loader/main.c waiting), so the
 * start takes the files and settings as they are when the game starts, as ps5-mvfg reads them at the launch. Never
 * once the game is there: ng_patch_prepare clears the launch's plan */
int ng_patch_inputs_changed(void);

/* the console model (NG_MODEL_*) by its direct memory, as the patches' rules see it; also for the presets */
int ng_patch_model(long long direct_bytes);

/* a player's XML file by its name (`l` its length): *.xml in any letter case, not hidden. The one rule for the files
 * ng_patch_prepare reads and for the report's list of them (loader/report.c); a name of NG_PATCH_NAME characters or
 * more is never read */
static inline int ng_patch_xml_name(const char *name, size_t l)
{
    return l > 4 && !strcasecmp(name + l - 4, ".xml") && name[0] != '.';
}

/* The players' file names: `names` keeps the first NG_PATCH_FILES of all names offered, in name order (`n` of
 * them), whatever order they come in. Returns 1 when a name is left out (this one, or the last kept one) */
#define NG_PATCH_NAME 64
int ng_patch_keep_name(char (*names)[NG_PATCH_NAME], int *n, const char *name);

/* host tests: back to the state before ng_patch_prepare (frees the files) */
void ng_patch_reset(void);

/* The start's notification about the players' XML patches (loader/main.c, after "frame generation is on"), one place
 * for its text; "" when there is nothing to tell: before the launch applied, none in the folder with XML Patches None,
 * every entry off by its own line. Else: XML Patches None with patches in the folder; XML Patches on with no file for
 * this game; or how many of the entries asked for went in, and the first that did not with why. Returns the length */
int ng_patch_xml_note(char *out, size_t cap);

/* host tests: a patch's result. 0 none, 1 applied, 2 already, 3 refused, 4 taken out while the game ran; why may be
 * NULL */
int ng_patch_result(int index, const char **why);
/* host tests: an XML entry's result by its place in the list: 0 none, 1 off, 2 to apply, 3 applied, 4 already,
 * 5 refused (why); -1 = no such entry */
int ng_patch_xml_result(int index, const char **name, const char **why);

#endif
