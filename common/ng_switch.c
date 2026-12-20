/* ng_switch.c - settings table, defaults, parser and printer. No allocation, no libc beyond nothing at all:
 * the same file is built for the loader, the in-game core and the host tests.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "ng_switch.h"

#include <stddef.h>

#ifdef NG_SWITCH_TEXT
#define NG_ROW_TEXT(text) , text
#else
#define NG_ROW_TEXT(text)
#endif

/* The release build has no row for a DEBUG switch: not its name, not its text. The field stays in struct ng_cfg,
 * so the layout is the same in both builds. */
#define NG_ROW(name, cls, def, min, max, shader, text) \
    { #name, NG_##cls, shader, (uint16_t)offsetof(struct ng_cfg, name), def, min, max NG_ROW_TEXT(text) },
#define NG_ROW_USER NG_ROW
#define NG_ROW_TUNE NG_ROW
#ifdef NG_DEBUG_BUILD
#define NG_ROW_DEBUG NG_ROW
#else
#define NG_ROW_DEBUG(name, cls, def, min, max, shader, text)
#endif

const struct ng_switch_row ng_switch_table[] = {
#define NG_SWITCH(name, cls, def, min, max, shader, text) NG_ROW_##cls(name, cls, def, min, max, shader, text)
#include "../switches/switches.def"
#undef NG_SWITCH
};
const unsigned ng_switch_count = sizeof ng_switch_table / sizeof ng_switch_table[0];

/* the table is checked when it is compiled: a default outside its own limits does not build */
#define NG_SWITCH(name, cls, def, min, max, shader, text) \
    _Static_assert((min) <= (def) && (def) <= (max), "switch " #name ": default outside min..max");
#include "../switches/switches.def"
#undef NG_SWITCH

static int32_t *field(struct ng_cfg *cfg, const struct ng_switch_row *row)
{
    return (int32_t *)((char *)cfg + row->offset);
}

void ng_cfg_defaults(struct ng_cfg *cfg)
{
    /* every field, also the DEBUG ones that have no table row in the release build */
#define NG_SWITCH(name, cls, def, min, max, shader, text) cfg->name = (def);
#include "../switches/switches.def"
#undef NG_SWITCH
}

static int name_is_prefix(const char *name, const char *prefix)
{
    for (; *prefix; prefix++, name++)
        if (*name != *prefix)
            return 0;
    return 1;
}

static int name_is(const char *row_name, const char *name, unsigned len)
{
    unsigned i = 0;
    for (; i < len; i++)
        if (row_name[i] == 0 || row_name[i] != name[i])
            return 0;
    return row_name[i] == 0;
}

int ng_cfg_set(struct ng_cfg *cfg, const char *name, unsigned name_len, const char *value, unsigned value_len)
{
    for (unsigned i = 0; i < ng_switch_count; i++) {
        const struct ng_switch_row *row = &ng_switch_table[i];
        if (!name_is(row->name, name, name_len))
            continue;
        unsigned p = 0;
        int neg = 0;
        if (p < value_len && (value[p] == '-' || value[p] == '+'))
            neg = value[p++] == '-';
        if (p == value_len)
            return -2;
        int64_t v = 0;
        for (; p < value_len; p++) {
            if (value[p] < '0' || value[p] > '9')
                return -2;
            v = v * 10 + (value[p] - '0');
            if (v > 0x7fffffffLL)
                return -3;
        }
        if (neg)
            v = -v;
        if (v < row->min || v > row->max)
            return -3;
        *field(cfg, row) = (int32_t)v;
        return 0;
    }
    return -1;
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

int ng_cfg_xml_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, uint32_t *id)
{
    if (name_len != 12 || !name_is_prefix(name, "xml_"))
        return -1;
    uint32_t v = 0;
    for (unsigned i = 4; i < 12; i++) {
        const char c = name[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
            return -1;
        v = v << 4 | (uint32_t)d;
    }
    if (value_len != 1 || (value[0] != '0' && value[0] != '1'))
        return -1;
    if (id)
        *id = v;
    return value[0] - '0';
}

int ng_cfg_patch_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, const char **id,
                       unsigned *id_len)
{
    if (name_len <= 6 || name_len - 6 >= NG_CFG_PATCH_ID || !name_is_prefix(name, "patch_"))
        return -1;
    for (unsigned i = 6; i < name_len; i++) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return -1;
    }
    if (value_len != 1 || (value[0] != '0' && value[0] != '1'))
        return -1;
    if (id)
        *id = name + 6;
    if (id_len)
        *id_len = name_len - 6;
    return value[0] - '0';
}

int ng_cfg_gfx_entry(const char *name, unsigned name_len, const char *value, unsigned value_len, uint32_t *word)
{
    if (name_len <= 4 || name_len - 4 >= NG_CFG_GFX_NAME || !name_is_prefix(name, "gfx_") || !value_len || value_len > 10)
        return -1;
    for (unsigned i = 4; i < name_len; i++) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return -1;
    }
    uint64_t v = 0;
    for (unsigned i = 0; i < value_len; i++) {
        if (value[i] < '0' || value[i] > '9')
            return -1;
        v = v * 10 + (uint64_t)(value[i] - '0');
    }
    if (v > 0xFFFFFFFFu)
        return -1;
    if (word)
        *word = (uint32_t)v;
    return 0;
}

/* every "name = value" line of a settings text, trimmed, a comment cut off: fn(name, value). Returns the lines with
 * text but no '=' */
static int each_line(const char *text, unsigned len, int (*fn)(void *arg, const char *name, unsigned name_len,
                                                               const char *value, unsigned value_len), void *arg)
{
    int skipped = 0;
    unsigned p = 0;
    while (p < len) {
        unsigned start = p;
        while (p < len && text[p] != '\n')
            p++;
        unsigned end = p;
        if (p < len)
            p++;
        for (unsigned i = start; i < end; i++) /* a comment ends the line */
            if (text[i] == '#') {
                end = i;
                break;
            }
        while (start < end && is_space(text[start]))
            start++;
        while (end > start && is_space(text[end - 1]))
            end--;
        if (start == end)
            continue;
        unsigned eq = start;
        while (eq < end && text[eq] != '=')
            eq++;
        if (eq == end) {
            skipped++;
            continue;
        }
        unsigned name_end = eq, value_start = eq + 1;
        while (name_end > start && is_space(text[name_end - 1]))
            name_end--;
        while (value_start < end && is_space(text[value_start]))
            value_start++;
        skipped += fn(arg, text + start, name_end - start, text + value_start, end - value_start);
    }
    return skipped;
}

static int parse_one(void *arg, const char *name, unsigned name_len, const char *value, unsigned value_len)
{
    if (ng_cfg_set(arg, name, name_len, value, value_len) == 0)
        return 0;
    /* read by the loader (loader/patch.c) */
    return ng_cfg_xml_entry(name, name_len, value, value_len, NULL) < 0 &&
           ng_cfg_patch_entry(name, name_len, value, value_len, NULL, NULL) < 0 &&
           ng_cfg_gfx_entry(name, name_len, value, value_len, NULL) < 0;
}

int ng_cfg_parse(struct ng_cfg *cfg, const char *text, unsigned len)
{
    return each_line(text, len, parse_one, cfg);
}

struct choices {
    uint32_t *id;
    uint8_t *on;
    unsigned cap, n;
};

static int choice_one(void *arg, const char *name, unsigned name_len, const char *value, unsigned value_len)
{
    struct choices *c = arg;
    uint32_t id;
    const int on = ng_cfg_xml_entry(name, name_len, value, value_len, &id);
    if (on < 0)
        return 0;
    unsigned k = 0;
    while (k < c->n && c->id[k] != id)
        k++;
    if (k == c->n) {
        if (c->n == c->cap)
            return 0;
        c->id[c->n++] = id;
    }
    c->on[k] = (uint8_t)on; /* the last line of an id wins, as for a switch */
    return 0;
}

unsigned ng_cfg_xml_choices(const char *text, unsigned len, uint32_t *id, uint8_t *on, unsigned cap)
{
    struct choices c = { id, on, cap, 0 };
    each_line(text, len, choice_one, &c);
    return c.n;
}

struct patch_choices {
    char (*id)[NG_CFG_PATCH_ID];
    uint8_t *on;
    unsigned cap, n;
};

static int patch_choice_one(void *arg, const char *name, unsigned name_len, const char *value, unsigned value_len)
{
    struct patch_choices *c = arg;
    const char *id;
    unsigned id_len;
    const int on = ng_cfg_patch_entry(name, name_len, value, value_len, &id, &id_len);
    if (on < 0)
        return 0;
    unsigned k = 0;
    while (k < c->n && !(name_is(c->id[k], id, id_len)))
        k++;
    if (k == c->n) {
        if (c->n == c->cap)
            return 0;
        for (unsigned i = 0; i < id_len; i++)
            c->id[c->n][i] = id[i];
        c->id[c->n][id_len] = 0;
        c->n++;
    }
    c->on[k] = (uint8_t)on; /* the last line of an id wins, as for a switch */
    return 0;
}

unsigned ng_cfg_patch_choices(const char *text, unsigned len, char (*id)[NG_CFG_PATCH_ID], uint8_t *on, unsigned cap)
{
    struct patch_choices c = { id, on, cap, 0 };
    each_line(text, len, patch_choice_one, &c);
    return c.n;
}

struct gfx_find {
    const char *name;
    unsigned len;
    int found;
    uint32_t word;
};

static int gfx_one(void *arg, const char *name, unsigned name_len, const char *value, unsigned value_len)
{
    struct gfx_find *f = arg;
    uint32_t w;
    if (name_len == f->len + 4 && name_is(f->name, name + 4, name_len - 4) &&
        ng_cfg_gfx_entry(name, name_len, value, value_len, &w) == 0)
        f->found = 1, f->word = w; /* the last line wins, as for a switch */
    return 0;
}

int ng_cfg_gfx_value(const char *text, unsigned len, const char *name, uint32_t *word)
{
    struct gfx_find f = { name, 0, 0, 0 };
    while (name[f.len])
        f.len++;
    each_line(text, len, gfx_one, &f);
    if (f.found)
        *word = f.word;
    return f.found;
}

int ng_cfg_print(const struct ng_cfg *cfg, char *out, unsigned cap)
{
    unsigned n = 0;
    for (unsigned i = 0; i < ng_switch_count; i++) {
        const struct ng_switch_row *row = &ng_switch_table[i];
        for (const char *s = row->name; *s; s++) {
            if (n + 1 >= cap)
                return -1;
            out[n++] = *s;
        }
        int64_t v = *(const int32_t *)((const char *)cfg + row->offset);
        char digits[12];
        unsigned d = 0;
        int neg = v < 0;
        if (neg)
            v = -v;
        do {
            digits[d++] = (char)('0' + v % 10);
            v /= 10;
        } while (v);
        if (n + 1 + (unsigned)neg + d + 1 >= cap)
            return -1;
        out[n++] = '=';
        if (neg)
            out[n++] = '-';
        while (d)
            out[n++] = digits[--d];
        out[n++] = '\n';
    }
    if (n >= cap)
        return -1;
    out[n] = 0;
    return (int)n;
}

int ng_cfg_shader_block(const struct ng_cfg *cfg, int32_t *out, unsigned cap)
{
    unsigned n = 0;
    for (unsigned i = 0; i < ng_switch_count; i++) {
        const struct ng_switch_row *row = &ng_switch_table[i];
        if (!row->shader)
            continue;
        if (n >= cap)
            return -1;
        out[n++] = *(const int32_t *)((const char *)cfg + row->offset);
    }
    return (int)n;
}
