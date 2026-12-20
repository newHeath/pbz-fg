/* ng_switch.h - the settings struct and its table, both made from switches/switches.def.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Read a switch with NG_SW(cfg, name). In the release build a DEBUG switch is its default as a constant, so
 * code such as `if (NG_SW(cfg, debug_view))` is removed by the compiler together with everything behind it.
 */
#ifndef NG_SWITCH_H
#define NG_SWITCH_H

#include <stdint.h>

enum ng_switch_class { NG_USER, NG_TUNE, NG_DEBUG };

/* every switch has a field in every build, so the struct layout is the same for loader, core and generators */
struct ng_cfg {
#define NG_SWITCH(name, cls, def, min, max, shader, text) int32_t name;
#include "../switches/switches.def"
#undef NG_SWITCH
};

/* compile-time defaults, usable as constants */
enum {
#define NG_SWITCH(name, cls, def, min, max, shader, text) NG_DEF_##name = (def),
#include "../switches/switches.def"
#undef NG_SWITCH
};

#define NG_CLS_USER(name)  ((cfg_)->name)
#define NG_CLS_TUNE(name)  ((cfg_)->name)
#ifdef NG_DEBUG_BUILD
#define NG_CLS_DEBUG(name) ((cfg_)->name)
#else
#define NG_CLS_DEBUG(name) ((void)(cfg_), NG_DEF_##name)
#endif

/* one inline reader per switch: ng_sw_<name>(cfg) */
#define NG_SWITCH(name, cls, def, min, max, shader, text) \
    static inline int32_t ng_sw_##name(const struct ng_cfg *cfg_) { return NG_CLS_##cls(name); }
#include "../switches/switches.def"
#undef NG_SWITCH

#define NG_SW(cfg, name) ng_sw_##name(cfg)

struct ng_switch_row {
    const char *name;
    uint8_t cls;      /* enum ng_switch_class */
    uint8_t shader;   /* 1 = also sent to the shaders */
    uint16_t offset;  /* of the field in struct ng_cfg */
    int32_t def, min, max;
#ifdef NG_SWITCH_TEXT /* the loader wants the text; the in-game core does not carry it */
    const char *text;
#endif
};

extern const struct ng_switch_row ng_switch_table[];
extern const unsigned ng_switch_count;

void ng_cfg_defaults(struct ng_cfg *cfg);

/* Set one switch by name from text. Returns 0, or -1 unknown name, -2 not a number, -3 out of range.
 * In the release build a DEBUG switch is unknown. */
int ng_cfg_set(struct ng_cfg *cfg, const char *name, unsigned name_len, const char *value, unsigned value_len);

/* Parse a whole settings text ("name=value" lines, '#' starts a comment). Unknown or bad lines are skipped and
 * counted. Returns the number of lines skipped. A missing switch keeps the value cfg already has. */
int ng_cfg_parse(struct ng_cfg *cfg, const char *text, unsigned len);

/* A player's XML entry on or off, ps5-mvfg's xml-<id> switch: the line xml_<id>=0 or 1, <id> the entry's 8 hex digits
 * (loader/xml.h: FNV-1a of its name and lines). Not a switch: loader/patch.c reads these lines, ng_cfg_parse does not
 * count them as skipped. Returns 0 or 1 (*id set, may be NULL), or -1 when the line is no such choice */
int ng_cfg_xml_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, uint32_t *id);

/* Every such choice of a settings text, the last line of an id winning: at most cap. Returns how many */
unsigned ng_cfg_xml_choices(const char *text, unsigned len, uint32_t *id, uint8_t *on, unsigned cap);

/* An optional built-in game patch on or off: the line patch_<id>=0 or 1, <id> the patch's id (1 to NG_CFG_PATCH_ID - 1
 * of a-z, 0-9 and '-'; common/ng_patch.h, docs/PATCHES.md). Not a switch: loader/patch.c reads these lines, ng_cfg_parse
 * does not count them as skipped. Returns 0 or 1 (*id and *id_len set, may be NULL), or -1 when the line is no such choice */
#define NG_CFG_PATCH_ID 48
int ng_cfg_patch_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, const char **id,
                       unsigned *id_len);

/* Every such choice of a settings text (the id with its 0 at the end), the last line of an id winning: at most cap.
 * Returns how many */
unsigned ng_cfg_patch_choices(const char *text, unsigned len, char (*id)[NG_CFG_PATCH_ID], uint8_t *on, unsigned cap);

/* A row of FGNG Graphics NG keeps over a restart (loader/gametab.c gfx_*): the line gfx_<name>=<word>, <name> 1 to
 * NG_CFG_GFX_NAME - 1 of a-z, 0-9 and '_', <word> a decimal of 0 to 0xFFFFFFFF (a float row's bits). Not a switch:
 * ng_cfg_parse does not count it as skipped. Returns 0 (*word set, may be NULL), or -1 when the line is no such row */
#define NG_CFG_GFX_NAME 48
int ng_cfg_gfx_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, uint32_t *word);

/* The word of the line gfx_<name> in a settings text, the last such line winning. Returns 1 (*word set) or 0 = none */
int ng_cfg_gfx_value(const char *text, unsigned len, const char *name, uint32_t *word);

/* Write the settings as text. Returns the length written (without the final 0), or -1 if it does not fit. */
int ng_cfg_print(const struct ng_cfg *cfg, char *out, unsigned cap);

/* Fill the per-frame shader block: the value of every switch marked shader=1, in table order (the release build
 * leaves DEBUG switches out, as tools/gen_switches.py does). Returns the count written, or -1 if cap is too small. */
int ng_cfg_shader_block(const struct ng_cfg *cfg, int32_t *out, unsigned cap);

#endif
