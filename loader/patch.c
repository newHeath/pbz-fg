/* patch.c - see patch.h. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The method is ps5-mvfg's (native/one/patches.inc and user_patches.inc), written again for NG's loader:
 *   - a built-in patch is written only when every line holds the game's shipped bytes or the patch's own; all of it
 *     or none: a line that fails puts every line written before it back, newest first (a hook left pointing at code
 *     that is not there crashes the game);
 *   - a player's XML line carries no shipped bytes, so an entry is checked whole before anything is written: inside
 *     the program, readable, clear of NG's own hooks and data, of the built-in patches in at this start and of the
 *     player's other entries; what it overwrites is kept, so a failure puts all of it back;
 *   - the game is stopped meanwhile (the caller does that), every write is read back.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/ng_switch.h"
#include "patch.h"
#include "place.h"
#include "xml.h"

enum { R_NONE, R_APPLIED, R_ALREADY, R_REFUSED, R_OUT };
#define NG_PATCH_LINES 256 /* lines of one built-in patch (the longest has 44) */
enum { X_NA, X_OFF, X_WANT, X_APPLIED, X_ALREADY, X_REFUSED };

struct file {
    char shown[80];
    char *buf;
    size_t len;
    int psp;                        /* the PS Patch System's own file */
    const struct ng_patch_set *set; /* the game its TitleID list names */
};

struct entry {
    struct ng_xml_entry e;
    int file, state;
    int chosen; /* -1 = by xml_patches, else the line xml_<id>=0 or 1 of settings.txt */
    char why[NG_XML_WHY + 48];
};

static struct {
    int prepared, ran;
    struct ng_cfg cfg;
    int decided, model, told; /* ng_patch_decide: the model the rules see (else by the direct memory), told base PS5 */
    char log_path[128];
    const struct ng_patch_set *set;
    struct ng_patch_plan plan;
    uint8_t result[NG_PATCH_MAX];
    uint8_t planned_out[NG_PATCH_MAX]; /* refused at this start: a line on a place planned for NG's (apply_one) */
    char why[NG_PATCH_MAX][128];
    char with[NG_PATCH_MAX][NG_CFG_PATCH_ID + 8]; /* an optional patch another one needs: "with <id>" */
    char summary[256];
    struct file file[NG_PATCH_FILES + 1]; /* the folder's, and the PS Patch System's one, read last */
    int files;
    struct entry ent[NG_PATCH_ENTRIES];
    int ents;
    uint32_t choice_id[NG_PATCH_CHOICES]; /* settings.txt's xml_<id> lines (ng_cfg_xml_choices) */
    uint8_t choice_on[NG_PATCH_CHOICES];
    unsigned choices;
    char line_id[NG_PATCH_CHOICES][NG_CFG_PATCH_ID]; /* settings.txt's patch_<id> lines (ng_cfg_patch_choices) */
    uint8_t line_on[NG_PATCH_CHOICES];
    unsigned lines;
    struct ng_cfg given; /* settings.txt parsed over a struct of UNSET: which settings it sets itself */
    char log[32768];
    size_t log_n;
    /* what ng_patch_prepare read, for ng_patch_inputs_changed: its paths ("" none) and their stamp */
    char in_dir[256], in_psp[256], in_settings[256];
    uint64_t in_stamp;
    /* the live patches (ng_patch_live): the game of the launch, and for each patch the state (0 out, 1 in) a live write
     * or the launch (live_launch) was refused for, -1 none: it is not tried again until its setting asks for the other
     * state */
    const struct ng_game *game;
    int8_t live_gave[NG_PATCH_MAX];
    unsigned live_writes; /* patches put in or taken out while the game ran */
    /* 1 = in by its own line patch_<id> in settings.txt (its setting had no line and was 0), not by its row: the live
     * writes leave it in until the row's value differs from the launch's (live_wanted) */
    uint8_t line_in[NG_PATCH_MAX];
    /* 1 = live_gave holds the launch's refusal (live_launch): the row is as the start ran it, so it does not wait */
    uint8_t gave_at_start[NG_PATCH_MAX];
} P;

/* buffers too large for the stack */
static struct ng_xml_line line_buf;
static uint8_t cur[NG_XML_LINE], back[NG_XML_LINE];
static uint8_t undo_bytes[NG_PATCH_UNDO_BYTES];
static struct {
    uint32_t at, bytes, off;
} undo[NG_PATCH_UNDO_LINES];
static struct {
    uint32_t at, bytes;
    int ent;
} done[NG_PATCH_RANGES];

/* NG's pieces in the code padding as planned at the launch stop (ng_patch_plan_pad), and the read-only watch line
 * (ng_patch_watch); cleared with P */
static struct {
    struct ng_place_piece keep[NG_PLACE_PIECES]; /* NG's planned places: no XML line may change them */
    unsigned keeps;
    char keep_why[96];
    char pad[1700];  /* status.txt padding= (without the key): used[700] + freed[300] + places[400] + the words */
    char room[160];  /* why NG's pieces have no room together, one sentence */
    char probe[720]; /* status.txt padding_at_probe= (without the key): the used runs as the probe found no room */
    struct ng_patch_io io; /* the launch's, for the watch's reads */
    int io_set, gate_done;
    char gate[96];   /* the version check's answer for the watch ("" = this version's code) */
    char watch[400]; /* the game's watch line, without its newline */
    long long watch_ms;
} W;

int ng_patch_find(const struct ng_patch_set *set, const char *id)
{
    for (unsigned i = 0; set && i < set->count; i++)
        if (!strcmp(set->patch[i].id, id))
            return (int)i;
    for (unsigned i = 0; set && i < set->opt_count; i++)
        if (!strcmp(set->opt[i].id, id))
            return (int)(set->count + i);
    return -1;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    if (P.log_n >= sizeof P.log - 1)
        return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(P.log + P.log_n, sizeof P.log - P.log_n, fmt, ap);
    va_end(ap);
    if (n > 0)
        P.log_n = P.log_n + (size_t)n < sizeof P.log ? P.log_n + (size_t)n : sizeof P.log - 1;
}

static void write_log(void)
{
    if (!P.log_path[0])
        return;
    char tmp[sizeof P.log_path + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", P.log_path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    const ssize_t n = write(fd, P.log, P.log_n);
    close(fd);
    if (n != (ssize_t)P.log_n || rename(tmp, P.log_path) != 0)
        unlink(tmp);
}

static int overlaps(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return a < b + bn && b < a + an;
}

static const struct ng_patch_set *set_for(const char *title_id, const char *version)
{
    for (unsigned i = 0; i < ng_patch_set_count; i++)
        if (!strcmp(ng_patch_sets[i]->title_id, title_id) && (!version || !strcmp(ng_patch_sets[i]->version, version)))
            return ng_patch_sets[i];
    return NULL;
}

void ng_patch_reset(void)
{
    for (int f = 0; f < P.files; f++)
        free(P.file[f].buf);
    memset(&P, 0, sizeof P);
    memset(&W, 0, sizeof W);
}

/* --- the players' files --- */

/* an entry's lines, run through `fn` with the line at NG's offset; stops when fn returns non-zero */
static int each_line(const struct entry *u, int (*fn)(const struct entry *u, uint32_t off, uint32_t bytes, void *arg), void *arg)
{
    const struct file *f = &P.file[u->file];
    size_t pos = u->e.body;
    char why[NG_XML_WHY];
    while (ng_xml_entry_line(&u->e, f->buf, &pos, &line_buf, why, sizeof why) == NG_XML_OK)
        if (line_buf.addr >= f->set->xml_base && fn(u, line_buf.addr - f->set->xml_base, line_buf.len, arg))
            return 1;
    return 0;
}

static int hits_crash(const struct entry *u, uint32_t off, uint32_t bytes, void *arg)
{
    const struct ng_patch_set *set = arg;
    (void)u;
    return set->crash_bytes && overlaps(off, bytes, set->crash_at, set->crash_bytes);
}

static int hits_blocked(const struct entry *u, uint32_t off, uint32_t bytes, void *arg)
{
    const struct ng_patch_set *set = arg;
    (void)u;
    for (unsigned i = 0; i < set->blocked_count; i++)
        if (overlaps(off, bytes, set->blocked[i], 1))
            return 1;
    return 0;
}

/* an entry's state from its file and settings.txt: not usable (why), off or wanted, and its own xml_<id> line */
static void entry_rules(struct entry *u, const struct ng_patch_set *set, int psp)
{
    const int level = NG_SW(&P.cfg, xml_patches), unblock = NG_SW(&P.cfg, xml_unblock);
    const struct ng_xml_entry *e = &u->e;
    u->state = X_NA;
    u->why[0] = 0;
    if (e->bad || e->unsupported)
        snprintf(u->why, sizeof u->why, "%s%s", e->unsupported ? "not supported here: " : "", e->why);
    else if (!e->lines)
        snprintf(u->why, sizeof u->why, "it has no lines");
    else if (e->appver[0] && strcmp(e->appver, set->version))
        snprintf(u->why, sizeof u->why, "made for version %s, not %s", e->appver, set->version);
    else if (e->appelf[0] && strcasecmp(e->appelf, set->xml_elf))
        snprintf(u->why, sizeof u->why, "it patches %s, not %s", e->appelf, set->xml_elf);
    else if (!unblock && each_line(u, hits_crash, (void *)set))
        snprintf(u->why, sizeof u->why, "%s", set->crash_why);
    else if (!unblock && each_line(u, hits_blocked, (void *)set))
        snprintf(u->why, sizeof u->why, "%s", set->blocked_why);
    else
        u->state = level == 0 || (psp && level < 2) ? X_OFF : X_WANT;
    /* ps5-mvfg's xml-<id>: one entry on or off by its own line (xml_patches 0 still means none) */
    u->chosen = -1;
    for (unsigned c = 0; c < P.choices; c++)
        if (P.choice_id[c] == e->id)
            u->chosen = P.choice_on[c];
    if (u->chosen >= 0 && level != 0 && (u->state == X_OFF || u->state == X_WANT))
        u->state = u->chosen ? X_WANT : X_OFF;
}

static void load_file(const char *path, const char *shown, int psp)
{
    if (P.files >= NG_PATCH_FILES + (psp ? 1 : 0)) { /* the system's file has a place of its own */
        say("xml: more than %d files, %s not read\n", NG_PATCH_FILES, shown);
        return;
    }
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || (unsigned long long)st.st_size > NG_PATCH_FILE_BYTES) {
        say("xml: %s is empty or over 1 MiB: not read\n", shown);
        close(fd);
        return;
    }
    const size_t size = (size_t)st.st_size;
    char *b = malloc(size + 1);
    size_t got = 0;
    while (b && got < size) {
        const ssize_t r = read(fd, b + got, size - got);
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    if (!b || got != size) {
        say("xml: %s could not be read\n", shown);
        free(b);
        return;
    }
    b[got] = 0;
    ng_xml_blank_comments(b, got); /* what its author put in a comment is not read */
    const struct ng_patch_set *set = NULL;
    int lists = 0;
    for (unsigned i = 0; i < ng_patch_set_count && !set; i++) {
        const int t = ng_xml_title(b, got, ng_patch_sets[i]->title_id);
        lists |= t >= 0;
        if (t == 1)
            set = ng_patch_sets[i];
    }
    if (!set && !lists && ng_patch_set_count == 1) /* no TitleID list at all: taken as meant for the one game */
        set = ng_patch_sets[0];
    if (!set) {
        say("xml: %s is for other games: skipped\n", shown);
        free(b);
        return;
    }
    const int fi = P.files++;
    struct file *f = &P.file[fi];
    snprintf(f->shown, sizeof f->shown, "%s", shown);
    f->buf = b, f->len = got, f->psp = psp, f->set = set;

    size_t pos = 0;
    int listed = 0, twice = 0;
    while (P.ents < NG_PATCH_ENTRIES && ng_xml_next_entry(b, got, &pos, &P.ent[P.ents].e)) {
        struct entry *u = &P.ent[P.ents];
        int seen = -1;
        for (int k = 0; k < P.ents && seen < 0; k++)
            if (P.ent[k].e.id == u->e.id)
                seen = k;
        if (seen >= 0) { /* the same entry twice (in two files, or in one): once */
            twice++;
            /* one in patches/ is also in the PS Patch System's file, read after the folder: it is the folder's, and
             * xml_patches 1 (every entry of the folder's files) takes it. But the version and the file an entry patches
             * are not part of its id: where the copy listed first is not usable (made for another version of the
             * game, say) and this one is, this one counts. A file that lists one patch for two versions with the same
             * lines names it twice, and the first copy hid the second */
            struct entry *k = &P.ent[seen];
            if (k->state == X_NA) {
                u->file = fi;
                entry_rules(u, set, psp);
                if (u->state != X_NA) {
                    const struct entry now = *u;
                    *k = now;
                    say("  xml_%08x \"%s\": the copy listed before is not usable, this one in %s is: %s%s\n", k->e.id,
                        k->e.name, shown, k->state == X_WANT ? "on" : "off",
                        k->chosen >= 0 ? " (its line in settings.txt)" : "");
                }
            } else if (psp && !P.file[k->file].psp) {
                say("  xml_%08x \"%s\": also in %s: the folder's copy counts\n", k->e.id, k->e.name, shown);
            }
            continue;
        }
        u->file = fi;
        entry_rules(u, set, psp);
        say("  xml_%08x \"%s\": %s%s\n", u->e.id, u->e.name, u->state == X_NA ? "not usable: " : u->state == X_WANT ? "on" : "off",
            u->state == X_NA ? u->why : u->chosen >= 0 ? " (its line in settings.txt)" : "");
        P.ents++;
        listed++;
    }
    say("xml: %s: %d entr%s%s%s\n", shown, listed, listed == 1 ? "y" : "ies", twice ? " (some also in another file, listed once)" : "",
        P.ents >= NG_PATCH_ENTRIES ? " (the list is full)" : "");
}

int ng_patch_keep_name(char (*names)[NG_PATCH_NAME], int *n, const char *name)
{
    const size_t l = strlen(name);
    if (l >= NG_PATCH_NAME)
        return 1;
    /* sorted insert: the place of the first kept name that sorts after this one */
    int at = *n;
    while (at > 0 && strcmp(names[at - 1], name) > 0)
        at--;
    if (at >= NG_PATCH_FILES)
        return 1; /* every kept name sorts before it */
    const int dropped = *n >= NG_PATCH_FILES; /* the last kept name goes */
    const int keep = dropped ? NG_PATCH_FILES - 1 : *n;
    memmove(names[at + 1], names[at], (size_t)(keep - at) * sizeof names[0]);
    memcpy(names[at], name, l + 1);
    if (!dropped)
        (*n)++;
    return dropped;
}

#define UNSET ((int32_t)0x80808080) /* no setting's value: every minimum is 0 or more */

static int32_t sw_value(const struct ng_cfg *cfg, const struct ng_patch_switch *w)
{
    int32_t v;
    memcpy(&v, (const char *)cfg + w->offset, 4);
    return v;
}

/* settings.txt's xml_<id> and patch_<id> lines (common/ng_switch.h ng_cfg_xml_choices, ng_cfg_patch_choices), and
 * which settings it sets itself */
static void read_choices(const char *path)
{
    static char text[8192];
    memset(&P.given, 0x80, sizeof P.given);
    const int fd = path ? open(path, O_RDONLY) : -1;
    if (fd < 0)
        return;
    ssize_t n = read(fd, text, sizeof text);
    close(fd);
    if (n == (ssize_t)sizeof text) /* cut by the read: its last line, which may be cut, is not taken (loader/preset.c) */
        while (n > 0 && text[n - 1] != '\n')
            n--;
    if (n > 0) {
        P.choices = ng_cfg_xml_choices(text, (unsigned)n, P.choice_id, P.choice_on, NG_PATCH_CHOICES);
        P.lines = ng_cfg_patch_choices(text, (unsigned)n, P.line_id, P.line_on, NG_PATCH_CHOICES);
        ng_cfg_parse(&P.given, text, (unsigned)n);
    }
}

void ng_patch_alias(struct ng_cfg *cfg, const char *text, unsigned len)
{
    static struct ng_cfg given;
    static char id[NG_PATCH_CHOICES][NG_CFG_PATCH_ID];
    static uint8_t on[NG_PATCH_CHOICES];
    memset(&given, 0x80, sizeof given);
    ng_cfg_parse(&given, text, len);
    const unsigned lines = ng_cfg_patch_choices(text, len, id, on, NG_PATCH_CHOICES);
    for (unsigned s = 0; s < ng_patch_set_count; s++)
        for (unsigned k = 0; k < ng_patch_sets[s]->sw_count; k++) {
            const struct ng_patch_switch *w = &ng_patch_sets[s]->sw[k];
            if (sw_value(&given, w) != UNSET || sw_value(cfg, w) != 0)
                continue; /* the file sets it, or an earlier value of the table took it */
            for (unsigned c = 0; c < lines; c++)
                if (on[c] && !strcmp(id[c], w->id))
                    memcpy((char *)cfg + w->offset, &w->value, 4);
        }
}

void ng_patch_alias_file(struct ng_cfg *cfg, const char *path)
{
    static char text[8192];
    const int fd = path ? open(path, O_RDONLY) : -1;
    if (fd < 0)
        return;
    const ssize_t n = read(fd, text, sizeof text);
    close(fd);
    if (n > 0)
        ng_patch_alias(cfg, text, (unsigned)n);
}

#define FNV64_START 0xcbf29ce484222325ull /* FNV-1a 64 */
static uint64_t fnv64(uint64_t h, const void *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001b3ull;
    return h;
}

/* a file by its path, size and time of change; 0 = not there */
static uint64_t file_stamp(const char *path)
{
    struct stat st;
    if (!path[0] || stat(path, &st) != 0)
        return 0;
    const int64_t at[4] = { (int64_t)st.st_size, (int64_t)st.st_mtim.tv_sec, (int64_t)st.st_mtim.tv_nsec, (int64_t)st.st_ino };
    return fnv64(fnv64(FNV64_START, path, strlen(path)), at, sizeof at);
}

/* everything ng_patch_prepare reads: settings.txt, the PS Patch System's file and every XML file of the folder (its
 * names in any order the folder lists them: a sum) */
static uint64_t inputs_stamp(void)
{
    uint64_t sum = file_stamp(P.in_settings) * 3u + file_stamp(P.in_psp);
    DIR *d = P.in_dir[0] ? opendir(P.in_dir) : NULL;
    if (d) {
        struct dirent *de;
        char path[sizeof P.in_dir + 260];
        while ((de = readdir(d)) != NULL)
            if (ng_patch_xml_name(de->d_name, strlen(de->d_name)) &&
                snprintf(path, sizeof path, "%s/%s", P.in_dir, de->d_name) < (int)sizeof path)
                sum += file_stamp(path) | 1u;
        closedir(d);
    }
    return sum;
}

int ng_patch_inputs_changed(void)
{
    return P.prepared && inputs_stamp() != P.in_stamp;
}

void ng_patch_prepare(const struct ng_cfg *cfg, const char *xml_dir, const char *psp_file, const char *log_path,
                      const char *settings_path)
{
    ng_patch_reset();
    P.prepared = 1;
    snprintf(P.in_dir, sizeof P.in_dir, "%s", xml_dir ? xml_dir : "");
    snprintf(P.in_psp, sizeof P.in_psp, "%s", psp_file ? psp_file : "");
    snprintf(P.in_settings, sizeof P.in_settings, "%s", settings_path ? settings_path : "");
    P.in_stamp = inputs_stamp(); /* before the reads: a change while they run is a change */
    P.cfg = *cfg;
    memset(&P.given, 0x80, sizeof P.given);
    snprintf(P.log_path, sizeof P.log_path, "%s", log_path ? log_path : "");
    read_choices(settings_path);
    say("NG game patches. Settings: upscaler %d, graphics %d, shadows %d, weather %d, fov %d, game_fps %d, no_blur %d, "
        "skip_intro %d, xml_patches %d, mode %d\n", NG_SW(cfg, upscaler), NG_SW(cfg, graphics), NG_SW(cfg, shadows),
        NG_SW(cfg, weather), NG_SW(cfg, fov), NG_SW(cfg, game_fps), NG_SW(cfg, no_blur), NG_SW(cfg, skip_intro),
        NG_SW(cfg, xml_patches), NG_SW(cfg, mode));
    /* the folder's files first, the PS Patch System's file last: the entries share one list of NG_PATCH_ENTRIES, and
     * the system's file, whose entries are listed even while off, left a full list and "0 entries" for the files the
     * player put into patches/ when it was read first.
     * The first NG_PATCH_FILES names in name order, whatever order the folder lists them in (readdir's order differs
     * between file systems: taking the first ones listed, then sorting, read different files on another disk) */
    static char names[NG_PATCH_FILES][NG_PATCH_NAME];
    int n = 0, over = 0;
    DIR *d = xml_dir ? opendir(xml_dir) : NULL;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const size_t l = strlen(de->d_name);
            if (!ng_patch_xml_name(de->d_name, l))
                continue;
            if (l >= sizeof names[0]) /* ps5-mvfg's limit: such a name is not read, and the log says so */
                say("xml: patches/%.40s... not read: its name has %zu characters, %zu at most\n", de->d_name, l,
                    sizeof names[0] - 1);
            else
                over += ng_patch_keep_name(names, &n, de->d_name);
        }
        closedir(d);
    }
    if (over)
        say("xml: more than %d files in patches/: the %d last by name not read\n", NG_PATCH_FILES, over);
    for (int i = 0; i < n; i++) {
        char path[640], shown[80];
        snprintf(path, sizeof path, "%s/%s", xml_dir, names[i]);
        snprintf(shown, sizeof shown, "patches/%s", names[i]);
        load_file(path, shown, 0);
    }
    if (psp_file) {
        const char *slash = strrchr(psp_file, '/');
        char shown[80];
        snprintf(shown, sizeof shown, "xml_prospero/%s", slash ? slash + 1 : psp_file);
        load_file(psp_file, shown, 1);
    }
    write_log();
}

void ng_patch_decide(const struct ng_cfg *cfg, int model, int told_base)
{
    if (!P.prepared)
        ng_cfg_defaults(&P.cfg);
    P.prepared = 1;
    P.cfg = *cfg;
    P.decided = 1, P.model = model, P.told = told_base != 0;
    say("at the game's start: console %s%s; settings: upscaler %d, graphics %d, shadows %d, mode %d\n",
        model == NG_MODEL_PRO ? "PS5 Pro" : model == NG_MODEL_BASE ? "base PS5" : "not known",
        P.told ? " (the game was told base PS5 by another tool: the base PS5's side)" : "", NG_SW(cfg, upscaler),
        NG_SW(cfg, graphics), NG_SW(cfg, shadows), NG_SW(cfg, mode));
}

/* --- the code padding --- */

static void mark(const struct ng_game *game, uint8_t *pad, uint32_t at, uint32_t bytes)
{
    const uint32_t lo = at > game->pad_lo ? at : game->pad_lo;
    const uint32_t hi = at + bytes < game->pad_hi ? at + bytes : game->pad_hi;
    if (lo < hi)
        memset(pad + (lo - game->pad_lo), 0xcc, hi - lo);
}

struct mark_arg {
    const struct ng_game *game;
    uint8_t *pad;
};

static int mark_line(const struct entry *u, uint32_t off, uint32_t bytes, void *arg)
{
    const struct mark_arg *m = arg;
    (void)u;
    mark(m->game, m->pad, off, bytes);
    return 0;
}

static void mark_kind(const struct ng_game *game, const struct ng_patch_set *set, uint8_t *pad, int kind)
{
    if (kind == 0) { /* the table's and the optional ones, on or off (the ones the rules make at the start are not known
                      * yet, and none is in the padding) */
        for (unsigned i = 0; i < set->count + set->opt_count; i++) {
            const struct ng_patch_def *d = i < set->count ? &set->patch[i] : &set->opt[i - set->count];
            for (unsigned j = 0; j < d->lines; j++)
                mark(game, pad, d->line[j].at, d->line[j].bytes);
        }
        return;
    }
    struct mark_arg m = { game, pad };
    for (int k = 0; k < P.ents; k++) {
        const struct entry *u = &P.ent[k];
        const struct file *f = &P.file[u->file];
        if (f->set != set)
            continue;
        if (kind == 1 && u->state != X_WANT)
            continue;
        /* the PS Patch System's entries for this version, whether NG applies them or not */
        if (kind == 2 && (!f->psp || u->e.bad || (u->e.appver[0] && strcmp(u->e.appver, set->version)) ||
                          (u->e.appelf[0] && strcasecmp(u->e.appelf, set->xml_elf))))
            continue;
        each_line(u, mark_line, &m);
    }
}

void ng_patch_mark_pad(const struct ng_game *game, uint8_t *pad, uint32_t bytes)
{
    const struct ng_patch_set *set = set_for(game->title_id, game->version);
    if (!set || game->pad_hi <= game->pad_lo)
        return;
    const uint32_t size = game->pad_hi - game->pad_lo;
    uint8_t *copy = malloc(size);
    if (!copy)
        return;
    static const char *const kinds[] = { "the built-in patches", "the built-in patches and this start's XML entries",
                                         "the built-in patches, this start's XML entries and the PS Patch System's entries" };
    for (int most = 2; most >= 0; most--) {
        memcpy(copy, pad, size);
        for (int kind = 0; kind <= most; kind++)
            mark_kind(game, set, copy, kind);
        if (ng_place(game, copy, bytes)) {
            memcpy(pad, copy, size);
            say("padding: NG's %u-byte stub keeps clear of %s\n", bytes, kinds[most]);
            free(copy);
            write_log();
            return;
        }
    }
    say("padding: no room for NG's %u-byte stub clear of the built-in patches: their places are left to the checks\n", bytes);
    free(copy);
    write_log();
}

/* what a used run of the padding is: a built-in patch's place, a player's XML entry's (this start's files), a known
 * piece of another mod, or none of these */
struct run_hit {
    uint32_t at, bytes;
};

static int run_line(const struct entry *u, uint32_t off, uint32_t bytes, void *arg)
{
    const struct run_hit *h = arg;
    (void)u;
    return overlaps(off, bytes, h->at, h->bytes);
}

/* the place planned for one of NG's pieces at this start's launch stop (ng_patch_keep_pad) that `at` .. +bytes
 * touches, named; NULL = none */
static const char *planned_place(uint32_t at, uint32_t bytes)
{
    for (unsigned i = 0; i < W.keeps; i++)
        if (overlaps(at, bytes, W.keep[i].at, W.keep[i].bytes)) {
            snprintf(W.keep_why, sizeof W.keep_why, "the place planned for NG's %s", W.keep[i].name);
            return W.keep_why;
        }
    return NULL;
}

static void run_name(const struct ng_game *game, const struct ng_patch_set *set, uint32_t at, uint32_t bytes, char *out,
                     size_t cap)
{
    /* NG's own piece or held place, as planned at this start's launch (padding_at_probe=) */
    const char *planned = planned_place(at, bytes);
    if (planned) {
        snprintf(out, cap, "%s", planned);
        return;
    }
    /* inside a built-in patch's line (one that is in already: a modified game, or another tool wrote it) */
    for (unsigned i = 0; set && i < set->count + set->opt_count; i++) {
        const struct ng_patch_def *d = i < set->count ? &set->patch[i] : &set->opt[i - set->count];
        for (unsigned j = 0; j < d->lines; j++)
            if (at >= d->line[j].at && at + bytes <= d->line[j].at + d->line[j].bytes) {
                snprintf(out, cap, "the built-in %s's place", d->id);
                return;
            }
    }
    struct run_hit h = { at, bytes };
    for (int k = 0; set && k < P.ents; k++)
        if (P.file[P.ent[k].file].set == set && each_line(&P.ent[k], run_line, &h)) {
            snprintf(out, cap, "%s \"%.40s\"%s", P.file[P.ent[k].file].psp ? "the PS Patch System's entry" : "your XML entry",
                     P.ent[k].e.name, P.ent[k].state == X_WANT ? ", which NG applies at this start" : "");
            return;
        }
    for (unsigned i = 0; i < sizeof game->pad_known / sizeof game->pad_known[0] + sizeof game->pad_seen / sizeof game->pad_seen[0]; i++) {
        const unsigned nk = sizeof game->pad_known / sizeof game->pad_known[0];
        const struct ng_range *r = i < nk ? &game->pad_known[i] : &game->pad_seen[i - nk];
        if (r->bytes && at >= r->at && at + bytes <= r->at + r->bytes) {
            snprintf(out, cap, "a known VI-Patch place");
            return;
        }
    }
    snprintf(out, cap, "not a known piece: another tool's, or a modified game");
}

/* the padding's used runs (bytes not 0 in `raw`, gaps under 16 merged: ps5-mvfg's fwprobe report), named */
static size_t used_runs(const struct ng_game *game, const struct ng_patch_set *set, const uint8_t *raw, char *out,
                        size_t cap, unsigned most)
{
    const uint32_t size = game->pad_hi - game->pad_lo;
    size_t n = 0;
    unsigned runs = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < size;) {
        if (!raw[i]) {
            i++;
            continue;
        }
        uint32_t j = i + 1, zeros = 0;
        for (uint32_t k = i; k < size && zeros < 16; k++) {
            zeros = raw[k] ? 0 : zeros + 1;
            if (raw[k])
                j = k + 1;
        }
        if (runs++ < most && n < cap) {
            char name[104]; /* run_name's longest: 102 characters */
            run_name(game, set, game->pad_lo + i, j - i, name, sizeof name);
            const int k = snprintf(out + n, cap - n, "%s%#x..%#x (%u bytes, %s)", n ? ", " : "", game->pad_lo + i,
                                   game->pad_lo + j, j - i, name);
            if (k > 0)
                n = n + (size_t)k < cap ? n + (size_t)k : cap - 1;
        }
        i = j;
    }
    if (runs > most && n < cap) {
        const int k = snprintf(out + n, cap - n, " and %u more", runs - most);
        if (k > 0)
            n = n + (size_t)k < cap ? n + (size_t)k : cap - 1;
    }
    if (!runs)
        n = (size_t)snprintf(out, cap, "nothing");
    return n;
}

static const char *const level_names[] = { "nothing: no room clear of the patches' places, the checks decide there",
                                           "the built-in patches",
                                           "the built-in patches and this start's XML entries",
                                           "the built-in patches, this start's XML entries and the PS Patch System's entries" };

int ng_patch_plan_pad(const struct ng_game *game, const uint8_t *raw, struct ng_place_piece *p, unsigned n)
{
    const struct ng_patch_set *set = set_for(game->title_id, game->version);
    const uint32_t size = game->pad_hi > game->pad_lo ? game->pad_hi - game->pad_lo : 0;
    uint8_t *copy = size ? malloc(size) : NULL;
    int level = -1, largest = 0, known_all = 1;
    /* each mark level with every piece, as ng_patch_mark_pad drops them for one piece. First the levels 3 to 1 with every
     * known piece of other mods kept clear, then the same levels with only those that are there (ps5-mvfg's rule), then
     * level 0 both ways. A known place that is empty now may still be written later by a tool NG does not see, over a
     * live piece of NG's; an XML entry dropped from the marks is NG's to refuse (keep_hit) */
    static const signed char order[][2] = { { 2, 1 }, { 1, 1 }, { 0, 1 }, { 2, 0 }, { 1, 0 }, { 0, 0 }, { -1, 1 }, { -1, 0 } };
    for (unsigned o = 0; copy && o < sizeof order / sizeof order[0] && level < 0; o++) {
        const int most = order[o][0], all = order[o][1];
        memcpy(copy, raw, size);
        for (int kind = 0; set && kind <= most; kind++)
            mark_kind(game, set, copy, kind);
        if (ng_place_plan(game, copy, raw, all, p, n, &largest))
            level = most + 1, known_all = all;
    }

    char used[700], places[400], freed[300];
    used_runs(game, set, raw, used, sizeof used, 8);
    uint32_t fat[8], fbytes[8], widest = 0;
    unsigned nf = 0;
    if (copy) { /* the free stretches beside what is there and the built-in patches' places */
        memcpy(copy, raw, size);
        if (set)
            mark_kind(game, set, copy, 0);
        nf = ng_place_free(game, copy, fat, fbytes, 8);
    }
    free(copy);
    size_t k = 0;
    freed[0] = 0;
    for (unsigned i = 0; i < nf && i < 8; i++) {
        widest = fbytes[i] > widest ? fbytes[i] : widest;
        if (fbytes[i] < NG_PLACE_ALIGN) /* too short for any piece: not listed */
            continue;
        const int w = snprintf(freed + k, sizeof freed - k, "%s%#x (%u bytes)", k ? ", " : "", fat[i], fbytes[i]);
        if (w > 0)
            k = k + (size_t)w < sizeof freed ? k + (size_t)w : sizeof freed - 1;
    }
    if (!k)
        snprintf(freed, sizeof freed, "none");
    k = 0;
    places[0] = 0;
    for (unsigned i = 0; i < n; i++) {
        if (!p[i].bytes)
            continue;
        const int w = level >= 0 ? snprintf(places + k, sizeof places - k, "%s%s at %#x (%u bytes)", k ? ", " : "", p[i].name,
                                            p[i].at, p[i].bytes)
                                 : snprintf(places + k, sizeof places - k, "%s%s %u", k ? ", " : "", p[i].name, p[i].bytes);
        if (w > 0)
            k = k + (size_t)w < sizeof places ? k + (size_t)w : sizeof places - 1;
    }
    if (level >= 0)
        snprintf(W.pad, sizeof W.pad, "in use %s; free beside it and the built-in patches' places (%u bytes clear around "
                 "anything) %s; NG's pieces planned together%s: %s; clear of %s%s", used, NG_PLACE_MARGIN, freed,
                 largest ? ", the largest first" : "", places, level_names[level],
                 known_all ? "" : ", and of the known VI-Patch places only where they are there");
    else
        snprintf(W.pad, sizeof W.pad, "in use %s; free beside it and the built-in patches' places (%u bytes clear around "
                 "anything) %s; NG's pieces do not fit together: %s bytes", used, NG_PLACE_MARGIN, freed, places);
    if (level < 0) {
        uint32_t sum = 0;
        for (unsigned i = 0; i < n; i++)
            sum += p[i].bytes;
        snprintf(W.room, sizeof W.room, "no room in the game's code padding for NG's pieces (%u bytes; largest free "
                 "stretch %u; padding= names what is in it)", sum, widest);
    }
    say("padding=%s\n", W.pad);
    write_log();
    return level;
}

const char *ng_patch_pad_room(void)
{
    return W.room[0] ? W.room : "no room in the game's code padding for NG's pieces together";
}

int ng_patch_plan_launch(const struct ng_game *game, const uint8_t *raw, struct ng_place_piece *p, uint32_t piece_alone,
                         char *menu_why, size_t cap)
{
    W.keeps = 0; /* nothing kept until a plan stands */
    if (cap)
        menu_why[0] = 0;
    int level = ng_patch_plan_pad(game, raw, p, NG_PLACE_PIECES);
    /* Anti-Lag's blob goes before the menu's code: without that code no row is there, so no setting can be changed in
     * the game, Anti-Lag's own included, while Anti-Lag without its blob only does nothing at this start (status.txt
     * anti_lag= and game_pad= say so). Only at the level the order below reaches (q): a lower one keeps fewer places
     * clear (the PS Patch System's entries, the XML entries, the built-in patches). Else the blob stays and the order
     * below runs: the menu's code goes, then the blob */
    if (level < 0 && p[3].bytes && p[2].bytes > piece_alone) {
        struct ng_place_piece q[NG_PLACE_PIECES];
        memcpy(q, p, sizeof q);
        q[3].bytes = 0;
        int without_menu = ng_patch_plan_pad(game, raw, q, NG_PLACE_PIECES);
        if (without_menu < 0) {
            q[2].bytes = piece_alone;
            without_menu = ng_patch_plan_pad(game, raw, q, NG_PLACE_PIECES);
        }
        const uint32_t with_blob = p[2].bytes;
        p[2].bytes = piece_alone;
        level = ng_patch_plan_pad(game, raw, p, NG_PLACE_PIECES);
        if (level < 0 || level < without_menu)
            p[2].bytes = with_blob, level = -1;
    }
    if (level < 0 && p[3].bytes) {
        if (cap)
            snprintf(menu_why, cap, "no room for its %u bytes of code in the game's code padding beside NG's own pieces "
                     "(status.txt padding= says what is in it): the rows are left out so frame generation keeps its place",
                     p[3].bytes);
        p[3].bytes = 0;
        level = ng_patch_plan_pad(game, raw, p, NG_PLACE_PIECES);
    }
    if (level < 0 && p[2].bytes > piece_alone) { /* the upscaler's piece alone: frame generation keeps its place, Anti-Lag goes */
        p[2].bytes = piece_alone;
        level = ng_patch_plan_pad(game, raw, p, NG_PLACE_PIECES);
    }
    if (level >= 0)
        ng_patch_keep_pad(p, NG_PLACE_PIECES);
    return level;
}

uint32_t ng_patch_keep_bytes(void)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < W.keeps; i++)
        sum += W.keep[i].bytes;
    return sum;
}

const char *ng_patch_pad_probe(const struct ng_game *game, const uint8_t *raw)
{
    char used[700];
    used_runs(game, set_for(game->title_id, game->version), raw, used, sizeof used, 8);
    snprintf(W.probe, sizeof W.probe, "in use %s", used);
    say("padding_at_probe=%s\n", W.probe);
    write_log();
    return W.probe;
}

void ng_patch_keep_pad(const struct ng_place_piece *p, unsigned n)
{
    W.keeps = 0;
    for (unsigned i = 0; i < n && W.keeps < NG_PLACE_PIECES; i++)
        if (p[i].bytes && p[i].at)
            W.keep[W.keeps++] = p[i];
}

/* the lines of the XML entries NG wrote at this start (applied) that are in the code padding, in bytes */
struct pad_sum {
    const struct ng_game *game;
    uint32_t bytes;
};

static int pad_line_sum(const struct entry *u, uint32_t off, uint32_t bytes, void *arg)
{
    struct pad_sum *ps = arg;
    (void)u;
    const uint32_t lo = off > ps->game->pad_lo ? off : ps->game->pad_lo;
    const uint32_t hi = off + bytes < ps->game->pad_hi ? off + bytes : ps->game->pad_hi;
    if (lo < hi)
        ps->bytes += hi - lo;
    return 0;
}

uint32_t ng_patch_pad_xml(const struct ng_game *game)
{
    struct pad_sum ps = { game, 0 };
    for (int k = 0; k < P.ents; k++)
        if (P.ent[k].state == X_APPLIED)
            each_line(&P.ent[k], pad_line_sum, &ps);
    return ps.bytes;
}

void ng_patch_room_why(const struct ng_game *game, int planned_lost, char *out, size_t cap)
{
    const uint32_t xml_bytes = ng_patch_pad_xml(game);
    if (planned_lost) /* no XML line goes on a planned place (keep_hit): the player's entries did not take it */
        snprintf(out, cap, "another tool wrote over the place NG planned at the game's start");
    else if (xml_bytes)
        snprintf(out, cap, "your XML patches NG applied at this start hold %u bytes of it", xml_bytes);
    else
        snprintf(out, cap, "status.txt padding_at_probe= says what is in it now");
}

/* --- the built-in patches --- */

static int model_of(long long bytes)
{
    if (bytes < (8ll << 30)) /* not plausible: this process sees another budget */
        return NG_MODEL_UNKNOWN;
    return bytes < (13056ll << 20) ? NG_MODEL_BASE : NG_MODEL_PRO; /* 12438 MiB on a base PS5, 13654 MiB on a Pro */
}
int ng_patch_model(long long direct_bytes) { return model_of(direct_bytes); }

/* one write, read back whole */
static int put(const struct ng_patch_io *io, uint32_t off, const uint8_t *src, uint32_t n)
{
    return n <= sizeof back && io->wr(io->pid, io->base + off, src, n) == 0 && io->rd(io->pid, io->base + off, back, n) == 0 &&
                   !memcmp(back, src, n)
               ? 0
               : -1;
}

/* patch i of this start: the table's, the optional table's, then the ones the rules made (common/ng_patch.h struct
 * ng_patch_plan) */
static unsigned n_defs(void)
{
    unsigned n = P.set ? P.set->count + P.set->opt_count : 0;
    for (unsigned k = 0; P.set && k < NG_PATCH_MADE && P.plan.made[k]; k++)
        n++;
    return n < NG_PATCH_MAX ? n : NG_PATCH_MAX;
}

static const struct ng_patch_def *def_at(unsigned i)
{
    const unsigned opt_end = P.set->count + P.set->opt_count;
    return i < P.set->count ? &P.set->patch[i] : i < opt_end ? &P.set->opt[i - P.set->count] : P.plan.made[i - opt_end];
}

static int in(int i)
{
    return P.result[i] == R_APPLIED || P.result[i] == R_ALREADY;
}

static void refuse(int i, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void refuse(int i, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(P.why[i], sizeof P.why[i], fmt, ap);
    va_end(ap);
    P.result[i] = R_REFUSED;
}

/* every line holds `was` or `now`, or nothing is written; then all of it or none, a failure put back newest first.
 * Returns R_APPLIED, R_ALREADY or R_REFUSED (why) */
static int lines_apply(const struct ng_patch_io *io, const struct ng_patch_def *d, char *why, size_t cap)
{
    unsigned now = 0;
    for (unsigned a = 0; a < d->lines; a++) {
        const struct ng_patch_line *l = &d->line[a];
        if (l->bytes > sizeof cur || io->rd(io->pid, io->base + l->at, cur, l->bytes) != 0) {
            snprintf(why, cap, "%#x cannot be read", l->at);
            return R_REFUSED;
        }
        if (!memcmp(cur, l->now, l->bytes))
            now++;
        else if (memcmp(cur, l->was, l->bytes)) {
            snprintf(why, cap, "%#x holds %02x %02x %02x %02x..., neither the game's bytes nor the patch's (another version or "
                               "another patch)", l->at, cur[0], l->bytes > 1 ? cur[1] : 0, l->bytes > 2 ? cur[2] : 0, l->bytes > 3 ? cur[3] : 0);
            return R_REFUSED;
        }
    }
    if (now == d->lines)
        return R_ALREADY;
    /* in the table's order: a hook comes after the code it jumps to */
    uint16_t wrote[NG_PATCH_LINES];
    unsigned n = 0, failed = 0;
    for (unsigned a = 0; a < d->lines && !failed; a++) {
        const struct ng_patch_line *l = &d->line[a];
        if (io->rd(io->pid, io->base + l->at, cur, l->bytes) == 0 && !memcmp(cur, l->now, l->bytes))
            continue;
        wrote[n++] = (uint16_t)a;
        if (put(io, l->at, l->now, l->bytes) != 0)
            failed = a + 1;
    }
    if (!failed)
        return R_APPLIED;
    int back_ok = 1;
    while (n--) /* newest first, the failed line too: part of it may be in */
        back_ok &= put(io, d->line[wrote[n]].at, d->line[wrote[n]].was, d->line[wrote[n]].bytes) == 0;
    snprintf(why, cap, back_ok ? "line %u could not be written: all of it put back" : "line %u could not be written and putting it back "
                                                                                     "FAILED: close the game",
             failed);
    return R_REFUSED;
}

static void apply_one(const struct ng_patch_io *io, int i)
{
    const struct ng_patch_def *d = def_at((unsigned)i);
    if (d->lines > NG_PATCH_LINES) {
        refuse(i, "more than %d lines", NG_PATCH_LINES);
        return;
    }
    if (!d->stock_known) {
        refuse(i, "the bytes the game ships at its places are not known yet");
        return;
    }
    const int need = P.plan.needs[i];
    if (need >= 0 && !in(need)) {
        refuse(i, "needs %s, which is not in", def_at((unsigned)need)->id);
        return;
    }
    for (unsigned j = 0; j < n_defs(); j++) {
        if ((int)j == i || !in((int)j))
            continue;
        const struct ng_patch_def *o = def_at(j);
        if (d->group && o->group == d->group) {
            refuse(i, "one of its kind at a time: %s is in", o->id);
            return;
        }
        for (unsigned a = 0; a < d->lines; a++)
            for (unsigned b = 0; b < o->lines; b++)
                if (overlaps(d->line[a].at, d->line[a].bytes, o->line[b].at, o->line[b].bytes)) {
                    refuse(i, "shares bytes with %s at %#x", o->id, d->line[a].at);
                    return;
                }
    }
    /* NG's pieces were planned over the built-in patches' places only when the padding had no room clear of them
     * (plan level 0): such a patch stays out at this start, as an XML line there would (keep_hit). The places of the
     * launch blob, the flip stub and the upscaler's piece mostly hold NG's bytes already (loader/inject.c holds the
     * latter two, unless a hold failed); the menu's code goes in after the patches, so its place is kept here. The
     * patch stays out even when the menu's code is then refused (loader/gametab.c ng_gametab_launch) */
    for (unsigned a = 0; a < d->lines; a++) {
        const char *planned = planned_place(d->line[a].at, d->line[a].bytes);
        if (planned) {
            refuse(i, "its line at %#x is in %s (no other room in the code padding)", d->line[a].at, planned);
            P.planned_out[i] = 1;
            return;
        }
    }
    P.result[i] = (uint8_t)lines_apply(io, d, P.why[i], sizeof P.why[i]);
}

/* --- the players' entries --- */

/* NG's own places and the game's keep list: what an XML line may not change. NULL = none hit */
static const char *keep_hit(const struct ng_game *g, uint32_t off, uint32_t n, uint32_t stub_at, uint32_t stub_bytes)
{
    const struct ng_patch_set *set = P.set;
    for (unsigned i = 0; i < set->keep_count; i++)
        if (overlaps(off, n, set->keep[i].at, set->keep[i].bytes))
            return set->keep[i].what;
    if (overlaps(off, n, g->flip_stub, 0x10) || overlaps(off, n, g->flip_slot, 8))
        return "NG's flip hook";
    if (g->register_stub && (overlaps(off, n, g->register_stub, 0x10) || overlaps(off, n, g->register_slot, 8)))
        return "NG's launch hook";
    if (g->pad_stub && (overlaps(off, n, g->pad_stub, 0x10) || overlaps(off, n, g->pad_slot, 8)))
        return "NG's controller hook";
    if (stub_bytes && overlaps(off, n, stub_at, stub_bytes))
        return "NG's launch blob";
    const char *planned = planned_place(off, n);
    if (planned)
        return planned;
    if (g->upscaler_active && overlaps(off, n, g->upscaler_active, 8))
        return "the game's upscaler pointer NG reads";
    for (int i = 0; i < 2; i++)
        if (g->upscaler[i].table && (overlaps(off, n, g->upscaler[i].table + 8u * g->upscaler_slot, 8) ||
                                     (g->live.size_slot && (uint32_t)i == g->live.upscaler &&
                                      overlaps(off, n, g->upscaler[i].table + 8u * g->live.size_slot, 8))))
            return "NG's upscaler hook";
    for (int i = 0; i < 12 && g->budget_at[i]; i++)
        if (overlaps(off, n, g->budget_at[i], 8))
            return "the game's GPU budget NG lowers";
    for (int i = 0; i < 4 && g->unlock[i].at; i++)
        if (overlaps(off, n, g->unlock[i].at, g->unlock[i].bytes))
            return "the frame limit NG lifts";
    if (overlaps(off, n, g->shared_at, g->shared_bytes) || overlaps(off, n, g->other_fg_at, g->other_fg_bytes))
        return "NG's shared data";
    return NULL;
}

static void hex(char *s, size_t cap, const uint8_t *b, uint32_t n)
{
    s[0] = 0;
    for (uint32_t i = 0; i < n && i < 8 && 2 * i + 3 <= cap; i++)
        snprintf(s + 2 * i, cap - 2 * i, "%02x", b[i]);
    if (n > 8 && strlen(s) + 3 <= cap)
        strcat(s, "..");
}

static void xml_refuse(struct entry *u, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void xml_refuse(struct entry *u, const char *fmt, ...)
{
    char w[sizeof u->why]; /* its parts may be in *u */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(w, sizeof w, fmt, ap);
    va_end(ap);
    memcpy(u->why, w, sizeof w);
    u->state = X_REFUSED;
    say("xml \"%s\": refused: %s\n", u->e.name, u->why);
}

/* every line of entry k that is in the game now, also the ones that held its bytes already: a later entry that would
 * change any of them overlaps it (one that writes the same bytes changes nothing and is let be). Returns the new count */
static int keep_lines(const struct entry *u, int k, int ndone)
{
    const struct file *f = &P.file[u->file];
    size_t pos = u->e.body;
    char lwhy[NG_XML_WHY];
    while (ndone < NG_PATCH_RANGES && ng_xml_entry_line(&u->e, f->buf, &pos, &line_buf, lwhy, sizeof lwhy) == NG_XML_OK) {
        done[ndone].at = line_buf.addr - P.set->xml_base, done[ndone].bytes = line_buf.len, done[ndone].ent = k;
        ndone++;
    }
    return ndone;
}

/* the game's code is this version's (ps5-mvfg's fingerprint pieces): gate stays "" when so, else it says why not */
static void version_gate(const struct ng_patch_set *set, const struct ng_patch_io *io, char *gate, size_t cap)
{
    gate[0] = 0;
    for (unsigned r = 0; r < set->print_count && !gate[0]; r++) {
        const uint32_t n = set->print[r].bytes;
        if (n > sizeof cur || io->rd(io->pid, io->base + set->print[r].at, cur, n) != 0)
            snprintf(gate, cap, "the game's code at %#x cannot be read", set->print[r].at);
        else if (fnv64(FNV64_START, cur, n) != set->print_sum[r])
            snprintf(gate, cap, "the game's code is not %s's (%s differs)", set->version, set->print[r].what);
    }
}

static void apply_xml(const struct ng_game *g, const struct ng_patch_io *io, uint32_t stub_at, uint32_t stub_bytes)
{
    const struct ng_patch_set *set = P.set;
    int wanted = 0;
    for (int k = 0; k < P.ents; k++)
        wanted += P.ent[k].state == X_WANT && P.file[P.ent[k].file].set == set;
    if (!wanted)
        return;

    /* the game's code is this version's: ps5-mvfg's fingerprint pieces */
    char gate[96] = "";
    version_gate(set, io, gate, sizeof gate);

    int ndone = 0;
    for (int k = 0; k < P.ents; k++) {
        struct entry *u = &P.ent[k];
        const struct file *f = &P.file[u->file];
        if (u->state != X_WANT || f->set != set)
            continue;
        if (gate[0]) {
            xml_refuse(u, "%s", gate);
            continue;
        }
        /* first every line checked, nothing written */
        size_t pos = u->e.body;
        int line = 0, same = 0, bad = 0;
        uint32_t undo_need = 0;
        char lwhy[NG_XML_WHY];
        for (int r; !bad && (r = ng_xml_entry_line(&u->e, f->buf, &pos, &line_buf, lwhy, sizeof lwhy)) != NG_XML_NONE; line++) {
            const struct ng_xml_line *l = &line_buf;
            bad = 1;
            if (r != NG_XML_OK) {
                xml_refuse(u, "line %d: %s", line + 1, lwhy);
                break;
            }
            const uint32_t off = l->addr - set->xml_base;
            if (l->addr < set->xml_base || off >= g->image_end || l->len > g->image_end - off) {
                xml_refuse(u, "line %d: %#x is outside the game's program", line + 1, l->addr);
                break;
            }
            if (io->rd(io->pid, io->base + off, cur, l->len) != 0) {
                xml_refuse(u, "line %d: %#x cannot be read", line + 1, l->addr);
                break;
            }
            bad = 0;
            if (ndone + line >= NG_PATCH_RANGES) { /* every line of it is kept below, also one already in place */
                xml_refuse(u, "too large to apply safely (over %u bytes or %u lines)", NG_PATCH_UNDO_BYTES, NG_PATCH_UNDO_LINES);
                bad = 1;
                break;
            }
            if (!memcmp(cur, l->bytes, l->len)) { /* writes what is there: changes nothing, whoever owns it */
                same++;
                continue;
            }
            undo_need += l->len;
            if (undo_need > NG_PATCH_UNDO_BYTES || line - same >= (int)NG_PATCH_UNDO_LINES) {
                xml_refuse(u, "too large to apply safely (over %u bytes or %u lines)", NG_PATCH_UNDO_BYTES, NG_PATCH_UNDO_LINES);
                bad = 1;
                break;
            }
            const char *what = keep_hit(g, off, l->len, stub_at, stub_bytes);
            if (what) {
                xml_refuse(u, "line %d (%#x) would change %s", line + 1, l->addr, what);
                bad = 1;
                break;
            }
            for (unsigned i = 0; i < n_defs() && !bad; i++)
                for (unsigned j = 0; in((int)i) && j < def_at(i)->lines && !bad; j++)
                    if (overlaps(off, l->len, def_at(i)->line[j].at, def_at(i)->line[j].bytes)) {
                        xml_refuse(u, "line %d (%#x) overlaps the built-in %s (in at this start)", line + 1, l->addr, def_at(i)->id);
                        bad = 1;
                    }
            for (int i = 0; i < ndone && !bad; i++)
                if (overlaps(off, l->len, done[i].at, done[i].bytes)) {
                    xml_refuse(u, "line %d (%#x) overlaps your \"%s\"", line + 1, l->addr, P.ent[done[i].ent].e.name);
                    bad = 1;
                }
        }
        if (bad)
            continue;
        if (same == line) {
            u->state = X_ALREADY;
            say("xml \"%s\" (%s, %d lines): already in place\n", u->e.name, f->shown, line);
            ndone = keep_lines(u, k, ndone);
            continue;
        }
        /* then the writes; what each line overwrites is kept first */
        say("xml \"%s\" (%s, %d lines):\n", u->e.name, f->shown, line);
        if (u->e.imagebase != NG_XML_BASE)
            say("  (its ImageBase is %#x: the addresses below are at %#x)\n", u->e.imagebase, NG_XML_BASE);
        pos = u->e.body;
        int n = 0, failed = 0;
        uint32_t nundo = 0, undo_off = 0;
        while (!failed && ng_xml_entry_line(&u->e, f->buf, &pos, &line_buf, lwhy, sizeof lwhy) == NG_XML_OK) {
            const struct ng_xml_line *l = &line_buf;
            const uint32_t off = l->addr - set->xml_base;
            char was[24], now[24];
            n++;
            if (io->rd(io->pid, io->base + off, cur, l->len) != 0) {
                failed = n;
                break;
            }
            if (!memcmp(cur, l->bytes, l->len))
                continue;
            if (nundo >= NG_PATCH_UNDO_LINES || undo_off + l->len > NG_PATCH_UNDO_BYTES) { /* sized above: never expected */
                failed = n;
                break;
            }
            memcpy(undo_bytes + undo_off, cur, l->len);
            undo[nundo].at = off, undo[nundo].bytes = l->len, undo[nundo].off = undo_off;
            nundo++, undo_off += l->len;
            hex(was, sizeof was, cur, l->len);
            hex(now, sizeof now, l->bytes, l->len);
            const int ok = put(io, off, l->bytes, l->len) == 0;
            say("  %#010x +%u: %s -> %s%s\n", l->addr, l->len, was, now, ok ? "" : "  WRITE FAILED");
            if (!ok)
                failed = n;
        }
        if (failed) {
            int back_ok = 1;
            for (uint32_t i = nundo; i-- > 0;)
                back_ok &= put(io, undo[i].at, undo_bytes + undo[i].off, undo[i].bytes) == 0;
            xml_refuse(u, back_ok ? "line %d could not be written: all of it put back"
                                  : "line %d could not be written and putting it back FAILED: close the game", failed);
            continue;
        }
        ndone = keep_lines(u, k, ndone);
        u->state = X_APPLIED;
        say("  applied\n");
    }
}

/* is this optional patch one that another one needs (no line of its own)? */
static int needed(const struct ng_patch_set *set, const char *id)
{
    for (unsigned k = 0; k < set->need_count; k++)
        if (!strcmp(set->need[k].needs, id))
            return 1;
    return 0;
}

/* the setting of the set's table that decides the optional patch `id` now (it has a line in settings.txt, or a value
 * not 0), or NULL: then its line patch_<id> decides */
static const struct ng_patch_switch *decided_by(const struct ng_patch_set *set, const char *id)
{
    for (unsigned k = 0; k < set->sw_count; k++) {
        const struct ng_patch_switch *w = &set->sw[k];
        if (!strcmp(w->id, id) && (sw_value(&P.given, w) != UNSET || sw_value(&P.cfg, w) != 0))
            return w;
    }
    return NULL;
}

/* the optional patches (common/ng_patch.h opt): each one wanted by its setting (set->sw, the rows vi_* of the game's
 * menu) or, while that setting has no line and is 0, by its line patch_<id>=1 in settings.txt, before the game's
 * rules run; one another needs is wanted with it and goes in first */
static void optional(void)
{
    const struct ng_patch_set *set = P.set;
    for (unsigned k = 0; k < set->sw_count; k++) {
        const struct ng_patch_switch *w = &set->sw[k];
        const int i = ng_patch_find(set, w->id);
        if (i >= (int)set->count && i < NG_PATCH_MAX && sw_value(&P.cfg, w) == w->value) {
            snprintf(P.with[i], sizeof P.with[i], "setting %s = %d", w->name, (int)w->value);
            P.plan.want[i] = 1, P.plan.note[i] = P.with[i];
        }
    }
    for (unsigned c = 0; c < P.lines; c++) {
        const char *id = P.line_id[c];
        const struct ng_patch_switch *by = decided_by(set, id);
        if (by) {
            say("settings.txt: patch_%s=%d: the setting %s decides it (%s=%d)\n", id, P.line_on[c], by->name, by->name,
                (int)sw_value(&P.cfg, by));
            continue;
        }
        const int i = ng_patch_find(set, id);
        if (i < 0 || (unsigned)i < set->count || needed(set, id)) {
            say("settings.txt: patch_%s=%d: %s\n", id, P.line_on[c],
                i < 0                     ? "no optional patch has this id: nothing"
                : (unsigned)i < set->count ? "a patch NG's own settings decide: the line changes nothing"
                                          : "a part of other optional patches: it comes with them, not by a line");
            continue;
        }
        if (P.line_on[c] && i < NG_PATCH_MAX)
            P.plan.want[i] = 1, P.plan.note[i] = "its line in settings.txt", P.line_in[i] = 1;
    }
    for (unsigned k = 0; k < set->need_count; k++) {
        const int i = ng_patch_find(set, set->need[k].id), j = ng_patch_find(set, set->need[k].needs);
        if (i < (int)set->count || j < (int)set->count || i >= NG_PATCH_MAX || j >= NG_PATCH_MAX)
            continue;
        P.plan.needs[i] = (int8_t)j;
        if (P.plan.want[i] && !P.plan.want[j]) {
            snprintf(P.with[j], sizeof P.with[j], "with %s", set->need[k].id);
            P.plan.want[j] = 1, P.plan.note[j] = P.with[j];
        }
    }
}

static void live_launch(void);

void ng_patch_launch(const struct ng_game *game, const struct ng_patch_io *io, long long direct_bytes, int budget_places,
                     uint32_t stub_at, uint32_t stub_bytes)
{
    if (!P.prepared) {
        ng_cfg_defaults(&P.cfg);
        P.prepared = 1;
    }
    P.ran = 1;
    P.set = set_for(game->title_id, game->version);
    P.game = game;
    memset(P.result, 0, sizeof P.result);
    memset(P.planned_out, 0, sizeof P.planned_out);
    memset(P.live_gave, -1, sizeof P.live_gave);
    memset(P.line_in, 0, sizeof P.line_in);
    memset(P.gave_at_start, 0, sizeof P.gave_at_start);
    P.live_writes = 0;
    W.io = *io, W.io_set = 1, W.gate_done = 0; /* for the watch line (ng_patch_watch): read only, later */
    if (!P.set) {
        snprintf(P.summary, sizeof P.summary, "no patch table for %s %s", game->title_id, game->version);
        say("%s\n", P.summary);
        write_log();
        return;
    }
    if (P.set->count + P.set->opt_count > NG_PATCH_MAX) {
        snprintf(P.summary, sizeof P.summary, "the patch tables have more than %d patches: none applied", NG_PATCH_MAX);
        write_log();
        return;
    }
    const struct ng_patch_env env = {
        .cfg = &P.cfg,
        .model = P.decided ? P.model : model_of(direct_bytes),
        .told_base = P.decided && P.told,
        .direct_mib = direct_bytes >> 20,
        .budget_places = budget_places,
        .pid = io->pid,
        .base = io->base,
        .image_end = game->image_end,
        .rd = io->rd,
    };
    memset(&P.plan, 0, sizeof P.plan);
    memset(P.plan.needs, -1, sizeof P.plan.needs);
    optional();
    P.set->rules(P.set, &env, &P.plan);
    snprintf(P.summary, sizeof P.summary, "%s", P.plan.summary);
    say("plan: %s\n", P.summary);
    if (P.set->count + P.set->opt_count + NG_PATCH_MADE > NG_PATCH_MAX) { /* the made ones have no place: none of them */
        memset(P.plan.made, 0, sizeof P.plan.made);
        say("the patch table leaves no room for the patches made at the start: none of them\n");
    }

    /* what others need goes first, then the rest in the table's order, the made ones last */
    const unsigned n = n_defs();
    uint8_t first[NG_PATCH_MAX] = { 0 };
    for (unsigned i = 0; i < n; i++)
        if (P.plan.want[i] && P.plan.needs[i] >= 0)
            first[(int)P.plan.needs[i]] = 1;
    for (int pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < n; i++)
            if (P.plan.want[i] && first[i] == !pass)
                apply_one(io, (int)i);
    /* a patch that came only with others (ng_patch_decide: "with <id>") and that none of them uses after all, each of
     * them refused: out again, its lines the game's. Left in, it was a part of a patch the settings do not have (the
     * line No Bloom and No lens flare share, with No Bloom refused beside the game's FPS counter and No lens flare
     * off). Only what this start wrote: one found in place is an earlier run's */
    for (unsigned j = 0; j < n; j++) {
        if (!first[j] || P.result[j] != R_APPLIED || P.plan.note[j] != P.with[j] || strncmp(P.with[j], "with ", 5))
            continue;
        int used = 0;
        for (unsigned i = 0; i < n; i++)
            used |= P.plan.want[i] && P.plan.needs[i] == (int)j && in((int)i);
        if (used)
            continue;
        const struct ng_patch_def *d = def_at(j);
        int back_ok = 1;
        for (unsigned a = d->lines; a-- > 0;) /* newest first */
            back_ok &= put(io, d->line[a].at, d->line[a].was, d->line[a].bytes) == 0;
        refuse((int)j, back_ok ? "no patch that needs it is in: its lines put back"
                               : "no patch that needs it is in, and putting its lines back FAILED: close the game");
    }
    for (unsigned i = 0; i < n; i++) {
        const struct ng_patch_def *d = def_at(i);
        if (!P.plan.want[i] && P.plan.note[i])
            refuse((int)i, "%s", P.plan.note[i]);
        if (P.result[i] != R_NONE)
            say("%s (%s; by %s): %s: %s\n", d->id, d->name, d->credit,
                P.result[i] == R_APPLIED ? "applied" : P.result[i] == R_ALREADY ? "already in place" : "refused",
                P.result[i] == R_REFUSED ? P.why[i] : P.plan.note[i] ? P.plan.note[i] : "");
        else if (i >= P.set->count && i < P.set->count + P.set->opt_count) { /* an optional one, off: how to turn it on */
            if (needed(P.set, d->id))
                say("%s (%s; by %s): off: it comes with the patches that need it\n", d->id, d->name, d->credit);
            else
                say("%s (%s; by %s): off: the line patch_%s=1 in settings.txt turns it on\n", d->id, d->name, d->credit, d->id);
        }
    }
    apply_xml(game, io, stub_at, stub_bytes);
    live_launch();
    write_log();
}

/* --- while the game runs: the live patches (common/ng_patch.h struct ng_patch_live) ---
 * The game is held (the caller does that). Out: every line that is not in the code padding goes back to the game's
 * bytes, newest first; a line in the padding (a cave) stays: a thread may be inside it, and nothing jumps there once its
 * hooks are the game's again. In: the checks of the start (one of a group at a time, no shared bytes, no place planned
 * for NG's pieces, no player's XML entry on its lines), every line holds the game's bytes or the patch's, or, for a
 * cave, another of its group's left there; then in the table's order (the cave before its hook), all or none. Every
 * write is read back; a failure puts back what was written, newest first */

static int live_index(const struct ng_patch_live *e)
{
    const int i = ng_patch_find(P.set, e->id);
    return i >= 0 && (unsigned)i < n_defs() ? i : -1;
}

static int32_t live_value(const struct ng_patch_live *e, const struct ng_cfg *cfg)
{
    int32_t v;
    memcpy(&v, (const char *)cfg + e->offset, sizeof v);
    return v;
}

static int live_wants(const struct ng_patch_live *e, const struct ng_cfg *cfg)
{
    return live_value(e, cfg) == e->value;
}

/* what patch i of live entry e is asked to be now: 1 in, 0 out. A patch its own line patch_<id> put in at the launch is
 * not the row's to take out: it stays asked for until the row's value differs from the launch's; from then the row
 * decides, as it does at the next start (its setting then has a line: decided_by) */
static int live_wanted(const struct ng_patch_live *e, const struct ng_cfg *cfg, int i)
{
    if (P.line_in[i] && live_value(e, cfg) != live_value(e, &P.cfg))
        P.line_in[i] = 0;
    return P.line_in[i] || live_wants(e, cfg);
}

static int in_pad(const struct ng_patch_line *l)
{
    return P.game && l->at >= P.game->pad_lo && l->at + l->bytes <= P.game->pad_hi;
}

/* a cave of another patch of d's group, left in the padding when that one went out: its bytes differ from d's in one
 * run of at most 4 bytes (an instruction's immediate: the same instruction starts, games/<name>/patches.c live), and
 * that patch is not in */
static int cave_of_group(const struct ng_patch_def *d, const struct ng_patch_line *l, const uint8_t *have)
{
    if (!d->group || !in_pad(l))
        return 0;
    for (unsigned j = 0; j < n_defs(); j++) {
        const struct ng_patch_def *o = def_at(j);
        if (o == d || o->group != d->group || in((int)j))
            continue;
        for (unsigned b = 0; b < o->lines; b++) {
            const struct ng_patch_line *m = &o->line[b];
            if (m->at != l->at || m->bytes != l->bytes || memcmp(have, m->now, l->bytes))
                continue;
            int first = -1, last = -1;
            for (unsigned k = 0; k < l->bytes; k++)
                if (m->now[k] != l->now[k]) {
                    if (first < 0)
                        first = (int)k;
                    last = (int)k;
                }
            return first < 0 || last - first < 4;
        }
    }
    return 0;
}

static int live_xml_hit(const struct ng_patch_def *d)
{
    for (int k = 0; k < P.ents; k++) {
        const struct entry *u = &P.ent[k];
        if (u->state != X_APPLIED && u->state != X_ALREADY)
            continue;
        for (unsigned a = 0; a < d->lines; a++) {
            struct run_hit h = { d->line[a].at, d->line[a].bytes };
            if (each_line(u, run_line, &h))
                return k;
        }
    }
    return -1;
}

static uint8_t live_old[NG_PATCH_LINES][128]; /* the bytes each line held before a live write: put back on a failure */

/* lines wrote[0 .. n) back to live_old, newest first */
static int live_undo(const struct ng_patch_io *io, const struct ng_patch_def *d, const uint16_t *wrote, unsigned n)
{
    int ok = 1;
    while (n--)
        ok &= put(io, d->line[wrote[n]].at, live_old[wrote[n]], d->line[wrote[n]].bytes) == 0;
    return ok;
}

/* patch i out: 1 = out (or was not in), 0 = refused (P.why) */
static int live_out(const struct ng_patch_io *io, int i)
{
    const struct ng_patch_def *d = def_at((unsigned)i);
    uint16_t wrote[NG_PATCH_LINES];
    unsigned n = 0;
    if (d->lines > NG_PATCH_LINES) {
        snprintf(P.why[i], sizeof P.why[i], "more than %d lines: stays in until the next start", NG_PATCH_LINES);
        return 0;
    }
    for (unsigned a = 0; a < d->lines; a++) {
        const struct ng_patch_line *l = &d->line[a];
        if (in_pad(l))
            continue;
        if (l->bytes > sizeof live_old[0] || io->rd(io->pid, io->base + l->at, live_old[a], l->bytes) != 0) {
            snprintf(P.why[i], sizeof P.why[i], "%#x cannot be read: stays in until the next start", l->at);
            return 0;
        }
        if (memcmp(live_old[a], l->now, l->bytes) && memcmp(live_old[a], l->was, l->bytes)) {
            snprintf(P.why[i], sizeof P.why[i], "%#x holds neither the game's bytes nor the patch's (another tool's): stays "
                     "in until the next start", l->at);
            return 0;
        }
    }
    for (unsigned a = d->lines; a-- > 0;) { /* newest first: the hooks before what they jump to */
        const struct ng_patch_line *l = &d->line[a];
        if (in_pad(l) || !memcmp(live_old[a], l->was, l->bytes))
            continue;
        wrote[n++] = (uint16_t)a;
        if (put(io, l->at, l->was, l->bytes) != 0) {
            const int back = live_undo(io, d, wrote, n);
            snprintf(P.why[i], sizeof P.why[i], back ? "%#x could not be written: all of it put back, in until the next start"
                                                     : "%#x could not be written and putting it back FAILED: close the game",
                     l->at);
            return 0;
        }
    }
    P.result[i] = R_OUT;
    snprintf(P.why[i], sizeof P.why[i], "taken out while the game ran (its code in the code padding stays)");
    return 1;
}

/* patch i in: 1 = in, 0 = refused (P.why) */
static int live_in(const struct ng_patch_io *io, int i, const struct ng_patch_live *e)
{
    const struct ng_patch_def *d = def_at((unsigned)i);
    char *why = P.why[i];
    const size_t cap = sizeof P.why[i];
    if (d->lines > NG_PATCH_LINES || !d->stock_known) {
        snprintf(why, cap, "not for a live write: at the next start");
        return 0;
    }
    if (P.plan.needs[i] >= 0 && !in(P.plan.needs[i])) {
        snprintf(why, cap, "needs %s, which is not in: at the next start", def_at((unsigned)P.plan.needs[i])->id);
        return 0;
    }
    for (unsigned j = 0; j < n_defs(); j++) {
        if ((int)j == i || !in((int)j))
            continue;
        const struct ng_patch_def *o = def_at(j);
        if (e->apart && !strncmp(o->id, e->apart, strlen(e->apart))) {
            snprintf(why, cap, "not while %s is in: at the next start", o->id);
            return 0;
        }
        if (d->group && o->group == d->group) {
            snprintf(why, cap, "one of its kind at a time: %s is in", o->id);
            return 0;
        }
        for (unsigned a = 0; a < d->lines; a++)
            for (unsigned b = 0; b < o->lines; b++)
                if (overlaps(d->line[a].at, d->line[a].bytes, o->line[b].at, o->line[b].bytes)) {
                    snprintf(why, cap, "shares bytes with %s at %#x: at the next start", o->id, d->line[a].at);
                    return 0;
                }
    }
    for (unsigned a = 0; a < d->lines; a++)
        if (planned_place(d->line[a].at, d->line[a].bytes)) {
            snprintf(why, cap, "its line at %#x is in %s", d->line[a].at, planned_place(d->line[a].at, d->line[a].bytes));
            return 0;
        }
    const int x = live_xml_hit(d);
    if (x >= 0) {
        char name[41]; /* its own copy: `why` and the name are both in P, and GCC 15 takes them for overlapping */
        snprintf(name, sizeof name, "%.40s", P.ent[x].e.name);
        snprintf(why, cap, "a player's XML patch (\"%s\") is on its lines", name);
        return 0;
    }
    unsigned now = 0;
    for (unsigned a = 0; a < d->lines; a++) {
        const struct ng_patch_line *l = &d->line[a];
        if (l->bytes > sizeof live_old[0] || io->rd(io->pid, io->base + l->at, live_old[a], l->bytes) != 0) {
            snprintf(why, cap, "%#x cannot be read: at the next start", l->at);
            return 0;
        }
        if (!memcmp(live_old[a], l->now, l->bytes))
            now++;
        else if (memcmp(live_old[a], l->was, l->bytes) && !cave_of_group(d, l, live_old[a])) {
            snprintf(why, cap, "%#x holds neither the game's bytes nor the patch's (another tool's): at the next start", l->at);
            return 0;
        }
    }
    if (now < d->lines) {
        uint16_t wrote[NG_PATCH_LINES];
        unsigned n = 0;
        for (unsigned a = 0; a < d->lines; a++) { /* the table's order: a hook after the code it jumps to */
            const struct ng_patch_line *l = &d->line[a];
            if (!memcmp(live_old[a], l->now, l->bytes))
                continue;
            wrote[n++] = (uint16_t)a;
            if (put(io, l->at, l->now, l->bytes) != 0) {
                const int back = live_undo(io, d, wrote, n);
                snprintf(why, cap, back ? "%#x could not be written: all of it put back" : "%#x could not be written and "
                                                                                           "putting it back FAILED: close the game",
                         l->at);
                return 0;
            }
        }
    }
    P.result[i] = now == d->lines ? R_ALREADY : R_APPLIED;
    P.plan.note[i] = "put in while the game ran";
    why[0] = 0;
    return 1;
}

static int live_on(void)
{
    return P.ran && P.set && P.game && W.io_set;
}

/* what a live patch asks for: -1 nothing (in as cfg wants, or refused for that state already), 0 out, 1 in. A patch as
 * cfg wants it forgets its refusal: the other state is tried again when asked for */
static int live_due(const struct ng_patch_live *e, const struct ng_cfg *cfg, int *index)
{
    const int i = live_index(e);
    *index = i;
    if (i < 0)
        return -1;
    const int want = live_wanted(e, cfg, i);
    if (want == in(i)) {
        P.live_gave[i] = -1, P.gave_at_start[i] = 0;
        return -1;
    }
    return P.live_gave[i] == want ? -1 : want;
}

int ng_patch_live_due(const struct ng_cfg *cfg)
{
    int i;
    for (unsigned k = 0; live_on() && k < P.set->live_count; k++)
        if (live_due(&P.set->live[k], cfg, &i) >= 0)
            return 1;
    return 0;
}

int ng_patch_live(const struct ng_cfg *cfg, char *said, size_t cap)
{
    int changed = 0;
    size_t n = 0;
    if (cap)
        said[0] = 0;
    if (!live_on())
        return 0;
    for (int pass = 0; pass < 2; pass++) /* every patch out first: a patch of the same group goes in after */
        for (unsigned k = 0; k < P.set->live_count; k++) {
            const struct ng_patch_live *e = &P.set->live[k];
            int i;
            const int want = live_due(e, cfg, &i);
            if (want != pass)
                continue;
            const int ok = want ? live_in(&W.io, i, e) : live_out(&W.io, i);
            if (ok)
                changed++, P.live_writes++;
            else
                P.live_gave[i] = (int8_t)want;
            say("live: %s %s: %s\n", def_at((unsigned)i)->id, want ? "in" : "out", ok ? "done" : P.why[i]);
            const int w = n < cap ? snprintf(said + n, cap - n, "%s%s %s%s%s", n ? ", " : "", def_at((unsigned)i)->id,
                                            want ? "in" : "out", ok ? "" : " refused: ", ok ? "" : P.why[i]) : 0;
            if (w > 0)
                n = n + (size_t)w < cap ? n + (size_t)w : cap - 1;
        }
    return changed; /* patches.txt after the game runs again (ng_patch_live_log): no disk write while it is held */
}

void ng_patch_live_log(void)
{
    write_log();
}

/* The live patches as the launch left them: a patch its row wanted that the launch did not put in (another tool's
 * bytes, a player's XML entry on its lines, a rule of the game's) counts as refused for that state, as a live write
 * refused would: no hold is asked for it until the row asks for the other state. The row is as the start ran it, so it
 * does not wait (gave_at_start). A patch its own line put in stays a line's (P.line_in) only while it is in */
static void live_launch(void)
{
    for (unsigned k = 0; k < P.set->live_count; k++) {
        const struct ng_patch_live *e = &P.set->live[k];
        const int i = live_index(e);
        if (i < 0)
            continue;
        P.line_in[i] &= (uint8_t)in(i);
        if (!live_wants(e, &P.cfg) || in(i))
            continue;
        P.live_gave[i] = 1, P.gave_at_start[i] = 1;
        if (P.result[i] != R_REFUSED)
            snprintf(P.why[i], sizeof P.why[i], "not put in at the start");
        say("live: %s in: refused at the start, not tried while the game runs until its row asks for it again\n",
            def_at((unsigned)i)->id);
    }
}

void ng_patch_live_refused(const struct ng_cfg *cfg, const char *why)
{
    for (unsigned k = 0; live_on() && k < P.set->live_count; k++) {
        int i;
        const int want = live_due(&P.set->live[k], cfg, &i);
        if (want < 0)
            continue;
        P.live_gave[i] = (int8_t)want;
        snprintf(P.why[i], sizeof P.why[i], "%s: at the next start", why);
        say("live: %s %s: %s\n", def_at((unsigned)i)->id, want ? "in" : "out", P.why[i]);
    }
    write_log();
}

int ng_patch_live_row(const char *name)
{
    for (unsigned g = 0; g < ng_patch_set_count; g++)
        for (unsigned k = 0; k < ng_patch_sets[g]->live_count; k++)
            if (!strcmp(ng_patch_sets[g]->live[k].name, name))
                return 1;
    return 0;
}

int ng_patch_live_waits(const struct ng_cfg *cfg, const char *name)
{
    if (!live_on())
        return -1;
    for (unsigned k = 0; k < P.set->live_count; k++) {
        const struct ng_patch_live *e = &P.set->live[k];
        const int i = live_index(e);
        if (!strcmp(e->name, name) && i >= 0 && live_wanted(e, cfg, i) != in(i) && P.live_gave[i] == live_wanted(e, cfg, i) &&
            !P.gave_at_start[i])
            return 1;
    }
    return 0;
}

int ng_patch_status(char *out, size_t cap)
{
    size_t n = 0;
#define ADD(...) \
    do { \
        const int k_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        if (k_ < 0 || (size_t)k_ >= cap - n) { \
            out[n] = 0; \
            return (int)n; \
        } \
        n += (size_t)k_; \
    } while (0)
    if (!cap)
        return 0;
    out[0] = 0;
    if (W.pad[0])
        ADD("padding=%s\n", W.pad);
    if (W.probe[0])
        ADD("padding_at_probe=%s\n", W.probe);
    if (W.watch[0])
        ADD("%s\n", W.watch);
    if (!P.ran) {
        ADD("patch_plan=not applied: the launch did not reach the game's start\n");
        return (int)n;
    }
    ADD("patch_plan=%s\n", P.summary);
    if (live_on() && P.set->live_count) {
        ADD("patch_live=%u written while the game ran; waiting for the next start:", P.live_writes);
        int any = 0;
        for (unsigned i = 0; i < n_defs(); i++)
            if (P.live_gave[i] >= 0) {
                ADD("%s %s %s (%s)", any ? "," : "", def_at(i)->id, P.live_gave[i] ? "in" : "out", P.why[i]);
                any = 1;
            }
        ADD("%s\n", any ? "" : " none");
    }
    for (unsigned i = 0; P.set && i < n_defs(); i++) {
        if (P.result[i] == R_NONE)
            continue;
        if (P.result[i] == R_REFUSED)
            ADD("patch_%s=refused: %s\n", def_at(i)->id, P.why[i]);
        else if (P.result[i] == R_OUT)
            ADD("patch_%s=out: %s\n", def_at(i)->id, P.why[i]);
        else
            ADD("patch_%s=%s%s%s\n", def_at(i)->id, P.result[i] == R_APPLIED ? "applied" : "already",
                P.plan.note[i] ? ": " : "", P.plan.note[i] ? P.plan.note[i] : "");
    }
    int c[6] = { 0 };
    for (int k = 0; k < P.ents; k++)
        c[P.ent[k].state]++;
    if (P.ents)
        ADD("patch_xml=%d applied, %d already, %d refused, %d off, %d not usable; details in %s\n", c[X_APPLIED], c[X_ALREADY],
            c[X_REFUSED], c[X_OFF] + c[X_WANT], c[X_NA], P.log_path);
    /* each entry by its id, as ps5-mvfg's list: the line xml_<id>=1 or 0 in settings.txt turns it on or off */
    static const char *const state[] = { "not usable", "off", "on", "applied", "already in place", "refused" };
    for (int k = 0; k < P.ents; k++) {
        const struct entry *u = &P.ent[k];
        const int why = u->why[0] && (u->state == X_NA || u->state == X_REFUSED);
        ADD("xml_%08x=%s%s%.60s (%s); \"%.48s\" in %s\n", u->e.id, state[u->state], why ? ": " : "", why ? u->why : "",
            u->chosen >= 0 ? "set in settings.txt" : "by xml_patches", u->e.name, P.file[u->file].shown);
    }
#undef ADD
    return (int)n;
}

int ng_patch_xml_note(char *out, size_t cap)
{
    if (!cap)
        return 0;
    out[0] = 0;
    if (!P.ran)
        return 0;
    const int level = NG_SW(&P.cfg, xml_patches);
    int files = 0, folder = 0, play = 0, in = 0, first = -1;
    for (int f = 0; f < P.files; f++) /* the files for this game XML Patches reads */
        files += !P.file[f].psp || level >= 2;
    for (int k = 0; k < P.ents; k++) {
        const struct entry *u = &P.ent[k];
        const int psp = P.file[u->file].psp;
        folder += !psp;
        /* in play: what xml_patches (or its own line) asked for; one not usable counts where its file is asked for */
        if (u->state == X_OFF || (u->state == X_NA && (level == 0 || (psp && level < 2))))
            continue;
        play++;
        if (u->state == X_APPLIED || u->state == X_ALREADY)
            in++;
        else if (first < 0)
            first = k;
    }
    int n;
    if (level == 0)
        n = folder ? snprintf(out, cap, "XML Patches is None: the %d patch%s in %s %s not applied.", folder,
                              folder == 1 ? "" : "es", P.in_dir, folder == 1 ? "was" : "were")
                   : 0;
    else if (!play && !files)
        n = level >= 2 ? snprintf(out, cap, "XML Patches is on, but neither %s nor the PS Patch System's file holds a "
                                            "patch for this game.", P.in_dir)
                       : snprintf(out, cap, "XML Patches is on, but %s holds no .xml file for this game.", P.in_dir);
    else if (!play)
        n = 0; /* every entry off by its own line */
    else {
        n = snprintf(out, cap, "XML Patches: %d of %d applied.", in, play);
        if (first >= 0 && n > 0 && (size_t)n < cap) {
            const struct entry *u = &P.ent[first];
            n += snprintf(out + n, cap - (size_t)n, " \"%.32s\" not: %.60s.", u->e.name,
                          u->why[0] ? u->why : u->state == X_WANT ? "the game's start was not reached" : "refused");
        }
    }
    return n < 0 ? 0 : (size_t)n < cap ? n : (int)cap - 1;
}

int ng_patch_result(int index, const char **why)
{
    if (index < 0 || index >= NG_PATCH_MAX)
        return 0;
    if (why)
        *why = P.why[index];
    return P.result[index];
}

int ng_patch_planned_out(char *out, size_t cap)
{
    int n = 0;
    size_t k = 0;
    if (cap)
        out[0] = 0;
    for (unsigned i = 0; i < n_defs(); i++) {
        if (!P.planned_out[i])
            continue;
        const int w = k < cap ? snprintf(out + k, cap - k, "%s%s", n ? ", " : "", def_at(i)->name) : 0;
        if (w > 0)
            k = k + (size_t)w < cap ? k + (size_t)w : cap - 1;
        n++;
    }
    return n;
}

int ng_patch_xml_result(int index, const char **name, const char **why)
{
    if (index < 0 || index >= P.ents)
        return -1;
    if (name)
        *name = P.ent[index].e.name;
    if (why)
        *why = P.ent[index].why;
    return P.ent[index].state;
}

int ng_patch_apply_def(const struct ng_patch_io *io, const struct ng_patch_def *d, char *why, size_t cap)
{
    if (d->lines > NG_PATCH_LINES) {
        snprintf(why, cap, "more than %d lines", NG_PATCH_LINES);
        return R_REFUSED;
    }
    for (unsigned j = 0; P.set && j < n_defs(); j++) /* the built-in patches in at this start */
        for (unsigned a = 0; in((int)j) && a < d->lines; a++)
            for (unsigned b = 0; b < def_at(j)->lines; b++)
                if (overlaps(d->line[a].at, d->line[a].bytes, def_at(j)->line[b].at, def_at(j)->line[b].bytes)) {
                    snprintf(why, cap, "shares bytes with %s at %#x", def_at(j)->id, d->line[a].at);
                    return R_REFUSED;
                }
    const int r = lines_apply(io, d, why, cap);
    say("%s (%s; by %s): %s%s%s\n", d->id, d->name, d->credit, r == R_APPLIED ? "applied" : r == R_ALREADY ? "already in place" : "refused",
        r == R_REFUSED ? ": " : "", r == R_REFUSED ? why : "");
    write_log();
    return r;
}

void ng_patch_watch(long long now_ms, int ended, int (*rd)(pid_t pid, uint64_t at, void *buf, size_t n))
{
    const struct ng_patch_set *set = P.set;
    if (!P.ran || !set || !set->watch)
        return;
    struct ng_patch_io io = W.io; /* the launch's game, read through the watch's own reader */
    if (rd)
        io.rd = rd;
    const struct ng_patch_env env = { .cfg = &P.cfg, .model = P.model, .told_base = P.told, .pid = io.pid,
                                      .base = io.base, .rd = io.rd };
    char line[sizeof W.watch];
    if (ended) { /* nothing is read from a game that has gone: the last reading stays, with its age */
        if (W.watch_ms && W.watch[0]) {
            const size_t len = strlen(W.watch);
            snprintf(W.watch + len, sizeof W.watch - len, " (read %lld s before the game ended)",
                     (now_ms - W.watch_ms) / 1000);
            W.watch_ms = 0;
        } else if (!W.watch[0] && set->watch(set, &env, P.result, "not read while the game ran: it is read once a "
                                             "minute while NG's core is in", line, sizeof line) > 0)
            snprintf(W.watch, sizeof W.watch, "%s", line);
        return;
    }
    if (!W.io_set)
        return;
    if (!W.gate_done) { /* once a start: the version's own check, not only at a start with XML entries */
        version_gate(set, &io, W.gate, sizeof W.gate);
        W.gate_done = 1;
    }
    if (set->watch(set, &env, P.result, W.gate[0] ? W.gate : NULL, line, sizeof line) > 0) {
        snprintf(W.watch, sizeof W.watch, "%s", line);
        W.watch_ms = W.gate[0] ? 0 : now_ms;
    }
}

int ng_patch_apply_alone(const struct ng_game *game, const struct ng_patch_io *io, char *why, size_t cap)
{
    const struct ng_patch_set *set = set_for(game->title_id, game->version);
    const int i = set && set->alone ? ng_patch_find(set, set->alone) : -1;
    if (i < 0) {
        snprintf(why, cap, "this game has no such patch");
        return R_REFUSED;
    }
    const struct ng_patch_def *d = (unsigned)i < set->count ? &set->patch[i] : &set->opt[(unsigned)i - set->count];
    if (!d->stock_known) {
        snprintf(why, cap, "the bytes the game ships at its places are not known yet");
        return R_REFUSED;
    }
    return ng_patch_apply_def(io, d, why, cap);
}

int ng_patch_state_alone(const struct ng_game *game, const struct ng_patch_io *io, char *why, size_t cap)
{
    const struct ng_patch_set *set = set_for(game->title_id, game->version);
    const int i = set && set->alone ? ng_patch_find(set, set->alone) : -1;
    if (i < 0) {
        snprintf(why, cap, "this game has no such patch");
        return R_REFUSED;
    }
    const struct ng_patch_def *d = (unsigned)i < set->count ? &set->patch[i] : &set->opt[(unsigned)i - set->count];
    unsigned now = 0;
    for (unsigned a = 0; a < d->lines; a++) { /* lines_apply's check, nothing written */
        const struct ng_patch_line *l = &d->line[a];
        if (l->bytes > sizeof cur || io->rd(io->pid, io->base + l->at, cur, l->bytes) != 0) {
            snprintf(why, cap, "%#x cannot be read", l->at);
            return R_REFUSED;
        }
        if (!memcmp(cur, l->now, l->bytes))
            now++;
        else if (!d->stock_known || memcmp(cur, l->was, l->bytes)) {
            snprintf(why, cap, "%#x holds %02x, neither the game's byte nor the patch's", l->at, cur[0]);
            return R_REFUSED;
        }
    }
    return now == d->lines ? R_ALREADY : R_NONE;
}
