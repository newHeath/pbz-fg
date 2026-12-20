/* ng_patch.h - a game's own patches, as data: the table the loader applies at the game's start.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A patch is a set of lines. Each line has the bytes the game holds as it ships (`was`) and the bytes the patch
 * puts there (`now`). The loader writes a patch only when every line holds `was` or `now`, and then all of it or
 * none (loader/patch.c). Addresses are offsets from the game's base, like every address of struct ng_game.
 *
 * Which patches a start wants is the game's own rule (`rules` below): the settings, the console model and what
 * the game's code holds go in, one decision per patch comes out. The loader stays free of game names.
 */
#ifndef NG_PATCH_H
#define NG_PATCH_H

#include <stdint.h>
#include <sys/types.h>

struct ng_cfg;

#define NG_PATCH_MAX 64 /* patches of one game: its table, its optional table and the ones its rules make (NG_PATCH_MADE) */
#define NG_PATCH_MADE 2 /* patches a game's rules make at a start, for bytes that depend on a setting */

struct ng_patch_line {
    uint32_t at, bytes;
    const uint8_t *was, *now;
};

struct ng_patch_def {
    const char *id;     /* short name, used in status.txt ("patch_<id>=...") */
    const char *name;   /* for people */
    const char *credit; /* who made it: kept with the patch, the owner asks them before anything is published */
    uint8_t group;      /* patches of one group (not 0) are never applied together */
    uint8_t stock_known; /* 0 = the bytes the game ships at some line are not known yet: always refused */
    uint16_t lines;
    const struct ng_patch_line *line;
};

/* an optional patch that needs another of the optional table: the other is wanted with it and goes in first (a line two
 * optional patches write alike, kept as a patch of its own so it is written once) */
struct ng_patch_need {
    const char *id, *needs;
};

/* a piece of the game that a player's XML patch may not change, and why */
struct ng_patch_keep {
    uint32_t at, bytes;
    const char *what;
};

enum { NG_MODEL_UNKNOWN, NG_MODEL_BASE, NG_MODEL_PRO };

/* what the game's rules may look at */
struct ng_patch_env {
    const struct ng_cfg *cfg;
    int model;           /* NG_MODEL_* */
    int told_base;       /* 1 = a PS5 Pro (or a console not known) whose game was told "base PS5" by another tool (its
                          * "is a PS5 Pro" check answers "no" already): model is NG_MODEL_BASE, nothing is put back */
    long long direct_mib; /* the console's direct memory as the loader reads it */
    int budget_places;   /* NG's launch lowered the game's GPU budget at this many places (0 = not) */
    pid_t pid;
    uint64_t base;       /* where the game's main program is */
    uint32_t image_end;
    int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n);
};

/* What the game's rules decide. Patch i is the table's for i < count, the optional table's for i < count + opt_count
 * (the loader has set want for those from settings.txt before the rules run), else made[i - count - opt_count]: a
 * patch whose bytes the rules make at this start from a setting (the launch render size). Made ones follow the
 * others and are applied, refused and listed by the same rules; the game must keep count + opt_count +
 * NG_PATCH_MADE <= NG_PATCH_MAX */
struct ng_patch_plan {
    const struct ng_patch_def *made[NG_PATCH_MADE]; /* NULL = none; the first NULL ends them */
    uint8_t want[NG_PATCH_MAX];     /* 1 = apply at this start */
    int8_t needs[NG_PATCH_MAX];     /* index of a patch that must be in (applied or already) first, -1 = none */
    const char *note[NG_PATCH_MAX]; /* why it is wanted, or why not although asked for (then it shows as refused) */
    char summary[256];              /* one line: console, upscaler, graphics */
};

/* A setting that turns optional patches on, one patch per value (games/<name>/patches.c): the switch at `offset` with
 * value `value` wants the optional patch `id`. The setting decides its patches when settings.txt has a line for it or
 * its value is not 0; else the older lines patch_<id>=1 of its patches still decide (loader/patch.c) */
struct ng_patch_switch {
    const char *name;   /* the switch, as in settings.txt */
    uint16_t offset;    /* of the switch in struct ng_cfg */
    int32_t value;
    const char *id;
};

/* An optional or built-in patch that may go in and out while the game runs (loader/patch.c ng_patch_live), wanted as at
 * the start: by the switch at `offset` holding `value`. Never in while a patch whose id begins with `apart` is in (NULL =
 * none): the change waits for the next start then. Only patches whose every line keeps the game's instruction starts
 * both ways, or whose added starts nothing reaches, and whose code runs again at each use: the game's table says how
 * for each one (games/<name>/patches.c live) */
struct ng_patch_live {
    const char *name;   /* the switch, as in settings.txt */
    uint16_t offset;    /* of the switch in struct ng_cfg */
    int32_t value;
    const char *id;
    const char *apart;
};

struct ng_patch_set {
    const char *title_id, *version; /* the same as the game's struct ng_game */
    const struct ng_patch_def *patch;
    unsigned count;
    void (*rules)(const struct ng_patch_set *set, const struct ng_patch_env *env, struct ng_patch_plan *plan);

    /* optional patches: each one only by its own line patch_<id>=1 in settings.txt (loader/patch.c), checked and
     * applied as the table's; a patch some other one needs (`need`) has no line of its own, it comes with that one */
    const struct ng_patch_def *opt;
    unsigned opt_count;
    const struct ng_patch_need *need;
    unsigned need_count;
    const struct ng_patch_switch *sw; /* the settings for optional patches (their rows in the game's menu) */
    unsigned sw_count;

    /* players' XML patches (the PS Patch System's format) */
    uint32_t xml_base;               /* an XML address is the offset plus this */
    const char *xml_elf;             /* the program the entries must name ("eboot.bin") */
    const struct ng_patch_keep *keep; /* besides NG's own hooks, which the loader knows from struct ng_game */
    unsigned keep_count;
    const uint32_t *blocked;          /* entries writing a byte here set what NG sets itself (frame rate, sizes) */
    unsigned blocked_count;
    const char *blocked_why;
    uint32_t crash_at, crash_bytes;   /* entries touching this are known to crash the game with frame generation */
    const char *crash_why;
    /* the game's code is this version's: FNV-1a 64 of each piece, as the game ships it */
    const struct ng_patch_keep *print;
    const uint64_t *print_sum;
    unsigned print_count;

    /* Read only, for status.txt (loader/patch.c ng_patch_watch): one line "<key>=..." about the game's state the patches
     * change, through env's reads (pid, base, rd, cfg). result[i]: patch i at this start, 0 not written, 1 applied,
     * 2 already in place, 3 refused. gate not NULL: nothing is read, the line says why (another version, the game
     * ended). Returns the length written, 0 when nothing. NULL = no such line */
    int (*watch)(const struct ng_patch_set *set, const struct ng_patch_env *env, const uint8_t *result, const char *gate,
                 char *out, size_t cap);
    /* the patch of the table written also at a start NG otherwise leaves alone, with the switch closefix_left = 1 (the
     * game's close fix; loader/patch.c ng_patch_apply_alone). NULL = none */
    const char *alone;
    /* the patches that go in and out while the game runs, when their setting changes (struct ng_patch_live) */
    const struct ng_patch_live *live;
    unsigned live_count;
};

extern const struct ng_patch_set *const ng_patch_sets[];
extern const unsigned ng_patch_set_count;

/* index of a patch by id (the table's, then the optional table's), -1 when neither has it */
int ng_patch_find(const struct ng_patch_set *set, const char *id);

#endif
