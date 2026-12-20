/* xml.c - see xml.h. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "xml.h"

static const char *find(const char *s, const char *end, const char *needle)
{
    const size_t n = strlen(needle);
    for (; s && s + n <= end; s++)
        if (*s == needle[0] && !memcmp(s, needle, n))
            return s;
    return NULL;
}

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

void ng_xml_blank_comments(char *buf, size_t len)
{
    char *const end = buf + len;
    for (char *s = buf; (s = (char *)find(s, end, "<!--")) != NULL;) {
        const char *const close = find(s + 4, end, "-->");
        char *const to = close ? (char *)close + 3 : end;
        for (; s < to; s++)
            if (*s != '\n') /* the lines stay lines */
                *s = ' ';
    }
}

/* the '>' that ends a tag; quotes respected, an attribute may hold '>' */
static const char *tag_end(const char *s, const char *end)
{
    char q = 0;
    for (; s < end; s++) {
        if (q) {
            if (*s == q)
                q = 0;
        } else if (*s == '"' || *s == '\'')
            q = *s;
        else if (*s == '>')
            return s;
    }
    return NULL;
}

/* the next "<name" that is a whole tag name */
static const char *find_tag(const char *s, const char *end, const char *name)
{
    const size_t n = strlen(name);
    while ((s = find(s, end, name)) != NULL) {
        const char c = s + n < end ? s[n] : 0;
        if (space(c) || c == '>' || c == '/')
            return s;
        s += n;
    }
    return NULL;
}

/* an attribute's raw text in [tag, end): 1 found, 0 not there (or a list this reader does not understand) */
static int attr_raw(const char *tag, const char *end, const char *name, const char **vs, const char **ve)
{
    const size_t n = strlen(name);
    const char *s = tag;
    while (s < end && !space(*s))
        s++;
    while (s < end) {
        while (s < end && (space(*s) || *s == '/'))
            s++;
        const char *ns = s;
        while (s < end && !space(*s) && *s != '=' && *s != '>' && *s != '/')
            s++;
        const char *ne = s;
        while (s < end && space(*s))
            s++;
        if (s >= end || *s != '=')
            return 0;
        s++;
        while (s < end && space(*s))
            s++;
        if (s >= end || (*s != '"' && *s != '\''))
            return 0;
        const char q = *s++;
        const char *v0 = s;
        while (s < end && *s != q)
            s++;
        if (s >= end)
            return 0;
        if ((size_t)(ne - ns) == n && !memcmp(ns, name, n)) {
            *vs = v0, *ve = s;
            return 1;
        }
        s++;
    }
    return 0;
}

/* the text with the XML escapes decoded (past ASCII: '?'); the length, or (size_t)-1 when it does not fit */
static size_t unescape(const char *s, const char *e, char *out, size_t cap)
{
    size_t o = 0;
    while (s < e) {
        char c = *s++;
        if (c == '&') {
            const char *semi = s;
            while (semi < e && semi - s < 10 && *semi != ';')
                semi++;
            if (semi < e && *semi == ';') {
                const size_t k = (size_t)(semi - s);
                long cp = -1;
                if (k == 3 && !memcmp(s, "amp", 3))
                    cp = '&';
                else if (k == 2 && !memcmp(s, "lt", 2))
                    cp = '<';
                else if (k == 2 && !memcmp(s, "gt", 2))
                    cp = '>';
                else if (k == 4 && !memcmp(s, "quot", 4))
                    cp = '"';
                else if (k == 4 && !memcmp(s, "apos", 4))
                    cp = '\'';
                else if (k >= 2 && s[0] == '#') {
                    char num[12];
                    memcpy(num, s + 1, k - 1);
                    num[k - 1] = 0;
                    char *ep = NULL;
                    cp = (num[0] == 'x' || num[0] == 'X') ? strtol(num + 1, &ep, 16) : strtol(num, &ep, 10);
                    if (!ep || *ep)
                        cp = -1;
                    else if (cp < 1 || cp > 0x7f)
                        cp = '?';
                }
                if (cp >= 0) {
                    c = (char)cp;
                    s = semi + 1;
                }
            }
        }
        if (o + 1 >= cap)
            return (size_t)-1;
        out[o++] = c;
    }
    if (cap)
        out[o] = 0;
    return o;
}

/* an attribute, decoded, cut to fit; "" when missing */
static void attr_text(const char *tag, const char *end, const char *name, char *out, size_t cap)
{
    const char *vs, *ve;
    out[0] = 0;
    if (!attr_raw(tag, end, name, &vs, &ve))
        return;
    while (vs < ve && unescape(vs, ve, out, cap) == (size_t)-1)
        ve--;
}

int ng_xml_title(const char *buf, size_t len, const char *tid)
{
    const char *end = buf + len;
    const char *t = find_tag(buf, end, "<TitleID");
    if (!t)
        return -1;
    const char *te = find(t, end, "</TitleID>");
    if (!te)
        te = end;
    for (const char *s = t; (s = find_tag(s, te, "<ID")) != NULL;) {
        const char *v = tag_end(s, te);
        if (!v)
            break;
        v++;
        const char *ve = find(v, te, "</ID>");
        if (!ve)
            break;
        while (v < ve && space(*v))
            v++;
        while (ve > v && space(ve[-1]))
            ve--;
        if ((size_t)(ve - v) == strlen(tid) && !memcmp(v, tid, (size_t)(ve - v)))
            return 1;
        s = ve;
    }
    return 0;
}

static uint32_t fnv32(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* a number with nothing but spaces around it: 0x.. hex, else decimal, a leading '-' allowed */
static int number(const char *s, const char *e, uint64_t *v)
{
    char tmp[40];
    while (s < e && space(*s))
        s++;
    while (e > s && space(e[-1]))
        e--;
    if (s >= e || (size_t)(e - s) >= sizeof tmp)
        return 0;
    memcpy(tmp, s, (size_t)(e - s));
    tmp[e - s] = 0;
    /* the base by the 0x alone, not strtoull's base 0: that one reads a leading 0 as octal ("010" as 8, and "08" as
     * no number at all) */
    const char *const digits = tmp + (tmp[0] == '-' || tmp[0] == '+');
    const int base = digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X') ? 16 : 10;
    char *ep = NULL;
    *v = tmp[0] == '-' ? (uint64_t)strtoll(tmp, &ep, base) : (uint64_t)strtoull(tmp, &ep, base);
    return ep && ep != tmp && *ep == 0;
}

/* the next <Line> in [*pos, end) */
static int next_line(const char *buf, size_t end, size_t *pos, struct ng_xml_line *l, char *why, size_t cap)
{
    const char *e = buf + end;
    const char *t = find_tag(buf + *pos, e, "<Line");
    if (!t)
        return NG_XML_NONE;
    const char *te = tag_end(t, e);
    if (!te) {
        *pos = end;
        snprintf(why, cap, "a <Line> tag is not closed");
        return NG_XML_BAD;
    }
    *pos = (size_t)(te + 1 - buf);
    memset(l->type, 0, sizeof l->type);
    l->addr = 0, l->len = 0;
    const char *ts, *tse, *as, *ase, *vs, *vse;
    if (!attr_raw(t, te, "Type", &ts, &tse) || !attr_raw(t, te, "Address", &as, &ase) || !attr_raw(t, te, "Value", &vs, &vse)) {
        snprintf(why, cap, "a line without Type, Address or Value");
        return NG_XML_BAD;
    }
    const size_t tl = (size_t)(tse - ts) < sizeof l->type - 1 ? (size_t)(tse - ts) : sizeof l->type - 1;
    memcpy(l->type, ts, tl);
    uint64_t a = 0;
    if (!number(as, ase, &a) || a > 0xffffffffull) {
        snprintf(why, cap, "a line's address is not a number");
        return NG_XML_BAD;
    }
    l->addr = (uint32_t)a;
    if (!strcasecmp(l->type, "bytes")) {
        int hi = -1;
        for (const char *s = vs; s < vse; s++) {
            if (space(*s))
                continue;
            if (s + 1 < vse && s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && l->len == 0 && hi < 0) {
                s++; /* an optional 0x in front */
                continue;
            }
            const int d = hex(*s);
            if (d < 0) {
                snprintf(why, cap, "a bytes line's value is not hex");
                return NG_XML_BAD;
            }
            if (hi < 0)
                hi = d;
            else {
                if (l->len >= NG_XML_LINE) {
                    snprintf(why, cap, "a line longer than %d bytes", NG_XML_LINE);
                    return NG_XML_BAD;
                }
                l->bytes[l->len++] = (uint8_t)(hi << 4 | d);
                hi = -1;
            }
        }
        if (hi >= 0 || !l->len) {
            snprintf(why, cap, "a bytes line with an odd or empty value");
            return NG_XML_BAD;
        }
        return NG_XML_OK;
    }
    if (!strncasecmp(l->type, "bytes", 5)) {
        const int bits = atoi(l->type + 5);
        uint64_t v = 0;
        if (bits != 8 && bits != 16 && bits != 32 && bits != 64) {
            snprintf(why, cap, "line type %s", l->type);
            return NG_XML_UNSUPPORTED;
        }
        if (!number(vs, vse, &v)) {
            snprintf(why, cap, "a %s line's value is not a number", l->type);
            return NG_XML_BAD;
        }
        /* a value wider than the line was cut to its low bytes without a word: the bytes written were not the
         * number in the file. All the bits above the line's must be 0, or the sign's (a negative value) */
        if (bits < 64 && v >> bits != 0 && (int64_t)v >> (bits - 1) != -1) {
            snprintf(why, cap, "a %s line's value does not fit %d bits", l->type, bits);
            return NG_XML_BAD;
        }
        l->len = (uint32_t)bits / 8u;
        for (uint32_t i = 0; i < l->len; i++)
            l->bytes[i] = (uint8_t)(v >> (8 * i));
        return NG_XML_OK;
    }
    if (!strcasecmp(l->type, "float32") || !strcasecmp(l->type, "float64")) {
        char tmp[64];
        const char *s = vs, *se = vse;
        while (s < se && space(*s))
            s++;
        while (se > s && space(se[-1]))
            se--;
        char *ep = NULL;
        double d = 0;
        if (s < se && (size_t)(se - s) < sizeof tmp) {
            memcpy(tmp, s, (size_t)(se - s));
            tmp[se - s] = 0;
            d = strtod(tmp, &ep);
        }
        if (!ep || *ep) {
            snprintf(why, cap, "a %s line's value is not a number", l->type);
            return NG_XML_BAD;
        }
        if (l->type[5] == '3') {
            const float f = (float)d;
            memcpy(l->bytes, &f, 4);
            l->len = 4;
        } else {
            memcpy(l->bytes, &d, 8);
            l->len = 8;
        }
        return NG_XML_OK;
    }
    if (!strcasecmp(l->type, "utf8")) {
        const size_t n = unescape(vs, vse, (char *)l->bytes, NG_XML_LINE);
        if (n == (size_t)-1 || !n) {
            snprintf(why, cap, "a utf8 line that is empty or too long");
            return NG_XML_BAD;
        }
        l->len = (uint32_t)n; /* the text as written, no terminator */
        return NG_XML_OK;
    }
    snprintf(why, cap, "line type %s", l->type);
    return NG_XML_UNSUPPORTED;
}

int ng_xml_entry_line(const struct ng_xml_entry *e, const char *buf, size_t *pos, struct ng_xml_line *l, char *why,
                      size_t why_cap)
{
    const int r = next_line(buf, e->body_end, pos, l, why, why_cap);
    if ((r != NG_XML_OK && r != NG_XML_UNSUPPORTED) || e->imagebase == NG_XML_BASE)
        return r;
    const uint64_t a = (uint64_t)l->addr + NG_XML_BASE;
    if (l->addr < e->imagebase || a - e->imagebase > 0xffffffffull) {
        snprintf(why, why_cap, "a line's address %#x is below its ImageBase %#x", l->addr, e->imagebase);
        return NG_XML_BAD;
    }
    l->addr = (uint32_t)(a - e->imagebase);
    return r;
}

int ng_xml_next_entry(const char *buf, size_t len, size_t *pos, struct ng_xml_entry *e)
{
    static struct ng_xml_line l; /* 4 KiB: not on the stack */
    const char *end = buf + len;
    const char *t = find_tag(buf + *pos, end, "<Metadata");
    if (!t)
        return 0;
    memset(e, 0, sizeof *e);
    const char *te = tag_end(t, end);
    if (!te) {
        *pos = len;
        snprintf(e->why, sizeof e->why, "a <Metadata> tag is not closed");
        e->bad = 1;
        return 1;
    }
    attr_text(t, te, "Name", e->name, sizeof e->name);
    attr_text(t, te, "Note", e->note, sizeof e->note);
    attr_text(t, te, "AppVer", e->appver, sizeof e->appver);
    attr_text(t, te, "AppElf", e->appelf, sizeof e->appelf);
    if (!e->name[0])
        snprintf(e->name, sizeof e->name, "(no name)");
    e->imagebase = NG_XML_BASE;
    const char *bs, *bse;
    uint64_t v = 0;
    if (attr_raw(t, te, "ImageBase", &bs, &bse)) {
        if (number(bs, bse, &v) && v <= 0xffffffffull)
            e->imagebase = (uint32_t)v;
        else {
            snprintf(e->why, sizeof e->why, "its ImageBase is not a number");
            e->bad = 1;
        }
    }
    e->body = e->body_end = (size_t)(te + 1 - buf);
    if (te[-1] != '/') { /* not self-closed: up to </Metadata> */
        const char *close = find(te + 1, end, "</Metadata>");
        const char *next = find_tag(te + 1, end, "<Metadata");
        if (!close || (next && next < close)) {
            snprintf(e->why, sizeof e->why, "no </Metadata> for this entry");
            e->bad = 1;
            e->body_end = (size_t)((next ? next : end) - buf);
            /* no </Metadata> in the rest of the file: no entry after this one can be whole, and each of them would
             * search the rest again (a 1 MiB file of unclosed entries held the loader for seconds) */
            *pos = close ? e->body_end : len;
        } else {
            e->body_end = (size_t)(close - buf);
            *pos = (size_t)(close + 11 - buf);
        }
    } else
        *pos = e->body;
    uint32_t h = fnv32(2166136261u, e->name, strlen(e->name) + 1);
    size_t lp = e->body;
    for (;;) {
        char why[NG_XML_WHY] = "";
        const int r = ng_xml_entry_line(e, buf, &lp, &l, why, sizeof why);
        if (r == NG_XML_NONE)
            break;
        e->lines++;
        h = fnv32(h, l.type, strlen(l.type) + 1);
        h = fnv32(h, &l.addr, 4);
        if (r == NG_XML_OK) {
            h = fnv32(h, &l.len, 4);
            h = fnv32(h, l.bytes, l.len);
        } else {
            if (r == NG_XML_UNSUPPORTED)
                e->unsupported++;
            else
                e->bad++;
            if (!e->why[0])
                snprintf(e->why, sizeof e->why, "%s", why);
        }
    }
    e->id = h;
    return 1;
}
