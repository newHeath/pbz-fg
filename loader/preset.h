/* preset.h - see preset.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_PRESET_H
#define NG_LOADER_PRESET_H

#include <stddef.h>
#include <stdint.h>

#include "../common/ng_switch.h"

/* the values of the setting `preset` */
enum { NG_PRESET_NONE, NG_PRESET_AUTO, NG_PRESET_QUALITY, NG_PRESET_BALANCED, NG_PRESET_PERFORMANCE, NG_PRESET_COUNT };

/* After ng_cfg_parse: the preset's values go into every setting it sets that `text` (the settings file) does not
 * set itself. model: NG_MODEL_* (common/ng_patch.h). Returns how many settings it set */
int ng_preset_apply(struct ng_cfg *cfg, const char *text, unsigned len, int model);

/* The output as the core last saw it (1 = 10-bit, HDR): the presets follow it from the next ng_preset_apply on (their
 * HUD is ALWAYS with HDR output, as ps5-mvfg's). 0 while no game runs */
void ng_preset_output_hdr(int on);

/* What each setting is when settings.txt does not set it: NG's default, or the value of `preset` on `model` where the
 * preset sets it (the output as the core last saw it). Changes nothing else */
void ng_preset_defaults(struct ng_cfg *cfg, int preset, int model);

/* 1 = the last ng_preset_apply set the setting `name` (the file did not set it itself) */
int ng_preset_sets(const char *name);

/* the status line of the last ng_preset_apply; returns the length written (< cap) */
int ng_preset_status(char *out, size_t cap);

/* settings.txt's version line: the files NG writes whole begin with it. A file without it was written by 1.0.0-beta1,
 * whose first-run file had every line active; one of version 2 or before has the setting report of before, a request
 * for one report; one of version 3 or before has web_qr's line as the loader set it back to 0; one of version 4 or
 * before may have generator=2, LSFG, which NG no longer has (ng_settings_migrate) */
#define NG_SETTINGS_MARK "# NG settings file version "
/* a version after 5: each rule of ng_settings_migrate names the versions it takes (report before 3, web_qr before 4,
 * generator before 5) */
#define NG_SETTINGS_VERSION 5
#define NG_SETTINGS_MARK_LINE NG_SETTINGS_MARK "5. A line behind # follows NG's default, also a later one. Keep this line.\n"

/* A settings file for cfg: as ng_cfg_print with a head line and the version line. A setting `text` (the file as it was;
 * NULL = none) does not set itself is written behind a # when its value is its default, so a later default reaches
 * it; with a preset chosen in cfg, a setting a preset may set is written behind a # whatever its value when `text`
 * does not set it, so the preset stays in charge. Returns the length or -1 */
int ng_preset_print(const struct ng_cfg *cfg, const char *text, unsigned len, char *out, unsigned cap);

/* One setting of the settings file set to `value` on every line that sets it (the parser takes the last), every other
 * line kept as it is (a line is added when the file has none; with no file, or an empty one, the file is made with the
 * version line first). Returns 0, or -1 when the file is 8192 bytes or more or cannot be read or written (then it is
 * unchanged) */
int ng_settings_set(const char *path, const char *name, int value);

/* The same for a line of a word (a gfx_ line of FGNG Graphics, common/ng_switch.h ng_cfg_gfx_entry) */
int ng_settings_set_word(const char *path, const char *name, uint32_t word);

/* Every line that sets `name` left out of the settings file (family = 1: every line whose name begins with `name`,
 * such as "gfx_"), every other line kept. Writes nothing when no line matches. Returns 0, or -1 when the file is 8192
 * bytes or more or cannot be written (then it is unchanged) */
int ng_settings_unset(const char *path, const char *name, int family);

/* The lines ng_settings_unset would leave out (the same match); 0 also when there is no file. -1 when the file is 8192
 * bytes or more (ng_settings_unset could not write it) or its read fails */
int ng_settings_count(const char *path, const char *name, int family);

/* A setting that asks for one thing once (auto_launch=0), seen set: put back to `value` in the file (auto_launch 1).
 * Returns 1 = do it, 0 = it was done already for this very file: when the file could not be changed
 * (8192 bytes or more, not writable), the file's size and time are kept in `o` and the same file asks for nothing more,
 * so one request gives one run, not one every tick or every game start. o->stuck: 1 while that is so */
struct ng_once {
    int stuck;
    long long sec, nsec, size;
};
int ng_settings_once(const char *path, const char *name, int value, struct ng_once *o);

/* The settings file into cfg: the defaults, the file, the preset (ng_preset_apply). When the preset differs from the
 * one the last call of this run saw, the preset's lines of the file are put behind a # first, except those the same
 * edit changed, so a newly chosen preset decides them. Returns the lines not understood, or -1 = no file (cfg then
 * holds the defaults) */
int ng_settings_load(const char *path, struct ng_cfg *cfg, int model);

/* A settings file of a version before NG_SETTINGS_VERSION, brought to it once:
 * - without the version line, as 1.0.0-beta1 wrote it at its first run (every setting an active line): each active
 *   line whose setting's last value in the file is beta1's default is put behind a #, so it takes NG's default now and
 *   a later one; a line changed from beta1's default stays as written, and so do the preset's settings (a line of
 *   them was written by the player: beta1 wrote them behind a #), lines NG does not know and damaged lines;
 * - before version 3 (also beta1's): each active line of report goes behind a #. It was a request for one report then,
 *   set back to report=0 by the loader, so the line is no player's choice of Write Report On or Off: it takes the
 *   default, On;
 * - before version 4: each active line of web_qr goes behind a #. The loader set Phone Settings (QR Code) back to 0
 *   by itself then (at each game start and when there was no address to show; in the builds that showed the card in
 *   the Settings menu only, also each time that menu was left), so no On lasted and a line web_qr=0 cannot tell a
 *   player's Off from the loader's: it takes the default, On. A player's Off of then is lost once.
 * - before version 5 (also beta1's): each active line generator=2 is written as generator=0, the rest of the line as
 *   it was. Generator 2 was LSFG, which NG no longer has; it ran MOTION wherever its file was missing, so MOTION stays
 *   the player's choice (a preset does not take the row over). In a file of version 5 a 2 is out of range: refused, as
 *   any such value.
 * The file is written again once, with the version line (in place of the old one). A file of this version or a later
 * one, and no file, are left alone. Returns the lines put behind a # or written anew, or -1 when such a file could not
 * be written (8 KiB or more, or not writable: its lines stay as written) */
int ng_settings_migrate(const char *path);

/* the status line of the last ng_settings_migrate (settings_file=); returns the length written (< cap) */
int ng_settings_file_status(char *out, size_t cap);

#endif
