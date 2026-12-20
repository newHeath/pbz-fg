/* switch_test.c - host test of the settings table, parser and printer. Built twice: release and debug.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../../common/ng_launch.h"
#include "../../common/ng_switch.h"

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

static int set(struct ng_cfg *cfg, const char *name, const char *value)
{
    return ng_cfg_set(cfg, name, (unsigned)strlen(name), value, (unsigned)strlen(value));
}

int main(void)
{
    struct ng_cfg cfg;
    ng_cfg_defaults(&cfg);
    EXPECT(cfg.enabled == 1 && cfg.mode == 0 && cfg.sharpen == 0);

    /* set: good, unknown, not a number, out of range, prefix of a name, longer than a name */
    EXPECT(set(&cfg, "queue", "3") == 0 && cfg.queue == 3);
    EXPECT(set(&cfg, "nothing", "1") == -1);
    EXPECT(set(&cfg, "queue", "x") == -2 && cfg.queue == 3);
    EXPECT(set(&cfg, "queue", "") == -2);
    EXPECT(set(&cfg, "queue", "-") == -2);
    EXPECT(set(&cfg, "queue", "5") == -3 && cfg.queue == 3);
    EXPECT(set(&cfg, "queue", "0") == -3);
    EXPECT(set(&cfg, "queue", "99999999999999999999") == -3);
    EXPECT(set(&cfg, "queu", "1") == -1);
    EXPECT(set(&cfg, "queuex", "1") == -1);
    EXPECT(set(&cfg, "queue", "+1") == 0 && cfg.queue == 1);

    /* parse: comments, spaces, CRLF, bad lines counted, last line without newline */
    ng_cfg_defaults(&cfg);
    const char *text = "# a comment\r\n"
                       "  queue = 3   # three\r\n"
                       "sharpen=0\n"
                       "\n"
                       "nonsense\n"
                       "unknown=1\n"
                       "generator=9\n"
                       "enabled=0";
    int skipped = ng_cfg_parse(&cfg, text, (unsigned)strlen(text));
    EXPECT(skipped == 3);
    EXPECT(cfg.queue == 3 && cfg.sharpen == 0 && cfg.enabled == 0 && cfg.generator == 0);

    /* print then parse gives the same settings */
    char out[2048]; /* every switch a line: the debug build's 80 take more than 1 KiB */
    int n = ng_cfg_print(&cfg, out, sizeof out);
    EXPECT(n > 0 && (unsigned)n == strlen(out));
    struct ng_cfg back;
    ng_cfg_defaults(&back);
    EXPECT(ng_cfg_parse(&back, out, (unsigned)n) == 0);
    EXPECT(memcmp(&back, &cfg, sizeof cfg) == 0);
    EXPECT(ng_cfg_print(&cfg, out, 8) == -1);

    /* the debug switches: settable and read in the debug build, unknown and constant in the release build */
    ng_cfg_defaults(&cfg);
#ifdef NG_DEBUG_BUILD
    EXPECT(set(&cfg, "debug_view", "5") == 0);
    EXPECT(NG_SW(&cfg, debug_view) == 5);
    EXPECT(strstr(out, "log_level=") != 0);
#else
    EXPECT(set(&cfg, "debug_view", "5") == -1);
    cfg.debug_view = 5; /* even a value forced into the struct is not read */
    EXPECT(NG_SW(&cfg, debug_view) == 0);
    EXPECT(strstr(out, "log_level=") == 0);
#endif

    /* the shader block: table order, only shader=1 */
    ng_cfg_defaults(&cfg);
    cfg.sharpen = 77;
    int32_t block[16];
    int count = ng_cfg_shader_block(&cfg, block, 16);
#ifdef NG_DEBUG_BUILD
    EXPECT(count == 4 && block[0] == 0 && block[1] == 77 && block[2] == 0 && block[3] == 0);
#else
    EXPECT(count == 3 && block[0] == 0 && block[1] == 77 && block[2] == 0);
#endif
    EXPECT(ng_cfg_shader_block(&cfg, block, 0) == -1);

    /* hdr: 0 auto, 1 always 10-bit, 2 always 8-bit; a CPU-side switch, so the shader block above is as before */
    EXPECT(cfg.hdr == 0 && ng_cfg_set(&cfg, "hdr", 3, "2", 1) == 0 && cfg.hdr == 2 && ng_cfg_set(&cfg, "hdr", 3, "3", 1) == -3);

    /* the start's logo and banners (intro) and the pause menu's logo (pause_image 2: FGNG's mark in place of the VI,
     * pause_image_style 0, the pink outline) are always on in a release build (the owner's decision): DEBUG switches
     * whose defaults are the release's constants. pad_hook: the controller read hooked for Anti-Lag (1) or left to the
     * PC test kit (0), debug build only */
    EXPECT(NG_DEF_intro == 1 && NG_DEF_pause_image == 2 && NG_DEF_pause_image_style == 0 && NG_DEF_pad_hook == 1);
    EXPECT(cfg.intro == 1 && cfg.pause_image == 2 && cfg.pause_image_style == 0 && cfg.pad_hook == 1);

#ifdef NG_DEBUG_BUILD
    EXPECT(ng_switch_count == 92); /* with vrr_pace, counter_box, hdr_rehold, hud, ui_masks, menu_page, intro, intro_style, pause_mark, pause_image, pause_image_style,
                                    * pause_image_step, pause_image_scale, pad_hook,
                                    * pan_fix, same_place, hold_fix, hud_fix, fsr3_cost, fsr3_bits_off, preset, report, auto_launch,
                                    * debugger_wait, menu_graphics, menu_graphics_all, limit_back, force_120hz, flip_wide, output_read, closefix_left, first_twice, slow_test_us, pace_grid,
                                    * rate_again, off_lock, scope_cut, snap_once, mode_now, graphics_keep,
                                    * render, pair_drop, live_taa, live_render, live_output, lod_bias, live_keep,
                                    * haze_fix, fx_memory, web, web_port, web_qr, graphics_forget and the 14 vi_* of VI-Patch's
                                    * patches */
    /* the debug build sets them for tests: intro 0 (no logo, no banners), pause_image 0 to 2, pause_image_style 0 or 1,
     * pad_hook 0 (the slot left alone) */
    EXPECT(ng_cfg_set(&cfg, "intro", 5, "0", 1) == 0 && NG_SW(&cfg, intro) == 0 && ng_cfg_set(&cfg, "intro", 5, "2", 1) == -3);
    EXPECT(ng_cfg_set(&cfg, "pause_image", 11, "0", 1) == 0 && NG_SW(&cfg, pause_image) == 0 &&
           ng_cfg_set(&cfg, "pause_image", 11, "2", 1) == 0 && NG_SW(&cfg, pause_image) == 2);
    EXPECT(ng_cfg_set(&cfg, "pause_image_style", 17, "1", 1) == 0 && NG_SW(&cfg, pause_image_style) == 1 &&
           ng_cfg_set(&cfg, "pause_image_style", 17, "2", 1) == -3 && NG_SW(&cfg, pause_image_style) == 1);
    EXPECT(ng_cfg_set(&cfg, "pad_hook", 8, "0", 1) == 0 && NG_SW(&cfg, pad_hook) == 0 && ng_cfg_set(&cfg, "pad_hook", 8, "2", 1) == -3);
    cfg.intro = 1, cfg.pause_image_style = 0, cfg.pad_hook = 1;
    /* pause_image_step: the picture of NG's pause image, debug build only, 0 to 2 (the mark, a copy of the game's
     * texels, the test card) */
    EXPECT(cfg.pause_image == 2 && cfg.pause_image_step == 0 && ng_cfg_set(&cfg, "pause_image_step", 16, "1", 1) == 0 &&
           cfg.pause_image_step == 1 && ng_cfg_set(&cfg, "pause_image_step", 16, "2", 1) == 0 &&
           cfg.pause_image_step == 2 && ng_cfg_set(&cfg, "pause_image", 11, "3", 1) == -3 &&
           ng_cfg_set(&cfg, "pause_image_step", 16, "3", 1) == -3 && cfg.pause_image_step == 2 &&
           ng_cfg_set(&cfg, "pause_image_step", 16, "4", 1) != 0 && cfg.pause_image_step == 2);
    /* pause_image_scale: the quad of path D in percent, 100 (off) to 300, debug build only; 200 by default, the size a
     * release build always uses */
    EXPECT(cfg.pause_image_scale == 200 && NG_DEF_pause_image_scale == 200 &&
           ng_cfg_set(&cfg, "pause_image_scale", 17, "100", 3) == 0 && cfg.pause_image_scale == 100 &&
           ng_cfg_set(&cfg, "pause_image_scale", 17, "300", 3) == 0 &&
           cfg.pause_image_scale == 300 && ng_cfg_set(&cfg, "pause_image_scale", 17, "99", 2) != 0 &&
           ng_cfg_set(&cfg, "pause_image_scale", 17, "301", 3) != 0 && cfg.pause_image_scale == 300);
    /* menu_page: where FGNG's rows go in the game's Settings menu, debug build only */
    EXPECT(cfg.menu_page == 0 && ng_cfg_set(&cfg, "menu_page", 9, "1", 1) == 0 && cfg.menu_page == 1 &&
           ng_cfg_set(&cfg, "menu_page", 9, "2", 1) == -3);
#else
    EXPECT(ng_switch_count == 76); /* with vrr_pace, counter_box, hdr_rehold, hud, ui_masks, intro_style, pause_mark,
                                    * pan_fix, same_place, hold_fix, hud_fix,
                                    * fsr3_cost, preset, report, auto_launch, debugger_wait, limit_back, force_120hz, flip_wide, output_read,
                                    * closefix_left, first_twice, slow_test_us, pace_grid,
                                    * rate_again, off_lock, scope_cut, snap_once, mode_now, graphics_keep, render,
                                    * pair_drop, live_taa,
                                    * live_render, live_output, lod_bias, live_keep, haze_fix, web, web_port, web_qr,
                                    * graphics_forget and the 14 vi_* */
    /* the live render's settings: rows in the section Game TAA (new, unproven on a console), all off by default, the game
     * as before (ps5-mvfg's Upscaling page starts OFF) */
    EXPECT(NG_DEF_live_taa == 0 && NG_DEF_live_render == 0 && NG_DEF_live_output == 0 && NG_DEF_lod_bias == 0 &&
           NG_DEF_live_keep == 0 && NG_DEF_haze_fix == 0 && ng_cfg_set(&cfg, "live_render", 11, "3", 1) == -3);
    EXPECT(ng_cfg_set(&cfg, "menu_page", 9, "1", 1) == -1 && NG_SW(&cfg, menu_page) == 0); /* debug build only */
    /* the pause image's quad: the constant 200 % whatever the struct or settings.txt hold */
    cfg.pause_image_scale = 100;
    EXPECT(NG_SW(&cfg, pause_image_scale) == 200 && ng_cfg_set(&cfg, "pause_image_scale", 17, "100", 3) == -1);
    cfg.pause_image_scale = 200;
    /* the logos: an older settings.txt (or a debug build's) that turns either off, or sets the slot free, is skipped
     * line by line and counted (status.txt settings_lines_skipped=), every other line taken; the constants stay */
    {
        const char *old = "intro=0\npause_image=0\npause_image_style=1\npad_hook=0\nqueue=3\n";
        struct ng_cfg c;
        ng_cfg_defaults(&c);
        EXPECT(ng_cfg_parse(&c, old, (unsigned)strlen(old)) == 4 && c.queue == 3);
        c.intro = 0, c.pause_image = 0, c.pause_image_style = 1, c.pad_hook = 0; /* not even the struct counts */
        EXPECT(NG_SW(&c, intro) == 1 && NG_SW(&c, pause_image) == 2 && NG_SW(&c, pause_image_style) == 0 &&
               NG_SW(&c, pad_hook) == 1);
    }
#endif
    /* 120 Hz under VRR (common/ng_launch.h ng_display_vrr, ng_display_check): the VRR rule and the flip check (1) by
     * default, 0 to 2; the output's own status read (core/show.c output_look): off until the console shows it, changes
     * nothing NG decides */
    EXPECT(NG_DEF_force_120hz == 1 && cfg.force_120hz == 1 && ng_cfg_set(&cfg, "force_120hz", 11, "2", 1) == 0 &&
           cfg.force_120hz == 2 && ng_cfg_set(&cfg, "force_120hz", 11, "3", 1) == -3 && cfg.force_120hz == 2);
    cfg.force_120hz = 1;
    /* flip_wide: the flip check's limit, a console trial (common/ng_launch.h ng_flip_limit_us), off by default */
    EXPECT(NG_DEF_flip_wide == 0 && cfg.flip_wide == 0 && ng_cfg_set(&cfg, "flip_wide", 9, "1", 1) == 0 &&
           cfg.flip_wide == 1 && ng_cfg_set(&cfg, "flip_wide", 9, "2", 1) == -3 && cfg.flip_wide == 1);
    cfg.flip_wide = 0;
    /* hdr_rehold: core/hdr.c's hold again at a new registration, a console trial, off by default */
    EXPECT(NG_DEF_hdr_rehold == 0 && cfg.hdr_rehold == 0 && ng_cfg_set(&cfg, "hdr_rehold", 10, "1", 1) == 0 &&
           cfg.hdr_rehold == 1 && ng_cfg_set(&cfg, "hdr_rehold", 10, "2", 1) == -3 && cfg.hdr_rehold == 1);
    cfg.hdr_rehold = 0;
    EXPECT(NG_DEF_output_read == 0 && cfg.output_read == 0 && ng_cfg_set(&cfg, "output_read", 11, "2", 1) == -3);
    /* rate_again: 2 by default since the console run of 2026-12-10 (core/show.c rate_repair), 0 and 1 stay choices */
    EXPECT(NG_DEF_rate_again == 2 && cfg.rate_again == 2 && ng_cfg_set(&cfg, "rate_again", 10, "3", 1) == -3);
    /* off_lock: Frame Generation Off holds the game at the row's game rate by default (core/show.c off_flip), 0 = the
     * game's own flip rate */
    EXPECT(NG_DEF_off_lock == 1 && cfg.off_lock == 1 && ng_cfg_set(&cfg, "off_lock", 8, "2", 1) == -3 &&
           ng_cfg_set(&cfg, "off_lock", 8, "0", 1) == 0 && cfg.off_lock == 0);
    cfg.off_lock = 1;
    /* graphics_keep: FGNG Graphics' rows kept over a restart, on by default, 0 or 1; the trials menu_follow and
     * menu_restore are gone (Restore works by default) */
    EXPECT(NG_DEF_graphics_keep == 1 && cfg.graphics_keep == 1 && ng_cfg_set(&cfg, "graphics_keep", 13, "2", 1) == -3 &&
           ng_cfg_set(&cfg, "menu_follow", 11, "0", 1) == -1 && ng_cfg_set(&cfg, "menu_restore", 12, "0", 1) == -1);
    /* a gfx_ line of FGNG Graphics: not a switch, not skipped; a bad name or value is skipped; the last line wins */
    {
        uint32_t w = 7;
        EXPECT(ng_cfg_gfx_entry("gfx_pomquality", 14, "0", 1, &w) == 0 && w == 0);
        EXPECT(ng_cfg_gfx_entry("gfx_grasslod", 12, "1065353216", 10, &w) == 0 && w == 0x3F800000u);
        EXPECT(ng_cfg_gfx_entry("gfx_x", 5, "4294967295", 10, &w) == 0 && w == 0xFFFFFFFFu);
        EXPECT(ng_cfg_gfx_entry("gfx_x", 5, "4294967296", 10, NULL) == -1 && ng_cfg_gfx_entry("gfx_x", 5, "-1", 2, NULL) == -1);
        EXPECT(ng_cfg_gfx_entry("gfx_", 4, "1", 1, NULL) == -1 && ng_cfg_gfx_entry("gfx_Pom", 7, "1", 1, NULL) == -1 &&
               ng_cfg_gfx_entry("gfx_p-m", 7, "1", 1, NULL) == -1 && ng_cfg_gfx_entry("gfx_pom", 7, "", 0, NULL) == -1 &&
               ng_cfg_gfx_entry("gfy_pom", 7, "1", 1, NULL) == -1 && ng_cfg_gfx_entry("gfx_pom", 7, "1x", 2, NULL) == -1);
        static const char text[] = "gfx_pomquality=2\npreset=1\n#gfx_pomquality=3\ngfx_pomquality = 1\ngfx_pomq=9\n"
                                   "gfx_Bad=1\ngfx_taa=x\n";
        struct ng_cfg c;
        ng_cfg_defaults(&c);
        EXPECT(ng_cfg_parse(&c, text, sizeof text - 1) == 2 && c.preset == 1); /* gfx_Bad and gfx_taa=x */
        EXPECT(ng_cfg_gfx_value(text, sizeof text - 1, "pomquality", &w) == 1 && w == 1);
        EXPECT(ng_cfg_gfx_value(text, sizeof text - 1, "pomq", &w) == 1 && w == 9);
        EXPECT(ng_cfg_gfx_value(text, sizeof text - 1, "taa", &w) == 0 && ng_cfg_gfx_value(text, sizeof text - 1, "pom", &w) == 0);
        /* the start values' mark the kept lines carry (loader/gametab.c gx_step): a gfx_ line too, not skipped */
        static const char marked[] = "gfx__ps5preset=1\ngfx_pomquality=0\n";
        ng_cfg_defaults(&c);
        EXPECT(ng_cfg_parse(&c, marked, sizeof marked - 1) == 0 &&
               ng_cfg_gfx_value(marked, sizeof marked - 1, "_ps5preset", &w) == 1 && w == 1);
    }
    /* the console trials for scopes (core/scene.c): off by default in both builds, set in settings.txt */
    EXPECT(NG_DEF_scope_cut == 0 && NG_DEF_snap_once == 0 && ng_cfg_set(&cfg, "scope_cut", 9, "25", 2) == 0 &&
           cfg.scope_cut == 25 && ng_cfg_set(&cfg, "scope_cut", 9, "101", 3) != 0 && ng_cfg_set(&cfg, "snap_once", 9, "2", 1) != 0 &&
           ng_cfg_set(&cfg, "scope_cut", 9, "0", 1) == 0);
    /* menu_graphics: the second tab FGNG Graphics, always on (the owner's decision): a DEBUG switch with default 1, so
     * the release build reads the constant 1 whatever the struct or settings.txt hold; the debug build may set 0 */
    EXPECT(NG_DEF_menu_graphics == 1 && cfg.menu_graphics == 1);
    cfg.menu_graphics = 0;
#ifdef NG_DEBUG_BUILD
    EXPECT(NG_SW(&cfg, menu_graphics) == 0 && ng_cfg_set(&cfg, "menu_graphics", 13, "1", 1) == 0 &&
           NG_SW(&cfg, menu_graphics) == 1 && ng_cfg_set(&cfg, "menu_graphics", 13, "2", 1) == -3);
#else
    EXPECT(NG_SW(&cfg, menu_graphics) == 1 && ng_cfg_set(&cfg, "menu_graphics", 13, "0", 1) == -1);
#endif
    cfg.menu_graphics = 1;
    /* menu_graphics_all: every row of the tab FGNG Graphics again, for console probes; debug build only, default 0 */
    EXPECT(NG_DEF_menu_graphics_all == 0 && NG_SW(&cfg, menu_graphics_all) == 0);
#ifdef NG_DEBUG_BUILD
    EXPECT(ng_cfg_set(&cfg, "menu_graphics_all", 17, "1", 1) == 0 && NG_SW(&cfg, menu_graphics_all) == 1 &&
           ng_cfg_set(&cfg, "menu_graphics_all", 17, "2", 1) == -3);
    cfg.menu_graphics_all = 0;
#else
    EXPECT(ng_cfg_set(&cfg, "menu_graphics_all", 17, "1", 1) == -1 && NG_SW(&cfg, menu_graphics_all) == 0);
#endif
    /* the 14 vi_* settings of VI-Patch's patches: off by default but No Vignette, No Dark Edges, No Motion Blur, No
     * depth of field and No lens flare (ps5-mvfg's built-in five since his TEST 5X), each 0..1 but Ultrawide 0..2 and
     * Dismemberment 0..3; weather 3 is VI-Patch's Weather fix Classic */
    EXPECT(NG_DEF_vi_no_vignette == 1 && NG_DEF_vi_no_dark_edges == 1 && NG_DEF_vi_no_motion_blur == 1 &&
           NG_DEF_vi_no_dof == 1 && NG_DEF_vi_no_lens_flare == 1);
    EXPECT(NG_DEF_vi_no_bloom == 0 && NG_DEF_vi_ultrawide == 0 && NG_DEF_vi_dismember == 0 &&
           ng_cfg_set(&cfg, "vi_ultrawide", 12, "2", 1) == 0 && ng_cfg_set(&cfg, "vi_ultrawide", 12, "3", 1) == -3 &&
           ng_cfg_set(&cfg, "vi_dismember", 12, "3", 1) == 0 && ng_cfg_set(&cfg, "vi_dismember", 12, "4", 1) == -3 &&
           ng_cfg_set(&cfg, "vi_no_bloom", 11, "2", 1) == -3 && ng_cfg_set(&cfg, "weather", 7, "3", 1) == 0 &&
           ng_cfg_set(&cfg, "weather", 7, "4", 1) == -3);
    cfg.vi_ultrawide = cfg.vi_dismember = cfg.weather = 0;
    /* limit_back: the game's frame limit back on a start without 120 Hz, a trial set in settings.txt, off by default
     * (N of the game's frame step is not in the dump) */
    EXPECT(NG_DEF_limit_back == 0 && ng_cfg_set(&cfg, "limit_back", 10, "1", 1) == 0 && NG_SW(&cfg, limit_back) == 1 &&
           ng_cfg_set(&cfg, "limit_back", 10, "2", 1) == -3);
    cfg.limit_back = 0;
    /* mode_now: a Frame Rates change while the game runs at once, a trial set in settings.txt, off by default (every
     * change waits for the next game start, as before) */
    EXPECT(NG_DEF_mode_now == 0 && cfg.mode_now == 0 && ng_cfg_set(&cfg, "mode_now", 8, "1", 1) == 0 &&
           NG_SW(&cfg, mode_now) == 1 && ng_cfg_set(&cfg, "mode_now", 8, "2", 1) == -3 && NG_SW(&cfg, mode_now) == 1);
    cfg.mode_now = 0;
    /* pair_drop: ps5-mvfg's queued-pair drop, a trial set in settings.txt in every build, off by default (NG's reading of
     * the flip queue is taken at another moment than his: core/show.c) */
    EXPECT(NG_DEF_pair_drop == 0 && ng_cfg_set(&cfg, "pair_drop", 9, "1", 1) == 0 && NG_SW(&cfg, pair_drop) == 1 &&
           ng_cfg_set(&cfg, "pair_drop", 9, "2", 1) == -3);
    cfg.pair_drop = 0;
    /* scene changes: 0 REAL (default), 1 BLEND, 2 MIXED */
    EXPECT(NG_DEF_scenes == 0 && ng_cfg_set(&cfg, "scenes", 6, "2", 1) == 0 && cfg.scenes == 2 &&
           ng_cfg_set(&cfg, "scenes", 6, "3", 1) == -3 && cfg.scenes == 2);
    /* the game's UI layer (core/ui.c): ui_masks a user setting (0 must turn the layer's reads off in every build), hud */
    EXPECT(NG_DEF_ui_masks == 1 && NG_DEF_hud == 0 && ng_cfg_set(&cfg, "ui_masks", 8, "0", 1) == 0 && cfg.ui_masks == 0 &&
           NG_SW(&cfg, ui_masks) == 0 && ng_cfg_set(&cfg, "hud", 3, "3", 1) == -3);
    /* pan_fix and fsr3_cost (pic1-review): settable in every build until the console proves them. Defaults: pan_fix
     * 2, 8 and 64 (the dilation's ring), fsr3_cost the table flush (2) only */
    EXPECT(NG_DEF_pan_fix == 10 && NG_DEF_fsr3_cost == 2);
    EXPECT(ng_cfg_set(&cfg, "pan_fix", 7, "0", 1) == 0 && NG_SW(&cfg, pan_fix) == 0 &&
           ng_cfg_set(&cfg, "pan_fix", 7, "127", 3) == 0 && NG_SW(&cfg, pan_fix) == 127 &&
           ng_cfg_set(&cfg, "pan_fix", 7, "128", 3) == -3);
    /* same_place and hold_fix: MOTION's rules where NG and ps5-mvfg differ, settable in every build for a console A/B.
     * same_place 0 (the two same-place rules nowhere, as 1.0.0-beta1) to 2; hold_fix bits 1, 2, 4 (ps5-mvfg's
     * holdalways), 8, 16 and 32; 1 and 8 are the default (dev issue #7), the others off as on ps5-mvfg's main (16 and
     * 32: NG's own, off until a console A/B) */
    EXPECT(NG_DEF_same_place == 0 && NG_DEF_hold_fix == 9);
    EXPECT(ng_cfg_set(&cfg, "same_place", 10, "2", 1) == 0 && NG_SW(&cfg, same_place) == 2 &&
           ng_cfg_set(&cfg, "same_place", 10, "3", 1) == -3 && NG_SW(&cfg, same_place) == 2 &&
           ng_cfg_set(&cfg, "hold_fix", 8, "63", 2) == 0 && NG_SW(&cfg, hold_fix) == 63 &&
           ng_cfg_set(&cfg, "hold_fix", 8, "64", 2) == -3 && NG_SW(&cfg, hold_fix) == 63);
    /* hud_fix: MOTION's HUD rules (shaders/common/ng_hud.glsl), settable in every build, bits 2, 4, 8 (ps5-mvfg's
     * nearhudskip, the undo of his TEST 5Y) and 16 (the compass held by its box with 10-bit frames); bit 1 not used,
     * still taken (a value from the earlier trial stays valid; inject_test: 3 does what 2 does). Default 4: ps5-mvfg's
     * element boxes with 10-bit frames, his default there (mvfg.inc g_fg_hud_extra); 2, 8 and 16 off */
    EXPECT(NG_DEF_hud_fix == 4 && ng_cfg_set(&cfg, "hud_fix", 7, "31", 2) == 0 && NG_SW(&cfg, hud_fix) == 31 &&
           ng_cfg_set(&cfg, "hud_fix", 7, "32", 2) == -3 && NG_SW(&cfg, hud_fix) == 31);
    cfg.hud_fix = NG_DEF_hud_fix;
    EXPECT(ng_cfg_set(&cfg, "fsr3_cost", 9, "0", 1) == 0 && NG_SW(&cfg, fsr3_cost) == 0 &&
           ng_cfg_set(&cfg, "fsr3_cost", 9, "7", 1) == 0 && NG_SW(&cfg, fsr3_cost) == 7 &&
           ng_cfg_set(&cfg, "fsr3_cost", 9, "8", 1) == -3);
    /* auto_launch (ps5-mvfg's Auto-launch OFF) and debugger_wait (its DBG_WAIT_S): settable in every build */
    EXPECT(NG_DEF_auto_launch == 1 && ng_cfg_set(&cfg, "auto_launch", 11, "0", 1) == 0 && NG_SW(&cfg, auto_launch) == 0 &&
           ng_cfg_set(&cfg, "auto_launch", 11, "2", 1) == -3);
    EXPECT(NG_DEF_debugger_wait == 25 && ng_cfg_set(&cfg, "debugger_wait", 13, "0", 1) == 0 && NG_SW(&cfg, debugger_wait) == 0 &&
           ng_cfg_set(&cfg, "debugger_wait", 13, "121", 3) == -3);
    /* mode 3, Unlocked (ps5-mvfg's UNLOCKED): the frame limit lifted, no 120 Hz asked for; 1 and 2 both, 0 neither */
    EXPECT(ng_cfg_set(&cfg, "mode", 4, "3", 1) == 0 && NG_SW(&cfg, mode) == 3 && ng_cfg_set(&cfg, "mode", 4, "4", 1) == -3);
    EXPECT(ng_mode_lifts(3) && !ng_mode_asks_120hz(3) && ng_mode_lifts(1) && ng_mode_asks_120hz(1) && ng_mode_lifts(2) &&
           ng_mode_asks_120hz(2) && !ng_mode_lifts(0) && !ng_mode_asks_120hz(0));
    /* intro_style: the start's logo as the pink outline (0) or the sunset (1, the default: the owner chose it); a
     * USER switch in every build, CPU side only (the shader block above is as before), no menu row */
    EXPECT(NG_DEF_intro_style == 1 && ng_cfg_set(&cfg, "intro_style", 11, "1", 1) == 0 && NG_SW(&cfg, intro_style) == 1 &&
           ng_cfg_set(&cfg, "intro_style", 11, "2", 1) == -3 && NG_SW(&cfg, intro_style) == 1);
    cfg.intro_style = 0;
    /* render (ps5-mvfg's launch render size): 0 as shipped, NN/60 of 4K up to 40 */
    EXPECT(NG_DEF_render == 0 && ng_cfg_set(&cfg, "render", 6, "35", 2) == 0 && NG_SW(&cfg, render) == 35 &&
           ng_cfg_set(&cfg, "render", 6, "41", 2) == -3);
    /* a player's XML entry on or off (ps5-mvfg's xml-<id>): xml_<8 hex>=0 or 1, read by the loader, not skipped */
    {
        const char *xml = "xml_0c65f701=1\n"
                          "xml_0C65F702 = 0 # off\n"
                          "xml_0c65f701=0\n"   /* the last line of an id wins */
                          "xml_0c65f70=1\n"    /* 7 digits: no such line */
                          "xml_0c65f70g=1\n"   /* not hex */
                          "xml_0c65f703=2\n"   /* neither 0 nor 1 */
                          "queue=3\n";
        ng_cfg_defaults(&cfg);
        EXPECT(ng_cfg_parse(&cfg, xml, (unsigned)strlen(xml)) == 3 && cfg.queue == 3);
        uint32_t id[4];
        uint8_t on[4];
        EXPECT(ng_cfg_xml_choices(xml, (unsigned)strlen(xml), id, on, 4) == 2);
        EXPECT(id[0] == 0x0c65f701u && on[0] == 0 && id[1] == 0x0c65f702u && on[1] == 0);
        EXPECT(ng_cfg_xml_choices(xml, (unsigned)strlen(xml), id, on, 1) == 1 && id[0] == 0x0c65f701u);
        uint32_t one = 0;
        EXPECT(ng_cfg_xml_entry("xml_deadbeef", 12, "1", 1, &one) == 1 && one == 0xdeadbeefu);
        EXPECT(ng_cfg_xml_entry("xml_deadbeef", 12, "10", 2, &one) == -1 && ng_cfg_xml_entry("xmL_deadbeef", 12, "1", 1, &one) == -1);
    }
    /* an optional built-in patch on or off: patch_<id>=0 or 1, read by the loader, not skipped */
    {
        const char *t = "patch_vi-no-bloom=1\n"
                        "patch_vi-no-dof = 0 # off\n"
                        "patch_vi-no-bloom=0\n" /* the last line of an id wins */
                        "patch_=1\n"            /* no id */
                        "patch_vi-No-Dof=1\n"   /* not lower case */
                        "patch_vi-no-dof=2\n"   /* neither 0 nor 1 */
                        "patch_vi-x=1\n"
                        "sharpen=40\n";
        ng_cfg_defaults(&cfg);
        EXPECT(ng_cfg_parse(&cfg, t, (unsigned)strlen(t)) == 3 && cfg.sharpen == 40);
        char id[4][NG_CFG_PATCH_ID];
        uint8_t on[4];
        EXPECT(ng_cfg_patch_choices(t, (unsigned)strlen(t), id, on, 4) == 3);
        EXPECT(!strcmp(id[0], "vi-no-bloom") && on[0] == 0 && !strcmp(id[1], "vi-no-dof") && on[1] == 0);
        EXPECT(!strcmp(id[2], "vi-x") && on[2] == 1);
        EXPECT(ng_cfg_patch_choices(t, (unsigned)strlen(t), id, on, 1) == 1 && !strcmp(id[0], "vi-no-bloom"));
        const char *pid = NULL;
        unsigned pid_len = 0;
        EXPECT(ng_cfg_patch_entry("patch_closefix", 14, "1", 1, &pid, &pid_len) == 1 && pid_len == 8 && !strncmp(pid, "closefix", 8));
        char longest[6 + NG_CFG_PATCH_ID];
        memset(longest, 'a', sizeof longest);
        memcpy(longest, "patch_", 6);
        EXPECT(ng_cfg_patch_entry(longest, 6 + NG_CFG_PATCH_ID - 1, "1", 1, NULL, NULL) == 1);
        EXPECT(ng_cfg_patch_entry(longest, 6 + NG_CFG_PATCH_ID, "1", 1, NULL, NULL) == -1); /* one over */
    }
    printf("%s switch_test (%s): %u switches\n", fails ? "FAILED" : "ok",
#ifdef NG_DEBUG_BUILD
           "debug",
#else
           "release",
#endif
           ng_switch_count);
    return fails != 0;
}
