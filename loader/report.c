/* report.c - the report bundle (what a tester sends back), the sensor history and the heat warning.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader writes /data/ps5-fg-ng/report.zip by itself while the setting report (the menu's Write Report) is On, its
 * default: at the end of every start NG went into, and of a start that was refused or went wrong (loader/main.c,
 * loader/life.c ng_life_report_due), so a tester has the bundle of the game with the problem without having asked for
 * it first. Asked for: Write Report turned On (loader/extras.c), or the file /data/ps5-fg-ng/report (also while Write
 * Report is Off). report.txt's third line says which ("asked: ..."); the one before is kept as report-prev.zip, except
 * that a bundle of a start that went well does not push a problem's or an asked-for bundle out of it (kind_of below;
 * report.h ng_report_write). ps5-mvfg's report.zip (one/report.inc, by
 * Sword) is the model: report.txt first (the date, the versions, the console, the settings, the players' XML patch
 * files by name and size, what is in the bundle and what was left out), then the logs and settings.txt. NG's
 * bundle takes NG's own files only, by name, never a whole folder:
 *   report.txt     as above, with the caller's lines (console, game profile, preset, hitches, heat)
 *   status.txt     settings.txt  patches.txt  hitches.txt  hitches-prev.txt  debug.txt (debug build)
 *   status-prev.txt  the status of the game before (loader/life.c), its state and why also at the head of report.txt
 *   blackbox.txt   blackbox-prev.txt  the loader's black box (loader/blackbox.h): each start's steps, the game's close
 *   sensors.txt    the sensor samples of the last minutes, from the loader's memory
 *   timeline.txt   one line a minute of the last game (loader/timeline.c), from the loader's memory
 * No personal data: no account or user name, no user id, no IP address, no console id. ps5-mvfg's bundle has none
 * either (its loader log is the only free text it takes; NG takes no such log). settings.txt goes in with its setting
 * lines only ("name=number", also behind a #): a player's own comments are free text and stay out. The players' XML
 * files are named, not bundled, as in ps5-mvfg.
 *
 * The zip is written here: every file stored as it is, with its CRC-32 (what unzip and Python's zipfile need). It is
 * written under a .tmp name first, so a failure half way leaves the last good bundle where it was.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../common/ng_switch.h"
#include "patch.h"
#include "report.h"
#include "timeline.h"

/* --- sensor history and heat --- */
static struct sample {
    long long t;
    struct ng_sensors s;
} samples[NG_REPORT_SAMPLES];
static unsigned sample_n; /* all time; the ring keeps the last NG_REPORT_SAMPLES */
static int hot_cpu = -1, hot_soc = -1;

void ng_report_sample(const struct ng_sensors *s, long long t)
{
    samples[sample_n % NG_REPORT_SAMPLES] = (struct sample){ t, *s };
    sample_n++;
    if (s->cpu_c > hot_cpu)
        hot_cpu = s->cpu_c;
    if (s->soc_c > hot_soc)
        hot_soc = s->soc_c;
}

void ng_heat_begin(void)
{
    hot_cpu = hot_soc = -1;
}

int ng_heat_status(char *out, size_t cap)
{
    if (!sample_n || (hot_cpu < NG_HEAT_WARN_C && hot_soc < NG_HEAT_WARN_C))
        return 0;
    const struct ng_sensors *now = &samples[(sample_n - 1) % NG_REPORT_SAMPLES].s;
    const int hot_now = now->cpu_c >= NG_HEAT_WARN_C || now->soc_c >= NG_HEAT_WARN_C;
    const int n = snprintf(out, cap,
                           "heat=warning: the console %s hot (%d C and above): now CPU %d C, SoC %d C, fan %d %%; hottest this "
                           "game CPU %d C, SoC %d C. NG changes nothing for it; a hot console may lower its clocks\n",
                           hot_now ? "runs" : "ran", NG_HEAT_WARN_C, now->cpu_c, now->soc_c, now->fan_pct, hot_cpu, hot_soc);
    return n > 0 && (size_t)n < cap ? n : 0;
}

/* --- the zip --- */
#define ZIP_MAX 16

static struct zent {
    char name[32];
    uint32_t crc, size, off;
    uint16_t time, date;
} zents[ZIP_MAX];
static unsigned zn;
static uint32_t zoff;

static uint32_t crc32(const uint8_t *p, size_t n)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1u ? 0xedb88320u ^ c >> 1 : c >> 1;
            table[i] = c;
        }
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++)
        c = table[(c ^ p[i]) & 0xffu] ^ c >> 8;
    return ~c;
}

static uint8_t *le(uint8_t *p, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        *p++ = (uint8_t)(v >> 8 * i);
    return p;
}

static int all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n) {
        const ssize_t k = write(fd, p, n);
        if (k <= 0)
            return -1;
        p += k, n -= (size_t)k;
    }
    return 0;
}

/* a time as the zip keeps it: 2-second steps from 1980, the console's clock taken as UTC */
static void dos_time(time_t t, uint16_t *tm_out, uint16_t *date_out)
{
    struct tm tm;
    if (!gmtime_r(&t, &tm) || tm.tm_year < 80) {
        *tm_out = 0, *date_out = 1 << 5 | 1;
        return;
    }
    *tm_out = (uint16_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    *date_out = (uint16_t)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
}

static int zip_add(int fd, const char *name, const uint8_t *data, uint32_t len, time_t mtime)
{
    if (zn >= ZIP_MAX || strlen(name) >= sizeof zents[0].name)
        return -1;
    struct zent *z = &zents[zn];
    snprintf(z->name, sizeof z->name, "%s", name);
    z->crc = crc32(data, len), z->size = len, z->off = zoff;
    dos_time(mtime, &z->time, &z->date);
    const uint32_t nl = (uint32_t)strlen(z->name);
    uint8_t h[30], *p = h;
    p = le(p, 0x04034b50u, 4); /* a file's own header */
    p = le(p, 10, 2);          /* version 1.0 is enough: stored */
    p = le(p, 0, 2);           /* flags */
    p = le(p, 0, 2);           /* stored, not compressed */
    p = le(p, z->time, 2);
    p = le(p, z->date, 2);
    p = le(p, z->crc, 4);
    p = le(p, len, 4);
    p = le(p, len, 4);
    p = le(p, nl, 2);
    le(p, 0, 2);
    if (all(fd, h, sizeof h) || all(fd, z->name, nl) || all(fd, data, len))
        return -1;
    zoff += (uint32_t)sizeof h + nl + len;
    zn++;
    return 0;
}

static int zip_end(int fd)
{
    const uint32_t dir_at = zoff;
    uint32_t dir_len = 0;
    for (unsigned i = 0; i < zn; i++) {
        const struct zent *z = &zents[i];
        const uint32_t nl = (uint32_t)strlen(z->name);
        uint8_t h[46], *p = h;
        p = le(p, 0x02014b50u, 4); /* the directory's record of the file */
        p = le(p, 20, 2);          /* made by: 2.0 */
        p = le(p, 10, 2);
        p = le(p, 0, 2);
        p = le(p, 0, 2);
        p = le(p, z->time, 2);
        p = le(p, z->date, 2);
        p = le(p, z->crc, 4);
        p = le(p, z->size, 4);
        p = le(p, z->size, 4);
        p = le(p, nl, 2);
        p = le(p, 0, 2);  /* extra */
        p = le(p, 0, 2);  /* comment */
        p = le(p, 0, 2);  /* disk */
        p = le(p, 0, 2);  /* internal attributes */
        p = le(p, 0, 4);  /* external attributes */
        le(p, z->off, 4);
        if (all(fd, h, sizeof h) || all(fd, z->name, nl))
            return -1;
        dir_len += (uint32_t)sizeof h + nl;
    }
    uint8_t e[22], *p = e;
    p = le(p, 0x06054b50u, 4); /* the end record */
    p = le(p, 0, 2);
    p = le(p, 0, 2);
    p = le(p, zn, 2);
    p = le(p, zn, 2);
    p = le(p, dir_len, 4);
    p = le(p, dir_at, 4);
    le(p, 0, 2);
    return all(fd, e, sizeof e);
}

/* --- report.txt --- */
static char txt[64 << 10];
static size_t txt_n;

static void add(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void add(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(txt + txt_n, sizeof txt - txt_n, fmt, ap);
    va_end(ap);
    if (k > 0)
        txt_n = (size_t)k < sizeof txt - txt_n ? txt_n + (size_t)k : sizeof txt - 1; /* full: cut */
}

static void stamp(time_t t, char *s, size_t cap)
{
    struct tm tm;
    if (!gmtime_r(&t, &tm) || !strftime(s, cap, "%Y-%m-%d %H:%M:%S", &tm))
        snprintf(s, cap, "?");
}

/* a file into memory: at most its last NG_REPORT_MAX_FILE bytes. NULL when it is not there */
static uint8_t *slurp(const char *path, uint32_t *len, int *cut, time_t *mtime)
{
    struct stat st;
    *len = 0, *cut = 0;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) /* regular files only: never through a link */
        return NULL;
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    off_t from = 0;
    if (st.st_size > (off_t)NG_REPORT_MAX_FILE)
        from = st.st_size - (off_t)NG_REPORT_MAX_FILE, *cut = 1;
    const size_t want = (size_t)(st.st_size - from);
    uint8_t *buf = malloc(want ? want : 1);
    size_t n = 0;
    if (buf && lseek(fd, from, SEEK_SET) == from)
        for (ssize_t k; n < want && (k = read(fd, buf + n, want - n)) > 0;)
            n += (size_t)k;
    close(fd);
    *len = (uint32_t)n, *mtime = st.st_mtime;
    return buf;
}

/* settings.txt without free text: only lines "name=number" (blanks allowed, also behind a #) stay, each as written:
 * a last line without a line end gets none, so the text never grows past the *len bytes d holds. Returns the lines
 * left out */
static unsigned settings_lines_only(uint8_t *d, uint32_t *len)
{
    uint32_t o = 0;
    unsigned dropped = 0;
    for (uint32_t i = 0; i < *len;) {
        uint32_t e = i;
        while (e < *len && d[e] != '\n')
            e++;
        uint32_t p = i;
#define BLANKS() while (p < e && (d[p] == ' ' || d[p] == '\t' || d[p] == '\r')) p++
        BLANKS();
        if (p < e && d[p] == '#')
            p++;
        BLANKS();
        const uint32_t name = p;
        /* '-' too: a built-in patch's line is patch_<id>, and its id has one (patch_fov-110, common/ng_switch.c
         * ng_cfg_patch_entry). The value is still a number, so no free text comes in with it */
        while (p < e && ((d[p] >= 'a' && d[p] <= 'z') || (d[p] >= '0' && d[p] <= '9') || d[p] == '_' || d[p] == '-'))
            p++;
        int ok = p > name;
        BLANKS();
        ok = ok && p < e && d[p] == '=';
        p++;
        BLANKS();
        if (p < e && d[p] == '-')
            p++;
        const uint32_t digits = p;
        while (p < e && d[p] >= '0' && d[p] <= '9')
            p++;
        ok = ok && p > digits;
        BLANKS();
#undef BLANKS
        if (ok && p >= e) {
            const uint32_t take = e - i + (e < *len); /* with its line end, when it has one */
            memmove(d + o, d + i, take);
            o += take;
        } else if (e > i)
            dropped++;
        i = e + 1;
    }
    *len = o;
    return dropped;
}

static int by_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

/* the players' XML patch files: names and sizes, as ps5-mvfg lists them (not bundled) */
static void list_xml(const struct ng_report_in *in)
{
    struct stat st;
    int n = 0;
    add("your XML patch files:");
    if (in->psp_file && stat(in->psp_file, &st) == 0 && S_ISREG(st.st_mode)) {
        const char *base = strrchr(in->psp_file, '/');
        add(" PS Patch System %s (%lld bytes)", base ? base + 1 : in->psp_file, (long long)st.st_size), n++;
    }
    /* the files loader/patch.c reads, by its rule (ng_patch_prepare, ng_patch_keep_name): the first NG_PATCH_FILES
     * names in name order of every .xml name that does not begin with a dot, whatever order the folder lists them in */
    static char names[NG_PATCH_FILES][NG_PATCH_NAME];
    int nn = 0, over = 0, longs = 0;
    DIR *d = in->xml_dir ? opendir(in->xml_dir) : NULL;
    if (d) {
        for (struct dirent *e; (e = readdir(d)) != NULL;) {
            const size_t l = strlen(e->d_name);
            if (!ng_patch_xml_name(e->d_name, l))
                continue;
            if (l >= sizeof names[0]) { /* never read */
                longs++;
                continue;
            }
            int last = 0; /* full: the name that sorts last goes, when this one sorts before it */
            for (int i = 1; i < nn; i++)
                if (strcmp(names[i], names[last]) > 0)
                    last = i;
            if (nn < NG_PATCH_FILES)
                memcpy(names[nn++], e->d_name, l + 1);
            else if (over++, strcmp(e->d_name, names[last]) < 0)
                memcpy(names[last], e->d_name, l + 1);
        }
        closedir(d);
    }
    qsort(names, (size_t)nn, sizeof names[0], by_name);
    for (int i = 0; i < nn; i++) {
        char p[512];
        if (snprintf(p, sizeof p, "%s/%s", in->xml_dir, names[i]) >= (int)sizeof p)
            continue;
        if (stat(p, &st) == 0)
            add("%s patches/%s (%lld bytes)", n++ ? "," : "", names[i], (long long)st.st_size);
    }
    if (over)
        add("%s (%d more in patches/ not read: the loader reads the first %d by name)", n ? "" : " none", over,
            NG_PATCH_FILES);
    if (longs)
        add("%s (%d in patches/ not read: a name of %d characters or more)", n || over ? "" : " none", longs, NG_PATCH_NAME);
    add("%s\n", n || over || longs ? "" : " none");
}

/* the lines of a status file that say what ran: they head report.txt. `before`: status-prev.txt, the game before,
 * often the one that ended by itself. Its lines of the live render and of the L3+R3 effect's fix (loader/live.c:
 * whether NG's memory was under the effect's image at the end) head the report too; this game's are in the loader's
 * own head below (loader/extras.c ng_extras_report). The kept FGNG Graphics rows and what NG applied of them at the
 * start (loader/gametab.c), and the game's count of its GPU memory (loader/budget.c), are in no other part of the head */
static void status_head(const uint8_t *s, uint32_t len, int before)
{
    static const char *const keys[] = { "version=", "build=", "firmware=", "game=", "state=", "why=",
                                        "game_graphics_kept=", "gpu_budget=" };
    static const char *const keys_before[] = { "live=", "fx_fix=", "fx_memory=" };
    for (uint32_t i = 0; i < len;) {
        uint32_t e = i;
        while (e < len && s[e] != '\n')
            e++;
        int head = 0;
        for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++)
            head |= e - i >= strlen(keys[k]) && !memcmp(s + i, keys[k], strlen(keys[k]));
        for (unsigned k = 0; before && k < sizeof keys_before / sizeof keys_before[0]; k++)
            head |= e - i >= strlen(keys_before[k]) && !memcmp(s + i, keys_before[k], strlen(keys_before[k]));
        if (head)
            add("%.*s\n", (int)(e - i), (const char *)s + i);
        i = e + 1;
    }
}

static int sensors_text(char *out, size_t cap, long long now)
{
    int n = snprintf(out, cap, "# the console's sensors, one sample a second while NG ran, the last %u (-1 = the console "
                               "did not say)\n# UTC | s before the report | CPU C | SoC C | fan %% | CPU use %% | GPU MHz | "
                               "power W\n", NG_REPORT_SAMPLES);
    const unsigned kept = sample_n < NG_REPORT_SAMPLES ? sample_n : NG_REPORT_SAMPLES;
    for (unsigned i = 0; i < kept && n > 0 && (size_t)n < cap; i++) {
        const struct sample *x = &samples[(sample_n - kept + i) % NG_REPORT_SAMPLES];
        char when[32];
        stamp((time_t)x->t, when, sizeof when);
        n += snprintf(out + n, cap - (size_t)n, "%s | %lld | %d | %d | %d | %d | %d | %d\n", when, now - x->t, x->s.cpu_c,
                      x->s.soc_c, x->s.fan_pct, x->s.cpu_pct, x->s.gpu_mhz, x->s.power_w);
    }
    return n > 0 && (size_t)n < cap ? n : -1;
}

/* report.txt's third line for each kind (ng_report_write); the first two are a fixed text and the date, so the line is
 * inside the first 512 bytes of the bundle */
#define ASKED_LINE   "asked: by the player: "
#define PROBLEM_LINE "asked: by itself: "
#define ENDED_LINE   "asked: by itself at the end of a game (Write Report is On): NG found no problem in it\n"

/* what the bundle at `zip` was written for (its first entry report.txt, stored: its text from byte 40, the line
 * "asked: ..." within its first lines): NG_REPORT_NONE when there is no file. Another first entry, or an older bundle
 * without the line: NG_REPORT_ASKED, a bundle the player made (it is kept) */
static int kind_of(const char *zip)
{
    char b[513];
    const int fd = open(zip, O_RDONLY);
    if (fd < 0)
        return NG_REPORT_NONE;
    const ssize_t n = read(fd, b, 512);
    close(fd);
    if (n <= 40 || memcmp(b + 30, "report.txt", 10) != 0)
        return NG_REPORT_ASKED;
    b[n] = 0;
    return strstr(b + 40, "\n" ENDED_LINE)     ? NG_REPORT_ENDED
           : strstr(b + 40, "\n" PROBLEM_LINE) ? NG_REPORT_PROBLEM
                                               : NG_REPORT_ASKED;
}

int ng_report_turned_on(int *seen, int now, int menu_on)
{
    if (menu_on) { /* turned Off and On in the menu: asked for now. The setting may follow at the next read: not again */
        *seen = 1;
        return 1;
    }
    if (now < 0)
        return 0; /* not read: the value seen before stays */
    const int on = *seen == 0 && now == 1;
    *seen = now;
    return on;
}

/* --- the report's number and build --- */
static const char *build_said = "not known";
static unsigned number_last;
static char when_last[32];

void ng_report_build(const char *build)
{
    build_said = build && build[0] ? build : "not known";
}

/* the number of the last report this console wrote (state/report-count.txt in NG's folder), 0 = none yet */
static unsigned count_read(const char *dir)
{
    char path[256], b[16];
    snprintf(path, sizeof path, "%s/state/report-count.txt", dir);
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    const ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    return (unsigned)strtoul(b, NULL, 10);
}

static void count_keep(const char *dir, unsigned number)
{
    char path[256], b[16];
    snprintf(path, sizeof path, "%s/state", dir);
    mkdir(path, 0777);
    snprintf(path, sizeof path, "%s/state/report-count.txt", dir);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    const int n = snprintf(b, sizeof b, "%u\n", number);
    (void)!write(fd, b, (size_t)n); /* not kept: the loader's own count goes on (ng_report_write) */
    close(fd);
}

int ng_report_note(char *out, size_t cap)
{
    if (!number_last)
        return 0;
    return snprintf(out, cap, "report.zip number %u was written (%s UTC, the console's clock): /data/ps5-fg-ng/report.zip. "
                    "Send that file.", number_last, when_last);
}

unsigned ng_report_number(void)
{
    return number_last;
}

/* --- the settings in report.txt --- */
/* the menu's rows (switches/switches.def NG_MENU): their titles, and those that act only at the next game start */
enum { NG_WHEN_LIVE, NG_WHEN_START };
static const struct menu_row {
    const char *name, *label;
    int when;
} menu_rows[] = {
#undef NG_MENU
#define NG_SWITCH(name, cls, def, min, max, shader, text)
#define NG_MENU(name, label, text, values, when) { #name, label, NG_WHEN_##when },
#include "../switches/switches.def"
#undef NG_MENU
#undef NG_SWITCH
};

static const struct menu_row *menu_row(const char *name)
{
    for (unsigned i = 0; i < sizeof menu_rows / sizeof menu_rows[0]; i++)
        if (!strcmp(menu_rows[i].name, name))
            return &menu_rows[i];
    return NULL;
}

static int32_t value_of(const struct ng_cfg *cfg, const struct ng_switch_row *row)
{
    return *(const int32_t *)((const char *)cfg + row->offset);
}

int ng_report_settings(char *out, size_t cap, const struct ng_cfg *ran, const struct ng_cfg *now)
{
    const struct ng_cfg *shown = ran ? ran : now;
    struct ng_cfg def;
    ng_cfg_defaults(&def);
    size_t n = 0;
#define PUT(...) \
    do { \
        const int k_ = n < cap ? snprintf(out + n, cap - n, __VA_ARGS__) : 0; \
        n = k_ > 0 && n + (size_t)k_ < cap ? n + (size_t)k_ : n; \
    } while (0)
    PUT("%s", ran ? "settings: as this game start ran with them (settings.txt read at its launch stop)\n"
                  : "settings: settings.txt now (no launch stop at this game start)\n");
    PUT("settings not at their default:");
    for (unsigned i = 0; i < ng_switch_count; i++) {
        const struct ng_switch_row *row = &ng_switch_table[i];
        if (value_of(shown, row) != value_of(&def, row))
            PUT(" %s=%d", row->name, value_of(shown, row));
    }
    PUT("\n");
    if (!ran)
        return (int)n;
    /* settings.txt changed since the launch: a row that acts only at the next start did not act in this one */
    for (int start = 1; start >= 0; start--) {
        int any = 0;
        PUT("%s", start ? "changed since its launch, for the next start only (this start did not use them):"
                        : "changed since its launch, other settings:");
        for (unsigned i = 0; i < ng_switch_count; i++) {
            const struct ng_switch_row *row = &ng_switch_table[i];
            const struct menu_row *m = menu_row(row->name);
            if (value_of(ran, row) == value_of(now, row) || (m && m->when == NG_WHEN_START) != start)
                continue;
            if (m)
                PUT("%s %s=%d (%s; this start ran with %d)", any ? "," : "", row->name, value_of(now, row), m->label,
                    value_of(ran, row));
            else
                PUT("%s %s=%d (this start ran with %d)", any ? "," : "", row->name, value_of(now, row), value_of(ran, row));
            any = 1;
        }
        PUT("%s\n", any ? "" : " none");
    }
#undef PUT
    return (int)n;
}

int ng_report_write(const struct ng_report_in *in, char *said, size_t said_cap)
{
    static const char *const files[] = { "status.txt", "settings.txt", "patches.txt", "hitches.txt", "hitches-prev.txt",
                                         "debug.txt", "status-prev.txt", "blackbox.txt", "blackbox-prev.txt" };
    enum { STATUS_PREV = 6 }; /* settings.txt second: settings_lines_only below; status-prev.txt: the game before */
    enum { FILES = sizeof files / sizeof files[0] };
    uint8_t *data[FILES] = { 0 };
    uint32_t len[FILES] = { 0 };
    int cut[FILES] = { 0 };
    time_t mtime[FILES] = { 0 };
    char zip[256], prev[256], tmp[256], path[256], when[32];
    snprintf(zip, sizeof zip, "%s/report.zip", in->dir);
    snprintf(prev, sizeof prev, "%s/report-prev.zip", in->dir);
    snprintf(tmp, sizeof tmp, "%s/report.zip.tmp", in->dir);
    const time_t now = time(NULL);
    const char *const why = in->why && in->why[0] ? in->why : "a start that was refused or went wrong"; /* a problem's */
    uint64_t total = 0;
    for (int i = 0; i < FILES; i++) {
        snprintf(path, sizeof path, "%s/%s", in->dir, files[i]);
        data[i] = slurp(path, &len[i], &cut[i], &mtime[i]);
        if (data[i] && total + len[i] > NG_REPORT_MAX_ALL - (1u << 20)) /* room for report.txt and sensors.txt */
            free(data[i]), data[i] = NULL, cut[i] = -1;
        if (data[i])
            total += len[i];
    }
    const unsigned settings_dropped = data[1] ? settings_lines_only(data[1], &len[1]) : 0; /* files[1]: settings.txt */
    static char sensors[NG_REPORT_SAMPLES * 96 + 256];
    const int sensors_len = sensors_text(sensors, sizeof sensors, (long long)now);
    static char timeline[NG_TL_LINES * 200 + 1024];
    const int timeline_len = ng_timeline_text(timeline, sizeof timeline);

    txt_n = 0, txt[0] = 0;
    stamp(now, when, sizeof when);
    /* the first lines tell an old bundle from a new one: when it was written, what asked for it, its number (one more
     * at each bundle this console writes, kept in state/report-count.txt) and the build */
    const unsigned counted = count_read(in->dir), number = (counted > number_last ? counted : number_last) + 1;
    add("ps5-fg-ng report: send this one file with a problem report (report.zip; report-prev.zip when the problem was a "
        "game before)\nwritten: %s UTC (the console's clock)\n", when);
    if (in->kind == NG_REPORT_PROBLEM)
        add(PROBLEM_LINE "%.100s\n", why);
    else if (in->kind == NG_REPORT_ENDED)
        add("%s", ENDED_LINE);
    else
        add(ASKED_LINE "%.100s\n", in->why && in->why[0] ? in->why : "Write Report or the report file");
    add("report number: %u (one more with each report.zip this console writes: a number sent before is an old report)\n"
        "build: FGNG %s\n"
        "an old report: report.zip changes only at a game's end, at a problem and with Write Report, so one copied while a "
        "game runs is from before that game\n", number, build_said);
    if (data[0])
        status_head(data[0], len[0], 0);
    if (data[STATUS_PREV]) { /* the game before (loader/life.c keeps it): often the one the problem was in */
        add("the game before (status-prev.txt):\n");
        status_head(data[STATUS_PREV], len[STATUS_PREV], 1);
    }
    add("%s", in->head ? in->head : "");
    list_xml(in);
    add("\nfiles in this bundle (name, bytes, last changed UTC):\n  report.txt (this file)\n");
    for (int i = 0; i < FILES; i++)
        if (data[i]) {
            stamp(mtime[i], when, sizeof when);
            add("  %s, %u, %s%s\n", files[i], len[i], when, cut[i] ? " (its last 2 MiB only)" : "");
            if (i == 1 && settings_dropped)
                add("    (its setting lines only: %u comment line%s left out, as free text may hold anything)\n", settings_dropped,
                    settings_dropped == 1 ? "" : "s");
        }
    if (sensors_len > 0)
        add("  sensors.txt (the loader's samples, %u)\n", sample_n < NG_REPORT_SAMPLES ? sample_n : NG_REPORT_SAMPLES);
    if (timeline_len > 0)
        add("  timeline.txt (one line a minute of the last game, from the loader's memory)\n");
    add("not there:");
    int none = 1;
    for (int i = 0; i < FILES; i++)
        if (!data[i])
            add(" %s%s", files[i], cut[i] < 0 ? " (the bundle was full)" : ""), none = 0;
    add("%s\n", none ? " nothing" : "");
    add("not in this bundle, on purpose: no account or user name, no user id, no IP or other network address, no console "
        "id or serial number. NG's files hold none of them, and only the files named here are taken, never a whole folder.\n");

    zn = 0, zoff = 0;
    int bad = -1;
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0) {
        bad = zip_add(fd, "report.txt", (const uint8_t *)txt, (uint32_t)txt_n, now);
        for (int i = 0; i < FILES && !bad; i++)
            if (data[i])
                bad = zip_add(fd, files[i], data[i], len[i], mtime[i]);
        if (!bad && sensors_len > 0)
            bad = zip_add(fd, "sensors.txt", (const uint8_t *)sensors, (uint32_t)sensors_len, now);
        if (!bad && timeline_len > 0)
            bad = zip_add(fd, "timeline.txt", (const uint8_t *)timeline, (uint32_t)timeline_len, now);
        if (!bad)
            bad = zip_end(fd);
        if (close(fd) != 0)
            bad = -1;
    }
    for (int i = 0; i < FILES; i++)
        free(data[i]);
    if (bad) {
        unlink(tmp);
        snprintf(said, said_cap, "report=could not be written: the last report.zip stays as it was\n");
        return -1;
    }
    /* the last one is kept once; none yet: nothing to keep. A good start's report.zip is replaced in place while
     * report-prev.zip holds a problem's or an asked-for one, so that one stays: by the next good start's bundle, and by
     * a problem's or an asked-for one too (moved there, the good start's bundle would push the problem's out at the
     * very moment the player asks for a report to send with it) */
    const int kept = kind_of(prev);
    const int in_place = kind_of(zip) == NG_REPORT_ENDED && kept != NG_REPORT_NONE && kept != NG_REPORT_ENDED;
    if (!in_place)
        rename(zip, prev);
    if (rename(tmp, zip) != 0) {
        unlink(tmp);
        snprintf(said, said_cap, "report=could not be named report.zip\n");
        return -1;
    }
    stamp(now, when, sizeof when);
    number_last = number;
    snprintf(when_last, sizeof when_last, "%s", when);
    count_keep(in->dir, number);
    if (in->kind == NG_REPORT_PROBLEM)
        snprintf(said, said_cap, "report=report.zip written by itself %s UTC (%.60s): %u files, %u KiB, number %u\n", when,
                 why, zn, zoff >> 10, number);
    else if (in->kind == NG_REPORT_ENDED)
        snprintf(said, said_cap, "report=report.zip written by itself %s UTC at the end of a game NG found no problem "
                 "in: %u files, %u KiB, number %u\n", when, zn, zoff >> 10, number);
    else
        snprintf(said, said_cap, "report=report.zip written %s UTC: %u files, %u KiB, number %u\n", when, zn, zoff >> 10,
                 number);
    return 0;
}
