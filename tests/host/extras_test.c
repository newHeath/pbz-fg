/* extras_test.c - host test of the loader's extras: the hitch recorder's file and summary (loader/hitch.c), the presets
 * (loader/preset.c), the report bundle and the heat warning (loader/report.c), the report's timeline (loader/timeline.c).
 * Built twice: release and debug.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * argv[1]: an empty folder to write in. The zip it leaves there (report.zip) is checked again by Python's zipfile in the
 * Makefile.
 */
#define _GNU_SOURCE /* memmem */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../common/ng_inject.h"
#include "../../common/ng_patch.h"
#include "../../common/ng_switch.h"
#include "../../loader/hitch.h"
#include "../../loader/preset.h"
#include "../../loader/report.h"
#include "../../loader/restart.h"
#include "../../loader/screen.h"
#include "../../loader/timeline.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

static char dir[256];

static char *path(const char *name)
{
    static char p[4][512];
    static int k;
    k = (k + 1) % 4;
    snprintf(p[k], sizeof p[k], "%s/%s", dir, name);
    return p[k];
}

static long file_text(const char *name, char *out, size_t cap)
{
    FILE *f = fopen(path(name), "rb");
    if (!f)
        return -1;
    const size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    return (long)n;
}

static int count_lines(const char *text, const char *starting)
{
    int n = 0;
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        n += !strncmp(p, starting, strlen(starting));
    return n;
}

static void put_file(const char *name, const char *text)
{
    FILE *f = fopen(path(name), "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* the core's side, as core/hitch.c writes it */
static struct ng_hitch ring;
static void core_frame(uint32_t at_ms, uint32_t us, uint32_t flags)
{
    const uint32_t n = ring.count;
    ring.e[n % NG_HITCH_RING].at_ms = at_ms;
    ring.e[n % NG_HITCH_RING].word = us | flags;
    ring.count = n + 1;
    ring.late += !!(flags & NG_HITCH_LATE);
    if (us > ring.worst_us)
        ring.worst_us = us;
}

static void test_hitches(void)
{
    static char text[1 << 20], line[1024];
    char hp[512], pp[512]; /* path() keeps only its last four answers */
    snprintf(hp, sizeof hp, "%s", path("hitches.txt"));
    snprintf(pp, sizeof pp, "%s", path("hitches-prev.txt"));
    put_file("hitches.txt", "an older game's\n");
    ng_hitch_begin(hp, pp);
    EXPECT(file_text("hitches-prev.txt", text, sizeof text) > 0 && !strcmp(text, "an older game's\n"));
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "no frame measured yet"));

    /* 30 FPS aimed at (33.3 ms): ten seconds of even frames, taken twice a second as the loader does */
    memset(&ring, 0, sizeof ring);
    ring.aim_us = 33333;
    uint32_t at = 0;
    for (int tick = 0; tick < 20; tick++) {
        for (int i = 0; i < 15; i++, at += 33)
            core_frame(at, 33333, 1u << NG_HITCH_GEN_SHIFT);
        ng_hitch_take(&ring, hp, pp);
    }
    /* then one second with four hitches of 100 ms (MOTION, GPU 2 behind, queue, scene, memory) among 6 frames */
    at = 10000;
    for (int i = 0; i < 4; i++, at += 100)
        core_frame(at, 100000, NG_HITCH_LATE | 1u << NG_HITCH_GEN_SHIFT | 2u << NG_HITCH_LAG_SHIFT | NG_HITCH_QUEUE |
                                   (i == 1 ? NG_HITCH_SCENE | NG_HITCH_MEMORY : 0));
    for (int i = 0; i < 6; i++, at += 33)
        core_frame(at, 33333, 2u << NG_HITCH_GEN_SHIFT);
    ng_hitch_take(&ring, hp, pp);
    at = 11000;
    for (int i = 0; i < 30; i++, at += 33) /* the next second ends the slow one */
        core_frame(at, 33333, 2u << NG_HITCH_GEN_SHIFT);
    ng_hitch_take(&ring, hp, pp);
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0);
    EXPECT(count_lines(text, "#") == 5 && count_lines(text, "  ") == 4); /* the head, four hitches */
    EXPECT(strstr(text, "| MOTION | gpu 2 | queue | scene | memory\n") && strstr(text, "  100.0 ms | aim  33.3 ms | MOTION"));
    EXPECT(ng_hitch_status(line, sizeof line) > 0);
    EXPECT(strstr(line, "hitches=4 ") && strstr(line, "worst 100.0 ms") && strstr(line, "frames 340,") &&
           strstr(line, "not read in time 0"));
    /* the slowest 1 % of 340 frames: three, all 100 ms; the lowest second: 10 frames in 0.6 s */
    EXPECT(strstr(line, "1% low of the last minute 10.0 FPS"));
    EXPECT(strstr(line, "lowest FPS 16.7 "));

    /* the loader came late: more than the ring holds was written; the oldest are counted as not read */
    for (int i = 0; i < 100; i++, at += 33)
        core_frame(at, 33333, 1u << NG_HITCH_GEN_SHIFT);
    ng_hitch_take(&ring, hp, pp);
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "frames 386,") && strstr(line, "not read in time 54"));

    /* the 1 % low is of the last minute only: two minutes later the hitches are out of it */
    for (int s = 0; s < 61; s++) {
        for (int i = 0; i < 30; i++, at += 33)
            core_frame(at, 33333, 1u << NG_HITCH_GEN_SHIFT);
        ng_hitch_take(&ring, hp, pp);
    }
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "1% low of the last minute 30.0 FPS") &&
           strstr(line, "hitches=4 ") && strstr(line, "lowest FPS 16.7 "));

    /* a pause: no entries for 20 s. It is no slow second */
    at += 20000;
    for (int s = 0; s < 3; s++) {
        for (int i = 0; i < 30; i++, at += 33)
            core_frame(at, 33333, 1u << NG_HITCH_GEN_SHIFT);
        ng_hitch_take(&ring, hp, pp);
    }
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "lowest FPS 16.7 "));

    /* the cap: hitches past NG_HITCH_FILE_MAX are counted, not written */
    for (int k = 0; k < 150; k++) {
        for (int i = 0; i < 40; i++, at += 100)
            core_frame(at, 100000, NG_HITCH_LATE | 2u << NG_HITCH_GEN_SHIFT);
        ng_hitch_take(&ring, hp, pp);
    }
    struct stat st;
    EXPECT(stat(hp, &st) == 0 && st.st_size <= (off_t)NG_HITCH_FILE_MAX && st.st_size > (off_t)NG_HITCH_FILE_MAX - 200);
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0 && strstr(text, "# the file is full"));
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "hitches=6004 ") && strstr(line, "(full)"));
    /* FSR3's count in the same block (core/fsr3.c: frames from the optical flow alone): a line of its own, the
     * hitches= line as it was */
    EXPECT(strstr(line, "(full)\nfsr3_flow_only=0 (") && count_lines(line, "") == 2);
    ring.flow_only = 9;
    ng_hitch_take(&ring, hp, pp);
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "hitches=6004 ") && strstr(line, "\nfsr3_flow_only=9 ("));

    /* the core started again (a lower count): a new file, the last one kept */
    memset(&ring, 0, sizeof ring);
    ring.aim_us = 25000;
    core_frame(10, 25000, 0), core_frame(60, 50000, NG_HITCH_LATE | 2u << NG_HITCH_GEN_SHIFT);
    ng_hitch_take(&ring, hp, pp); /* count 2 < the last one: a new start */
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0 && count_lines(text, "  ") == 1 && strstr(text, "FSR3"));
    EXPECT(file_text("hitches-prev.txt", text, sizeof text) > 0 && strstr(text, "# the file is full"));
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "hitches=1 ") && strstr(line, "frames 2,") &&
           strstr(line, "\nfsr3_flow_only=0 ("));

    /* the upscaler's events (core/scene.c): one line each with its time, after a note of what such a line says. A scope
     * (the field of view down by more than half, no cut byte, the trial cut), two calls in a frame, the game's byte on the TAA object.
     * Then more than the ring holds: the oldest counted as not read */
    uint32_t ev_lines = 9;
    uint64_t ev_missed = 9, ev_over = 9;
    ng_hitch_events(&ev_lines, &ev_missed, &ev_over);
    EXPECT(ev_lines == 0 && ev_missed == 0 && ev_over == 0);
    const float fovs[4] = { 1.0f, 0.375f, 0.5f, 0.0f };
    uint32_t fb[4];
    memcpy(fb, fovs, sizeof fb);
    const uint32_t ev_word[3] = { 1u | NG_HITCH_EV_TRIAL | NG_HITCH_EV_CUT | (fb[0] & ~NG_HITCH_EV_FLAGS),
                                  2u | (fb[1] & ~NG_HITCH_EV_FLAGS),
                                  1u | 1u << NG_HITCH_EV_CUTS_SHIFT | NG_HITCH_EV_LAST_CUT | NG_HITCH_EV_OWN_TEST | NG_HITCH_EV_CUT };
    const uint32_t ev_fov[3] = { fb[1], fb[1], fb[2] };
    for (uint32_t i = 0; i < 3; i++) {
        ring.ev[i].at_ms = 905250 + i * 25, ring.ev[i].fov = ev_fov[i], ring.ev[i].word = ev_word[i];
        ring.events = i + 1;
    }
    ng_hitch_take(&ring, hp, pp);
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0 && count_lines(text, "# upscaler = ") == 1);
    EXPECT(strstr(text, "   905.250 s | upscaler | calls 1 | cut byte 0 | field of view 1 -> 0.375 (-62.5 %) | trial cut | cut\n"));
    EXPECT(strstr(text, "   905.275 s | upscaler | calls 2 | cut byte 0 | field of view 0.375 -> 0.375 (+0.0 %)\n"));
    EXPECT(strstr(text, "   905.300 s | upscaler | calls 1 | cut byte 1 (the last call's set) | field of view 0.5 (none before) | own test | cut\n"));
    for (uint32_t i = 3; i < 3 + NG_HITCH_EVENTS + 4; i++) {
        ring.ev[i % NG_HITCH_EVENTS].at_ms = 906000 + i, ring.ev[i % NG_HITCH_EVENTS].fov = fb[0];
        ring.ev[i % NG_HITCH_EVENTS].word = 3u | (fb[3] & ~NG_HITCH_EV_FLAGS);
        ring.events = i + 1;
    }
    ng_hitch_take(&ring, hp, pp);
    ng_hitch_events(&ev_lines, &ev_missed, &ev_over);
    EXPECT(ev_lines == 3 + NG_HITCH_EVENTS - 2 && ev_missed == 6 && ev_over == 0);
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0 && count_lines(text, "# upscaler = ") == 1 &&
           strstr(text, "| calls 3 or more | cut byte 0 | field of view 1 (none before)\n"));

    /* the upscaler lines' own share of the file (NG_HITCH_EV_FILE_MAX): past it they are counted, not written, and
     * the hitch lines go on (the share never fills the file for them) */
    uint32_t ev_n = ring.events;
    for (int k = 0; k < 200; k++) { /* six a read, as the loader takes them: none missed */
        for (int i = 0; i < 6; i++, ev_n++) {
            ring.ev[ev_n % NG_HITCH_EVENTS].at_ms = 907000 + ev_n, ring.ev[ev_n % NG_HITCH_EVENTS].fov = fb[1];
            ring.ev[ev_n % NG_HITCH_EVENTS].word = 1u | (fb[0] & ~NG_HITCH_EV_FLAGS);
            ring.events = ev_n + 1;
        }
        ng_hitch_take(&ring, hp, pp);
    }
    ng_hitch_events(&ev_lines, &ev_missed, &ev_over);
    struct stat ev_st;
    EXPECT(ev_missed == 6 && ev_over > 0 && ev_lines + ev_over == 3 + NG_HITCH_EVENTS - 2 + 1200);
    EXPECT(stat(hp, &ev_st) == 0 && ev_st.st_size < (off_t)(NG_HITCH_EV_FILE_MAX + 1024) &&
           ev_st.st_size > (off_t)(NG_HITCH_EV_FILE_MAX - 512));
    core_frame(at += 100, 100000, NG_HITCH_LATE | 1u << NG_HITCH_GEN_SHIFT);
    ng_hitch_take(&ring, hp, pp);
    EXPECT(file_text("hitches.txt", text, sizeof text) > 0 &&
           count_lines(text, "# the upscaler lines' share of the file is full") == 1 && !strstr(text, "# the file is full") &&
           strstr(text, " ms | aim  25.0 ms | MOTION\n"));
    EXPECT(ng_hitch_status(line, sizeof line) > 0 && strstr(line, "hitches=2 ") && strstr(line, "lines in hitches.txt 2\n"));
    /* too little room for the second line: the hitches= line alone, whole */
    {
        const int whole = ng_hitch_status(line, sizeof line);
        const char *const second = strstr(line, "\nfsr3_flow_only=");
        const int first = second ? (int)(second + 1 - line) : 0;
        char small[1024];
        EXPECT(first > 0 && whole > first && first + 20 < (int)sizeof small);
        EXPECT(ng_hitch_status(small, (size_t)first + 20) == first && small[first - 1] == '\n' && small[first] == 0);
    }
}

static int set(struct ng_cfg *cfg, const char *text)
{
    ng_cfg_defaults(cfg);
    ng_cfg_parse(cfg, text, (unsigned)strlen(text));
    return 0;
}

static void test_presets(void)
{
    struct ng_cfg cfg, def;
    char line[1024];
    ng_cfg_defaults(&def);
    /* none: nothing changes */
    set(&cfg, "preset=0\nsharpen=10\n");
    EXPECT(ng_preset_apply(&cfg, "preset=0\nsharpen=10\n", 20, NG_MODEL_PRO) == 0 && cfg.sharpen == 10 && cfg.generator == 0);
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "preset=0 (none"));

    /* PERFORMANCE on a Pro: FSR3, no sharpening, PSSR 35 %, PS5 graphics, 40 to 120 */
    const char *t = "preset=4\n";
    set(&cfg, t);
    EXPECT(ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO) == 10 && ng_preset_sets("mode") &&
           ng_preset_sets("generator") && !ng_preset_sets("fov") && !ng_preset_sets("nothing"));
    EXPECT(cfg.generator == 1 && cfg.sharpen == 0 && cfg.upscaler == 2 && cfg.graphics == 1 && cfg.no_blur == 1 &&
           cfg.mode == 1 && cfg.ui_masks == 1 && cfg.scenes == 0);
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "preset=4 PERFORMANCE for a PS5 Pro: sets mode=1 generator=1 ") &&
           strstr(line, " upscaler=2 graphics=1\n") && !strstr(line, "settings.txt sets itself"));

    /* a setting written in the file wins, also when it is the default's value */
    t = "preset=2\nsharpen=0\n  color = 1 # mine\n";
    set(&cfg, t);
    EXPECT(ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO) == 8);
    EXPECT(cfg.sharpen == 0 && cfg.color == 1 && cfg.upscaler == 1 && cfg.graphics == 2 && cfg.mode == 0);
    /* the mode written in the file wins over the preset's */
    t = "preset=1\nmode=2\n";
    set(&cfg, t);
    EXPECT(ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO) == 7 && cfg.mode == 2 && !ng_preset_sets("mode"));
    t = "preset=2\nsharpen=0\n  color = 1 # mine\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "settings.txt sets itself: sharpen color\n"));
    /* a line behind # or out of range is no setting of the user's: the preset sets it */
    t = "preset=2\n#sharpen=0\ncolor=9\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(cfg.sharpen == 68 && cfg.color == 3);

    /* a base PS5: no upscaler or graphics (Pro settings), QUALITY gives AUTO's values; an unknown model is a base PS5 */
    t = "preset=2\n";
    set(&cfg, t);
    EXPECT(ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_BASE) == 8);
    EXPECT(cfg.sharpen == 0 && cfg.color == 0 && cfg.upscaler == 0 && cfg.graphics == 0 && cfg.mode == 0);
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "base PS5 (QUALITY is a PS5 Pro's"));
    t = "preset=3\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_UNKNOWN);
    EXPECT(cfg.upscaler == 0 && cfg.graphics == 0 && cfg.sharpen == 0);
    /* AUTO on a Pro: 40 to 120, no sharpening; the Upscaling page left alone. On a base PS5: 30 to 60 */
    t = "preset=1\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_BASE);
    EXPECT(cfg.mode == 0);
    t = "preset=1\nupscaler=3\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(cfg.sharpen == 0 && cfg.mode == 1 && cfg.upscaler == 3 && cfg.graphics == 0);
    /* HDR output (the core's hdr_on, told by loader/extras.c): every preset's HUD is ALWAYS (ps5-mvfg's mp_builtin), on
     * both models; a hud line in the file still wins. Back to SDR: DETECT again */
    ng_preset_output_hdr(1);
    for (int p = 1; p < NG_PRESET_COUNT; p++)
        for (int m = 0; m < 2; m++) {
            char text[32];
            snprintf(text, sizeof text, "preset=%d\n", p);
            set(&cfg, text);
            ng_preset_apply(&cfg, text, (unsigned)strlen(text), m ? NG_MODEL_PRO : NG_MODEL_BASE);
            EXPECT(cfg.hud == 1 && ng_preset_sets("hud"));
        }
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, " hud=1 ") && strstr(line, "(HDR output: the HUD always)"));
    t = "preset=1\nhud=2\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(cfg.hud == 2 && !ng_preset_sets("hud"));
    t = "preset=0\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(cfg.hud == def.hud); /* no preset: the default, HDR or not */
    ng_preset_output_hdr(0);
    t = "preset=1\n";
    set(&cfg, t);
    ng_preset_apply(&cfg, t, (unsigned)strlen(t), NG_MODEL_PRO);
    EXPECT(cfg.hud == 0 && ng_preset_sets("hud"));
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, " hud=0 ") && !strstr(line, "HDR output"));

    /* every value of every preset is inside its setting's limits */
    for (int p = 1; p < NG_PRESET_COUNT; p++)
        for (int m = NG_MODEL_UNKNOWN; m <= NG_MODEL_PRO; m++) {
            char text[32];
            snprintf(text, sizeof text, "preset=%d\n", p);
            set(&cfg, text);
            ng_preset_apply(&cfg, text, (unsigned)strlen(text), m);
            for (unsigned i = 0; i < ng_switch_count; i++) {
                const struct ng_switch_row *r = &ng_switch_table[i];
                const int32_t v = *(const int32_t *)((const char *)&cfg + r->offset);
                EXPECT(v >= r->min && v <= r->max);
            }
        }

    /* the first-run file, no preset chosen: a line at its default behind a #, so a later default reaches it; a value
     * not at its default active; the version line after the head */
    static char out[8192];
    ng_cfg_defaults(&cfg);
    EXPECT(cfg.preset == 1); /* the default: AUTO */
    cfg.preset = 0, cfg.color = 2;
    int n = ng_preset_print(&cfg, NULL, 0, out, sizeof out);
    EXPECT(n > 0 && strstr(out, "\n#sharpen=0\n") && strstr(out, "\n#generator=0\n") && strstr(out, "\n#mode=0\n") &&
           strstr(out, "\npreset=0\n") && strstr(out, "\ncolor=2\n") && strstr(out, "\n#report=1\n") &&
           strstr(out, "\n#vi_no_vignette=1\n") && strstr(out, "\n" NG_SETTINGS_MARK_LINE) &&
           count_lines(out, "#") == 2 + (int)ng_switch_count - 2);
    {
        /* read back: the same settings */
        struct ng_cfg back;
        ng_cfg_defaults(&back);
        EXPECT(ng_cfg_parse(&back, out, (unsigned)n) == 0 && !memcmp(&back, &cfg, sizeof back));
    }
    cfg.color = 0;
    /* with a preset chosen: the preset's settings behind a #, so it decides them */
    cfg.preset = 3;
    n = ng_preset_print(&cfg, NULL, 0, out, sizeof out);
    EXPECT(n > 0 && strstr(out, "\n#sharpen=0\n") && strstr(out, "\n#generator=0\n") && strstr(out, "\n#mode=0\n") &&
           strstr(out, "\npreset=3\n"));
    set(&cfg, out);
    EXPECT(ng_preset_apply(&cfg, out, (unsigned)n, NG_MODEL_PRO) == 10 && cfg.upscaler == 2 && cfg.graphics == 2);
    /* written again from a file that sets sharpen: that line stays open */
    const char *mine = "sharpen=20\n";
    EXPECT(ng_preset_print(&cfg, mine, (unsigned)strlen(mine), out, sizeof out) > 0 && strstr(out, "\nsharpen=") &&
           strstr(out, "\n#color="));
    EXPECT(ng_preset_print(&cfg, NULL, 0, out, 64) == -1);

    /* one line set, the rest kept as written */
    put_file("settings.txt", "# mine\nauto_launchx=0\n  auto_launch = 0 # once\npreset=3\nsharpen=7");
    EXPECT(ng_settings_set(path("settings.txt"), "auto_launch", 1) == 0);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# mine\nauto_launchx=0\nauto_launch=1\npreset=3\nsharpen=7\n"));
    EXPECT(ng_settings_set(path("settings.txt"), "color", 2) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# mine\nauto_launchx=0\nauto_launch=1\npreset=3\nsharpen=7\ncolor=2\n"));

    /* a gfx_ line of FGNG Graphics: set as a word, forgotten alone or as a family; nothing written without a match, nor
     * into a file of 8 KiB or more */
    put_file("settings.txt", "# mine\ngfx_pomquality=0\nsharpen=7\n#gfx_taa=1\ngfx_pomqualityx=2\ngfx_pomquality = 3\n");
    EXPECT(ng_settings_set_word(path("settings.txt"), "gfx_grasslod", 0x3F800000u) == 0 &&
           file_text("settings.txt", out, sizeof out) > 0 && strstr(out, "\ngfx_grasslod=1065353216\n"));
    EXPECT(ng_settings_unset(path("settings.txt"), "gfx_pomquality", 0) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# mine\nsharpen=7\n#gfx_taa=1\ngfx_pomqualityx=2\ngfx_grasslod=1065353216\n"));
    {
        struct stat before, after;
        EXPECT(stat(path("settings.txt"), &before) == 0);
        EXPECT(ng_settings_unset(path("settings.txt"), "gfx_pomquality", 0) == 0 && stat(path("settings.txt"), &after) == 0 &&
               before.st_ino == after.st_ino); /* no match: not written again */
    }
    EXPECT(ng_settings_unset(path("settings.txt"), "gfx_", 1) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# mine\nsharpen=7\n#gfx_taa=1\n"));
    {
        static char big[8300];
        memset(big, '#', sizeof big - 1);
        memcpy(big, "gfx_taa=1\n", 10);
        put_file("settings.txt", big);
        struct stat st;
        EXPECT(ng_settings_unset(path("settings.txt"), "gfx_", 1) == -1 && stat(path("settings.txt"), &st) == 0 &&
               st.st_size == (off_t)strlen(big));
    }

    /* review finding 1: auto_launch=0 twice in the file. Every such line goes back to 1 (the parser takes the last) */
    struct ng_once once = { 0 };
    put_file("settings.txt", "auto_launch=1\nsharpen=7\n#auto_launch=0\nauto_launch = 0\n");
    EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 1 && !once.stuck);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "auto_launch=1\nsharpen=7\n#auto_launch=0\nauto_launch=1\n"));
    set(&cfg, out);
    EXPECT(cfg.auto_launch == 1);
    /* a file of 8192 bytes or more cannot be set back: one start left alone for it, not one at every start, until it
     * changes */
    {
        static char big[9000];
        int k = snprintf(big, sizeof big, "auto_launch=0\n");
        while (k < 8300)
            k += snprintf(big + k, sizeof big - (size_t)k, "# a long comment line of the player's own, to make the file big\n");
        put_file("settings.txt", big);
        EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 1 && once.stuck);
        EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 0 && once.stuck);
        EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 0);
        EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strncmp(out, "auto_launch=0\n", 14)); /* unchanged */
        big[k++] = '\n', big[k] = 0; /* the player edits it: a new request */
        put_file("settings.txt", big);
        EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 1 && once.stuck);
        put_file("settings.txt", "auto_launch=0\n"); /* short again: set back, not stuck any more */
        EXPECT(ng_settings_once(path("settings.txt"), "auto_launch", 1, &once) == 1 && !once.stuck);
        EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strcmp(out, "auto_launch=1\n"));
    }

    /* the preset taking its settings when it is chosen (ng_settings_load). The first read of a run takes nothing:
     * preset=3 there with the player's own sharpen keeps it */
    put_file("settings.txt", "# mine\npreset=3\nsharpen=7\ncolor=0\n");
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.sharpen == 7 && cfg.upscaler == 2);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strcmp(out, "# mine\npreset=3\nsharpen=7\ncolor=0\n"));
    /* the first-run file, then preset=4 chosen, with color=2 changed in the same edit: the preset's other lines go
     * behind a #, color stays as written */
    ng_cfg_defaults(&def);
    def.preset = 0;
    n = ng_cfg_print(&def, out, sizeof out); /* every line active, as 1.0.0-beta1's first-run file */
    put_file("settings.txt", out);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.preset == 0 && cfg.sharpen == 0);
    char *p = strstr(out, "\npreset=0");
    EXPECT(p);
    if (p)
        p[8] = '4';
    p = strstr(out, "\ncolor=0");
    EXPECT(p);
    if (p)
        p[7] = '2';
    put_file("settings.txt", out);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0);
    EXPECT(cfg.preset == 4 && cfg.generator == 1 && cfg.sharpen == 0 && cfg.upscaler == 2 && cfg.graphics == 1 && cfg.color == 2 && cfg.mode == 1);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && strstr(out, "\n#generator=0\n") && strstr(out, "\n#sharpen=0\n") &&
           strstr(out, "\n#upscaler=0\n") && strstr(out, "\n#graphics=0\n") && strstr(out, "\n#no_blur=1\n") &&
           strstr(out, "\ncolor=2\n") && strstr(out, "\n#mode=0\n") && strstr(out, "\npreset=4\n"));
    EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "; 9 lines of settings.txt put behind a # when it was chosen") &&
           strstr(line, "settings.txt sets itself: color"));
    /* read again: nothing more changes; then a line the player writes wins again */
    long before = file_text("settings.txt", out, sizeof out);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && file_text("settings.txt", out, sizeof out) == before);
    strcat(out, "sharpen=30\n");
    put_file("settings.txt", out);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.sharpen == 30 && cfg.generator == 1);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && strstr(out, "\nsharpen=30\n"));
    /* back to none: nothing is put behind a #, the settings are the defaults where the file has a # */
    p = strstr(out, "\npreset=4");
    EXPECT(p);
    if (p)
        p[8] = '0';
    put_file("settings.txt", out);
    before = (long)strlen(out);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.generator == 0 && cfg.sharpen == 30);
    EXPECT(file_text("settings.txt", out, sizeof out) == before);

    /* a settings.txt of 8 KiB or more: the read's last line, cut at 8 KiB ("sharpen=100" read as "sharpen=10"), is
     * left out, as everything after it, and status.txt says so */
    {
        static char big[9000];
        size_t k = (size_t)sprintf(big, "preset=0\n");
        const size_t at = 8192 - strlen("sharpen=10");
        while (at - k > 100) {
            big[k] = '#';
            memset(big + k + 1, 'x', 78);
            big[k + 79] = '\n';
            k += 80;
        }
        big[k] = '#';
        memset(big + k + 1, 'x', at - k - 2);
        big[at - 1] = '\n';
        strcpy(big + at, "sharpen=100\ncolor=1\n");
        put_file("settings.txt", big);
        ng_cfg_defaults(&def);
        EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) >= 0 && cfg.preset == 0);
        EXPECT(cfg.sharpen == def.sharpen && cfg.color == def.color);
        EXPECT(ng_preset_status(line, sizeof line) > 0 && strstr(line, "settings.txt is 8 KiB or more") && line[strlen(line) - 1] == '\n');
        put_file("settings.txt", "preset=0\nsharpen=100\n");
        EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.sharpen == 100);
        EXPECT(ng_preset_status(line, sizeof line) > 0 && !strstr(line, "8 KiB"));
    }
    (void)def;
}

/* 1.0.0-beta1's defaults (tester builds 25cb2de and 207b5bf), for its first-run file. lsfg_flow and lsfg_perf were
 * LSFG's settings, which NG no longer has: their lines are unknown to this build, skipped and left as written */
static const struct {
    const char *name;
    int32_t def;
} beta1[] = {
    { "enabled", 1 }, { "generator", 0 }, { "lsfg_flow", 0 }, { "lsfg_perf", 1 }, { "mode", 0 }, { "fps_counter", 0 },
    { "intro", 1 }, { "pause_mark", 0 }, { "sharpen", 0 }, { "color", 0 }, { "scenes", 0 }, { "hud", 0 },
    { "ui_masks", 1 }, { "upscaler", 0 }, { "graphics", 0 }, { "shadows", 0 }, { "weather", 0 }, { "fov", 0 },
    { "game_fps", 0 }, { "no_blur", 1 }, { "skip_intro", 1 }, { "xml_patches", 0 }, { "vi_no_bloom", 0 },
    { "vi_no_lens_flare", 0 }, { "vi_no_camera_shake", 0 }, { "vi_no_vignette", 0 }, { "vi_no_dark_edges", 0 },
    { "vi_no_dof", 0 }, { "vi_no_motion_blur", 0 }, { "vi_ultrawide", 0 }, { "vi_720p", 0 }, { "vi_uncensored", 0 },
    { "vi_gore", 0 }, { "vi_dismember", 0 }, { "vi_explosion_dismember", 0 }, { "vi_no_criminal_profile", 0 },
    { "game_menu", 1 }, { "preset", 1 }, { "report", 0 }, { "auto_launch", 1 }, { "render", 0 }, { "live_taa", 0 },
    { "live_render", 0 }, { "live_output", 0 }, { "lod_bias", 0 }, { "live_keep", 0 }, { "haze_fix", 0 },
    { "anti_lag", 0 }, { "queue", 2 }, { "pair_drop", 0 }, { "hdr", 0 }, { "pan_fix", 10 }, { "fsr3_cost", 2 },
    { "debugger_wait", 25 }, { "limit_back", 0 }, { "guard", 1 }, { "same_place", 0 }, { "fsr3_bits_off", 0 },
    { "log_level", 1 }, { "debug_view", 0 }, { "capture", 0 }, { "menu_page", 0 }, { "xml_unblock", 0 },
    { "menu_graphics", 1 }, { "menu_graphics_all", 0 },
};

static int known(const char *name)
{
    for (unsigned i = 0; i < ng_switch_count; i++)
        if (!strcmp(ng_switch_table[i].name, name))
            return 1;
    return 0;
}

/* beta1's DEBUG switches: its release build knew none of them, so its file had no such line, whatever this build
 * knows (same_place has been a TUNE switch since) */
#ifndef NG_DEBUG_BUILD
static int beta1_debug(const char *name)
{
    static const char *const debug[] = { "guard", "same_place", "fsr3_bits_off", "log_level", "debug_view", "capture",
                                          "menu_page", "xml_unblock", "menu_graphics", "menu_graphics_all" };
    for (unsigned i = 0; i < sizeof debug / sizeof debug[0]; i++)
        if (!strcmp(debug[i], name))
            return 1;
    return 0;
}
#endif

/* beta1's first-run file as its loader wrote it (ng_preset_print with preset AUTO: the preset's settings behind a #,
 * every other line active at beta1's default), each line of `mine` in place of its setting's line. Returns the
 * active lines at beta1's default it has of settings this build knows (intro, beta1's USER switch, is a DEBUG one now:
 * a release build keeps its line as written and skips it) */
static int beta1_file(char *out, size_t cap, const char *const *mine, unsigned mines)
{
    static const char *const preset_rows[] = { "mode", "generator", "sharpen", "color", "no_blur", "hud", "ui_masks",
                                               "scenes", "upscaler", "graphics" };
    size_t o = (size_t)snprintf(out, cap, "# NG's settings (docs/SWITCHES.md). A line behind # is not set here: the preset "
                                          "or the default decides it. Take the # away to set it yourself.\n");
    int at_def = 0;
    for (unsigned b = 0; b < sizeof beta1 / sizeof beta1[0]; b++) {
#ifndef NG_DEBUG_BUILD
        if (beta1_debug(beta1[b].name)) /* beta1's release build wrote no DEBUG switch */
            continue;
#endif
        const char *own = NULL;
        for (unsigned k = 0; k < mines; k++)
            if (!strncmp(mine[k], beta1[b].name, strlen(beta1[b].name)) && mine[k][strlen(beta1[b].name)] == '=')
                own = mine[k];
        int hid = 0;
        for (unsigned r = 0; r < sizeof preset_rows / sizeof preset_rows[0]; r++)
            hid |= !strcmp(preset_rows[r], beta1[b].name);
        if (own)
            o += (size_t)snprintf(out + o, cap - o, "%s\n", own);
        else
            o += (size_t)snprintf(out + o, cap - o, "%s%s=%d\n", hid ? "#" : "", beta1[b].name, (int)beta1[b].def);
        at_def += !own && !hid && known(beta1[b].name);
    }
    return at_def;
}

static void test_migrate(void)
{
    static char text[8192], out[16384], line[1024];
    struct ng_cfg cfg, def;
    ng_cfg_defaults(&def);
    EXPECT(def.vi_no_vignette == 1 && def.vi_no_dark_edges == 1 && def.vi_no_motion_blur == 1 && def.vi_no_dof == 1 &&
           def.vi_no_lens_flare == 1);
    EXPECT(ng_settings_file_status(line, sizeof line) == 0); /* not looked at yet: no line */

    /* a fresh install: no file, nothing written; the first-run file then has the version line and is left alone */
    unlink(path("settings.txt"));
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) < 0);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "settings_file=none at this start"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == -1);
    int n = ng_preset_print(&cfg, NULL, 0, text, sizeof text);
    EXPECT(n > 0);
    put_file("settings.txt", text);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) == n && !strcmp(out, text));
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && !strcmp(line, "settings_file=version 5\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.vi_no_vignette == 1 &&
           cfg.vi_no_dark_edges == 1 && cfg.vi_no_motion_blur == 1 && cfg.mode == 1 && cfg.preset == 1);

    /* a file with the version line is left alone, its lines at beta1's defaults too */
    snprintf(text, sizeof text, "%svi_no_vignette=0\nfov=0\n", NG_SETTINGS_MARK_LINE);
    put_file("settings.txt", text);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) > 0 && !strcmp(out, text));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.vi_no_vignette == 0 && cfg.vi_no_dark_edges == 1);
    /* ... a later NG's too */
    put_file("settings.txt", "# NG settings file version 6: newer\nvi_no_vignette=0\nreport=0\nweb_qr=0\ngenerator=2\n");
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# NG settings file version 6: newer\nvi_no_vignette=0\nreport=0\nweb_qr=0\ngenerator=2\n"));
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "settings_file=version 6, of a later NG"));

    /* beta1's first-run file, the player's changes in it: the menu changed fov, No Bloom, No Dark Edges and the Frame
     * Rates row (a preset's setting: beta1 wrote it behind a #, so its active line is the player's, kept even at the
     * default) */
    const char *const mine[] = { "fov=140", "vi_no_bloom=1", "vi_no_dark_edges=1", "mode=0" };
    const int at_def = beta1_file(text, sizeof text, mine, 4);
#ifdef NG_DEBUG_BUILD
    const int intro_unknown = 0;
#else
    const int intro_unknown = 1; /* intro=1: the logo is always on in a release build, which knows no such line */
#endif
    const int unknown = intro_unknown + 2; /* lsfg_flow and lsfg_perf: no such settings any more */
    put_file("settings.txt", text);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == unknown && cfg.vi_no_vignette == 0 &&
           cfg.vi_no_motion_blur == 0);
    EXPECT(ng_settings_migrate(path("settings.txt")) == at_def && at_def > 38);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strncmp(out, NG_SETTINGS_MARK_LINE, sizeof NG_SETTINGS_MARK_LINE - 1));
    EXPECT(strstr(out, "\n#vi_no_vignette=0\n") && strstr(out, "\n#vi_no_motion_blur=0\n") && strstr(out, "\n#pan_fix=10\n") &&
           strstr(out, "\n#preset=1\n") && strstr(out, "\nvi_no_dark_edges=1\n") && strstr(out, "\nfov=140\n") &&
           strstr(out, "\nvi_no_bloom=1\n") && strstr(out, "\nmode=0\n") && strstr(out, "\n#sharpen=0\n") &&
           strstr(out, "\n#report=0\n") && !strstr(out, "\nreport=") &&
           !strstr(out, "##") && count_lines(out, "#") == count_lines(text, "#") + at_def + 1);
    EXPECT(strstr(out, intro_unknown ? "\nintro=1\n" : "\n#intro=1\n")); /* a release build leaves it as written */
    EXPECT(strstr(out, "\nlsfg_flow=0\nlsfg_perf=1\n")); /* left as written */
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == unknown);
    EXPECT(cfg.vi_no_vignette == 1 && cfg.vi_no_dark_edges == 1 && cfg.vi_no_motion_blur == 1 && cfg.vi_no_dof == 1 &&
           cfg.vi_no_lens_flare == 1 && cfg.fov == 140 &&
           cfg.vi_no_bloom == 1 && cfg.mode == 0 && cfg.preset == 1 && cfg.pan_fix == def.pan_fix && cfg.ui_masks == 1 &&
           cfg.report == 1);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "settings_file=version 5 since this loader's start") &&
           strstr(line, " line") && strstr(line, "new since beta1: vi_no_lens_flare=1 vi_no_vignette=1 vi_no_dof=1 vi_no_motion_blur=1 report=1;") &&
           strstr(line, "stay as written; 0 lines of generator=2 written as generator=0") &&
           !strstr(line, "vi_no_dark_edges") && line[strlen(line) - 1] == '\n');
    {
        char count[32];
        snprintf(count, sizeof count, "; %d lines at beta1's", at_def);
        EXPECT(strstr(line, count) != NULL);
    }
    /* written once: the next start leaves it as it is, and the status still tells of this run's rewrite */
    const long len = file_text("settings.txt", out, sizeof out);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", text, sizeof text) == len && !strcmp(out, text));
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "since this loader's start"));
    /* a menu change afterwards is an active line (ng_settings_set as the loader's own writes; the menu's is in
     * gametab_test), and wins */
    EXPECT(ng_settings_set(path("settings.txt"), "vi_no_vignette", 0) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           strstr(out, "\n#vi_no_vignette=0\n") && strstr(out, "\nvi_no_vignette=0\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == unknown && cfg.vi_no_vignette == 0);

    /* an older file with lines NG does not know, damaged lines, a setting twice, blanks and a comment after a value */
    put_file("settings.txt", "# mine\n"
                             "vi_no_vignette=0\nvi_no_vignette=abc\nvi_no_vignette=7\n"
                             "  vi_no_dark_edges = 0 # mine too\n"
                             "vi_no_motion_blur=1\nvi_no_motion_blur=0\n"
                             "vi_no_bloom=0\nvi_no_bloom=1\n"
                             "something_new=7\ngarbage line\n=5\npatch_vi-no-lens-flare=1\nxml_0123abcd=1\n"
                             "intro_style=1\nfov=140");
    EXPECT(ng_settings_migrate(path("settings.txt")) == 4);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, NG_SETTINGS_MARK_LINE "# mine\n"
                        "#vi_no_vignette=0\nvi_no_vignette=abc\nvi_no_vignette=7\n"
                        "#  vi_no_dark_edges = 0 # mine too\n"
                        "#vi_no_motion_blur=1\n#vi_no_motion_blur=0\n"
                        "vi_no_bloom=0\nvi_no_bloom=1\n"
                        "something_new=7\ngarbage line\n=5\npatch_vi-no-lens-flare=1\nxml_0123abcd=1\n"
                        "intro_style=1\nfov=140\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 5 && cfg.vi_no_vignette == 1 &&
           cfg.vi_no_dark_edges == 1 && cfg.vi_no_motion_blur == 1 && cfg.vi_no_bloom == 1 && cfg.fov == 140);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "; 4 lines at beta1's default") &&
           strstr(line, "vi_no_vignette=1 vi_no_dark_edges=1 vi_no_motion_blur=1;"));

    /* an older file of 8 KiB or more: not written (its last line may be cut by the read); the status says so */
    {
        static char big[9000];
        int k = snprintf(big, sizeof big, "vi_no_vignette=0\n");
        while (k < 8300)
            k += snprintf(big + k, sizeof big - (size_t)k, "# a long comment line of the player's own, to make the file big\n");
        put_file("settings.txt", big);
        EXPECT(ng_settings_migrate(path("settings.txt")) == -1 && file_text("settings.txt", out, sizeof out) == k);
        EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "could NOT be brought to version 5: the file is 8 KiB or more"));
    }

    /* a file of version 2: report was a request for one report then, set back to 0 after it (every tester who wrote
     * one has report=0). Its active lines go behind a # once, so Write Report takes its default, On; the version line
     * is put in place of the old one, every other line stays as written (a damaged report line too) */
    static const char v2[] = "# NG settings file version 2. A line behind # follows NG's default, also a later one. Keep this line.\n";
    put_file("settings.txt", "# NG's settings\n# NG settings file version 2. A line behind # follows NG's default, also a later "
                             "one. Keep this line.\n#report=0\nfov=0\nvi_no_vignette=1\nreport=0\nreport=abc\n");
    EXPECT(ng_settings_migrate(path("settings.txt")) == 1);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, "# NG's settings\n" NG_SETTINGS_MARK_LINE "#report=0\nfov=0\nvi_no_vignette=1\n#report=0\nreport=abc\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 1 && cfg.report == 1 && cfg.fov == 0 &&
           cfg.vi_no_vignette == 1);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
           strstr(line, "settings_file=version 5 since this loader's start, from version 2: 1 line of report put behind a #") &&
           strstr(line, "Write Report is On now") && strstr(line, "; 0 lines of web_qr put behind a #") &&
           strstr(line, "; 0 lines of generator=2 written as generator=0") && line[strlen(line) - 1] == '\n');
    /* once: Write Report turned Off afterwards (the menu's row writes report=0) stays Off at every later start */
    EXPECT(ng_settings_set(path("settings.txt"), "report", 0) == 0);
    const long off_len = file_text("settings.txt", text, sizeof text);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) == off_len &&
           !strcmp(out, text));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.report == 0);
    /* a file of version 2 with no line of report: only its version line changes, so a later report=0 is the player's */
    put_file("settings.txt", "sharpen=40\n# NG settings file version 2. mine\n#report=0\n");
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strcmp(out, "sharpen=40\n" NG_SETTINGS_MARK_LINE "#report=0\n"));
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 && strstr(line, "from version 2: 0 lines of report"));
    /* ... and one that cannot be written: as it was, and the status says Write Report stays as its line says */
    {
        static char big[9000];
        int k = snprintf(big, sizeof big, "%sreport=0\n", v2);
        while (k < 8300)
            k += snprintf(big + k, sizeof big - (size_t)k, "# a long comment line of the player's own, to make the file big\n");
        put_file("settings.txt", big);
        EXPECT(ng_settings_migrate(path("settings.txt")) == -1 && file_text("settings.txt", out, sizeof out) == k);
        EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
               strstr(line, "settings_file=version 2, and it could NOT be brought to version 5: the file is 8 KiB or more") &&
               strstr(line, "keeps Write Report Off, a line web_qr=0") &&
               strstr(line, "keeps Phone Settings Off, and a line generator=2 is not read"));
    }

    /* a file of version 3: the loader set web_qr back to 0 by itself (at each game start and with no address to show;
     * in the builds with the card in the Settings menu only, also each time that menu was left), so every tester who
     * turned Phone Settings on once has web_qr=0, and a player's Off looks the same. Its active lines go behind a #
     * once, so Phone Settings takes its default, On; report=0 is the player's Write Report Off since version 3 and
     * stays */
    static const char v3[] = "# NG settings file version 3. A line behind # follows NG's default, also a later one. Keep this line.\n";
    snprintf(text, sizeof text, "%s#web_qr=0\nreport=0\nweb_qr=0\nfov=0\nweb_qr=abc\n", v3);
    put_file("settings.txt", text);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 1 && cfg.web_qr == 0);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 1);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, NG_SETTINGS_MARK_LINE "#web_qr=0\nreport=0\n#web_qr=0\nfov=0\nweb_qr=abc\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 1 && cfg.web_qr == 1 && def.web_qr == 1 &&
           cfg.report == 0 && cfg.fov == 0);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
           strstr(line, "settings_file=version 5 since this loader's start, from version 3: 1 line of web_qr put behind a #") &&
           !strstr(line, "of report") && strstr(line, "Phone Settings is On now") && line[strlen(line) - 1] == '\n');
    /* once: Phone Settings turned Off afterwards (the menu's row writes web_qr=0) stays Off at every later start */
    EXPECT(ng_settings_set(path("settings.txt"), "web_qr", 0) == 0);
    const long qr_len = file_text("settings.txt", text, sizeof text);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) == qr_len &&
           !strcmp(out, text));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) >= 0 && cfg.web_qr == 0);
    /* ... and one of version 3 that cannot be written: the status names web_qr only */
    {
        static char big[9000];
        int k = snprintf(big, sizeof big, "%sweb_qr=0\n", v3);
        while (k < 8300)
            k += snprintf(big + k, sizeof big - (size_t)k, "# a long comment line of the player's own, to make the file big\n");
        put_file("settings.txt", big);
        EXPECT(ng_settings_migrate(path("settings.txt")) == -1 && file_text("settings.txt", out, sizeof out) == k);
        EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
               strstr(line, "settings_file=version 3, and it could NOT be brought to version 5") &&
               strstr(line, "so a line web_qr=0 left by the loader before version 4 keeps Phone Settings Off") &&
               !strstr(line, "Write Report"));
    }

    /* a file of version 4: Generator 2 was LSFG, which NG no longer has; where its file was missing it ran MOTION. Read
     * as it is, such a line is out of range now (refused: the preset would decide, FSR3 with PERFORMANCE). Each active
     * line generator=2 is written as generator=0 once, the rest of the line as it was (blanks, a sign, a comment), so
     * MOTION stays the player's choice over any preset; a line behind #, another value and a damaged line stay as
     * written, and so does web_qr=0, the player's since version 4 */
    static const char v4[] = "# NG settings file version 4. A line behind # follows NG's default, also a later one. Keep this line.\n";
    snprintf(text, sizeof text, "%s#generator=2\ngenerator=2\n  generator = +2  # mine\nweb_qr=0\ngenerator=1x\n", v4);
    put_file("settings.txt", text);
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 3);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 2);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, NG_SETTINGS_MARK_LINE "#generator=2\ngenerator=0\n  generator = 0  # mine\nweb_qr=0\n"
                        "generator=1x\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 1 && cfg.generator == 0 && cfg.web_qr == 0);
    EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
           strstr(line, "settings_file=version 5 since this loader's start, from version 4: 2 lines of generator=2 "
                        "written as generator=0") &&
           strstr(line, "so Generator is MOTION\n") && !strstr(line, "web_qr") && !strstr(line, "of report"));
    /* once: FSR3 chosen afterwards (the menu's row writes generator=1) stays at every later start */
    EXPECT(ng_settings_set(path("settings.txt"), "generator", 1) == 0);
    const long gen_len = file_text("settings.txt", text, sizeof text);
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) == gen_len &&
           !strcmp(out, text));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) >= 0 && cfg.generator == 1);
    /* ... and one of version 4 that cannot be written: the status says the line is not read */
    {
        static char big[9000];
        int k = snprintf(big, sizeof big, "%sgenerator=2\n", v4);
        while (k < 8300)
            k += snprintf(big + k, sizeof big - (size_t)k, "# a long comment line of the player's own, to make the file big\n");
        put_file("settings.txt", big);
        EXPECT(ng_settings_migrate(path("settings.txt")) == -1 && file_text("settings.txt", out, sizeof out) == k);
        EXPECT(ng_settings_file_status(line, sizeof line) > 0 &&
               strstr(line, "settings_file=version 4, and it could NOT be brought to version 5") &&
               strstr(line, "so a line generator=2 is not read") && !strstr(line, "web_qr") && !strstr(line, "Write Report"));
    }
    /* a file damaged into many old version lines: each would become the new, longer one, 126 of them more than the
     * loader has room for (the file itself is below 8 KiB). Left as written, and said; 125 still fit */
    for (int lines = 125; lines <= 280; lines += lines == 125 ? 1 : 154) {
        static char many[8192];
        int k = 0;
        for (int i = 0; i < lines; i++)
            k += snprintf(many + k, sizeof many - (size_t)k, "# NG settings file version 4\n");
        put_file("settings.txt", many);
        const int rc = ng_settings_migrate(path("settings.txt"));
        const long now = file_text("settings.txt", out, sizeof out);
        EXPECT(ng_settings_file_status(line, sizeof line) > 0);
        if (lines == 125)
            EXPECT(rc == 0 && now == 125 * (long)(sizeof NG_SETTINGS_MARK_LINE - 1) && !strncmp(out, NG_SETTINGS_MARK_LINE,
                   sizeof NG_SETTINGS_MARK_LINE - 1) && strstr(line, "settings_file=version 5 since this loader's start"));
        else
            EXPECT(rc == -1 && now == k && !strcmp(out, many) &&
                   strstr(line, "settings_file=version 4, and it could NOT be brought to version 5"));
    }
    unlink(path("settings.txt"));

    /* no settings.txt while the loader runs (deleted to start over): the file a changed setting makes begins with the
     * version line, so the next start does not take its lines for beta1's (report=0 and web_qr=0 would go behind a #
     * and the player's Off be lost) */
    EXPECT(ng_settings_set(path("settings.txt"), "report", 0) == 0 && ng_settings_set(path("settings.txt"), "web_qr", 0) == 0);
    EXPECT(file_text("settings.txt", out, sizeof out) > 0 && !strcmp(out, NG_SETTINGS_MARK_LINE "report=0\nweb_qr=0\n"));
    EXPECT(ng_settings_migrate(path("settings.txt")) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, NG_SETTINGS_MARK_LINE "report=0\nweb_qr=0\n"));
    EXPECT(ng_settings_load(path("settings.txt"), &cfg, NG_MODEL_PRO) == 0 && cfg.report == 0 && cfg.web_qr == 0);
    put_file("settings.txt", ""); /* an empty one: the same */
    EXPECT(ng_settings_set(path("settings.txt"), "report", 0) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
           !strcmp(out, NG_SETTINGS_MARK_LINE "report=0\n"));
    /* nothing to leave out of no file: none is made */
    unlink(path("settings.txt"));
    EXPECT(ng_settings_unset(path("settings.txt"), "report", 0) == 0 && file_text("settings.txt", out, sizeof out) < 0);
    /* a file that is there and cannot be opened is not replaced by the one line (root opens any file: not shown then) */
    put_file("settings.txt", "sharpen=7\nfov=120\n");
    if (geteuid() != 0 && chmod(path("settings.txt"), 0) == 0) {
        EXPECT(ng_settings_set(path("settings.txt"), "report", 0) == -1);
        EXPECT(chmod(path("settings.txt"), 0644) == 0 && file_text("settings.txt", out, sizeof out) > 0 &&
               !strcmp(out, "sharpen=7\nfov=120\n"));
    }
    unlink(path("settings.txt"));
}

static int has(const char *buf, size_t n, const char *what)
{
    return memmem(buf, n, what, strlen(what)) != NULL;
}

static ino_t ino(const char *name)
{
    struct stat st;
    return stat(path(name), &st) == 0 ? st.st_ino : 0;
}

static void test_report(void)
{
    static char text[1 << 16], said[200];
    /* the heat warning: nothing below 85 C */
    struct ng_sensors s = { 70, 80, 40, 50, 2230, 180 };
    const long long t0 = (long long)time(NULL) - 699;
    ng_heat_begin();
    for (int i = 0; i < 700; i++) { /* more than the ring keeps */
        s.soc_c = i == 650 ? 86 : 80;
        if (i < 650)
            ng_report_sample(&s, t0 + i);
        if (i == 649)
            EXPECT(ng_heat_status(text, sizeof text) == 0);
        if (i >= 650)
            ng_report_sample(&s, t0 + i);
        if (i == 650)
            EXPECT(ng_heat_status(text, sizeof text) > 0 && strstr(text, "heat=warning: the console runs hot") &&
                   strstr(text, "SoC 86 C"));
    }
    EXPECT(ng_heat_status(text, sizeof text) > 0 && strstr(text, "the console ran hot") && strstr(text, "SoC 86 C."));
    ng_heat_begin();
    EXPECT(ng_heat_status(text, sizeof text) == 0);

    /* the bundle: NG's files by name, a long debug.txt cut to its last 2 MiB, XML files named, nothing else */
    put_file("status.txt", "version=ng-test\nbuild=release\nfirmware=11.60\ngame=Grand Theft Auto VI\nstate=running\ncode=0\n"
                           "live=on: this game\nfx_fix=on; this game\nfx_memory=none of NG's; this game\n"
                           "game_graphics_kept=1 row off this start's game value: Hair 2\ngpu_budget=this game\n");
    put_file("settings.txt", "# my own note: Jane Doe, jane@example.com\npreset=3\npatch_fov-110=1\n  #sharpen = 40\nsharpen=x\n");
    put_file("hitches.txt", "# hitches\n");
    put_file("status-prev.txt", "version=ng-test\nstate=stopped\ncode=8\nwhy=the core stopped: reason 3, detail 0\n"
                                "lived=1\nlive=on: images made with 1080p\nlive_start=x\nfx_fix=on; the effect on (3 starts seen)\n"
                                "fx_memory=NG's memory kept there after a reset NG did not see coming; kept after a reset 1\n"
                                "game_graphics_kept=2 rows off this start's game value; apply 1 time (applied)\n"
                                "gpu_budget=in use 4990 MiB\n");
    unlink(path("hitches-prev.txt"));
    put_file("blackbox.txt", "launch: game process seen, pid 77 (Grand Theft Auto VI)\n");
    unlink(path("blackbox-prev.txt"));
    put_file("other.txt", "not NG's: never bundled\n");
    FILE *f = fopen(path("debug.txt"), "wb");
    for (int i = 0; f && i < (3 << 20) / 64; i++)
        fprintf(f, "%063d\n", i);
    if (f)
        fclose(f);
    mkdir(path("patches"), 0777);
    put_file("patches/mine.xml", "<xml/>");
    put_file("report.zip", "the last one");
    const struct ng_report_in in = { dir, path("patches"), path("none.xml"), "console: PS5 Pro (direct memory 13654 MiB)\n",
                                     NG_REPORT_ASKED, NULL };
    EXPECT(ng_report_write(&in, said, sizeof said) == 0 && strstr(said, "report=report.zip written") && strstr(said, ": 8 files"));
    EXPECT(file_text("report-prev.zip", text, sizeof text) == 12);
    FILE *z = fopen(path("report.zip"), "rb");
    static char zip[4 << 20];
    const size_t zn = z ? fread(zip, 1, sizeof zip, z) : 0;
    if (z)
        fclose(z);
    EXPECT(zn > (2u << 20) && zn < (2u << 20) + 200000);
    /* report.txt is first and stored as it is: its text is in the zip as written */
    const char *r = memmem(zip, zn, "ps5-fg-ng report", 16);
    EXPECT(r && r - zip < 64);
    if (r) {
        const char *end = memmem(r, zn - (size_t)(r - zip), "PK\003\004", 4);
        const size_t rl = end ? (size_t)(end - r) : 0;
        static char rt[1 << 16];
        memcpy(rt, r, rl < sizeof rt - 1 ? rl : sizeof rt - 1);
        rt[rl < sizeof rt - 1 ? rl : sizeof rt - 1] = 0;
        EXPECT(strstr(rt, "\nversion=ng-test\nbuild=release\nfirmware=11.60\ngame=Grand Theft Auto VI\nstate=running\n"));
        EXPECT(strstr(rt, "console: PS5 Pro") && strstr(rt, "your XML patch files: patches/mine.xml (6 bytes)\n"));
        EXPECT(strstr(rt, "  debug.txt, 2097152, ") && strstr(rt, "(its last 2 MiB only)") && strstr(rt, "sensors.txt (the loader's samples, 600)"));
        EXPECT(strstr(rt, "not there: patches.txt hitches-prev.txt blackbox-prev.txt\n") && strstr(rt, "no IP"));
        /* the loader's black box: how the last starts and closes went (a game that could not start again) */
        EXPECT(strstr(rt, "  blackbox.txt, "));
        /* the game before: its status kept (loader/life.c) is bundled, and its state and why head report.txt */
        EXPECT(strstr(rt, "the game before (status-prev.txt):\nversion=ng-test\nstate=stopped\nwhy=the core stopped: reason 3") &&
               strstr(rt, "  status-prev.txt, "));
        /* ... and what a game that ended by itself needs looked at first: the live render, the L3+R3 effect's fix with
         * NG's memory under its image, the kept FGNG Graphics rows NG applied, the game's count of its GPU memory. No
         * other line of it (they are in status-prev.txt) */
        EXPECT(strstr(rt, "why=the core stopped: reason 3, detail 0\nlive=on: images made with 1080p\n"
                          "fx_fix=on; the effect on (3 starts seen)\n"
                          "fx_memory=NG's memory kept there after a reset NG did not see coming; kept after a reset 1\n"
                          "game_graphics_kept=2 rows off this start's game value; apply 1 time (applied)\n"
                          "gpu_budget=in use 4990 MiB\nconsole: PS5 Pro"));
        EXPECT(!strstr(rt, "lived=1") && !strstr(rt, "live_start=x"));
        /* this game's: the kept rows and the GPU memory head it; its live render lines are the loader's own head's
         * (loader/extras.c), not said twice */
        EXPECT(strstr(rt, "state=running\ngame_graphics_kept=1 row off this start's game value: Hair 2\ngpu_budget=this game\n"
                          "the game before (status-prev.txt):\n"));
        EXPECT(!strstr(rt, "this game\nfx_") && !strstr(rt, "live=on: this game"));
        EXPECT(strstr(rt, "  settings.txt, 41, ") && strstr(rt, "(its setting lines only: 2 comment lines left out"));
    }
    /* settings.txt in the bundle: its setting lines only, the player's own text left out; a built-in patch's line
     * (patch_<id>, an id with a '-') is a setting line */
    EXPECT(has(zip, zn, "settings.txtpreset=3\npatch_fov-110=1\n  #sharpen = 40\nhitches.txt") ||
           has(zip, zn, "preset=3\npatch_fov-110=1\n  #sharpen = 40\nPK"));
    EXPECT(!has(zip, zn, "Jane") && !has(zip, zn, "example.com") && !has(zip, zn, "sharpen=x"));
    EXPECT(!has(zip, zn, "other.txt") && !has(zip, zn, "not NG's") && !has(zip, zn, "<xml/>"));
    EXPECT(has(zip, zn, "sensors.txt") && has(zip, zn, " | 70 | 80 | 40 | 50 | 2230 | 180\n"));
    /* the second report: the first becomes report-prev.zip */
    EXPECT(ng_report_write(&in, said, sizeof said) == 0);
    struct stat st;
    EXPECT(stat(path("report-prev.zip"), &st) == 0 && (size_t)st.st_size == zn);
    /* more XML files than the loader reads: the same first 16 by name that loader/patch.c reads, a dot file never */
    char name[64], xml_dir[512], psp[512];
    snprintf(xml_dir, sizeof xml_dir, "%s/patches", dir); /* not path(): it reuses its buffers */
    snprintf(psp, sizeof psp, "%s/none.xml", dir);
    const struct ng_report_in many = { dir, xml_dir, psp, in.head, NG_REPORT_ASKED, NULL };
    put_file("patches/.hidden.xml", "<xml/>");
    char long_name[120]; /* a name of 74 characters: never read (loader/patch.c), and said so, not counted as "more" */
    snprintf(long_name, sizeof long_name, "patches/%070d.xml", 0);
    put_file(long_name, "<xml/>");
    for (int i = 16; i >= 0; i--) {
        snprintf(name, sizeof name, "patches/p%02d.xml", i);
        put_file(name, "<xml/>");
    }
    EXPECT(ng_report_write(&many, said, sizeof said) == 0);
    z = fopen(path("report.zip"), "rb");
    const size_t zn2 = z ? fread(zip, 1, sizeof zip, z) : 0;
    if (z)
        fclose(z);
    const char *list = memmem(zip, zn2, "your XML patch files:", 21);
    const char *list_end = list ? memchr(list, '\n', zn2 - (size_t)(list - zip)) : NULL;
    EXPECT(list_end && memmem(list, (size_t)(list_end - list), " patches/mine.xml (6 bytes), patches/p00.xml", 44) &&
           memmem(list, (size_t)(list_end - list), "patches/p14.xml (6 bytes) (2 more in patches/ not read", 54) &&
           !memmem(list, (size_t)(list_end - list), "p15", 3) && !memmem(list, (size_t)(list_end - list), "hidden", 6));
    EXPECT(list_end && memmem(list, (size_t)(list_end - list), "by name) (1 in patches/ not read: a name of 64 characters or more)", 66));
    unlink(path(long_name));
    unlink(path("patches/.hidden.xml"));
    for (int i = 0; i <= 16; i++) {
        snprintf(name, sizeof name, "patches/p%02d.xml", i);
        unlink(path(name));
    }
    /* written by itself (Write Report On: loader/main.c), at a start refused or gone wrong and at the end of a good one:
     * report.txt's third line and status.txt say which. report-prev.zip keeps the one before, except that a good start's
     * bundle never pushes a problem's or an asked-for one out of it: it replaces a good start's report.zip in place then.
     * A rename keeps the file's inode, so the inodes tell a move from a write in place */
    {
        static char asked[4 << 20], one[4 << 20], prev[4 << 20];
        const long an = file_text("report.zip", asked, sizeof asked); /* the last one asked for (`many`) */
        struct ng_report_in by = many, ended = many;
        by.kind = NG_REPORT_PROBLEM, by.why = "frame generation did not start: no free place of 1912 bytes";
        ended.kind = NG_REPORT_ENDED;
        EXPECT(an > 0 && ng_report_write(&by, said, sizeof said) == 0 && strstr(said, "report=report.zip written by itself ") &&
               strstr(said, " UTC (frame generation did not start: no free place of 1912 bytes): "));
        EXPECT(file_text("report-prev.zip", prev, sizeof prev) == an && !memcmp(prev, asked, (size_t)an));
        long on = file_text("report.zip", one, sizeof one);
        EXPECT(on > 64 && !memcmp(one + 30, "report.txt", 10) &&
               has(one, 512, "\nasked: by itself: frame generation did not start: no free place of 1912 bytes\n"));
        /* a second problem's: the first becomes report-prev.zip (the last two problems kept) */
        ino_t z = ino("report.zip");
        EXPECT(ng_report_write(&by, said, sizeof said) == 0 && ino("report-prev.zip") == z);
        /* a good start's after it: the problem's becomes report-prev.zip */
        z = ino("report.zip");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == z &&
               strstr(said, "report=report.zip written by itself ") && strstr(said, " at the end of a game NG found no problem in: "));
        EXPECT(file_text("report.zip", one, sizeof one) > 64 &&
               has(one, 512, "\nasked: by itself at the end of a game (Write Report is On): NG found no problem in it\n"));
        /* more good starts: each replaces the good one in place; the problem's stays report-prev.zip */
        const ino_t problem = ino("report-prev.zip");
        for (int i = 0; i < 3; i++)
            EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == problem);
        EXPECT(file_text("report-prev.zip", prev, sizeof prev) > 64 && has(prev, 512, "\nasked: by itself: frame generation"));
        /* one asked for after those good starts: it replaces the good one in place too, so the problem's bundle is still
         * report-prev.zip when the player sends both; and a second problem's after a good start the same */
        EXPECT(ng_report_write(&many, said, sizeof said) == 0 && ino("report-prev.zip") == problem && !strstr(said, "by itself"));
        EXPECT(file_text("report.zip", one, sizeof one) > 64 &&
               has(one, 512, "\nasked: by the player: Write Report or the report file\n"));
        EXPECT(file_text("report-prev.zip", prev, sizeof prev) > 64 && has(prev, 512, "\nasked: by itself: frame generation"));
        {
            /* report-prev.zip a problem's, report.zip a good start's, then a problem's: the good one goes, not the
             * first problem's */
            unlink(path("report.zip"));
            EXPECT(rename(path("report-prev.zip"), path("report.zip")) == 0); /* the problem's alone, as report.zip */
            EXPECT(ng_report_write(&ended, said, sizeof said) == 0);          /* a good start's: the problem's moves */
            const ino_t first = ino("report-prev.zip");
            EXPECT(ng_report_write(&by, said, sizeof said) == 0 && ino("report-prev.zip") == first);
            EXPECT(file_text("report.zip", one, sizeof one) > 64 && has(one, 512, "\nasked: by itself: frame generation") &&
                   file_text("report-prev.zip", prev, sizeof prev) > 64 && has(prev, 512, "\nasked: by itself: frame generation"));
            /* and back to what the lines below start from: an asked-for one as report.zip */
            EXPECT(ng_report_write(&many, said, sizeof said) == 0);
        }
        /* the same with an asked-for one there: a good start's (it moves the asked-for one), then good starts in place */
        z = ino("report.zip");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == z);
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == z);
        /* none of those kept: the last two good games */
        unlink(path("report-prev.zip"));
        z = ino("report.zip");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == z);
        z = ino("report.zip");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && ino("report-prev.zip") == z);
        /* a report.zip that is not NG's bundle (or an older one without the line): kept, as one asked for, also with one
         * such in report-prev.zip */
        put_file("report-prev.zip", "an older bundle");
        put_file("report.zip", "the last one");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && file_text("report-prev.zip", text, sizeof text) == 12);
        /* a zip whose first entry is not report.txt, even with a good start's words: kept, with an asked-for one there */
        static const char other[] = "PK\003\004xxxxxxxxxxxxxxxxxxxxxxxxxxstatus.txt\nasked: by itself at the end of a game "
                                    "(Write Report is On): NG found no problem in it\n";
        FILE *o = fopen(path("report.zip"), "wb");
        if (o) {
            fwrite(other, 1, sizeof other - 1, o);
            fclose(o);
        }
        put_file("report-prev.zip", "the last one");
        EXPECT(ng_report_write(&ended, said, sizeof said) == 0 && file_text("report-prev.zip", text, sizeof text) ==
                                                                      (long)sizeof other - 1);
        /* a folder that cannot be written: -1, the bundles where they were */
        char nowhere[512];
        snprintf(nowhere, sizeof nowhere, "%s/no-such-folder", dir);
        on = file_text("report.zip", one, sizeof one);
        struct ng_report_in lost = by;
        lost.dir = nowhere;
        EXPECT(ng_report_write(&lost, said, sizeof said) == -1 && strstr(said, "could not be written"));
        EXPECT(file_text("report.zip", prev, sizeof prev) == on && !memcmp(prev, one, (size_t)on));
    }
    /* Write Report turned On asks for one, once; found On when the loader starts, or On all along, asks for nothing.
     * The setting stays as it is (nothing here writes it), and it is On by default */
    {
        struct ng_cfg def;
        ng_cfg_defaults(&def);
        int seen = -1;
        EXPECT(def.report == 1 && !ng_report_turned_on(&seen, 1, 0) && !ng_report_turned_on(&seen, 1, 0));
        EXPECT(!ng_report_turned_on(&seen, 0, 0) && !ng_report_turned_on(&seen, 0, 0));
        EXPECT(ng_report_turned_on(&seen, 1, 0) && !ng_report_turned_on(&seen, 1, 0));
        seen = -1;
        EXPECT(!ng_report_turned_on(&seen, 0, 0) && ng_report_turned_on(&seen, 1, 0));
        /* settings.txt not read for a moment while Write Report is Off: no report, and Off is still what was seen */
        EXPECT(!ng_report_turned_on(&seen, 0, 0) && !ng_report_turned_on(&seen, -1, 0) && seen == 0 &&
               ng_report_turned_on(&seen, 1, 0));
        /* turned Off and On in the menu quicker than the setting follows (it stays On): one report */
        EXPECT(!ng_report_turned_on(&seen, 1, 0) && ng_report_turned_on(&seen, 1, 1) && !ng_report_turned_on(&seen, 1, 0));
        /* the Off long enough to reach the setting, then On: the menu's turn asks once, the setting's On after it no more */
        EXPECT(!ng_report_turned_on(&seen, 0, 0) && ng_report_turned_on(&seen, 0, 1) && !ng_report_turned_on(&seen, 1, 0));
        /* ... and one more Off and On later is one more report */
        EXPECT(!ng_report_turned_on(&seen, 0, 0) && ng_report_turned_on(&seen, 1, 0));
        /* the settings not read at the turn: still the report, once */
        EXPECT(ng_report_turned_on(&seen, -1, 1) && !ng_report_turned_on(&seen, 1, 0));
    }
    /* a settings.txt of setting lines only whose last line has no line end (a file made by hand): the bundle has its
     * bytes as written, none more than the file holds (the filter works in the file's own memory) */
    {
        put_file("settings.txt", "generator=1\nmode=1");
        const struct ng_report_in bare = { dir, path("patches"), path("none.xml"), "", NG_REPORT_ASKED, NULL };
        EXPECT(ng_report_write(&bare, said, sizeof said) == 0);
        const long bn = file_text("report.zip", zip, sizeof zip);
        EXPECT(bn > 0 && has(zip, (size_t)bn, "\n  settings.txt, 18, ") && has(zip, (size_t)bn, "settings.txtgenerator=1\nmode=1PK") &&
               !has(zip, (size_t)bn, "its setting lines only"));
        put_file("settings.txt", "generator=1\r\n# mine\r\nmode=1\r\n\r\nsharpen=7");
        EXPECT(ng_report_write(&bare, said, sizeof said) == 0);
        const long cn = file_text("report.zip", zip, sizeof zip);
        EXPECT(cn > 0 && has(zip, (size_t)cn, "settings.txtgenerator=1\r\nmode=1\r\nsharpen=7PK") &&
               has(zip, (size_t)cn, "(its setting lines only: 2 comment lines left out"));
    }
    unlink(path("debug.txt"));
}

/* report.txt's first lines tell an old bundle from a new one: written, asked, a number that goes up with each bundle
 * this console writes (kept in state/report-count.txt, and in the loader's memory when that file is lost), the build;
 * the notification of a written one; the settings a start ran with, apart from what changed in settings.txt since */
static void test_report_head(void)
{
    static char zip[4 << 20], text[1 << 16];
    char said[200], note[200];
    ng_report_build("ng-test, release build");
    const struct ng_report_in in = { dir, path("patches"), path("none.xml"), "", NG_REPORT_ASKED,
                                     "Write Report turned On (Tools in FGNG's tab of the game's Settings, or the settings page)" };
    EXPECT(ng_report_write(&in, said, sizeof said) == 0);
    const unsigned n0 = ng_report_number();
    EXPECT(n0 > 0 && file_text("state/report-count.txt", text, sizeof text) > 0 && strtoul(text, NULL, 10) == n0);
    EXPECT(ng_report_write(&in, said, sizeof said) == 0 && ng_report_number() == n0 + 1);
    char want[160];
    snprintf(want, sizeof want, " KiB, number %u\n", n0 + 1);
    EXPECT(strstr(said, "report=report.zip written ") == said && strstr(said, want) != NULL);
    const long zn = file_text("report.zip", zip, sizeof zip);
    /* the first lines, in order, within the bundle's first 512 bytes as the "asked:" line must be */
    snprintf(text, sizeof text, "\nasked: by the player: Write Report turned On (Tools in FGNG's tab of the game's Settings, "
             "or the settings page)\nreport number: %u (one more with each report.zip this console writes: a number sent "
             "before is an old report)\nbuild: FGNG ng-test, release build\nan old report: report.zip changes only at a "
             "game's end, at a problem and with Write Report, so one copied while a game runs is from before that game\n",
             n0 + 1);
    EXPECT(zn > 0 && has(zip, (size_t)zn, text) && has(zip, 512, "\nasked: by the player: Write Report turned On"));
    EXPECT(zn > 0 && has(zip, 200, "ps5-fg-ng report: send this one file") && has(zip, 300, "\nwritten: "));
    /* the notification names the number and the time */
    snprintf(want, sizeof want, "report.zip number %u was written (", n0 + 1);
    EXPECT(ng_report_note(note, sizeof note) > 0 && strstr(note, want) == note &&
           strstr(note, " UTC, the console's clock): /data/ps5-fg-ng/report.zip. Send that file."));
    /* the count file lost: the next number still goes up (the loader's own count), and the file has it again */
    unlink(path("state/report-count.txt"));
    EXPECT(ng_report_write(&in, said, sizeof said) == 0 && ng_report_number() == n0 + 2 &&
           file_text("state/report-count.txt", text, sizeof text) > 0 && strtoul(text, NULL, 10) == n0 + 2);
    /* the report file asks: said so */
    const struct ng_report_in by_file = { dir, path("patches"), path("none.xml"), "", NG_REPORT_ASKED,
                                          "the file /data/ps5-fg-ng/report" };
    EXPECT(ng_report_write(&by_file, said, sizeof said) == 0 && file_text("report.zip", zip, sizeof zip) > 0 &&
           has(zip, 512, "\nasked: by the player: the file /data/ps5-fg-ng/report\nreport number: "));

    /* the settings: as the start ran with them, and settings.txt changed since its launch. Launch Render Size set to
     * 1080p during a game that ran As shipped (B5-15) is a next-start change, not what the start ran with */
    struct ng_cfg ran, now;
    ng_cfg_defaults(&ran);
    ran.sharpen = 40, ran.render = 0;
    now = ran;
    now.render = 30, now.sharpen = 68;
    EXPECT(ng_report_settings(text, sizeof text, &ran, &now) > 0);
    EXPECT(strstr(text, "settings: as this game start ran with them (settings.txt read at its launch stop)\n"
                        "settings not at their default: ") == text);
    {
        const char *line = strstr(text, "settings not at their default:");
        const size_t len = line ? strcspn(line, "\n") : 0;
        EXPECT(line && memmem(line, len, " sharpen=40", 11) && !memmem(line, len, "render=", 7) &&
               !memmem(line, len, "sharpen=68", 10));
    }
    EXPECT(strstr(text, "\nchanged since its launch, for the next start only (this start did not use them): render=30 "
                        "(Launch Render Size; this start ran with 0)\n"));
    EXPECT(strstr(text, "\nchanged since its launch, other settings: sharpen=68 (Sharpening; this start ran with 40)\n"));
    /* nothing changed */
    EXPECT(ng_report_settings(text, sizeof text, &ran, &ran) > 0 &&
           strstr(text, "for the next start only (this start did not use them): none\n") &&
           strstr(text, "other settings: none\n"));
    /* no launch stop at this start (left alone, or no game yet): settings.txt now, said so, nothing more */
    EXPECT(ng_report_settings(text, sizeof text, NULL, &now) > 0 &&
           strstr(text, "settings: settings.txt now (no launch stop at this game start)\nsettings not at their default: ") ==
               text && strstr(text, " render=30") && !strstr(text, "changed since"));
    /* a small room: cut, never past it */
    EXPECT(ng_report_settings(text, 40, &ran, &now) < 40);
}

/* the report's timeline: one line a minute from the core's counters and the hitch ring, kept in memory, into the zip */
static void test_timeline(void)
{
    static char text[NG_TL_LINES * 200 + 1024], zip[1 << 20], said[200];
    char hp[512], pp[512];
    snprintf(hp, sizeof hp, "%s", path("hitches.txt"));
    snprintf(pp, sizeof pp, "%s", path("hitches-prev.txt"));
    ng_hitch_begin(hp, pp);
    ng_timeline_begin();
    EXPECT(ng_timeline_text(text, sizeof text) == -1); /* no line yet: no timeline.txt */
    static struct ng_shared sh;
    memset(&sh, 0, sizeof sh);
    memset(&ring, 0, sizeof ring);
    ring.aim_us = 33333;
    sh.copy = NG_COPY_SHOWING, sh.flip_status[6] = 2ull << 32;
    const struct ng_sensors sn = { 70, 60, 40, 50, 2230, 180 };
    /* four minutes of 30 frames of the game a second, taken twice a second as the loader does: the first minute MOTION,
     * the second with a held queue, a hold that ran out and was dropped, and a frame of 100 ms; the third FSR3; the
     * fourth paused (nothing moves) */
    uint32_t at = 0;
    for (long long t = 0; t <= 4 * 60000; t += 500) {
        const int minute = (int)((t - 1) / 60000), paused = minute == 3;
        for (int i = 0; t && !paused && i < 15; i++, at += 33) {
            const int slow = minute == 1 && t == 90000 && i == 0;
            core_frame(at, slow ? 100000 : 33333, slow ? NG_HITCH_LATE : 0);
            sh.show_flips++, sh.extra_flips++, sh.warp_frames++;
            sh.fsr3_generated += minute == 2;
        }
        if (minute == 1 && t == 90000)
            sh.pace_waits += 5, sh.pace_full++, sh.pair_drops++, sh.ring_full += 2;
        sh.copy = paused ? NG_COPY_PAUSED : NG_COPY_SHOWING;
        ng_hitch_take(&ring, hp, pp);
        ng_timeline_take(&sh, &sn, t);
    }
    EXPECT(ng_timeline_text(text, sizeof text) > 0 && count_lines(text, "#") == 2 && count_lines(text, "  ") == 4);
    EXPECT(strstr(text, "\n  1 min | real  30.0 gen  30.0 | frame  33.3 ms, slowest   33.3 ms | hitches 0 | hold 0 | full 0, "
                        "dropped 0 | ring 0 | pending 2 | made by MOTION | 60 C 2230 MHz 180 W\n"));
    EXPECT(strstr(text, "\n  2 min | real  30.0 gen  30.0 | frame  33.4 ms, slowest  100.0 ms | hitches 1 | hold 5 | full 1, "
                        "dropped 1 | ring 2 | pending 2 | made by MOTION |"));
    EXPECT(strstr(text, "\n  3 min | real  30.0 gen  30.0 | frame  33.3 ms, slowest   33.3 ms | hitches 0 |") &&
           strstr(text, "| made by FSR3 |"));
    EXPECT(strstr(text, "\n  4 min | real   0.0 gen   0.0 | frame  -1.0 ms, slowest   -1.0 ms | hitches 0 |") &&
           strstr(text, "| made by none, paused |"));
    /* a core started again (its counters from 0): that minute gives no line, the next one does */
    memset(&sh, 0, sizeof sh);
    ng_timeline_take(&sh, &sn, 5 * 60000);
    sh.show_flips = 600;
    ng_timeline_take(&sh, &sn, 6 * 60000);
    EXPECT(ng_timeline_text(text, sizeof text) > 0 && count_lines(text, "  ") == 5 && strstr(text, "\n  6 min | real  10.0 "));
    /* into the report, from memory */
    EXPECT(ng_report_write(&(struct ng_report_in){ dir, path("patches"), path("none.xml"), "", NG_REPORT_ASKED, NULL }, said,
                           sizeof said) == 0);
    FILE *z = fopen(path("report.zip"), "rb");
    const size_t zn = z ? fread(zip, 1, sizeof zip, z) : 0;
    if (z)
        fclose(z);
    EXPECT(has(zip, zn, "  timeline.txt (one line a minute") && has(zip, zn, "timeline.txt# one line a minute") &&
           has(zip, zn, "\n  2 min | real  30.0 gen  30.0 | frame  33.4 ms"));
    /* ten hours at most, as ps5-mvfg's: later minutes are not kept */
    for (int m = 7; m < 700; m++)
        ng_timeline_take(&sh, &sn, (long long)m * 60000);
    EXPECT(ng_timeline_text(text, sizeof text) > 0 && count_lines(text, "") == (int)NG_TL_LINES + 3 &&
           strstr(text, "\n# (600 lines: no more this game)\n") && strstr(text, "\n601 min |") && !strstr(text, "\n602 min |"));
    if (fails)
        printf("  timeline:\n%.2000s\n", text);
}

/* A core started again in the same game (loader/main.c run_once: the next try after a core that ended): its counters
 * began at 0. By the next line the new core may have passed the old one's frames shown and added, while another counter
 * the line subtracts is still lower: such a minute gives no line either, whichever counter it is (a line across the two
 * cores read "full 4294967294, dropped 4294967295 | ring 4294967293"). The old core: 300 frames in its first seconds,
 * then the pause menu; `which` is what it alone counted. The new core: MOTION at 30 FPS */
static void test_timeline_restart(void)
{
    static char text[NG_TL_LINES * 200 + 1024];
    static const char *const names[6] = { "full", "dropped", "ring", "FSR3", "mix", "the frames' time" };
    char hp[512], pp[512];
    snprintf(hp, sizeof hp, "%s", path("hitches.txt"));
    snprintf(pp, sizeof pp, "%s", path("hitches-prev.txt"));
    static struct ng_shared sh;
    const struct ng_sensors sn = { 70, 60, 40, 50, 2230, 180 };
    for (int which = 0; which < 6; which++) {
        ng_hitch_begin(hp, pp);
        ng_timeline_begin();
        memset(&sh, 0, sizeof sh);
        memset(&ring, 0, sizeof ring);
        ring.aim_us = 33333;
        sh.copy = NG_COPY_SHOWING;
        /* the old core, taken twice a second as the loader does. which 5: its frames took 40 ms (25 FPS), no hitch */
        const uint32_t old_us = which == 5 ? 40000 : 33333;
        uint32_t at = 0, old_frames = 0;
        for (long long t = 0; t <= 60000; t += 500) {
            for (int i = 0; t && old_frames < 300 && i < (which == 5 ? 12 : 15); i++, at += old_us / 1000, old_frames++) {
                core_frame(at, old_us, 0);
                sh.show_flips++, sh.extra_flips++;
                sh.warp_frames += which != 4, sh.fsr3_generated += which == 3, sh.mix_frames += which == 4;
            }
            if (t == 2000)
                sh.pace_full += which == 0 ? 2 : 0, sh.pair_drops += which == 1, sh.ring_full += which == 2 ? 3 : 0;
            ng_hitch_take(&ring, hp, pp);
            ng_timeline_take(&sh, &sn, t);
        }
        /* the new core: its block and its hitch ring from 0 (loader/inject.c ng_inject_probe). In the game 10.5 s
         * before the line of minute 2: 330 frames by then, more than the old core's 300, in less time than its 12 s */
        memset(&sh, 0, sizeof sh);
        memset(&ring, 0, sizeof ring);
        ring.aim_us = 33333;
        sh.copy = NG_COPY_SHOWING;
        at = 0;
        for (long long t = 109500; t <= 180000; t += 500) {
            for (int i = 0; i < 15; i++, at += 33) {
                core_frame(at, 33333, 0);
                sh.show_flips++, sh.extra_flips++, sh.warp_frames++;
            }
            ng_hitch_take(&ring, hp, pp);
            ng_timeline_take(&sh, &sn, t);
        }
        const int ok = ng_timeline_text(text, sizeof text) > 0 && strstr(text, "\n  1 min | real   5.0 gen   5.0 |") &&
                       !strstr(text, "\n  2 min |") && count_lines(text, "  ") == 2 &&
                       strstr(text, "\n  3 min | real  30.0 gen  30.0 | frame  33.3 ms, slowest   33.3 ms | hitches 0 | hold 0 | "
                                    "full 0, dropped 0 | ring 0 | pending 0 | made by MOTION | 60 C 2230 MHz 180 W\n");
        EXPECT(ok);
        if (!ok)
            printf("  timeline, a core started again, the old core alone counted %s:\n%.1500s\n", names[which],
                   strstr(text, "\n  1 min") ? strstr(text, "\n  1 min") + 1 : text);
    }
}

/* a launch block as the blob leaves it (core/regstub.c): want = hz_want; supported < -1000 = no answer */
static struct ng_launch answered(uint32_t want, int32_t supported, int32_t rc)
{
    struct ng_launch l;
    memset(&l, 0, sizeof l);
    l.magic = NG_LAUNCH_MAGIC, l.hz_want = want;
    if (supported > -1000)
        l.hz_asked = 2, l.hz_supported = supported, l.hz_rc = rc;
    return l;
}

/* The console decided at the launch stop (loader/screen.c ng_console_decide, as loader/main.c decided() uses it): the
 * very first start on a PS5 Pro (no state/console.txt, and before the game the loader's reading is not plausible) gets
 * the Pro's preset and mode; the file keeps the answer for a reading that is not plausible. A game whose "is a PS5
 * Pro" check answers "no" already (another tool told it base PS5) takes the base PS5's side for that start, and the
 * file is not written from that */
static void test_console(void)
{
    char line[512];
    struct ng_console_start c;
    struct ng_cfg cfg;
    unlink(path("console.txt"));
    ng_cfg_defaults(&cfg);
    EXPECT(cfg.preset == NG_PRESET_AUTO); /* AUTO by default: the model decides the mode */
    put_file("console-settings.txt", "preset=1\n");
    /* before the game: no file, the loader's reading not plausible: not known, the base PS5's mode (the old way) */
    EXPECT(ng_console_read(path("console.txt")) == NG_MODEL_UNKNOWN);
    EXPECT(ng_settings_load(path("console-settings.txt"), &cfg, NG_MODEL_UNKNOWN) == 0 && cfg.mode == 0);
    /* the launch stop on a Pro (13654 MiB read there): the Pro's mode, 40 to 120, and the file written */
    memset(&c, 0, sizeof c);
    int model = ng_console_decide(&c, path("console.txt"), NG_MODEL_PRO, 0);
    EXPECT(model == NG_MODEL_PRO && c.wrote == 1 && ng_console_read(path("console.txt")) == NG_MODEL_PRO);
    EXPECT(ng_settings_load(path("console-settings.txt"), &cfg, model) == 0 && cfg.mode == 1 && ng_preset_sets("mode"));
    EXPECT(ng_mode_launch(cfg.mode, NG_SCREEN_UNKNOWN) == 1 && ng_mode_lifts(1) && ng_mode_asks_120hz(1));
    EXPECT(ng_console_status(line, sizeof line, &c) > 0 &&
           !strcmp(line, "console=PS5 Pro (read at the game's start, kept in state/console.txt)\n"));
    /* the next start: read there again, the same: the file stays as it is */
    c.decided = 0;
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_PRO, 0) == NG_MODEL_PRO && c.wrote == 0);
    /* a start whose reading is not plausible: the file's answer */
    c.decided = 0;
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_UNKNOWN, 0) == NG_MODEL_PRO && c.wrote == 0);
    EXPECT(ng_console_status(line, sizeof line, &c) > 0 && strstr(line, "not readable at the game's start: state/console.txt"));
    /* the game's "is a PS5 Pro" check: as the game ships it (its import stub), and as another tool left it */
    static const uint8_t stock[16] = { 0xff, 0x25, 0x0a, 0x33, 0x48, 0x01, 0x68, 0x06,
                                       0x01, 0x00, 0x00, 0xe9, 0x80, 0xef, 0xff, 0xff };
    uint8_t off[16];
    memcpy(off, stock, sizeof off);
    memcpy(off, (const uint8_t[]){ 0x31, 0xc0, 0xc3 }, 3);
    EXPECT(!ng_console_told_base(stock) && ng_console_told_base(off));
    /* told base PS5 on a Pro: the base PS5's preset and mode for this start, the file still says pro */
    c.decided = 0;
    model = ng_console_decide(&c, path("console.txt"), NG_MODEL_PRO, ng_console_told_base(off));
    EXPECT(model == NG_MODEL_BASE && c.model == NG_MODEL_PRO && c.wrote == 0 && ng_console_read(path("console.txt")) == NG_MODEL_PRO);
    EXPECT(ng_settings_load(path("console-settings.txt"), &cfg, model) == 0 && cfg.mode == 0);
    EXPECT(ng_console_status(line, sizeof line, &c) > 0 &&
           !strcmp(line, "console=PS5 Pro, the game was told base PS5 by another tool: NG takes the base PS5's side\n"));
    /* never written from that answer: with no file and no reading, told: base side, still no file */
    unlink(path("console.txt"));
    c.decided = 0;
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_UNKNOWN, 1) == NG_MODEL_BASE && c.wrote == 0 &&
           ng_console_read(path("console.txt")) == NG_MODEL_UNKNOWN);
    /* a base PS5 read at the launch stop: written, its mode; a second stop of the same start keeps saying so */
    c.decided = 0;
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_BASE, 0) == NG_MODEL_BASE && c.wrote == 1 &&
           ng_console_read(path("console.txt")) == NG_MODEL_BASE);
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_BASE, 0) == NG_MODEL_BASE && c.wrote == 1);
    EXPECT(ng_settings_load(path("console-settings.txt"), &cfg, NG_MODEL_BASE) == 0 && cfg.mode == 0);
    put_file("console.txt", "something\n");
    EXPECT(ng_console_read(path("console.txt")) == NG_MODEL_UNKNOWN);

    /* the launch stop's decision as loader/main.c decided() makes it (ng_start_decide): a first start on a Pro, no
     * state/console.txt: the Pro's preset and mode, and the patches see the Pro, not told */
    unlink(path("console.txt"));
    struct ng_cfg made;
    struct ng_start_made m = { .cfg = &cfg };
    memset(&c, 0, sizeof c);
    ng_cfg_defaults(&cfg);
    EXPECT(ng_start_decide(&m, &made, &c, path("console.txt"), path("console-settings.txt"), NG_MODEL_PRO, 0,
                           NG_SCREEN_UNKNOWN) == 1);
    EXPECT(m.model == NG_MODEL_PRO && m.told == 0 && m.skipped == 0 && m.mode == 1 && m.by_preset == 1 && cfg.mode == 1 &&
           made.mode == 1 && made.preset == NG_PRESET_AUTO && ng_console_read(path("console.txt")) == NG_MODEL_PRO);
    /* the same on a screen known to offer no 120 Hz: the setting stays 1, the patches see the start as 30 to 60 */
    c.decided = 0;
    EXPECT(ng_start_decide(&m, &made, &c, path("console.txt"), path("console-settings.txt"), NG_MODEL_PRO, 0, 0) == 1 &&
           made.mode == 0 && cfg.mode == 1);
    /* the game told base PS5: the base PS5's preset and mode, the patches see the base PS5 and `told` */
    c.decided = 0;
    EXPECT(ng_start_decide(&m, &made, &c, path("console.txt"), path("console-settings.txt"), NG_MODEL_PRO, 1,
                           NG_SCREEN_UNKNOWN) == 0);
    EXPECT(m.model == NG_MODEL_BASE && m.told == 1 && m.mode == 0 && m.by_preset == 1 && made.mode == 0 && c.model == NG_MODEL_PRO &&
           ng_console_read(path("console.txt")) == NG_MODEL_PRO);
    /* no settings file: the defaults, said by skipped -1 (the loader wrote the file at its start: loader/main.c) */
    c.decided = 0;
    EXPECT(ng_start_decide(&m, &made, &c, path("console.txt"), path("no-such-settings.txt"), NG_MODEL_PRO, 0,
                           NG_SCREEN_UNKNOWN) == cfg.mode && m.skipped == -1 && m.model == NG_MODEL_PRO);

    /* told only after the launch stop (the PS Patch System may write after it): the start keeps the Pro's side, the
     * status says so; state/console.txt stays as it is */
    c.decided = 0;
    EXPECT(ng_console_decide(&c, path("console.txt"), NG_MODEL_PRO, ng_console_told_base(stock)) == NG_MODEL_PRO);
    EXPECT(ng_console_seen(&c, -1) == 0 && ng_console_seen(&c, 0) == 0 && c.told_late == 0);
    EXPECT(ng_console_seen(&c, ng_console_told_base(off)) == 1 && c.told_late == 1 && ng_console_seen(&c, 1) == 0);
    EXPECT(c.start == NG_MODEL_PRO && ng_console_read(path("console.txt")) == NG_MODEL_PRO);
    EXPECT(ng_console_status(line, sizeof line, &c) > 0 &&
           !strcmp(line, "console=PS5 Pro (read at the game's start); the game was told base PS5 by another tool only after "
                         "NG's launch stop: this start keeps the PS5 Pro's side (presets, patches, mode) while the game runs as "
                         "a base PS5\n"));
    /* a new start: decided again, nothing late yet; told at its launch stop: nothing late either */
    c.decided = 0;
    ng_console_decide(&c, path("console.txt"), NG_MODEL_PRO, 1);
    EXPECT(c.told_late == 0 && ng_console_seen(&c, 1) == 0 && c.told_late == 0);
    /* not decided (no launch stop at this start): nothing to compare with */
    c.decided = 0;
    EXPECT(ng_console_seen(&c, 1) == 0);
    /* a base PS5 told late: its side anyway */
    ng_console_decide(&c, path("console.txt"), NG_MODEL_BASE, 0);
    EXPECT(ng_console_seen(&c, 1) == 1 && ng_console_status(line, sizeof line, &c) > 0 &&
           strstr(line, "; the game's Pro check answers \"no\" too (another tool's write after NG's launch stop)\n"));
    if (fails)
        printf("  console: %s", line);
}

/* the screen between starts and the mode a start runs (loader/screen.c) */
/* the core's display measure in a status run: ms as ticks of a 1 GHz clock, and the frame the core runs on */
static void seen_ms(struct ng_screen_run *s, double ms, double wait0, double wait1)
{
    s->seen.tsc_hz = 1000000000ull;
    s->seen.measured = (uint64_t)(ms * 1e6 + 0.5);
    s->seen.wait[0] = (uint64_t)(wait0 * 1e6 + 0.5), s->seen.wait[1] = (uint64_t)(wait1 * 1e6 + 0.5);
    s->seen.wait_rc = 0;
    s->display_ms = ms;
}

/* status.txt added_why= (loader/screen.c ng_screen_added): each decision that holds a start below the mode set, the
 * first the head; "; also:" only with two or more */
static void test_added(void)
{
    char line[1536];
    int head = -9;
    struct ng_launch l = answered(1, 1, 0); /* 120 Hz granted */
    struct ng_screen_run s = { .mode = 1, .by_preset = 1, .known = 1, .launch = 1, .unlock = 1, .l = &l };
    seen_ms(&s, 8.342, 8.34, 8.344);
    s.seen.rate_found = -1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_NOT_YET &&
           !strcmp(line, "added_why=none yet: no frame of NG's shown (frame generation not started, paused before its first "
                         "frame, or Unlocked)\n"));
    /* the proven case: granted, 8.342 ms, two added */
    s.seen.mode_live = 2, s.seen.added = 2, s.seen.vblank = 8342000, s.seen.shown = 100;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET &&
           !strcmp(line, "added_why=as set: 40 to 120, 2 added to each frame of the game (3x)\n"));
    /* slow waits of no shape the VRR rule takes (25.025 and 25.030 ms: a screen whose lowest rate is outside the
     * band, or a measure gone wrong), the flips timed, not yet 120 Hz: one added frame, by the display */
    seen_ms(&s, 25.028, 25.025, 25.03);
    s.seen.vblank = 25028000, s.seen.added = 1, s.force = 1, s.seen.flip_check = 1, s.seen.flip_runs = 5,
    s.seen.flip_short = 1, s.seen.flip_min = 14290000, s.seen.flip_mode = NG_FLIP_MODE_VSYNC;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           !strcmp(line, "added_why=40 to 120 adds 1 frame, not 2: the display frame the core runs on is 25.03 ms, 10 ms or "
                         "more, the measure's, of waits 25.025 and 25.030 ms, neither a 120 Hz frame (the flips are timed: "
                         "5 runs, 1 at 12.5 ms a flip or less of the 2 that take 120 Hz, the shortest 14.29 ms; the game's "
                         "flip mode 1)\n"));
    s.flip_wide = 1, s.seen.flip_mode = 2;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           strstr(line, "1 at 15.0 ms a flip or less") && strstr(line, "flip mode 2 (not at the next vblank: no run is timed))\n"));
    s.flip_wide = 0, s.seen.flip_mode = NG_FLIP_MODE_VSYNC;
    s.force = 0, s.seen.flip_check = 0;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           strstr(line, "is 25.03 ms, 10 ms or more, the measure's, of waits 25.025 and 25.030 ms, neither a 120 Hz frame (no "
                        "flip check (force_120hz=0))\n"));
    /* both waits at a VRR screen's lowest rate (20.870 and 20.876 ms) with force_120hz=0: one added, and the line says
     * that the VRR rule takes them with force_120hz=1 */
    seen_ms(&s, 20.873, 20.87, 20.876);
    s.seen.vblank = 20873000;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           !strcmp(line, "added_why=40 to 120 adds 1 frame, not 2: the display frame the core runs on is 20.87 ms, 10 ms or "
                         "more, the measure's, of waits 20.870 and 20.876 ms, both a screen with VRR at its lowest rate, "
                         "which the VRR rule takes with force_120hz=1 and 120 Hz granted (no flip check (force_120hz=0))\n"));
    /* the same with force_120hz=1: the VRR rule took 119.88 Hz at the measure (vblank_forced), two added, named */
    s.force = 1, s.seen.forced = 1, s.seen.vblank = 8342000, s.seen.added = 2;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET &&
           !strcmp(line, "added_why=as set: 40 to 120, 2 added to each frame of the game (3x; the display frame taken as "
                         "119.88 Hz by the VRR rule: both waits of the measure a screen with VRR at its lowest rate, "
                         "output_decision=)\n"));
    s.seen.forced = 0, s.seen.vblank = 25028000, s.seen.added = 1;
    /* status.txt pace_grid= (loader/main.c): the grid's display frame as fitted, the words from before, or on a screen
     * with VRR (grid_vrr) 119.88 Hz with no fit and the game's own frame time its period follows */
    EXPECT(ng_screen_grid(line, sizeof line, 0, 0.0) > 0 &&
           !strcmp(line, "(the display frame the grid runs on, fitted to the times of the shown flips; 0 = not measured yet: "
                         "no grid) "));
    EXPECT(ng_screen_grid(line, sizeof line, 1, 31.546) > 0 &&
           !strcmp(line, "(the display frame the grid runs on: 119.88 Hz with no fit, a screen with VRR by the VRR rule, "
                         "output_decision=) game_ms=31.546 (the game's own frame time, which the period follows there, "
                         "from the mode's frame time to three of them; 0 = not measured yet) "));
    EXPECT(ng_screen_grid(line, 40, 1, 31.546) == 0);
    /* the flip check took 120 Hz: the core runs on 119.88 Hz, two added */
    s.force = 1, s.seen.flip_check = 2, s.seen.vblank = 8342000, s.seen.added = 2;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET &&
           !strcmp(line, "added_why=as set: 40 to 120, 2 added to each frame of the game (3x; the display frame taken as "
                         "119.88 Hz from the flips)\n"));
    /* the console's case (a PS5 Pro with VRR on, 120 Hz granted): the waits 8.319 and 20.884 ms, and the VRR rule took
     * 119.88 Hz at the measure (vblank_forced): two added, and the line names the rule */
    seen_ms(&s, 14.602, 8.319, 20.884);
    s.seen.flip_check = 0, s.seen.forced = 1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET &&
           !strcmp(line, "added_why=as set: 40 to 120, 2 added to each frame of the game (3x; the display frame taken as "
                         "119.88 Hz by the VRR rule: one wait of the measure a 120 Hz frame, output_decision=)\n"));
    /* the same waits with force_120hz=0: the measure's mean, one added, and which wait force_120hz=1 would take */
    s.force = 0, s.seen.forced = 0, s.seen.vblank = 14602000, s.seen.added = 1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           !strcmp(line, "added_why=40 to 120 adds 1 frame, not 2: the display frame the core runs on is 14.60 ms, 10 ms or "
                         "more, the measure's, of waits 8.319 and 20.884 ms, one a 120 Hz frame, which the VRR rule takes "
                         "with force_120hz=1 and 120 Hz granted (no flip check (force_120hz=0))\n"));
    /* an output at 60 Hz whose measure had a wait gone wrong (25.02 and 8.34 ms, a mean of 16.68 ms): one wait a 120 Hz
     * frame, but not one the VRR rule takes (common/ng_launch.h ng_display_waits_vrr), so the flip check times it */
    seen_ms(&s, 16.683, 25.025, 8.342);
    s.force = 1, s.seen.vblank = 16683000, s.seen.flip_check = 1, s.seen.flip_runs = 0;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_DISPLAY &&
           strstr(line, "of waits 25.025 and 8.342 ms, one a 120 Hz frame, but the two as an output at 60 Hz gives them "
                        "with a wait gone wrong, which the VRR rule does not take ("));
    seen_ms(&s, 14.602, 8.319, 20.884);
    s.force = 0, s.seen.vblank = 14602000, s.seen.flip_check = 0;
    /* force_120hz=2's own 119.88 Hz, named so */
    s.force = 2, s.seen.forced = 1, s.seen.vblank = 8342000, s.seen.added = 2;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET &&
           strstr(line, "(3x; the display frame taken as 119.88 Hz by force_120hz=2)\n"));
    seen_ms(&s, 20.873, 20.87, 20.876);
    s.force = 1, s.seen.forced = 0, s.seen.flip_check = 2;
    /* the mix in the generator's place: one added */
    s.seen.added = 1, s.seen.mix = 30;
    s.seen.upscaler_hooked = 1, s.seen.fsr3_state = 0, s.seen.motion_memory = 0;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_MIX &&
           !strcmp(line, "added_why=40 to 120 adds 1 frame, not 2: the last frame of the game had the mix, none of the "
                         "generator's (30 of 100 frames of the game so far; why the generator made none: upscaler_hooked=1, "
                         "fsr3=state 0, motion_memory=0)\n"));
    /* the flips' rate not NG's (common/ng_inject.h ng_rate_live: rate_other), worded as a measure */
    s.seen.added = 2, s.seen.rate_found = 1, s.seen.rate_asked = 0, s.seen.rate_other = 1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_RATE &&
           !strcmp(line, "added_why=the flips read rate 1, NG set 0 (a game slower than the mode reads so too; "
                         "flip_rate_live=)\n"));
    s.seen.rate_found = 0, s.seen.rate_other = 0; /* found, and NG's: nothing to say */
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_AS_SET);
    /* the game's frame limit: not lifted, put back, or the game's own step back */
    s.unlock = -1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_LIMIT &&
           !strcmp(line, "added_why=the game's frame limit holds the game at 30 FPS: its places were not as expected at the "
                         "launch: not lifted (frame_limit=, pace_grid= floor_fps=0)\n"));
    s.unlock = 1, s.limit_back = 1;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && strstr(line, "put back after the system's no (limit_back=1)"));
    s.limit_back = 0, s.seen.floor_fps = 30;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_LIMIT &&
           strstr(line, "lifted at the launch, but the game's frame step reads its own 1/30 s now (frame_limit=, pace_grid= "
                        "floor_fps=30)\n") && !strstr(line, "also"));
    /* all at once: the system said no (force_120hz=0), the start runs 30 to 60, the flips' rate not NG's, the limit:
     * the mode run the head, the others after it */
    l = answered(1, 0, -1);
    s.force = 0, s.seen.mode_live = 1, s.seen.added = 1, s.seen.rate_found = 1, s.seen.rate_other = 1, s.unlock = -1,
    s.seen.floor_fps = 0;
    EXPECT(ng_screen_added(line, sizeof line, &s, &head) > 0 && head == NG_ADDED_RUN &&
           !strcmp(line, "added_why=40 to 120 set, the start runs 30 to 60 (output_decision=: 30 to 60: the system said no "
                         "(force_120hz=0: no display measure overrules it)); also: the flips read rate 1, NG set 0 (a game "
                         "slower than the mode reads so too; flip_rate_live=); also: the game's frame limit holds the "
                         "game at 30 FPS: its places were not as expected at the launch: not lifted (frame_limit=, "
                         "pace_grid= floor_fps=0)\n"));
    /* no room: nothing written */
    EXPECT(ng_screen_added(line, 40, &s, &head) == 0);

    /* blackbox.txt's lines (ng_screen_added_log): a head once it held at two ticks in a row. A start: none yet, then as
     * set; a slow game's flip rate read for one tick, then as set again: no line for it, nor for the mix of one tick */
    struct ng_added_log g = NG_ADDED_LOG_INIT;
    static const int ticks[] = { NG_ADDED_NOT_YET, NG_ADDED_NOT_YET, NG_ADDED_AS_SET, NG_ADDED_AS_SET, NG_ADDED_RATE,
                                 NG_ADDED_AS_SET, NG_ADDED_MIX, NG_ADDED_AS_SET, NG_ADDED_AS_SET, NG_ADDED_DISPLAY,
                                 NG_ADDED_DISPLAY, NG_ADDED_DISPLAY };
    static const int want[] = { 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0 };
    for (unsigned i = 0; i < sizeof ticks / sizeof ticks[0]; i++)
        EXPECT(ng_screen_added_log(&g, ticks[i]) == want[i]);
    EXPECT(g.lines == 3 && g.head == NG_ADDED_DISPLAY);
    /* at most NG_ADDED_LOGS lines a start: a head that flaps every two ticks stops writing */
    int lines = 0;
    for (int i = 0; i < 200; i++)
        lines += ng_screen_added_log(&g, (i / 2) % 2 ? NG_ADDED_RATE : NG_ADDED_AS_SET);
    EXPECT(lines == NG_ADDED_LOGS - 3 && g.lines > NG_ADDED_LOGS);
}

/* B5-9: Frame Generation Off gives the game as it ships. The game's own frame step goes back where NG's is in the game
 * (lifted at the launch, or while the game runs: unlock 2), and NG's comes back at On; where the step is the game's own
 * anyway (not lifted, put back after the system's no, places not as expected) nothing is written either way */
static void test_off_step(void)
{
    /* lifted at the launch: Off puts it back, On lifts it again; Off again after On puts it back again */
    EXPECT(ng_screen_off_step(1, 1, 0, 0) == NG_OFF_STEP_BACK);
    EXPECT(ng_screen_off_step(1, 1, 0, 1) == NG_OFF_STEP_NONE);  /* back already */
    EXPECT(ng_screen_off_step(0, 1, 0, 1) == NG_OFF_STEP_LIFT);
    EXPECT(ng_screen_off_step(0, 1, 0, 0) == NG_OFF_STEP_NONE);  /* On, nothing of Off's to undo */
    EXPECT(ng_screen_off_step(1, 1, 0, -1) == NG_OFF_STEP_BACK); /* a put back that failed: tried again */
    EXPECT(ng_screen_off_step(0, 1, 0, -1) == NG_OFF_STEP_NONE);
    /* lifted while the game runs (a Frame Rates change, unlock 2), and lifted with limit_back's try failed (-1) */
    EXPECT(ng_screen_off_step(1, 2, 0, 0) == NG_OFF_STEP_BACK && ng_screen_off_step(1, 1, -1, 0) == NG_OFF_STEP_BACK);
    /* the game's own already: not lifted (30 to 60), places not as expected, put back after the system's no */
    EXPECT(ng_screen_off_step(1, 0, 0, 0) == NG_OFF_STEP_NONE && ng_screen_off_step(1, -1, 0, 0) == NG_OFF_STEP_NONE &&
           ng_screen_off_step(1, 1, 1, 0) == NG_OFF_STEP_NONE);
    /* a Frame Rates change while Off put the game's own back for good (limit_back 1): On does not lift it */
    EXPECT(ng_screen_off_step(0, 1, 1, 1) == NG_OFF_STEP_NONE);
}

/* beta6: Frame Generation Off put the game's step (1/30 s) back on the 120 Hz output of 40 to 120, where the game's
 * own flip rate 1 lets it run up to 60 FPS: game speed followed the frame rate. The step goes back only where the
 * game's own rate on a steady output holds it at or under its N FPS */
static void test_off_holds(void)
{
    EXPECT(ng_screen_off_holds(16.683, 16.68, 16.69, 1, 30) == 1); /* 59.94 Hz, rate 1: 30 FPS at most */
    EXPECT(ng_screen_off_holds(16.667, 16.66, 16.67, 1, 30) == 1); /* 60 Hz */
    EXPECT(ng_screen_off_holds(16.683, 16.68, 16.69, 2, 30) == 1); /* rate 2 at 60 Hz: 20 FPS */
    EXPECT(ng_screen_off_holds(16.683, 16.68, 16.69, 0, 30) == 0); /* rate 0: 60 FPS on a 1/30 step */
    EXPECT(ng_screen_off_holds(8.342, 8.34, 8.34, 1, 30) == 0);    /* 120 Hz, rate 1: 60 FPS (the beta6 report) */
    EXPECT(ng_screen_off_holds(8.342, 8.34, 8.34, 2, 30) == 0);    /* 120 Hz, rate 2: 40 FPS */
    EXPECT(ng_screen_off_holds(8.342, 8.34, 8.34, 3, 30) == 1);    /* 120 Hz, interval 4: 30 FPS */
    EXPECT(ng_screen_off_holds(0.0, 0.0, 0.0, 1, 30) == 0);        /* not measured yet */
    EXPECT(ng_screen_off_holds(20.9, 20.9, 20.9, 1, 30) == 0);     /* a VRR screen idling */
    EXPECT(ng_screen_off_holds(8.342, 16.68, 16.69, 1, 30) == 0);  /* forced to 119.88 Hz, the output waits 60 Hz */
    EXPECT(ng_screen_off_holds(16.683, 8.34, 20.9, 1, 30) == 0);   /* waits of a VRR screen (the mean looks 60 Hz) */
    EXPECT(ng_screen_off_holds(16.683, 16.68, 16.69, 1, -1) == 0 && ng_screen_off_holds(16.683, 16.68, 16.69, 1, 0) == 0);
    EXPECT(ng_screen_off_holds(16.683, 16.68, 16.69, 1, 60) == 1); /* a step of 1/60 s under a 30 FPS rate: fine */
}

/* Frame Generation Off holds the game at the game rate of the Frame Rates row (core/show.c off_flip, the setting
 * off_lock): the flip rate for it by the output (common/ng_launch.h ng_off_rate), and status.txt's words */
static void test_off_lock(void)
{
    const uint64_t hz = 1000000000ull, v120 = 8342000, v60 = 16683000;
    char line[256];
    EXPECT(ng_mode_game_fps(0) == 30 && ng_mode_game_fps(1) == 40 && ng_mode_game_fps(2) == 60 && ng_mode_game_fps(3) == 0 &&
           ng_mode_game_fps(-1) == 0 && ng_mode_game_fps(4) == 0);
    /* 119.88 Hz: 40 FPS every third display frame (25.03 ms), 30 FPS every fourth, 60 FPS every second */
    EXPECT(ng_off_rate(40, v120, v120, v120, 0, hz) == 2 && ng_off_rate(30, v120, v120, v120, 0, hz) == 3 &&
           ng_off_rate(60, v120, v120, v120, 0, hz) == 1);
    EXPECT(ng_off_rate(40, 8333333, 8333333, 8333333, 0, hz) == 2); /* 120.00 Hz */
    /* 59.94 and 60 Hz: 30 FPS every second, 60 FPS every one; 40 FPS does not divide */
    EXPECT(ng_off_rate(30, v60, v60, v60, 0, hz) == 1 && ng_off_rate(30, 16667000, 16667000, 16667000, 0, hz) == 1 &&
           ng_off_rate(60, v60, v60, v60, 0, hz) == 0 && ng_off_rate(40, v60, v60, v60, 0, hz) == -1);
    /* 100 Hz and 50 Hz: neither 40 nor 30 FPS; at 240 Hz 30 FPS is more display frames than the rate knows */
    EXPECT(ng_off_rate(40, 10000000, 10000000, 10000000, 0, hz) == -1 &&
           ng_off_rate(30, 10000000, 10000000, 10000000, 0, hz) == -1 &&
           ng_off_rate(30, 20000000, 20000000, 20000000, 0, hz) == -1 &&
           ng_off_rate(30, 4166667, 4166667, 4166667, 0, hz) == -1);
    /* not a steady output: the waits of a screen with VRR, a frame forced to 119.88 Hz on an output that waits 60 Hz
     * frames, a VRR screen idling, a wait refused; and nothing measured */
    EXPECT(ng_off_rate(40, v120, 8340000, 20900000, 0, hz) == -1 && ng_off_rate(40, v120, 16680000, 16690000, 0, hz) == -1 &&
           ng_off_rate(30, 20900000, 20900000, 20900000, 0, hz) == -1 && ng_off_rate(40, v120, v120, v120, -1, hz) == -1);
    EXPECT(ng_off_rate(0, v120, v120, v120, 0, hz) == -1 && ng_off_rate(40, 0, 0, 0, 0, hz) == -1 &&
           ng_off_rate(40, v120, v120, v120, 0, 0) == -1);
    /* the waits within 1.0 ms of the display frame, as ng_screen_off_holds */
    EXPECT(ng_off_rate(40, v120, v120 - 900000, v120 + 900000, 0, hz) == 2 &&
           ng_off_rate(40, v120, v120 - 1100000, v120, 0, hz) == -1 && ng_off_rate(40, v120, v120, v120 + 1100000, 0, hz) == -1);

    /* status.txt off_lock= */
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_NOT_OFF, -1, 0, 8.342, 0) > 0 && !strcmp(line, "not Off"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_HELD, 2, 40, 8.342, 0) > 0 &&
           !strcmp(line, "held at 40 FPS: NG's flip rate 2, a frame of the game every 3 display frames of 8.342 ms"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_OWN, -1, 30, 16.683, 0) > 0 &&
           !strcmp(line, "the game's own flip rate gives the row's 30 FPS on this output: nothing set"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_NO_OUTPUT, -1, 40, 8.342, 0) > 0 &&
           strstr(line, "none: this output cannot lock the row's game rate") && strstr(line, "VRR") &&
           strstr(line, "the game's own flip rate"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_UNLOCKED, -1, 0, 16.683, 0) > 0 &&
           !strcmp(line, "none: started as Unlocked"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_SWITCH, -1, 0, 8.342, 0) > 0 && !strcmp(line, "none: off_lock=0"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_REFUSED, -1, 30, 8.342, (int32_t)0x80290001) > 0 &&
           !strcmp(line, "none: the system refused the flip rate for 30 FPS (answer 0x80290001): the game's own flip rate"));
    EXPECT(ng_screen_off_lock(line, sizeof line, 99, -1, 0, 8.342, 0) > 0 && !strcmp(line, "?"));
    EXPECT(ng_screen_off_lock(line, sizeof line, NG_OFF_CHANGE, -1, 0, 8.342, 0) > 0 &&
           !strcmp(line, "none while a Frame Rates change or the 120 Hz question runs: the game's own flip rate"));
    EXPECT(ng_screen_off_lock(line, 20, NG_OFF_HELD, 2, 40, 8.342, 0) == 0); /* no room */

    /* status.txt frame_limit=, where NG's frame step stays for Off: held by NG's rate, or the game's own rate */
    EXPECT(ng_screen_off_kept(line, sizeof line, 2, 40) > 0 &&
           !strcmp(line, "NG's while Frame Generation is Off: the game is held at 40 FPS by NG's flip rate 2 (off_lock=), its "
                         "time follows the time its frames take"));
    EXPECT(ng_screen_off_kept(line, sizeof line, -1, 40) > 0 &&
           !strcmp(line, "NG's while Frame Generation is Off: the game's own flip rate is not a 30 FPS lock on this output"));
    EXPECT(ng_screen_off_kept(line, 40, 2, 40) == 0);
}

/* What state/screen.txt keeps (ng_screen_keep): an answer that says something of the screen, written when the file
 * says otherwise; a question that failed or was not put keeps nothing. *kept follows the file */
static void test_screen_kept(void)
{
    const char *file = path("screen.txt");
    unlink(file);
    int kept = ng_screen_read(file);
    EXPECT(kept == NG_SCREEN_UNKNOWN);
    EXPECT(ng_screen_keep(file, NG_SCREEN_UNKNOWN, &kept) == 0 && ng_screen_read(file) == NG_SCREEN_UNKNOWN);
    EXPECT(ng_screen_keep(file, 1, &kept) == 1 && kept == 1 && ng_screen_read(file) == 1);
    EXPECT(ng_screen_keep(file, 1, &kept) == 0); /* the file says so already */
    EXPECT(ng_screen_keep(file, 0, &kept) == 1 && kept == 0 && ng_screen_read(file) == 0 &&
           ng_mode_launch(1, ng_screen_read(file)) == 0);
    EXPECT(ng_screen_keep(file, 0, &kept) == 0 && ng_screen_keep(file, NG_SCREEN_UNKNOWN, &kept) == 0 &&
           ng_screen_read(file) == 0);
    EXPECT(ng_screen_keep(file, 1, &kept) == 1 && ng_screen_read(file) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 1);
    /* a file that cannot be written: -1, and *kept stays what the file has */
    {
        int k = 1;
        EXPECT(ng_screen_keep("/nonexistent-ng-dir/screen.txt", 0, &k) == -1 && k == 1);
    }
    /* a file of 1.0.0-beta5's first fixes with no_once=1 in it: its hz120 line alone counts */
    put_file("screen.txt", "# x\nhz120=1\nno_once=1\n");
    EXPECT(ng_screen_read(file) == 1);
    unlink(file);
}

/* The 120 Hz question alone while the game runs (loader/screen.c ng_hz_ask_*, as loader/main.c hz_question and
 * wait_closed use it): asked at a change of the setting mode to one that needs 120 Hz; "none" sets it back, "yes" keeps
 * it, a question that failed, was not put or got no answer changes nothing */
static void test_hz_ask(void)
{
    char line[512];
    const char *file = path("screen.txt");
    unlink(file);
    int kept = NG_SCREEN_UNKNOWN, to = -1;
    struct ng_hz_ask a = NG_HZ_ASK_INIT;
    /* the first tick takes the start's setting: the start's own question decides for it */
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_NONE && !ng_hz_ask_holds(&a, 1) && a.asked == 0);
    /* a real 60 Hz screen, 30 to 60 at the start, 40 to 120 picked in the menu: asked at once, and a change of
     * mode_now=1 waits for the answer */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    EXPECT(ng_hz_ask_next(&a, 0, 1, 0) == NG_HZ_NEXT_NONE && ng_hz_ask_holds(&a, 1));
    EXPECT(ng_hz_ask_next(&a, 1, 1, 500) == NG_HZ_NEXT_ASK && a.kind == NG_HZ_ASK_CHANGE && a.from == 0 &&
           ng_hz_ask_holds(&a, 1));
    EXPECT(ng_hz_ask_next(&a, 1, 1, 1000) == NG_HZ_NEXT_WAIT);
    /* "none": set back to 30 to 60, the "no" kept, one notification; nothing asked of the core while settings.txt
     * still reads 1 */
    EXPECT(ng_hz_ask_answer(&a, 1, 1, 0, 0.4, &to) == NG_HZ_SAID_BACK && to == 0 && a.kind == NG_HZ_ASK_NONE);
    EXPECT(ng_screen_keep(file, 0, &kept) == 1 && ng_screen_read(file) == 0 && ng_mode_launch(1, ng_screen_read(file)) == 0);
    EXPECT(ng_hz_ask_holds(&a, 1) && !ng_hz_ask_holds(&a, 0));
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates to 30 to 60."));
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 &&
           !strcmp(line, "hz_question=asked 1, answered 1 (failed or not put 0), no answer 0, not put (NG not in the game) 0, "
                         "set back 1; last: a Frame Rates change: answer 0 in 0.4 ms; last set back: 1 (40 to 120) to 0 (30 "
                         "to 60)\n"));
    /* the next tick reads 0: no question, nothing held */
    EXPECT(ng_hz_ask_next(&a, 0, 1, 2000) == NG_HZ_NEXT_NONE && !ng_hz_ask_holds(&a, 0));
    /* settings.txt could not be written: the player is told what to set */
    a.back_rc = -1;
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: set Frame Rates to 30 to 60."));
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 && strstr(line, "to 0 (30 to 60), settings.txt NOT written\n"));
    /* from 40 to 120 (which runs as 30 to 60 on such a screen) to 60 to 120: to 30 to 60, never to a 120 Hz mode; the
     * notification says why the row is not back at 40 to 120. The other way round the same */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 1, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 2, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 2, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
           to == 0);
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "60 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates to 30 to 60, "
                         "as 40 to 120 needs one too."));
    a.back_rc = -1;
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "60 to 120 FPS needs a 120 Hz screen, and this one offers none: set Frame Rates to 30 to 60, as 40 "
                         "to 120 needs one too."));
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 2, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
           to == 0);
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates to 30 to 60, "
                         "as 60 to 120 needs one too."));
    /* from a mode that needs no 120 Hz: back to exactly that one, and the notification names no other. From Unlocked: to
     * Unlocked, to either 120 Hz mode */
    for (int m = 1; m <= 2; m++) {
        a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
        ng_hz_ask_next(&a, 3, 1, 0);
        EXPECT(ng_hz_ask_next(&a, m, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, m, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
               to == 3 && ng_hz_ask_holds(&a, m) && !ng_hz_ask_holds(&a, 3));
        EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
               !strcmp(line, m == 1 ? "40 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates "
                                      "to Unlocked."
                                    : "60 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates "
                                      "to Unlocked."));
    }
    /* from 30 to 60 to 60 to 120: back to 30 to 60, the note as for 40 to 120 above */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 2, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 2, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
           to == 0);
    EXPECT(ng_hz_ask_note(line, sizeof line, &a) == 1 &&
           !strcmp(line, "60 to 120 FPS needs a 120 Hz screen, and this one offers none: FGNG set Frame Rates to 30 to 60."));
    /* a 120 Hz screen: "yes" is kept, the setting stays, a change of mode_now=1 goes on */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 2, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 2, 1, 1, 0.0, &to) == NG_HZ_SAID_YES &&
           !ng_hz_ask_holds(&a, 2) && ng_hz_ask_note(line, sizeof line, &a) == 0);
    EXPECT(ng_screen_keep(file, 1, &kept) == 1 && ng_screen_read(file) == 1);
    /* the question failed (an error code) or was not put (the system's function not found): nothing changes */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK &&
           ng_hz_ask_answer(&a, 1, 1, (int32_t)0x80290001, 0.0, &to) == NG_HZ_SAID_FAILED && !ng_hz_ask_holds(&a, 1) &&
           a.failed == 1 && a.backs == 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_NONE); /* not asked again until the setting changes */
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 && strstr(line, "answer 0x80290001 in 0.0 ms\n"));
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 0, 0, 0.0, &to) == NG_HZ_SAID_FAILED);
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 && strstr(line, "not put (the system's function not found), 0"));
    /* no answer in NG_HZ_ASK_WAIT_MS: given up, nothing changes */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 100) == NG_HZ_NEXT_ASK);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 100 + NG_HZ_ASK_WAIT_MS) == NG_HZ_NEXT_WAIT);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 101 + NG_HZ_ASK_WAIT_MS) == NG_HZ_NEXT_LATE && a.was == NG_HZ_ASK_CHANGE &&
           !ng_hz_ask_holds(&a, 1) && a.late == 1);
    /* the player turned back before the answer: "none" is kept, nothing set back */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_next(&a, 0, 1, 10) == NG_HZ_NEXT_WAIT &&
           ng_hz_ask_answer(&a, 0, 1, 0, 0.0, &to) == NG_HZ_SAID_NONE && !ng_hz_ask_holds(&a, 0) && a.backs == 0);
    /* force_120hz=1 on a screen whose system says none while this start's display measure found 120 Hz output
     * (NG_RUN_NO_MEASURED, which runs the mode as set): a change from 40 to 120 to 60 to 120 is not set back, its
     * "none" counts as "yes" as at the start; without the measure it is set back */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.force = 1, a.measured = 1;
    ng_hz_ask_next(&a, 1, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 2, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 2, 1, 0, 0.0, &to) == NG_HZ_SAID_YES &&
           a.backs == 0 && a.overruled == 1 && !ng_hz_ask_holds(&a, 2) && ng_hz_ask_note(line, sizeof line, &a) == 0);
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 &&
           strstr(line, "set back 0, none taken as 120 Hz by the display measure 1; last: a Frame Rates change: answer 0"));
    a.measured = 0;
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
           to == 0);
    /* force_120hz=0: the system's answer decides, the measure counts for nothing */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.force = 0, a.measured = 1;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK);
    /* force_120hz=2, the trial that runs 40 to 120 and 60 to 120 whatever the system answers: "none" is kept, the
     * setting stays */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.force = 2;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_NONE &&
           a.backs == 0 && !ng_hz_ask_holds(&a, 1));
    /* a change to a mode that needs no 120 Hz asks nothing */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 1, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 0, 1, 0) == NG_HZ_NEXT_NONE && ng_hz_ask_next(&a, 3, 1, 0) == NG_HZ_NEXT_NONE && a.asked == 0);
    /* NG not in the game (loader/main.c wait_closed): a change cannot be asked, nothing changes; a question that
     * waited when the core left is given up at once */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 0, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 0, 0) == NG_HZ_NEXT_CANNOT && a.was == NG_HZ_ASK_CHANGE && a.cannot == 1 &&
           ng_hz_ask_next(&a, 1, 0, 0) == NG_HZ_NEXT_NONE);
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_next(&a, 1, 0, 1) == NG_HZ_NEXT_LATE);
    /* the start's question put again (NG_START_KEEP_AGAIN): asked at the first tick, its "none" sets nothing back */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.start_due = 1;
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && a.kind == NG_HZ_ASK_START && !a.start_due);
    EXPECT(ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_NONE && a.was == NG_HZ_ASK_START && a.backs == 0);
    EXPECT(ng_hz_ask_status(line, sizeof line, &a) > 0 && strstr(line, "last: the start's question put again: answer 0"));
    /* ... and cannot be put while NG is not in the game */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.start_due = 1;
    EXPECT(ng_hz_ask_next(&a, 1, 0, 0) == NG_HZ_NEXT_CANNOT && a.was == NG_HZ_ASK_START && !a.start_due);
    /* a change while the start's question waits: held, and asked after it */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.start_due = 1;
    EXPECT(ng_hz_ask_next(&a, 0, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_next(&a, 1, 1, 10) == NG_HZ_NEXT_WAIT &&
           ng_hz_ask_holds(&a, 1));
    EXPECT(ng_hz_ask_answer(&a, 1, 1, 1, 0.0, &to) == NG_HZ_SAID_YES && ng_hz_ask_holds(&a, 1));
    EXPECT(ng_hz_ask_next(&a, 1, 1, 20) == NG_HZ_NEXT_ASK && a.kind == NG_HZ_ASK_CHANGE && a.from == 0);
    unlink(file);
}

/* The rule for 120 Hz, case by case, over starts (state/screen.txt; loader/main.c screen_start_keep and hz_question
 * do what these functions decide) */
static void test_hz_cases(void)
{
    char line[512];
    const char *file = path("screen.txt");
    struct ng_launch l;
    struct ng_screen_run s;
    int to = -1;
    struct ng_hz_ask a;
    /* 1. a 120 Hz TV on another input at the game start: the start's question says none. The start runs as 30 to
     * 60 and keeps nothing yet; asked again once frame generation runs, the TV on its input: "yes", the next start is
     * made for the mode set */
    put_file("screen.txt", "hz120=1\n");
    l = answered(1, 0, -1);
    s = (struct ng_screen_run){ .mode = 1, .known = 1, .kept = ng_screen_read(file), .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN && ng_screen_read(file) == 1);
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.start_due = 1;
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 1, 0.0, &to) == NG_HZ_SAID_YES);
    EXPECT(ng_screen_keep(file, 1, &s.kept) == 0 && ng_screen_read(file) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 1);
    /* the TV still on another input when asked again: kept as a "no", the next start is made for 30 to 60 and asks,
     * and its "yes" gives the mode back from the start after it: one start, never a lock */
    EXPECT(ng_screen_keep(file, 0, &s.kept) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 0);
    l = answered(2, 1, -1);
    s = (struct ng_screen_run){ .mode = 1, .known = 0, .kept = 0, .launch = 0, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_YES &&
           ng_screen_keep(file, 1, &s.kept) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 1);
    /* 2. a real 60 Hz screen, 40 to 120 picked in the menu: set back at once (test_hz_ask), the "no" kept: a 120 Hz
     * mode set later some other way (Preset, NG not in the game) gives a start made for 30 to 60 */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_hz_ask_next(&a, 0, 1, 0);
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK && ng_hz_ask_answer(&a, 1, 1, 0, 0.0, &to) == NG_HZ_SAID_BACK &&
           to == 0 && ng_screen_keep(file, 0, &s.kept) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 0);
    /* AUTO's 40 to 120 on a Pro, a real 60 Hz screen, no "no" kept yet (the first start): the start runs as 30 to 60,
     * asks again, "none" too: kept, every start after it is made for 30 to 60 and asks */
    unlink(file);
    l = answered(1, 0, -1);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = NG_SCREEN_UNKNOWN, .kept = NG_SCREEN_UNKNOWN,
                                .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN);
    EXPECT(ng_screen_keep(file, 0, &s.kept) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 0);
    l = answered(2, 0, -1);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = 0, .kept = 0, .launch = 0, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING && ng_screen_read(file) == 0);
    /* 3. the screen swapped between starts. To a 60 Hz one ("yes" kept): this start runs as 30 to 60, asks again, the
     * "none" is kept; the next start is made for 30 to 60 */
    put_file("screen.txt", "hz120=1\n");
    l = answered(1, 0, -1);
    s = (struct ng_screen_run){ .mode = 2, .known = 1, .kept = 1, .launch = 2, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN &&
           ng_screen_keep(file, 0, &s.kept) == 1 && ng_mode_launch(2, ng_screen_read(file)) == 0);
    /* to a 120 Hz one ("no" kept): the start was made for 30 to 60 and runs so, its "yes" is kept at once and said */
    l = answered(2, 1, -1);
    s = (struct ng_screen_run){ .mode = 2, .known = 0, .kept = 0, .launch = 0, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_YES &&
           ng_screen_keep(file, 1, &s.kept) == 1 && ng_mode_launch(2, ng_screen_read(file)) == 2);
    EXPECT(ng_screen_note(line, sizeof line, &s) == 1 && strstr(line, "It offers 120 Hz now: 60 to 120 FPS from the next game start."));
    /* a mode that needs no 120 Hz: a start's "none" is not asked again, nothing kept */
    l = answered(0, 0, -1);
    s = (struct ng_screen_run){ .mode = 0, .known = 1, .kept = 1, .launch = 0, .l = &l };
    EXPECT(ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING);
    /* 4. the question fails. At the start (an error code): nothing kept, nothing asked again; the next start is made as
     * the starts before decided */
    l = answered(1, 0, -1);
    l.hz_supported = (int32_t)0x80290005; /* answered (hz_asked 2) with an error code */
    s = (struct ng_screen_run){ .mode = 1, .known = 1, .kept = 1, .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING && ng_screen_read(file) == 1);
    /* asked again, or at a change, and failed or given up: nothing kept, the setting stays */
    a = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    a.start_due = 1;
    EXPECT(ng_hz_ask_next(&a, 1, 1, 0) == NG_HZ_NEXT_ASK &&
           ng_hz_ask_answer(&a, 1, 1, (int32_t)0x80290005, 0.0, &to) == NG_HZ_SAID_FAILED);
    EXPECT(ng_hz_ask_next(&a, 2, 1, 0) == NG_HZ_NEXT_ASK &&
           ng_hz_ask_answer(&a, 2, 1, (int32_t)0x80290005, 0.0, &to) == NG_HZ_SAID_FAILED && !ng_hz_ask_holds(&a, 2));
    EXPECT(ng_screen_read(file) == 1 && a.backs == 0);
    unlink(file);
}

static void test_screen(void)
{
    char line[1024];
    const char *file = path("screen.txt");
    unlink(file);
    /* no file: not known; a start that asked nothing keeps nothing */
    EXPECT(ng_screen_read(file) == NG_SCREEN_UNKNOWN);
    struct ng_launch l = answered(1, -2000, 0);
    EXPECT(ng_screen_answer(&l) == NG_SCREEN_UNKNOWN &&
           ng_screen_start_keep(&(struct ng_screen_run){ .mode = 1, .kept = NG_SCREEN_UNKNOWN, .l = &l }) ==
               NG_START_KEEP_NOTHING);
    /* 1. the first start in 40 to 120 (AUTO's on a Pro), on a 60 Hz screen: the launch was made for 40 to 120, the
     * answer says no 120 Hz. The start runs 30 to 60, the frame limit is back (limit_back=1). The "none" is not kept
     * yet: the question is put again once frame generation runs (one start with the TV on another input must not make
     * the next a 30 to 60 one), and that answer is kept */
    l = answered(1, 0, -1);
    struct ng_screen_run s = { .mode = 1, .by_preset = 1, .known = NG_SCREEN_UNKNOWN, .kept = NG_SCREEN_UNKNOWN,
                               .launch = 1, .unlock = 1, .limit_back = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0);
    EXPECT(ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN);
    s.again = 1;
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "screen_120hz=no (this start: offered 0, 120 Hz requested") &&
           strstr(line, "known at the launch: not known)\n") &&
           strstr(line, "mode_run=0 (30 to 60) for this start: mode=1 (40 to 120, the preset's) needs a 120 Hz screen, and this "
                        "screen offers none (answer 0). Since the answer came: the game's frame limit is back; the upscaler and "
                        "graphics stay as for 40 to 120 until the next start, which is made for 30 to 60 only if the "
                        "question put again once frame generation runs says none too\n"));
    /* asked again: none too. A "no" from now on, and the status says the next start is made for 30 to 60 */
    EXPECT(ng_screen_keep(file, 0, &s.kept) == 1 && ng_screen_read(file) == 0);
    s.again = 2;
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "until the next start, which is made for 30 to 60\n"));
    /* asked again: 120 Hz (the TV was on another input at the start): kept, the next start is made for the mode, and
     * the player is told */
    EXPECT(ng_screen_keep(file, 1, &s.kept) == 1 && ng_screen_read(file) == 1 && ng_mode_launch(1, ng_screen_read(file)) == 1);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "until the next start, which is made for the mode set: the screen offered 120 Hz when asked again\n"));
    EXPECT(ng_screen_again_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "The screen offers 120 Hz now: 40 to 120 FPS from the next game start."));
    /* the question put again got no answer: nothing kept, the next start is made for the mode and asks */
    s.kept = NG_SCREEN_UNKNOWN, s.again = -1;
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "which is made for the mode set and asks again (the question put again got no answer)\n"));
    EXPECT(ng_screen_keep(file, 0, &s.kept) == 1 && ng_screen_read(file) == 0);
    s.again = 2;
    EXPECT(ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: the game runs at 30 to 60 FPS."));
    /* the frame limit could not be put back: said so */
    s.limit_back = -1;
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "could NOT be put back (it stays lifted)"));
    /* not tried: the switch limit_back is 0 (the default) */
    s.limit_back = 0;
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "the game's frame limit stays lifted (limit_back=0)"));
    /* an answer wins over the core's measure: granted 120 Hz, a display measured slow while the output switched */
    {
        const struct ng_launch g = answered(1, 1, 0);
        const struct ng_screen_run m = { .mode = 1, .known = NG_SCREEN_UNKNOWN, .launch = 1, .unlock = 1, .l = &g,
                                         .display_ms = 16.68 };
        EXPECT(ng_screen_mode(&m) == 1);
    }
    /* 2. the next start: the screen known to have none. The start is made for 30 to 60 (hz_want 2), the question is
     * put again; a mode the player set himself gets the same, and the status names it */
    EXPECT(ng_mode_launch(2, ng_screen_read(file)) == 0);
    l = answered(2, 0, -1);
    s = (struct ng_screen_run){ .mode = 2, .by_preset = 0, .known = 0, .kept = 0, .launch = 0, .l = &l };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING); /* a "no" already */
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "screen_120hz=no (this start: offered 0, not requested; known at the launch: no)") &&
           strstr(line, "mode_run=0 (30 to 60) for this start: mode=2 (60 to 120, set in settings.txt or the game's menu) needs a "
                        "120 Hz screen, and this screen offered none when asked before, so the start was made for "
                        "30 to 60 (frame limit, upscaler and graphics). It offers none at this start either: the next start "
                        "is made for 30 to 60 too\n"));
    EXPECT(ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "Frame Rates 60 to 120 runs as 30 to 60 FPS: this screen offered no 120 Hz at this start and the ones "
                         "before. Each game start asks it again."));
    /* B5-17: the question fails at such a start (an error code, the screen's link not settled): no answer about the
     * screen, nothing kept, and the player told why it runs as 30 to 60 and that the next start asks again */
    l = answered(2, 0, -1);
    l.hz_supported = (int32_t)0x80290005; /* answered (hz_asked 2) with an error code */
    EXPECT(ng_screen_answer(&l) == NG_SCREEN_UNKNOWN && ng_screen_mode(&s) == 0 &&
           ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING && ng_screen_read(file) == 0);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "screen_120hz=no (this start: the question failed (0x80290005): nothing kept; known at the launch: no)") &&
           strstr(line, "graphics). The question failed at this start (0x80290005): nothing kept, the next start is made for 30 "
                        "to 60 too and asks again\n"));
    EXPECT(ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "Frame Rates 60 to 120 runs as 30 to 60 FPS at this start: the screen had no 120 Hz at the starts "
                         "before, and the question failed now. The next game start asks again."));
    l = answered(2, 0, -1);
    /* 3. a 120 Hz screen plugged in since: this start stays 30 to 60, the next one gets the mode again */
    l = answered(2, 1, -1);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_YES &&
           ng_screen_keep(file, 1, &s.kept) == 1 && ng_screen_read(file) == 1);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "screen_120hz=yes") &&
           strstr(line, "It offers 120 Hz now: the next start is made for the mode set\n"));
    EXPECT(ng_mode_launch(2, ng_screen_read(file)) == 2);
    /* 4. 120 Hz offered and granted: as set, no notification */
    l = answered(1, 1, 0);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = 1, .kept = 1, .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_start_keep(&s) == NG_START_KEEP_YES && ng_screen_keep(file, 1, &s.kept) == 0 &&
           ng_screen_note(line, sizeof line, &s) == 0);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "mode_run=1 (40 to 120): as set (the preset's)\n"));
    /* offered, the request refused: 30 to 60 at this start; the screen is kept as one with 120 Hz (the next start asks
     * again) */
    l = answered(1, 1, (int32_t)0x8029000b);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_answer(&l) == 1);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "the system refused it (answer 0x8029000b)") &&
           strstr(line, "until the next start\n"));
    /* 5. no answer (the video functions not found): the mode as set until the core measures the display; a display
     * that is not 120 Hz makes the core show as 30 to 60 */
    l = answered(1, -2000, 0);
    s = (struct ng_screen_run){ .mode = 1, .known = NG_SCREEN_UNKNOWN, .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_mode(&s) == 1);
    seen_ms(&s, 8.33, 8.33, 8.33);
    EXPECT(ng_screen_mode(&s) == 1);
    seen_ms(&s, 10.0, 10.0, 10.0); /* 10 ms or more: the core's test (core/core.h mode_run, vblank_ticks * 100 >= tsc_hz) */
    EXPECT(ng_screen_mode(&s) == 0);
    seen_ms(&s, 9.99, 9.99, 9.99);
    EXPECT(ng_screen_mode(&s) == 1);
    seen_ms(&s, 16.68, 16.68, 16.68);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "not answered") &&
           strstr(line, "the display measures 16.68 ms a frame: the core shows as 30 to 60"));
    /* 6. 30 to 60 and Unlocked are never changed; no launch of NG's: the setting */
    l = answered(0, 0, -1);
    s = (struct ng_screen_run){ .mode = 3, .known = 0, .launch = 3, .l = &l, .display_ms = 16.68 };
    EXPECT(ng_screen_mode(&s) == 3 && ng_screen_note(line, sizeof line, &s) == 0);
    s.mode = 0, s.launch = 0;
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "mode_run=0 (30 to 60): as set"));
    s = (struct ng_screen_run){ .mode = 1, .known = 0, .launch = -1, .l = NULL };
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "no launch of NG's"));
    /* a file that is not ours, or damaged: not known */
    put_file("screen.txt", "hz120=7\n");
    EXPECT(ng_screen_read(file) == NG_SCREEN_UNKNOWN);
    put_file("screen.txt", "# x\nxhz120=1\nhz120=0\n");
    EXPECT(ng_screen_read(file) == 0);
    /* too small a buffer: nothing */
    EXPECT(ng_screen_status(line, 40, &s) == 0);

    /* 7. the display measure as the core reads it: ticks, decided by common/ng_launch.h alone (ng_screen_measured) */
    s = (struct ng_screen_run){ .mode = 1, .known = NG_SCREEN_UNKNOWN, .launch = 1, .unlock = 1, .l = &l };
    EXPECT(ng_screen_measured(&s) == -1);
    seen_ms(&s, 8.342, 8.34, 8.344);
    EXPECT(ng_screen_measured(&s) == 1);
    seen_ms(&s, 8.342, 0.0, 16.683);
    EXPECT(ng_screen_measured(&s) == -1);
    seen_ms(&s, 16.683, 16.68, 16.686);
    EXPECT(ng_screen_measured(&s) == 0);
    seen_ms(&s, 8.342, 8.34, 8.344);
    s.seen.wait_rc = (int32_t)0x80290001;
    EXPECT(ng_screen_measured(&s) == -1);
    /* 8. the system said no at a start made for 40 to 120, the frame limit stayed lifted, force_120hz=1: the notification
     * waits for the display measure (-1); a display that measures 120 Hz (both waits answered, each 120 Hz) runs the mode
     * as set, the status says why, and the screen is kept as one with 120 Hz for the next start (ps5-mvfg decides by the
     * measure, never by ConfigureOutput's answer) */
    unlink(file);
    l = answered(1, 0, -1);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = NG_SCREEN_UNKNOWN, .kept = NG_SCREEN_UNKNOWN,
                                .launch = 1, .unlock = 1, .l = &l, .force = 1 };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == -1);
    EXPECT(ng_mode_run_waits(s.mode, &l, s.force, s.limit_back <= 0)); /* loader/main.c: the "no" is not kept yet */
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60 so far: the system said no; the display measure decides"));
    seen_ms(&s, 8.342, 8.34, 8.344);
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_note(line, sizeof line, &s) == 0);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "mode_run=1 (40 to 120): as set (the preset's); the system said no (offered 0, answer 0xffffffff), but "
                        "the display measures 8.34 ms a frame: the output is 120 Hz\n"));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=120 Hz by the measure: the system said no, the display measures 120 Hz with both "
                        "waits answered and each 120 Hz (force_120hz=1") &&
           strstr(line, "; system: offered 0, request answer 0xffffffff; display: measured 8.342 ms (waits 8.340 and 8.344 ms): "
                        "120 Hz; flip check: not timed; HDR off; force_120hz=1; frames added to each frame of the game: none "
                        "yet\n"));
    EXPECT(ng_screen_start_keep(&s) == NG_START_KEEP_YES && ng_screen_keep(file, 1, &s.kept) == 1 &&
           ng_screen_read(file) == 1 && ng_screen_keep(file, 1, &s.kept) == 0);
    s.kept = NG_SCREEN_UNKNOWN;
    /* force_120hz=0: the rule from before the switch: the "no" stands whatever the measure, nothing waits for it, and
     * the "no" is kept at the launch */
    s.force = 0;
    EXPECT(ng_screen_mode(&s) == 0 && !ng_mode_run_waits(s.mode, &l, s.force, 1) && ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: the game runs at 30 to 60 FPS."));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: the system said no (force_120hz=0: no display measure overrules it)"));
    s.force = 1;
    /* one wait refused and back at once, the other a full 60 Hz frame: an average of 8.34 ms that is no 120 Hz. The "no"
     * stands (30 to 60), the notification goes, and the question is put again once frame generation runs */
    unlink(file);
    seen_ms(&s, 8.342, 0.0, 16.683);
    EXPECT(ng_screen_measured(&s) == -1 && ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == 1 &&
           ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN);
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: the system said no, and the display measure does not overrule it"));
    unlink(file);
    seen_ms(&s, 8.342, 8.34, 8.344);
    s.seen.wait_rc = (int32_t)0x80290001; /* a wait refused */
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_start_keep(&s) == NG_START_KEEP_AGAIN);
    /* the same with the display measured slow: 30 to 60, the notification goes then; a "no" kept already stays */
    seen_ms(&s, 16.683, 16.68, 16.686);
    s.kept = 0;
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == 1 &&
           ng_screen_start_keep(&s) == NG_START_KEEP_NOTHING &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: the game runs at 30 to 60 FPS."));
    s.kept = NG_SCREEN_UNKNOWN;
    /* no measure will come (loader/main.c screen_wait_end): the held notification goes as the answer says */
    seen_ms(&s, 0.0, 0.0, 0.0);
    EXPECT(ng_screen_note(line, sizeof line, &s) == -1);
    s.no_measure = 1;
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "40 to 120 FPS needs a 120 Hz screen, and this one offers none: the game runs at 30 to 60 FPS."));
    s.no_measure = 0;
    seen_ms(&s, 16.683, 16.68, 16.686);
    /* the request refused: the notification says so (it said "offers none" before) */
    l = answered(1, 1, (int32_t)0x8029000b);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "40 to 120 FPS: the system refused 120 Hz output (0x8029000b), so the game runs at 30 to 60 FPS."));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: the system said no, and the display measure does not overrule it") &&
           strstr(line, "; system: offered 0x1, request answer 0x8029000b; display: measured 16.683 ms"));
    /* the question failed: this start runs as 30 to 60 by it (no 120 Hz asked for can be granted), the line shows the
     * code, and the player is told the next start asks again */
    l = answered(1, 0, -1);
    l.hz_supported = (int32_t)0x80290005;
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "; system: offered 0x80290005, request answer 0xffffffff;"));
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "needs a 120 Hz screen, and the system's question "
                                                                      "failed (answer 0x80290005). Since the answer came:") &&
           !strstr(line, "which is made for 30 to 60"));
    EXPECT(ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "40 to 120 FPS: the question for 120 Hz output failed (0x80290005), so the game runs at 30 to 60 FPS at "
                         "this start. The next game start asks again."));
    l = answered(1, 1, (int32_t)0x8029000b);
    /* limit_back put the frame limit back: a 120 Hz measure does not bring the mode back (the game is held at 30); the line
     * goes by what the loader did, not by the switch */
    s.limit_back = 1;
    seen_ms(&s, 8.342, 8.34, 8.344);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: the system said no, and limit_back put the game's frame limit back"));
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "the game's frame limit is back"));
    EXPECT(!ng_mode_run_waits(s.mode, &l, s.force, s.limit_back <= 0));
    /* limit_back=1 that could not put it back (-1): the frame limit stays lifted, so the 120 Hz measure gives the mode */
    s.limit_back = -1;
    EXPECT(ng_screen_mode(&s) == 1);
    /* force_120hz=2 with the frame limit put back: 30 to 60 all the same, as the loader's frame limit says */
    s.limit_back = 1, s.force = 2;
    EXPECT(ng_screen_mode(&s) == 0);
    s.limit_back = 0, s.force = 0;
    /* 9. a start made for 30 to 60 (no 120 Hz at the last start) whose answer is "yes" now: the notification says the next
     * start gets the mode (it said "this one offers none" before) */
    l = answered(2, 1, -1);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = 0, .launch = 0, .l = &l, .force = 1 };
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_note(line, sizeof line, &s) == 1 &&
           !strcmp(line, "Frame Rates 40 to 120 runs as 30 to 60 FPS at this start: the screen had no 120 Hz at the starts "
                         "before. It offers 120 Hz now: 40 to 120 FPS from the next game start."));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: the start was made for 30 to 60 (no 120 Hz when the screen was asked "
                        "before: state/screen.txt); system: offered 0x1, not requested (no 120 Hz at the starts before)"));
    /* a 120 Hz measure there: still 30 to 60 at this start (frame limit not lifted), and nothing says the next start
     * changes: only the system's answer is kept at such a start */
    l = answered(2, 0, -1);
    seen_ms(&s, 8.342, 8.34, 8.344);
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_status(line, sizeof line, &s) > 0 && !strstr(line, "It offers 120 Hz now"));
    /* 10. the tester's case: granted, the display measured slow (a VRR screen idling). The mode stays as set (as before),
     * the status says the two disagree and what force_120hz=1 does; with it on, the flips are timed, and once they show
     * 120 Hz the core runs on 119.88 Hz (two added frames) */
    l = answered(1, 1, 0);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 1, .known = 1, .launch = 1, .unlock = 1, .l = &l };
    seen_ms(&s, 20.873, 20.87, 20.876);
    s.seen.hdr = 1, s.seen.mode_live = 2, s.seen.added = 1, s.seen.output_read = 1;
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_note(line, sizeof line, &s) == 0);
    EXPECT(ng_screen_status(line, sizeof line, &s) > 0 && strstr(line, "mode_run=1 (40 to 120): as set (the preset's)\n"));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=DISAGREE: the system granted 120 Hz, but the display measures 20.87 ms a frame, so "
                        "40 to 120 adds 1 frame to each frame of the game, not 2; its waits are both a screen with VRR at its "
                        "lowest rate while nothing flips (20.87 and 20.88 ms, 20.6 to 21.2 ms: no output at a fixed 60 or 120 "
                        "Hz ends a wait there); force_120hz=1 takes 119.88 Hz from such a measure (the VRR rule); system: "
                        "offered 0x1, request answer 0; display: measured 20.873 ms (waits 20.870 and 20.876 ms): not 120 Hz; "
                        "flip check: not timed; HDR on (10-bit); force_120hz=0; frames added to each frame of the game: 1 "
                        "(2x)\n") &&
           strstr(line, "output_status=not read yet (at the display measure, then about every 20 s)\n"));
    /* an output at 60 Hz in spite of the grant (16.68 ms): said so, and no switch is offered for it */
    seen_ms(&s, 16.683, 16.68, 16.686);
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "16.68 ms a frame, so 40 to 120 adds 1 frame to each frame of the game, not 2; a frame of about 16.68 ms "
                        "is an output at 60 Hz in spite of the grant; system:") &&
           !strstr(line, "force_120hz=1 times"));
    /* 60 to 120: no claim that the added frames differ */
    s.mode = 2, s.launch = 2;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "so the time grid and Anti-Lag run on that frame (60 to 120 adds 1 frame either way)"));
    s.mode = 1, s.launch = 1;
    /* slow waits of no shape the VRR rule takes: force_120hz=0 says what force_120hz=1 does (the flips timed) */
    seen_ms(&s, 25.028, 25.025, 25.03);
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "not 2; its waits are of no shape the VRR rule takes (neither a 120 Hz frame, nor both a screen with "
                        "VRR at its lowest rate, about 20.9 ms); force_120hz=1 times the flips while the game's ask for the "
                        "next vblank and takes 120 Hz from runs at 12.5 ms a flip or less, which no 60 Hz output shows; "));
    /* force_120hz=1, the flips timed: none yet, then runs that are not 120 Hz, then 120 Hz shown */
    s.force = 1, s.seen.flip_check = 1, s.seen.flip_mode = NG_FLIP_MODE_VSYNC;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "about 20.9 ms); the flips are timed (force_120hz=1): no run timed yet; system:") &&
           strstr(line, "; flip check: timing: 0 runs of two flips or more, 0 at 12.5 ms a flip or less, the shortest 0.000 ms; "
                        "the game's flip mode 1 (at the next vblank);"));
    s.seen.flip_mode = 2; /* the game's flips not at the next vblank: no run is timed, and the line says so */
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && strstr(line, "the game's flip mode 2 (not at the next vblank: no run is timed)"));
    s.seen.flip_mode = NG_FLIP_MODE_VSYNC;
    s.seen.flip_runs = 40, s.seen.flip_short = 1, s.seen.flip_min = 8342000;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "; the flips are timed (force_120hz=1): 40 runs so far, the shortest 8.34 ms a flip, 1 of them at 12.5 "
                        "ms or less (120 Hz is taken at 2); system:"));
    s.flip_wide = 1; /* the trial flip_wide: the limit in the texts is 15.0 ms */
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "; the flips are timed (force_120hz=1): 40 runs so far, the shortest 8.34 ms a flip, 1 of them at 15.0 "
                        "ms or less (120 Hz is taken at 2); system:") &&
           strstr(line, "; flip check: timing: 40 runs of two flips or more, 1 at 15.0 ms a flip or less, the shortest 8.342 ms; "));
    s.flip_wide = 0;
    s.display_ms = 8.342, s.seen.flip_check = 2, s.seen.flip_runs = 41, s.seen.flip_short = 2, s.seen.added = 2,
    s.seen.out_reads = 3, s.seen.out_changes = 1;
    s.seen.out_refresh[0] = 13, s.seen.out_refresh[1] = 3, s.seen.out_w[0] = s.seen.out_w[1] = 3840,
    s.seen.out_h[0] = s.seen.out_h[1] = 2160;
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=120 Hz: granted by the system and shown by the flips (force_120hz=1: 2 runs at 12.5 ms "
                        "a flip or less, the shortest 8.34 ms); the bare vblanks of the measure came 25.03 ms apart (as a "
                        "screen with VRR gives them while nothing flips); ") &&
           strstr(line, "(waits 25.025 and 25.030 ms): not 120 Hz; run on 8.342 ms (119.88 Hz) from the flips; flip check: "
                        "120 Hz shown: 41 runs of two flips or more, 2 at 12.5 ms a flip or less, the shortest 8.342 ms; the "
                        "game's flip mode 1 (at the next vblank); HDR on (10-bit); force_120hz=1; frames added to each frame "
                        "of the game: 2 (3x)\n") &&
           strstr(line, "output_status=at the display measure: answer 0 refresh id 13 3840x2160; last: answer 0 refresh id 3 "
                        "3840x2160; reads 3, refresh changed 1 times"));
    /* the proven case: granted, measured 8.34 ms: no flip check, the line says so */
    seen_ms(&s, 8.342, 8.34, 8.344);
    s.seen.flip_check = 0;
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=120 Hz: granted by the system and measured; ") && strstr(line, "flip check: not timed;"));
    /* the console's case (a PS5 Pro with VRR on, 120 Hz granted): the waits 8.319 and 20.884 ms, the VRR rule took
     * 119.88 Hz (vblank_forced): output_decision= names the rule and both waits; no flip check */
    seen_ms(&s, 14.602, 8.319, 20.884);
    s.seen.forced = 1, s.display_ms = 8.342;
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=120 Hz: granted by the system, and the measure shows a screen with VRR: one wait a "
                        "120 Hz frame (8.32 ms), the other 10 ms or more (20.88 ms; about 20.9 ms is its lowest rate while "
                        "nothing flips), so the core runs on 119.88 Hz, not on their mean of 14.60 ms (the VRR rule, "
                        "force_120hz=1); system: offered 0x1, "
                        "request answer 0; display: measured 14.602 ms (waits 8.319 and 20.884 ms): not 120 Hz; run on "
                        "8.342 ms (119.88 Hz) by the VRR rule (one wait a 120 Hz frame); flip check: not timed; HDR on "
                        "(10-bit); force_120hz=1; frames added to each frame of the game: 2 (3x)\n"));
    /* the same measure with force_120hz=0: DISAGREE, the waits named, and what force_120hz=1 would take */
    s.force = 0, s.seen.forced = 0, s.seen.added = 1, s.display_ms = 14.602;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=DISAGREE: the system granted 120 Hz, but the display measures 14.60 ms a frame, so "
                        "40 to 120 adds 1 frame to each frame of the game, not 2; its waits are a 120 Hz frame (8.32 ms) and "
                        "one of 10 ms or more (20.88 ms; about 20.9 ms is a screen with VRR at its lowest rate while nothing "
                        "flips); force_120hz=1 takes 119.88 Hz "
                        "from such a measure (the VRR rule); system: offered 0x1, request answer 0; display: measured "
                        "14.602 ms (waits 8.319 and 20.884 ms): not 120 Hz; flip check: not timed;"));
    s.force = 1, s.seen.added = 2;
    /* both waits at a VRR screen's lowest rate (20.870 and 20.876 ms), the VRR rule's second shape (a PS5 Pro with VRR
     * on and 120 Hz granted, 2 starts of 5 in ps5-mvfg's driver): 119.88 Hz at the measure, named so */
    seen_ms(&s, 20.873, 20.87, 20.876);
    s.seen.forced = 1, s.display_ms = 8.342;
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=120 Hz: granted by the system, and the measure shows a screen with VRR: both waits "
                        "its lowest rate while nothing flips (20.87 and 20.88 ms; 20.6 to 21.2 ms, where no output at a fixed "
                        "60 or 120 Hz ends a wait), so the core runs on 119.88 Hz, not on their mean of 20.87 ms (the VRR "
                        "rule, both waits idle, force_120hz=1); system: offered 0x1, request answer 0; display: measured "
                        "20.873 ms (waits 20.870 and 20.876 ms): not 120 Hz; run on 8.342 ms (119.88 Hz) by the VRR rule "
                        "(both waits a screen with VRR at its lowest rate); flip check: not timed; HDR on (10-bit); "
                        "force_120hz=1; frames added to each frame of the game: 2 (3x)\n"));
    if (fails)
        printf("  VRR idle: %s", line);
    /* the same waits as a start's second measure (the first gave waits the rule did not take: core/tests.c
     * display_measures): the line says they are the last of two; one measure, or none counted, says nothing; a refused
     * wait is named in its place (it is not measured again) */
    s.seen.measures = 2;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "display: measured 20.873 ms (waits 20.870 and 20.876 ms, the last of 2 measures): not 120 Hz; run on "
                        "8.342 ms (119.88 Hz) by the VRR rule (both waits a screen with VRR at its lowest rate); flip check: "
                        "not timed;"));
    s.seen.measures = 3, s.seen.wait_rc = (int32_t)0x80290001;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && strstr(line, "ms, a wait refused 0x80290001): ") &&
           !strstr(line, "measures"));
    s.seen.wait_rc = 0, s.seen.measures = 1;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && strstr(line, "(waits 20.870 and 20.876 ms): not 120 Hz") &&
           !strstr(line, "measures"));
    s.seen.measures = 0;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && !strstr(line, "measures"));
    s.seen.forced = 0;
    /* force_120hz=2 on the same start: the display taken as 119.88 Hz at the measure */
    seen_ms(&s, 20.873, 20.87, 20.876);
    s.force = 2, s.seen.flip_check = 0, s.seen.forced = 1;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=as set, the display taken as 119.88 Hz by force_120hz=2: the measure said 20.87 ms a "
                        "frame; ") &&
           strstr(line, "not 120 Hz; run on 8.342 ms (119.88 Hz) by force_120hz=2; flip check: not timed;"));
    s.seen.output_read = 0;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && strstr(line, "output_status=not read (output_read=0)\n"));
    s.seen.output_read = -1;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_status=not read: output_read was 0 when NG went into the game, or "
                        "sceVideoOutGetResolutionStatus was not found\n"));
    EXPECT(ng_screen_output(line, 60, &s) == 0);
    /* 11. force_120hz=2: a "no" kept from the last start does not count at the launch, a refusal does not lower the mode */
    EXPECT(ng_screen_launch_known(0, 2) == NG_SCREEN_UNKNOWN && ng_screen_launch_known(0, 1) == 0 &&
           ng_screen_launch_known(1, 2) == 1 && ng_screen_launch_known(NG_SCREEN_UNKNOWN, 2) == NG_SCREEN_UNKNOWN);
    EXPECT(ng_mode_launch(1, ng_screen_launch_known(0, 2)) == 1 && ng_mode_launch(1, ng_screen_launch_known(0, 0)) == 0);
    l = answered(1, 1, (int32_t)0x8029000b);
    s = (struct ng_screen_run){ .mode = 1, .by_preset = 0, .known = 0, .launch = 1, .unlock = 1, .l = &l, .force = 2 };
    seen_ms(&s, 16.683, 16.68, 16.686);
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_note(line, sizeof line, &s) == 0 && ng_screen_status(line, sizeof line, &s) > 0 &&
           strstr(line, "mode_run=1 (40 to 120): as set (set in settings.txt or the game's menu); forced by force_120hz=2, "
                        "whatever the system and the display measure say\n"));
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=as set, forced by force_120hz=2 (the system's answer not 120 Hz)"));
    /* force_120hz=2 where the start runs its mode without it (no answer, the display not measured yet): no "forced" */
    l = answered(1, 1, -1);
    l.hz_asked = 0;
    seen_ms(&s, 0.0, 0.0, 0.0);
    EXPECT(ng_screen_mode(&s) == 1 && ng_screen_status(line, sizeof line, &s) > 0 && !strstr(line, "forced by force_120hz") &&
           strstr(line, "mode_run=1 (40 to 120): as set (set in settings.txt or the game's menu)\n"));
    /* no answer, measured slow, force 2: forced; at 0: 30 to 60, said so */
    seen_ms(&s, 16.683, 16.68, 16.686);
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=as set, forced by force_120hz=2 (the system's answer not 120 Hz)"));
    s.force = 0;
    EXPECT(ng_screen_mode(&s) == 0 && ng_screen_output(line, sizeof line, &s) > 0 &&
           strstr(line, "output_decision=30 to 60: no answer from the system, and the display measures a frame of 10 ms or more"));
    s.force = 2;
    l = answered(1, 1, (int32_t)0x8029000b);
    /* no launch of NG's: said so */
    s.launch = -1;
    EXPECT(ng_screen_output(line, sizeof line, &s) > 0 && strstr(line, "output_decision=no launch of NG's at this start"));
    unlink(file);
}

/* the game's frame step put back (the switch limit_back, loader/inject.c step_back): 1.0f / N as the game's own writers
 * store it, only over NG's bytes */
static void test_step_back(void)
{
    static const uint8_t lifted[4] = { 0x3e, 0xc3, 0xae, 0x39 };  /* NG's tiny step (games/gta6/game.c unlock) */
    static const uint8_t shipped[4] = { 0x89, 0x88, 0x08, 0x3d }; /* 1/30 as the game ships it */
    uint8_t put[4];
    /* N = 30: the shipped bytes exactly, written over NG's */
    EXPECT(ng_screen_step_back(put, lifted, lifted, 30) == 1 && !memcmp(put, shipped, 4));
    /* already the game's value: nothing to write */
    EXPECT(ng_screen_step_back(put, shipped, lifted, 30) == 0);
    /* another N: its own step, and 1/30 is then not the game's value (NG's bytes are not there either: refused) */
    const float sixty = 1.0f / 60.0f;
    EXPECT(ng_screen_step_back(put, lifted, lifted, 60) == 1 && !memcmp(put, &sixty, 4));
    EXPECT(ng_screen_step_back(put, shipped, lifted, 60) == -1);
    /* N not read, 0 (the game's writers skip it) or past any frame rate: nothing */
    EXPECT(ng_screen_step_back(put, lifted, lifted, -1) == -1 && ng_screen_step_back(put, lifted, lifted, 0) == -1 &&
           ng_screen_step_back(put, lifted, lifted, 241) == -1 && ng_screen_step_back(put, lifted, lifted, 240) == 1);
    /* bytes that are neither NG's nor the game's value: not NG's place to write */
    static const uint8_t other[4] = { 1, 2, 3, 4 };
    EXPECT(ng_screen_step_back(put, other, lifted, 30) == -1);
}

/* A Frame Rates change while the game runs (the switch mode_now; loader/screen.c ng_change_*), in the order loader/main.c
 * mode_change takes it, with the core's side as core/show.c change_step does it: its 120 Hz request into the launch
 * block, then the mode by common/ng_launch.h ng_mode_run_at (core/core.h mode_run). Every change between the 4 modes,
 * from a start made for each, on a 120 Hz screen and on a 60 Hz one; mode_now=0; the refusals */
static const char *const change_names[] = { "30 to 60", "40 to 120", "60 to 120", "Unlocked" };

/* the launch block of a start made for `mode` on a screen of 120 Hz (hz120 1) or 60 Hz: the question is put at every
 * start (core/regstub.c), the request only in a mode that asks for 120 Hz */
static struct ng_launch change_launch(int mode, int hz120)
{
    return ng_mode_asks_120hz(mode) ? answered(1, hz120, hz120 ? 0 : -1) : answered(0, hz120, -1);
}

/* the core's side (core/show.c change_step) of an applied change, into the launch block and its answer in the shared
 * block: the question (and on a screen that offers 120 Hz the request: granted) where asked, as common/ng_launch.h
 * ng_launch_ask_120hz puts them, 1 ms in the game's flip; run_limit_back by ng_mode_change_back with a 120 Hz mode; the
 * run it decides then (core/core.h mode_run) */
static struct ng_shared change_p;
static int change_core(struct ng_launch *l, const struct ng_change *c, const struct ng_screen_run *s, int offer,
                       int32_t *run_limit_back)
{
    memset(&change_p, 0, sizeof change_p);
    change_p.tsc_hz = 3000000000ull, change_p.change_why = NG_CHANGE_APPLIED;
    if (c->hz) {
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = offer, l->hz_rc = offer ? 0 : -1;
        change_p.change_did = NG_CHANGE_DID_ASKED | (offer ? NG_CHANGE_DID_REQUEST : 0u);
        change_p.change_hz_ticks = 3000000;
    }
    if (ng_mode_asks_120hz(c->asked))
        *run_limit_back = ng_mode_change_back(c->asked, l, s->force, s->back_on);
    return ng_mode_run_at(c->asked, l, ng_screen_measured(s), s->force, *run_limit_back <= 0);
}

/* the core's refusal (core/show.c change_step) in the shared block */
static const struct ng_shared *change_refused(int why, uint64_t bytes)
{
    memset(&change_p, 0, sizeof change_p);
    change_p.tsc_hz = 3000000000ull, change_p.change_why = why, change_p.change_bytes = bytes;
    return &change_p;
}

static void test_change(void)
{
    char line[1024], note[256];
    for (int hz120 = 0; hz120 < 2; hz120++)
        for (int from = 0; from < 4; from++)
            for (int to = 0; to < 4; to++) {
                if (to == from)
                    continue;
                struct ng_launch l = change_launch(from, hz120);
                struct ng_screen_run s = { .mode = from, .known = hz120, .launch = from, .unlock = ng_mode_lifts(from),
                                           .l = &l, .force = 1 };
                seen_ms(&s, hz120 ? 8.34 : 16.68, hz120 ? 8.34 : 16.68, hz120 ? 8.34 : 16.68);
                const int ran = ng_screen_mode(&s);
                struct ng_change c = NG_CHANGE_INIT;
                /* mode_now=0: every change waits for the next game start, as before */
                EXPECT(ng_change_next(&c, to, from, 0) == NG_CHANGE_NEXT_START);
                EXPECT(ng_change_status(line, sizeof line, &c, &s, to, 0) > 0 && strstr(line, "waits for the next game start (mode_now=0)"));
                /* mode_now=1: to or from Unlocked waits; the rest is asked of the core */
                const int next = ng_change_next(&c, to, from, 1);
                if (to == 3 || from == 3) {
                    EXPECT(next == NG_CHANGE_NEXT_UNLOCKED);
                    EXPECT(ng_change_status(line, sizeof line, &c, &s, to, 1) > 0 &&
                           strstr(line, "to or from Unlocked waits for the next game start"));
                    continue;
                }
                EXPECT(next == NG_CHANGE_NEXT_ASK);
                ng_change_ask(&c, &s, to);
                /* 120 Hz asked for where the mode needs it and this start has no grant: never on the way down */
                const int hz = ng_mode_asks_120hz(to) && !(ng_mode_asks_120hz(from) && hz120);
                EXPECT(c.asked == to && c.from == from && c.hz == hz && s.mode == from);
                EXPECT(ng_change_next(&c, to, from, 1) == NG_CHANGE_NEXT_WAIT);
                EXPECT(ng_change_status(line, sizeof line, &c, &s, to, 1) > 0 && strstr(line, "asked of the core, waiting"));
                int32_t core_back = s.limit_back;
                const int core = change_core(&l, &c, &s, hz120, &core_back);
                EXPECT(ng_change_answer(&c, &s, &change_p, 0) == 1 && c.asked == -1 && s.mode == to);
                /* the loader decides the run as the core did; a 120 Hz mode on the 60 Hz screen runs as 30 to 60, with
                 * the game's own frame limit (the screen offers none: the next start is made for 30 to 60) */
                const int run = ng_screen_mode(&s);
                const int want_run = !hz120 && ng_mode_asks_120hz(to) ? 0 : to;
                EXPECT(run == core && run == want_run && s.limit_back == core_back);
                EXPECT(s.limit_back == (ng_mode_asks_120hz(to) ? !hz120 : 0));
                /* the frame limit: lifted where the mode runs and lifts it, the game's own for 30 to 60 and where the
                 * 120 Hz mode runs as 30 to 60 here */
                const int act = ng_change_limit(&s, run);
                EXPECT(act == (to != 0 && run == to));
                c.last_act = act, c.last_act_rc = 1;
                EXPECT(ng_change_next(&c, to, to, 1) == NG_CHANGE_NEXT_NONE);
                EXPECT(ng_change_note(note, sizeof note, &c, &s) == 1);
                char want_note[200];
                if (run != to)
                    snprintf(want_note, sizeof want_note, "%s FPS needs a 120 Hz screen, and this one offers none: the game "
                             "runs at 30 to 60 FPS.", change_names[to]);
                else
                    snprintf(want_note, sizeof want_note, "Frame Rates: %s FPS now.", change_names[to]);
                EXPECT(!strcmp(note, want_note));
                /* the status says what the core did, not what was asked: on the 60 Hz screen the question alone */
                char want_status[400];
                snprintf(want_status, sizeof want_status, "; last applied while the game runs (1 so far): %s to %s, the added "
                         "frames and the flip rate from the stage's next start, %s, %s; the upscaler and graphics autos stay "
                         "as made at the game start until the next start\n", change_names[from], change_names[to],
                         !hz      ? "no 120 Hz request"
                         : hz120  ? "120 Hz requested (answer 0, 1.0 ms in the game's flip), the display was 120 Hz already, "
                                    "not measured again"
                                  : "120 Hz asked: the screen offers none (0), no request (1.0 ms in the game's flip)",
                         act ? "the game's frame limit lifted" : "the game's frame limit back");
                EXPECT(ng_change_status(line, sizeof line, &c, &s, to, 1) > 0 && strstr(line, want_status));
                if (fails) {
                    printf("  change %d -> %d at %s: ran %d run %d core %d hz %d act %d back %d/%d\n  %s  %s", from, to,
                           hz120 ? "120 Hz" : "60 Hz", ran, run, core, c.hz, act, s.limit_back, core_back, note, line);
                    return;
                }
            }

    /* a start made for 30 to 60 on a screen known to offer no 120 Hz (40 to 120 set: the last start said no), with the
     * frame limit not lifted: 60 to 120 asks for 120 Hz again (the screen may be another now), and runs as 30 to 60
     * with the game's own frame limit, as the next start, made for 30 to 60, would */
    {
        struct ng_launch l = answered(2, 0, -1);
        struct ng_screen_run s = { .mode = 1, .known = 0, .launch = 0, .unlock = 0, .l = &l, .force = 1 };
        seen_ms(&s, 16.68, 16.68, 16.68);
        struct ng_change c = NG_CHANGE_INIT;
        EXPECT(ng_screen_mode(&s) == 0 && ng_change_next(&c, 2, 1, 1) == NG_CHANGE_NEXT_ASK);
        ng_change_ask(&c, &s, 2);
        EXPECT(c.hz == 1);
        int32_t core_back = 0;
        const int core = change_core(&l, &c, &s, 0, &core_back);
        EXPECT(ng_change_answer(&c, &s, &change_p, 1) == 1 && s.by_preset == 1);
        EXPECT(core == 0 && ng_screen_mode(&s) == 0 && core_back == 1 && s.limit_back == 1 && ng_change_limit(&s, 0) == 0);
        EXPECT(ng_change_note(note, sizeof note, &c, &s) == 1 &&
               !strcmp(note, "60 to 120 FPS needs a 120 Hz screen, and this one offers none: the game runs at 30 to 60 FPS."));
        /* force_120hz=2 (a trial): the next start takes no "no" from the last (ng_screen_launch_known), is made for 40 to
         * 120 and runs it (NG_RUN_FORCED, frame limit lifted); so does the change while the game runs */
        l = answered(0, 0, -1);
        s = (struct ng_screen_run){ .mode = 0, .known = 0, .launch = 0, .l = &l, .force = 2 };
        seen_ms(&s, 16.68, 16.68, 16.68);
        c = (struct ng_change)NG_CHANGE_INIT;
        ng_change_ask(&c, &s, 1);
        core_back = 0;
        const int forced = change_core(&l, &c, &s, 0, &core_back);
        EXPECT(ng_change_answer(&c, &s, &change_p, 0) == 1 && forced == 1 && ng_screen_mode(&s) == 1 && core_back == 0 &&
               ng_change_limit(&s, 1) == 1 && ng_mode_launch(1, ng_screen_launch_known(0, 2)) == 1);
    }
    /* the switch limit_back=1, a start made for 40 to 120 whose request the system refused (the screen offers 120 Hz):
     * the launch put the frame limit back (NG_RUN_LIMIT_BACK). 60 to 120 asks again and, refused again, keeps it back
     * (the core and the loader decide LIMIT_BACK, s.limit_back stays 1); 30 to 60 keeps the value; with limit_back=0
     * the same refusal leaves the limit lifted, as that launch does */
    for (int back_on = 0; back_on < 2; back_on++) {
        struct ng_launch l = answered(1, 1, (int32_t)0x80000001);
        struct ng_screen_run s = { .mode = 1, .known = 1, .launch = 1, .unlock = 1, .limit_back = back_on, .l = &l,
                                   .force = 1, .back_on = back_on };
        seen_ms(&s, 16.68, 16.68, 16.68);
        struct ng_change c = NG_CHANGE_INIT;
        ng_change_ask(&c, &s, 2);
        EXPECT(c.hz == 1 && s.limit_back == back_on); /* nothing changes before the answer */
        l.hz_want = 1, l.hz_asked = 2, l.hz_supported = 1, l.hz_rc = (int32_t)0x80000001; /* refused again */
        const int32_t core_back = ng_mode_change_back(2, &l, s.force, s.back_on);
        memset(&change_p, 0, sizeof change_p);
        change_p.change_why = NG_CHANGE_APPLIED, change_p.change_did = NG_CHANGE_DID_ASKED | NG_CHANGE_DID_REQUEST;
        EXPECT(ng_change_answer(&c, &s, &change_p, 0) == 1 && s.limit_back == back_on && core_back == back_on);
        int why = -1;
        const int run = ng_mode_run_why(2, &l, ng_screen_measured(&s), s.force, s.limit_back <= 0, &why);
        EXPECT(run == 0 && ng_screen_mode(&s) == 0 && why == (back_on ? NG_RUN_LIMIT_BACK : NG_RUN_NO) &&
               ng_change_limit(&s, 0) == !back_on);
        ng_change_ask(&c, &s, 0);
        EXPECT(c.hz == 0);
        memset(&change_p, 0, sizeof change_p);
        EXPECT(ng_change_answer(&c, &s, &change_p, 0) == 1 && s.mode == 0 && s.limit_back == back_on &&
               ng_change_limit(&s, ng_screen_mode(&s)) == 0);
        if (fails) {
            printf("  change limit_back=%d: run %d why %d back %d core %d\n", back_on, run, why, s.limit_back, core_back);
            return;
        }
    }
    /* refused by the core: FSR3 holds the memory for one added frame and the game has none for two. Nothing changes;
     * not asked again until the setting changes, then again */
    {
        struct ng_launch l = change_launch(0, 1);
        struct ng_screen_run s = { .mode = 0, .known = 1, .launch = 0, .l = &l, .force = 1 };
        seen_ms(&s, 8.34, 8.34, 8.34);
        struct ng_change c = NG_CHANGE_INIT;
        EXPECT(ng_change_next(&c, 1, 0, 1) == NG_CHANGE_NEXT_ASK);
        ng_change_ask(&c, &s, 1);
        EXPECT(ng_change_answer(&c, &s, change_refused(NG_CHANGE_MEMORY, 50ull << 20), 0) == 0 && s.mode == 0 &&
               s.limit_back == 0 && c.asked == -1 && c.applied == 0);
        EXPECT(ng_change_note(note, sizeof note, &c, &s) == 1 &&
               !strcmp(note, "40 to 120 FPS: not enough memory free for FSR3's second added frame now, so the game stays "
                             "at 30 to 60 FPS until Frame Rates is changed again or the next game start."));
        ng_change_refusal_clear(&c, 1);
        EXPECT(ng_change_next(&c, 1, 0, 1) == NG_CHANGE_NEXT_REFUSED);
        EXPECT(ng_change_status(line, sizeof line, &c, &s, 1, 1) > 0 &&
               !strcmp(line, "mode_change=40 to 120 refused: FSR3 needs 50 MiB for two added frames, not free; 30 to 60 "
                             "runs until Frame Rates is changed again or the next game start\n"));
        ng_change_refusal_clear(&c, 2);
        EXPECT(ng_change_next(&c, 2, 0, 1) == NG_CHANGE_NEXT_ASK);
        ng_change_refusal_clear(&c, 1);
        EXPECT(ng_change_next(&c, 1, 0, 1) == NG_CHANGE_NEXT_ASK);
        /* refused as not live (the core's Unlocked, a guard): said as waiting for the next start */
        ng_change_ask(&c, &s, 2);
        EXPECT(ng_change_answer(&c, &s, change_refused(NG_CHANGE_NOT_LIVE, 0), 0) == 0 && s.mode == 0 &&
               ng_change_note(note, sizeof note, &c, &s) == 1 && !strcmp(note, "60 to 120 FPS takes effect at the next game start."));
        EXPECT(ng_change_next(&c, 2, 0, 1) == NG_CHANGE_NEXT_REFUSED);
        /* a request whose display was measured again, and the frame limit lifted already, as status.txt words them */
        ng_change_refusal_clear(&c, 1);
        ng_change_ask(&c, &s, 1);
        memset(&change_p, 0, sizeof change_p);
        change_p.tsc_hz = 3000000000ull, change_p.change_hz_ticks = 1500000000ull;
        change_p.change_did = NG_CHANGE_DID_ASKED | NG_CHANGE_DID_REQUEST | NG_CHANGE_DID_MEASURED;
        l.hz_want = 1, l.hz_rc = 0;
        EXPECT(ng_change_answer(&c, &s, &change_p, 0) == 1);
        c.last_act = ng_change_limit(&s, ng_screen_mode(&s)), c.last_act_rc = 0;
        EXPECT(ng_change_status(line, sizeof line, &c, &s, 1, 1) > 0 &&
               strstr(line, "30 to 60 to 40 to 120, the added frames and the flip rate from the stage's next start, 120 Hz "
                            "requested (answer 0, 500.0 ms in the game's flip), the display measured again 2 s later, the "
                            "game's frame limit lifted already;"));
        /* nothing set: no change */
        EXPECT(ng_change_next(&c, 1, 1, 1) == NG_CHANGE_NEXT_NONE &&
               ng_change_status(line, sizeof line, &c, &s, 1, 1) > 0 &&
               strstr(line, "mode_change=no change waits: 40 to 120 set, 40 to 120 runs (mode_now=1); last applied") == line);
    }
    if (fails)
        printf("  change: %s  %s\n", note, line);
}

/* The game's frame limit lifted while the game runs (loader/inject.c ng_inject_limit_live, ng_inject_limit_hold): NG's
 * step goes in over the stock value or the game's own 1 / N, never over a value NG does not know */
static void test_step_lift(void)
{
    static const uint8_t lifted[4] = { 0x3e, 0xc3, 0xae, 0x39 };  /* NG's tiny step (games/gta6/game.c unlock) */
    static const uint8_t shipped[4] = { 0x89, 0x88, 0x08, 0x3d }; /* 1/30 as the game ships it */
    static const uint8_t other[4] = { 1, 2, 3, 4 };
    const float sixty = 1.0f / 60.0f;
    uint8_t sixty_bytes[4];
    memcpy(sixty_bytes, &sixty, 4);
    EXPECT(ng_screen_step_lift(shipped, lifted, shipped, 30) == 1 && ng_screen_step_lift(shipped, lifted, shipped, -1) == 1);
    EXPECT(ng_screen_step_lift(sixty_bytes, lifted, shipped, 60) == 1 && ng_screen_step_lift(sixty_bytes, lifted, shipped, 30) == -1);
    EXPECT(ng_screen_step_lift(lifted, lifted, shipped, 30) == 0);
    EXPECT(ng_screen_step_lift(other, lifted, shipped, 30) == -1 && ng_screen_step_lift(other, lifted, shipped, -1) == -1);
}

/* --- the rows whose change waits for the next game start (loader/restart.c) --- */
static int live_answer = -2;  /* what the live game patches say for the field of view (restart.h ng_restart_look) */
static int mode_pending;      /* the 120 Hz question about a Frame Rates change not answered yet */
static int r_live(const struct ng_cfg *cfg, const char *name)
{
    (void)cfg;
    return !strcmp(name, "fov") ? live_answer : -2;
}
static int r_pending(const struct ng_cfg *cfg, const char *name)
{
    (void)cfg;
    return !strcmp(name, "mode") && mode_pending;
}

static void test_restart(void)
{
    struct ng_restart r;
    struct ng_cfg start, now;
    char note[300], st[1024];
    unsigned n = 0;
    const struct ng_restart_row *rows = ng_restart_rows(&n);
    int mode_start = -1, weather_start = -1, sharpen_start = -1, fov_start = -1;
    for (unsigned i = 0; i < n; i++) {
        if (!strcmp(rows[i].name, "mode")) {
            mode_start = rows[i].start;
            EXPECT(!strcmp(rows[i].label, "Frame Rates"));
        }
        if (!strcmp(rows[i].name, "weather"))
            weather_start = rows[i].start;
        if (!strcmp(rows[i].name, "sharpen"))
            sharpen_start = rows[i].start;
        if (!strcmp(rows[i].name, "fov"))
            fov_start = rows[i].start;
        EXPECT(!strstr(rows[i].label, " *")); /* the titles without the menu's mark */
    }
    EXPECT(n > 40 && n <= NG_RESTART_ROWS && mode_start == 1 && weather_start == 1 && sharpen_start == 0 && fov_start == 0);

    /* before a start: nothing waits */
    memset(&r, 0, sizeof r);
    ng_cfg_defaults(&now);
    EXPECT(ng_restart_look(&r, &now, r_live, r_pending, 0) == 0 && !ng_restart_waits(&r, "weather"));
    EXPECT(ng_restart_status(&r, st, sizeof st) > 0 && !strcmp(st, "restart_wait=not known: no game start yet\n"));

    ng_cfg_defaults(&start);
    ng_restart_begin(&r, &start);
    now = start;
    EXPECT(ng_restart_look(&r, &now, r_live, r_pending, 0) == 0 && ng_restart_settled(&r, 0));
    EXPECT(ng_restart_note(&r, 10000, note, sizeof note) == 0);
    ng_restart_status(&r, st, sizeof st);
    EXPECT(!strcmp(st, "restart_wait=none: every row takes effect in this start; 0 notifications\n"));

    /* a row that takes effect at once never waits */
    now.sharpen = start.sharpen + 10;
    EXPECT(ng_restart_look(&r, &now, r_live, r_pending, 100) == 0 && !ng_restart_waits(&r, "sharpen"));
    EXPECT(!ng_restart_settled(&r, 500) && ng_restart_settled(&r, 1100));

    /* a burst: Weather stepped through its values, the last one not the start's: one notification once it is quiet */
    for (int k = 1; k <= 3; k++) {
        now.weather = k;
        ng_restart_look(&r, &now, r_live, r_pending, 2000 + 300 * k);
        EXPECT(ng_restart_waits(&r, "weather"));
        EXPECT(ng_restart_note(&r, 2000 + 300 * k + 100, note, sizeof note) == 0);
    }
    EXPECT(!ng_restart_settled(&r, 2900 + 999) && ng_restart_settled(&r, 2900 + 1000));
    EXPECT(ng_restart_note(&r, 2900 + 1400, note, sizeof note) == 0);
    EXPECT(ng_restart_note(&r, 2900 + 1500, note, sizeof note) == 1 &&
           !strcmp(note, "Weather: your change takes effect at the next game start."));
    EXPECT(ng_restart_note(&r, 9000, note, sizeof note) == 0); /* told once */
    now.weather = 1; /* another value that waits: no second notification */
    ng_restart_look(&r, &now, r_live, r_pending, 9000);
    EXPECT(ng_restart_note(&r, 11000, note, sizeof note) == 0);
    ng_restart_status(&r, st, sizeof st);
    EXPECT(strstr(st, "restart_wait=Weather (weather=1, this start 0); 1 notification\n") == st);

    /* back at the start's value: not waiting, named again when it waits again */
    now.weather = start.weather;
    EXPECT(ng_restart_look(&r, &now, r_live, r_pending, 12000) == 1 && !ng_restart_waits(&r, "weather"));
    EXPECT(ng_restart_note(&r, 20000, note, sizeof note) == 0);
    now.weather = 2, now.xml_patches = !start.xml_patches;
    ng_restart_look(&r, &now, r_live, r_pending, 21000);
    EXPECT(ng_restart_note(&r, 23000, note, sizeof note) == 1 &&
           !strcmp(note, "Weather, XML Patches: your changes take effect at the next game start."));

    /* Frame Rates: waits only once the 120 Hz question is answered, and not when the core applied it */
    now.mode = 1;
    mode_pending = 1;
    ng_restart_look(&r, &now, r_live, r_pending, 30000);
    EXPECT(!ng_restart_waits(&r, "mode") && ng_restart_note(&r, 40000, note, sizeof note) == 0);
    mode_pending = 0;
    ng_restart_look(&r, &now, r_live, r_pending, 40000);
    EXPECT(ng_restart_waits(&r, "mode"));
    ng_restart_started(&r, "mode", 1); /* mode_now=1: the core runs it */
    ng_restart_look(&r, &now, r_live, r_pending, 40100);
    EXPECT(!ng_restart_waits(&r, "mode") && ng_restart_note(&r, 50000, note, sizeof note) == 0);

    /* the field of view: its live game patches decide */
    now.fov = 120;
    live_answer = 0; /* in the game, or a live write due */
    ng_restart_look(&r, &now, r_live, r_pending, 60000);
    EXPECT(!ng_restart_waits(&r, "fov"));
    live_answer = 1; /* refused: waits */
    ng_restart_look(&r, &now, r_live, r_pending, 60000);
    EXPECT(ng_restart_waits(&r, "fov") && ng_restart_note(&r, 62000, note, sizeof note) == 1 &&
           !strcmp(note, "Field of View: your change takes effect at the next game start."));
    ng_restart_status(&r, st, sizeof st);
    EXPECT(strstr(st, "Field of View (fov=120, this start 0; its live write was refused: patch_live=)"));
    live_answer = -1; /* no live writes at this start: as a row that takes effect at the next start */
    ng_restart_look(&r, &now, r_live, r_pending, 63000);
    EXPECT(ng_restart_waits(&r, "fov"));
    now.fov = start.fov;
    ng_restart_look(&r, &now, r_live, r_pending, 63000);
    EXPECT(!ng_restart_waits(&r, "fov"));
    live_answer = -2;

    /* many rows at once: the count, status.txt names them */
    struct ng_restart m;
    ng_restart_begin(&m, &start);
    struct ng_cfg all = start;
    unsigned waiting = 0;
    for (unsigned i = 0; i < n; i++) {
        if (!rows[i].start)
            continue;
        const struct ng_switch_row *sw = NULL;
        for (unsigned k = 0; k < ng_switch_count; k++)
            if (!strcmp(ng_switch_table[k].name, rows[i].name))
                sw = &ng_switch_table[k];
        if (!sw || sw->min == sw->max)
            continue;
        int32_t v;
        memcpy(&v, (const char *)&start + sw->offset, 4);
        v = v == sw->max ? sw->min : sw->max;
        memcpy((char *)&all + sw->offset, &v, 4);
        waiting++;
    }
    ng_restart_look(&m, &all, NULL, NULL, 0);
    EXPECT(waiting > 10 && ng_restart_note(&m, 2000, note, 120) == 1);
    snprintf(st, sizeof st, "%u settings changed: they take effect at the next game start.", waiting);
    EXPECT(!strcmp(note, st));
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: extras_test <empty folder>\n");
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[1]);
    test_hitches();
    test_presets();
    test_migrate();
    test_report();
    test_report_head();
    test_timeline();
    test_timeline_restart();
    test_screen();
    test_screen_kept();
    test_hz_ask();
    test_hz_cases();
    test_off_step();
    test_off_holds();
    test_off_lock();
    test_added();
    test_change();
    test_console();
    test_step_back();
    test_step_lift();
    test_restart();
    printf("%s extras_test (%s)\n", fails ? "FAILED" : "ok",
#ifdef NG_DEBUG_BUILD
           "debug"
#else
           "release"
#endif
    );
    return fails != 0;
}
