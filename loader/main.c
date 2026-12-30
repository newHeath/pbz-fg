/* loader/main.c - the NG loader: the one file a user sends to the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * It stays resident (one loader at a time, loader/life.c) and takes each start of the game: at the start NG's memory,
 * scan-out buffers, the game patches and FGNG's tab go in (loader/inject.c ng_inject_launch), then the core once the
 * game draws (ng_inject_probe), and the loader keeps the settings, the status and the extras going until the game
 * ends. A game that already runs when the loader comes gets nothing written into it (only NG's own launch block from
 * an earlier loader is taken over): the loader says so and waits for the next start. Starts it leaves alone, the skip
 * after a start that went wrong and the system's notifications: loader/life.c.
 *
 * The settings: settings.txt, and FGNG's rows in the game's own Settings menu (pause menu > Settings > FGNG), kept in step
 * with it (loader/gametab.c). There is no overlay menu.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "../common/ng_abi.h"
#include "../common/ng_debug.h"
#include "../common/ng_switch.h"
#include "blackbox.h"
#include "budget.h"
#include "extras.h"
#include "gametab.h"
#include "hitch.h"
#include "inject.h"
#include "life.h"
#include "live.h"
#include "patch.h"
#include "preset.h"
#include "restart.h"
#include "screen.h"
#include "sensors.h"
#include "uiscan.h"
#include "text.h"
#include "web.h"
#include "../core/text.h" /* the sunset picture's head, for the settings page */

uint64_t sceKernelGetTscFrequency(void);

#define NG_DIR      "/data/ps5-fg-ng"
#define NG_SETTINGS NG_DIR "/settings.txt"
#define NG_STATUS   NG_DIR "/status.txt"
#define NG_CORE_IMG NG_DIR "/core.img"
#define NG_STOP     NG_DIR "/stop"
#define NG_SCREEN   NG_DIR "/state/screen.txt" /* what the screen offered at the last start (loader/screen.c) */
#define NG_SCREEN_MEASURE_WAIT_MS 120000 /* the longest a notification waits for the display measure once the waits after
                                          * the launch are over (screen_wait_end) */
#define NG_MVFG_DIR "/data/ps5-fg" /* ps5-mvfg's folder: its lock files are read (loader/life.c), nothing else */
#define NG_VERSION  "0.4.3"
#define NG_LAUNCH_WAIT_S 600u

#ifdef NG_DEBUG_BUILD
#define NG_FLAVOUR "debug"
#define NG_DEBUG_LOG NG_DIR "/debug.txt"

void ng_debug_write(int level, const char *file, int line, const char *fmt, ...)
{
    char text[512];
    int n = snprintf(text, sizeof text, "%d %s:%d ", level, file, line);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(text + n, sizeof text - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof text - 2)
        n = (int)sizeof text - 2;
    text[n++] = '\n';
    int fd = open(NG_DEBUG_LOG, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        (void)!write(fd, text, (size_t)n);
        close(fd);
    }
}

void ng_debug_fail(const char *file, int line, const char *what)
{
    ng_debug_write(0, file, line, "%s", what);
    _exit(70);
}
#else
#define NG_FLAVOUR "release"
#endif

/* Write a whole file through a temporary name, so a reader never sees half of it. */
static int write_file(const char *path, const char *text, size_t len)
{
    char tmp[128];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    ssize_t done = write(fd, text, len);
    close(fd);
    if (done != (ssize_t)len || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* Read the settings file into cfg, the preset applied (loader/preset.c). Returns the number of lines that were not
 * understood, or -1 if there is no file (cfg then holds the defaults). */
static int load_settings(struct ng_cfg *cfg)
{
    const int skipped = ng_settings_load(NG_SETTINGS, cfg, ng_extras_model());
    /* an older line patch_<id>=1 shows in its setting's row while the file has no line for that setting */
    ng_patch_alias_file(cfg, NG_SETTINGS);
    return skipped;
}

static int stop_asked;    /* the stop file was seen: the loader ends, it does not wait for the next game */
static int replaced;      /* a newer loader took over (loader/life.c): this one ends and writes nothing more */
/* the game before: how its process left the system's list (wait_left), kept for the next starts' status; while it is
 * still listed, loader/life.c ng_life_closing_* follows it */
static char last_left[160] = "none: no game ended since this loader was sent";
static char closefix_said[300]; /* status.txt closefix_left= ("" = a start NG launched) */
static int left_go;            /* ng_life_start's answer at this start (NG_LIFE_*) */
static const char *end_state = "stopped"; /* the start's last status (run_once's end), written again by wait_closed */
static int end_code;
static long long now_ms(void);

/* the system's side of loader/life.c */
typedef struct notify_request { /* ps5-mvfg's (ps5-payload-sdk samples/hello_world) */
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void send_note(const char *text)
{
    static notify_request_t req;
    memset(&req, 0, sizeof req);
    snprintf(req.message, sizeof req.message, "%s", text);
    (void)sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

static long long now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec;
}

/* the loader's waits: the settings page's clients are served meanwhile (web_idle below; a plain sleep without a page) */
static void web_idle(unsigned ms);
static void nap(unsigned ms)
{
    web_idle(ms);
}

static int end_proc(pid_t pid)
{
    return kill(pid, SIGKILL);
}

static const struct ng_life_os life_os = { now_s, nap, ng_inject_proc_start, ng_inject_named, end_proc, ng_inject_game, send_note,
                                           ng_inject_rights };

/* --- the settings page (loader/web.c) --- */
extern const unsigned char ng_core_img[];
extern const unsigned ng_core_img_len;
static const char *web_game = "starting"; /* the state the page shows: status.txt's state= */
static double game_fps, shown_fps;        /* over the last second or so, while the core stays */

static long long web_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int web_live(char *out, size_t cap)
{
    return snprintf(out, cap, "\"game\":\"%s\",\"fps\":[%.1f,%.1f],", web_game, game_fps, shown_fps);
}

static void web_random(void *out, size_t n)
{
    arc4random_buf(out, n);
}

static struct ng_web_host web_host = { NG_DIR, NG_VERSION, NG_FLAVOUR, NULL, 0, load_settings, web_live, web_now, web_random };

/* the page follows the settings web and web_port: started, stopped, moved to another port */
static void web_follow(const struct ng_cfg *cfg)
{
    if (!NG_SW(cfg, web)) {
        ng_web_stop();
        return;
    }
    if (!web_host.picture) { /* NG's mark, as the core carries it for the start screen: the page's logo */
        web_host.picture = ng_web_picture(ng_core_img, ng_core_img_len, TEXT_PICTURE_MAGIC, TEXT_PICTURE_W | TEXT_PICTURE_H << 16,
                                          TEXT_PICTURE_BYTES);
        web_host.picture_len = web_host.picture ? TEXT_PICTURE_BYTES : 0;
    }
    ng_web_start(&web_host, NG_SW(cfg, web_port));
}

/* One of the loader's waits, `ms` long: the page's clients are served meanwhile. A setting the page set is followed
 * at once where it is the page's own (web, web_port); every other one is read where the loader reads its settings
 * anyway (the game's start, the tick while the core stays) */
static void web_idle(unsigned ms)
{
    ng_web_wait(ms);
    if (ng_web_changed()) {
        struct ng_cfg cfg;
        load_settings(&cfg);
        web_follow(&cfg);
    }
}

static int qr_was; /* web_qr at the last tick in this game; -1 = none yet (run_once sets it so) */

/* Each tick while the core stays: the page's address for the screen (loader/inject.c sends it, and the Settings menu's
 * word with it). web_qr stays as set: the card shows in the game's menus, never over the game (core/text.c in_menu).
 * Nothing puts it back to 0, no address to show either: a 0 written then would cost a console without a network (or
 * one whose address comes late) its On, the default, at its first start. A note when it is turned on in this game and
 * there is no address to show; not for one that was on from the start: no note at each start of a console without a
 * network */
static void web_tick(const struct ng_cfg *cfg)
{
    web_follow(cfg);
    ng_web_qr(&ng_webqr_block);
    const int on = NG_SW(cfg, web_qr) != 0;
    if (on && qr_was == 0 && !ng_webqr_block.magic)
        ng_note(NG_NOTE_ALWAYS, NG_SW(cfg, web) ? "no QR code: the settings page has no address yet (is the console on a network?)."
                                                : "no QR code: the row Web Settings Page is Off.");
    qr_was = on;
}

static struct ng_screen_run screen; /* this start's frame rates: the mode set, the screen, the mode it runs */
static int screen_launch_known;     /* the screen as the launch takes it (ng_screen_launch_known: force_120hz) */
static struct ng_added_log added_log = NG_ADDED_LOG_INIT; /* status.txt added_why='s head in blackbox.txt */

/* the players' XML files and the patches' settings read for the start (loader/patch.c), with the mode the start is
 * made for: before the wait for the game, and again in it when they changed (waiting); the launch applies them */
static void prepare_patches(const struct ng_cfg *cfg)
{
    struct ng_cfg made = *cfg;
    made.mode = ng_mode_launch(screen.mode, screen_launch_known);
    ng_patch_prepare(&made, NG_PATCH_XML_DIR, NG_PATCH_PSP_FILE, NG_PATCH_LOG, NG_SETTINGS);
}

static struct ng_once forget_once; /* graphics_forget's line set back to 0: stuck while settings.txt cannot be written */

/* Forget Graphics Changes turned On (its row, or the settings page): the setting goes back to 0 in settings.txt, so the
 * row shows Off again, and the FGNG Graphics lines go; a blackbox.txt line and a notification say how many
 * (loader/gametab.c ng_gametab_forget_step, tests/host/gametab_test.c). Before the wait for a game, in the wait when
 * settings.txt changed, and at each tick while the core stays. When settings.txt cannot be written, the same file asks
 * for nothing more (ng_settings_once) */
static void forget_step(struct ng_cfg *cfg)
{
    char bb[160], note[160];
    if (ng_gametab_forget_step(cfg, NG_SETTINGS, &forget_once, bb, sizeof bb, note, sizeof note)) {
        ng_bb("%s", bb);
        ng_note(NG_NOTE_ALWAYS, "%s", note);
    }
}

/* While the loader waits for the game to be started (called about once a second): the status, written at the wait's
 * start and again when what it says changed, at most every few seconds (loader/life.c ng_life_wait_status_due), the
 * players' patches read again when they changed, and 1 when the stop file or a newer loader ends the wait */
static int waiting(void)
{
    /* written anew when the game before is seen still closing, and again when it has left (loader/life.c) */
    const int closing_changed = ng_life_closing_check(now_ms(), 0);
    ng_extras_tick(NULL, NULL, NULL); /* a report asked for (loader/extras.c): its report= line below */
    static char w[2560];
    int n = snprintf(w, sizeof w, "version=" NG_VERSION "\nbuild=" NG_FLAVOUR "\nstate=waiting-for-game\n"
                                  "why=start the game now: NG takes its memory while the game starts\n"
                                  "last_game_left=%s\n", last_left);
    if (ng_life_closing()[0] && n > 0 && (size_t)n < sizeof w)
        n += snprintf(w + n, sizeof w - (size_t)n, "last_game_closing=%s\n", ng_life_closing());
    if (n > 0 && (size_t)n < sizeof w)
        n += ng_life_status(w + n, sizeof w - (size_t)n);
    if (n > 0 && (size_t)n < sizeof w - 320)
        n += ng_web_status(w + n, sizeof w - (size_t)n);
    if (n > 0 && (size_t)n < sizeof w - 400 && ng_extras_report_said()[0])
        n += snprintf(w + n, sizeof w - (size_t)n, "%s", ng_extras_report_said());
    if (n > 0 && (size_t)n < sizeof w && ng_life_wait_status_due(w, (size_t)n, now_ms(), closing_changed) &&
        write_file(NG_STATUS, w, (size_t)n) == 0)
        ng_life_wait_status_written(now_ms());
    web_game = "waiting-for-game";
    if (ng_patch_inputs_changed()) { /* an XML file or settings.txt changed while the loader waits: read them again */
        struct ng_cfg now;
        load_settings(&now);
        forget_step(&now);
        prepare_patches(&now);
        ng_bb_nosync("patches: an XML file or settings.txt changed while the loader waited: read again");
    }
    if (ng_life_replaced()) {
        ng_bb("a newer loader took the lock while this one waited for a game: about to end");
        replaced = 1;
        return 1;
    }
    if (unlink(NG_STOP) != 0)
        return 0;
    ng_bb("stop file seen while the loader waited for a game: about to end");
    stop_asked = 1;
    return 1;
}


/* one image as the game describes it to the GPU, for the status file */
static int image_line(char *out, size_t cap, const char *name, const struct ng_apply *a, int which)
{
    const volatile uint32_t *w = a->words[which];
    const uint64_t address = (uint64_t)w[0] << 8 | (uint64_t)(w[1] & 0xff) << 40;
    return snprintf(out, cap, "upscaler_%s=%u x %u format %u layout %u at %#llx object %#llx words %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    name, a->words_at[which] ? ((w[1] >> 30) | (w[2] & 0x3fff) << 2) + 1 : 0,
                    a->words_at[which] ? (w[2] >> 14 & 0x3fff) + 1 : 0, w[1] >> 20 & 0x1ff, w[3] >> 20 & 0x1f,
                    (unsigned long long)address, (unsigned long long)a->object[which], w[0], w[1], w[2], w[3], w[4], w[5],
                    w[6], w[7]);
}

/* what the status file is made from */
static struct ng_boot boot;
static int skipped, launch_code;
static struct ng_launch_result lr;
static struct ng_inject_result r;
static double bits_value(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* status.txt's lines of the upscaler's watch (core/scene.c, struct ng_shared watch_*, jump_*, snap_extra*); the length
 * written (< cap) */
static int watch_lines(char *out, size_t cap, const volatile struct ng_shared *p)
{
    uint32_t lines;
    uint64_t missed, over;
    ng_hitch_events(&lines, &missed, &over);
    int n = snprintf(out, cap,
                     "upscaler_watch=flips with the game's cut byte %u, field of view jumps %u (1/32 or more in one frame of the "
                     "game; %u of them on the TAA object, where the game's own test runs), trial cuts %u (scope_cut=%d); "
                     "upscaler lines in hitches.txt %u, not read in time %llu, not written (their share of the file full) %llu\n",
                     p->watch_byte_cuts, p->watch_fov_jumps, p->watch_fov_jumps_own, p->watch_trial_cuts, p->cfg.scope_cut,
                     lines, (unsigned long long)missed, (unsigned long long)over);
    if (n <= 0 || (size_t)n >= cap)
        return 0;
    const uint32_t w = p->jump_word;
    int m = !p->jump_now && !p->jump_ms
                ? snprintf(out + n, cap - (size_t)n, "upscaler_last_jump=none\n")
                : snprintf(out + n, cap - (size_t)n,
                           "upscaler_last_jump=%.3f s: field of view %.6g -> %.6g, calls %u%s, cut byte %u, %s%s\n",
                           p->jump_ms / 1000.0, bits_value(p->jump_was), bits_value(p->jump_now), w & NG_HITCH_EV_CALLS,
                           (w & NG_HITCH_EV_CALLS) == 3 ? " or more" : "", w >> NG_HITCH_EV_CUTS_SHIFT & 3u,
                           !(w & NG_HITCH_EV_CUT) ? "no camera cut" : w & NG_HITCH_EV_TRIAL ? "a camera cut by the trial"
                                                                                           : "a camera cut",
                           w & NG_HITCH_EV_OWN_TEST ? " (the TAA object: the game's own test ran)" : "");
    if (m <= 0 || (size_t)(n + m) >= cap)
        return n;
    n += m;
    m = snprintf(out + n, cap - (size_t)n,
                 "snapshots_per_frame=a second one in a frame of the game %u, refused %u (snap_once=%d)\n", p->snap_extra,
                 p->snap_extra_refused, p->cfg.snap_once);
    return m > 0 && (size_t)(n + m) < cap ? n + m : n;
}

static char text[32768]; /* status.txt: with 64 XML entries listed one a line (loader/patch.c) */
static struct ng_sensors sensors = { -1, -1, -1, -1, -1, -1 };
static int screen_measure_done, screen_note_due, screen_keep_due; /* the display measure seen; a notification and the
                                                                   * screen's "no" wait for it (screen_wait_end) */
static long long screen_wait_from; /* when frame generation could come (the waits over); 0 = not yet */
static struct ng_change change = NG_CHANGE_INIT; /* a Frame Rates change while the game runs (mode_change) */
static int change_want = -1, change_now; /* the setting and mode_now at the last tick; -1 = no tick at this start */
static struct ng_hz_ask hz_ask = NG_HZ_ASK_INIT; /* the 120 Hz question while the game runs (hz_question) */
static struct ng_restart restart; /* the rows whose change waits for the next start (restart_step) */

/* The waits after the launch (loader/life.c): with intro=1 the core goes in early, for the logo (it looks from the
 * game's first frames for the black after its loading screens), and frame generation waits for their end (loader/inject.c ng_inject_probe `held`) */
static struct ng_life_hold hold_wait;
/* 1 = Frame Generation is Off and NG's frame step stays in the game (tick, loader/screen.c ng_screen_off_holds) */
static int off_kept;
/* the core's flip rate for Frame Generation Off as the last tick read it (struct ng_shared off_why, off_rate) */
static uint32_t off_why_seen;
static int32_t off_rate_seen = -1;

static int write_status(const char *state, int code)
{
    web_game = state; /* the settings page shows it */
    const struct ng_shared *p = &r.shared;
    const struct ng_launch *l = &lr.launch;
    /* the game's frame limit: as the last write while the game runs left it (a Frame Rates change, mode_change), else as
     * the launch did */
    char limit[384];
    if (change.limit_rc > 0 && change.limit_act == 1)
        snprintf(limit, sizeof limit, "lifted while the game runs (Frame Rates changed)");
    else if (change.limit_rc > 0)
        snprintf(limit, sizeof limit, "put back while the game runs (Frame Rates changed)");
    else if (change.limit_rc < 0)
        snprintf(limit, sizeof limit, "it could NOT be %s while the game runs (Frame Rates changed): left as it was",
                 change.limit_act == 1 ? "lifted" : "put back");
    else
        snprintf(limit, sizeof limit, "%s",
                 lr.limit_back > 0   ? "lifted at the launch, put back: the output is not 120 Hz"
                 : lr.limit_back < 0 ? "lifted at the launch; the output is not 120 Hz, and it could NOT be put back"
                 : lr.unlock > 0     ? "lifted"
                 : lr.unlock < 0     ? "its places are not as expected: left as it is"
                                     : "the game's own");
    if (lr.step_relifts && strlen(limit) + 80 < sizeof limit) /* ng_inject_limit_hold */
        snprintf(limit + strlen(limit), sizeof limit - strlen(limit), "; written again %u times after the game put its "
                 "own back", lr.step_relifts);
    if (lr.off_back && strlen(limit) + 80 < sizeof limit) /* ng_inject_limit_off */
        snprintf(limit + strlen(limit), sizeof limit - strlen(limit), "; %s", lr.off_back > 0
                 ? "the game's own while Frame Generation is Off" : "Frame Generation is Off, and it could NOT be put back");
    else if (off_kept && strlen(limit) + 160 < sizeof limit) { /* tick: ng_screen_off_holds */
        char kept[160];
        if (ng_screen_off_kept(kept, sizeof kept, p->off_rate, p->off_fps))
            snprintf(limit + strlen(limit), sizeof limit - strlen(limit), "; %s", kept);
    }
    int n = snprintf(text, sizeof text,
                     "version=" NG_VERSION "\n"
                     "build=" NG_FLAVOUR "\n"
                     "firmware=%x.%02x\n"
                     "settings_lines_skipped=%d\n"
                     "game=%s\n"
                     "state=%s\n"
                     "code=%d\n"
                     "why=%s\n"
                     "hook_left_in_game=%d\n"
                     "probe_runs=%u\n"
                     "probe_pass=%u\n"
                     "probe_last=%u\n"
                     "probe_max_diff=%u\n"
                     "probe_wrong_pixels=%u\n"
                     "probe_first_bad=%u,%u got %08x want %08x\n"
                     "probe_wait_flips=%u\n"
                     "core_state=%u fail=%u detail=%lld\n"
                     "flips_seen=%llu\n"
                     "nop_delta=%d\n"
                     "region_phys=%#llx\ngpu_phys=%#llx\nstopped_clean=%d\nmemory_released=%u\nrelease_rc=%d\nalloc_tries=%u\ngpu_alloc_step=%u\ngpu_bytes=%#llx\ndirect_free=%#llx\ndirect_free_rc=%lld\n"
                     "core_at=%#llx gpu_at=%#llx stub_at=%#llx\n",
                     boot.firmware >> 8, boot.firmware & 0xff, skipped < 0 ? 0 : skipped,
                     r.game ? r.game->name : "none", state, code, r.why, r.hooked, p->probe_runs, p->probe_pass,
                     p->probe, p->probe_max_diff, p->probe_wrong_pixels, p->probe_first_bad & 0xffff,
                     p->probe_first_bad >> 16, p->probe_got, p->probe_want, p->probe_wait_flips, p->state, p->fail,
                     (long long)p->detail, (unsigned long long)p->flips, p->nop_delta, (unsigned long long)p->region_phys, (unsigned long long)p->gpu_phys,
                     r.stopped_clean, p->released, p->release_rc, p->alloc_tries, p->gpu_alloc_step, (unsigned long long)p->gpu_bytes,
                     (unsigned long long)p->direct_free, (long long)p->direct_free_rc, (unsigned long long)p->region,
                     (unsigned long long)p->gpu_base, (unsigned long long)r.stub_at);
    const uint64_t tsc_hz = sceKernelGetTscFrequency();
    const double to_ms = tsc_hz ? 1000.0 / (double)tsc_hz : 0.0;
    if (n > 0 && (size_t)n < sizeof text)
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "copy=%u detail=%d wrong=%u first_bad=%u test_flips=%u\n"
                      "tile_test=%u wrong=%u first_bad=%u,%u stray=%u\n"
                      "show_flips=%u skipped=%u done=%u lag_max=%u ring_full=%u peek=%08x %08x %08x %08x\n"
                      "extra_flips=%u pace_waits=%u queue_before=%u queue_max=%u pace_full=%u pair_drops=%u first_twice=%u (not put in %u, paid for %u)\n"
                      "frame_ms_before=%.3f display_ms=%.3f frame_ms_doubled=%.3f tsc_hz=%llu\n"
                      "flips_shown_in_stage=%llu\n"
                      "game_fps=%.1f shown_fps=%.1f\n"
                      "counter=R %u G %u T %u drawn=%u\n"
                      "added_frames=from motion %u, mix only %u, game frame as it is %u; %u for each frame of the game\n"
                      "added_frames_text=flips whose added frames were made from a frame with NG's text in it %u (must "
                      "stay 0; NG's mark on the pause menu, drawn without a copy, is not counted), flips whose added "
                      "frames were the game's newer frame as it is for want of a frame without the text %u\n"
                      "sharpened_frames=%u\nmotion_memory=%llu\nupscaler_calls_per_flip=none %u, one %u, more %u\nsnapshots=%u refused %u\n"
                      "upscaler=%s object=%#llx table=%#llx apply=%#llx\n"
                      "flip_rate_rc=%#x restore=%d restore_rc=%#x restore_is=%s\n"
                      "flip_status_rc=%#x\n"
                      "flip_status=%#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx\n"
                      "launch_code=%d\n"
                      "launch_why=%s\n"
                      "launch_hooked=%d already=%d after_ms=%u at=%#llx\n"
                      "budget_places=%d\n"
                      "launch_calls=%u\n"
                      "launch_blocks=%u of %u, %llu bytes each, refusal %#x\n"
                      "frame_limit=%s\n"
                      "frame_step_count=%d (the N of the game's own frame step 1.0 / N, read only; -1 = not read)\n"
                      "output_120hz=want %u (1 = requested, 2 = not: no 120 Hz at the starts before) asked %u (2 = answered), offered %#x, answer %#x\n"
                      "launch_block_at=%#llx %#llx %#llx %#llx\n"
                      "launch_block_phys=%#llx %#llx %#llx %#llx\n"
                      "display_registered=%u calls=%u rc=%#x fallback=%u first_index=%u game_buffers=%u\n"
                      "display_call=handle %llu set %llu start %llu\n"
                      "game_buffer=%#llx %#llx %#llx %#llx\n"
                      "display_attribute=%#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx\n",
                      p->copy, p->copy_detail, p->copy_wrong, p->copy_first_bad, p->copy_test_flips, p->tile_tested, p->tile_wrong,
                      p->tile_first_bad & 0xffff, p->tile_first_bad >> 16, p->tile_stray, p->show_flips,
                      p->show_skipped, p->show_done, p->show_lag_max, p->ring_full, p->show_peek[0], p->show_peek[1], p->show_peek[2],
                      p->show_peek[3], p->extra_flips, p->pace_waits, p->queue_base, p->queue_max, p->pace_full, p->pair_drops, p->first_twice, p->first_twice_fails, p->first_twice_paid,
                      (double)p->base_ticks * to_ms, (double)p->vblank_ticks * to_ms, (double)p->double_ticks * to_ms,
                      (unsigned long long)tsc_hz, (unsigned long long)(p->shown_end - p->shown_start),
                      game_fps, shown_fps, p->fps[0], p->fps[1], p->fps[2], p->fps[3], p->warp_frames, p->mix_frames, p->real_frames, p->added_per_frame, p->text_carried, p->text_as_is, p->post_frames, (unsigned long long)p->motion_bytes, p->apply_steps[0], p->apply_steps[1], p->apply_steps[2], p->snaps, p->snap_refused,
                      r.upscaler_which >= 0 && r.game ? r.game->upscaler[r.upscaler_which].name : "unknown",
                      (unsigned long long)r.upscaler_object, (unsigned long long)r.upscaler_table,
                      (unsigned long long)r.upscaler_apply,
                      (unsigned)p->rate_rc, p->rate_restore, (unsigned)p->rate_restore_rc,
                      p->rate_restore_own ? "the game's own, as it set it" : "guessed from the game's frame time", (unsigned)p->flip_status_rc, (unsigned long long)p->flip_status[0],
                      (unsigned long long)p->flip_status[1], (unsigned long long)p->flip_status[2],
                      (unsigned long long)p->flip_status[3], (unsigned long long)p->flip_status[4],
                      (unsigned long long)p->flip_status[5], (unsigned long long)p->flip_status[6],
                      (unsigned long long)p->flip_status[7],
                      launch_code, lr.why, lr.hooked, lr.already, lr.waited_ms, (unsigned long long)lr.stub_at, lr.budget_places, l->calls,
                      l->blocks, l->blocks_want, (unsigned long long)l->block_bytes, (unsigned)l->take_rc,
                      limit,
                      (int)lr.step_count,
                      l->hz_want, l->hz_asked, (unsigned)l->hz_supported, (unsigned)l->hz_rc,
                      (unsigned long long)l->block_at[0], (unsigned long long)l->block_at[1],
                      (unsigned long long)l->block_at[2], (unsigned long long)l->block_at[3],
                      (unsigned long long)l->block_phys[0], (unsigned long long)l->block_phys[1],
                      (unsigned long long)l->block_phys[2], (unsigned long long)l->block_phys[3], l->expanded,
                      l->expand_calls, (unsigned)l->expand_rc, l->fallback, l->first_index, l->game_count,
                      (unsigned long long)l->handle, (unsigned long long)l->set_index,
                      (unsigned long long)l->start_index, (unsigned long long)l->game_buffer[0],
                      (unsigned long long)l->game_buffer[1], (unsigned long long)l->game_buffer[2],
                      (unsigned long long)l->game_buffer[3], (unsigned long long)l->attribute[0],
                      (unsigned long long)l->attribute[1], (unsigned long long)l->attribute[2],
                      (unsigned long long)l->attribute[3], (unsigned long long)l->attribute[4],
                      (unsigned long long)l->attribute[5], (unsigned long long)l->attribute[6],
                      (unsigned long long)l->attribute[7]);
    if (n > 0 && (size_t)n < sizeof text - 1024) {
        static const char *const names[NG_APPLY_IMAGES] = { "colour", "depth", "motion" };
        n += snprintf(text + n, sizeof text - (size_t)n, "upscaler_hooked=%d%s calls=%llu cut=%u fov_bits=%#x\n", r.apply_hooked,
                      r.place_lost ? " (its place in the game's code padding was written by another tool while frame "
                                     "generation waited)"
                                   : "",
                      (unsigned long long)r.apply.calls, r.apply.cut, r.apply.fov);
        for (int i = 0; i < NG_APPLY_IMAGES; i++)
            n += image_line(text + n, sizeof text - (size_t)n, names[i], &r.apply, i);
        if (r.apply.pbz_diag) {
            static const char *const why_s[9] = { "none", "ok", "rdg_vq", "rhi_vq", "no_tsharp", "bad_base", "bad_dims", "bad_fmt", "no_vq" };
            const unsigned dw = r.apply.pbz_diag & 0xffu, mw = (r.apply.pbz_diag >> 8) & 0xffu;
            const unsigned fmt = r.apply.pbz_diag >> 16;
            const unsigned dim = r.apply.pbz_diag_dim;
            n += snprintf(text + n, sizeof text - (size_t)n,
                          "pbz_extract=depth:%s motion:%s last_fmt=%u last_size=%ux%u\n",
                          dw < 9u ? why_s[dw] : "?", mw < 9u ? why_s[mw] : "?",
                          fmt, dim >> 16, dim & 0xffffu);
            if (r.apply.pbz_direct)
                n += snprintf(text + n, sizeof text - (size_t)n,
                              "pbz_pins=active %u/32 peak %u last_ref_held %u overflow %u last_ref_events %u cas_retries %u\n",
                              r.apply.pbz_pins_active, r.apply.pbz_pins_peak, r.apply.pbz_pins_last_ref,
                              r.apply.pbz_pins_overflow, r.apply.pbz_pins_last_held, r.apply.pbz_pins_cas_retry);
        }
        /* scene changes (core/scene.c): frames of the game counted, and what their added frames became */
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "scenes=%d cuts_seen=%u by_field_of_view=%u stale_frames_seen=%u replaced_by_nearer=%u replaced_by_mix=%u\n"
                      "scene_cut_calls=%u fov_read=%u fov_was=%#x fov_limit=%#x\n",
                      p->cfg.scenes, p->scene_cuts, p->scene_cuts_fov, p->scene_stale, p->scene_real, p->scene_mix,
                      r.apply.cuts, r.apply.fov_read, r.apply.fov_was, r.apply.fov_limit);
    }
    if (n > 0 && (size_t)n < sizeof text - 1024) /* the upscaler's watch (core/scene.c): the same for every generator */
        n += watch_lines(text + n, sizeof text - (size_t)n, p);
#ifdef NG_DEBUG_BUILD
    if (n > 0 && (size_t)n < sizeof text - 512) { /* MOTION's GPU time by pass group (core/motion.c stamps_read) */
        /* the GPU's clock against the processor's over the frames read; each group in microseconds a game frame */
        const double rate = p->mo_gpu_span_cpu && tsc_hz ? (double)p->mo_gpu_span * (double)tsc_hz / (double)p->mo_gpu_span_cpu : 0.0;
        const double us = rate > 0.0 && p->mo_gpu_frames ? 1e6 / rate / (double)p->mo_gpu_frames : 0.0;
        double all = 0.0;
        for (int i = 0; i < NG_MO_GPU_GROUPS; i++)
            all += (double)p->mo_gpu[i];
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "motion_gpu=game frames %u (left out %u), GPU clock %.3f MHz; us a game frame: UI layer masks %.0f, "
                      "field (clear, scatter, pyramid) %.0f, holes %.0f, HUD check and UI motion %.0f, resolve %.0f, Guard %.0f, "
                      "all %.0f\n",
                      p->mo_gpu_frames, p->mo_gpu_bad, rate / 1e6, (double)p->mo_gpu[NG_MO_GPU_UI_LAYER] * us,
                      (double)p->mo_gpu[NG_MO_GPU_FIELD] * us, (double)p->mo_gpu[NG_MO_GPU_HOLES] * us,
                      (double)p->mo_gpu[NG_MO_GPU_HUD] * us, (double)p->mo_gpu[NG_MO_GPU_RESOLVE] * us,
                      (double)p->mo_gpu[NG_MO_GPU_GUARD] * us, all * us);
    }
#endif
    if (n > 0 && (size_t)n < sizeof text - 512) { /* Anti-Lag (core/antilag.c, core/show.c) on the controller read */
        static const char *const al_states[] = { "off", "on", "on, waiting for NG's frames (paused, Unlocked or starting)",
                                                 "on, but the controller read is not hooked (game_pad=)",
                                                 "on, but the system's sleep was not found" };
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "anti_lag=%s\n"
                      "anti_lag_waits=%u (GPU %u, next flip %u) cut_short_by_the_gpu=%u bubbles=%u avg_wait_us=%u\n"
                      "anti_lag_us=read_to_flip %u gpu_frame %u game_frame %u margin %u\n"
                      "game_pad=%s calls=%llu%s%s\n",
                      p->al_state < 5 ? al_states[p->al_state] : "?", p->al_sleeps, p->al_gpu_limited, p->al_fps_limited,
                      p->al_early_wakes, p->al_bubbles, p->al_sleep_us, p->al_ren_cpu_us, p->al_gpu_dt_us, p->al_ft_us,
                      p->al_margin_us, r.pad_hooked ? "hooked" : "not hooked", (unsigned long long)r.pad.calls,
                      r.pad_why[0] ? ": " : "", r.pad_why);
    }
    if (n > 0 && (size_t)n < sizeof text - 2304) { /* the flip rate and the time grid while frames are added (core/show.c): about 1400 bytes at most, and queue_spare='s line, up to 600 */
        static const char *const modes[] = { "none", "30 to 60", "40 to 120", "60 to 120" };
        /* what runs: a second of the display, by its frame (the grid's fit, else the measure at the start), over the
         * display frames each flip is held (the rate found, common/ng_inject.h ng_rate_live), and over the flips of each
         * frame of the game (its own and those added) */
        const uint64_t vb = p->grid_vblank ? p->grid_vblank : p->vblank_ticks;
        int other;
        const uint32_t rate = ng_rate_live(p, &other);
        char live[80] = "none yet (starting, Unlocked, or Frame Generation Off)";
        if (p->mode_live && p->added_per_frame && vb && tsc_hz) {
            const double shown = (double)tsc_hz / (double)vb / (double)(rate + 1);
            snprintf(live, sizeof live, "%.0f to %.0f%s", shown / (double)(p->added_per_frame + 1), shown,
                     other ? " (the flips' rate is not the one NG set: flip_rate_live=)" : "");
        }
        /* the grid's display frame and period: fitted to the flips, or on a screen with VRR the core's 119.88 Hz and the
         * game's own frame time (core/show.c grid_measure, grid_follow) */
        char grid_how[320];
        if (!ng_screen_grid(grid_how, sizeof grid_how, p->grid_vrr != 0, (double)p->grid_game * to_ms))
            grid_how[0] = 0;
        char again2[128];
        snprintf(again2, sizeof again2, "off, once after a measure found another rate, and while measures still find it "
                 "after %u more (rate_again=2, the default)", NG_RATE_RETRY);
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "mode_live=%s (what frame generation runs now: the game's frames and the frames shown a second, by "
                      "the display frame, the flip rate found (until it is measured, the one NG asked) and the frames "
                      "added to each frame of the game; the mode asked: %s; mode_run= is the start's)\n"
                      "flip_rate_live=asked %u, found %d (display frames a flip, less one: the fewest seen in 16 frames, "
                      "by the flip status; -1 = not measured since the stage, or NG's rate for Frame Generation Off, last started) in %u measures of 16 frames, "
                      "%u of them with another rate than asked; set again at each frame %s, %u calls, last answer %#x\n"
                      "pace_grid=%s period_ms=%.3f floor_fps=%u (0 = none: the game's frame limit is lifted) waits=%u "
                      "(%.1f ms in all) late_kept=%u new_grids=%u started_after_pile=%u pile_drained=%u (%u of them "
                      "with no camera cut or still frame to hide it) vblank_ms=%.4f %s"
                      "fits=%u not_used=%u not_clock=%u (flip status times not of the processor's clock: no fit from them)\n",
                      live, p->mode_live < 4 ? modes[p->mode_live] : "?", p->rate_asked, (int)p->rate_found,
                      p->rate_checked, p->rate_other,
                      p->cfg.rate_again == 1   ? "on (rate_again=1)"
                      : p->cfg.rate_again == 2 ? again2
                                               : "off (rate_again=0)",
                      p->rate_again_calls, (unsigned)p->rate_again_rc, p->cfg.pace_grid ? "on" : "off",
                      (double)p->grid_period * to_ms, p->grid_floor_fps, p->grid_waits,
                      (double)p->grid_wait_ticks * to_ms, p->grid_late, p->grid_anchors, p->grid_drains,
                      p->queue_drains, p->queue_drains_late, (double)p->grid_vblank * to_ms, grid_how, p->grid_fits, p->grid_fit_refused, p->grid_fit_breaks);
        if (n > 0 && (size_t)n < sizeof text - 512)
            n += snprintf(text + n, sizeof text - (size_t)n,
                          "shared_mode_run=%d force=%d limit_back=%d change_mode=%d change_seq=%u change_done=%u mode_live=%u\n",
                          p->run_mode, p->run_force, p->run_limit_back, p->change_mode,
                          (unsigned)p->change_seq, (unsigned)p->change_done, (unsigned)p->mode_live);
        /* 30 to 60: the first flip's wait, and the drain of a flip's time of it with pace_grid 2 (core/show.c
         * spare_drain) */
        char first_wait[48] = "not known";
        if (p->spare_wait_us != 0xffffffffu)
            snprintf(first_wait, sizeof first_wait, "%.1f", (double)p->spare_wait_us / 1000.0);
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "queue_spare=%s drained=%u (%u of them with no camera cut or still frame to hide it; the pile came "
                      "back after %u) first_flip_wait_ms=%s (30 to 60 on a fixed rate: what the first flip of the last "
                      "frame shown waited for the screen once the GPU had handed it over, at the core's last look, told with "
                      "the drain off too; 0.0 before the first look; not known outside 30 to 60 and on a screen with "
                      "VRR)\n",
                      p->cfg.pace_grid == 2 ? "on (pace_grid=2)"
                      : p->cfg.pace_grid    ? "off: measured only (pace_grid=1; 2 drains a flip's time to spare)"
                                            : "off (pace_grid=0)",
                      (unsigned)p->spare_drains, (unsigned)p->spare_drains_late, (unsigned)p->spare_back, first_wait);
    }
    if (n > 0 && (size_t)n < sizeof text - 1536) { /* even flips on a screen with VRR (core/pace.c, common/ng_pace.h) */
        static const char *const screen[] = { "not seen as one with VRR", "with VRR by the display measure",
                                              "with VRR by the times of its flips", "taken as one with VRR (vrr_pace=2)" };
        static const char *const thread[] = { "not started (no screen with VRR yet, or vrr_pace=0)", "running",
                                              "none: a system function was not found", "none: the system refused it",
                                              "idle: the system refused its flips, the flips go at once as before",
                                              ("idle: the system showed its flips after a newer frame's, the flips "
                                               "go at once as before") };
        const struct ng_pace *const b = &r.pace;
        const struct ng_pace_report *const k = &r.pace_report; /* all 0 until the core has looked at the block */
        if (b->magic == NG_PACE_MAGIC)
            n += snprintf(text + n, sizeof text - (size_t)n,
                          "vrr_pace=%d screen=%s thread=%s (functions: flip %d, thread %d, join %d; the core's report %s; "
                          "create said %#x; beats %u) frames=%u flips: even %u, at once %u, not made (the next frame came "
                          "first, the stage changed, or the frame never ended on the GPU) %u, refused %u (last %#x) "
                          "gap_ms=%.3f of frame_ms=%.3f late_max_ms=%.3f behind=%u (frames that found the flips made for "
                          "the frame before still waiting when their own first flip was up: %u in a row end the pacing) "
                          "looked=%u pairs of flips, %u of them off the display's frames, %u sets in a row of the 4 that "
                          "make a screen with VRR, %u flips not looked at: a frame's first, or with over 8 waiting (the "
                          "look for a screen with VRR by its flips, where the display measure saw none)\n",
                          (int)p->cfg.vrr_pace, k->vrr < 4 ? screen[k->vrr] : "?", k->state < 6 ? thread[k->state] : "?",
                          b->fn_submit_flip != 0, b->fn_thread_create != 0, b->fn_thread_join != 0,
                          !b->report ? "not there yet"
                          : !ng_pace_report_at(b, p->region, p->region_bytes) ? "not in the core's memory"
                          : r.pace_report_read ? "read" : "not read at the last poll (an older read's numbers)",
                          (unsigned)k->create_rc,
                          k->beats, k->frames, k->even, k->burst, k->dropped, k->refused, (unsigned)k->last_rc,
                          k->gap_us / 1000.0, k->frame_us / 1000.0, k->late_max_us / 1000.0, k->behind,
                          (unsigned)NG_PACE_BEHIND, k->looked, k->looked_off, k->looked_sets, k->looked_first);
        else
            n += snprintf(text + n, sizeof text - (size_t)n, "vrr_pace=%d (no pacer's block in this game: flips at once)\n",
                          (int)p->cfg.vrr_pace);
    }
    if (n > 0 && (size_t)n < sizeof text - 384) { /* Frame Generation Off and the flip rate (core/show.c off_flip) */
        char off_how[256];
        if (ng_screen_off_lock(off_how, sizeof off_how, p->off_why, p->off_rate, p->off_fps,
                               (double)p->vblank_ticks * to_ms, p->off_rc))
            n += snprintf(text + n, sizeof text - (size_t)n, "off_lock=%s (the setting off_lock=%d)\n", off_how,
                          (int)p->cfg.off_lock);
    }
    if (n > 0 && (size_t)n < sizeof text - 256) /* core/fsr3.c; its memory is motion_memory */
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "fsr3=state %u why %d asked %llu generated %u as_is %u passes %u\n", p->fsr3_state, p->fsr3_why,
                      (unsigned long long)p->fsr3_bytes, p->fsr3_generated, p->fsr3_as_is, p->fsr3_passes);
    if (n > 0 && (size_t)n < sizeof text)
        n += ng_patch_status(text + n, sizeof text - (size_t)n); /* one line per game patch */
    if (n > 0 && (size_t)n < sizeof text) /* the rows whose change waits for the next start */
        n += ng_restart_status(&restart, text + n, sizeof text - (size_t)n);
    if (n > 0 && (size_t)n < sizeof text)
        n += ng_gametab_status(text + n, sizeof text - (size_t)n); /* FGNG's rows in the game's Settings menu */
    if (n > 0 && (size_t)n < sizeof text - 256)
        n += ng_inject_access_status(text + n, sizeof text - (size_t)n); /* loader/fence.h, loader/access.h */
    if (n > 0 && (size_t)n < sizeof text - 640) /* the game's own count of its GPU memory (loader/budget.c) */
        n += ng_budget_status(text + n, sizeof text - (size_t)n);
    if (n > 0 && (size_t)n < sizeof text - 512) { /* HDR (core/hdr.c) */
        static const char *const hdr_why[] = { "nothing registered", "registered 8-bit", "registered 10-bit, buffer test not sure yet",
                                               "registered 10-bit, buffer test agreed", "forced by hdr=1", "forced by hdr=2",
                                               "registered as a format NG cannot read", "10-bit frames but the 10-bit shaders do not fit: the game's frames as they are",
                                               "paused: registered 8-bit, the buffers look 10-bit",
                                               "paused: the game's buffers changed depth since NG's registration" };
        static const char *const hdr_test[] = { "8-bit", "10-bit", "cannot tell", "not run" };
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "hdr=%u (%s) format=%#llx test=%s votes=%u frames=%u pauses=%u held=%u (the game's frames shown "
                      "as they are while registered 10-bit and the buffer test not settled yet, or 10-bit with no 10-bit "
                      "shaders; %u holds ran out)\n",
                      p->hdr_on, p->hdr_why < sizeof hdr_why / sizeof hdr_why[0] ? hdr_why[p->hdr_why] : "?",
                      (unsigned long long)p->hdr_format, p->hdr_test < 4 ? hdr_test[p->hdr_test] : "?", p->hdr_votes,
                      p->hdr_frames, p->hdr_pauses, p->hdr_held, p->hdr_held_out);
    }
    if (n > 0 && (size_t)n < sizeof text - 1152) /* the game's UI layer (loader/uiscan.c): under 1152 bytes (tests/host/uiscan_test.c) */
        n += ng_ui_status(text + n, sizeof text - (size_t)n, &r.ui);
    if (n > 0 && (size_t)n < sizeof text - NG_TEXT_STATUS_MAX) /* the text layer (core/text.c) */
        n += ng_text_status(text + n, sizeof text - (size_t)n, &r.text);
    if (n > 0 && (size_t)n < sizeof text - 160)
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "sensors=cpu %d C, soc %d C, fan %d %%, cpu use %d %%, gpu clock %d MHz, power %d W (-1 = not known)\n",
                      sensors.cpu_c, sensors.soc_c, sensors.fan_pct, sensors.cpu_pct, sensors.gpu_mhz, sensors.power_w);
    if (n > 0 && (size_t)n < sizeof text - 1024) /* the screen and the mode this start runs (loader/screen.c) */
        n += ng_screen_status(text + n, sizeof text - (size_t)n, &screen);
    if (n > 0 && (size_t)n < sizeof text - 1024 && change_want >= 0) /* a Frame Rates change while the game runs */
        n += ng_change_status(text + n, sizeof text - (size_t)n, &change, &screen, change_want, change_now);
    if (n > 0 && (size_t)n < sizeof text - 1024 && hz_ask.last >= 0) /* the 120 Hz question while the game runs */
        n += ng_hz_ask_status(text + n, sizeof text - (size_t)n, &hz_ask);
    if (n > 0 && (size_t)n < sizeof text - 1024) /* which case the start was, and the output's own status (loader/screen.c) */
        n += ng_screen_output(text + n, sizeof text - (size_t)n, &screen);
    if (n > 0 && (size_t)n < sizeof text - 1536) /* what holds the start below the mode set (loader/screen.c) */
        n += ng_screen_added(text + n, sizeof text - (size_t)n, &screen, NULL);
    if (n > 0 && (size_t)n < sizeof text - 1024) /* preset, hitches, heat, report (loader/extras.c) */
        n += ng_extras_status(text + n, sizeof text - (size_t)n);
    if (n > 0 && (size_t)n < sizeof text - 1024) /* one loader, the start left alone or not, notifications (loader/life.c) */
        n += ng_life_status(text + n, sizeof text - (size_t)n);
    if (n > 0 && (size_t)n < sizeof text - 256) /* the core in early for the intro's logo, or not (loader/life.c) */
        n += ng_life_hold_status(text + n, sizeof text - (size_t)n, &hold_wait);
    if (n > 0 && (size_t)n < sizeof text - 1024) { /* the game before's close, and the close fix at a start left alone */
        n += snprintf(text + n, sizeof text - (size_t)n, "last_game_left=%s\n", last_left);
        if (ng_life_closing()[0])
            n += snprintf(text + n, sizeof text - (size_t)n, "last_game_closing=%s\n", ng_life_closing());
        if (closefix_said[0])
            n += snprintf(text + n, sizeof text - (size_t)n, "closefix_left=%s\n", closefix_said);
    }
    if (n > 0 && (size_t)n < sizeof text - 320) /* the settings page (loader/web.c): neither its address nor its code */
        n += ng_web_status(text + n, sizeof text - (size_t)n);
    if (n > 0 && (size_t)n < sizeof text - 320) /* the settings card: shown only in the game's menus */
        n += snprintf(text + n, sizeof text - (size_t)n,
                      "web_qr_panel=laid out on %u frames in this game (only in the game's menus: its Settings menu or "
                      "no world drawn; the Settings menu %s)\n",
                      ng_webqr_block.frames,
                      ng_webqr_block.menu == NG_WEBQR_MENU_OPEN     ? "open at the last look"
                      : ng_webqr_block.menu == NG_WEBQR_MENU_CLOSED ? "closed at the last look"
                      : !ng_web_menu_wanted(&boot.cfg) ? "not looked at: Phone Settings and the FPS counter are Off"
                                                       : "not known");
    if (n < 0 || (size_t)n >= sizeof text)
        return -1;
    return write_file(NG_STATUS, text, (size_t)n);
}

/* what tick() keeps from call to call; cleared for each game, the rates' counts (flips0, shown0) for each core */
static uint64_t flips0, shown0;
static struct timespec t0;
static unsigned calls, captures;

/* The game's "is a PS5 Pro" check as the probe's stops read it, after the launch stop decided this start: a tool that
 * told the game "base PS5" only then (the PS Patch System may write after NG's launch stop) is noted in status.txt,
 * console= (loader/screen.c ng_console_seen); the start keeps the side it was made for */
static void told_seen(const struct ng_inject_result *res)
{
    if (ng_extras_told_seen(res->told_now))
        ng_bb("the game was told base PS5 by another tool after NG's launch stop: this start keeps the side it was made for");
}

/* What the core found of the display and the output (struct ng_shared), for loader/screen.c */
static void screen_seen(const struct ng_shared *p, const struct ng_inject_result *res)
{
    struct ng_screen_seen *v = &screen.seen;
    v->tsc_hz = p->tsc_hz, v->measured = p->vblank_measured, v->wait[0] = p->vblank_wait[0], v->wait[1] = p->vblank_wait[1];
    v->wait_rc = p->vblank_wait_rc, v->forced = p->vblank_forced != 0, v->hdr = p->hdr_on != 0;
    v->measures = p->vblank_measures;
    v->flip_check = p->flip_check, v->flip_runs = p->flip_check_runs, v->flip_short = p->flip_check_short;
    v->flip_min = p->flip_check_min, v->flip_mode = p->flip_mode;
    v->mode_live = p->mode_live, v->added = p->added_per_frame;
    v->vblank = p->vblank_ticks, v->shown = p->show_flips, v->mix = p->mix_frames;
    v->upscaler_hooked = res ? res->apply_hooked : 0;
    v->fsr3_state = p->fsr3_state, v->motion_memory = p->motion_bytes;
    v->rate_found = p->rate_found, v->rate_asked = p->rate_asked, v->floor_fps = p->grid_floor_fps;
    ng_rate_live(p, &v->rate_other);
    /* the function is looked up only with output_read=1 at the probe (loader/inject.c); a TUNE switch: in both builds */
    v->output_read = p->fn_resolution_status ? 1 : p->cfg.output_read ? -1 : 0;
    v->out_reads = p->out_reads, v->out_changes = p->out_changes;
    for (int i = 0; i < 2; i++)
        v->out_rc[i] = p->out_rc[i], v->out_refresh[i] = p->out_refresh[i], v->out_w[i] = p->out_w[i],
        v->out_h[i] = p->out_h[i];
}

/* A Frame Rates change while the game runs (the switch mode_now=1; loader/screen.c ng_change_*), each tick, in one place
 * and this order: the decision; the ask (loader/inject.c ng_inject_change), which the core answers at a frame of the game
 * with the stage ended as at a pause (core/show.c change_step: its memory check, the 120 Hz request, the display
 * measured again, the mode and the frame limit it decides by); then here the launch block as the core left it, the
 * mode, the game's frame limit as a start made for the mode now would leave it (ng_change_limit; ng_inject_limit_live,
 * data only, as ps5-mvfg's live_step), the screen kept where 120 Hz was asked for, the mode for a later probe of this
 * start (ng_inject_run_set), and the notification. A change is asked only once the start's own answer is settled (the
 * waits for the display measure), and only once hz_question decided the setting (ng_hz_ask_holds): a change to a 120 Hz
 * mode the screen said none to is set back there and never asked of the core. The frame step follows the core's answer, one tick after the stage came back with the
 * new mode (nothing to undo on a refusal); a step lifted here is held at every tick (ng_inject_limit_hold) */
static void mode_change(const struct ng_shared *p, const struct ng_cfg *cfg)
{
    const int want = NG_SW(cfg, mode);
    change_want = want, change_now = NG_SW(cfg, mode_now);
    ng_change_refusal_clear(&change, want);
    const int next = ng_change_next(&change, want, screen.mode, change_now);
    if (next == NG_CHANGE_NEXT_ASK && !screen_note_due && !screen_keep_due && screen.launch >= 0 &&
        !ng_hz_ask_holds(&hz_ask, want)) {
        ng_change_ask(&change, &screen, want);
        ng_inject_change(want, (uint32_t)change.hz, screen.back_on);
        ng_bb("mode_change: %d -> %d asked of the core (120 Hz request %d, limit_back %d)", screen.mode, want, change.hz,
              screen.back_on);
        return;
    }
    if (next != NG_CHANGE_NEXT_WAIT || !ng_inject_change_answered(&lr.launch))
        return;
    const int from = screen.mode;
    char note[256];
    if (!ng_change_answer(&change, &screen, p, ng_preset_sets("mode"))) {
        ng_bb("mode_change: %d -> %d refused by the core (why %d, %llu bytes)", from, change.refused_mode, change.why,
              (unsigned long long)p->change_bytes);
    } else {
        const int run = ng_screen_mode(&screen), act = ng_change_limit(&screen, run);
        const int rc = ng_inject_limit_live(&lr, act);
        change.last_act = act, change.last_act_rc = rc;
        if (rc)
            change.limit_act = act, change.limit_rc = rc;
        if (ng_mode_asks_120hz(screen.mode) && act == 0 && rc < 0 && screen.limit_back > 0)
            screen.limit_back = -1; /* not back: it stays lifted (status.txt mode_run=, as at the launch) */
        screen.unlock = lr.unlock;
        /* the core's question at the change is a settled one, as hz_question's: "120 Hz" when the display measured
         * again gives the mode, else the answer */
        const int said = ng_screen_measured(&screen) == 1 ? 1 : ng_screen_answer(&lr.launch);
        const int kept = change.last_did & NG_CHANGE_DID_ASKED ? ng_screen_keep(NG_SCREEN, said, &screen.kept) : 0;
        ng_inject_run_set(screen.mode, screen.force, screen.limit_back, screen.flip_wide);
        ng_bb("mode_change: %d -> %d applied, runs %d; 120 Hz %d (did %#x in %.1f ms, offered %#x, answer %#x), kept %d; "
              "frame limit %d answer %d (unlock %d, back %d)", from, screen.mode, run, ng_screen_answer(&lr.launch),
              change.last_did, change.last_hz_ms, (unsigned)lr.launch.hz_supported, (unsigned)lr.launch.hz_rc, kept, act,
              rc, lr.unlock, lr.limit_back);
    }
    if (ng_change_note(note, sizeof note, &change, &screen) == 1)
        ng_note(NG_NOTE_INFO, "%s", note);
}

/* A notification and the screen's "no" that wait for the core's display measure (common/ng_launch.h ng_mode_run_waits)
 * go as the system's answer says when the measure will not come: the core will not measure (ng_display_measure_gone: a
 * test failed, the stage ended first, the system's video functions not found), the core is out of the game, a newer
 * loader took over, or 2 minutes after the waits after the launch are over */
static int screen_start_keep(void);
static void screen_wait_end(const char *why)
{
    if (!screen_note_due && !screen_keep_due)
        return;
    screen.no_measure = 1;
    const int kept = screen_keep_due ? screen_start_keep() : 0;
    char note[256];
    const int said = screen_note_due && ng_screen_note(note, sizeof note, &screen) == 1;
    if (said)
        ng_note(NG_NOTE_INFO, "%s", note);
    ng_bb("screen: no display measure (%s): kept %d, notification %d", why, kept, said);
    screen_note_due = 0, screen_keep_due = 0;
}

/* This start's own answer for the next start (loader/screen.c ng_screen_start_keep): a "yes" kept at once; a "none"
 * with a mode that needs 120 Hz is asked again once frame generation runs (hz_question), and that answer is kept */
static int screen_start_keep(void)
{
    const int k = ng_screen_start_keep(&screen);
    if (k == NG_START_KEEP_YES)
        return ng_screen_keep(NG_SCREEN, 1, &screen.kept);
    if (k == NG_START_KEEP_AGAIN)
        hz_ask.start_due = 1, screen.again = 1;
    return 0;
}

/* The system's 120 Hz question alone while the game runs (loader/screen.c ng_hz_ask_*), each tick before mode_change:
 * at a change of the setting mode to one that needs 120 Hz (the row Frame Rates, or Preset setting it), and once for a
 * start whose own question said none (screen_start_keep). The core answers at a frame of the game (core/show.c
 * hz_ask_step). Every answer that says something of the screen is kept for the next start; a "none" to a change sets the
 * setting back in settings.txt, which the row follows at the next tick (loader/gametab.c), with one notification. A
 * question that failed, was not put or got no answer changes nothing: blackbox.txt says so */
static void hz_question(const struct ng_shared *p, const struct ng_cfg *cfg)
{
    static const char *const kinds[] = { "-", "Frame Rates change", "start asked again" };
    const int want = NG_SW(cfg, mode);
    int32_t put = 0, offered = 0;
    uint64_t took = 0;
    if (hz_ask.kind != NG_HZ_ASK_NONE && ng_inject_hz_answered(&put, &offered, &took)) {
        const double ms = p->tsc_hz ? (double)took * 1000.0 / (double)p->tsc_hz : 0.0;
        int to = -1;
        hz_ask.measured = ng_screen_measured(&screen), hz_ask.force = screen.force; /* as the start decides */
        const int said = ng_hz_ask_answer(&hz_ask, want, put, offered, ms, &to);
        const int kept = said == NG_HZ_SAID_FAILED ? 0 : ng_screen_keep(NG_SCREEN, said == NG_HZ_SAID_YES, &screen.kept);
        if (hz_ask.was == NG_HZ_ASK_START)
            screen.again = said == NG_HZ_SAID_FAILED ? -1 : 2;
        if (said == NG_HZ_SAID_BACK) {
            hz_ask.back_rc = ng_settings_set(NG_SETTINGS, "mode", to);
            if (hz_ask.back_rc != 0)
                hz_ask.last = want; /* not set back: the setting stays as it is */
        }
        ng_bb("hz_question: %s, mode %d (from %d): %s %#x in %.1f ms, kept %d%s", kinds[hz_ask.was], want, hz_ask.from,
              put ? "answer" : "not put (the system's function not found)", (unsigned)offered, ms, kept,
              said == NG_HZ_SAID_FAILED                ? ": no answer about the screen, nothing changes"
              : said == NG_HZ_SAID_YES && offered == 0 ? ": taken as 120 Hz, the display measured it (force_120hz=1)"
              : said != NG_HZ_SAID_BACK                ? ""
              : hz_ask.back_rc == 0     ? ": mode set back in settings.txt"
                                        : ": mode could NOT be set back in settings.txt");
        char note[256];
        if (said == NG_HZ_SAID_BACK && ng_hz_ask_note(note, sizeof note, &hz_ask) == 1)
            ng_note(NG_NOTE_INFO, "%s", note);
        else if (said == NG_HZ_SAID_YES && hz_ask.was == NG_HZ_ASK_START && ng_screen_again_note(note, sizeof note, &screen) == 1)
            ng_note(NG_NOTE_INFO, "%s", note);
        return;
    }
    const int next = ng_hz_ask_next(&hz_ask, want, 1, now_ms());
    if (next == NG_HZ_NEXT_ASK) {
        ng_inject_hz_ask();
        ng_bb("hz_question: %s, mode %d: asked of the core", kinds[hz_ask.kind], want);
    } else if (next == NG_HZ_NEXT_LATE) {
        ng_inject_hz_drop();
        if (hz_ask.was == NG_HZ_ASK_START)
            screen.again = -1;
        ng_bb("hz_question: %s: no answer from the core in %d ms: nothing changes", kinds[hz_ask.was], NG_HZ_ASK_WAIT_MS);
    }
}

/* The rows of FGNG Settings whose change waits for the next game start (loader/restart.h), each tick after the Frame
 * Rates change: the live game patches and the rows' descriptions, written with the game held once the settings stayed
 * the same NG_RESTART_SETTLE_MS (one hold for a burst of changes: the patches first, then the descriptions as the rows
 * wait after them); a hold that could not be had refuses both until the next change asks again. Then one notification
 * for the rows that began to wait */
static int restart_live(const struct ng_cfg *cfg, const char *name)
{
    return ng_patch_live_row(name) ? ng_patch_live_waits(cfg, name) : -2;
}

static int restart_pending(const struct ng_cfg *cfg, const char *name)
{
    if (!strcmp(name, "mode")) /* a change to a 120 Hz mode the screen's answer may set back (hz_question) */
        return ng_hz_ask_holds(&hz_ask, NG_SW(cfg, mode));
    return ng_patch_live_row(name) && ng_patch_live_due(cfg);
}

static int restart_waits(const char *name)
{
    return ng_restart_waits(&restart, name);
}

struct held_writes {
    const struct ng_cfg *cfg;
    int live, texts;
    char said[300];
};

static void held_writes(void *arg)
{
    struct held_writes *h = arg;
    if (ng_patch_live_due(h->cfg))
        h->live = ng_patch_live(h->cfg, h->said, sizeof h->said);
    ng_restart_look(&restart, h->cfg, restart_live, restart_pending, now_ms());
    h->texts = ng_gametab_wait_texts(restart_waits);
}

static void restart_step(const struct ng_cfg *cfg)
{
    const long long ms = now_ms();
    ng_restart_started(&restart, "mode", screen.mode); /* the mode the core runs: a change it applied moves it */
    ng_restart_look(&restart, cfg, restart_live, restart_pending, ms);
    if (ng_restart_settled(&restart, ms) && (ng_patch_live_due(cfg) || ng_gametab_wait_due(restart_waits))) {
        struct held_writes h = { cfg, 0, 0, "" };
        char why[120] = "";
        if (ng_inject_held(lr.pid, lr.pid_start, held_writes, &h, why, sizeof why) == 0) {
            ng_patch_live_log(); /* the game runs again: patches.txt now */
            ng_bb("restart: held for live writes: %d game patches (%s), %d row descriptions", h.live,
                  h.said[0] ? h.said : "none due", h.texts);
        } else {
            ng_patch_live_refused(cfg, why);
            ng_restart_look(&restart, cfg, restart_live, restart_pending, ms);
            ng_gametab_wait_refused(restart_waits, why);
            ng_bb("restart: no live writes: %s", why);
        }
    }
    char note[300];
    if (ng_restart_note(&restart, ms, note, sizeof note) == 1)
        ng_note(NG_NOTE_INFO, "%s", note);
}

/* the game held for a write of the tick's (loader/gametab.h ng_gametab_holder), as for restart_step's live writes */
static int game_held(void (*fn)(void *arg), void *arg, char *why, size_t cap)
{
    return ng_inject_held(lr.pid, lr.pid_start, fn, arg, why, cap);
}

/* Twice a second while the core stays in the game: the settings file again, the status file, the rates. To end:
 * make the file NG_STOP (it is removed), or close the game. */
static int tick(struct ng_inject_result *res, struct ng_cfg *cfg)
{
    struct ng_cfg fresh;
    if (load_settings(&fresh) >= 0)
        *cfg = fresh;
    ng_gametab_model(ng_extras_model()); /* the rows' defaults: the preset on this console */
    ng_gametab_holder(game_held);
    ng_gametab_tick(cfg); /* FGNG's rows in the game's menu, both ways */
    for (char said[440]; ng_gametab_said(said, sizeof said) > 0;)
        ng_bb("%s", said); /* FGNG Graphics' kept rows: what NG applied, what the game did (loader/gametab.h) */
    forget_step(cfg);     /* after the rows: Forget Graphics Changes turned On in the menu acts in this tick */
    web_tick(cfg);        /* the settings page: the setting web, and its address for the screen (web_qr) */
    if (res->captures != captures) { /* the picture is taken: the setting goes back to 0, in the file too */
        captures = res->captures;
        cfg->capture = 0;
        /* that one line only: every other line stays as written, so the preset keeps the settings it decides */
        ng_settings_set(NG_SETTINGS, "capture", 0);
        NG_LOG(1, cfg, "capture %u taken", captures);
    }
    const struct ng_shared *p = &r.shared;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    const double dt = (double)(t.tv_sec - t0.tv_sec) + (double)(t.tv_nsec - t0.tv_nsec) * 1e-9;
    if (calls % 2 == 0) {
        ng_sensors_sample(&sensors); /* once a second */
        ng_text_sensors(&sensors);   /* for the stats on screen: loader/inject.c writes them into the game */
    }
    ng_extras_tick(res, &sensors, cfg); /* hitches, sensor history, report (loader/extras.c) */
    if (calls % 120 == 2) /* about once a minute, the first a second in: status.txt weather= (read only) */
        ng_patch_watch(now_ms(), 0, ng_inject_watch_rd);
    told_seen(res);
    /* screen.mode and by_preset stay as the launch read them: mode takes effect at the start, and a row changed since
     * must not change what status.txt says of this start, nor what the core runs (ng_inject_run_set: the core reads the
     * start's mode, not the settings sent to it at each tick). With mode_now=1 a change the core applied while the game
     * runs changes them, in mode_change alone */
    screen.display_ms = p->vblank_ticks && p->tsc_hz ? (double)p->vblank_ticks * 1000.0 / (double)p->tsc_hz : 0.0;
    screen_seen(p, res);
    hz_question(p, cfg); /* before mode_change: a change to a 120 Hz mode waits for the screen's answer */
    mode_change(p, cfg);
    restart_step(cfg);
    { /* each change of added_why='s head that holds into blackbox.txt, with its time: a start falling below its mode,
       * or back */
        char why[1536];
        int head;
        if (ng_screen_added(why, sizeof why, &screen, &head) > 0 && ng_screen_added_log(&added_log, head))
            ng_bb("%.*s", (int)strcspn(why, "\n"), why);
    }
    const int relift = ng_inject_limit_hold(&lr); /* a frame step lifted while the game runs stays lifted */
    if (relift > 0 && (lr.step_relifts <= 8 || lr.step_relifts % 100 == 0))
        ng_bb("mode_change: the game put its own frame step back: NG's written again (%u so far)", lr.step_relifts);
    /* Frame Generation Off: the core holds the game at the row's game rate by its flip rate where the output can lock
     * it (core/show.c off_flip, the setting off_lock), else it gives the game's own flip rate. The game's own frame
     * step goes back here where the game's own rate holds the game at or under the step's frame rate on this output
     * (loader/screen.c ng_screen_off_holds: a steady 60 Hz), by the game's own rate and not by NG's for Off: the game
     * sets its own again at each apply of its video settings. On the 120 Hz output of a 120 Hz mode, or a screen with
     * VRR, the game's own rate lets it run up to 60 FPS, and with its 1/30 s step back the game ran fast (beta6): NG's
     * step stays, the game's time follows the time its frames take */
    const int off = !NG_SW(cfg, enabled);
    const double tick_ms = p->tsc_hz ? 1000.0 / (double)p->tsc_hz : 0.0;
    const int holds = off && ng_screen_off_holds(screen.display_ms, (double)p->vblank_wait[0] * tick_ms,
                                                 (double)p->vblank_wait[1] * tick_ms, p->rate_restore,
                                                 ng_inject_step_count(&lr));
    const int kept = off && !holds && lr.unlock > 0 && lr.limit_back <= 0; /* NG's step stays for Off */
    if (kept != off_kept)
        ng_bb("frame generation %s: %s", off ? "off" : "on",
              kept ? "NG's frame step stays: the game's own flip rate lets it run above its step's frame rate on this "
                     "output (or that is not measured yet), and with its own step back game speed would follow the frame "
                     "rate"
                   : "the step follows the row again");
    off_kept = kept;
    if (p->off_why != off_why_seen || p->off_rate != off_rate_seen) { /* the core's flip rate for Off, as it changes */
        char how[256];
        off_why_seen = p->off_why, off_rate_seen = p->off_rate;
        if (ng_screen_off_lock(how, sizeof how, p->off_why, p->off_rate, p->off_fps, screen.display_ms, p->off_rc))
            ng_bb("frame generation off, the flip rate: %s", how);
    }
    const int off_rc = ng_inject_limit_off(&lr, off && holds);
    if (off_rc)
        ng_bb("frame generation %s: the game's frame step %s (N %d)", NG_SW(cfg, enabled) ? "on" : "off",
              off_rc == 1           ? "is its own again"
              : off_rc == 2         ? "lifted again"
              : NG_SW(cfg, enabled) ? "could NOT be lifted again"
                                    : "could NOT be put back",
              (int)lr.step_count);
    if ((screen_note_due || screen_keep_due) && screen.seen.measured && !screen_measure_done) {
        /* the core measured the display, at a start whose "no" waited for it (ng_mode_run_waits): the screen is kept
         * (120 Hz when the measure gives the mode, else the "no"), and the notification goes (loader/screen.c) */
        screen_measure_done = 1;
        const int kept = screen_keep_due ? screen_start_keep() : 0;
        ng_bb("screen: the display measures %llu ticks (waits %llu and %llu, rc %d), kept %d; mode %d runs %d",
              (unsigned long long)screen.seen.measured, (unsigned long long)screen.seen.wait[0],
              (unsigned long long)screen.seen.wait[1], (int)screen.seen.wait_rc, kept, screen.mode, ng_screen_mode(&screen));
        char note[256];
        if (screen_note_due && ng_screen_note(note, sizeof note, &screen) == 1)
            ng_note(NG_NOTE_INFO, "%s", note);
        screen_note_due = 0, screen_keep_due = 0;
    } else if ((screen_note_due || screen_keep_due) && !screen.seen.measured) {
        if (ng_display_measure_gone(p->copy, p->fn_wait_vblank && p->fn_set_flip_rate && p->fn_flip_status))
            screen_wait_end("the core will not measure");
        else if (screen_wait_from && now_ms() - screen_wait_from > NG_SCREEN_MEASURE_WAIT_MS)
            screen_wait_end("2 minutes after the waits after the launch");
    }
    struct ng_cfg shown = *cfg; /* the notification names the frame rates this start runs */
    shown.mode = ng_screen_mode(&screen);
    char also[300] = ""; /* made only when it goes: the players' XML patches */
    if (ng_life_note_due(p->show_flips, p->flips, &shown))
        ng_patch_xml_note(also, sizeof also);
    ng_life_shown(p->show_flips, p->flips, &shown, also); /* a good start: the skip marker goes (loader/life.c) */
    if (calls++ % 4 == 0) { /* every 2 s */
        if (flips0 && dt > 0.5) {
            game_fps = (double)(p->flips - flips0) / dt;
            shown_fps = (double)(p->flip_status[0] - p->first_twice - shown0) / dt; /* without first_twice's copies */
        }
        flips0 = p->flips, shown0 = p->flip_status[0] - p->first_twice, t0 = t;
        ng_inject_step_count(&lr); /* read only, until it is read once (frame_step_count=) */
        /* Unlocked (mode 3 at the start: screen.mode, the core's run_mode): the core stays with the game's own flips
         * (core/show.c unlocked_flip) */
        write_status(p->copy != NG_COPY_PAUSED ? "running" : screen.mode == 3 && NG_SW(cfg, enabled) ? "unlocked" : "paused",
                     NG_INJ_OK);
    }
    if (unlink(NG_STOP) == 0) {
        ng_bb("stop file seen after %u ticks: about to take the core out of the game", calls);
        NG_LOG(1, cfg, "stop file seen after %u ticks", calls);
        stop_asked = 1;
        return 1;
    }
    return 0;
}

/* In the launch stop (loader/inject.c), the game there and held, nothing written yet: `now` the console's model as this
 * process reads it there, `told` 1 when another tool told the game "base PS5" (its "is a PS5 Pro" check answers "no").
 * Before a game runs the model cannot be read (the very first start on a console took the base PS5's mode, seen
 * 2026-12-09): so the settings are read again here with the model this start is made for (the preset for that console),
 * and the patches' and the menu rows' settings follow. Returns the setting `mode` (inject.c makes the start for it) */
static int decided(int now, int told)
{
    struct ng_start_made m = { .cfg = &boot.cfg };
    struct ng_cfg made;
    ng_extras_launch_start(&m, &made, NG_SETTINGS, now, told, screen_launch_known); /* loader/screen.c ng_start_decide */
    if (m.skipped >= 0)
        skipped = m.skipped;
    screen.mode = m.mode, screen.by_preset = m.by_preset;
    ng_patch_decide(&made, m.model, m.told);
    ng_gametab_prepare(&boot.cfg, NG_SETTINGS);
    return screen.mode;
}

/* A game is starting (or runs with NG's launch block from an earlier loader: lr.already, which ng_inject_launch clears
 * at its start), nothing is written yet: 1 = NG goes in (loader/life.c ng_life_start: auto_launch at a start, ps5-mvfg,
 * the skip after a start that went wrong) */
static char left_why[260];
static int went_in; /* ng_life_start said go: the start's end decides the skip marker */

static int starting(void)
{
    struct ng_cfg now;
    load_settings(&now); /* auto_launch as it is at the start; the defaults without a file */
    web_follow(&now);
    ng_life_quiet(!NG_SW(&now, intro));
    ng_life_closing_check(now_ms(), 1); /* the game before still in the system's list while this one starts */
    left_go = ng_life_start(&now, lr.already, left_why, sizeof left_why);
    went_in = left_go == NG_LIFE_GO;
    return went_in;
}

/* ps5-mvfg's debugger wait (DBG_PORT, DBG_WAIT_S): with ps5debug's port taken the core goes in debugger_wait seconds
 * later, so a tool that writes into the game when it starts to draw has finished. 0 = the game went away or the stop
 * file was made meanwhile */
static int debugger_wait(const struct ng_cfg *cfg)
{
    if (!ng_life_port_taken(NG_DEBUGGER_PORT))
        return 1;
    const int s = NG_SW(cfg, debugger_wait);
    ng_life_debugger(s);
    if (!s)
        return 1;
    ng_note(NG_NOTE_INFO, "frame generation comes in %d seconds (a debugger payload is running). Keep playing.", s);
    const pid_t pid = ng_inject_game();
    for (int i = 0; i < s * 2; i++) {
        nap(500);
        if (ng_inject_gone(pid)) { /* asked before the menu rows' poll, which reads and writes the game */
            ng_bb("game pid %d gone during the debugger wait", (int)pid);
            return 0;
        }
        ng_gametab_poll();
        if (unlink(NG_STOP) == 0) {
            ng_bb("stop file seen during the debugger wait: about to end");
            stop_asked = 1;
            return 0;
        }
        if (i % 2 && ng_inject_game() != pid)
            return 0;
    }
    return 1;
}

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* asked twice a second while the core is in early: 0 = frame generation waits, 1 = it may come, -1 = end */
static int held_step(void)
{
    if (unlink(NG_STOP) == 0) {
        ng_bb("stop file seen while frame generation waited: about to end");
        stop_asked = 1;
        return -1;
    }
    const int s = NG_SW(&boot.cfg, debugger_wait);
    const int r = ng_life_hold_step(&hold_wait, now_ms(), ng_life_port_taken, s);
    if (r == 2) {
        ng_bb("frame generation waits %d s more: ps5debug's port is taken", s);
        ng_note(NG_NOTE_INFO, "frame generation comes in %d seconds (a debugger payload is running). Keep playing.", s);
        return 0;
    }
    if (r == 1 && hold_wait.free_ms < 0)
        hold_wait.free_ms = now_ms() - hold_wait.t0_ms;
    if (r == 1 && !screen_wait_from)
        screen_wait_from = now_ms(); /* frame generation may come: the display measure's 2 minutes count from here */
    return r;
}

/* the start's game still runs: its process is there and not on its way out, and its number is not another process's
 * now (its start time). The skip marker's `ended` and wait_closed's rows ask it */
static int game_still_ours(void)
{
    return lr.pid > 0 && !ng_inject_gone(lr.pid) && (lr.pid_start < 0 || ng_inject_proc_start(lr.pid) == lr.pid_start);
}

/* a start that ended without NG (loader/life.c ng_life_refused): one notification with the reason (the starts left
 * alone said theirs already). `report`: report.zip was written by itself for this start's problem, said in the same
 * note (a second one could be held back: loader/life.c ng_note). Returns 1 when it spoke */
static int say_why(int launch, int code, int report)
{
    if (!ng_life_refused(launch, code, stop_asked))
        return 0;
    const char *const rep = report ? " report.zip is in /data/ps5-fg-ng (after another game: report-prev.zip)." : "";
    if (launch == NG_INJ_TOO_LATE && !lr.hooked)
        ng_note(NG_NOTE_ALWAYS, "the game was already running, so NG left it as it is. Close the game: NG goes in at its "
                                "next start."); /* no report for it (loader/life.c ng_life_report_due) */
    else if (launch == NG_INJ_TOO_LATE)
        ng_note(NG_NOTE_ALWAYS, "NG came too late for this game start (%s). It goes in at the next start.%s", lr.why, rep);
    else if (launch != NG_INJ_OK)
        ng_note(NG_NOTE_ALWAYS, "not in this game start: %s.%s", lr.why, rep);
    else
        ng_note(NG_NOTE_ALWAYS, "frame generation did not start: %s.%s", r.why, rep);
    return 1;
}

/* One game, from its start to its end (or to the stop file). Returns ng_inject_probe's code; *launch the launch's,
 * *game the game's process (0 = none) and *game_start when it started */
static int run_once(int *launch, pid_t *game, long long *game_start)
{
    ng_life_keep_prev(); /* status.txt of the game before becomes status-prev.txt (loader/life.c) */
    memset(&boot, 0, sizeof boot);
    memset(&lr, 0, sizeof lr);
    memset(&r, 0, sizeof r);
    flips0 = shown0 = 0, calls = captures = 0, game_fps = shown_fps = 0, went_in = 0;
    ng_life_wait_status_new(); /* the next wait writes its status at once (loader/life.c) */
    added_log = (struct ng_added_log)NG_ADDED_LOG_INIT;
    left_why[0] = 0, closefix_said[0] = 0, left_go = NG_LIFE_GO;
    /* the settings card's count is this game's (status.txt is per game); the address block itself stays */
    ng_webqr_block.frames = 0, ng_webqr_block.menu = NG_WEBQR_MENU_UNKNOWN, qr_was = -1;
    ng_ui_reset(); /* the UI layer's search (loader/uiscan.c) starts afresh with each game: r.ui is cleared above */
    ng_budget_reset(); /* the game's count of its GPU memory (loader/budget.c): its proofs read again in this game */
    ng_live_reset(); /* the live render's status lines (loader/live.c): none of the game before in this game's */
    boot.abi = NG_ABI_VERSION;
    boot.firmware = kernel_get_fw_version() >> 16; /* 0x13000000 -> 0x1300 */
    boot.console = NG_CONSOLE_UNKNOWN;
    ng_extras_new_start(); /* the console as known until this start's launch stop (decided()) */

    /* a settings file of an older version, brought to this one once (loader/preset.c; status.txt settings_file=):
     * 1.0.0-beta1's first-run file had every line active: its lines at beta1's defaults go behind a #, so NG's
     * defaults since then reach them; before version 3 the line report was a request for one report, now Write Report
     * On or Off: it goes behind a #, so Write Report takes its default, On; before version 4 the loader set web_qr back
     * to 0 by itself: its line goes behind a #, so Phone Settings (QR Code) takes its default, On; before version 5
     * Generator 2 was LSFG, which NG no longer has: a line generator=2 is written as generator=0, MOTION */
    const int migrated = ng_settings_migrate(NG_SETTINGS);
    if (migrated)
        ng_bb("settings.txt of an older version: %d lines put behind a # or written anew (-1 = not written)", migrated);
    skipped = load_settings(&boot.cfg);
    NG_LOG(1, &boot.cfg, "loader start, firmware %x, settings: %d lines skipped", boot.firmware, skipped);
    ng_life_quiet(!NG_SW(&boot.cfg, intro));

    if (skipped < 0) { /* first run: write the defaults, so the user has a file to edit */
        int n = ng_preset_print(&boot.cfg, NULL, 0, text, sizeof text); /* each line behind a #: all are defaults */
        if (n > 0)
            write_file(NG_SETTINGS, text, (size_t)n);
    }

    /* A game that starts now: NG takes its memory and scan-out buffers at the start, then waits for the game to
     * draw and puts the core in. A game that runs already: only NG's own launch block from an earlier loader is
     * taken over; anything else gets nothing written into it (TOO_LATE) */
    /* the mode the start is made for: a 120 Hz mode on a screen that offered none at the last start starts as 30 to 60
     * (loader/screen.c); the patches' autos follow it. The setting stays as set (the menu rows show it). What is
     * prepared here is the console as known before the game runs; the launch stop decides it again (decided()) */
    memset(&screen, 0, sizeof screen);
    screen_measure_done = 0, screen_note_due = 0, screen_keep_due = 0, screen_wait_from = 0;
    change = (struct ng_change)NG_CHANGE_INIT, change_want = -1, off_kept = 0;
    off_why_seen = NG_OFF_NOT_OFF, off_rate_seen = -1;
    hz_ask = (struct ng_hz_ask)NG_HZ_ASK_INIT;
    ng_inject_hz_drop();
    screen.known = screen.kept = ng_screen_read(NG_SCREEN);
    screen.mode = NG_SW(&boot.cfg, mode), screen.by_preset = ng_preset_sets("mode"), screen.launch = -1, screen.l = &lr.launch;
    /* taken here, as limit_back below: the launch's screen (screen_launch_known) is decided by it before the launch stop,
     * so decided() does not take it again; one value for the whole start, the core's included (ng_inject_run_set) */
    screen.force = NG_SW(&boot.cfg, force_120hz), screen.back_on = NG_SW(&boot.cfg, limit_back);
    screen.flip_wide = NG_SW(&boot.cfg, flip_wide);
    screen_launch_known = ng_screen_launch_known(screen.known, screen.force); /* force_120hz=2: a "no" kept does not count */
    forget_step(&boot.cfg);
    prepare_patches(&boot.cfg); /* applied by the launch */
    ng_gametab_prepare(&boot.cfg, NG_SETTINGS);
    ng_bb("waiting for a game start (mode %d as known before the game, made for %d: 120 Hz screen %d at the last start)",
          screen.mode, ng_mode_launch(screen.mode, screen_launch_known), screen.known);
    launch_code = ng_inject_launch(&lr, NG_LAUNCH_WAIT_S, waiting, starting, decided, screen_launch_known,
                                   NG_SW(&boot.cfg, limit_back));
    if (lr.mode_launch < 0) /* no launch stop (NG's launch block from an earlier loader): the mode as known before */
        lr.mode_launch = ng_mode_launch(screen.mode, screen_launch_known);
    if (launch_code == NG_INJ_OK && lr.already && !starting()) /* taken over: the same choice as at a start */
        launch_code = NG_INJ_LEFT;
    if (launch_code == NG_INJ_LEFT)
        snprintf(lr.why, sizeof lr.why, "%s", left_why);
    NG_LOG(1, &boot.cfg, "launch: code %d, %s; hook in after %u ms, calls %u, blocks %u, expanded %u", launch_code,
           lr.why, lr.waited_ms, lr.launch.calls, lr.launch.blocks, lr.launch.expanded);
    if (launch_code == NG_INJ_OK) {
        char planned_out[160]; /* built-in patches left out for a place planned for NG's (loader/patch.c apply_one) */
        const int outs = ng_patch_planned_out(planned_out, sizeof planned_out);
        if (outs)
            ng_note(NG_NOTE_ALWAYS, "%s %s off at this start: FGNG needed %s in the game's code padding.", planned_out,
                    outs == 1 ? "is" : "are", outs == 1 ? "its place" : "their places");
        /* the screen's answer of this start: kept for the next one; this start runs by it (common/ng_launch.h) */
        screen.launch = lr.mode_launch, screen.unlock = lr.unlock, screen.limit_back = lr.limit_back;
        hz_ask.last = screen.mode; /* the setting this start was made with: a change since is asked at the first tick */
        /* a "no" the display measure may still overrule (common/ng_launch.h ng_mode_run_waits) is kept at the measure
         * (tick) or when it will not come (screen_wait_end), so a 120 Hz screen that says no is not written "no" first */
        screen_keep_due = ng_mode_run_waits(screen.mode, &lr.launch, screen.force, lr.limit_back <= 0);
        const int kept = screen_keep_due ? 0 : screen_start_keep();
        char note[256];
        ng_bb("screen: 120 Hz %d at this start (offered %#x; %d at the starts before), kept %d, asked again once frame "
              "generation runs %d; mode %d runs %d, frame limit back %d", ng_screen_answer(&lr.launch),
              (unsigned)lr.launch.hz_supported, screen.known, kept, screen.again, screen.mode, ng_screen_mode(&screen),
              lr.limit_back);
        const int said = ng_screen_note(note, sizeof note, &screen);
        if (said == 1)
            ng_note(NG_NOTE_INFO, "%s", note);
        screen_note_due = said < 0; /* the system said no: the display measure decides (tick) */
    }
    /* the core decides its mode by the start's (core/core.h mode_run) */
    ng_inject_run_set(screen.mode, screen.force, lr.limit_back, screen.flip_wide);
    ng_restart_begin(&restart, &boot.cfg); /* the settings this start runs with: a change since waits, or goes in live */
    ng_bb("launch ended: code %d, pid %d, hooked %d, %s", launch_code, (int)lr.pid, lr.hooked, lr.why[0] ? lr.why : "ok");
    /* A start NG leaves as it is runs without the game's close fix, which NG writes only in its launch stop: with
     * closefix_left=1 that one byte goes in (beta1 report 2, not proven: a switch); with 0 it is only read. Not when
     * ps5-mvfg takes the start or runs in the game (it has its own), nor when an earlier run's launch was in this game
     * (its patches are in), nor in a loader a newer one replaced (that one decides now) */
    const int alone = lr.pid > 0 && !lr.already && !replaced &&
                      ((launch_code == NG_INJ_LEFT && left_go != NG_LIFE_LEFT_MVFG) ||
                       (launch_code == NG_INJ_TOO_LATE && !lr.hooked && !ng_life_mvfg_running()) ||
                       launch_code == NG_INJ_NO_ROOM) &&
                      !ng_life_replaced();
    if (alone && !NG_SW(&boot.cfg, closefix_left)) {
        char why[160] = "";
        const int rc = ng_inject_closefix(&lr, 0, why, sizeof why);
        if (rc == 0)
            snprintf(closefix_said, sizeof closefix_said, "off: this start runs without the game's close fix: its byte holds "
                     "the game's own value (NG left the start as it is, launch code %d); closefix_left=1 in settings.txt "
                     "writes that one byte at such a start", launch_code);
        else if (rc == 2)
            snprintf(closefix_said, sizeof closefix_said, "off: NG did not write the game's close fix at this start (launch "
                     "code %d), but it is in already (not NG's: another tool, or a game that ships with it)", launch_code);
        else
            snprintf(closefix_said, sizeof closefix_said, "off: NG did not write the game's close fix at this start (launch "
                     "code %d; its state not known: %.100s); closefix_left=1 in settings.txt writes it at such a start",
                     launch_code, why);
    } else if (alone) {
        char why[160] = "";
        const int rc = ng_inject_closefix(&lr, 1, why, sizeof why);
        snprintf(closefix_said, sizeof closefix_said, "%s%s%s", rc == 1 ? "applied: this start NG left as it is has the game's close fix"
                                                               : rc == 2 ? "already in place at this start NG left as it is"
                                                                         : "refused",
                 rc == 3 ? ": " : "", rc == 3 ? why : "");
    }
    *launch = launch_code;
    *game = lr.pid, *game_start = lr.pid_start;
    if (replaced) {
        screen_wait_end("a newer loader took over"); /* this start's "no" and its notification, as before the measure */
        return NG_INJ_NO_GAME; /* the newer loader writes the status now */
    }

    int code = NG_INJ_NO_GAME, core_in = 0; /* core_in: in any try (each try clears r) */
    const int fresh = launch_code == NG_INJ_OK && !lr.already;
    if (fresh)
        ng_extras_launched(); /* the live render's settings at a start (loader/live.c) */
    ng_life_hold_begin(&hold_wait, now_ms()); /* the waits count from the launch's end */
    hold_wait.early = !fresh ? NG_EARLY_NOT_FRESH : !NG_SW(&boot.cfg, intro) ? NG_EARLY_OFF : NG_EARLY_NOT_ASKED;
    int waited = 0; /* the waits after the launch are over */
    ng_text_begin(NG_VERSION); /* the patches are in now: their counts go on screen */
    /* the core only with NG's launch block: without it the core cannot show a frame of its own, and a game past its
     * start gets nothing written (TOO_LATE) */
    if (ng_life_core_may_go(launch_code))
        for (int tries = 0; tries < (fresh ? 8 : 1); tries++) {
            /* intro=1 at a start NG launched: the core goes in as soon as the game's flip is linked (it is linked at the
             * game's first flip, of its black screen), for the logo only; frame generation keeps the waits below. In
             * 10 s at most: else the core goes in after the waits, as without the logo */
            int early = tries == 0 && hold_wait.early == NG_EARLY_NOT_ASKED, left = 0;
            if (early) {
                ng_bb("about to wait up to 10 s for the game's flip to be linked: the core goes in early for the logo");
                int linked = 0;
                while (!left && !linked && now_ms() < hold_wait.until_ms) {
                    nap(500);
                    left = lr.pid > 0 && ng_inject_gone(lr.pid); /* before the menu rows' poll, which reads and writes the game */
                    if (!left)
                        ng_gametab_poll();
                    linked = !left && ng_inject_flip_linked(lr.pid);
                }
                early = linked;
                hold_wait.early = linked ? NG_EARLY_IN : NG_EARLY_UNLINKED;
                hold_wait.in_ms = linked ? now_ms() - hold_wait.t0_ms : -1;
                ng_bb("the game's flip %s after %lld ms", linked ? "is linked: the core goes in for the logo"
                                                                : "is not linked: the core goes in after the waits",
                      now_ms() - hold_wait.t0_ms);
            }
            if (fresh && !early && !left)
                ng_bb("about to wait %s 10 s for the game to draw before the core goes in", tries ? "another" : "the rest of the");
            /* 10 s: the game links the rest of its imports and begins to draw. At the first try from the launch's end */
            const long long until = tries ? now_ms() + NG_LIFE_DRAW_WAIT_MS : hold_wait.until_ms;
            while (fresh && !early && !left && now_ms() < until) {
                nap(500);
                left = lr.pid > 0 && ng_inject_gone(lr.pid); /* asked before the menu rows' poll, which reads and writes the game */
                if (!left)
                    ng_gametab_poll();
            }
            if (left) {
                ng_bb("game pid %d gone before the core went in", (int)lr.pid);
                code = NG_INJ_GAME_GONE;
                snprintf(r.why, sizeof r.why, "the game ended before NG's core went in");
                break;
            }
            if (!early && !waited && !debugger_wait(&boot.cfg)) {
                snprintf(r.why, sizeof r.why, "the game ended, or the stop file was made, while NG waited for the debugger's tool");
                break;
            }
            waited |= !early;
            if (!early && !screen_wait_from)
                screen_wait_from = now_ms(); /* the waits are over: the display measure's 2 minutes count from here */
            ng_bb("probe try %d: about to put the core in%s", tries, early ? " for the logo, frame generation held" : "");
            /* each try's core counts its flips from 0 (its block is new: loader/inject.c): tick() takes its rates anew
             * from this core's first counts, not from the counts of the core before */
            flips0 = shown0 = 0;
            code = ng_inject_probe(&r, NG_CORE_IMG, &boot.cfg, tick, early ? held_step : NULL);
            core_in |= r.core_in;
            told_seen(&r);
            if (early) {
                waited = hold_wait.stage == NG_HOLD_OVER;
                /* in only once the probe really put the core in: a probe that stopped before (no room in the code
                 * padding) is no core that ended */
                hold_wait.early = !r.core_in      ? NG_EARLY_NOT_IN
                                  : r.early_free ? NG_EARLY_IN
                                  : stop_asked   ? NG_EARLY_STOPPED
                                                 : NG_EARLY_ENDED;
                if (!r.core_in)
                    snprintf(hold_wait.why, sizeof hold_wait.why, "%s", r.why);
            }
            ng_bb("probe try %d ended: code %d, core in %d, hook left %d, %s", tries, code, r.core_in, r.hooked,
                  r.why[0] ? r.why : "ok");
            NG_LOG(1, &boot.cfg, "probe try %d: code %d, %s", tries, code, r.why);
            /* a hook of NG's left in the game (the flip's, the upscaler's or the controller read's: its slot could not
             * be put back): no further try in this game, which would find that entry not the game's */
            if (code == NG_INJ_OK || code == NG_INJ_GAME_GONE || code == NG_INJ_WRITE || r.hooked || r.apply_hooked ||
                r.pad_hooked || stop_asked)
                break;
            if (code == NG_INJ_INTERNAL && ng_inject_stale(lr.pid)) /* only a new loader helps: no 10 s waits more */
                break;
        }
    else
        snprintf(r.why, sizeof r.why, "%s", lr.why);
    if (!r.game)
        r.game = lr.game;
    NG_LOG(1, &boot.cfg, "probe: code %d, %s", code, r.why);
    screen_wait_end("the core is out of the game"); /* a notification still waiting for the display measure goes now */
    /* NG does not run in this game from here on: the pause image's hook out, when the core's stop did not take it out
     * (the loader stopped before the core went in, or that stop could not hold the game). A game left alone keeps it */
    if (launch_code != NG_INJ_LEFT)
        ng_inject_image_out(lr.pid, lr.pid_start);

    /* the skip marker (loader/life.c): kept for the next start when the core went in and this start went wrong, or
     * when the game ended before the core went in after NG's launch writes (a launch patch that brings the game down
     * is not repeated at every start) */
    int bad = 0;   /* this start went wrong (ng_life_unhealthy): also the automatic report's reason below */
    char why[220] = "";
    if (went_in) {
        /* ended: from the game's process only (gone, on its way out, or its number another process's now), not from the
         * codes: a code says what the loader saw at one moment, and a game that runs on must not count as ended */
        const int ended = lr.pid > 0 && !game_still_ours();
        bad = ng_life_unhealthy(core_in, code == NG_INJ_CORE || code == NG_INJ_WRITE, r.shared.show_flips,
                                stop_asked, r.stopped_clean, lr.wrote, ended);
        if (!core_in && bad)
            snprintf(why, sizeof why, "the game ended before NG's core went in, after NG's launch writes");
        else if (code == NG_INJ_CORE || code == NG_INJ_WRITE)
            snprintf(why, sizeof why, "%s", r.why);
        else if (stop_asked)
            snprintf(why, sizeof why, "the stop file was made and the core did not answer it");
        else if (ended)
            snprintf(why, sizeof why, "the game ended after %llu frames shown by NG, fewer than %u",
                     (unsigned long long)r.shared.show_flips, NG_HEALTHY_FLIPS);
        else /* the probe took the core out and the game runs on (its stage did not fit or was refused, or never came) */
            snprintf(why, sizeof why, "NG's core went out of the running game after %llu frames shown by NG, fewer than "
                                      "%u (stage %u, detail %d)", (unsigned long long)r.shared.show_flips,
                     NG_HEALTHY_FLIPS, (unsigned)r.shared.copy, (int)r.shared.copy_detail);
        ng_bb("start over: skip marker %s (%s)", bad ? "kept" : "removed", bad ? why : "the start went well");
        ng_life_end(bad, why);
    }

    /* weather=: a last reading, or the one before */
    ng_patch_watch(now_ms(), lr.pid <= 0 || ng_inject_gone(lr.pid), ng_inject_watch_rd);
    const struct ng_shared *p = &r.shared;
    end_state = launch_code == NG_INJ_LEFT ? "left-alone"
                : code != NG_INJ_OK        ? "stopped"
                : p->probe_runs == 100 && p->probe_pass == 100 ? "probe-pass" : "probe-fail";
    end_code = launch_code == NG_INJ_LEFT ? NG_INJ_LEFT : code;
    write_status(end_state, end_code);
    /* Write Report On (its default; as settings.txt has it now, so a change on the web page while the loader waited
     * counts): report.zip by itself at the end of every start NG went into, and of one that was refused or went wrong
     * (loader/life.c ng_life_report_due), so the tester has the bundle of the game with the problem without having
     * asked first; in a refused start the menu's Write Report may not be there (ps5-mvfg writes his once when his
     * payload starts, before any game). After the status above so the bundle holds it, and once NG is out of the game
     * (the game closed, or the stop file): nothing of it runs while NG is in a game. One report a start; which one
     * stays as report-prev.zip: loader/report.c. A problem's is said in say_why's note, else in one of its own; a
     * start that went well gets no note. A player who closes the game in the waits or before NG_HEALTHY_FLIPS shown
     * frames is a start that went wrong too (the skip marker's rule): that one gets a report and the note as well. The
     * black box has the write's time: it comes before wait_left, where a quick restart is waited for */
    static unsigned starts, mvfg_starts; /* this loader's game starts before this one, and those ps5-mvfg took */
    struct ng_cfg now;
    const int on = load_settings(&now) >= 0 ? NG_SW(&now, report) : NG_SW(&boot.cfg, report);
    const int due = ng_life_report_due(on, launch_code, code, lr.hooked, stop_asked, left_go, bad, starts, mvfg_starts);
    int rep = -1;
    if (due != NG_REPORT_NONE) {
        const long long t0_ms = now_ms();
        rep = ng_extras_report(&boot.cfg, due, bad ? why : r.why);
        const char *said = ng_extras_report_said();
        ng_bb("report by itself in %lld ms: %.*s", now_ms() - t0_ms, (int)strcspn(said, "\n"), said);
    }
    if (launch_code != NG_INJ_NO_GAME)
        starts++;
    mvfg_starts += launch_code == NG_INJ_LEFT && left_go == NG_LIFE_LEFT_MVFG;
    const int problem_rep = rep == 0 && due == NG_REPORT_PROBLEM;
    int spoke = say_why(launch_code, code, problem_rep);
    if (!spoke && problem_rep) {
        ng_note(NG_NOTE_ALWAYS, "report.zip was written for this start: /data/ps5-fg-ng/report.zip (after another game: "
                                "report-prev.zip). If something went wrong, send it with your problem report.");
        spoke = 1;
    }
    if (spoke || rep == 0)
        write_status(end_state, end_code); /* the same status, with its report= and notifications= lines */
    return code;
}

/* After a start, whatever came of it: the next start comes once this game has closed (a game NG left alone, refused
 * or ended in). The stop file still ends the loader, a report is still written when asked (Write Report turned On).
 * FGNG's tab may stay in a game whose core did not start or ended (a probe that failed, came too late after the hook,
 * or a core that stopped while the game runs): while loader/life.c ng_life_tab_follows says so and the game is the
 * start's own process, its rows are kept in step with settings.txt both ways until the game closes, twice a second as
 * tick(), so a row the player changes there (the one that made the start fail, say) is in settings.txt for the next
 * start. The rows only (loader/gametab.c ng_gametab_rows_tick): nothing else of the tab is written. A start with no tab
 * of its own (refused at the launch, left alone, sent after the game started) waits a second a look, as before. A start
 * whose core runs ends only when the game is gone, so it never gets here with the game still there */
static void wait_closed(int launch)
{
    struct ng_cfg cfg = boot.cfg;
    int follow = ng_life_tab_follows(launch, ng_gametab_added());
    /* until the start's own game is gone (its process, by its start time), not while any game runs: one closed and
     * started again inside one look was taken for the old game, and the loader then waited here through the whole new
     * game with the old start's status. A start that found no process of its own waits for any game, as before */
    while (!stop_asked && !replaced && (lr.pid > 0 ? game_still_ours() : ng_inject_game() > 0)) {
        nap(follow ? 500 : 1000); /* the settings page's clients are served meanwhile */
        int took = 0;
        follow = follow && game_still_ours(); /* another process's number now: never the start's again */
        if (follow) {
            struct ng_cfg fresh;
            if (load_settings(&fresh) >= 0) /* else the last settings read stay, as in tick() */
                cfg = fresh;
            ng_gametab_model(ng_extras_model());
            took = ng_gametab_rows_tick(&cfg); /* a row changed in the menu: in settings.txt now */
        }
        { /* the 120 Hz question cannot be put while NG's core is not in the game: one that waits is given up, and a
           * change to a 120 Hz mode changes nothing (the next start asks the screen) */
            const int want = follow || hz_ask.last < 0 ? NG_SW(&cfg, mode) : hz_ask.last;
            const int hz = ng_hz_ask_next(&hz_ask, want, 0, now_ms());
            if (hz == NG_HZ_NEXT_LATE)
                ng_inject_hz_drop();
            if ((hz == NG_HZ_NEXT_LATE || hz == NG_HZ_NEXT_CANNOT) && hz_ask.was == NG_HZ_ASK_START)
                screen.again = -1;
            if (hz == NG_HZ_NEXT_LATE || hz == NG_HZ_NEXT_CANNOT)
                ng_bb("hz_question: %s, mode %d: NG is not in the game, the question %s: nothing changes, the next start "
                      "asks the screen", hz_ask.was == NG_HZ_ASK_START ? "start asked again" : "Frame Rates change", want,
                      hz == NG_HZ_NEXT_LATE ? "that waited is given up" : "cannot be put");
        }
        ng_extras_tick(NULL, NULL, NULL); /* after the rows: Write Report turned On now is written now */
        if (took) {
            web_follow(&cfg); /* the page's own settings (web, web_port) at once, as in tick() */
            ng_bb("a row of FGNG's tab changed while NG is not in the game: in settings.txt for the next start");
            write_status(end_state, end_code); /* game_menu_changes= and report= as they are now */
        }
        if (unlink(NG_STOP) == 0) {
            ng_bb("stop file seen while the game ran without NG: about to end");
            stop_asked = 1;
        }
    }
}

/* After a game ended: up to 3 s until its process has left the system's list (no zombie, no exit still running),
 * asked every 30 ms. Not longer: the launch wait does not take a closing process for a game (find_game passes over
 * zombies and processes on their way out), and a game found already running when the launch wait begins is left
 * alone (TOO_LATE), so each moment spent here can cost the next start. The stop file still ends the loader */
static void wait_left(pid_t pid, long long start)
{
    if (pid <= 0)
        return;
    for (int i = 0; i < 100; i++) {
        const long long now = ng_inject_proc_start(pid);
        if (now < 0 || (start >= 0 && now != start)) { /* gone, or its number is another process's now */
            ng_bb("game pid %d has left the process list after %d ms", (int)pid, i * 30);
            snprintf(last_left, sizeof last_left, "pid %d left the system's process list %d ms after the game closed",
                     (int)pid, i * 30);
            return;
        }
        usleep(30000);
        if (i % 33 == 32 && unlink(NG_STOP) == 0) { /* about once a second */
            ng_bb("stop file seen while the old game left: about to end");
            stop_asked = 1;
            return;
        }
    }
    ng_bb("game pid %d still in the process list after 3 s: the loader goes on (the launch wait passes over it)",
          (int)pid);
    snprintf(last_left, sizeof last_left, "pid %d still in the system's process list 3 s after the game closed (a zombie "
             "or still closing): the loader went on to wait for the next start", (int)pid);
    ng_life_closing_begin(pid, start, now_ms() - 3000); /* followed while the loader waits (loader/life.c) */
}

/* The loader stays: it is sent once, and each start of the game gets NG, until the stop file is made or a newer
 * loader replaces it. A start that went wrong is followed by one start left alone (loader/life.c), then NG again. */
/* the settings card's letters are glyphs of Ubuntu Sans (assets/card_glyphs.bin, inside the core): their notice and
 * licence travel inside this file and are put beside the settings, where a player can read them (Ubuntu Font Licence
 * 1.0, condition 1) */
extern const unsigned char ng_card_licence[];
extern const unsigned ng_card_licence_len;
static void card_licence(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0 && (unsigned long long)st.st_size == ng_card_licence_len)
        return;
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fwrite(ng_card_licence, 1, ng_card_licence_len, f);
    fclose(f);
}

int main(void)
{
    mkdir(NG_DIR, 0777);
    card_licence(NG_DIR "/card_glyphs.LICENCE.txt");
    ng_bb_init(NG_DIR); /* the log that survives a console crash (loader/blackbox.h) */
    ng_bb("loader start: version " NG_VERSION ", " NG_FLAVOUR " build, pid %d", (int)getpid());
    ng_extras_build(NG_VERSION ", " NG_FLAVOUR " build"); /* report.txt's build line */
    ng_inject_set_name(NG_PROC_NAME); /* listed (and endable) in a payload manager; how a newer loader finds this one */
    ng_life_init(NG_DIR, NG_SETTINGS, NG_MVFG_DIR, &life_os, getpid(), NG_VERSION);
    {
        struct ng_cfg cfg;
        load_settings(&cfg);
        ng_life_quiet(!NG_SW(&cfg, intro));
    }
    if (!ng_life_take()) {
        ng_bb("loader ends: another loader is with the running game");
        return 1; /* another loader is with the running game (notified) */
    }
    ng_sensors_start();
    {
        struct ng_cfg cfg; /* the settings page, from now on in each of the loader's long waits (loader/web.c) */
        load_settings(&cfg);
        web_follow(&cfg);
        ng_inject_idle = web_idle;
    }
    unlink(NG_STOP); /* a stop file from before this loader was sent is not for it (seen: it ended the next run at once) */
    ng_note(NG_NOTE_INFO, "FrameGen NextGeneration " NG_VERSION " is ready. Start the game: NG goes in at each start.");
    for (;;) {
        int launch = NG_INJ_NO_GAME;
        pid_t game = 0;
        long long game_start = -1;
        run_once(&launch, &game, &game_start);
        if (stop_asked || replaced)
            break;
        if (launch == NG_INJ_NO_GAME)
            continue; /* nobody started a game in the wait: wait on */
        wait_closed(launch);
        if (stop_asked || replaced)
            break;
        ng_bb("the game closed (pid %d): waiting until it has left the process list", (int)game);
        NG_LOG(1, &boot.cfg, "the game closed: waiting for the next start");
        ng_life_closing_begin(0, -1, 0); /* this game's close: said anew */
        wait_left(game, game_start);
        if (stop_asked)
            break;
    }
    ng_web_stop();
    ng_bb("loader ends: %s", replaced ? "a newer loader took over" : "the stop file was made");
    if (!replaced)
        ng_life_drop();
    return 0;
}
