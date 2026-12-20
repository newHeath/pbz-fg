/* preset.c - the setting `preset`: one choice that sets a group of other settings, as data in one table.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ps5-mvfg's built-in presets (m3b3/menu.inc mp_builtin, by Sword) in NG's settings. Each of his starts from AUTO's
 * values and changes some; the table below holds the result. -1 = the preset leaves that setting alone.
 * The mode is his: AUTO 40 to 120 on a Pro, else 30 to 60; QUALITY 30 to 60; the other two as AUTO (owner's decision
 * 2026-12-09: a base PS5 stays at 30 to 60 until 60 is proven to hold there). His AUTO also asks for a 120 Hz screen:
 * the loader learns the screen only while the game starts, so that part is not in this table: a 120 Hz mode on a
 * screen without 120 Hz runs as 30 to 60, whoever set it (loader/screen.c, common/ng_launch.h ng_mode_run_why).
 * Sharpening: his AUTO and BALANCED have LOW (40) on a Pro; NG has 0 (owner's decision 2026-12-09).
 * The HUD: DETECT (0), and ALWAYS (1) while the output is HDR (his mp_builtin: "in HDR the HUD is harder to see:
 * always from the real frame"; every one of his presets starts from AUTO's and keeps it). As his, the presets follow
 * the output: the loader tells this file what the core decided (ng_preset_output_hdr, loader/extras.c), and the next
 * read of the settings applies it.
 * What NG does not take from him:
 *   - his Guard (NG: debug only), anti-lag and timing: not NG settings;
 *   - his base PS5 upscaling (his Upscaling page; NG: live_taa, live_render, live_output, live_keep, loader/live.c):
 *     BALANCED the game's own 1440p, PERFORMANCE the game's TAA from 1080p, kept after a restart. Left out until a
 *     console run proves NG's live render (its reset taken, the size back, a restart with live_keep): until then a
 *     preset turns it on nowhere. The rows of the section Game TAA set them (TAA Live Sizes Off by default).
 *   - QUALITY is a Pro's only in his menu; on a base PS5 (or when the model is not known) NG gives AUTO's values.
 * His sharpness LOW / MED / HIGH is NG's sharpen 40 / 68 / 92; PSSR NATIVE is upscaler 1 (as the game ships it);
 * his Graphics PS5 / PS5 PRO is graphics 1 / 2.
 *
 * A setting written in settings.txt wins over the preset. So that a preset chosen later still decides its settings,
 * the loader puts the preset's lines of settings.txt behind a # when the preset changes while it runs (in the file, or
 * through a row once there is one): ng_settings_load. A line the same edit changed stays as written. A line written
 * afterwards (or a row of the game's menu changed afterwards, which writes its line) wins again. The first-run file
 * (ng_preset_print) has each line whose value is its default behind a #, so that a default changed in a later NG
 * reaches it; its version line tells such a file from 1.0.0-beta1's, which had every line active and is brought to
 * the same form once (ng_settings_migrate). Version 3: the setting report changed its meaning (a request for one
 * report then, set back to 0; Write Report On or Off now): its line in an older file goes behind a # once. Version 4:
 * the same for web_qr, which the loader set back to 0 by itself before (Phone Settings (QR Code) stays as set now).
 * Version 5: generator 2 was LSFG, which NG no longer has (it ran MOTION wherever its file was missing): an active
 * line generator=2 in an older file is written as generator=0 once, so MOTION stays the player's choice.
 */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/ng_patch.h"
#include "preset.h"

struct row {
    const char *name;
    uint16_t offset;
    int16_t pro[NG_PRESET_COUNT - 1];  /* AUTO, QUALITY, BALANCED, PERFORMANCE on a PS5 Pro */
    int16_t base[NG_PRESET_COUNT - 1]; /* the same on a base PS5 */
};
#define ROW(field, ...) { #field, (uint16_t)offsetof(struct ng_cfg, field), __VA_ARGS__ }

/*                    PS5 Pro: AUTO QUAL BAL PERF     base PS5: AUTO QUAL BAL PERF */
static const struct row rows[] = {
    ROW(mode,      {  1,  0,  1,  1 }, { 0, 0, 0, 0 }), /* a Pro: 40 to 120, QUALITY 30 to 60; a base PS5: 30 to 60 */
    ROW(generator, {  0,  0,  0,  1 }, { 0, 0, 0, 1 }), /* PERFORMANCE: FSR3, the lightest generator */
    ROW(sharpen,   {  0, 68,  0,  0 }, { 0, 0, 0, 0 }), /* a base PS5 keeps its GPU time */
    ROW(color,     {  0,  3,  0,  0 }, { 0, 0, 0, 0 }), /* QUALITY: cinema */
    ROW(no_blur,   {  1,  1,  1,  1 }, { 1, 1, 1, 1 }),
    ROW(hud,       {  0,  0,  0,  0 }, { 0, 0, 0, 0 }),
    ROW(ui_masks,  {  1,  1,  1,  1 }, { 1, 1, 1, 1 }),
    ROW(scenes,    {  0,  0,  0,  0 }, { 0, 0, 0, 0 }),
    ROW(upscaler,  { -1,  1,  2,  2 }, { -1, -1, -1, -1 }), /* PSSR native, 35 %, 35 % */
    ROW(graphics,  { -1,  2,  2,  1 }, { -1, -1, -1, -1 }), /* PS5 Pro, PS5 Pro, PS5 */
};
enum { ROWS = sizeof rows / sizeof rows[0] };
_Static_assert(ROWS <= 32, "one bit per row");

static const char *const names[NG_PRESET_COUNT] = { "none", "AUTO", "QUALITY", "BALANCED", "PERFORMANCE" };

#define UNSET ((int32_t)0x80808080) /* no setting's value: every minimum is 0 or more */

static int output_hdr; /* the core's last answer: the game's frames are 10-bit (struct ng_shared hdr_on) */

static struct {
    int preset, model, hdr;
    uint32_t set, own; /* rows the preset set; rows settings.txt sets itself */
    int taken;         /* lines put behind a # when this preset was chosen; -1 = that rewrite failed */
    int cut;           /* settings.txt was longer than the read's 8 KiB at the last load */
} last;

static int32_t *at(struct ng_cfg *cfg, const struct row *r)
{
    return (int32_t *)((char *)cfg + r->offset);
}

/* which settings the text sets itself: parsed over a struct of UNSET */
static void given(struct ng_cfg *g, const char *text, unsigned len)
{
    memset(g, 0x80, sizeof *g);
    if (text)
        ng_cfg_parse(g, text, len);
}

void ng_preset_output_hdr(int on)
{
    output_hdr = on != 0;
}

/* a row's value for a preset: the table's, the HUD ALWAYS with HDR output */
static int16_t value_of(unsigned i, int preset, int model, int hdr)
{
    const int16_t value = (model == NG_MODEL_PRO ? rows[i].pro : rows[i].base)[preset - 1];
    return hdr && value >= 0 && rows[i].offset == offsetof(struct ng_cfg, hud) ? 1 : value;
}

int ng_preset_apply(struct ng_cfg *cfg, const char *text, unsigned len, int model)
{
    if (cfg->preset != last.preset)
        last.taken = 0;
    last.preset = cfg->preset, last.model = model, last.hdr = output_hdr, last.set = last.own = 0;
    if (cfg->preset <= NG_PRESET_NONE || cfg->preset >= NG_PRESET_COUNT)
        return 0;
    struct ng_cfg g;
    given(&g, text, len);
    int count = 0;
    for (unsigned i = 0; i < ROWS; i++) {
        const int16_t value = value_of(i, cfg->preset, model, last.hdr);
        if (value < 0)
            continue;
        if (*at(&g, &rows[i]) != UNSET) {
            last.own |= 1u << i;
            continue;
        }
        *at(cfg, &rows[i]) = value;
        last.set |= 1u << i;
        count++;
    }
    return count;
}

void ng_preset_defaults(struct ng_cfg *cfg, int preset, int model)
{
    ng_cfg_defaults(cfg);
    cfg->preset = preset;
    if (preset <= NG_PRESET_NONE || preset >= NG_PRESET_COUNT)
        return;
    for (unsigned i = 0; i < ROWS; i++) {
        const int16_t value = value_of(i, preset, model, output_hdr);
        if (value >= 0)
            *at(cfg, &rows[i]) = value;
    }
}

int ng_preset_sets(const char *name)
{
    for (unsigned i = 0; i < ROWS; i++)
        if (!strcmp(rows[i].name, name))
            return (int)(last.set >> i & 1);
    return 0;
}

int ng_preset_status(char *out, size_t cap)
{
    int n;
    if (last.preset <= NG_PRESET_NONE || last.preset >= NG_PRESET_COUNT)
        n = snprintf(out, cap, "preset=%d (none: each setting as settings.txt or its default says)", last.preset);
    else {
        const int pro = last.model == NG_MODEL_PRO;
        n = snprintf(out, cap, "preset=%d %s for a %s%s: sets", last.preset, names[last.preset],
                     pro ? "PS5 Pro" : last.model == NG_MODEL_BASE ? "base PS5" : "console not known (as a base PS5)",
                     !pro && last.preset == NG_PRESET_QUALITY ? " (QUALITY is a PS5 Pro's: AUTO's values here)" : "");
        for (unsigned i = 0; i < ROWS && n > 0 && (size_t)n < cap; i++)
            if (last.set >> i & 1)
                n += snprintf(out + n, cap - (size_t)n, " %s=%d", rows[i].name, value_of(i, last.preset, last.model, last.hdr));
        if (last.hdr && n > 0 && (size_t)n < cap)
            n += snprintf(out + n, cap - (size_t)n, " (HDR output: the HUD always)");
        if (last.own && n > 0 && (size_t)n < cap) {
            n += snprintf(out + n, cap - (size_t)n, "; settings.txt sets itself:");
            for (unsigned i = 0; i < ROWS && n > 0 && (size_t)n < cap; i++)
                if (last.own >> i & 1)
                    n += snprintf(out + n, cap - (size_t)n, " %s", rows[i].name);
        }
        if (last.taken && n > 0 && (size_t)n < cap)
            n += snprintf(out + n, cap - (size_t)n, last.taken < 0 ? "; settings.txt could NOT be changed when it was chosen"
                                                                   : "; %d line%s of settings.txt put behind a # when it was chosen",
                          last.taken, last.taken == 1 ? "" : "s");
    }
    if (last.cut && n > 0 && (size_t)n < cap)
        n += snprintf(out + n, cap - (size_t)n, "; settings.txt is 8 KiB or more: only its first 8 KiB are read (a "
                      "line cut there is left out), and changes from the game menu cannot be saved");
    if (n > 0 && (size_t)n < cap)
        n += snprintf(out + n, cap - (size_t)n, "\n");
    return n > 0 && (size_t)n < cap ? n : 0;
}

static int is_row(const char *name, unsigned len)
{
    for (unsigned i = 0; i < ROWS; i++)
        if (strlen(rows[i].name) == len && !memcmp(rows[i].name, name, len))
            return (int)i;
    return -1;
}

int ng_preset_print(const struct ng_cfg *cfg, const char *text, unsigned len, char *out, unsigned cap)
{
    static const char head[] = "# NG's settings (docs/SWITCHES.md). A line behind # is not set here: the preset or the "
                               "default decides it. Take the # away to set it yourself.\n";
    const int chosen = cfg->preset > NG_PRESET_NONE && cfg->preset < NG_PRESET_COUNT;
    static char plain[4096];
    const int n = ng_cfg_print(cfg, plain, sizeof plain);
    if (n < 0 || sizeof head - 1 >= cap)
        return -1;
    static const char mark[] = NG_SETTINGS_MARK_LINE;
    if (sizeof head - 1 + sizeof mark - 1 >= cap)
        return -1;
    struct ng_cfg g;
    given(&g, text, len);
    unsigned o = sizeof head - 1;
    memcpy(out, head, o);
    memcpy(out + o, mark, sizeof mark - 1);
    o += sizeof mark - 1;
    for (int i = 0, k = 0; i < n; k++) { /* line k is the table's row k (ng_cfg_print) */
        int e = i;
        while (e < n && plain[e] != '\n')
            e++;
        int eq = i;
        while (eq < e && plain[eq] != '=')
            eq++;
        const int r = is_row(plain + i, (unsigned)(eq - i));
        const struct ng_switch_row *sw = &ng_switch_table[k];
        const int32_t own = *(const int32_t *)((const char *)&g + sw->offset);
        /* a value at its default behind a #, so a later default reaches it; the preset's settings while one is chosen */
        const int hide = own == UNSET && ((chosen && r >= 0) || *(const int32_t *)((const char *)cfg + sw->offset) == sw->def);
        if (o + (unsigned)hide + (unsigned)(e - i) + 2 > cap)
            return -1;
        if (hide)
            out[o++] = '#';
        memcpy(out + o, plain + i, (size_t)(e - i));
        o += (unsigned)(e - i);
        out[o++] = '\n';
        i = e + 1;
    }
    out[o] = 0;
    return (int)o;
}

/* the name of a line "name = value" (blanks allowed before and around the =): its start and length; 0 = not such a
 * line (a comment, an empty line) */
static unsigned line_name(const char *s, const char *e, const char **name)
{
    while (s < e && (*s == ' ' || *s == '\t'))
        s++;
    const char *q = s;
    while (q < e && ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '_'))
        q++;
    const unsigned len = (unsigned)(q - s);
    while (q < e && (*q == ' ' || *q == '\t'))
        q++;
    *name = s;
    return len && q < e && *q == '=' ? len : 0;
}

/* settings.txt through a temporary name. Its bytes are put on the disk before the rename: a rename that reaches the
 * disk before them leaves, after a console that lost power or panicked, an empty or cut settings.txt under the right
 * name, and every setting, kept Graphics row and patch choice back at its default (the loader's own marker and black
 * box are written the same way, loader/life.c, loader/blackbox.c). As there, a fsync the disk refuses is not an error */
static int write_whole(const char *path, const char *out, size_t o)
{
    char tmp[300];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return -1;
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    const ssize_t w = write(fd, out, o);
    if (w == (ssize_t)o)
        fsync(fd);
    close(fd);
    if (w != (ssize_t)o || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Every line that sets `name` (family: every line whose name begins with it) written as name=value (set) or left out
 * (unset), every other line kept. set: a line is added when the file has none. unset: nothing is written when no line
 * matches. Returns 0, or -1 when the file is 8192 bytes or more or cannot be read or written */
static int rewrite(const char *path, const char *name, int family, int set, const char *value)
{
    static char text[8192], out[8192 + 256];
    int fd = open(path, O_RDONLY);
    ssize_t n = 0;
    if (fd >= 0) {
        n = read(fd, text, sizeof text);
        close(fd);
    } else if (errno != ENOENT) /* a file that is there and cannot be opened is never replaced by one line */
        return -1;
    if (n < 0 || n == (ssize_t)sizeof text)
        return -1;
    const size_t name_len = strlen(name);
    size_t o = 0;
    int done = 0;
    if (!n && set) { /* no file, or an empty one: the file NG makes here begins with the version line, as every file it
                      * writes whole. Without it the next start would read the new line as one of beta1's first-run file
                      * (ng_settings_migrate) and put report=0 or web_qr=0, the player's choice, behind a # */
        static const char mark[] = NG_SETTINGS_MARK_LINE;
        memcpy(out, mark, sizeof mark - 1);
        o = sizeof mark - 1;
    }
    for (ssize_t i = 0; i < n;) {
        ssize_t e = i;
        while (e < n && text[e] != '\n')
            e++;
        const char *at_name;
        const unsigned len = line_name(text + i, text + e, &at_name);
        int w = 0;
        if ((family ? len >= name_len : len == name_len) && !memcmp(at_name, name, name_len)) {
            /* every such line: the parser takes the last */
            if (set)
                w = snprintf(out + o, sizeof out - o, "%s=%s\n", name, value);
            done = 1;
        } else
            w = snprintf(out + o, sizeof out - o, "%.*s\n", (int)(e - i), text + i);
        if (w < 0 || (size_t)w >= sizeof out - o)
            return -1;
        o += (size_t)w;
        i = e + 1;
    }
    if (!set && !done)
        return 0;
    if (!done) {
        const int w = snprintf(out + o, sizeof out - o, "%s=%s\n", name, value);
        if (w < 0 || (size_t)w >= sizeof out - o)
            return -1;
        o += (size_t)w;
    }
    return write_whole(path, out, o);
}

int ng_settings_set(const char *path, const char *name, int value)
{
    char v[16];
    snprintf(v, sizeof v, "%d", value);
    return rewrite(path, name, 0, 1, v);
}

int ng_settings_set_word(const char *path, const char *name, uint32_t word)
{
    char v[16];
    snprintf(v, sizeof v, "%u", (unsigned)word);
    return rewrite(path, name, 0, 1, v);
}

int ng_settings_unset(const char *path, const char *name, int family)
{
    return rewrite(path, name, family, 0, NULL);
}

int ng_settings_count(const char *path, const char *name, int family)
{
    static char text[8192];
    int fd = open(path, O_RDONLY);
    ssize_t n = 0;
    if (fd >= 0) {
        n = read(fd, text, sizeof text);
        close(fd);
    }
    if (n < 0 || n == (ssize_t)sizeof text)
        return -1;
    const size_t name_len = strlen(name);
    int count = 0;
    for (ssize_t i = 0; i < n;) {
        ssize_t e = i;
        while (e < n && text[e] != '\n')
            e++;
        const char *at_name;
        const unsigned len = line_name(text + i, text + e, &at_name);
        count += (family ? len >= name_len : len == name_len) && !memcmp(at_name, name, name_len);
        i = e + 1;
    }
    return count;
}

static void stamp(const char *path, struct ng_once *o)
{
    struct stat st;
    if (stat(path, &st) != 0)
        o->sec = o->nsec = o->size = -1;
    else
        o->sec = (long long)st.st_mtim.tv_sec, o->nsec = (long long)st.st_mtim.tv_nsec, o->size = (long long)st.st_size;
}

int ng_settings_once(const char *path, const char *name, int value, struct ng_once *o)
{
    if (o->stuck) {
        struct ng_once now = *o;
        stamp(path, &now);
        if (now.sec == o->sec && now.nsec == o->nsec && now.size == o->size)
            return 0; /* the same file: done for it already */
    }
    if (ng_settings_set(path, name, value) == 0)
        o->stuck = 0;
    else {
        o->stuck = 1;
        stamp(path, o);
    }
    return 1;
}

/* The preset's lines of the file `text` behind a #: each active line of a setting the preset sets on this model whose
 * value is the same as at the last read (`before`), so a line the same edit changed stays. Returns the lines put
 * behind a #, or -1 when the file could not be written */
static int take(const char *path, const char *text, unsigned n, const struct ng_cfg *now, const struct ng_cfg *before,
                int preset, int model)
{
    static char out[8192 + 8192 / 2 + 2];
    unsigned o = 0;
    int count = 0;
    for (unsigned i = 0; i < n;) {
        unsigned e = i;
        while (e < n && text[e] != '\n')
            e++;
        const char *at_name;
        const unsigned len = line_name(text + i, text + e, &at_name);
        const int r = len ? is_row(at_name, len) : -1;
        if (r >= 0 && (model == NG_MODEL_PRO ? rows[r].pro : rows[r].base)[preset - 1] >= 0 &&
            *at((struct ng_cfg *)now, &rows[r]) == *at((struct ng_cfg *)before, &rows[r])) {
            out[o++] = '#';
            count++;
        }
        memcpy(out + o, text + i, e - i);
        o += e - i;
        out[o++] = '\n';
        i = e + 1;
    }
    if (!count)
        return 0;
    return write_whole(path, out, o) == 0 ? count : -1;
}

int ng_settings_load(const char *path, struct ng_cfg *cfg, int model)
{
    static char text[8192];
    static struct {
        int have, preset;
        struct ng_cfg given;
    } seen; /* the last read in this run of the loader */
    int took = 0;
    for (int pass = 0;; pass++) {
        ng_cfg_defaults(cfg);
        const int fd = open(path, O_RDONLY);
        if (fd < 0)
            return -1;
        ssize_t n = read(fd, text, sizeof text);
        close(fd);
        if (n < 0)
            return -1;
        /* a file of 8 KiB or more is read in part: its last line, which may be cut (sharpen=100 read as 10), is not
         * taken, and status.txt says so. The menu's changes cannot be written into such a file (loader/gametab.c) */
        last.cut = n == (ssize_t)sizeof text;
        if (last.cut)
            while (n > 0 && text[n - 1] != '\n')
                n--;
        const int skipped = ng_cfg_parse(cfg, text, (unsigned)n);
        struct ng_cfg g;
        given(&g, text, (unsigned)n);
        const int chosen = seen.have && cfg->preset != seen.preset && cfg->preset > NG_PRESET_NONE &&
                           cfg->preset < NG_PRESET_COUNT;
        if (chosen && pass == 0) {
            /* a file cut by the read is never written back */
            took = !last.cut ? take(path, text, (unsigned)n, &g, &seen.given, cfg->preset, model) : -1;
            if (took > 0)
                continue; /* read again: the lines behind a # are the preset's now */
        }
        seen.have = 1, seen.preset = cfg->preset, seen.given = g;
        ng_preset_apply(cfg, text, (unsigned)n, model);
        if (chosen)
            last.taken = took;
        return skipped;
    }
}

/* The defaults of 1.0.0-beta1, the tester builds 25cb2de and 207b5bf (switches/switches.def there; every switch both
 * have has the same default in both, and 25cb2de has no switch 207b5bf lacks). Kept as they were: a default changed
 * later must not change which lines of such a file were beta1's own. Its DEBUG switches (today's) only in the debug
 * build: the release build knows no such line, and carries no debug name; such a line stays as written there, and the
 * parser skips it as every line it does not know (status.txt settings_lines_skipped= counts it) */
static const struct {
    const char *name;
    int32_t def;
} beta1[] = {
    { "enabled", 1 }, { "generator", 0 }, { "mode", 0 }, { "fps_counter", 0 },
    { "pause_mark", 0 }, { "sharpen", 0 }, { "color", 0 }, { "scenes", 0 }, { "hud", 0 },
    { "ui_masks", 1 }, { "upscaler", 0 }, { "graphics", 0 }, { "shadows", 0 }, { "weather", 0 }, { "fov", 0 },
    { "game_fps", 0 }, { "no_blur", 1 }, { "skip_intro", 1 }, { "xml_patches", 0 }, { "vi_no_bloom", 0 },
    { "vi_no_lens_flare", 0 }, { "vi_no_camera_shake", 0 }, { "vi_no_vignette", 0 }, { "vi_no_dark_edges", 0 },
    { "vi_no_dof", 0 }, { "vi_no_motion_blur", 0 }, { "vi_ultrawide", 0 }, { "vi_720p", 0 }, { "vi_uncensored", 0 },
    { "vi_gore", 0 }, { "vi_dismember", 0 }, { "vi_explosion_dismember", 0 }, { "vi_no_criminal_profile", 0 },
    { "game_menu", 1 }, { "preset", 1 }, { "report", 0 }, { "auto_launch", 1 }, { "render", 0 }, { "live_taa", 0 },
    { "live_render", 0 }, { "live_output", 0 }, { "lod_bias", 0 }, { "live_keep", 0 }, { "haze_fix", 0 },
    { "anti_lag", 0 }, { "queue", 2 }, { "pair_drop", 0 }, { "hdr", 1 }, { "pan_fix", 10 }, { "fsr3_cost", 2 },
    { "debugger_wait", 25 }, { "limit_back", 0 },
#ifdef NG_DEBUG_BUILD
    { "intro", 1 }, /* a USER switch in beta1, the debug build's since the logo is always on in a release build */
    { "guard", 1 }, { "same_place", 0 }, { "fsr3_bits_off", 0 }, { "log_level", 1 }, { "debug_view", 0 }, { "capture", 0 },
    { "menu_page", 0 }, { "xml_unblock", 0 }, { "menu_graphics", 1 }, { "menu_graphics_all", 0 },
#endif
};

enum { SF_UNREAD, SF_NONE, SF_MARKED, SF_LATER, SF_MOVED, SF_CUT, SF_FAILED };

static struct {
    int state, version, lines;
    int from;       /* SF_MOVED, SF_CUT, SF_FAILED: the file's version before (0: no version line, beta1's) */
    int qr;         /* SF_MOVED: the lines of web_qr among `lines` */
    int gen;        /* SF_MOVED: the lines generator=2 written as generator=0 (not among `lines`) */
    char news[192]; /* the settings that took a new default by it: " name=value" each */
} sf;

/* the version line's number; 0 = no version line */
static int file_version(const char *text, unsigned n)
{
    const unsigned k = sizeof NG_SETTINGS_MARK - 1;
    for (unsigned i = 0; i < n;) {
        unsigned e = i;
        while (e < n && text[e] != '\n')
            e++;
        if (e - i >= k && !memcmp(text + i, NG_SETTINGS_MARK, k)) {
            int v = 0;
            for (unsigned j = i + k; j < e && text[j] >= '0' && text[j] <= '9' && v < 100000; j++)
                v = v * 10 + (text[j] - '0');
            return v > 0 ? v : 1; /* a damaged number still marks a file NG wrote whole */
        }
        i = e + 1;
    }
    return 0;
}

/* where the value of the line s..e is (after its '=' and up to a comment, without the blanks around it: *from, *to
 * from s), and 1 when it reads as the parser reads the number `want` (a sign, then digits) */
static int value_is(const char *s, const char *e, int want, unsigned *from, unsigned *to)
{
    const char *v = memchr(s, '=', (size_t)(e - s)), *end = memchr(s, '#', (size_t)(e - s));
    if (!v || (end && end < v))
        return 0;
    end = end ? end : e;
    for (v++; v < end && (*v == ' ' || *v == '\t');)
        v++;
    while (end > v && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        end--;
    *from = (unsigned)(v - s), *to = (unsigned)(end - s);
    const char *d = v < end && *v == '+' ? v + 1 : v;
    int n = 0;
    if (d == end)
        return 0;
    for (; d < end; d++) {
        if (*d < '0' || *d > '9' || n > 100000)
            return 0;
        n = n * 10 + (*d - '0');
    }
    return n == want;
}

static const struct ng_switch_row *switch_row(const char *name, unsigned len)
{
    for (unsigned i = 0; i < ng_switch_count; i++)
        if (strlen(ng_switch_table[i].name) == len && !memcmp(ng_switch_table[i].name, name, len))
            return &ng_switch_table[i];
    return NULL;
}

int ng_settings_migrate(const char *path)
{
    static char text[8192], out[8192 + 8192 / 2 + 512];
    const int moved_before = sf.state == SF_MOVED;
    const int fd = open(path, O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, text, sizeof text) : -1;
    if (fd >= 0)
        close(fd);
    if (n < 0) {
        sf.state = SF_NONE;
        return 0;
    }
    const int version = file_version(text, (unsigned)n);
    if (version >= NG_SETTINGS_VERSION) {
        sf.version = version;
        if (!moved_before) /* this run's rewrite stays in the status while the loader runs */
            sf.state = version > NG_SETTINGS_VERSION ? SF_LATER : SF_MARKED;
        return 0;
    }
    sf.version = version, sf.from = version, sf.lines = 0, sf.qr = 0, sf.gen = 0, sf.news[0] = 0;
    if (n == (ssize_t)sizeof text) { /* a file cut by the read is never written back */
        sf.state = SF_CUT;
        return -1;
    }
    struct ng_cfg g; /* each setting's last valid value in the file, as the parser takes it */
    given(&g, text, (unsigned)n);
    static const char mark[] = NG_SETTINGS_MARK_LINE;
    unsigned o = 0;
    if (!version) { /* beta1's file: the version line first, as in the first-run file */
        memcpy(out, mark, sizeof mark - 1);
        o = sizeof mark - 1;
    }
    size_t w = 0;
    for (unsigned i = 0; i < (unsigned)n;) {
        unsigned e = i;
        while (e < (unsigned)n && text[e] != '\n')
            e++;
        /* room for this line as the longest it can become: the version line, or the line with a # before it and its
         * line end. A file of one version line always has it (at most 8191 bytes, the version line and a # for each
         * of its lines); one damaged into many old version lines, each of which grows, does not: left as written */
        if (o + (sizeof mark - 1) + (e - i) + 2 > sizeof out) {
            sf.state = SF_FAILED;
            return -1;
        }
        if (e - i >= sizeof NG_SETTINGS_MARK - 1 && !memcmp(text + i, NG_SETTINGS_MARK, sizeof NG_SETTINGS_MARK - 1)) {
            memcpy(out + o, mark, sizeof mark - 1); /* the old version line: the new one in its place */
            o += sizeof mark - 1;
            i = e + 1;
            continue;
        }
        const char *at_name;
        const unsigned len = line_name(text + i, text + e, &at_name);
        const struct ng_switch_row *sw = len && is_row(at_name, len) < 0 ? switch_row(at_name, len) : NULL;
        struct ng_cfg one; /* this line alone: a damaged line stays as written */
        given(&one, sw ? text + i : NULL, e - i);
        const int valid = sw && *(const int32_t *)((const char *)&one + sw->offset) != UNSET;
        /* Write Report before version 3: a request for one report, set back to 0 after it (so every tester who wrote one
         * has report=0), never the player's choice of the setting it is now (1 = written after each game). Phone
         * Settings before version 4: set back to 0 by the loader */
        const int qr = valid && version < 4 && sw->offset == offsetof(struct ng_cfg, web_qr);
        int hide = qr || (valid && version < 3 && sw->offset == offsetof(struct ng_cfg, report));
        for (unsigned b = 0; !version && sw && b < sizeof beta1 / sizeof beta1[0]; b++)
            if (!strcmp(beta1[b].name, sw->name)) {
                hide |= *(const int32_t *)((const char *)&g + sw->offset) == beta1[b].def && valid;
                char item[48];
                snprintf(item, sizeof item, " %s=%d", sw->name, (int)sw->def);
                if (hide && sw->def != beta1[b].def && !strstr(sf.news, item) && w + strlen(item) < sizeof sf.news)
                    w += (size_t)snprintf(sf.news + w, sizeof sf.news - w, "%s", item);
                break;
            }
        /* Generator before version 5: 2 was LSFG, which NG no longer has. Where its file was missing (every player's
         * console) 2 ran MOTION, exactly as 0. The line is written as generator=0 (the rest of it as it was), so MOTION
         * stays the player's own choice: a preset does not take the row over. Generator is a preset's row, so `sw` is
         * NULL here: the line is known by its name */
        unsigned v0 = 0, v1 = 0;
        const int gen = version < 5 && len == sizeof "generator" - 1 && !memcmp(at_name, "generator", len) &&
                        value_is(text + i, text + e, 2, &v0, &v1);
        if (hide)
            out[o++] = '#';
        sf.lines += hide;
        sf.qr += qr;
        sf.gen += gen;
        if (gen) {
            memcpy(out + o, text + i, v0);
            o += v0;
            out[o++] = '0';
            memcpy(out + o, text + i + v1, e - i - v1);
            o += e - i - v1;
        } else {
            memcpy(out + o, text + i, e - i);
            o += e - i;
        }
        out[o++] = '\n';
        i = e + 1;
    }
    if (write_whole(path, out, o) != 0) {
        sf.state = SF_FAILED;
        return -1;
    }
    sf.state = SF_MOVED;
    return sf.lines + sf.gen;
}

int ng_settings_file_status(char *out, size_t cap)
{
    int n = 0;
    switch (sf.state) {
    case SF_UNREAD:
        break;
    case SF_NONE:
        n = snprintf(out, cap, "settings_file=none at this start: the loader writes its first-run file, version %d (each "
                     "line at its default behind a #)\n", NG_SETTINGS_VERSION);
        break;
    case SF_MARKED:
        n = snprintf(out, cap, "settings_file=version %d\n", sf.version);
        break;
    case SF_LATER:
        n = snprintf(out, cap, "settings_file=version %d, of a later NG: read as it is\n", sf.version);
        break;
    case SF_MOVED:
        if (sf.from) {
            const int report = sf.lines - sf.qr;
            n = snprintf(out, cap, "settings_file=version %d since this loader's start, from version %d: ", NG_SETTINGS_VERSION,
                         sf.from);
            if (sf.from < 3 && n > 0 && (size_t)n < cap)
                n += snprintf(out + n, cap - (size_t)n, "%d line%s of report put behind a # (before version 3 Write "
                              "Report was a request for one report, set back to Off after it), so Write Report is On "
                              "now, its default; ", report, report == 1 ? "" : "s");
            if (sf.from < 4 && n > 0 && (size_t)n < cap)
                n += snprintf(out + n, cap - (size_t)n, "%d line%s of web_qr put behind a # (before version 4 the loader "
                              "set Phone Settings (QR Code) back to Off by itself), so Phone Settings is On now, its "
                              "default; ", sf.qr, sf.qr == 1 ? "" : "s");
        }
        else
            n = snprintf(out, cap, "settings_file=version %d since this loader's start: the file had no version line (1.0.0-"
                         "beta1's first-run file); %d line%s at beta1's default put behind a #, so %s NG's defaults now%s%s; "
                         "the lines changed from beta1's defaults stay as written; ", NG_SETTINGS_VERSION, sf.lines,
                         sf.lines == 1 ? "" : "s", sf.lines == 1 ? "it follows" : "they follow",
                         sf.news[0] ? ", new since beta1:" : "", sf.news);
        if (n > 0 && (size_t)n < cap)
            n += snprintf(out + n, cap - (size_t)n, "%d line%s of generator=2 written as generator=0 (before version 5 "
                          "Generator 2 was LSFG, which NG no longer has), so Generator is MOTION\n", sf.gen,
                          sf.gen == 1 ? "" : "s");
        break;
    default:
        if (sf.from)
            n = snprintf(out, cap, "settings_file=version %d, and it could NOT be brought to version %d: %s. Its lines "
                         "stay as written, so %s%sa line generator=2 is not read (the preset or the default decides the "
                         "Generator)\n", sf.from, NG_SETTINGS_VERSION,
                         sf.state == SF_CUT ? "the file is 8 KiB or more" : "it could not be written",
                         sf.from < 3 ? "a line report=0 left by Write Report before version 3 keeps Write Report Off, " : "",
                         sf.from < 4 ? "a line web_qr=0 left by the loader before version 4 keeps Phone Settings Off, and "
                                     : "");
        else
            n = snprintf(out, cap, "settings_file=no version line (1.0.0-beta1's first-run file), and it could NOT be "
                         "brought to version %d: %s. Its lines stay as written, so NG's defaults changed since beta1 do "
                         "not reach the settings it has a line for (put a # before such a line to take NG's default)\n",
                         NG_SETTINGS_VERSION, sf.state == SF_CUT ? "the file is 8 KiB or more" : "it could not be written");
        break;
    }
    return n > 0 && (size_t)n < cap ? n : 0;
}
