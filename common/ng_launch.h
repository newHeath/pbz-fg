/* ng_launch.h - what NG takes while the game starts, and the block that records it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A running game has about 1 MiB of direct memory left (measured, GTA VI, PS5 Pro), and the system takes new
 * scan-out buffers only when the game registers its own. So both are taken at that moment, by a small blob the
 * game's import of its register function points at (core/regstub.c). The blob needs no loader after it is in
 * place and stays for the life of the game: a game registers again (HDR, some firmwares) and NG's buffers must
 * be appended again each time.
 *
 * The block lives in the same spare data as struct ng_shared, NG_LAUNCH_OFFSET further on. L = written by the
 * loader, R = by the blob.
 */
#ifndef NG_LAUNCH_H
#define NG_LAUNCH_H

#include <stdint.h>

#define NG_LAUNCH_MAGIC  0x32484e55414c474eull /* "NGLAUNH2" */
#define NG_LAUNCH_OFFSET 0x800u
#define NG_LAUNCH_BLOCKS 6u /* blocks asked for; `display` of them become scan-out buffers: see ng_launch_shown */
#define NG_LAUNCH_SHOWN  4u /* at most */
#define NG_OUTPUT_120HZ  15u /* the request the system's output functions take for 120 Hz */
#define NG_LAUNCH_GAME_BUFFERS 8u

struct ng_launch {
    uint64_t magic;                /* L */
    uint64_t fn_register;          /* L  the system's register function */
    uint64_t fn_alloc_direct, fn_map_direct, fn_munmap, fn_release_direct; /* L */
    uint64_t direct_end;           /* L  upper search limit */
    uint64_t block_bytes;          /* L  size of each block: one scan-out buffer of the game */
    uint32_t blocks_want;          /* L  how many blocks to take, at most NG_LAUNCH_BLOCKS */
    uint32_t display_want;         /* L  how many of them to register as scan-out buffers */
    uint64_t fn_output_supported, fn_configure_output; /* L  the system's; 0 = not found */
    uint32_t hz_want;              /* L  1 = ask for 120 Hz output before the game's first registration; 2 = not asked
                                    *    though the mode asks for it: the screen offered none at the last start
                                    *    (loader/screen.c), so this start was made for 30 to 60; 0 = not asked */
    volatile uint32_t hz_asked;    /* R  1 = the question is being put, 2 = answered: hz_supported (and hz_rc with
                                    *    hz_want 1) hold the system's answers. The question is put whatever hz_want */
    volatile int32_t hz_supported; /* R  the system's answer: above 0 = this screen offers 120 Hz */
    volatile int32_t hz_rc;        /* R  the answer to the request: 0 = the output is 120 Hz now; -1 = not requested
                                    * At a Frame Rates change while the game runs (the switch mode_now) the core puts the
                                    * same question and request later (ng_launch_ask_120hz) and writes these four as the
                                    * blob does, hz_want 1 (core/show.c change_step): from then on they are that request's */

    volatile uint32_t calls;       /* R  register calls of the game seen */
    volatile uint32_t taken;       /* R  1 = the blocks were asked for (once per game) */
    volatile uint32_t blocks;      /* R  blocks held: blocks_want or 0, never some */
    volatile int32_t take_rc;      /* R  the refusal that made it 0 */
    volatile uint64_t block_at[NG_LAUNCH_BLOCKS];   /* R  addresses */
    volatile uint64_t block_phys[NG_LAUNCH_BLOCKS]; /* R */

    volatile uint32_t expanded;    /* R  1 = NG's scan-out buffers are registered now */
    volatile uint32_t expand_calls; /* R  calls that carried them */
    volatile int32_t expand_rc;    /* R  the system's answer to the last such call */
    volatile uint32_t fallback;    /* R  calls where the larger registration was refused and the game's own went */
    volatile uint32_t first_index; /* R  index of NG's first scan-out buffer */
    volatile uint32_t game_count;  /* R  the game's own buffers in that call */
    volatile uint64_t handle, set_index, start_index; /* R  of the call NG's buffers ride on */
    volatile uint64_t game_buffer[NG_LAUNCH_GAME_BUFFERS]; /* R  the game's scan-out buffers, as last registered */
    volatile uint64_t attribute[8]; /* R  the game's buffer description at that call (pixel format, size) */

    /* NG's menu block: the rows of FGNG's Settings tab past the ones in the game's image (common/ng_gametab.h). Taken
     * with NG's blocks at the game's first register call, never given back: the game's menu may show its rows until
     * the game ends. These fields are after every older one: a game started by an older NG reads 0 here (its loader
     * wrote the block before them only, into a spare block it found all zero) */
    uint64_t menu_bytes;           /* L  its size; 0 = not asked (written by loader/gametab.c in the launch stop, and
                                    *    only when NG takes its blocks at this start) */
    volatile uint64_t menu_at;     /* R  its address, 0 = not taken */
    volatile uint64_t menu_phys;   /* R */
    volatile int32_t menu_rc;      /* R  0 = taken; else the system's refusal, or 1 = not asked for: NG's own blocks
                                    *    were not taken (they come first) */
    volatile uint32_t menu_taken;  /* R  1 = decided (once per game): menu_at or menu_rc holds the answer */
};

/* What the setting `mode` asks of the launch (loader/inject.c). The game's frame limit is lifted in every mode above
 * 30 FPS and in Unlocked (3; ps5-mvfg's UNLOCKED: his fps-unlock, no added frames). 120 Hz output is asked only in the
 * two modes that add frames at 120 (his patch-120hz with 40 -> 120 and 60 -> 120; UNLOCKED asks for none) */
static inline int ng_mode_lifts(int mode)
{
    return mode >= 1 && mode <= 3;
}
static inline int ng_mode_asks_120hz(int mode)
{
    return mode == 1 || mode == 2;
}

/* The game's frame rate of a mode (the first rate of the row Frame Rates): 30, 40 or 60 FPS; 0 = none (Unlocked, or
 * not a mode) */
static inline uint32_t ng_mode_game_fps(int mode)
{
    return mode == 0 ? 30u : mode == 1 ? 40u : mode == 2 ? 60u : 0u;
}

/* The flip rate that holds the game at `fps` with Frame Generation Off (core/show.c off_flip): the game flips once a
 * frame then, so its flip rate alone is its frame rate, as the game's own 30 FPS lock is (rate 1 on a 60 Hz output).
 * Display frames a frame of the game, less one: 40 FPS on 119.88 Hz is rate 2 (25.03 ms), 30 FPS rate 3, 60 FPS rate
 * 1; 30 FPS on 59.94 Hz rate 1. Only on a steady output: the measure's two waits (core/tests.c display_measure) each
 * within 1.0 ms of the display frame `vblank` the core runs on, none refused (a screen with VRR idles slower, and a
 * frame forced to 119.88 Hz on an output that waits 60 Hz frames is not what the rate runs on: the bound of
 * loader/screen.c ng_screen_off_holds). And only where the rate gives `fps` within 2 %, with 1 to 4 display frames a
 * frame (the game's own call knows no more): not 40 FPS at 60 Hz, nothing at 100 Hz. -1 = no such rate, or not
 * measured yet */
static inline int32_t ng_off_rate(uint32_t fps, uint64_t vblank, uint64_t wait0, uint64_t wait1, int32_t rc,
                                  uint64_t tsc_hz)
{
    if (!fps || !vblank || !tsc_hz || rc != 0)
        return -1;
    const uint64_t near = tsc_hz / 1000u;
    if (wait0 + near < vblank || wait0 > vblank + near || wait1 + near < vblank || wait1 > vblank + near)
        return -1;
    const uint64_t frame = tsc_hz / fps, n = (frame + vblank / 2) / vblank;
    if (n < 1 || n > 4)
        return -1;
    const uint64_t held = n * vblank, off = held > frame ? held - frame : frame - held;
    return off * 50u <= frame ? (int32_t)n - 1 : -1;
}

/* What the screen is known to offer: 1 = 120 Hz, 0 = none, -1 = not known */
#define NG_SCREEN_UNKNOWN (-1)

/* The mode a start is made for (the launch's frame limit, 120 Hz request and patches): a mode that asks for 120 Hz on a
 * screen known to offer none (loader/screen.c, the answer of an earlier start) starts as 30 to 60 */
static inline int ng_mode_launch(int mode, int screen)
{
    return ng_mode_asks_120hz(mode) && screen == 0 ? 0 : mode;
}

/* Is the output 120 Hz at this start, by the launch block: 1 = yes (asked for and granted), 0 = no (the screen offers
 * none, the system refused the request, or the start was made for 30 to 60: hz_want 2), -1 = not known (no 120 Hz
 * asked for by NG, or no answer: the system's functions not found, the call not seen yet, an older blob) */
static inline int ng_launch_120hz(const struct ng_launch *l)
{
    if (!l || l->magic != NG_LAUNCH_MAGIC || l->hz_want == 0)
        return -1;
    if (l->hz_want == 2)
        return 0;
    if (l->hz_asked != 2)
        return -1;
    return l->hz_supported > 0 && l->hz_rc == 0;
}

/* The mode this start of the game runs by the launch's answer alone: a mode that asks for 120 Hz runs as 30 to 60 (0)
 * when the output is known not to be 120 Hz. With the switch limit_back the loader puts the game's frame limit back by
 * it (loader/inject.c), in the launch stop, before the core can measure the display; the core and status.txt decide by
 * ng_mode_run_why below, which adds the display measure and force_120hz. The setting itself stays as the player set it */
static inline int ng_mode_run(int mode, const struct ng_launch *l)
{
    return ng_mode_asks_120hz(mode) && ng_launch_120hz(l) == 0 ? 0 : mode;
}

/* What the core measured of the display at this start (core/tests.c, `vblank` ticks a display frame): 1 = 120 Hz (115 to
 * 125 Hz, as ps5-mvfg's: a frame under 8.7 ms; core/show.c show_rate holds 30 to 60's flips 2 vblanks by it), 0 = not
 * 120 Hz (a frame of 10 ms or more, the core's old test), -1 = not measured yet, or between the two */
static inline int ng_display_120hz(uint64_t vblank, uint64_t tsc_hz)
{
    if (!vblank || !tsc_hz)
        return -1;
    if (vblank * 115 < tsc_hz && vblank * 125 > tsc_hz)
        return 1;
    return vblank * 100 >= tsc_hz ? 0 : -1;
}

/* 40 to 120 adds two frames to each frame of the game only while the display frame the core runs on (`vblank`: the
 * measure, or 119.88 Hz once force_120hz=2, the VRR rule or the flip check took it) is under 10 ms; else one
 * (core/show.c show). status.txt added_why= (loader/screen.c ng_screen_added) words a start held at one by the same rule */
static inline int ng_display_adds_two(uint64_t vblank, uint64_t tsc_hz)
{
    return tsc_hz && vblank && vblank * 100 < tsc_hz;
}

/* A display frame at 119.88 Hz in ticks: what the core runs on where 120 Hz is taken in place of its measure
 * (ng_display_taken, ng_display_vrr; core/show.c flip_check_take) */
static inline uint64_t ng_vblank_119hz(uint64_t tsc_hz)
{
    return tsc_hz * 1000u / 119880u;
}

/* The display measure as a "no" from the system may be overruled by it (ng_mode_run_why): 120 Hz (1) only when both
 * waits of the measure were answered (`rc` 0) and each one alone is 120 Hz. A refused wait returns at once, so one
 * refused and one full 60 Hz frame average 8.34 ms; such a measure is -1 here (neither), never 1. A measure of 10 ms or
 * more stays 0, so the case with no answer decides as with ng_display_120hz */
static inline int ng_display_120hz_sure(uint64_t measured, uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz)
{
    const int at = ng_display_120hz(measured, tsc_hz);
    if (at == 1 && (rc != 0 || ng_display_120hz(wait0, tsc_hz) != 1 || ng_display_120hz(wait1, tsc_hz) != 1))
        return -1;
    return at;
}

/* Why a start runs the mode it runs (ng_mode_run_why). The case is decided there alone: the core (core/core.h
 * mode_run), status.txt's mode_run= and output_decision= and the player's notification (loader/screen.c) take it from
 * there and only word it */
enum ng_run_why {
    NG_RUN_AS_SET,      /* the mode as set: it asks for no 120 Hz output */
    NG_RUN_MADE_FOR_60, /* 30 to 60: the start was made for it (hz_want 2: no 120 Hz at the last start) */
    NG_RUN_GRANTED,     /* the mode as set: the system granted 120 Hz (the answer wins over a display measured slow) */
    NG_RUN_LIMIT_BACK,  /* 30 to 60: the loader put the game's frame limit back after a "no" (the switch limit_back) */
    NG_RUN_FORCED,      /* the mode as set by force_120hz=2, where the answer or the measure gives 30 to 60 without it */
    NG_RUN_NO_MEASURED, /* the mode as set: the system said no, the display measures 120 Hz (force_120hz=1) */
    NG_RUN_NO,          /* 30 to 60: the system said no (none offered, the question failed, or the request refused) */
    NG_RUN_NONE_SLOW,   /* 30 to 60: no answer, and the display measures a frame of 10 ms or more */
    NG_RUN_NONE,        /* the mode as set: no answer, and the display not measured slow */
};

/* The mode this start runs by everything known, and why (`*why`, may be NULL): the launch's answer (ng_launch_120hz),
 * the display as the core measured it (ng_display_120hz_sure: `measured`), the switch force_120hz at the start
 * (`force`) and whether the game's frame limit stayed lifted (`limit_kept`: 0 only when the loader put it back after a
 * "no", struct ng_launch_result limit_back > 0).
 *   - force 0 is the rule from before force_120hz, exactly: ng_mode_run (a "no" gives 30 to 60), and with no answer a
 *     display measured at 10 ms a frame or more gives 30 to 60;
 *   - force 1 (the default) adds one case: a "no" at a start made for the mode with the frame limit lifted, and a
 *     display that measures 120 Hz with both waits answered and each 120 Hz alone, runs the mode as set: the output is
 *     120 Hz all the same (it was before NG asked, or the request took though its answer said no). ps5-mvfg decides
 *     his added frames by the measured display alone and only logs ConfigureOutput's answer (m3b3/menu.inc
 *     menu_hz_apply, loop_label_inline.inc measure_refresh);
 *   - force 2 (a console trial) runs the mode as set whatever the answer and the measure, except at a start made for
 *     30 to 60 and with the frame limit put back, so the loader's frame limit and the core's added frames agree */
static inline int ng_mode_run_why(int mode, const struct ng_launch *l, int measured, int force, int limit_kept, int *why)
{
    const int answer = ng_launch_120hz(l);
    int w;
    if (!ng_mode_asks_120hz(mode))
        w = NG_RUN_AS_SET;
    else if (answer == 0 && l->hz_want == 2)
        w = NG_RUN_MADE_FOR_60;
    else if (answer == 1)
        w = NG_RUN_GRANTED;
    else if (!limit_kept)
        w = NG_RUN_LIMIT_BACK;
    else if (answer == 0)
        w = force >= 2 ? NG_RUN_FORCED : force == 1 && measured == 1 ? NG_RUN_NO_MEASURED : NG_RUN_NO;
    else
        w = measured != 0 ? NG_RUN_NONE : force >= 2 ? NG_RUN_FORCED : NG_RUN_NONE_SLOW;
    if (why)
        *why = w;
    return w == NG_RUN_MADE_FOR_60 || w == NG_RUN_LIMIT_BACK || w == NG_RUN_NO || w == NG_RUN_NONE_SLOW ? 0 : mode;
}

/* The mode this start runs (ng_mode_run_why without the why): core/core.h mode_run and loader/screen.c ng_screen_mode
 * both decide by it, so the core and status.txt agree */
static inline int ng_mode_run_at(int mode, const struct ng_launch *l, int measured, int force, int limit_kept)
{
    return ng_mode_run_why(mode, l, measured, force, limit_kept, (int *)0); /* no NULL: core/regstub.c is built freestanding without <stddef.h> */
}

/* 1 = the mode this start runs waits for the core's display measure: the system said no at a start made for the mode
 * (hz_want 1), the frame limit stayed lifted and force_120hz is 1, so a display measured at 120 Hz still gives the mode
 * (NG_RUN_NO_MEASURED). Until the measure, or until it will not come (ng_display_measure_gone), the banner
 * NG_BANNER_NO_120HZ (core/text.c), the player's notification and the "no" in state/screen.txt (loader/main.c) wait.
 * With force_120hz 0 or 2 nothing waits */
static inline int ng_mode_run_waits(int mode, const struct ng_launch *l, int force, int limit_kept)
{
    return ng_mode_asks_120hz(mode) && ng_launch_120hz(l) == 0 && l->hz_want == 1 && limit_kept && force == 1;
}

/* The VRR rule (force_120hz=1, the default): 1 = the display measure of a start that runs a 120 Hz mode (`run`) on a
 * granted 120 Hz output (ng_launch_120hz 1) shows a screen with a variable refresh rate (VRR), and the core runs on
 * 119.88 Hz in the measure's place (ng_display_taken): both waits were answered (`rc` 0), one of them alone is a 120 Hz
 * frame (ng_display_120hz 1) and the other is 10 ms or more, or both are at the screen's lowest rate (the second
 * shape, below). Such a screen refreshes at 120 Hz while flips come and at its lowest rate while none do (about 20.9
 * ms); NG measures in the game's flip call, so a flip of the game's that still waits goes up in one wait and the
 * screen idles in the other (a PS5 Pro with VRR on, 120 Hz granted: waits of 8.319 and 20.884 ms, whose mean of
 * 14.60 ms gave 40 to 120 one added frame for the whole start). An output at a
 * fixed 60 Hz ends each wait at one of its vblanks, 16.68 ms apart, so one of its waits is a 120 Hz frame only with a
 * fault of about 8 ms: the first wait (the one to the next vblank, not timed) returned at once, or the thread woke that
 * late from it, and then the other wait is a 60 Hz frame; or the thread woke that late from the first timed wait, and
 * then the two waits are two 60 Hz frames together. The rule takes neither (ng_display_60hz_frame, the band status.txt
 * calls an output at 60 Hz), so an output at 60 Hz needs two such faults in one measure to run at 119.88 Hz; the VRR
 * screen's waits, 20.884 ms and 29.20 ms together, are neither. On an output at a fixed 120 Hz the rule takes the rate
 * it has, except where a wait missed a vblank (8.34 and 16.68 ms), which the flip check decides as before. The second
 * shape is both waits at the screen's lowest rate (ng_display_waits_idle below), where no flip of the game's waited
 * during the measure. ng_display_waits_vrr and ng_display_waits_idle are the parts of the waits alone (loader/screen.c
 * words with them what force_120hz=1 would take); where neither shape is there the flip check decides
 * (ng_display_check) */
static inline int ng_display_60hz_frame(uint64_t frame, uint64_t tsc_hz)
{
    return tsc_hz && frame * 1000u >= tsc_hz * 16u && frame * 2000u <= tsc_hz * 35u; /* 16.0 to 17.5 ms */
}
static inline int ng_display_waits_vrr(uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz)
{
    const int a = ng_display_120hz(wait0, tsc_hz), b = ng_display_120hz(wait1, tsc_hz);
    const uint64_t slow = a == 1 ? wait1 : wait0;
    return rc == 0 && ((a == 1 && b == 0) || (a == 0 && b == 1)) && !ng_display_60hz_frame(slow, tsc_hz) &&
           !ng_display_60hz_frame((wait0 + wait1) / 2, tsc_hz);
}

/* A display frame at the lowest rate of a PS5's screen with VRR while nothing flips: 20.6 to 21.2 ms. Seen 20.873 ms
 * (ps5-mvfg's driver, driver/ps5vk_wsi.c 133r57e, one PS5 Pro) and 20.867 to 20.896 ms (six starts of NG on another PS5
 * Pro and screen), so the rate is the console's, about 47.9 Hz; the band is 1.5 % about it, ps5-mvfg's refresh_known
 * margin. No output at a fixed rate a PS5 game runs at ends a wait there: 59.94 and 60 Hz give 16.68 ms and its
 * multiples, 119.88 and 120 Hz 8.34 ms and its multiples, 50 and 100 Hz 20.0 ms (0.6 ms under the band) */
static inline int ng_display_vrr_idle(uint64_t frame, uint64_t tsc_hz)
{
    return tsc_hz && frame * 10000u >= tsc_hz * 206u && frame * 10000u <= tsc_hz * 212u;
}

/* The VRR rule's second shape: both waits answered (`rc` 0) and each at the lowest rate of a screen with VRR
 * (ng_display_vrr_idle), as when no flip of the game's waited while the core measured (a PS5 Pro with VRR on, 120 Hz
 * granted: 2 starts of 5 in ps5-mvfg's driver, about 20.9 ms each). With the grant, this shape is the screen's own: an
 * output at a fixed 60 Hz gives it only with two faults in one measure (the thread woke about 4.2 ms late from one wait
 * and about 8.4 ms late from the next: together 2.5 of its frames), and one at a fixed 120 Hz gives it with a late
 * wake, where 119.88 Hz is its rate anyway. A wait of 20.0 ms (an output at 50 Hz) is not taken. What the waits cannot
 * tell is the mode of a screen with VRR: one at 60 Hz would idle at the same rate. The rule takes the system's grant
 * for that, as NG_RUN_GRANTED does for the mode: no grant that left the output at 60 Hz has been seen (ps5-mvfg's
 * driver found the slow vblanks of an accepted 119.88 Hz to be a screen with VRR each time, and NG's starts read the
 * system's refresh id 13, 119.88 Hz, at every such measure: status.txt output_status=). Before this shape the flip
 * check decided these starts, and with one frame added it cannot pass on such a screen (ng_display_check) */
static inline int ng_display_waits_idle(uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz)
{
    return rc == 0 && ng_display_vrr_idle(wait0, tsc_hz) && ng_display_vrr_idle(wait1, tsc_hz);
}
static inline int ng_display_vrr(uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz, const struct ng_launch *l,
                                 int run, int force)
{
    return force == 1 && ng_mode_asks_120hz(run) && ng_launch_120hz(l) == 1 &&
           (ng_display_waits_vrr(wait0, wait1, rc, tsc_hz) || ng_display_waits_idle(wait0, wait1, rc, tsc_hz));
}

/* The display measure taken again (core/tests.c display_measures): 1 = a start whose measure the VRR rule could take
 * (force_120hz=1, a 120 Hz mode on a granted 120 Hz output) gave two answered waits the rule did not take, so the core
 * measures anew, up to NG_VRR_MEASURES measures in all, each judged alone by the rule as it is (no band of it is wider
 * for this). Two waits are little to tell a screen with VRR by. A base PS5 (FW 13.60, 2026-12-19) measured 20.375 and
 * 20.863 ms on a screen with VRR: the first wait 0.2 ms short of the band, 0.5 ms short of the screen's lowest rate (a
 * flip the GPU was still on went up then, or the thread woke that late from the wait before it; with the GPU busy, as
 * at a render size of 2560 x 1440 with a heavy generator, a flip can end a wait at any time from a 120 Hz frame to the
 * lowest rate). Neither shape was there, the flip check passed, and the whole game put its flips up as on an output at
 * a fixed 120 Hz: 344 of its 2155 frames took 1.5 times the mode's frame time or more, where its three other starts
 * (waits of 8.313 and 20.860, 20.822 and 20.849, 20.853 and 20.867 ms) ran the pacer. And a start whose two waits each
 * ended at a flip of the game's that still waited (two 120 Hz frames: a PS5 Pro, 2026-12-12, 3 starts of 4) has none
 * left to wait at the next measure. The core measures inside the game's flip call, so no new flip comes meanwhile: a
 * screen with VRR idles through the next measure, and an output at a fixed rate gives its own frame again. A flip
 * ends one wait only, and those four starts had at most one flip waiting before the measure (status.txt
 * queue_before=) beside the one the call is for: two measures at most lose a wait to a flip, the third has both its
 * waits idle. A wait the system refused (`rc`) is not asked again */
#define NG_VRR_MEASURES 3u
static inline int ng_display_again(uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz, const struct ng_launch *l,
                                   int run, int force)
{
    return force == 1 && ng_mode_asks_120hz(run) && ng_launch_120hz(l) == 1 && rc == 0 && tsc_hz != 0 &&
           !ng_display_vrr(wait0, wait1, rc, tsc_hz, l, run, force);
}

/* The display frame the core runs on at the measure (core/tests.c): the measure (`measured`, the mean of its waits
 * `wait0` and `wait1`, `rc` the last refusal of a wait), or 119.88 Hz in its place, only while the start runs a 120 Hz
 * mode (`run`): with force_120hz=1 by the VRR rule (ng_display_vrr), with force_120hz=2 when the measure says not 120
 * Hz (a frame of 10 ms or more). force_120hz=1 takes nothing else here: where the bare vblanks of a granted 120 Hz came
 * slow and neither wait is a 120 Hz frame, it times the game's flips (ng_display_check) */
static inline uint64_t ng_display_taken(uint64_t measured, uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz,
                                        const struct ng_launch *l, int run, int force)
{
    if (ng_display_vrr(wait0, wait1, rc, tsc_hz, l, run, force))
        return ng_vblank_119hz(tsc_hz);
    if (force < 2 || !ng_mode_asks_120hz(run) || ng_display_120hz(measured, tsc_hz) != 0)
        return measured;
    return ng_vblank_119hz(tsc_hz);
}

/* The system's question "does the screen offer 120 Hz" and, with hz_want 1 and a "yes", its 120 Hz request, on the
 * display `handle`, answers into the block (hz_asked 1 while it runs, then 2). One sequence for the two callers: the blob
 * before the game's first registration (core/regstub.c, built freestanding: inlined, no call of its own) and the core at
 * a Frame Rates change while the game runs (core/show.c change_step). The caller checks that both functions were found */
typedef int32_t (*ng_output_fn)(int32_t, uint32_t, const void *, const void *, const void *);

/* The system's question alone: above 0 = the screen on `handle` offers 120 Hz output, 0 = none, below 0 = an error code
 * (no answer about the screen). Also the core's question while the game runs (core/show.c hz_ask_step), which writes
 * nothing of the launch block. The caller checks that fn_output_supported was found */
static inline __attribute__((always_inline)) int32_t ng_launch_offers_120hz(const struct ng_launch *l, uint64_t handle)
{
    return ((ng_output_fn)l->fn_output_supported)((int32_t)handle, NG_OUTPUT_120HZ, 0, 0, 0);
}

static inline __attribute__((always_inline)) void ng_launch_ask_120hz(struct ng_launch *l, uint64_t handle)
{
    l->hz_asked = 1;
    l->hz_rc = -1;
    l->hz_supported = ng_launch_offers_120hz(l, handle);
    if (l->hz_supported > 0 && l->hz_want == 1)
        l->hz_rc = ((ng_output_fn)l->fn_configure_output)((int32_t)handle, NG_OUTPUT_120HZ, 0, 0, 0);
    l->hz_asked = 2;
}

/* A Frame Rates change while the game runs to a 120 Hz mode (core/show.c change_step, loader/screen.c
 * ng_change_answer, both by this one rule), once the core put the system's question again: 1 = the game's frame limit
 * comes back (the loader puts it back; the start runs as 30 to 60, NG_RUN_LIMIT_BACK), as a start made for that mode
 * now would leave it: the system's "no" (ng_mode_run) with the switch limit_back (`back_on`, the start's; the launch's
 * rule, loader/inject.c), or a screen that offers none, for which the next start is made for 30 to 60 (ng_mode_launch;
 * not with force_120hz=2, which takes no "no" from the last start: loader/screen.c ng_screen_launch_known). 0 = it
 * stays lifted, or is lifted where the start runs the mode */
static inline int ng_mode_change_back(int mode, const struct ng_launch *l, int force, int back_on)
{
    return ng_mode_asks_120hz(mode) && ng_mode_run(mode, l) == 0 && (back_on || (l->hz_supported <= 0 && force < 2));
}

/* sceAgcDcbSetFlip's flip mode "at the next vblank" (ps5-mvfg's PS5VK_FLIP_MODE, driver/ps5vk_queue.c; his flip check
 * flips with it, driver/ps5vk_wsi.c PS5VK_OUTPUT_FLIP_MODE). NG's added frames flip with the game's own mode, which NG
 * does not choose; the flip check (core/show.c flip_check_look) times flips only while the game's are in this mode: a
 * flip at the next horizontal sync or at once may go up sooner than the output refreshes */
#define NG_FLIP_MODE_VSYNC 1u

/* 1 = the core times the game's flips to see whether the output is 120 Hz (core/show.c flip_check_look): force_120hz=1,
 * the start runs a 120 Hz mode, the system granted 120 Hz, the bare vblanks of the measure came 10 ms or more apart,
 * and the VRR rule did not take 119.88 Hz (ng_display_vrr: neither wait alone is a 120 Hz frame and they are not both
 * at the lowest rate of a screen with VRR, a wait was refused, or the waits are as an output at 60 Hz gives them with a
 * fault: ng_display_waits_vrr, ng_display_waits_idle).
 * ps5-mvfg's driver (driver/ps5vk_wsi.c 133r57e): a display with a variable refresh rate idles at its lowest rate
 * while nothing flips (a PS5 Pro, a vblank every 20.873 ms right after 119.88 Hz was accepted, 2 starts of 5), so bare
 * vblanks slower than 120 Hz do not say that the mode failed; flips do, as VideoOut takes a flip in the mode
 * NG_FLIP_MODE_VSYNC at the next refresh the mode allows: 8.342 ms after the one before at 119.88 Hz, 16.683 ms at 59.94
 * Hz. NG's measure is taken in the game's flip call, so nothing flips during it. The check cannot undo a slow measure
 * on a screen with VRR: NG's runs span a whole frame of the game's (ng_flip_run), two flips with one frame added, so a
 * run comes to 12.5 ms a flip only at 40 FPS or more, and the time grid (pace_grid), fitted to those flips at two
 * display frames (16.68 ms), holds the game at 30 FPS (a PS5 Pro with VRR on: 3848 runs, the shortest 13.4 ms). So
 * the VRR rule decides without the check the starts whose measure caught a 120 Hz frame and those whose waits are both
 * at the screen's lowest rate; the check is left with slow waits of no known shape (two 60 Hz frames, a wait between
 * 8.7 and 10 ms, a slow wait outside the lowest rate's band, a refusal) */
static inline int ng_display_check(uint64_t measured, uint64_t wait0, uint64_t wait1, int32_t rc, uint64_t tsc_hz,
                                   const struct ng_launch *l, int run, int force)
{
    return force == 1 && ng_mode_asks_120hz(run) && ng_launch_120hz(l) == 1 && ng_display_120hz(measured, tsc_hz) == 0 &&
           !ng_display_vrr(wait0, wait1, rc, tsc_hz, l, run, force);
}

/* A time of the flip status (`at`) that is one of the processor's clock as read `now`: not later, and not more than a
 * second old (core/show.c grid_measure, ng_flip_run) */
static inline int ng_flip_time_ok(uint64_t at, uint64_t now, uint64_t tsc_hz)
{
    return at <= now && now - at <= tsc_hz;
}

/* The flip check's runs (core/show.c flip_check_look), one read of the flip status at a time: `count` flips shown so
 * far, the last of them at `at`, read at `now`. A run goes from the anchor's last flip to the last flip now; the anchor
 * stays over a read with one flip more, so every run has two flips or more. Returns the run's ticks a flip, 0 when no
 * run ends at this read. A time that is not the processor's clock (ng_flip_time_ok) or a count that went back starts
 * again. A flip that waited for the game or the GPU only makes a run longer */
struct ng_flip_anchor {
    uint64_t count, at; /* count 0 = none yet */
};
static inline uint64_t ng_flip_run(struct ng_flip_anchor *a, uint64_t count, uint64_t at, uint64_t now, uint64_t tsc_hz)
{
    if (!ng_flip_time_ok(at, now, tsc_hz)) {
        a->count = 0;
        return 0;
    }
    const uint64_t period = a->count && count >= a->count + 2 && at > a->at ? (at - a->at) / (count - a->count) : 0;
    if (!a->count || count < a->count || count >= a->count + 2)
        a->count = count, a->at = at;
    return period;
}

/* A run of flips in the mode NG_FLIP_MODE_VSYNC (ng_flip_run): its time a flip (`period` ticks) is 120 Hz output when
 * at the limit or under: 12.5 ms, his PS5VK_OUTPUT_HIGH_REFRESH_LIMIT_NS, halfway between the two rates; 15.0 ms with
 * `wide` (the trial switch flip_wide). No flip in that mode goes up sooner after the one before than the output
 * refreshes, so on a 60 Hz output no such run comes under 16.68 ms a flip. His check flips one buffer a vblank, back to
 * back; NG reads the flip status once a frame of the game, so its runs also hold the wait for the game's next frame */
static inline uint32_t ng_flip_limit_us(int wide)
{
    return wide ? 15000u : 12500u;
}
static inline int ng_flip_period_120hz(uint64_t period, uint64_t tsc_hz, int wide)
{
    return period && tsc_hz && period * 1000000u <= tsc_hz * ng_flip_limit_us(wide);
}

/* first_twice 1 (switches.def, core/show.c): 1 = this frame of the game gets its first added frame flipped twice.
 * `own`: the game's own time for the frame, from NG's release of the frame before to this flip's entry, without NG's
 * waits; `flips`: the flips of a frame without the copy (the added frames and the game's own); `hold`: the display
 * frames each flip is up; `vblank`: a display frame; all times in the same ticks. `waited`: this frame was held at the
 * flip queue (core/show.c, the hold `queue`): flips are piled up behind the screen already.
 * The copy is one flip more, and on a fixed output every flip takes a display frame of its own. So it is made only
 * where the game's frame has that display frame to spare: its own time is (flips + 1) flips' worth or more. Below
 * that (the old rule made it from 1.1 x the mode's frame time) the copies are more flips than the display has frames:
 * they pile up, the hold on the flip queue slows the game, and its own time, which leaves that hold out, still reads
 * slow, so they never stop (a PS5 Pro, 60 to 120, the game at 50.7 FPS on its own: 43 FPS with the copies).
 * A frame that waited at the flip queue gets none either: the pile goes down by that flip */
static inline int ng_first_twice(uint64_t own, uint32_t flips, uint32_t hold, uint64_t vblank, int waited)
{
    return own && vblank && flips && hold && !waited && own >= (uint64_t)(flips + 1) * hold * vblank;
}

/* The flip check takes 120 Hz once this many runs came at the limit or under (ng_flip_period_120hz), counted over the
 * stage, not in a row. With vsync flips no such run comes from a 60 Hz output at all; the count only keeps one time
 * stamp read wrong from deciding alone */
#define NG_FLIP_CHECK_RUNS 2u

/* NG's scan-out buffer i is block: 0, 1, 4, 5. Blocks 2 and 3 stay plain memory (tests, captures, POST's copy) */
static inline uint32_t ng_launch_shown(uint32_t i)
{
    return i < 2 ? i : i + 2;
}

/* how many scan-out buffers of NG's a registration carries */
static inline uint32_t ng_launch_shown_count(uint32_t display_want, uint32_t blocks)
{
    uint32_t n = display_want > NG_LAUNCH_SHOWN ? NG_LAUNCH_SHOWN : display_want;
    while (n && ng_launch_shown(n - 1) >= blocks)
        n--;
    return n;
}

/* the blob: the loader patches the address of struct ng_launch over this value */
#define NG_REGSTUB_PLACEHOLDER 0x5a5a474e3247525aull

#endif
