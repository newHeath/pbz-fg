/* inject_test.c - the real stub blob and the real core image, run on the PC against a stand-in game.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   inject_test <stub.bin> <core.img>
 *
 * The test plays three roles:
 *   the game     calls the stub once per "frame" with a command buffer, as the game calls its flip function
 *   the loader   answers the stub's hand-over (checks the sum, makes the region executable, sets go)
 *   the GPU      reads the words the core put into the command buffer, follows them through the resource table
 *                to the frame block and the image, and writes what the shader would write, then the fence
 *
 * The stand-in GPU decodes the words and descriptors by its own code (not gpu/ng_gpu_words.c), so a wrong word
 * on either side fails the test. It cannot tell whether a real console accepts the words: that is M1 on the
 * console.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../../common/ng_abi.h"
#include "../../gpu/ng_gpu.h"
#include "../../common/ng_inject.h"
#include "../../common/ng_launch.h"
#include "../../common/ng_apply.h"
#include "../../common/ng_pad.h"
#include "../../common/ng_hitch.h"
#include "../../common/ng_pace.h"
#include "../../common/ng_webqr.h"
#include "../../loader/uiscan.h"
#include <sys/uio.h>
#include <signal.h>
#include <sys/prctl.h>
#include <ucontext.h>

static int fails;
#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fails++; \
        } \
    } while (0)

/* --- the stand-in system --- */
static uint64_t game_flips, last_index;
static int copies, blends, overlays, tile_copies, tile_fault, warps, motion_passes, post_passes;
static uint64_t blend_dst; /* where the last mix went */
static int ui_masks_run, ui_checks_run, ui_huds_run, ui_motions_run; /* core/ui.c's passes */
/* the HUD check's half 1 (the element boxes' votes: 1024 x 8 threads), the UI flags (shaders/common/ng_hud.glsl) the HUD
 * check's blocks and the resolves' UI blocks carried, and the setting hud_fix the 10-bit sessions run with (its
 * default unless a session says otherwise) */
static int ui_hud1_run;
static uint32_t ui_hud_flags_or, resolve_ui_flags_or;
static int hud_fix_now = NG_DEF_hud_fix;
static int hud_now = NG_DEF_hud; /* the setting hud of those sessions */
static uint32_t ui_layer_words[8]; /* the UI layer the stand-in game names */
static int ui_check_bad;           /* 1: the stand-in GPU's self-check answers "the layer and the frame disagree" */
static int ui_check_few;           /* 1: it answers "too little UI to judge" (no point in B's opaque mask) */
static int ui_check_mode;          /* core/ui.c's unsure answers. 1: r 0.87 on its 128 points; 2: no correlation on a
                                    * dozen points; 3: the frame of one brightness at its points (a fade to black) */
/* with 10-bit buffers: self-checks asked with UI_HDR (core/ui.c), and checks whose frame was not read in the format of
 * their buffers; MOTION's 10-bit resolves with the exact masks on (their UI block), and where their buffer was */
static int ui_checks_hdr, ui_check_fmt_bad, resolve_hdr_exact;
static uint64_t resolve_hdr_ui_at;
/* the HUD check's half 0 and the masks' buffer (its binding 3): runs with UI_MASK_B in the block (2048: B's masks are
 * this frame's), where that buffer was then, and runs whose block and buffer do not fit (the flag with the 256 bytes of
 * zeros bound, or with no mask pass in that frame before it) */
static int ui_hud0_masks, ui_hud0_mask_bad, ui_mask_since_hud0;
static uint64_t ui_hud0_mask_at;
/* 10-bit buffers (core/hdr.c): the variants' runs, and POST's */
static int blends_hdr, warps_hdr, overlays_hdr, sharpens, sharpens_hdr, post_copies;
static uint32_t motion_words[8];
/* the resolves of the last frame, in order: their time, flags and target (inject_scene.h reads them) */
static int resolve_n;
/* POST's 10-bit pass and the minimap's size (core/post.c): hud0_says >= 0: the stand-in of MOTION's HUD check's half 0
 * writes its answer for the block's frame, minimap up, with the Large bit when 1; the 10-bit sharpening's own block
 * (binding 3) then counted by what it says, and those without one or with another value */
static int hud0_says = -1, sharpen_hdr_large, sharpen_hdr_default, sharpen_hdr_bad;
static int resolve_hdr_n;           /* the 10-bit resolves since the test last set it to 0, and where they wrote */
static uint64_t resolve_hdr_dst[4];
static float resolve_t[4];
static uint32_t resolve_flags[4];
static uint64_t resolve_dst[4];
static uint64_t overlay_into[2];
static int32_t overlay_values[4];
static int alloc_calls, map_calls, fail_alloc_at, fail_always, map_outside_window;
/* each mapping and the session's flip (mem_frame) at which it was given back: -1 not yet */
static struct { uint64_t at; int unmapped_at; } mem_log[256];
static int mem_n, mem_frame;
static int mem_unmapped_at(uint64_t at) /* the latest mapping at `at`: -1 not given back, -2 never mapped */
{
    for (int i = mem_n - 1; i >= 0 && i >= mem_n - 256; i--)
        if (mem_log[i % 256].at == at)
            return mem_log[i % 256].unmapped_at;
    return -2;
}
static uint64_t next_window = 0x200000000ull, next_other = 0x7000000000ull;

static uint64_t flip_log[4]; /* the buffers flipped since the test last set flip_n to 0, in order */
static int flip_n, refuse_extra;
static int sim_on; /* the display in time (inject_grid.h): below the display's fakes */
static void sim_flip(uint64_t c);
static uint64_t game_flip(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    (void)a, (void)b, (void)d, (void)e, (void)f;
    if (refuse_extra && c >= 2)
        return 0; /* a system that takes one flip per frame only */
    if (sim_on)
        sim_flip(c);
    last_index = c;
    if (flip_n < 4)
        flip_log[flip_n] = c;
    flip_n++;
    return ++game_flips;
}

/* the display: a flip rate, a vertical blank to wait for, a count of flips shown */
static int flip_rate = 1, rate_calls, vblank_waits, queue_now;
static uint64_t vblank_spin; /* 0: a vblank takes no time; else its length in the processor's ticks */
static uint64_t rdtsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
/* A drawn processor counter, for the sessions whose numbers must not depend on the host's speed or load (inject_grid.h).
 * prctl(PR_SET_TSC) makes the processor's rdtsc fault; the handler answers it with a counter that goes up by `step`
 * at each read, the core's and the test's alike, and runs the instruction on. Off again: the real counter */
static uint64_t drawn_tsc, drawn_step;
static void pace_trap(void); /* the pacer's steps due by the drawn clock (below) */
static void drawn_tsc_trap(int sig, siginfo_t *info, void *ctx)
{
    ucontext_t *const uc = ctx;
    const uint8_t *const ip = (const uint8_t *)uc->uc_mcontext.gregs[REG_RIP];
    (void)info;
    if (ip[0] != 0x0f || ip[1] != 0x31) { /* no rdtsc: an ordinary fault, as without this handler */
        signal(sig, SIG_DFL);
        return;
    }
    drawn_tsc += drawn_step;
    pace_trap();
    uc->uc_mcontext.gregs[REG_RAX] = (greg_t)(drawn_tsc & 0xffffffffu);
    uc->uc_mcontext.gregs[REG_RDX] = (greg_t)(drawn_tsc >> 32);
    uc->uc_mcontext.gregs[REG_RIP] += 2;
}
static void drawn_tsc_set(uint64_t step)
{
    if (step) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = drawn_tsc_trap, sa.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigaction(SIGSEGV, &sa, NULL);
        drawn_tsc = 1000000000ull, drawn_step = step;
        if (prctl(PR_SET_TSC, PR_TSC_SIGSEGV) != 0) {
            printf("  the drawn counter: prctl(PR_SET_TSC) failed\n");
            exit(1);
        }
    } else {
        prctl(PR_SET_TSC, PR_TSC_ENABLE);
    }
}
/* A screen with VRR at the display measure (core/tests.c display_measure: a wait to the next vblank, then two it times),
 * over up to SIM_MEASURES measures in a row (a start measures again up to NG_VRR_MEASURES times while the VRR rule
 * could take the waits and did not, core/tests.c display_measures; core/show.c change_step up to 4 times): the timed
 * waits of measure n take sim_wait_ns[2n] and [2n + 1], as the console's did while the screen idled at its lowest rate;
 * 0 = to the next vblank. sim_wait_at counts the measures' waits gone; 3 * SIM_MEASURES = none of these left, every
 * wait goes to the next vblank of the display. A start's measures end where the core sets its flip rate (core/tests.c
 * frame_time_measure): what is left of the waits then is not for the waits of the frames after (fake_set_flip_rate) */
#define SIM_MEASURES 4u
_Static_assert(NG_VRR_MEASURES <= SIM_MEASURES, "the measures of a start that the display in time can give waits for");
static uint64_t sim_wait_ns[2 * SIM_MEASURES];
static unsigned sim_wait_at = 3 * SIM_MEASURES;
static int rate_refuse_above = -1; /* a system that takes no flip rate above this one; -1 = every rate */
static int32_t fake_set_flip_rate(int32_t handle, int32_t rate)
{
    (void)handle;
    rate_calls++;
    if (sim_on && sim_wait_at && sim_wait_at < 3 * SIM_MEASURES)
        sim_wait_at = 3 * SIM_MEASURES; /* the start's measures are over (sim_wait_ns) */
    if (rate_refuse_above >= 0 && rate > rate_refuse_above)
        return (int32_t)0x80290001;
    flip_rate = rate;
    return 0;
}

/* The display in time, for the time grid (inject_grid.h): the drawn counter is the clock (drawn_tsc, one tick a
 * nanosecond), a vblank every sim_v ticks. Each flip goes into the system's queue when it is called; it may go up once
 * the GPU is done with its frame (sim_g after the call) and the flip before has been up (flip rate + 1) vblanks. The
 * game's own flips (index 0 and 1) are timed: from the call (the frame's release) to the vblank it went up */
static uint64_t sim_v, sim_g, sim_vblank, sim_since, sim_shown, sim_shown_at;
static struct { uint64_t ready, called; int real; uint64_t index; int made; } sim_q[64]; /* made: by the pacer's thread */
static unsigned sim_head, sim_tail;
/* An older frame shown after a newer one (sim_older counts them): a flip the pacer's thread made that goes up after a
 * flip packet the GPU reached only after that flip was made. The pacer makes a frame's flips after its own packet's
 * end, so such a packet is a newer frame's. The kinds of the flips in a row (pace_shown) cannot tell this */
static uint64_t sim_packet_ready;
static unsigned sim_older;
static void sim_order_note(unsigned h)
{
    if (!sim_q[h].made)
        sim_packet_ready = sim_q[h].ready;
    else
        sim_older += sim_packet_ready > sim_q[h].ready;
}
static int sim_timing; /* 1 = the delays below are summed, and the vblanks the display had no flip for counted */
static uint64_t sim_delay_sum, sim_delay_n, sim_delay_min, sim_delay_max, sim_starved;
/* the last flip shown: when the GPU was done with its frame and handed the flip to the display, and its buffer */
static uint64_t sim_shown_ready, sim_shown_index;
static int sim_clock_us; /* 1 = the flip status gives the time of the last flip in microseconds: not the processor's clock */
/* A screen with VRR after the measure (sim_vrr, its shortest frame in ticks; 0 = the fixed raster above): no vblank
 * at fixed times; a flip goes up once the GPU is done with its frame and the flip before has been up sim_vrr, at once
 * (a PS5 with VRR on at 119.88 Hz), and a wait for a vblank ends when the next flip goes up, or after the screen's
 * lowest rate (SIM_VRR_IDLE) with none waiting. The game's own flips' times on screen are kept (sim_real_at) */
#define SIM_VRR_IDLE 20873000u
static uint64_t sim_vrr, sim_real_at[256];
static unsigned sim_real_n;
static uint64_t sim_any_at[512]; /* ... and every flip's (the pacer's test) */
static uint8_t sim_any_real[512];
static unsigned sim_any_n;
static void sim_shown_real(uint64_t at, uint64_t called)
{
    sim_real_at[sim_real_n++ % 256] = at;
    if (sim_timing) {
        const uint64_t d = at - called;
        sim_delay_sum += d, sim_delay_n++;
        sim_delay_min = !sim_delay_min || d < sim_delay_min ? d : sim_delay_min;
        sim_delay_max = d > sim_delay_max ? d : sim_delay_max;
    }
}
static uint64_t sim_vrr_next(void) /* when the next flip goes up on the screen with VRR; 0 = none waits */
{
    if (sim_head == sim_tail)
        return 0;
    const uint64_t ready = sim_q[sim_head % 64].ready, free = sim_shown_at ? sim_shown_at + sim_vrr : 0;
    return ready > free ? ready : free;
}
/* The console's flip queue when it has run empty (register probe on a PS5 Pro, 2026-12-13): a flip that finds no flip
 * waiting and the one on screen past its vblanks is put up at once, between two vblanks, and the next flip in the
 * queue covers it at the very next vblank, before it was scanned. sim_idle_now 1 = the display does that (0 = every
 * flip waits for a vblank, as the tests before it expect); sim_lost counts the flips covered unscanned whose picture
 * was another one than the flip's that covered them (a copy of the same buffer loses nothing) */
static int sim_idle_now;
static uint64_t sim_lost, sim_now_index, sim_now_at;
static void sim_run(uint64_t now)
{
    while (sim_vrr) {
        const uint64_t at = sim_vrr_next();
        if (!at || at > now)
            return;
        const unsigned h = sim_head++ % 64;
        sim_order_note(h);
        sim_shown++, sim_shown_at = at;
        sim_shown_ready = sim_q[h].ready, sim_shown_index = sim_q[h].index;
        sim_any_real[sim_any_n % 512] = (uint8_t)sim_q[h].real, sim_any_at[sim_any_n++ % 512] = at;
        if (sim_q[h].real)
            sim_shown_real(at, sim_q[h].called);
    }
    for (;;) {
        /* the queue ran empty and the screen's flip is past its vblanks: a flip that gets ready before the next vblank
         * goes up at once (sim_idle_now) */
        const uint64_t ready = sim_head != sim_tail ? sim_q[sim_head % 64].ready : 0;
        if (sim_idle_now && ready > sim_vblank && ready < sim_vblank + sim_v && ready <= now &&
            sim_since >= (uint64_t)flip_rate + 1 && !sim_now_at) {
            const unsigned h = sim_head++ % 64;
            sim_order_note(h);
            sim_shown++, sim_shown_at = ready, sim_since = 0;
            sim_shown_ready = sim_q[h].ready, sim_shown_index = sim_q[h].index;
            sim_now_at = ready, sim_now_index = sim_q[h].index;
            if (sim_q[h].real)
                sim_shown_real(ready, sim_q[h].called);
            continue;
        }
        if (sim_vblank + sim_v > now)
            break;
        sim_vblank += sim_v;
        sim_since += sim_now_at ? (uint64_t)flip_rate + 1 : 1; /* a flip put up between two vblanks is covered at the next */
        const int due = sim_since >= (uint64_t)flip_rate + 1;
        if (due && sim_timing && (sim_head == sim_tail || sim_q[sim_head % 64].ready > sim_vblank))
            sim_starved++; /* the flip on screen stays a vblank longer than its rate: the frame is seen twice */
        if (sim_head != sim_tail && sim_q[sim_head % 64].ready <= sim_vblank && due) {
            const unsigned h = sim_head++ % 64;
            sim_order_note(h);
            sim_lost += sim_now_at && sim_q[h].index != sim_now_index;
            sim_shown++, sim_shown_at = sim_vblank, sim_since = 0;
            sim_shown_ready = sim_q[h].ready, sim_shown_index = sim_q[h].index;
            if (sim_q[h].real && sim_timing) {
                const uint64_t d = sim_vblank - sim_q[h].called;
                sim_delay_sum += d, sim_delay_n++;
                sim_delay_min = !sim_delay_min || d < sim_delay_min ? d : sim_delay_min;
                sim_delay_max = d > sim_delay_max ? d : sim_delay_max;
            }
        }
        sim_now_at = 0; /* covered, or scanned from this vblank */
    }
}
static uint64_t flip_called; /* when the frame's flips were called (the last of them) */
static void sim_flip(uint64_t c)
{
    flip_called = drawn_tsc;
    sim_run(drawn_tsc);
    if (sim_tail - sim_head < 64) {
        const unsigned t = sim_tail++ % 64;
        sim_q[t].ready = drawn_tsc + sim_g, sim_q[t].called = drawn_tsc, sim_q[t].real = c < 2, sim_q[t].index = c;
        sim_q[t].made = 0;
    }
}

/* --- the pacer (core/pace.c, common/ng_pace.h) on the drawn clock. No thread: the system's "create" makes none, and
 * the test runs the pacer's step (struct ng_pace_report fn_step) at the times the step asks for, between the game's own
 * calls and inside its sleeps (pace_run). The end marker reads to the step as the GPU would have written it, sim_g
 * after the frame's flip call: the stand-in GPU writes it at the call, so each step gets the value of its own time
 * (pace_marks) and the real one is put back after it. The pacer's flips go into the display's queue ready at once, before
 * the flip packets of a later frame the GPU has not reached yet --- */
static struct ng_pace *pace_sim; /* the session's block while its pacer is run here; NULL = none */
static struct ng_shared *pace_shared;
static uint64_t pace_next;
static int pace_in;
static struct { uint64_t at; uint32_t mark; } pace_marks[16];
static unsigned pace_marks_n;
static uint32_t pace_seen;
static int pace_made, pace_joined, pace_steps;
static uint64_t pace_calls;
static int pace_no; /* 1 = the system's function for the thread is not found; 2 = it refuses the thread; 3 = its flips */
/* 1 = a system that shows flips in the order they were asked for: a flip the pacer makes waits behind a newer frame's
 * flip packet the GPU has not reached (0: ahead of it, the order the pacer rests on; common/ng_pace.h NG_PACE_ORDER) */
static int pace_strict;
/* the core's report of a session's pacer: in the core's memory, named by the block once the core has looked at the
 * block (all 0 until then, and for a session with no block). Not to be read after the session's stop: the core's memory
 * is gone then, and the stub has cleared the block's `report` */
static const struct ng_pace_report *pace_rep(const struct ng_shared *s)
{
    static const struct ng_pace_report none;
    const struct ng_pace *const b = s ? (const struct ng_pace *)((const uint8_t *)s + NG_PACE_OFFSET) : NULL;
    return b && b->magic == NG_PACE_MAGIC && b->report ? (const struct ng_pace_report *)(uintptr_t)b->report : &none;
}
static int32_t fake_thread_create(void **thread, const void *attr, void *(*entry)(void *), void *arg, const char *name)
{
    (void)attr, (void)entry, (void)arg, (void)name;
    pace_made++;
    if (pace_no == 2)
        return (int32_t)0x80020023;
    *thread = (void *)(uintptr_t)0x7ead;
    return 0;
}
static int32_t fake_thread_join(void *thread, void **value)
{
    (void)value;
    pace_joined += thread == (void *)(uintptr_t)0x7ead;
    return 0;
}
static int32_t fake_submit_flip(int32_t handle, int32_t index, int32_t mode, int64_t arg)
{
    (void)handle, (void)mode, (void)arg;
    pace_calls++;
    if (pace_no == 3)
        return (int32_t)0x80290001; /* a system that takes no flip from a thread */
    sim_run(drawn_tsc);
    if (sim_tail - sim_head < 64) {
        unsigned t = sim_tail++;
        for (; !pace_strict && t != sim_head && sim_q[(t - 1) % 64].ready > drawn_tsc; t--) /* a packet the GPU has not reached */
            sim_q[t % 64] = sim_q[(t - 1) % 64];
        sim_q[t % 64].ready = drawn_tsc, sim_q[t % 64].called = drawn_tsc, sim_q[t % 64].real = index < 2;
        sim_q[t % 64].index = (uint64_t)index, sim_q[t % 64].made = 1;
    }
    return 0;
}
static volatile uint32_t *pace_marker(void) /* NG's end marker (core/core.h OFF_DONE2) */
{
    return pace_shared && pace_shared->gpu_base ? (volatile uint32_t *)(uintptr_t)(pace_shared->gpu_base + 0xc0) : NULL;
}
/* the game's frame was called at `called`: its marker is the GPU's sim_g from then, with its flip packets */
static void pace_mark_note(uint64_t called)
{
    if (!pace_sim || !pace_marker())
        return;
    pace_marks[pace_marks_n % 16].at = called + sim_g;
    pace_marks[pace_marks_n++ % 16].mark = *pace_marker();
}
/* the pacer's steps due up to `until`, each at its own time on the drawn clock */
static void pace_run(uint64_t until)
{
    volatile uint32_t *const marker = pace_marker();
    /* the thread steps while it runs, and on after it ended the pacing for the order (it lets go what it holds) */
    const uint32_t state = pace_rep(pace_shared)->state;
    if (!pace_sim || !pace_rep(pace_shared)->fn_step || (state != NG_PACE_RUNNING && state != NG_PACE_ORDER) || !marker || pace_in)
        return;
    pace_in = 1;
    for (int i = 0; i < 4096; i++) {
        const uint64_t at = pace_next & ~1ull;
        if (at > until)
            break;
        if (at > drawn_tsc)
            drawn_tsc = at;
        for (unsigned k = 0; k < 16 && k < pace_marks_n; k++) {
            const unsigned m = (pace_marks_n - 1 - k) % 16;
            if (pace_marks[m].at <= drawn_tsc) {
                if ((int32_t)(pace_marks[m].mark - pace_seen) > 0)
                    pace_seen = pace_marks[m].mark;
                break;
            }
        }
        const uint32_t real = *marker;
        *marker = pace_seen;
        pace_next = ((uint64_t (*)(uint64_t))(uintptr_t)pace_rep(pace_shared)->fn_step)(drawn_tsc);
        *marker = real;
        pace_steps++;
    }
    pace_in = 0;
}
static void pace_trap(void)
{
    if (pace_sim && !pace_in && (pace_next & ~1ull) <= drawn_tsc)
        pace_run(drawn_tsc);
}
/* The last `n` flips on the screen with VRR: the shortest and the longest time from one to the next, in ms. Returns the
 * flips out of order among them: a frame of the game is two of NG's flips then its own, so one of its own that does not
 * come after two of NG's counts (a frame with a flip left out counts too) */
static int pace_shown(unsigned n, double *lo, double *hi)
{
    int bad = 0;
    *lo = 1e9, *hi = 0;
    for (unsigned k = sim_any_n - n; k < sim_any_n; k++) {
        const double d = (double)(sim_any_at[k % 512] - sim_any_at[(k - 1) % 512]) / 1e6;
        *lo = d < *lo ? d : *lo, *hi = d > *hi ? d : *hi;
        if (sim_any_real[k % 512])
            bad += sim_any_real[(k - 1) % 512] || sim_any_real[(k - 2) % 512];
        else
            bad += !sim_any_real[(k - 1) % 512] && !sim_any_real[(k - 2) % 512];
    }
    return bad;
}

/* a session's pacer on the drawn clock from here on (its block: the loader's, loader/inject.c), or none */
static void pace_sim_set(struct ng_shared *s)
{
    pace_shared = s, pace_sim = s ? (struct ng_pace *)((uint8_t *)s + NG_PACE_OFFSET) : NULL;
    pace_next = 0, pace_marks_n = 0, pace_seen = 0, pace_made = pace_joined = pace_steps = 0, pace_calls = 0, pace_in = 0;
    sim_older = 0, sim_packet_ready = 0;
    if (!s)
        return;
    memset(pace_sim, 0, sizeof *pace_sim);
    pace_sim->magic = NG_PACE_MAGIC;
    pace_sim->fn_submit_flip = (uint64_t)(uintptr_t)fake_submit_flip;
    pace_sim->fn_thread_create = pace_no == 1 ? 0 : (uint64_t)(uintptr_t)fake_thread_create;
    pace_sim->fn_thread_join = (uint64_t)(uintptr_t)fake_thread_join;
}

/* a 120 Hz request's switch of the display, in time (fake_configure_output, change_run): due once the processor's
 * counter passed output_switch_at */
static uint64_t output_tsc_hz, output_switch_at;
static void output_switch_due(void)
{
    if (!output_switch_at || (sim_on ? drawn_tsc : rdtsc_now()) < output_switch_at)
        return;
    if (sim_on)
        sim_v /= 2; /* the display in time (inject_grid.h) */
    else
        vblank_spin /= 2;
    output_switch_at = 0;
}

static int32_t fake_wait_vblank(int32_t handle)
{
    (void)handle;
    vblank_waits++;
    output_switch_due(); /* a 120 Hz request's switch, in time (change_run, inject_grid.h) */
    if (sim_on) { /* to the next vblank */
        sim_run(drawn_tsc);
        const unsigned at = sim_wait_at < 3 * SIM_MEASURES ? sim_wait_at++ : 3 * SIM_MEASURES;
        const uint64_t idle = at < 3 * SIM_MEASURES && at % 3 ? sim_wait_ns[at / 3 * 2 + at % 3 - 1] : 0;
        if (idle) { /* a timed wait of a measure on a screen with VRR */
            drawn_tsc += idle;
            sim_run(drawn_tsc);
            return 0;
        }
        if (sim_vrr) {
            /* to the next flip that goes up; one of the pacer's may come before the one that waits now */
            const uint64_t from = drawn_tsc, shown = sim_shown;
            for (;;) {
                const uint64_t next = sim_vrr_next(), to = next > from ? next : from + SIM_VRR_IDLE;
                const uint64_t step = pace_sim && pace_rep(pace_shared)->state == NG_PACE_RUNNING && !pace_in ? pace_next & ~1ull : ~0ull;
                if (step >= to) {
                    drawn_tsc = to;
                    break;
                }
                pace_run(step > drawn_tsc ? step : drawn_tsc);
                sim_run(drawn_tsc);
                if (sim_shown != shown)
                    break;
            }
        } else {
            drawn_tsc = sim_vblank + sim_v;
        }
        sim_run(drawn_tsc);
        return 0;
    }
    for (const uint64_t t0 = rdtsc_now(); vblank_spin && rdtsc_now() - t0 < vblank_spin;)
        ;
    if (queue_now)
        queue_now--;
    return 0;
}
static int32_t fake_flip_status(int32_t handle, uint64_t *status)
{
    (void)handle;
    memset(status, 0, 16 * 8);
    if (sim_on) { /* the flips shown, the time the last went up, the flips waiting */
        output_switch_due();
        sim_run(drawn_tsc);
        status[0] = sim_shown, status[2] = sim_clock_us ? sim_shown_at / 1000u : sim_shown_at;
        /* as the console's: when the GPU handed the last flip shown to the display, that flip's buffer, and of the
         * flips waiting those the GPU has not reached yet */
        status[4] = sim_clock_us ? sim_shown_ready / 1000u : sim_shown_ready;
        status[7] = sim_shown ? sim_shown_index : 0;
        uint32_t on_gpu = 0;
        for (unsigned i = sim_head; i != sim_tail; i++)
            on_gpu += sim_q[i % 64].ready > drawn_tsc;
        status[6] = (uint64_t)(sim_tail - sim_head) << 32 | on_gpu;
        return 0;
    }
    status[0] = game_flips;
    status[6] = (uint64_t)queue_now << 32;
    return 0;
}

static int32_t fake_alloc(int64_t lo, int64_t hi, uint64_t bytes, uint64_t align, int32_t type, int64_t *phys)
{
    (void)lo, (void)hi, (void)align, (void)type;
    if (++alloc_calls == fail_alloc_at || fail_always)
        return (int32_t)0x80020023;
    *phys = (int64_t)bytes; /* a token */
    return 0;
}

static int32_t fake_map(void **at, uint64_t bytes, int32_t prot, int32_t flags, int64_t phys, uint64_t align)
{
    (void)prot, (void)flags, (void)phys;
    map_calls++;
    /* the first mapping (the core's region) goes anywhere; later ones (GPU memory) into the 32-bit window */
    uint64_t *next = map_calls == 1 || map_outside_window ? &next_other : &next_window;
    *next = (*next + align - 1) / align * align;
    void *p = mmap((void *)*next, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED)
        return -1;
    memset(p, 0xcc, bytes); /* fresh memory is not zero for the stub and the core */
    *next += bytes;
    *at = p;
    mem_log[mem_n % 256].at = (uint64_t)(uintptr_t)p, mem_log[mem_n % 256].unmapped_at = -1;
    mem_n++;
    return 0;
}

static int usleep_calls;
static int32_t fake_usleep(uint32_t us)
{
    usleep_calls++;
    if (sim_on) { /* the drawn clock: a nanosecond a tick */
        const uint64_t until = drawn_tsc + (uint64_t)us * 1000u;
        pace_run(until); /* the pacer's thread runs while the game's sleeps */
        drawn_tsc = until;
        return 0;
    }
    return usleep(us);
}

static int unmap_calls, release_calls;
static uint64_t released_bytes, unmapped_at; /* the last address given back */
static int32_t fake_munmap(void *at, uint64_t bytes)
{
    unmap_calls++;
    unmapped_at = (uint64_t)(uintptr_t)at;
    for (int i = mem_n - 1; i >= 0 && i >= mem_n - 256; i--)
        if (mem_log[i % 256].at == unmapped_at && mem_log[i % 256].unmapped_at < 0) {
            mem_log[i % 256].unmapped_at = mem_frame;
            break;
        }
    return munmap(at, bytes) == 0 ? 0 : -1;
}
static int32_t fake_release(int64_t phys, uint64_t bytes)
{
    release_calls++;
    released_bytes += bytes;
    return (uint64_t)phys == bytes ? 0 : -1; /* the token fake_alloc gave */
}

static int fake_open(const char *path, int flags) { return open(path, flags); }
static int64_t fake_read(int fd, void *buf, uint64_t n) { return read(fd, buf, n > 3000 ? 3000 : n); /* short reads */ }
static int fake_close(int fd) { return close(fd); }

struct cb_head {
    uint32_t *bottom, *top, *up, *down;
};
static int nop_extra; /* 1 = the space call takes one word more than asked, as the console's may */
static uint32_t *fake_cb_nop(void *cb, uint32_t words)
{
    struct cb_head *c = cb;
    uint32_t *p = c->up;
    c->up += words + (uint32_t)nop_extra;
    for (uint32_t *q = p; q < c->up; q++)
        *q = 0xffff1000u; /* the space is a no-op until the core writes it, as the console's */
    return p;
}

/* the check of NG's groups of passes: tests/host/hazard_test.h */
#include "hazard_test.h"
/* the core under test is the debug flavour: its DEBUG settings are read from cfg (the release flavour's are their
 * defaults, constants) */
static int debug_flavour;

/* FSR3's part of the stand-in GPU and its sessions: tests/host/fsr3_test.h */
static int fsr3_gpu(uint64_t code, const uint32_t *user, const uint32_t *groups, const uint32_t *threads);
static void fsr3_wait(void);
static int text_gpu(uint64_t code, const uint32_t *user, const uint32_t *groups, const uint32_t *threads);
static int text_passes, text_hdr_passes, text_n, text_resolves[4]; /* the text layer's passes (inject_text.h) */
static uint64_t text_into[4];
static const uint32_t *text_grid; /* the grid the last one read */
/* the review's main finding: the stand-in text pass leaves a mark where it drew; a generator (MOTION's resolve, FSR3's,
 * the mix) that reads it in one of its two frames counts here: the older frame's text in an added frame */
static int text_seen(uint64_t frame);
static void text_game_draws(uint64_t frame); /* the game draws its frame anew: the mark is gone */
static int text_in_inputs;
static int text_view_gpu(const uint32_t *user); /* the debug capture's picture into block 2 (inject_text.h) */

/* --- the stand-in GPU --- */
enum { GPU_RIGHT, GPU_ONE_WRONG_PIXEL, GPU_SILENT };
static int gpu_mode;
static int gpu_dispatches, done_markers;

/* an image descriptor's format word, and the mean of two 2:10:10:10 words channel by channel */
static uint32_t format_of(const uint32_t *image) { return image[1] >> 20 & 0x1ff; }
static uint32_t mean1010102(uint32_t a, uint32_t b)
{
    uint32_t o = 0;
    for (int shift = 0; shift < 30; shift += 10)
        o |= (((a >> shift & 1023) + (b >> shift & 1023) + 1) / 2) << shift;
    return o | (((a >> 30) + (b >> 30) + 1) / 2) << 30;
}

/* a sum over every command word and each dispatch's table in test 8 (8-bit buffers). Its addresses come from the
 * system, so to compare two builds run both without address randomisation (setarch -R): the 10-bit work must leave
 * the 8-bit stream as it was */
static int digest_on;
static uint64_t digest = 1469598103934665603ull;
static void digest_add(const void *p, size_t n)
{
    for (size_t i = 0; i < n && digest_on; i++)
        digest = (digest ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
}

static int gpu_run(const uint32_t *w, const uint32_t *end)
{
    digest_add(w, (size_t)(end - w) * 4);
    uint32_t user[16] = { 0 }, threads[3] = { 0 }, groups[3] = { 0 }, rsrc[3] = { 0 };
    uint64_t code = 0;
    int dispatched = 0;
    hz_reset(); /* each command stream on its own: the game's own work and waits lie between them */
    while (w < end) {
        const uint32_t head = w[0];
        if (head == 0xffff1000u) { /* one-word no-op */
            w++;
            continue;
        }
        if ((head & 0xc0000000u) != 0xc0000000u)
            return -1;
        const uint32_t op = head >> 8 & 0xff, count = (head >> 16 & 0x3fff) + 1; /* body words */
        const uint32_t *body = w + 1;
        if (body + count > end)
            return -2;
        if (op == 0x76) { /* SET_SH_REG: body[0] register index, then values */
            const uint32_t reg = body[0] * 4 + 0xb000;
            for (uint32_t i = 0; i + 1 < count; i++) {
                const uint32_t r = reg + i * 4, v = body[1 + i];
                if (r >= 0xb81c && r < 0xb828) threads[(r - 0xb81c) / 4] = v;
                if (r == 0xb830) code = (uint64_t)v << 8; /* a new shader: the low half comes first */
                if (r == 0xb834) code |= (uint64_t)v << 40;
                if (r == 0xb848) rsrc[0] = v;
                if (r == 0xb84c) rsrc[1] = v;
                if (r == 0xb8a0) rsrc[2] = v;
                if (r >= 0xb900 && r < 0xb940) user[(r - 0xb900) / 4] = v;
            }
        } else if (op == 0x15) { /* DISPATCH_DIRECT */
            if (count != 4 || !(body[3] & 1))
                return -3;
            groups[0] = body[0], groups[1] = body[1], groups[2] = body[2];
            hz_dispatch(code, user);
            digest_add((const void *)(uintptr_t)(0x200000000ull | user[2]), 0x100);
            dispatched = 1;
            gpu_dispatches++;
            if ((code & 0x1fffff) >= 0x140000 && (code & 0x1fffff) < 0x168000) { /* FSR3's passes (core/fsr3.c) */
                const int rc = fsr3_gpu(code, user, groups, threads);
                if (rc < 0)
                    return rc;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0xb0000 || (code & 0x1fffff) == 0xb6200) { /* the text layer (inject_text.h) */
                const int rc = text_gpu(code, user, groups, threads);
                if (rc < 0)
                    return rc;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0xc000) { /* shaders/probe/blend */
                const struct { uint32_t ubo[4], a[8], b[8], dst[8]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t a_at = (uint64_t)t->a[0] << 8 | (uint64_t)(t->a[1] & 0xff) << 40;
                const uint64_t b_at = (uint64_t)t->b[0] << 8 | (uint64_t)(t->b[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                const uint32_t cw = ((t->dst[2] & 0x3fff) << 2 | t->dst[1] >> 30) + 1, ch = (t->dst[2] >> 14 & 0x3fff) + 1;
                const uint64_t ubo_at = t->ubo[0] | (uint64_t)(t->ubo[1] & 0xffff) << 32;
                const struct { int32_t rw, rh, dw, dh; float phase; } *block = (void *)(uintptr_t)ubo_at;
                if (cw != 4096 || t->a[2] != t->dst[2] || t->b[2] != t->dst[2] || !a_at || !b_at || !to || a_at == b_at)
                    return -22;
                const uint32_t f = format_of(t->dst);
                if ((f != 56 && f != 50) || format_of(t->a) != f || format_of(t->b) != f)
                    return -34;
                text_in_inputs += text_seen(a_at) + text_seen(b_at);
                if (groups[0] * threads[0] < cw || groups[1] * threads[1] < ch || groups[2] != 1 || block->phase != 0.5f)
                    return -23;
                if (gpu_mode != GPU_SILENT && f == 50) { /* the GPU decodes and encodes the words */
                    const uint32_t *pa = (const uint32_t *)(uintptr_t)a_at, *pb = (const uint32_t *)(uintptr_t)b_at;
                    uint32_t *pd = (uint32_t *)(uintptr_t)to;
                    for (size_t i = 0; i < (size_t)cw * ch; i++)
                        pd[i] = mean1010102(pa[i], pb[i]);
                } else if (gpu_mode != GPU_SILENT) {
                    const uint8_t *pa = (const uint8_t *)(uintptr_t)a_at, *pb = (const uint8_t *)(uintptr_t)b_at;
                    uint8_t *pd = (uint8_t *)(uintptr_t)to;
                    for (size_t i = 0; i < (size_t)cw * ch * 4; i++)
                        pd[i] = (uint8_t)((pa[i] + pb[i] + 1) / 2);
                }
                blends_hdr += f == 50;
                blends += f == 56;
                blend_dst = to;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) > 0x58000 && (code & 0x1fffff) < 0x98000) { /* MOTION's passes before the resolve */
                motion_passes++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x58000) { /* shaders/motion/resolve: the stand-in checks its table and writes the mean */
                const struct { uint32_t ubo[4], a[12], b[12], snap[4], keys[4], field[4], dst[8], ui_buf[4], ui[4], ui_state[4]; } *t =
                    (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t a_at = (uint64_t)t->a[0] << 8 | (uint64_t)(t->a[1] & 0xff) << 40;
                const uint64_t b_at = (uint64_t)t->b[0] << 8 | (uint64_t)(t->b[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                if ((t->a[3] & 0x01f00000) != 0x01b00000 || (t->b[3] & 0x01f00000) != 0x01b00000 ||
                    (t->dst[3] & 0x01f00000) != 0x01b00000 || a_at == b_at || !a_at || !b_at || !to)
                    return -28;
                if (!t->snap[0] || !t->keys[0] || !t->field[0] || t->a[10] != 0x09500000)
                    return -29;
                if (groups[0] * threads[0] < 256 || groups[1] * threads[1] < 8)
                    return -30;
                if (format_of(t->a) != 56 || format_of(t->b) != 56 || format_of(t->dst) != 56)
                    return -31;
                text_in_inputs += text_seen(a_at) + text_seen(b_at);
                if (t->ui[0]) /* the UI block (core/ui.c ui_bind): its flags */
                    resolve_ui_flags_or |= *(const uint32_t *)(uintptr_t)(t->ui[0] | (uint64_t)(t->ui[1] & 0xffff) << 32);
                /* the block: t at 16, flags at 28. Scene changes (FLAG_REAL 8, with FLAG_MIX 64): the nearer game frame,
                 * or the two mixed at t (shaders/motion/scene.glsl) */
                const uint8_t *mb = (const uint8_t *)(uintptr_t)(t->ubo[0] | (uint64_t)(t->ubo[1] & 0xffff) << 32);
                float bt;
                uint32_t bf;
                memcpy(&bt, mb + 16, 4), memcpy(&bf, mb + 28, 4);
                if (resolve_n < 4)
                    resolve_t[resolve_n] = bt, resolve_flags[resolve_n] = bf, resolve_dst[resolve_n] = to;
                resolve_n++;
                for (size_t i = 0; i < 2 * 65536; i++) { /* no motion here: the same bytes as the mix */
                    const uint32_t a = ((const uint8_t *)(uintptr_t)a_at)[i], b = ((const uint8_t *)(uintptr_t)b_at)[i];
                    ((uint8_t *)(uintptr_t)to)[i] = (uint8_t)(!(bf & 8u) ? (a + b + 1) / 2 : (bf & 64u) ? (uint32_t)(a + (b - (float)a) * bt + 0.5f) :
                                                              bt < 0.5f ? a : b);
                }
                warps++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x102000) { /* shaders/motion/resolve_hdr (core/hdr.c): the resolve's table, 10-bit */
                const struct { uint32_t ubo[4], a[12], b[12], snap[4], keys[4], field[4], dst[8], ui_buf[4], ui[4], ui_state[4]; } *t =
                    (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t a_at = (uint64_t)t->a[0] << 8 | (uint64_t)(t->a[1] & 0xff) << 40;
                const uint64_t b_at = (uint64_t)t->b[0] << 8 | (uint64_t)(t->b[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                if ((t->a[3] & 0x01f00000) != 0x01b00000 || (t->b[3] & 0x01f00000) != 0x01b00000 ||
                    (t->dst[3] & 0x01f00000) != 0x01b00000 || a_at == b_at || !a_at || !b_at || !to)
                    return -35;
                if (!t->snap[0] || !t->keys[0] || !t->field[0] || format_of(t->a) != 50 || format_of(t->b) != 50 ||
                    format_of(t->dst) != 50)
                    return -36;
                if (groups[0] * threads[0] < 256 || groups[1] * threads[1] < 8)
                    return -37;
                text_in_inputs += text_seen(a_at) + text_seen(b_at);
                /* the UI bindings (core/ui.c ui_bind), as the 8-bit resolve's: the block's flags, UI_EXACT 2 */
                const uint32_t *ub = (const uint32_t *)(uintptr_t)(t->ui[0] | (uint64_t)(t->ui[1] & 0xffff) << 32);
                if (!t->ui_buf[0] || !ub || !t->ui_state[0])
                    return -38;
                resolve_ui_flags_or |= ub[0];
                if (ub[0] & 2u)
                    resolve_hdr_exact++, resolve_hdr_ui_at = t->ui_buf[0] | (uint64_t)(t->ui_buf[1] & 0xffff) << 32;
                for (size_t i = 0; i < 65536 / 2; i++)
                    ((uint32_t *)(uintptr_t)to)[i] = mean1010102(((const uint32_t *)(uintptr_t)a_at)[i], ((const uint32_t *)(uintptr_t)b_at)[i]);
                if (resolve_hdr_n < 4)
                    resolve_hdr_dst[resolve_hdr_n] = to;
                resolve_hdr_n++;
                warps_hdr++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) > 0x102000 && (code & 0x1fffff) < 0x140000) { /* the counter's or the sharpening's 10-bit variant */
                const uint32_t table_at = user[2] & 0x1fffff;
                if (table_at == 0x100400 || table_at == 0x100500) {
                    const struct { uint32_t ubo[4], dst[8], values[4]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                    const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                    if ((t->dst[3] & 0x01f00000) != 0x01b00000 || format_of(t->dst) != 50 || to != overlay_into[table_at == 0x100500])
                        return -38;
                    if (groups[0] * threads[0] < 342 || groups[1] * threads[1] < 42 || groups[0] > 43 || groups[1] > 6)
                        return -39;
                    overlays_hdr++;
                } else {
                    const struct { uint32_t ubo[4], src[8], dst[8], post[4]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                    if (format_of(t->src) != 50 || format_of(t->dst) != 50 || (t->dst[3] & 0x01f00000) != 0x01b00000)
                        return -40;
                    sharpens_hdr++;
                    /* its own block: in NG's GPU memory, 0x80 after the frame's block of the same ring place */
                    const uint64_t frame_at = t->ubo[0] | (uint64_t)(t->ubo[1] & 0xffff) << 32;
                    const uint64_t post_at = t->post[0] | (uint64_t)(t->post[1] & 0xffff) << 32;
                    const uint32_t large = post_at ? *(const uint32_t *)(uintptr_t)post_at : 2u;
                    sharpen_hdr_bad += post_at != frame_at + 0x80 || large > 1u;
                    sharpen_hdr_large += large == 1u, sharpen_hdr_default += large == 0u;
                }
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0xa8000) { /* shaders/post/sharpen: 8-bit images in the display's layout */
                const struct { uint32_t ubo[4], src[8], dst[8]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                if (format_of(t->src) != 56 || format_of(t->dst) != 56 || (t->dst[3] & 0x01f00000) != 0x01b00000)
                    return -41;
                sharpens++;
                post_passes++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x8000 && (((const uint32_t *)(uintptr_t)(0x200000000ull | user[2]))[4 + 3] & 0x01f00000)) {
                /* shaders/probe/copy from the display's layout into it (POST's copy): the bytes as they are */
                const struct { uint32_t ubo[4], src[8], dst[8]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t from = (uint64_t)t->src[0] << 8 | (uint64_t)(t->src[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                if (format_of(t->src) != 56 || format_of(t->dst) != 56 || t->src[2] != t->dst[2] || !from || !to)
                    return -42;
                post_copies++;
                post_passes++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) >= 0xd8000 && (code & 0x1fffff) < 0xf0000) {
                /* core/ui.c's passes, told apart by where their table has the state buffer (0x1080 bytes). The self-check
                 * answers "the layer and the frame agree": four points per invocation, their brightness the same */
                const uint32_t *t = (const uint32_t *)(uintptr_t)(0x200000000ull | user[2]);
                const uint32_t *block = (const uint32_t *)(uintptr_t)(t[0] | (uint64_t)(t[1] & 0xffff) << 32);
                if (!t[0])
                    return -43;
                if (t[10] == 0x1080 || t[14] == 0x1080) {
                    ui_motions_run++;
                    if (!(block[0] & 2u)) /* UI motion only with the masks on */
                        return -44;
                } else if (t[22] == 0x1080) {
                    /* the newer frame (entry 1, the only one it reads) in the format of the buffers: UI_HDR 256 */
                    const int hdr = (block[0] & 256u) != 0;
                    ui_checks_hdr += hdr;
                    ui_check_fmt_bad += format_of(t + 4) != (hdr ? 50u : 56u);
                    uint32_t *res = (uint32_t *)(uintptr_t)(t[20] | (uint64_t)(t[21] & 0xffff) << 32) + block[15];
                    for (int i = 0; i < 32; i++) {
                        /* agreeing: the brightness rises and falls together (r = 1), and with 8-bit buffers every point
                         * marked. 10-bit ones carry no mark (none counted). Disagreeing: no point marked, and no
                         * correlation (r = 0) */
                        const float sums[5] = { 350, 350, 52500, ui_check_mode == 3 ? 30625 : 52500,
                                                ui_check_bad || ui_check_mode >= 2 ? 30625 : ui_check_mode == 1 ? 49656 : 52500 };
                        const float none[5] = { 0 };
                        const int counted = !ui_check_few && (ui_check_mode != 2 || i < 3);
                        res[1 + i] = !counted ? 0u : 4u << 16 | (ui_check_bad || hdr ? 0u : 4u);
                        memcpy(&res[33 + i * 5], counted ? sums : none, sizeof sums);
                    }
                    res[0] = block[1];
                    ui_checks_run++;
                } else if (t[30] == 0x1080) {
                    /* half 1: block, A, B, the state (it reads no masks); HUD_GROUPS x 1 groups of 8 x 8 */
                    ui_huds_run++;
                    ui_hud_flags_or |= block[0];
                    if (groups[0] * threads[0] < 1024 || groups[1] * threads[1] < 8)
                        return -46;
                    ui_hud1_run++;
                } else if (t[34] == 0x1080) {
                    /* half 0: block, A, B, the masks' buffer (the minimap's size with 10-bit buffers), the state, the
                     * snapshot; one group (one invocation works). With UI_MASK_B it reads B's masks: core/ui.c's
                     * buffer, written by a mask pass earlier in this frame */
                    ui_huds_run++;
                    ui_hud_flags_or |= block[0];
                    if (groups[0] != 1 || groups[1] != 1)
                        return -46;
                    if (block[0] & 2048u) {
                        ui_hud0_masks++;
                        ui_hud0_mask_at = t[28] | (uint64_t)(t[29] & 0xffff) << 32;
                        ui_hud0_mask_bad += t[30] == 0x100 || !ui_mask_since_hud0;
                    }
                    ui_mask_since_hud0 = 0;
                    if (hud0_says >= 0) /* the state's word 0 (ST_HUD): (frame << 5) | minimap up | Large */
                        *(uint32_t *)(uintptr_t)(t[32] | (uint64_t)(t[33] & 0xffff) << 32) = block[1] << 5 | 1u | (hud0_says ? 4u : 0u);
                } else {
                    if (memcmp(&t[4], ui_layer_words, 32) || groups[0] * threads[0] < 120 || groups[1] * threads[1] < 2160)
                        return -45;
                    ui_masks_run++;
                    ui_mask_since_hud0 = 1;
                }
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0xe000) { /* shaders/probe/overlay: the stand-in checks its table and draws nothing */
                const struct { uint32_t ubo[4], dst[8], values[4]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                const uint64_t values_at = t->values[0] | (uint64_t)(t->values[1] & 0xffff) << 32;
                if ((t->dst[3] & 0x01f00000) != 0x01b00000 || (to != overlay_into[0] && to != overlay_into[1]) || !values_at ||
                    format_of(t->dst) != 56)
                    return -24;
                if (groups[0] * threads[0] < 342 || groups[1] * threads[1] < 42 || groups[0] > 43 || groups[1] > 6)
                    return -25;
                memcpy(overlay_values, (const void *)(uintptr_t)values_at, sizeof overlay_values);
                overlays++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x8000 && (((const uint32_t *)(uintptr_t)(0x200000000ull | user[2]))[4 + 8 + 3] & 0x01f00000)) {
                /* shaders/probe/copy into an image in the display's tiled layout */
                const struct { uint32_t ubo[4], src[8], dst[8]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t from = (uint64_t)t->src[0] << 8 | (uint64_t)(t->src[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                const uint32_t cw = ((t->dst[2] & 0x3fff) << 2 | t->dst[1] >> 30) + 1, ch = (t->dst[2] >> 14 & 0x3fff) + 1;
                if ((t->src[3] & 0x01f00000) == 0x01b00000 && t->src[2] == t->dst[2] && !t->src[4] && !t->dst[4]) {
                    post_passes++; /* POST's copy of the game's frame: display layout to display layout, counted */
                    w = body + count;
                    continue;
                }
                if ((t->dst[3] & 0x01f00000) != 0x01b00000 || t->dst[4] || t->src[3] & 0x01f00000)
                    return -26;
                if (groups[0] * threads[0] < cw || groups[1] * threads[1] < ch)
                    return -27;
                if (gpu_mode != GPU_SILENT)
                    for (uint32_t y = 0; y < ch; y++)
                        for (uint32_t x = 0; x < cw; x++)
                            memcpy((uint8_t *)(uintptr_t)to + ng_tiled_offset(cw, x, y) + (tile_fault && x == 7 && y == 3 ? 4 : 0),
                                   (const uint8_t *)(uintptr_t)from + ((uint64_t)y * cw + x) * 4, 4);
                tile_copies++;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x50000) { /* shaders/probe/view, the debug build's capture (core/capture.c) */
                const int rc = text_view_gpu(user);
                if (rc < 0)
                    return rc;
                w = body + count;
                continue;
            }
            if ((code & 0x1fffff) == 0x8000) { /* shaders/probe/copy: its code sits there in the core's GPU block */
                const struct { uint32_t ubo[4], src[8], dst[8]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
                const uint64_t from = (uint64_t)t->src[0] << 8 | (uint64_t)(t->src[1] & 0xff) << 40;
                const uint64_t to = (uint64_t)t->dst[0] << 8 | (uint64_t)(t->dst[1] & 0xff) << 40;
                const uint32_t cw = ((t->src[2] & 0x3fff) << 2 | t->src[1] >> 30) + 1, ch = (t->src[2] >> 14 & 0x3fff) + 1;
                if (cw != 4096 || t->src[2] != t->dst[2] || t->src[4] || t->dst[4] || !from || !to)
                    return -20;
                if (groups[0] * threads[0] < cw || groups[1] * threads[1] < ch || groups[2] != 1)
                    return -21;
                /* the text layer's copy into block 2 and the game's newer frame as it is into NG's buffer: both are
                 * taken before the text goes in, so neither may carry it */
                text_in_inputs += text_seen(from);
                if (gpu_mode != GPU_SILENT)
                    memcpy((void *)(uintptr_t)to, (const void *)(uintptr_t)from, (size_t)cw * ch * 4);
                copies++;
                w = body + count;
                continue;
            }
            /* the stand-in knows which shader this is by contract of the test (shaders/probe/fill): the table
             * pointer is user word 2, upper address half 2; entry 0 the frame block, entry 1 the image */
            const struct ngs_header_view { uint32_t ubo[4], img[8]; } *table = (void *)(uintptr_t)(0x200000000ull | user[2]);
            if (threads[0] != 8 || threads[1] != 8 || threads[2] != 1 || !code || (code & 0xff))
                return -4;
            if (rsrc[0] != 0x602c0001 || rsrc[1] != 0x986 || rsrc[2] != 0)
                return -5;
            /* uniform buffer entry: address, stride 16 in bits 16+ of word 1, count */
            const uint64_t ubo_at = table->ubo[0] | (uint64_t)(table->ubo[1] & 0xffff) << 32;
            if (table->ubo[1] >> 16 != 16 || table->ubo[2] < 2 || table->ubo[3] != 0x4dfac)
                return -6;
            const struct { int32_t rw, rh, dw, dh; float phase; int32_t reset; } *block = (void *)(uintptr_t)ubo_at;
            /* image entry */
            const uint64_t img_at = (uint64_t)table->img[0] << 8 | (uint64_t)(table->img[1] & 0xff) << 40;
            const uint32_t width = ((table->img[2] & 0x3fff) << 2 | table->img[1] >> 30) + 1;
            const uint32_t height = (table->img[2] >> 14 & 0x3fff) + 1;
            const uint32_t format = table->img[1] >> 20 & 0x1ff;
            const uint32_t pitch = table->img[4] ? table->img[4] + 1 : width;
            if (format != 56 || table->img[3] != 0x90000fac || !(table->img[2] & 0x80000000u) || table->img[5] != 0x400000)
                return -7;
            if (groups[0] * 8 < width || groups[1] * 8 < height || groups[2] != 1)
                return -8;
            if (gpu_mode != GPU_SILENT) {
                uint8_t *image = (uint8_t *)(uintptr_t)img_at;
                for (int32_t y = 0; y < block->rh && (uint32_t)y < height; y++)
                    for (int32_t x = 0; x < block->rw && (uint32_t)x < width; x++) {
                        const double u = (x + 0.5) / block->rw, v = (y + 0.5) / block->rh;
                        const double k = (((x >> 6) ^ (y >> 6)) & 1) ? 1.0 : 0.5;
                        uint8_t *p = image + ((uint64_t)y * pitch + (uint32_t)x) * 4;
                        p[0] = (uint8_t)(u * k * 255.0 + 0.5);
                        p[1] = (uint8_t)(v * k * 255.0 + 0.5);
                        p[2] = (uint8_t)((double)block->phase * k * 255.0 + 0.5);
                        p[3] = (uint8_t)(k * 255.0 + 0.5);
                    }
                if (gpu_mode == GPU_ONE_WRONG_PIXEL)
                    image[(7ull * pitch + 5) * 4 + 1] ^= 0x40;
            }
        } else if (op == 0x46) { /* EVENT_WRITE */
            if (body[0] != 0x407)
                return -9;
            hz_flush(); /* CS_PARTIAL_FLUSH: every wave so far has finished */
        } else if (op == 0x49 && count == 7 && body[0] == 0xc52d && body[1] == 0x60000000) {
            /* RELEASE_MEM with the GPU's clock (ng_emit_stamp, the debug build's GPU time): a clock of this stand-in */
            static uint64_t clock;
            clock += 1000;
            if (gpu_mode != GPU_SILENT)
                *(volatile uint64_t *)(uintptr_t)(body[2] | (uint64_t)body[3] << 32) = clock;
        } else if (op == 0x49) { /* RELEASE_MEM: write a 32-bit value */
            if (count != 7 || (body[0] != 0xc52d && body[0] != 0x30c528) || body[1] != 0x20000000)
                return -10;
            if (body[0] == 0x30c528)
                done_markers++;
            if (gpu_mode != GPU_SILENT)
                *(volatile uint32_t *)(uintptr_t)(body[2] | (uint64_t)body[3] << 32) = body[4];
        } else if (op == 0x93) { /* WAIT_REG_MEM64 */
            if (count != 8 || body[0] != 0x06000115)
                return -11;
            fsr3_wait();
            hz_barrier(); /* a barrier's wait: what the passes before it wrote is seen from here on */
            const uint64_t fence = *(volatile uint64_t *)(uintptr_t)(body[1] | (uint64_t)body[2] << 32);
            const uint64_t ref = body[3] | (uint64_t)body[4] << 32, mask = body[5] | (uint64_t)body[6] << 32;
            if (gpu_mode != GPU_SILENT && (fence & mask) < ref)
                return -12; /* a wait that would never end */
            if (gpu_mode != GPU_SILENT && (fence & mask) != ref)
                return -14; /* this stand-in runs in order: the release before it wrote ref, so more is old content and
                             * the wait would not wait */
        } else {
            return -13;
        }
        w = body + count;
    }
    return dispatched;
}

/* The stand-in GPU held back (core/show.c, FRAME_RING): while gpu_hold is set, gpu_take keeps each frame's words and
 * runs nothing; gpu_release runs them later, in order, as a GPU that is some frames behind would. gpu_lag = n: a GPU
 * that stays n frames behind: each frame's words run when n newer frames came (lag_taken: the frames given to it
 * since gpu_lag was set, lag_ran: those of them it has run) */
static int gpu_hold, gpu_lag, lag_taken, lag_ran, held_count, held_n[24];
static uint32_t held_words[24][4096];
static int gpu_take(const uint32_t *w, const uint32_t *end)
{
    if (!gpu_hold && !gpu_lag)
        return gpu_run(w, end);
    if (held_count >= 24 || end - w > 4096)
        return -100;
    held_n[held_count] = (int)(end - w);
    memcpy(held_words[held_count++], w, (size_t)(end - w) * 4);
    lag_taken++;
    int bad = 0;
    while (!gpu_hold && held_count > gpu_lag) {
        bad += gpu_run(held_words[0], held_words[0] + held_n[0]) < 0;
        held_count--;
        memmove(held_words[0], held_words[1], sizeof held_words[0] * (size_t)held_count);
        memmove(held_n, held_n + 1, sizeof held_n[0] * (size_t)held_count);
        lag_ran++;
    }
    return bad ? -101 : 0;
}
static int gpu_release(void)
{
    int bad = 0;
    for (int i = 0; i < held_count; i++)
        bad += gpu_run(held_words[i], held_words[i] + held_n[i]) < 0;
    held_count = 0;
    return bad;
}

/* the loader's reads and writes, here in this process: a read of memory that is not there fails */
static int self_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    struct iovec local = { buf, n }, remote = { (void *)(uintptr_t)at, n };
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)n ? 0 : -1;
}

static int self_wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    memcpy((void *)(uintptr_t)at, buf, n);
    return 0;
}

/* --- one whole session --- */
struct session {
    struct ng_shared *s;
    uint64_t (*stub)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    uint32_t dcb_words[4096];
    struct cb_head dcb;
};

static uint8_t *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*n);
    if (fread(p, 1, *n, f) != *n)
        exit(2);
    fclose(f);
    return p;
}

static void start(struct session *t, const char *stub_path, const char *core_path)
{
    size_t stub_n, core_n;
    uint8_t *stub = read_file(stub_path, &stub_n), *core = read_file(core_path, &core_n);
    const struct ng_core_head *head = (const void *)core;

    t->s = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct ng_shared *s = t->s;
    s->magic = NG_SHARED_MAGIC;
    s->abi = NG_ABI_VERSION;
    s->fn_flip = (uint64_t)(uintptr_t)game_flip;
    s->fn_alloc_direct = (uint64_t)(uintptr_t)fake_alloc;
    s->fn_map_direct = (uint64_t)(uintptr_t)fake_map;
    s->fn_munmap = (uint64_t)(uintptr_t)fake_munmap;
    s->fn_release_direct = (uint64_t)(uintptr_t)fake_release;
    s->fn_open = (uint64_t)(uintptr_t)fake_open;
    s->fn_read = (uint64_t)(uintptr_t)fake_read;
    s->fn_close = (uint64_t)(uintptr_t)fake_close;
    s->fn_cb_nop = (uint64_t)(uintptr_t)fake_cb_nop;
    s->fn_flip_status = (uint64_t)(uintptr_t)fake_flip_status;
    s->fn_set_flip_rate = (uint64_t)(uintptr_t)fake_set_flip_rate;
    s->fn_wait_vblank = (uint64_t)(uintptr_t)fake_wait_vblank;
    s->direct_end = 0x380000000ull;
    s->region_bytes = (head->memory_bytes + 0x1ffff) & ~0x1ffffull;
    s->image_bytes = head->image_bytes;
    s->entry_offset = head->entry_offset;
    snprintf(s->image_path, sizeof s->image_path, "%s", core_path);
    s->state = NG_ST_ARMED;
    s->cfg.off_lock = NG_DEF_off_lock; /* Frame Generation Off as a player has it (core/show.c off_flip) */

    /* the stub: its bytes on a page that can be executed but not read or written, as in the game */
    uint8_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(code, stub, stub_n);
    const uint64_t placeholder = NG_STUB_PLACEHOLDER, address = (uint64_t)(uintptr_t)s;
    uint8_t *at = memmem(code, stub_n, &placeholder, 8);
    EXPECT(at != NULL);
    if (at)
        memcpy(at, &address, 8);
    mprotect(code, 4096, PROT_EXEC);
    t->stub = (void *)code;
    alloc_calls = map_calls = unmap_calls = release_calls = 0;
    released_bytes = 0;
    free(stub), free(core);
}

static uint64_t file_sum(const char *path)
{
    size_t n;
    uint8_t *p = read_file(path, &n);
    uint64_t sum = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++)
        sum = (sum ^ p[i]) * 1099511628211ull;
    free(p);
    return sum;
}

/* one frame of the game: flip through the stub, then the loader's and the GPU's part */
static int frame(struct session *t, const char *core_path)
{
    struct ng_shared *s = t->s;
    t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
    const uint64_t before = game_flips;
    const uint64_t r = t->stub((uint64_t)(uintptr_t)&t->dcb, 2, 3, 4, 5, 6);
    EXPECT(game_flips == before + 1 && r == game_flips); /* the game's flip always runs, its result comes back */
    if (s->state == NG_ST_LOADED && !s->go) { /* the loader */
        EXPECT(s->image_sum == file_sum(core_path));
        EXPECT(mprotect((void *)(uintptr_t)s->region, s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
        s->go = 1;
    }
    if (t->dcb.up != t->dcb_words) { /* the GPU */
        const int rc = gpu_run(t->dcb_words, t->dcb.up);
        if (rc < 0) {
            printf("FAIL: the stand-in GPU refused the words: %d\n", rc);
            fails++;
        }
        return rc;
    }
    return 0;
}

/* one frame of the game while the core stays: the game's buffers 0 and 1 in turn */
static void stay_frame(struct session *t, int i)
{
    t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
    t->stub((uint64_t)(uintptr_t)&t->dcb, 2, (uint64_t)(i & 1), 4, 5, 6);
    if (t->s->state == NG_ST_LOADED && !t->s->go) {
        mprotect((void *)(uintptr_t)t->s->region, t->s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
        t->s->go = 1;
    }
    if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
        fails++;
}

/* one frame of the stand-in game with its UI layer (the UI tests). With `call`: the game's upscaler and the core's
 * snapshot after it, then the game's draw, its user data 0xc and 0xd naming the table of descriptors, then the end.
 * With `poll`: the loader, every 25th frame (twice a second). Then the flip */
struct ui_game {
    struct session *t;
    struct ng_apply *apply;
    uint8_t *context;
    uint32_t *render_words;
    const uint32_t *table;
    const struct ng_game *game;
    uint64_t ui_at;
    struct ng_ui seen;
    const char *remember; /* the loader's list of layers confirmed in earlier sessions (0: none) */
};
static void ui_game_frame(struct ui_game *ug, int i, int call, int poll)
{
    struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *cb = (void *)(ug->context + 0x12610);
    if (call) {
        ug->apply->calls++;
        ug->apply->busy++;
        if (ug->apply->fn_after) {
            cb->bottom = cb->up = ug->render_words, cb->down = cb->top = ug->render_words + 256;
            ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)ug->apply->fn_after)(ug->apply, (uint64_t)(uintptr_t)ug->context);
            uint32_t *at = cb->up;
            at[0] = 0xc0000000u | 2u << 16 | 0x76u << 8, at[1] = 0x0c;
            at[2] = (uint32_t)(uintptr_t)ug->table, at[3] = (uint32_t)((uint64_t)(uintptr_t)ug->table >> 32);
            at[4] = 0x40000000u;
        }
        ug->apply->busy--;
    }
    if (poll && i % 25 == 0)
        ng_ui_poll(ug->game, getpid(), ug->ui_at, self_rd, self_wr, ug->remember, &ug->seen);
    stay_frame(ug->t, i);
}

/* a chain packet (INDIRECT_BUFFER, chained) at w: the walk goes on at `to`, `words` long */
static void chain_to(uint32_t *w, const uint32_t *to, uint32_t words)
{
    w[0] = 0xc0000000u | 2u << 16 | 0x3fu << 8;
    w[1] = (uint32_t)(uintptr_t)to & ~3u, w[2] = (uint32_t)((uint64_t)(uintptr_t)to >> 32) & 0xffffu;
    w[3] = words | 1u << 20;
}

#include "inject_scene.h" /* scene changes: cuts and menus, with one and two added frames */

/* 9. 10-bit display buffers (core/hdr.c). One session of 3000 frames of the game: the registration says `format`,
 * the game's frames hold 10-bit words (or 8-bit pixels with alpha 0xff: `ten` 0), the setting hdr is `hdr` and
 * becomes 2 (always 8-bit) at frame 2200. The upscaler's blob reports from frame 600 on, so MOTION runs from then.
 * The game switching its HDR without registering again: `ten` HDR_TEN_DIP, 10-bit frames but 8-bit ones in frames
 * 1200..1699; HDR_TEN_OFF, 8-bit ones from 1200 on, and from 1500 on registered 8-bit; HDR_TEN_LATE, registered
 * 8-bit with 8-bit frames, then from 1200 on registered anew 10-bit with 10-bit frames (HDR switched on while the game
 * runs); HDR_TEN_BLACK, every word zero (nothing drawn yet) for the first 100 frames from the one core/hdr.c
 * hdr_hold first held, 10-bit frames after them; HDR_TEN_ONE8, 8-bit frames until the buffer test's first answer,
 * 10-bit ones after it;
 * HDR_TEN_UNSURE, 10-bit words in
 * 7 pixels of 10 and zero in the rest, which the buffer test cannot tell (each answer "cannot tell"); HDR_TEN_GAP,
 * 10-bit frames, but such a picture for the test's second answer (the frames core/hdr.c hdr_hold held 16 to 31: a dark
 * or partly empty picture early in the hold) */
enum { HDR_TEN_DIP = 2, HDR_TEN_OFF = 3, HDR_TEN_UNSURE = 4, HDR_TEN_GAP = 5, HDR_TEN_LATE = 6, HDR_TEN_BLACK = 7, HDR_TEN_ONE8 = 8 };
static int hdr_unforce_at; /* > 0: the setting hdr becomes 0 at this frame */
static int hdr_force_at;   /* > 0: the setting hdr becomes 1 at this frame */
static int hdr_rehold_now; /* the trial hdr_rehold (core/hdr.c poll) for the next session */
static uint64_t hdr_tsc_step; /* > 0: the next session runs on the drawn counter, this many ticks a read */
static int hdr_small_gpu;     /* the next session: 1 MiB of direct memory free, the core takes its small GPU block */
static int32_t hdr_avail_small(int64_t lo, int64_t hi, uint64_t align, int64_t *at, uint64_t *bytes)
{
    (void)lo, (void)hi, (void)align;
    *at = 0, *bytes = 0x100000; /* under the 2 MiB block and what must stay free: core/entry.c asks for 0x80000 */
    return 0;
}
struct hdr_result {
    int first_on;                     /* the frame at which the 10-bit path came on, -1 = never */
    uint32_t on, why, test, frames;   /* the core's report at frame 2199 */
    int warps, warps_hdr, blends, blends_hdr, overlays, overlays_hdr, sharpens, sharpens_hdr, post_copies;
    int passes, warp_frames, real_frames, doubles, wrong_mix, mixes_checked; /* frames 600..2199; the mix: all frames */
    int mixes_high;                   /* 10-bit mixes checked into NG buffers 2 and 3 (blocks 4 and 5) */
    int warps_after, warps_hdr_after, passes_after, warp_frames_after; /* frames 2300..2999 */
    int ui, ui_after;                 /* core/ui.c's passes (no UI layer here: the HUD check), frames 600..2199 and 2300.. */
    uint32_t copy, pauses;            /* the stage and the pauses for HDR (hdr_pauses) at frame 2199 */
    int paused_frames, first_paused;  /* frames 600..2199 the stage was paused; the first frame it was (-1 = none) */
    int warps_dip;                    /* resolves in frames 1200..1699 */
    int hud1, hud1_after;             /* the HUD check's half 1 (hud_fix 4), frames 600..2199 and 2300.. */
    uint32_t hud_flags, res_flags, hud_flags_after, res_flags_after; /* the UI flags seen, the same windows */
    uint32_t hud_by[6];               /* status hud_frames= (struct ng_ui), frames 600..2199 */
    int early_8bit;                   /* 8-bit passes (mix, resolve, sharpen, counter) in frames before the 10-bit path
                                       * came on, from frame 0, on a 10-bit registration with the frames 10-bit */
    int early_shown;                  /* frames before 600 with an added frame of NG's shown */
    uint32_t held, held_out;          /* hdr_held, hdr_held_out at frame 2199 (core/hdr.c hdr_hold) */
    int warped_wrong;                 /* frames 600..2199 MOTION warped while the path was not the frames' encoding */
    uint64_t gpu_bytes;               /* the core's GPU block */
};

static void hdr_session(struct session *t, const char *stub_path, const char *core_path, uint64_t format, int ten, int hdr,
                        struct hdr_result *out, uint32_t blocks)
{
    enum { BLOCK = 4096 * 8 * 4 };
    static struct ng_launch l;
    static uint8_t *game[2], *want;
    memset(&l, 0, sizeof l);
    memset(out, 0, sizeof *out);
    out->first_on = -1;
    l.magic = NG_LAUNCH_MAGIC;
    l.block_bytes = BLOCK;
    l.blocks = blocks;
    l.display_want = blocks > 4 ? NG_LAUNCH_SHOWN : 0; /* 6 blocks: four NG scan-out buffers, as the loader asks */
    l.expanded = 1;
    l.expand_calls = 1;
    l.game_count = 2;
    l.first_index = 2;
    l.handle = 2;
    l.attribute[1] = 256ull << 32, l.attribute[2] = 8;
    l.attribute[4] = format;
    for (uint32_t i = 0; i < blocks; i++)
        l.block_at[i] = (uint64_t)(uintptr_t)mmap(NULL, BLOCK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < 2; i++) {
        if (!game[i])
            game[i] = mmap(NULL, BLOCK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        l.game_buffer[i] = (uint64_t)(uintptr_t)game[i];
        overlay_into[i] = l.game_buffer[i];
    }
    if (!want)
        want = malloc(BLOCK);
    gpu_mode = GPU_RIGHT, flip_rate = 1, rate_calls = queue_now = 0, refuse_extra = 0;
    if (hdr_tsc_step)
        drawn_tsc_set(hdr_tsc_step);
    start(t, stub_path, core_path);
    if (hdr_small_gpu)
        t->s->fn_avail_direct = (uint64_t)(uintptr_t)hdr_avail_small;
    t->s->launch_at = (uint64_t)(uintptr_t)&l;
    t->s->tsc_hz = 3000000; /* the counter is drawn */
    t->s->stay = 1;
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.fps_counter = 1, t->s->cfg.sharpen = 40;
    t->s->cfg.hdr = hdr;
    t->s->cfg.hud_fix = hud_fix_now;
    t->s->cfg.hud = hud_now;
    t->s->cfg.hdr_rehold = hdr_rehold_now;
    t->s->cfg_set = 1;
    struct ng_apply *apply = (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET);
    memset(apply, 0, sizeof *apply);
    static uint8_t context[0x12700] __attribute__((aligned(16)));
    static uint32_t render_words[256];
    struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *render_cb = (void *)(context + 0x12610);
    blends = warps = motion_passes = overlays = 0;
    blends_hdr = warps_hdr = overlays_hdr = sharpens = sharpens_hdr = post_copies = 0;
    for (int i = 0; i < 8; i++)
        motion_words[i] = 0x11110000u + (uint32_t)i;
    motion_words[1] = 0xc1d00000u, motion_words[2] = 23u | 63u << 14;
    uint32_t warp0 = 0, real0 = 0;
    out->first_paused = -1;
    int warps_dip0 = 0, gap_at = -1;
    int polled = 0, answered = 0; /* frames since core/hdr.c first looked at one; its buffer test has given an answer */
    for (int i = 0; i < 3000; i++) {
        const uint64_t index = (uint64_t)(i & 1);
        uint32_t *px = (uint32_t *)game[index];
        const int ten_now = ten == HDR_TEN_DIP ? i < 1200 || i >= 1700 : ten == HDR_TEN_OFF ? i < 1200
                            : ten == HDR_TEN_LATE ? i >= 1200
                            : ten == HDR_TEN_UNSURE || ten == HDR_TEN_GAP ? 1
                            : ten == HDR_TEN_BLACK ? polled >= 100 : ten == HDR_TEN_ONE8 ? answered : ten;
        const int black = ten == HDR_TEN_BLACK && !ten_now; /* nothing drawn yet: every word zero */
        if (ten == HDR_TEN_GAP && gap_at < 0 && t->s->hdr_held == 16)
            gap_at = i; /* the next 16 frames make the second answer */
        const int unsure = ten == HDR_TEN_UNSURE || (ten == HDR_TEN_GAP && gap_at >= 0 && i < gap_at + 16);
        if (ten == HDR_TEN_LATE && i == 1200) /* the game registers its buffers anew, 10-bit */
            l.attribute[4] = 0x8100000022000000ull, l.expand_calls++;
        if (ten == HDR_TEN_OFF && i == 1500) /* the game registers its buffers anew, 8-bit */
            l.attribute[4] = 0x8000000022000000ull, l.expand_calls++;
        if (i == 1200)
            warps_dip0 = warps + warps_hdr;
        if (hdr_force_at && i == hdr_force_at)
            t->s->cfg.hdr = 1;
        if (hdr_unforce_at && i == hdr_unforce_at)
            t->s->cfg.hdr = 0;
        if (i == 1700)
            out->warps_dip = warps + warps_hdr - warps_dip0;
        for (uint32_t j = 0; j < BLOCK / 4; j++) /* opaque 10-bit words, or 8-bit pixels with alpha 0xff */
            px[j] = black || (unsure && j % 10 >= 7) ? 0u
                    : ten_now ? 3u << 30 | ((j * 7 + (uint32_t)i) & 1023) << 20 | ((j * 3) & 1023) << 10 | (((uint32_t)i * 5) & 1023)
                              : 0xff000000u | (j * 2654435761u + (uint32_t)i) >> 8;
        if (i == 600) {
            apply->magic = NG_APPLY_MAGIC;
            apply->words_at[NG_APPLY_MOTION] = 1;
            memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
            apply->words_at[NG_APPLY_DEPTH] = 1;
            apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
            blends = warps = motion_passes = overlays = 0;
            blends_hdr = warps_hdr = overlays_hdr = sharpens = sharpens_hdr = post_copies = 0;
            ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
            ui_hud1_run = 0, ui_hud_flags_or = resolve_ui_flags_or = 0;
            warp0 = t->s->warp_frames, real0 = t->s->real_frames;
            for (int k = 0; k < 6; k++)
                out->hud_by[k] = 0u - ((const struct ng_ui *)((const uint8_t *)t->s + NG_UI_OFFSET))->hud_frames[k];
        }
        if (i == 2200) {
            out->on = t->s->hdr_on, out->why = t->s->hdr_why, out->test = t->s->hdr_test, out->frames = t->s->hdr_frames;
            out->warps = warps, out->warps_hdr = warps_hdr, out->blends = blends, out->blends_hdr = blends_hdr;
            out->overlays = overlays, out->overlays_hdr = overlays_hdr, out->sharpens = sharpens;
            out->sharpens_hdr = sharpens_hdr, out->post_copies = post_copies, out->passes = motion_passes;
            out->warp_frames = (int)(t->s->warp_frames - warp0), out->real_frames = (int)(t->s->real_frames - real0);
            out->ui = ui_masks_run + ui_checks_run + ui_huds_run + ui_motions_run;
            out->hud1 = ui_hud1_run, out->hud_flags = ui_hud_flags_or, out->res_flags = resolve_ui_flags_or;
            for (int k = 0; k < 6; k++)
                out->hud_by[k] += ((const struct ng_ui *)((const uint8_t *)t->s + NG_UI_OFFSET))->hud_frames[k];
            out->copy = t->s->copy, out->pauses = t->s->hdr_pauses;
            out->held = t->s->hdr_held, out->held_out = t->s->hdr_held_out;
            out->gpu_bytes = t->s->gpu_bytes;
            t->s->cfg.hdr = 2; /* always 8-bit from here */
        }
        if (i == 2300) {
            warps = warps_hdr = motion_passes = 0;
            ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
            ui_hud1_run = 0, ui_hud_flags_or = resolve_ui_flags_or = 0;
            warp0 = t->s->warp_frames;
        }
        if (i >= 600) {
            apply->calls++;
            apply->busy++;
            if (apply->fn_after) {
                render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
            }
            apply->busy--;
        }
        flip_n = 0;
        const int mixed_hdr = blends_hdr;
        const int eight0 = blends + warps + sharpens + overlays;
        const uint32_t warped0 = t->s->warp_frames;
        t->dcb = (struct cb_head){ t->dcb_words, t->dcb_words + 4096, t->dcb_words, t->dcb_words + 4096 };
        t->stub((uint64_t)(uintptr_t)&t->dcb, 2, index, 4, 5, 6);
        if (t->s->state == NG_ST_LOADED && !t->s->go) {
            mprotect((void *)(uintptr_t)t->s->region, t->s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
            t->s->go = 1;
        }
        if (t->dcb.up != t->dcb_words && gpu_run(t->dcb_words, t->dcb.up) < 0)
            fails++;
        if (out->first_on < 0 && t->s->hdr_on)
            out->first_on = i;
        if (out->first_on < 0 && ten_now == 1 && (uint32_t)(l.attribute[4] >> 56) == 0x81u)
            out->early_8bit += blends + warps + sharpens + overlays - eight0;
        out->early_shown += i < 600 && flip_n == 2;
        polled += t->s->hdr_held != 0;
        answered |= t->s->hdr_held != 0 && t->s->hdr_test != NG_HDR_TEST_NONE;
        if (i >= 600 && i < 2200 && (uint32_t)ten_now != t->s->hdr_on)
            out->warped_wrong += (int)(t->s->warp_frames - warped0);
        if (i >= 600 && i < 2200) {
            out->doubles += flip_n == 2;
            out->paused_frames += t->s->copy == NG_COPY_PAUSED;
        }
        if (out->first_paused < 0 && t->s->copy == NG_COPY_PAUSED)
            out->first_paused = i;
        if (flip_n == 2 && blends_hdr != mixed_hdr) { /* the 10-bit mix: each channel the mean of the two frames' */
            for (uint32_t j = 0; j < BLOCK / 4; j++)
                ((uint32_t *)want)[j] = mean1010102(((const uint32_t *)game[0])[j], ((const uint32_t *)game[1])[j]);
            out->mixes_checked++;
            out->mixes_high += flip_log[0] - 2 >= 2;
            out->wrong_mix += memcmp((void *)(uintptr_t)l.block_at[ng_launch_shown((uint32_t)flip_log[0] - 2)], want, BLOCK) != 0;
        }
    }
    out->warps_after = warps, out->warps_hdr_after = warps_hdr, out->passes_after = motion_passes;
    out->warp_frames_after = (int)(t->s->warp_frames - warp0);
    out->ui_after = ui_masks_run + ui_checks_run + ui_huds_run + ui_motions_run;
    out->hud1_after = ui_hud1_run, out->hud_flags_after = ui_hud_flags_or, out->res_flags_after = resolve_ui_flags_or;
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core_path);
    EXPECT(t->s->state == NG_ST_STOPPED);
    if (hdr_tsc_step)
        drawn_tsc_set(0);
    for (uint32_t i = 0; i < blocks; i++)
        munmap((void *)(uintptr_t)l.block_at[i], BLOCK);
}

static void hdr_print(const char *what, const struct hdr_result *r)
{
    printf("  %s: first on %d, on %u why %u test %u frames %u; resolves %d / 10-bit %d, mix %d / %d, counter %d / %d, "
           "sharpen %d / %d of %d copies, passes %d for %d (+%d real), doubles %d, wrong mix %d of %d; after hdr=2: resolves %d / %d, "
           "passes %d for %d; ui passes %d, after %d; copy %u pauses %u paused %d from %d, resolves in the dip %d; held %u out %u, "
           "8-bit passes before on %d, frames with added ones before 600 %d, warped in the wrong encoding %d\n", what, r->first_on, r->on, r->why, r->test, r->frames, r->warps, r->warps_hdr, r->blends,
           r->blends_hdr, r->overlays, r->overlays_hdr, r->sharpens, r->sharpens_hdr, r->post_copies, r->passes, r->warp_frames,
           r->real_frames, r->doubles, r->wrong_mix, r->mixes_checked, r->warps_after, r->warps_hdr_after, r->passes_after, r->warp_frames_after, r->ui, r->ui_after,
           r->copy, r->pauses, r->paused_frames, r->first_paused, r->warps_dip, r->held, r->held_out, r->early_8bit, r->early_shown,
           r->warped_wrong);
}

#include "fsr3_test.h"
#include "inject_text.h" /* the text layer: stats, banner, intro, in SDR and 10-bit, with MOTION, FSR3 and scene changes */

/* a session with MOTION, as scene_session starts it: the upscaler's blob reports a 96 x 64 motion image each frame.
 * `hz`: the display's rate the core measures (0 = a vblank takes no time). motion_force: the start's force_120hz as the
 * loader gives it (struct ng_shared run_force). motion_row >= 0: the Frame Rates row (the setting mode) changed since
 * the start to this value; the start's mode stays `mode` (struct ng_shared run_mode) */
static int32_t motion_force, motion_row = -1;
static void motion_start(struct session *t, const char *stub, const char *core, struct ng_launch *l, struct scene_run *r,
                         int32_t mode, uint32_t hz)
{
    vblank_spin = hz ? 3000000 : 0;
    start(t, stub, core);
    t->s->launch_at = (uint64_t)(uintptr_t)l;
    t->s->stay = 1;
    t->s->tsc_hz = hz ? vblank_spin * hz : 3000000000ull;
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = motion_row >= 0 ? motion_row : mode;
    t->s->cfg_set = 1;
    t->s->run_mode = mode, t->s->run_force = motion_force;
    flip_rate = 1, rate_calls = queue_now = 0;
    *r = (struct scene_run){ t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, 1, 1.0f, 0 };
    struct ng_apply *a = r->apply;
    a->magic = NG_APPLY_MAGIC;
    a->words_at[NG_APPLY_MOTION] = 1;
    for (int i = 0; i < 8; i++)
        a->words[NG_APPLY_MOTION][i] = 0x55550000u + (uint32_t)i;
    a->words[NG_APPLY_MOTION][1] = 0xc1d00000u, a->words[NG_APPLY_MOTION][2] = 23u | 63u << 14; /* 96 x 64 */
    a->words_at[NG_APPLY_DEPTH] = 1;
    a->words[NG_APPLY_DEPTH][0] = 0x66660000u;
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= 8 && t->s->copy == NG_COPY_SHOWING);
}

/* the system's output functions for a Frame Rates change while the game runs (core/show.c change_step): the question
 * answers output_offer; with output_switch the request switches the display to 120 Hz (vblank_spin halved) a second of
 * the core's clock (output_tsc_hz) after it, as a TV takes its time: the core's re-measure must wait for it */
static int output_asks, output_requests, output_offer = 1, output_switch;
static int output_ask_rate = -1, output_request_rate = -1; /* the flip rate set when the last question, request came */
static int32_t fake_output_supported(int32_t handle, uint32_t what, const void *a, const void *b, const void *c)
{
    (void)handle, (void)a, (void)b, (void)c;
    output_asks += what == NG_OUTPUT_120HZ;
    output_ask_rate = flip_rate;
    return output_offer;
}
static int32_t fake_configure_output(int32_t handle, uint32_t what, const void *a, const void *b, const void *c)
{
    (void)handle, (void)a, (void)b, (void)c;
    output_requests += what == NG_OUTPUT_120HZ;
    output_request_rate = flip_rate;
    if (output_switch)
        output_switch_at = (sim_on ? drawn_tsc : rdtsc_now()) + output_tsc_hz;
    return 0;
}

/* asks the core for a Frame Rates change as loader/main.c mode_change does, and runs frames until it answered and the
 * stage shows again (or the core refused). Returns the core's answer (enum ng_change_why), -1 = none. change_early
 * counts frames where, once the stage was ended for the change, it showed again or a flip rate was set before the core
 * answered (core/show.c: the stage comes back only with the new mode) */
static int change_early;
static int change_run(struct session *t, struct scene_run *r, int32_t mode, uint32_t hz)
{
    t->s->change_mode = mode, t->s->change_hz = hz, t->s->change_back_on = 0;
    const uint32_t seq = t->s->change_done + 1;
    t->s->change_seq = seq;
    int paused = 0, rates = 0;
    /* until the change is done. A change that asked the output waits 2 s of the core's clock with no vblank waited for
     * (core/show.c change_step), and with the processor's own counter those pass only as the host runs: 200000 steps
     * were over before them on a host fast enough (4e "at 120 Hz" failed whenever this test ran alone and passed
     * beside the other tests of a parallel make). So past the steps the clock decides: 3 s of the core's. Read only
     * then, so the sessions with a drawn counter read it no more often than before */
    uint64_t t0 = 0;
    for (int i = 0; t->s->change_done != seq; i++) {
        if (i >= 200000) {
            const uint64_t now = rdtsc_now();
            if (!t0)
                t0 = now;
            if (now - t0 >= 3 * t->s->tsc_hz)
                break;
        }
        scene_step(r, 1, 0, 1.0f, -1);
        if (paused && t->s->change_done != seq && (t->s->copy == NG_COPY_SHOWING || rate_calls != rates))
            change_early++;
        if (!paused && t->s->copy == NG_COPY_PAUSED)
            paused = 1, rates = rate_calls;
    }
    for (int k = 0; k < 40 && t->s->copy != NG_COPY_SHOWING; k++)
        scene_step(r, 1, 0, 1.0f, -1);
    for (int k = 0; k < 4; k++)
        scene_step(r, 1, 0, 1.0f, -1);
    return t->s->change_done == seq ? t->s->change_why : -1;
}

/* the stage paused by `enabled` 0 and back: show_rate and the mode chosen again at the resume (core/show.c) */
static void mode_pause_resume(struct session *t, struct scene_run *r)
{
    t->s->cfg.enabled = 0, t->s->cfg_set = 1;
    for (int i = 0; i < 40 && t->s->copy != NG_COPY_PAUSED; i++)
        scene_step(r, 1, 0, 1.0f, -1);
    EXPECT(t->s->copy == NG_COPY_PAUSED);
    t->s->cfg.enabled = 1, t->s->cfg_set = 1;
    for (int i = 0; i < 40 && (t->s->copy != NG_COPY_SHOWING || t->s->added_per_frame == 0); i++)
        scene_step(r, 1, 0, 1.0f, -1);
    for (int i = 0; i < 4; i++)
        scene_step(r, 1, 0, 1.0f, -1);
}

#include "inject_grid.h" /* ps5-mvfg's time grid and the flip rate's reading, on a display that runs in time */

/* the review's findings, on the stand-in */
static void fix_tests(struct session *t, const char *stub, const char *core, struct ng_launch *l)
{
    struct scene_run r;
    const uint32_t blocks = l->blocks, want = l->display_want;
    for (int i = 4; i < 6; i++)
        if (!l->block_at[i])
            l->block_at[i] = (uint64_t)(uintptr_t)mmap(NULL, l->block_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    l->blocks = 6, l->display_want = 4;

    /* 1. the core fails while MOTION's snapshots run: the flip rate goes back at once. At the stop the stub takes the
     * snapshot's hook out and waits for the render thread to leave the core before its memory goes */
    motion_start(t, stub, core, l, &r, 0, 0);
    struct ng_apply *a = r.apply;
    EXPECT(flip_rate == 0 && a->fn_after != 0);
    nop_extra = 3; /* the space call moves the write pointer by more than it may */
    scene_step(&r, 1, 0, 1.0f, -1);
    nop_extra = 0;
    EXPECT(t->s->state == NG_ST_FAILED && t->s->fail == NG_FAIL_CMD_SPACE && flip_rate == t->s->rate_restore &&
           t->s->rate_restore_rc == 0 && a->fn_after != 0);
    a->busy = 1; /* the render thread is inside after_apply */
    t->s->stop = 1;
    frame(t, core);
    EXPECT(t->s->state == NG_ST_FAILED && a->fn_after == 0 && !(t->s->released & 1));
    a->busy = 0;
    frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED && a->fn_after == 0 && (t->s->released & 1));
    if (fails)
        printf("  fail: state %u fail %u/%lld rate %d restore %d released %u after %#llx\n", t->s->state, t->s->fail,
               (long long)t->s->detail, flip_rate, t->s->rate_restore, t->s->released, (unsigned long long)a->fn_after);

    /* 1b. a GPU some frames behind: every ring of tables has FRAME_RING (4) places, so no
     * frame of NG's is put while four are still on the GPU; the game's frames are shown as they are meanwhile. Then the
     * GPU catches up, runs every held frame as it was written, and MOTION goes on */
    motion_start(t, stub, core, l, &r, 0, 0);
    {
        t->s->cfg.sharpen = 40; /* POST's ring too */
        const uint32_t flips0 = t->s->show_flips, warps0 = t->s->warp_frames, full0 = t->s->ring_full;
        gpu_hold = 1;
        for (int i = 0; i < 10; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        gpu_hold = 0;
        EXPECT(t->s->show_flips - flips0 == 4 && t->s->ring_full - full0 == 6 && held_count >= 4);
        const uint32_t put = t->s->show_flips - flips0;
        EXPECT(gpu_release() == 0);
        for (int i = 0; i < 20; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(t->s->state == NG_ST_RUNNING && t->s->fail == 0 && t->s->warp_frames > warps0 + 20 && t->s->ring_full - full0 == 6);
        if (fails)
            printf("  ring: put %u while held, ring_full %u, held %d, warps %u -> %u\n", put, t->s->ring_full - full0,
                   held_count, warps0, t->s->warp_frames);
        t->s->cfg.sharpen = 0;
    }
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);

    /* 1c. a registration NG cannot ride (the system refused the larger one: expanded 0) for 170 flips while MOTION
     * shows: after LOST_FLIPS of them the stage pauses with the game's flip rate back, and it shows again once a
     * registration rides (core/show.c lost; before, the stage stayed SHOWING at NG's rate with nothing of NG's shown) */
    motion_start(t, stub, core, l, &r, 0, 0);
    {
        l->expanded = 0;
        for (int i = 0; i < 170; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        const uint32_t lost_copy = t->s->copy;
        const int lost_rate = flip_rate;
        l->expanded = 1;
        const uint32_t warps0 = t->s->warp_frames;
        for (int i = 0; i < 60; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(lost_copy == NG_COPY_PAUSED && lost_rate == (int)t->s->rate_restore && t->s->copy == NG_COPY_SHOWING);
        EXPECT(t->s->state == NG_ST_RUNNING && t->s->fail == 0 && t->s->warp_frames > warps0 + 20);
        if (fails)
            printf("  lost: copy %u rate %d (restore %d) back %u warps %u -> %u\n", lost_copy, lost_rate,
                   (int)t->s->rate_restore, t->s->copy, warps0, t->s->warp_frames);
    }
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);

    /* 2. the render size grows past MOTION's work memory: the old memory goes back only when no snapshot naming it
     * can still wait in the render thread's stream (a frame ahead: the one of this frame and the one before). And
     * POST's barriers run with it: their fence starts at 0 (the stand-in's wait compares all 64 bits) */
    motion_start(t, stub, core, l, &r, 0, 0);
    a = r.apply; /* each session has its own block */
    t->s->cfg.sharpen = 40;
    for (int i = 0; i < 4; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    const uint64_t old_base = t->s->motion_base, old_bytes = t->s->motion_bytes;
    const uint32_t warped = t->s->warp_frames;
    a->words[NG_APPLY_MOTION][2] = 63u | 255u << 14; /* 256 x 256 */
    uint64_t named[2] = { 0, 0 }; /* the work memory the snapshot of this frame and the frame before named */
    int early = 0, rested = 0;
    for (int i = 0; i < 40; i++) {
        const uint64_t base = t->s->motion_base, unmaps = (uint64_t)unmap_calls;
        const uint32_t snaps = t->s->snaps, warps0 = t->s->warp_frames;
        scene_step(&r, 1, 0, 1.0f, -1);
        named[1] = named[0];
        named[0] = t->s->snaps != snaps ? base : 0;
        early += (uint64_t)unmap_calls != unmaps && (unmapped_at == named[0] || unmapped_at == named[1]);
        rested += t->s->warp_frames == warps0;
    }
    EXPECT(early == 0 && rested >= 4 && t->s->motion_base != old_base && t->s->motion_bytes > old_bytes);
    EXPECT(t->s->warp_frames > warped + 20 && t->s->post_frames > 40 && post_passes >= 2 * (int)t->s->post_frames);
    if (fails)
        printf("  grow: early %d rested %d base %#llx -> %#llx bytes %#llx -> %#llx post %u/%d\n", early, rested,
               (unsigned long long)old_base, (unsigned long long)t->s->motion_base, (unsigned long long)old_bytes,
               (unsigned long long)t->s->motion_bytes, t->s->post_frames, post_passes);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED && t->s->released == 11);

    /* 2b. the same growth with the GPU as far behind as core/show.c lets it be (FRAME_RING - 1 = 3 frames, in order)
     * and the render thread a frame ahead of the flip (core/motion.c, SLOTS): the snapshot recorded before flip f is in
     * the stream of the game's frame f + 1, and the GPU writes the work memory it names when it runs that frame. The
     * old memory must not go back before that (MOTION_DRAIN flips after the last snapshot, as at the stage's end; with
     * WARP_SETTLE flips it went back while that frame still waited, and the ring's check did not stop it) */
    motion_start(t, stub, core, l, &r, 0, 0);
    a = r.apply;
    for (int i = 0; i < 4; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    gpu_lag = 3, lag_taken = lag_ran = 0;
    for (int i = 0; i < 12; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    {
        const uint64_t old = t->s->motion_base;
        const uint32_t full0 = t->s->ring_full, warped2 = t->s->warp_frames;
        a->words[NG_APPLY_MOTION][2] = 63u | 255u << 14; /* 256 x 256 */
        int waiting = 0, back_at = -1, back_frame = -1, back_ran = -1;
        int last_named = -1; /* the game's frame whose stream has the last snapshot that named the old memory */
        for (int i = 0; i < 40; i++) {
            const uint64_t base = t->s->motion_base, unmaps = (uint64_t)unmap_calls;
            const uint32_t snaps = t->s->snaps;
            const int ran = lag_ran, flip = lag_taken; /* the frames the GPU has run when this flip comes */
            scene_step(&r, 1, 0, 1.0f, -1);
            if (t->s->snaps != snaps && base == old)
                last_named = flip + 1;
            if ((uint64_t)unmap_calls != unmaps && unmapped_at == old) {
                back_at = i, back_frame = last_named, back_ran = ran;
                waiting += last_named >= ran; /* frames 0 .. ran - 1 have run: that one not yet */
            }
        }
        EXPECT(back_at >= 0 && waiting == 0 && t->s->ring_full == full0 && t->s->show_lag_max == 3);
        EXPECT(t->s->motion_base != old && t->s->warp_frames > warped2 + 10 && t->s->fail == 0);
        if (fails)
            printf("  grow, the GPU 3 frames behind: the old memory back at step %d, the last snapshot naming it in frame "
                   "%d, the GPU had run %d frames; ring full %u, lag max %u\n", back_at, back_frame, back_ran,
                   t->s->ring_full - full0, t->s->show_lag_max);
    }
    gpu_lag = 0;
    EXPECT(gpu_release() == 0);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED);

    /* 3. two added frames (40 to 120) and a frame where the mix stands in for MOTION: no frame writes a buffer the
     * frame before flipped (it may still wait in the queue) */
    motion_start(t, stub, core, l, &r, 1, 0);
    uint64_t before[2] = { ~0ull, ~0ull };
    int reused = 0, mixed = 0, wrong_mix = 0;
    for (int i = 0; i < 12; i++) {
        /* not MOTION: the mix. (The setting generator is live now: a generator that cannot run here, FSR3 at 1080p,
         * is MOTION at once. MOTION not reachable for a flip instead: the upscaler's hook gone) */
        r.apply->magic = i == 3 || i == 7 || i == 8 ? 0 : NG_APPLY_MAGIC;
        const int blends0 = blends;
        scene_step(&r, 1, 0, 1.0f, -1);
        const int ng = flip_n - 1; /* NG's flips, then the game's */
        for (int j = 0; j < ng && j < 2; j++)
            reused += flip_log[j] == before[0] || flip_log[j] == before[1];
        if (blends != blends0) {
            mixed++;
            wrong_mix += ng != 1 || blend_dst != l->block_at[ng_launch_shown((uint32_t)(flip_log[0] - l->first_index))];
        }
        before[0] = flip_log[0], before[1] = ng == 2 ? flip_log[1] : ~0ull;
    }
    EXPECT(reused == 0 && mixed == 3 && wrong_mix == 0 && t->s->added_per_frame == 2);
    if (fails)
        printf("  mode 1 mix: reused %d mixed %d wrong %d added %u\n", reused, mixed, wrong_mix, t->s->added_per_frame);
    t->s->cfg.generator = 0;
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);

    /* 3b. the same two added frames with MOTION's independent pairs side by side (the setting fsr3_cost 4, debug
     * build; off by default): per frame the resolve beside the Guard's first step and the Guard's last step beside the
     * second frame's clear, nothing else; the group check (hazard_test.h) finds no pass that uses what its group wrote */
    motion_start(t, stub, core, l, &r, 1, 0);
    t->s->cfg.fsr3_cost = 7;
    const int side0 = hz_side_motion, hazards0 = hz_hazards, warps0 = (int)t->s->warp_frames;
    for (int i = 0; i < 12; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    const int side = hz_side_motion - side0, pair_frames = (int)t->s->warp_frames - warps0;
    EXPECT(hz_hazards == hazards0 && pair_frames >= 10 && t->s->added_per_frame == 2);
    EXPECT(side >= 2 * pair_frames - 2 && side <= 2 * pair_frames);
    if (fails)
        printf("  mode 1 pairs: side by side %d pair_frames frames %d hazards %d (%s)\n", side, pair_frames, hz_hazards - hazards0, hz_first);
    /* pair (c): a camera cut (scenes 0, REAL), so the frame's two added frames are two resolves and nothing else, side
     * by side; the group check sees them */
    const int resolves0 = hz_side_resolves;
    for (int i = 0; i < 3; i++) {
        scene_step(&r, 1, 1, 1.0f, -1);
        scene_step(&r, 1, 0, 1.0f, -1);
        scene_step(&r, 1, 0, 1.0f, -1);
    }
    EXPECT(hz_hazards == hazards0 && hz_side_resolves - resolves0 >= 3);
    if (fails)
        printf("  mode 1 pairs at cuts: resolves side by side %d hazards %d (%s)\n", hz_side_resolves - resolves0,
               hz_hazards - hazards0, hz_first);
    t->s->cfg.fsr3_cost = 0;
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);

    /* 4. 30 to 60 on a 120 Hz output: each flip held 2 vblanks (flip rate 1), as ps5-mvfg's g_hold2. The mode is the
     * start's (struct ng_shared run_mode, from the loader); 40 to 120 there, and 30 to 60 at 60 Hz, flip at rate 0 */
    motion_start(t, stub, core, l, &r, 0, 120);
    EXPECT(flip_rate == 1 && t->s->added_per_frame == 1);
    t->s->cfg.mode = 1; /* the Frame Rates row changed while the game runs: with mode_now=0 (the default) the loader
                         * asks nothing, and it waits for the next start of the game */
    for (int i = 0; i < 4; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(flip_rate == 1 && t->s->added_per_frame == 1);
    mode_pause_resume(t, &r);
    EXPECT(flip_rate == 1 && t->s->added_per_frame == 1 && t->s->mode_live == 1 && t->s->copy == NG_COPY_SHOWING);
    { /* the hitch recorder's aim follows the stage's flip rate, not the setting now: 2 display frames x 2 vblanks */
        const struct ng_hitch *h = (const struct ng_hitch *)((const uint8_t *)t->s + NG_HITCH_OFFSET);
        const uint32_t aim = (uint32_t)(t->s->vblank_ticks * 4 * 1000000u / t->s->tsc_hz);
        EXPECT(h->count > 0 && h->aim_us == aim && aim > 30000 && aim < 36000);
        if (fails)
            printf("  hitch aim %u, want %u (vblank %llu ticks)\n", h->aim_us, aim, (unsigned long long)t->s->vblank_ticks);
    }
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED && flip_rate == t->s->rate_restore);
    motion_start(t, stub, core, l, &r, 1, 120);
    EXPECT(flip_rate == 0 && t->s->added_per_frame == 2);
    t->s->cfg.mode = 0; /* the other way: still 3 display frames x 1 vblank */
    for (int i = 0; i < 4; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    {
        const struct ng_hitch *h = (const struct ng_hitch *)((const uint8_t *)t->s + NG_HITCH_OFFSET);
        const uint32_t aim = (uint32_t)(t->s->vblank_ticks * 3 * 1000000u / t->s->tsc_hz);
        EXPECT(h->aim_us == aim && aim > 23000 && aim < 27000);
        if (fails)
            printf("  hitch aim %u, want %u (mode 1)\n", h->aim_us, aim);
    }
    /* tester issue 8 (beta1: "saving settings turns 40 to 120 into 30 to 60"): the row read 0 and the stage paused (a
     * save that registers the display anew, `enabled`, HDR); at the resume the stage runs the start's mode still, as
     * status.txt mode_run= and the row's text say. Before, the resume took the row's mode: 30 to 60, flip rate 1 */
    mode_pause_resume(t, &r);
    EXPECT(flip_rate == 0 && t->s->added_per_frame == 2 && t->s->mode_live == 2 && t->s->copy == NG_COPY_SHOWING);
    if (fails)
        printf("  mode after a pause: rate %d added %u live %u copy %u\n", flip_rate, t->s->added_per_frame,
               t->s->mode_live, t->s->copy);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    motion_start(t, stub, core, l, &r, 0, 60);
    EXPECT(flip_rate == 0 && t->s->added_per_frame == 1);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);

    /* 4c. the one proven case at the default force_120hz=1 (a PS5 Pro, SDR, 120 Hz granted, no VRR: both vblank waits of
     * the measure 8.34 ms and answered): the core runs as before force_120hz, by the real core's measure (core/tests.c):
     * the measure is its display frame, no flip check, 40 to 120 with two added frames at flip rate 0, 30 to 60 held 2
     * vblanks with one. A grant whose bare vblanks come at 60 Hz starts the flip check with force_120hz=1 only, the
     * display frame still the measure and one frame added until the flips show 120 Hz (the stand-in's flips have no
     * times: none do). launch_test pins the same decision over every state */
    {
        const struct ng_launch keep = *l;
        l->hz_want = 1, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = 0;
        static const struct {
            int32_t mode, force;
            uint32_t hz, check, added;
            int rate;
        } runs[] = {
            { 1, 1, 120, 0, 2, 0 }, { 0, 1, 120, 0, 1, 1 }, { 1, 0, 120, 0, 2, 0 },
            { 1, 1, 60, 1, 1, 0 },  { 0, 1, 60, 0, 1, 0 },  { 1, 0, 60, 0, 1, 0 },
        };
        for (unsigned i = 0; i < sizeof runs / sizeof runs[0]; i++) {
            motion_force = runs[i].force;
            motion_start(t, stub, core, l, &r, runs[i].mode, runs[i].hz);
            for (int k = 0; k < 4; k++)
                scene_step(&r, 1, 0, 1.0f, -1);
            const struct ng_shared *p = t->s;
            const int ok = p->vblank_ticks == p->vblank_measured && !p->vblank_forced && p->vblank_wait_rc == 0 &&
                           p->vblank_wait[0] && p->vblank_wait[1] && p->flip_check == runs[i].check &&
                           p->added_per_frame == runs[i].added && flip_rate == runs[i].rate &&
                           p->mode_live == (uint32_t)runs[i].mode + 1 && p->run_force == runs[i].force;
            EXPECT(ok);
            if (!ok)
                printf("  4c run %u: vblank %llu measured %llu forced %u rc %d check %u added %u rate %d live %u\n", i,
                       (unsigned long long)p->vblank_ticks, (unsigned long long)p->vblank_measured, p->vblank_forced,
                       p->vblank_wait_rc, p->flip_check, p->added_per_frame, flip_rate, p->mode_live);
            t->s->stop = 1;
            for (int k = 0; k < 40 && t->s->state != NG_ST_STOPPED; k++)
                frame(t, core);
        }
        motion_force = 0;
        *l = keep;
    }

    /* 4d. the row set to Unlocked since the start (cfg.mode 3), the start's mode 40 to 120 (run_mode 1): frames are
     * added, at flip rate 0 (core/show.c show_first_rate decides Unlocked by the start's mode only) */
    motion_row = 3;
    motion_start(t, stub, core, l, &r, 1, 120);
    motion_row = -1;
    for (int i = 0; i < 4; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(flip_rate == 0 && t->s->added_per_frame == 2 && t->s->mode_live == 2 && t->s->extra_flips > 0 &&
           t->s->copy == NG_COPY_SHOWING);
    if (fails)
        printf("  row Unlocked, start 40 to 120: rate %d added %u live %u extra %u copy %u\n", flip_rate,
               t->s->added_per_frame, t->s->mode_live, t->s->extra_flips, t->s->copy);
    t->s->stop = 1;
    for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);

    /* 4e. a Frame Rates change while the game runs (the switch mode_now=1: the loader asks, core/show.c change_step
     * answers at a frame of the game with the stage ended as at a pause), ps5-mvfg's Mode at once. A start made for 30
     * to 60 on a screen of 60 Hz that offers 120 Hz (the question put, no request): 40 to 120 asks for 120 Hz, the
     * output switches, the display is measured again and the stage comes back with two added frames at flip rate 0;
     * back to 30 to 60 with no request and no measure, held 2 vblanks; 60 to 120 on the grant, no request. The display
     * switches a second after the request (output_switch): the core measures again only after its 2 s, and the stage
     * stays ended (no flip of its, no flip rate set) until the core answered. Then a display at 120 Hz already: the
     * request goes, no measure again. force_120hz=2 on a screen that offers none: no request, the display frame taken
     * anew by the new mode (119.88 Hz). Then a screen of 60 Hz that offers none: 40 to 120 runs as 30 to 60 (the
     * question's "no", as at a start) */
    {
        const struct ng_launch keep = *l;
        l->fn_output_supported = (uint64_t)(uintptr_t)fake_output_supported;
        l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure_output;
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = -1;
        output_asks = output_requests = 0, output_offer = 1, output_switch = 1, change_early = 0;
        motion_start(t, stub, core, l, &r, 0, 60);
        output_tsc_hz = t->s->tsc_hz;
        const uint64_t slow = t->s->vblank_measured;
        EXPECT(flip_rate == 0 && t->s->added_per_frame == 1 && t->s->mode_live == 1 && slow);
        int why = change_run(t, &r, 1, 1);
        EXPECT(why == NG_CHANGE_APPLIED && output_asks == 1 && output_requests == 1 && l->hz_want == 1 &&
               l->hz_asked == 2 && l->hz_supported == 1 && l->hz_rc == 0 && t->s->run_mode == 1 && change_early == 0 &&
               t->s->change_did == (NG_CHANGE_DID_ASKED | NG_CHANGE_DID_REQUEST | NG_CHANGE_DID_MEASURED) &&
               t->s->change_hz_ticks > 0 && t->s->run_limit_back == 0);
        EXPECT(t->s->vblank_measured * 3 < slow * 2 && ng_display_120hz(t->s->vblank_ticks, t->s->tsc_hz) == 1 &&
               t->s->copy == NG_COPY_SHOWING && flip_rate == 0 && t->s->added_per_frame == 2 && t->s->mode_live == 2);
        if (fails)
            printf("  4e 30 -> 40: why %d asks %d requests %d hz %u/%u/%d/%d run %d measured %llu (was %llu) copy %u rate %d "
                   "added %u live %u\n", why, output_asks, output_requests, l->hz_want, l->hz_asked, l->hz_supported,
                   l->hz_rc, t->s->run_mode, (unsigned long long)t->s->vblank_measured, (unsigned long long)slow,
                   t->s->copy, flip_rate, t->s->added_per_frame, t->s->mode_live);
        const uint64_t fast = t->s->vblank_measured;
        why = change_run(t, &r, 0, 0);
        EXPECT(why == NG_CHANGE_APPLIED && output_asks == 1 && output_requests == 1 && t->s->vblank_measured == fast &&
               t->s->run_mode == 0 && flip_rate == 1 && t->s->added_per_frame == 1 && t->s->mode_live == 1);
        why = change_run(t, &r, 2, 0);
        EXPECT(why == NG_CHANGE_APPLIED && output_asks == 1 && t->s->run_mode == 2 && flip_rate == 0 &&
               t->s->added_per_frame == 1 && t->s->mode_live == 3 && t->s->change_did == 0 && change_early == 0);
        if (fails)
            printf("  4e then: why %d asks %d rate %d added %u live %u run %d early %d\n", why, output_asks, flip_rate,
                   t->s->added_per_frame, t->s->mode_live, t->s->run_mode, change_early);
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        EXPECT(t->s->state == NG_ST_STOPPED);
        /* the display at 120 Hz already (a start made for 30 to 60, no request then): the request goes, the 2 s pass, no
         * vblank is waited for again */
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = -1;
        output_asks = output_requests = 0, output_switch = 0;
        motion_start(t, stub, core, l, &r, 0, 120);
        const int waits0 = vblank_waits;
        why = change_run(t, &r, 1, 1);
        EXPECT(why == NG_CHANGE_APPLIED && output_requests == 1 && vblank_waits == waits0 &&
               t->s->change_did == (NG_CHANGE_DID_ASKED | NG_CHANGE_DID_REQUEST) && flip_rate == 0 &&
               t->s->added_per_frame == 2 && t->s->mode_live == 2 && change_early == 0);
        if (fails)
            printf("  4e at 120 Hz: why %d requests %d waits %d did %#x rate %d added %u\n", why, output_requests,
                   (int)(vblank_waits - waits0), t->s->change_did, flip_rate, t->s->added_per_frame);
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        /* force_120hz=2 on a 60 Hz screen that offers none: the question alone, and the new mode runs (NG_RUN_FORCED)
         * on 119.88 Hz in the measure's place, as a start made for it (display_take) */
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 0, l->hz_rc = -1;
        output_asks = output_requests = 0, output_offer = 0, motion_force = 2;
        motion_start(t, stub, core, l, &r, 0, 60);
        EXPECT(t->s->vblank_forced == 0 && ng_display_120hz(t->s->vblank_ticks, t->s->tsc_hz) == 0);
        why = change_run(t, &r, 1, 1);
        EXPECT(why == NG_CHANGE_APPLIED && output_asks == 1 && output_requests == 0 && t->s->change_did == NG_CHANGE_DID_ASKED &&
               t->s->vblank_ticks == ng_vblank_119hz(t->s->tsc_hz) && t->s->vblank_forced == 1 && t->s->run_limit_back == 0 &&
               flip_rate == 0 && t->s->added_per_frame == 2 && t->s->mode_live == 2);
        if (fails)
            printf("  4e forced: why %d did %#x vblank %llu forced %u rate %d added %u\n", why, t->s->change_did,
                   (unsigned long long)t->s->vblank_ticks, t->s->vblank_forced, flip_rate, t->s->added_per_frame);
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        motion_force = 0;
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 0, l->hz_rc = -1;
        output_asks = output_requests = 0, output_offer = 0;
        motion_start(t, stub, core, l, &r, 0, 60);
        why = change_run(t, &r, 1, 1);
        EXPECT(why == NG_CHANGE_APPLIED && output_asks == 1 && output_requests == 0 && l->hz_want == 1 &&
               l->hz_supported == 0 && l->hz_rc == -1 && t->s->run_mode == 1 && flip_rate == 0 &&
               t->s->added_per_frame == 1 && t->s->mode_live == 1 && t->s->copy == NG_COPY_SHOWING &&
               t->s->run_limit_back == 1); /* the game's own frame limit, as the next start, made for 30 to 60 */
        if (fails)
            printf("  4e no 120 Hz: why %d asks %d requests %d run %d rate %d added %u live %u\n", why, output_asks,
                   output_requests, t->s->run_mode, flip_rate, t->s->added_per_frame, t->s->mode_live);
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        /* the 120 Hz question alone (loader/main.c hz_question; core/show.c hz_ask_step): the stage ends as for a change,
         * the core puts the question at a frame of the game and answers it, sends no request, writes nothing of the
         * launch block and keeps its mode; the stage shows again. With the system's function not found: not put */
        l->hz_want = 0, l->hz_asked = 2, l->hz_supported = 1, l->hz_rc = -1;
        output_asks = output_requests = 0, output_offer = 0;
        motion_start(t, stub, core, l, &r, 0, 60);
        for (int pass = 0; pass < 2; pass++) {
            if (pass)
                l->fn_output_supported = 0;
            const uint32_t seq = t->s->hz_ask_done + 1;
            t->s->hz_ask_seq = seq;
            for (int i = 0; i < 2000 && t->s->hz_ask_done != seq; i++)
                scene_step(&r, 1, 0, 1.0f, -1);
            for (int k = 0; k < 40 && t->s->copy != NG_COPY_SHOWING; k++)
                scene_step(&r, 1, 0, 1.0f, -1);
            EXPECT(t->s->hz_ask_done == seq && t->s->hz_ask_put == !pass && t->s->hz_ask_offered == 0 && output_asks == 1 &&
                   output_requests == 0 && l->hz_want == 0 && l->hz_asked == 2 && l->hz_supported == 1 && l->hz_rc == -1 &&
                   t->s->run_mode == 0 && t->s->copy == NG_COPY_SHOWING);
            if (fails)
                printf("  4e question %d: done %u/%u put %d offered %d asks %d requests %d run %d copy %u\n", pass,
                       t->s->hz_ask_done, seq, t->s->hz_ask_put, t->s->hz_ask_offered, output_asks, output_requests,
                       t->s->run_mode, t->s->copy);
        }
        l->fn_output_supported = (uint64_t)(uintptr_t)fake_output_supported;
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        output_offer = 1, output_switch = 0;
        *l = keep;
        vblank_spin = 3000000;
    }

    /* 4b. Unlocked (mode 3, ps5-mvfg's UNLOCKED: his fps-unlock with no generated frame). No stage: the game's own
     * flips, at flip rate 0 while enabled is 1 (also on a 120 Hz output, where 30 to 60 would hold 1), its own rate
     * at enabled 0 and at the stop; nothing added although MOTION could run; its frames counted for the start's health.
     * The start's mode decides (run_mode 3), not the row changed since (cfg.mode 1: 40 to 120) */
    {
        start(t, stub, core);
        t->s->launch_at = (uint64_t)(uintptr_t)l;
        t->s->stay = 1;
        t->s->tsc_hz = vblank_spin * 120;
        t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = 1;
        t->s->run_mode = 3;
        t->s->cfg_set = 1;
        flip_rate = 1, rate_calls = queue_now = 0;
        r = (struct scene_run){ t, l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, 1, 1.0f, 0 };
        r.apply->magic = NG_APPLY_MAGIC;
        r.apply->words_at[NG_APPLY_MOTION] = 1;
        r.apply->words[NG_APPLY_MOTION][1] = 0xc1d00000u, r.apply->words[NG_APPLY_MOTION][2] = 23u | 63u << 14;
        r.apply->words_at[NG_APPLY_DEPTH] = 1;
        r.apply->words[NG_APPLY_DEPTH][0] = 0x66660000u;
        const uint32_t blends0 = (uint32_t)blends;
        for (int i = 0; i < 600; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(t->s->copy == NG_COPY_PAUSED && flip_rate == 0 && t->s->gpu_busy == 1);
        EXPECT(t->s->extra_flips == 0 && t->s->warp_frames == 0 && t->s->mix_frames == 0 && t->s->added_per_frame == 0 &&
               (uint32_t)blends == blends0 && t->s->show_flips > 100);
        if (fails)
            printf("  unlocked: copy %u rate %d busy %u extra %u warp %u mix %u shown %u\n", t->s->copy, flip_rate,
                   t->s->gpu_busy, t->s->extra_flips, t->s->warp_frames, t->s->mix_frames, t->s->show_flips);
        t->s->rate_restore = 1; /* the game's own rate, as measured: 30 at 60 Hz */
        t->s->cfg.enabled = 0;
        const uint32_t shown = t->s->show_flips;
        for (int i = 0; i < 4; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(flip_rate == 1 && t->s->show_flips == shown && t->s->copy == NG_COPY_PAUSED);
        EXPECT(t->s->off_why == NG_OFF_UNLOCKED && t->s->off_rate == -1); /* no game rate to hold: off_lock does nothing */
        t->s->cfg.enabled = 1;
        for (int i = 0; i < 4; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(flip_rate == 0 && t->s->extra_flips == 0 && t->s->gpu_busy == 1);
        /* a Frame Rates change asked while the game runs (mode_now=1): refused, Unlocked is the core's for its life
         * (the loader asks none from Unlocked: loader/screen.c ng_change_next) */
        t->s->change_mode = 1, t->s->change_hz = 1, t->s->change_seq = t->s->change_done + 1;
        for (int i = 0; i < 4; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        EXPECT(t->s->change_done == t->s->change_seq && t->s->change_why == NG_CHANGE_NOT_LIVE && t->s->run_mode == 3 &&
               t->s->extra_flips == 0 && flip_rate == 0);
        t->s->stop = 1;
        for (int i = 0; i < 40 && t->s->state != NG_ST_STOPPED; i++)
            frame(t, core);
        EXPECT(t->s->state == NG_ST_STOPPED && flip_rate == 1);
    }
    vblank_spin = 0;

    /* 5. scan-out buffers smaller than NG's blocks, or another pixel format: the stage is refused at its setup */
    const uint64_t attr1 = l->attribute[1], attr4 = l->attribute[4];
    for (int k = 0; k < 2; k++) {
        if (k == 0)
            l->attribute[1] = 128ull << 32; /* half the bytes */
        else
            l->attribute[4] = 0xc000000022000000ull; /* 16-bit float */
        start(t, stub, core);
        t->s->launch_at = (uint64_t)(uintptr_t)l;
        const int blends0 = blends;
        for (int i = 0; i < 400; i++)
            frame(t, core);
        EXPECT(t->s->copy == NG_COPY_UNFIT && t->s->copy_detail == -102 && blends == blends0 && t->s->show_flips == 0);
        l->attribute[1] = attr1, l->attribute[4] = attr4;
        t->s->stop = 1;
        frame(t, core);
    }
    l->blocks = blocks, l->display_want = want;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        printf("usage: inject_test <stub.bin> <core.img>\n");
        return 2;
    }
    static struct session t;
    EXPECT(hz_start(argv[2]) == 0); /* the shaders' bindings for the group check (tests/host/hazard_test.h) */
    debug_flavour = strstr(argv[2], "/debug/") != NULL;

    /* 1. everything right: 100 runs, 100 passes */
    for (nop_extra = 0; nop_extra <= 1; nop_extra++) {
        gpu_mode = GPU_RIGHT, gpu_dispatches = 0;
        map_outside_window = 0, fail_alloc_at = 0;
        start(&t, argv[1], argv[2]);
        for (int i = 0; i < 1000; i++)
            frame(&t, argv[2]);
        EXPECT(t.s->state == NG_ST_RUNNING && t.s->fail == 0);
        EXPECT(t.s->probe_runs == 100 && t.s->probe_pass == 100 && gpu_dispatches == 100);
        EXPECT(done_markers == 100 * (nop_extra + 1)); /* every run ends with the write-back marker */
        EXPECT(t.s->probe == NG_PROBE_PASS && t.s->probe_max_diff <= 1);
        EXPECT(t.s->nop_delta == nop_extra && t.s->flips == 1000);
        EXPECT((t.s->gpu_base >> 32) == 2);
        /* the loader asks to stop: both blocks go back, the core is not called again, the game keeps flipping */
        const uint64_t region_bytes = t.s->region_bytes, gpu_bytes = t.s->gpu_bytes;
        t.s->stop = 1;
        for (int i = 0; i < 3; i++)
            frame(&t, argv[2]);
        EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 3 && t.s->release_rc == 0 && t.s->core_flip == 0);
        EXPECT(unmap_calls == 2 && release_calls == 2 && released_bytes == region_bytes + gpu_bytes && gpu_bytes != 0);
        EXPECT(t.s->flips == 1003);
        if (t.s->probe_pass != 100)
            printf("  state %u fail %u detail %lld runs %u pass %u wrong %u first %x got %08x want %08x\n", t.s->state,
                   t.s->fail, (long long)t.s->detail, t.s->probe_runs, t.s->probe_pass, t.s->probe_wrong_pixels,
                   t.s->probe_first_bad, t.s->probe_got, t.s->probe_want);
    }
    nop_extra = 0;

    /* 2. one wrong pixel is found, and where */
    gpu_mode = GPU_ONE_WRONG_PIXEL;
    start(&t, argv[1], argv[2]);
    for (int i = 0; i < 20; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->probe_runs > 0 && t.s->probe_pass == 0 && t.s->probe_wrong_pixels == 1);
    EXPECT(t.s->probe_first_bad == (5u | 7u << 16) && t.s->probe_max_diff == 0x40);

    /* 3. a GPU that never answers: timeout, one run only, the game keeps flipping */
    gpu_mode = GPU_SILENT, gpu_dispatches = 0;
    start(&t, argv[1], argv[2]);
    for (int i = 0; i < 1000; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->probe == NG_PROBE_TIMEOUT && t.s->probe_runs == 0 && gpu_dispatches == 1 && t.s->state == NG_ST_RUNNING);
    t.s->stop = 1; /* ... and on stop the GPU memory stays: the GPU may still write it. Only the core's goes back */
    frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 1 && release_calls == 1);
    gpu_mode = GPU_RIGHT;

    /* 4. the system refuses memory once: the stub tries again on the next flip and all is well */
    start(&t, argv[1], argv[2]);
    fail_alloc_at = 1;
    for (int i = 0; i < 300; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_RUNNING && t.s->alloc_tries == 1 && t.s->probe_pass > 50);
    /* ... and refuses always: FAILED after 8 tries, and the game keeps flipping */
    start(&t, argv[1], argv[2]);
    fail_always = 1;
    for (int i = 0; i < 20; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_FAILED && t.s->fail == NG_FAIL_ALLOC && t.s->detail == (int32_t)0x80020023);
    EXPECT(t.s->alloc_tries == 8 && t.s->flips == 20);
    fail_always = 0, fail_alloc_at = 0;

    /* 5. GPU memory outside the 32-bit window: the core refuses before any dispatch */
    map_outside_window = 1, gpu_dispatches = 0;
    start(&t, argv[1], argv[2]);
    for (int i = 0; i < 10; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_FAILED && t.s->fail == NG_FAIL_GPU_WINDOW && t.s->detail == 0x70 && gpu_dispatches == 0);
    t.s->stop = 1; /* a core that failed gives everything back too */
    frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 3 && t.s->fail == NG_FAIL_GPU_WINDOW);
    map_outside_window = 0;

    /* 6. a missing image file */
    start(&t, argv[1], argv[2]);
    snprintf(t.s->image_path, sizeof t.s->image_path, "/nonexistent/core.img");
    for (int i = 0; i < 5; i++)
        frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_FAILED && t.s->fail == NG_FAIL_OPEN);
    t.s->stop = 1; /* the core's memory was taken before the file was opened: it goes back */
    frame(&t, argv[2]);
    EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 1 && unmap_calls == 1 && release_calls == 1);

    /* 7. a loader that never answers: the stub gives up after a while */
    start(&t, argv[1], argv[2]);
    t.dcb = (struct cb_head){ t.dcb_words, t.dcb_words + 4096, t.dcb_words, t.dcb_words + 4096 };
    for (int i = 0; i < 4000; i++)
        t.stub((uint64_t)(uintptr_t)&t.dcb, 0, 0, 0, 0, 0);
    EXPECT(t.s->state == NG_ST_FAILED && t.s->fail == NG_FAIL_GO_TIMEOUT);

    /* 8. M2b and M2c: with launch memory, after the probe a pattern test, the measuring, then 1200 frames of the
     * game with NG's mix of the last two frames flipped before the game's own */
    digest_on = 1;
    {
        enum { BLOCK = 4096 * 8 * 4 };
        static struct ng_launch l;
        memset(&l, 0, sizeof l);
        l.magic = NG_LAUNCH_MAGIC;
        l.block_bytes = BLOCK;
        l.blocks = 4;
        l.expanded = 1;
        l.expand_calls = 1;
        l.game_count = 2;
        l.first_index = 2;
        l.handle = 2; /* frame() passes 2 as the flip's handle */
        l.attribute[1] = 256ull << 32, l.attribute[2] = 8; /* shown size: two tiles, as many bytes as a block */
        l.attribute[4] = 0x8000000022000000ull; /* 8 bits a channel (SDR), as ps5-mvfg reads it */
        for (int i = 0; i < 4; i++)
            l.block_at[i] = (uint64_t)(uintptr_t)mmap(NULL, BLOCK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        uint8_t *game[2];
        for (int i = 0; i < 2; i++) {
            game[i] = mmap(NULL, BLOCK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            l.game_buffer[i] = (uint64_t)(uintptr_t)game[i];
            overlay_into[i] = l.game_buffer[i];
        }
        uint8_t *want = malloc(BLOCK);
        int shown = 0, wrong_index = 0, wrong_bytes = 0;
        /* 0: all right; 1: stopped half way; 2: the second flip refused; 3: as 0 with pair_drop (ps5-mvfg's queued-pair
         * drop): the frame whose hold runs out shows the game's frame alone, and the next takes the NG buffer it left */
        for (int round = 0; round < 4; round++) {
            gpu_mode = GPU_RIGHT, copies = blends = overlays = tile_copies = 0;
            tile_fault = round == 1; /* round 1: the display's layout is not what NG thinks, so nothing may draw into it */
            flip_rate = 1, rate_calls = vblank_waits = queue_now = 0;
            refuse_extra = round == 2;
            start(&t, argv[1], argv[2]);
            t.s->launch_at = (uint64_t)(uintptr_t)&l;
            /* the counter is off by default: this run checks its numbers */
            t.s->cfg.enabled = 1, t.s->cfg.queue = 2, t.s->cfg.guard = 1, t.s->cfg.fps_counter = 1;
            t.s->cfg.pair_drop = round == 3;
            t.s->cfg_set = 1;
            t.s->tsc_hz = 3000000; /* a second is short here: the counter's numbers change often */
            shown = wrong_index = wrong_bytes = 0;
            int rate_wrong = 0, alone = 0, alone_at = -1; /* alone: frames of the stage with the game's flip only */
            for (int i = 0; i < 2000; i++) {
                const uint64_t index = (uint64_t)(i & 1);
                memset(game[index], i & 0xff, BLOCK);
                game[index][5] = (uint8_t)(i >> 8);
                if ((round == 0 || round == 3) && i == 900)
                    queue_now = 9; /* flips pile up once: the game's thread waits them out, four display frames at most */
                if (round == 1 && t.s->show_flips == 300)
                    t.s->stop = 1;
                t.dcb = (struct cb_head){ t.dcb_words, t.dcb_words + 4096, t.dcb_words, t.dcb_words + 4096 };
                flip_n = 0;
                t.stub((uint64_t)(uintptr_t)&t.dcb, 2, index, 4, 5, 6);
                if (t.s->state == NG_ST_LOADED && !t.s->go) {
                    mprotect((void *)(uintptr_t)t.s->region, t.s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
                    t.s->go = 1;
                }
                if (t.dcb.up != t.dcb_words && gpu_run(t.dcb_words, t.dcb.up) < 0)
                    fails++;
                if (t.s->state == NG_ST_STOPPED)
                    break;
                rate_wrong += flip_rate != (t.s->copy == NG_COPY_SHOWING ? 0 : rate_calls ? t.s->rate_restore : 1);
                wrong_index += last_index != index; /* the last flip of a frame is the game's own, always */
                if (flip_n == 2) { /* NG's buffer first: it must hold the mix of this frame and the one before */
                    shown++;
                    wrong_index += flip_log[0] != 2 + (uint64_t)((shown - 1) & 1) || flip_log[1] != index;
                    for (int j = 0; j < BLOCK; j++)
                        want[j] = (uint8_t)((game[0][j] + game[1][j] + 1) / 2);
                    wrong_bytes += memcmp((void *)(uintptr_t)l.block_at[flip_log[0] - 2], want, BLOCK) != 0;
                } else {
                    wrong_index += flip_n != 1;
                    if (t.s->copy == NG_COPY_SHOWING && t.s->show_flips)
                        alone++, alone_at = i;
                }
            }
            EXPECT(t.s->probe_pass == 100 && t.s->copy_wrong == 0 && t.s->copy_detail == 0 && copies == 1);
            EXPECT(tile_copies == 1 && t.s->tile_tested == 1);
            if (round == 1)
                EXPECT(t.s->tile_wrong == 1 && t.s->tile_first_bad == (7 | 3 << 16) && overlays == 0); /* one texel one place too far */
            else
                EXPECT(t.s->tile_wrong == 0 && t.s->tile_stray == 0 && overlays == 0); /* the counter is text now */
            if (round == 0) /* its numbers; a frame 256 wide gets no text (inject_text.h draws it) */
                EXPECT(t.s->fps[3] == 1 && t.s->fps[0] > 0 && t.s->fps[1] == t.s->fps[0] && t.s->fps[2] >= 2 * t.s->fps[0] - 2 &&
                       t.s->fps[2] <= 2 * t.s->fps[0] + 2 && text_passes == 0);
            EXPECT(wrong_index == 0 && wrong_bytes == 0 && rate_wrong == 0 && flip_rate == t.s->rate_restore);
            EXPECT(t.s->gpu_keep == 0 && t.s->show_skipped == 0 && t.s->rate_rc == 0 && t.s->rate_restore_rc == 0);
            if (round == 0) {
                EXPECT(t.s->copy == NG_COPY_DONE && shown == 1200 && t.s->show_flips == 1200 && t.s->show_done == 1200);
                EXPECT(t.s->extra_flips == 1200 && blends == 1200 && rate_calls == 2 && t.s->gpu_busy == 0);
                EXPECT(t.s->shown_end - t.s->shown_start == 2400 + 1 && t.s->base_ticks && t.s->double_ticks);
                EXPECT(t.s->pace_waits == 7 && vblank_waits == 3 + 7 && t.s->queue_max == 5); /* 9: four waits in that frame, three in the next */
                /* the hold ran out once (5 still waiting, 2 let); without pair_drop that frame keeps its added frame */
                EXPECT(t.s->pace_full == 1 && t.s->pair_drops == 0 && alone == 0);
                { /* the hitch ring (core/hitch.c): an entry for each shown frame after the first, the mix's, in order */
                    const struct ng_hitch *h = (const struct ng_hitch *)((const uint8_t *)t.s + NG_HITCH_OFFSET);
                    const volatile struct ng_hitch_entry *e = &h->e[(h->count - 1) % NG_HITCH_RING], *e0 = &h->e[(h->count - 2) % NG_HITCH_RING];
                    EXPECT(h->count == 1199 && (e->word >> NG_HITCH_GEN_SHIFT & 3u) == 0 && (e->word & NG_HITCH_US_MASK) &&
                           e->at_ms >= e0->at_ms && h->worst_us && h->aim_us);
                    if (fails)
                        printf("  hitch: count %u late %u worst %u aim %u last %#x at %u\n", h->count, h->late, h->worst_us,
                               h->aim_us, e->word, e->at_ms);
                }
                t.s->stop = 1;
                frame(&t, argv[2]);
            } else if (round == 3) {
                /* the frame at 900 shows the game's frame alone (its mix ran: blends stay one a frame), once: the next
                 * frame's hold drains the rest (three waits) and it has its added frame again, in the NG buffer the
                 * dropped one left (wrong_index above checks the turn) */
                EXPECT(t.s->pace_full == 1 && t.s->pair_drops == 1 && alone == 1 && alone_at == 900);
                EXPECT(t.s->copy == NG_COPY_DONE && shown == 1199 && t.s->show_flips == 1200 && t.s->extra_flips == 1199);
                EXPECT(blends == 1200 && t.s->pace_waits == 7 && vblank_waits == 3 + 7);
                if (fails)
                    printf("  pair_drop: full %u drops %u alone %d at %d shown %d extra %u blends %d\n", t.s->pace_full,
                           t.s->pair_drops, alone, alone_at, shown, t.s->extra_flips, blends);
                t.s->stop = 1;
                frame(&t, argv[2]);
            } else if (round == 1) { /* the stub left the core in until the flip rate was back */
                EXPECT(t.s->show_flips == 300 && shown == 300 && rate_calls == 2);
            } else {
                EXPECT(t.s->copy == NG_COPY_REFUSED && shown == 0 && t.s->extra_flips == 0 && blends == 1 && rate_calls == 2);
                refuse_extra = 0; /* frame() flips index 3 */
                t.s->stop = 1;
                frame(&t, argv[2]);
            }
            EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 3);
            if (fails)
                printf("  tile: wrong %u first %#x stray %u overlays %d values %d %d %d\n", t.s->tile_wrong, t.s->tile_first_bad,
                       t.s->tile_stray, overlays, overlay_values[0], overlay_values[1], overlay_values[2]);
            if (fails)
                printf("  round %d: copy %u detail %d shown %d flips %u done %u extra %u blends %d rate calls %d waits %u/%d "
                       "queue max %u wrong index %d bytes %d rate %d state %u fail %u/%lld shown %llu\n",
                       round, t.s->copy, t.s->copy_detail, shown, t.s->show_flips, t.s->show_done, t.s->extra_flips, blends,
                       rate_calls, t.s->pace_waits, vblank_waits, t.s->queue_max, wrong_index, wrong_bytes, rate_wrong,
                       t.s->state, t.s->fail, (long long)t.s->detail,
                       (unsigned long long)(t.s->shown_end - t.s->shown_start));
        }
        refuse_extra = 0;
        free(want);

        /* the core stays: no end after 1200 frames; the setting `enabled` pauses and resumes; stop ends it. The game's
         * frames from here on: black (the rounds above left a byte >= 0xc0 in every pixel, which the buffer test takes
         * for 10-bit: on an 8-bit registration that pauses, core/hdr.c's veto, tested in hdr_pause_tests) */
        memset(game[0], 0, BLOCK), memset(game[1], 0, BLOCK);
        start(&t, argv[1], argv[2]);
        t.s->launch_at = (uint64_t)(uintptr_t)&l;
        t.s->stay = 1;
        t.s->cfg.enabled = 1, t.s->cfg.queue = 2, t.s->cfg.guard = 1;
        t.s->cfg_set = 1;
        flip_rate = 1, rate_calls = queue_now = 0;
        int doubles = 0, paused_doubles = 0;
        /* and the controller's blob is in the game (common/ng_pad.h): the core gives it Anti-Lag's function when the
         * stage can run, the game's simulation calls it before each read (here on the same thread, before each flip);
         * the setting anti_lag goes on at frame 1000 */
        struct ng_pad *pad = (struct ng_pad *)((uint8_t *)t.s + NG_PAD_OFFSET);
        pad->magic = NG_PAD_MAGIC;
        t.s->fn_usleep = (uint64_t)(uintptr_t)fake_usleep;
        t.s->cfg.anti_lag = 0;
        const uint64_t tsc_hz = t.s->tsc_hz;
        t.s->tsc_hz = 1000000000ull; /* Anti-Lag needs the clock's rate (no rate: it never waits) */
        int al_off = 0, al_on = 0, al_waiting = 0, pad_reads = 0;
        /* and the upscaler's blob is in the game: from frame 1500 on it reports a call per frame and a motion image,
         * so the added frames come from shaders/motion/warp; from 3500 on the upscaler rests (a menu): the mix again */
        struct ng_apply *apply = (struct ng_apply *)((uint8_t *)t.s + NG_APPLY_OFFSET);
        /* the render thread's context: its command buffer at 0x12610, the "state changed" byte at 0x12124 */
        static uint8_t context[0x12700] __attribute__((aligned(16)));
        static uint32_t render_words[256];
        struct { uint32_t *bottom, *top, *up, *down; uint64_t grow, grow_arg; uint32_t held; } *render_cb = (void *)(context + 0x12610);
        int snaps = 0;
        blends = warps = motion_passes = 0;
        ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
        for (int i = 0; i < 8; i++)
            motion_words[i] = 0x11110000u + (uint32_t)i;
        motion_words[1] = 0xc1d00000u, motion_words[2] = 23u | 63u << 14; /* 96 x 64: its copy fits a block of this test */
        for (int i = 0; i < 4000; i++) {
            if (i == 1500) {
                apply->magic = NG_APPLY_MAGIC;
                apply->words_at[NG_APPLY_MOTION] = 1;
                memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
                apply->words_at[NG_APPLY_DEPTH] = 1;
                apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
            }
            if (i >= 1500 && i < 3500) { /* the blob: the game's upscaler, then the core's snapshot on the render thread */
                apply->calls++;
                apply->busy++;
                if (apply->fn_after) {
                    render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                    ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                    snaps += render_cb->up != render_words && context[0x12124] == 1;
                }
                apply->busy--;
            }
            if (i == 2000) { /* the game made its motion image anew */
                motion_words[0]++;
                memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
            }
            if (pad->fn_before) { /* the game's read of the controller */
                ((void (*)(struct ng_pad *, int32_t))(uintptr_t)pad->fn_before)(pad, 1);
                pad_reads++;
            }
            if (i == 1000)
                t.s->cfg.anti_lag = 1;
            al_off += i > 10 && i < 1000 && t.s->copy == NG_COPY_SHOWING && t.s->al_state == NG_AL_OFF;
            al_on += i > 1001 && t.s->copy == NG_COPY_SHOWING && t.s->al_state == NG_AL_ON;
            al_waiting += i > 2502 && i < 3000 && t.s->al_state == NG_AL_WAITING;
            if (i == 2500)
                t.s->cfg.enabled = 0;
            if (i == 3000) {
                EXPECT(t.s->copy == NG_COPY_PAUSED && flip_rate == t.s->rate_restore && t.s->gpu_busy == 0);
                t.s->cfg.enabled = 1;
            }
            flip_n = 0;
            t.dcb = (struct cb_head){ t.dcb_words, t.dcb_words + 4096, t.dcb_words, t.dcb_words + 4096 };
            t.stub((uint64_t)(uintptr_t)&t.dcb, 2, (uint64_t)(i & 1), 4, 5, 6);
            if (t.s->state == NG_ST_LOADED && !t.s->go) {
                mprotect((void *)(uintptr_t)t.s->region, t.s->region_bytes, PROT_READ | PROT_WRITE | PROT_EXEC);
                t.s->go = 1;
            }
            if (t.dcb.up != t.dcb_words && gpu_run(t.dcb_words, t.dcb.up) < 0)
                fails++;
            doubles += flip_n == 2;
            paused_doubles += flip_n == 2 && i > 2502 && i < 3000;
        }
        EXPECT(t.s->copy == NG_COPY_SHOWING && flip_rate == 0 && rate_calls == 3 && paused_doubles == 0);
        EXPECT(doubles > 3000 && t.s->show_flips == (uint32_t)doubles && t.s->gpu_busy == 1);
        /* Anti-Lag: off, then on while the stage shows, waiting while paused; the stand-in GPU is done with each frame
         * before the next read, so nothing is in flight and no flip is due: no wait */
        EXPECT(pad->fn_before && pad_reads > 3900 && pad->busy == 0);
        EXPECT(al_off > 500 && al_on > 1400 && al_waiting > 450 && t.s->al_sleeps == 0 && usleep_calls == 0);
        EXPECT(t.s->al_margin_us == 3000 && t.s->al_bubbles == 0); /* (its measures here are the stand-in's own times) */
        if (fails)
            printf("  anti-lag: off %d on %d waiting %d sleeps %u usleeps %d state %u ren %u gpu %u ft %u\n", al_off, al_on,
                   al_waiting, t.s->al_sleeps, usleep_calls, t.s->al_state, t.s->al_ren_cpu_us, t.s->al_gpu_dt_us, t.s->al_ft_us);
        EXPECT(snaps > 1480 && t.s->snaps == (uint32_t)snaps && t.s->snap_refused == 0 && apply->fn_after);
        /* the resolve ran for every added frame once MOTION had its memory: from motion while the upscaler ran, the
         * game's frame as it is while it rested; before that the mix. 3 + 9 + 9 passes before each resolve from motion,
         * one more (the hole check) when the frame before had a snapshot too, and the Guard's five after it */
        EXPECT(t.s->warp_frames >= 1480 && t.s->warp_frames <= 1500 && (uint32_t)warps == t.s->warp_frames + t.s->real_frames &&
               warps + blends == doubles && t.s->mix_frames == (uint32_t)blends && t.s->real_frames > 400);
        EXPECT((uint32_t)motion_passes > t.s->warp_frames * 26 && (uint32_t)motion_passes <= t.s->warp_frames * 27 &&
               t.s->motion_bytes && t.s->motion_base);
        const uint64_t plain_motion_bytes = t.s->motion_bytes; /* MOTION's memory without a UI layer (the UI tests) */
        /* no UI layer named (the game profile's block is not there): no masks, no UI motion; the HUD check each frame */
        EXPECT(ui_masks_run == 0 && ui_checks_run == 0 && ui_motions_run == 0 && (uint32_t)ui_huds_run == t.s->warp_frames);
        if (fails)
            printf("  motion: resolves %d (from motion %u, real %u) blends %d doubles %d snaps %d passes %d ui %d %d %d %d\n", warps,
                   t.s->warp_frames, t.s->real_frames, blends, doubles, snaps, motion_passes, ui_masks_run, ui_checks_run,
                   ui_huds_run, ui_motions_run);
        /* stop: the snapshots end at once, NG's memory goes back only some frames of the game later */
        t.s->stop = 1;
        const int snaps_at_stop = snaps;
        int stop_frames = 0;
        for (; stop_frames < 40 && t.s->state != NG_ST_STOPPED; stop_frames++)
            frame(&t, argv[2]);
        EXPECT(stop_frames > 12 && stop_frames < 20 && snaps <= snaps_at_stop + 1);
        EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 11 && flip_rate == t.s->rate_restore && rate_calls == 4);
        EXPECT(pad->fn_before == 0 && pad->busy == 0); /* the stub took the core out of the controller's blob */
        t.s->tsc_hz = tsc_hz;
        if (fails)
            printf("  stay: copy %u doubles %d paused %d rate %d calls %d state %u\n", t.s->copy, doubles, paused_doubles,
                   flip_rate, rate_calls, t.s->state);

        scene_tests(&t, argv[1], argv[2], &l);
        fix_tests(&t, argv[1], argv[2], &l);
        grid_tests(&t, argv[1], argv[2], &l);
        memset(game[0], 0, BLOCK), memset(game[1], 0, BLOCK); /* black again: 8-bit to the buffer test (see above) */

        /* The game names its UI layer (core/ui.c, loader/uiscan.c): the render thread's words after the upscaler set user
         * data pointing at a table of descriptors, one of them the layer's. The loader's walk finds it and checks the
         * image is there; the core then runs the mask pass and its self-check each frame, turns the masks on after two
         * agreeing checks and runs UI motion before the resolves. When the game makes its images anew the layer is
         * dropped at once and found again, in the render thread's words from after the remake only (one more walk of
         * the loader: half a second). */
        {
            const struct ng_game *game = ng_games[0];
            uint32_t *table = mmap((void *)0x1000000000ull, 4096, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            uint8_t *image = mmap((void *)0x3000000000ull, 0x2000000, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
            EXPECT(table == (void *)0x1000000000ull && image == (void *)0x3000000000ull && game && game->ui_bytes);
            const uint64_t base = 0x3000000000ull;
            for (int i = 0; i < 8; i++)
                ui_layer_words[i] = game->ui_value[i];
            ui_layer_words[0] = (uint32_t)(base >> 8), ui_layer_words[1] |= (uint32_t)(base >> 40) & 0xff;
            ui_layer_words[7] = (uint32_t)((base + game->ui_meta) >> 16);
            EXPECT(ng_ui_layer_at(game, ui_layer_words) == base);
            memcpy(table + 8, ui_layer_words, 32); /* the layer's descriptor 32 bytes into the table */

            /* The loader alone (loader/uiscan.c), on a block of this process. Its walk: each piece of command buffer
             * once (the game's pieces form a ring: a chain may lead back), at most 1M words a walk, one walk a poll
             * (the newest note whose words are done) */
            {
                static uint32_t piece[3][8];
                struct ng_ui_scan_stats stats = { 0, 0, 0, 0 };
                uint32_t w[8];
                chain_to(piece[0], piece[1], 8);
                chain_to(piece[1], piece[0], 8); /* back to the first */
                EXPECT(ng_ui_scan(game, getpid(), self_rd, (uint64_t)(uintptr_t)piece[0], 8, w, &stats) == 0 && stats.links == 2);
                if (stats.links != 2)
                    printf("  ui walk, a ring of two pieces: %u links\n", stats.links);
                uint32_t *big = calloc(0x100000 + 4096, 4);
                for (uint32_t k = 0; k < 1000; k++) /* pieces 4 words apart, each 0xfffff words long, each to the next */
                    chain_to(big + 4 * k, big + 4 * (k + 1), 0xfffff);
                memset(&stats, 0, sizeof stats);
                EXPECT(big && ng_ui_scan(game, getpid(), self_rd, (uint64_t)(uintptr_t)big, 0xfffff, w, &stats) == 0 &&
                       stats.links <= 2 && stats.words <= 0x100000);
                if (stats.links > 2)
                    printf("  ui walk, long pieces: %u links, %u words\n", stats.links, stats.words);
                free(big);

                static struct ng_ui lb;
                const uint64_t lb_at = (uint64_t)(uintptr_t)&lb;
                /* four notes, each naming a piece with nothing in it: one walk, of the newest note but one */
                piece[2][0] = 0x40000000u;
                EXPECT(ng_ui_begin(game, getpid(), lb_at, self_wr) == 1);
                for (uint32_t i = 0; i < NG_UI_STARTS; i++)
                    lb.start[i] = (struct ng_ui_start){ (uint64_t)(uintptr_t)piece[2], 8, i };
                lb.note_seq = 2 * NG_UI_STARTS;
                ng_ui_poll(game, getpid(), lb_at, self_rd, self_wr, NULL, NULL);
                EXPECT(lb.scans == 1 && lb.links == 1 && lb.gen == 0);
                if (lb.links != 1)
                    printf("  ui poll, four notes: %u links\n", lb.links);
                /* The words the core reads are proven readable on every poll, and taken back at the first that finds
                 * the image gone: also after the core asked again (want) while it still used them, and between the
                 * loader's own walks */
                piece[2][0] = 0xc0000000u | 2u << 16 | 0x76u << 8, piece[2][1] = 0x0c;
                piece[2][2] = (uint32_t)(uintptr_t)table, piece[2][3] = (uint32_t)((uint64_t)(uintptr_t)table >> 32);
                piece[2][4] = 0x40000000u;
                for (int asked = 1; asked >= 0; asked--) {
                    EXPECT(ng_ui_begin(game, getpid(), lb_at, self_wr) == 1);
                    for (uint32_t i = 0; i < NG_UI_STARTS; i++)
                        lb.start[i] = (struct ng_ui_start){ (uint64_t)(uintptr_t)piece[2], 8, i };
                    lb.note_seq = 2 * NG_UI_STARTS;
                    ng_ui_poll(game, getpid(), lb_at, self_rd, self_wr, NULL, NULL);
                    const uint32_t gen1 = lb.gen;
                    EXPECT(gen1 == 1 && !memcmp((const void *)lb.words, ui_layer_words, 32));
                    lb.used_gen = gen1; /* the core reads them */
                    if (asked)
                        lb.want++;
                    ng_ui_poll(game, getpid(), lb_at, self_rd, self_wr, NULL, NULL);
                    ng_ui_poll(game, getpid(), lb_at, self_rd, self_wr, NULL, NULL);
                    EXPECT(lb.gen == gen1);
                    EXPECT(mprotect(image, 0x2000000, PROT_NONE) == 0);
                    ng_ui_poll(game, getpid(), lb_at, self_rd, self_wr, NULL, NULL);
                    EXPECT(lb.gen == gen1 + 1 && lb.words[0] == 0 && lb.words[1] == 0);
                    if (lb.words[0])
                        printf("  ui poll, image gone (asked again %d): gen %u words %08x\n", asked, lb.gen, lb.words[0]);
                    EXPECT(mprotect(image, 0x2000000, PROT_READ | PROT_WRITE) == 0);
                }
                ng_ui_reset();
            }

            /* The masks' buffer is taken only once the loader names a layer, apart from MOTION's memory; when the game
             * has no room for it, MOTION runs on without the masks */
            {
                start(&t, argv[1], argv[2]);
                t.s->launch_at = (uint64_t)(uintptr_t)&l;
                t.s->stay = 1;
                t.s->cfg.enabled = 1, t.s->cfg.queue = 2, t.s->cfg.guard = 1, t.s->cfg.ui_masks = 1;
                t.s->cfg_set = 1;
                flip_rate = 1, rate_calls = queue_now = 0;
                const uint64_t ui_at = (uint64_t)(uintptr_t)t.s + NG_UI_OFFSET;
                struct ng_ui *u = (struct ng_ui *)(uintptr_t)ui_at;
                EXPECT(ng_ui_begin(game, getpid(), ui_at, self_wr) == 1);
                apply = (struct ng_apply *)((uint8_t *)t.s + NG_APPLY_OFFSET);
                struct ui_game ug = { &t, apply, context, render_words, table, game, ui_at, { 0 }, NULL };
                ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
                motion_words[0] = 0x11110000u;
                uint64_t motion_at = 0;
                for (int i = 0; i < 1900; i++) {
                    if (i == 1500) {
                        apply->magic = NG_APPLY_MAGIC;
                        apply->words_at[NG_APPLY_MOTION] = 1;
                        memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
                        apply->words_at[NG_APPLY_DEPTH] = 1;
                        apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
                    }
                    if (!motion_at && t.s->motion_base) { /* MOTION has its memory: every take from now on is refused */
                        motion_at = t.s->motion_base;
                        EXPECT(t.s->motion_bytes == plain_motion_bytes && u->gen == 0);
                        fail_always = 1;
                    }
                    ui_game_frame(&ug, i, i >= 1500, i >= 1500);
                }
                fail_always = 0;
                EXPECT(motion_at && t.s->motion_base == motion_at && t.s->copy == NG_COPY_SHOWING && t.s->warp_frames > 300);
                EXPECT(u->gen >= 1 && u->no_room >= 1 && u->used_gen == 0 && u->on == 0 && t.s->uimask_base == 0);
                EXPECT(ui_masks_run == 0 && ui_checks_run == 0 && ui_motions_run == 0 && ui_huds_run > 300);
                if (fails)
                    printf("  ui buffer refused: gen %u no_room %u used %u masks %d warps %u motion %llx uimask %llx\n", u->gen,
                           u->no_room, u->used_gen, ui_masks_run, t.s->warp_frames, (unsigned long long)t.s->motion_base,
                           (unsigned long long)t.s->uimask_base);
                t.s->stop = 1;
                for (int i = 0; i < 40 && t.s->state != NG_ST_STOPPED; i++)
                    stay_frame(&t, i);
                EXPECT(t.s->state == NG_ST_STOPPED && (t.s->released & 8) && !(t.s->released & 16));
            }

            start(&t, argv[1], argv[2]);
            t.s->launch_at = (uint64_t)(uintptr_t)&l;
            t.s->stay = 1;
            t.s->cfg.enabled = 1, t.s->cfg.queue = 2, t.s->cfg.guard = 1, t.s->cfg.ui_masks = 1;
            t.s->cfg_set = 1;
            flip_rate = 1, rate_calls = queue_now = 0;
            const uint64_t ui_at = (uint64_t)(uintptr_t)t.s + NG_UI_OFFSET;
            struct ng_ui *u = (struct ng_ui *)(uintptr_t)ui_at, seen;
            EXPECT(ng_ui_begin(game, getpid(), ui_at, self_wr) == 1 && u->magic == NG_UI_MAGIC);
            apply = (struct ng_apply *)((uint8_t *)t.s + NG_APPLY_OFFSET);
            ui_masks_run = ui_checks_run = ui_huds_run = ui_motions_run = 0;
            motion_words[0] = 0x11110000u;
            uint32_t gen_before_remake = 0, motions_before_remake = 0, on_after_remake = 0;
            for (int i = 0; i < 2600; i++) {
                if (i == 1500) {
                    apply->magic = NG_APPLY_MAGIC;
                    apply->words_at[NG_APPLY_MOTION] = 1;
                    memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
                    apply->words_at[NG_APPLY_DEPTH] = 1;
                    apply->words[NG_APPLY_DEPTH][0] = 0x22220000u;
                }
                if (i >= 1500) {
                    apply->calls++;
                    apply->busy++;
                    if (apply->fn_after) {
                        render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                        ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                        /* the game's draw after the upscaler: user data 0xc and 0xd name the table, then the end */
                        uint32_t *at = render_cb->up;
                        at[0] = 0xc0000000u | 2u << 16 | 0x76u << 8, at[1] = 0x0c;
                        at[2] = (uint32_t)(uintptr_t)table, at[3] = (uint32_t)((uint64_t)(uintptr_t)table >> 32);
                        at[4] = 0x40000000u; /* type 1: the end */
                    }
                    apply->busy--;
                }
                if (i >= 1500 && i % 25 == 0) /* the loader, twice a second */
                    ng_ui_poll(game, getpid(), ui_at, self_rd, self_wr, NULL, &seen);
                if (i == 2200) { /* the game made its images anew: the layer goes at once, is found again, checked again */
                    gen_before_remake = u->gen;
                    motions_before_remake = (uint32_t)ui_motions_run;
                    EXPECT(u->on == 1 && u->used_gen == u->gen);
                    motion_words[0]++;
                    memcpy((void *)apply->words[NG_APPLY_MOTION], motion_words, 32);
                }
                if (i == 2205)
                    on_after_remake = u->on | (u->used_gen ? 2u : 0u);
                stay_frame(&t, i);
            }
            EXPECT(t.s->copy == NG_COPY_SHOWING && t.s->warp_frames > 1000 && apply->fn_after);
            EXPECT(seen.magic == NG_UI_MAGIC && seen.scans > 0 && seen.links > 0 && seen.tables > 0);
            EXPECT(!memcmp((const void *)u->words, ui_layer_words, 32) && u->used_gen == u->gen && u->gen >= 2);
            EXPECT(gen_before_remake >= 1 && on_after_remake == 0 && u->want >= 1 && u->on == 1);
            EXPECT(ui_masks_run > 950 && ui_checks_run == ui_masks_run && ui_huds_run > 1000);
            EXPECT(u->checks > 100 && u->agree == u->checks && u->mask_frames == (uint32_t)ui_masks_run);
            EXPECT(motions_before_remake > 0 && (uint32_t)ui_motions_run > motions_before_remake &&
                   (uint32_t)ui_motions_run == 2 * u->motion_frames);
            if (fails)
                printf("  ui: gen %u used %u want %u on %u checks %u agree %u few %u masks %d checks %d huds %d motions %d "
                       "scans %u links %u tables %u r %d\n", u->gen, u->used_gen, u->want, u->on, u->checks, u->agree,
                       u->few, ui_masks_run, ui_checks_run, ui_huds_run, ui_motions_run, seen.scans, seen.links,
                       seen.tables, u->last_r);
            /* MOTION's memory is what it is without a UI layer; the masks' buffer is apart, taken when it was named */
            EXPECT(t.s->motion_bytes == plain_motion_bytes && t.s->uimask_base && t.s->uimask_bytes >= (7ull << 20) &&
                   t.s->uimask_bytes <= (8ull << 20) && u->no_room == 0);
            if (t.s->motion_bytes != plain_motion_bytes)
                printf("  ui: MOTION's memory %#llx, without a layer %#llx\n", (unsigned long long)t.s->motion_bytes,
                       (unsigned long long)plain_motion_bytes);
            struct ui_game ug = { &t, apply, context, render_words, table, game, ui_at, { 0 }, NULL };
            /* flips without a call of the game's upscaler (a menu: a remake of its images is not seen there): no pass
             * reads the layer in them, and after two in a row it is dropped. Once the game calls again it is named,
             * proven readable and checked again before it is read */
            {
                const int masks0 = ui_masks_run, checks0 = ui_checks_run;
                const uint32_t want0 = u->want, used0 = u->used_gen;
                EXPECT(used0 != 0 && u->on == 1);
                ui_game_frame(&ug, 0, 0, 0);
                EXPECT(ui_masks_run == masks0 && ui_checks_run == checks0 && u->used_gen == used0 && u->want == want0);
                ui_game_frame(&ug, 1, 0, 0);
                EXPECT(ui_masks_run == masks0 && u->used_gen == 0 && u->on == 0 && u->want == want0 + 1);
                for (int i = 0; i < 40; i++)
                    ui_game_frame(&ug, i, 0, 1);
                EXPECT(ui_masks_run == masks0 && u->used_gen == 0 && u->want == want0 + 1);
                for (int i = 0; i < 150; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(ui_masks_run > masks0 + 50 && u->used_gen == u->gen && u->on == 1);
                if (fails)
                    printf("  ui, a menu: masks %d want %u (was %u) used %u on %u\n", ui_masks_run - masks0, u->want, want0,
                           u->used_gen, u->on);
            }
            /* the game registers its display buffers anew: the layer is dropped at once (the frame plans no mask
             * pass), once for that registration, and named again */
            {
                const int masks0 = ui_masks_run;
                const uint32_t want0 = u->want;
                l.expand_calls++;
                ui_game_frame(&ug, 0, 1, 0);
                EXPECT(ui_masks_run == masks0 && u->used_gen == 0 && u->on == 0 && u->want == want0 + 1);
                ui_game_frame(&ug, 1, 1, 0);
                EXPECT(u->want == want0 + 1);
                for (int i = 0; i < 150; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(ui_masks_run > masks0 + 50 && u->used_gen == u->gen && u->on == 1);
                if (fails)
                    printf("  ui, registered anew: masks %d want %u (was %u) used %u on %u\n", ui_masks_run - masks0, u->want,
                           want0, u->used_gen, u->on);
            }
            /* the self-check stays unsure (LOOK_AGAIN: 120 checks without agreement while the masks are off): the
             * layer is dropped while the loader looks again, nothing reads it meanwhile */
            {
                const uint32_t want0 = u->want;
                ui_check_bad = 1;
                int n = 0;
                for (; n < 400 && u->want == want0; n++)
                    ui_game_frame(&ug, n, 1, 0);
                EXPECT(n > 120 && u->want == want0 + 1 && u->on == 0 && u->used_gen == 0);
                const int masks0 = ui_masks_run;
                for (int i = 0; i < 5; i++)
                    ui_game_frame(&ug, i, 1, 0);
                EXPECT(ui_masks_run == masks0 && u->used_gen == 0);
                ui_check_bad = 0;
                for (int i = 0; i < 150; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(ui_masks_run > masks0 + 50 && u->used_gen == u->gen && u->on == 1);
                if (fails)
                    printf("  ui, unsure: frames %d want %u (was %u) used %u on %u masks %d\n", n, u->want, want0, u->used_gen,
                           u->on, ui_masks_run - masks0);
            }
            /* A layer confirmed in an earlier session (the loader's uimask-ok list, these exact words): the masks on at
             * once and kept on while the checks find too little UI to judge (a HUD mostly hidden: the owner's Pro
             * 2026-12-10, 3,404 of 3,623 checks); off after DISAGREE_OFF disagreeing checks, and then not on again from
             * the list in this session, only by agreeing checks. A layer not on the list waits for them as before */
            {
                char path[] = "/tmp/ng-uimask-ok-XXXXXX";
                const int fd = mkstemp(path);
                if (fd >= 0)
                    close(fd);
                uint32_t res[5][6]; /* gen, used, known, on, agree, few: not on the list, on it, disagreeing, again, agreeing */
                ui_check_few = 1;
                for (int step = 0; step < 5; step++) {
                    if (step == 1) { /* the list: another layer, then the words the loader named (as it writes them) */
                        FILE *f = fd >= 0 ? fopen(path, "w") : NULL;
                        EXPECT(f != NULL);
                        if (f) {
                            fprintf(f, "00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000 sdr\n");
                            for (int i = 0; i < 8; i++)
                                fprintf(f, "%08x ", u->words[i]);
                            fprintf(f, "sdr\n");
                            fclose(f);
                        }
                        ug.remember = path;
                    }
                    if (step == 2)
                        ui_check_few = 0, ui_check_bad = 1;
                    if (step == 3)
                        ui_check_bad = 0, ui_check_few = 1;
                    if (step == 4)
                        ui_check_few = 0;
                    if (step != 2 && step != 4)
                        u->want++; /* the core drops the layer and asks for it again (as core/ui.c forget does) */
                    for (int i = 0; i < 100; i++)
                        ui_game_frame(&ug, i, 1, 1);
                    const uint32_t r[6] = { u->gen, u->used_gen, u->known, u->on, u->agree, u->few };
                    memcpy(res[step], r, sizeof r);
                }
                ui_check_bad = ui_check_few = 0;
                ug.remember = NULL;
                unlink(path);
                EXPECT(res[0][1] == res[0][0] && res[0][2] == 0 && res[0][3] == 0); /* named, not known: off */
                EXPECT(res[1][1] == res[1][0] && res[1][0] > res[0][0] && res[1][2] == 1 && res[1][3] == 1 &&
                       res[1][4] == res[0][4] && res[1][5] > res[0][5]); /* known: on with no agreeing check */
                EXPECT(res[2][3] == 0);                                    /* disagreeing: off */
                EXPECT(res[3][1] == res[3][0] && res[3][0] > res[2][0] && res[3][2] == 1 && res[3][3] == 0); /* not again */
                EXPECT(res[4][3] == 1 && res[4][4] > res[3][4]);           /* agreeing checks: on */
                if (fails)
                    for (int step = 0; step < 5; step++)
                        printf("  ui, remembered layer step %d: gen %u used %u known %u on %u agree %u few %u\n", step,
                               res[step][0], res[step][1], res[step][2], res[step][3], res[step][4], res[step][5]);
            }
            /* The self-check's answers that are neither "agree" nor "disagree" (core/ui.c DISAGREE_OFF), with the masks
             * on and the layer proven in this session: r 0.87 on 128 points, no correlation on a dozen points, a frame
             * of one brightness (a fade to black). They change nothing, however many: three of any of them turned the
             * masks off before (the testers' reports of 1.0.0-beta7). Checks with no correlation on 128 points turn
             * the proven layer off after about a second of nothing else, not after three; unsure checks do not turn
             * it on again (the layer is dropped and named anew meanwhile: still off), agreeing ones do */
            {
                for (int i = 0; i < 30; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->on == 1);
                const uint32_t want0 = u->want;
                uint32_t got[3][3];
                for (int mode = 1; mode <= 3; mode++) {
                    const uint32_t unsure0 = u->unsure, few0 = u->few, dis0 = u->disagree;
                    ui_check_mode = mode;
                    int on_frames = 0;
                    for (int i = 0; i < 300; i++) {
                        ui_game_frame(&ug, i, 1, 1);
                        on_frames += u->on != 0;
                    }
                    got[mode - 1][0] = (uint32_t)on_frames, got[mode - 1][1] = u->unsure - unsure0, got[mode - 1][2] = u->few - few0;
                    EXPECT(on_frames == 300 && u->want == want0 && u->disagree == dis0);
                    EXPECT(mode == 3 ? u->few > few0 + 250 && u->unsure < unsure0 + 8 : u->unsure > unsure0 + 250);
                }
                ui_check_mode = 0;
                ui_check_bad = 1;
                int off_at = -1;
                for (int i = 0; i < 100 && off_at < 0; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    if (!u->on)
                        off_at = i;
                }
                EXPECT(off_at >= 24 && off_at <= 40);
                ui_check_bad = 0, ui_check_mode = 1;
                int on_frames = 0;
                for (int i = 0; i < 300; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    on_frames += u->on != 0;
                }
                EXPECT(on_frames == 0 && u->want > want0 && ng_ui_drop_count(u->drops, NG_UI_DROP_UNSURE) >= 1);
                ui_check_mode = 0;
                for (int i = 0; i < 60; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->on == 1 && u->used_gen == u->gen);
                if (fails)
                    printf("  ui, unsure answers: on/unsure/few %u/%u/%u %u/%u/%u %u/%u/%u, off at %d, on while unsure %d, "
                           "drops %08x, on %u\n", got[0][0], got[0][1], got[0][2], got[1][0], got[1][1], got[1][2],
                           got[2][0], got[2][1], got[2][2], off_at, on_frames, u->drops, u->on);
            }
            /* The reading of a disagreement on a dozen points (core/ui.c WEAK_OFF: the review's case of a wrong image
             * in a remembered layer's words, on for a whole session). The layer above was turned off by disagreeing
             * checks, so it has lost its proof, and 60 agreeing checks since have proven it again:
             *   - proven: such checks turn it off after WEAK_OFF_PROVEN of them (600), not before;
             *   - it lost its proof by that. On again by a few agreeing checks (not PROVEN_AT of them), the same
             *     checks turn it off after WEAK_OFF (150), and three with no correlation on 128 points do at once;
             *   - r 0.87 on 128 points, the testers' right layer, never does: 1000 such checks change nothing, and
             *     neither do 1000 checks of which every other one is such a one and the rest read no correlation on a
             *     dozen points (the count leaks: only more of the one kind than of the other turns the masks off) */
            {
                EXPECT(u->on == 1);
                ui_check_mode = 2;
                int weak_off = -1;
                for (int i = 0; i < 800 && weak_off < 0; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    if (!u->on)
                        weak_off = i;
                }
                ui_check_mode = 0;
                for (int i = 0; i < 400 && !u->on; i++) /* on again: the first agreeing checks */
                    ui_game_frame(&ug, i, 1, 1);
                const uint32_t on_again = u->on, agree0 = u->agree;
                ui_check_mode = 2;
                int weak_off2 = -1;
                for (int i = 0; i < 400 && weak_off2 < 0; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    if (!u->on)
                        weak_off2 = i;
                }
                const uint32_t agreed = u->agree - agree0;
                ui_check_mode = 0;
                for (int i = 0; i < 400 && !u->on; i++)
                    ui_game_frame(&ug, i, 1, 1);
                const uint32_t on_third = u->on;
                ui_check_bad = 1;
                int bad_off = -1;
                for (int i = 0; i < 100 && bad_off < 0; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    if (!u->on)
                        bad_off = i;
                }
                ui_check_bad = 0;
                for (int i = 0; i < 400 && !u->on; i++)
                    ui_game_frame(&ug, i, 1, 1);
                const uint32_t on_fourth = u->on;
                ui_check_mode = 1;
                int on_frames = 0;
                for (int i = 0; i < 1000; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    on_frames += u->on != 0;
                }
                int on_mixed = 0;
                for (int i = 0; i < 1000; i++) {
                    ui_check_mode = i % 2 ? 1 : 2;
                    ui_game_frame(&ug, i, 1, 1);
                    on_mixed += u->on != 0;
                }
                ui_check_mode = 0;
                /* the checks answer a few frames late: the frame counts are the check counts and those few */
                EXPECT(weak_off >= 595 && weak_off <= 615 && on_again == 1 && agreed < 8 && weak_off2 >= 145 &&
                       weak_off2 <= 165 && on_third == 1 && bad_off >= 2 && bad_off <= 12 && on_fourth == 1 &&
                       on_frames == 1000 && on_mixed == 1000);
                if (fails)
                    printf("  ui, weak answers: off at %d (proven), on %u, off at %d with %u agreeing since, on %u, off at "
                           "%d by 128 points, on %u, on %d of 1000 at r 0.87, on %d of 1000 mixed\n", weak_off, on_again,
                           weak_off2, agreed, on_third, bad_off, on_fourth, on_frames, on_mixed);
                for (int i = 0; i < 60; i++) /* as the cases below expect it: on, and proven */
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->on == 1 && u->used_gen == u->gen);
            }
            /* ... and a check that agrees starts that count anew: 400 such weak checks, a few frames that agree, 400
             * more leave the proven layer on (600 in a row turn it off, above) */
            {
                int on_a = 0, on_b = 0;
                ui_check_mode = 2;
                for (int i = 0; i < 400; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    on_a += u->on != 0;
                }
                ui_check_mode = 0;
                for (int i = 0; i < 20; i++)
                    ui_game_frame(&ug, i, 1, 1);
                ui_check_mode = 2;
                for (int i = 0; i < 400; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    on_b += u->on != 0;
                }
                ui_check_mode = 0;
                EXPECT(on_a == 400 && on_b == 400);
                if (fails)
                    printf("  ui, weak answers with agreeing ones between: on %d of 400, then %d of 400\n", on_a, on_b);
                for (int i = 0; i < 60; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->on == 1 && u->used_gen == u->gen);
            }
            /* A known layer and a menu that closes between two polls of the loader. The core's drop marks where the
             * render thread's notes were (drop_note, drop_want, then want); the first poll after the menu walks the
             * game's first frames after it, and the masks are on in the frame of that poll, as at the game's start. A
             * poll that took only the notes made after it saw the drop would walk nothing there and wait for the next */
            {
                char path[] = "/tmp/ng-uimask-ok-XXXXXX";
                const int fd = mkstemp(path);
                FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
                EXPECT(f != NULL);
                if (f) {
                    for (int i = 0; i < 8; i++)
                        fprintf(f, "%08x ", u->words[i]);
                    fprintf(f, "sdr\n");
                    fclose(f);
                }
                ug.remember = path;
                u->want++; /* named again, now with the list */
                for (int i = 0; i < 100; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->known == 1 && u->used_gen == u->gen && u->on == 1);
                const uint32_t want0 = u->want;
                ui_game_frame(&ug, 1, 0, 0);
                ui_game_frame(&ug, 2, 0, 0); /* the menu: two flips without a call, no poll */
                EXPECT(u->want == want0 + 1 && u->drop_want == u->want && u->drop_note == u->note_seq / 2 && u->on == 0 &&
                       u->used_gen == 0);
                int on_at = -1;
                for (int i = 1; i <= 60; i++) { /* the game again: the loader's next polls at 25 and 50 */
                    ui_game_frame(&ug, i, 1, 1);
                    if (on_at < 0 && u->on && u->used_gen == u->gen)
                        on_at = i;
                }
                EXPECT(on_at == 25 && u->known == 1 && u->want == want0 + 1);
                if (fails)
                    printf("  ui, a menu between two polls: on at frame %d (the poll at 25), known %u want %u (was %u)\n",
                           on_at, u->known, u->want, want0);
                ug.remember = NULL;
                unlink(path);
                u->want++; /* named again without the list, as the segments after this one expect */
                for (int i = 0; i < 150; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(u->known == 0 && u->used_gen == u->gen && u->on == 1);
            }
            /* ui_masks 0 (a user setting: so in the release build too): the layer is dropped at once and no pass reads
             * it, nor the self-check, nor UI motion; the HUD check goes on. Back to 1: only words the loader names again
             * are read, and the masks wait for this session's self-check again */
            {
                const int masks0 = ui_masks_run, checks0 = ui_checks_run, motions0 = ui_motions_run, huds0 = ui_huds_run;
                const uint32_t want0 = u->want;
                t.s->cfg.ui_masks = 0;
                for (int i = 0; i < 150; i++) {
                    if (i % 25 == 0)
                        ng_ui_poll(game, getpid(), ui_at, self_rd, self_wr, NULL, &seen);
                    apply->calls++;
                    render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                    ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                    uint32_t *at = render_cb->up;
                    at[0] = 0xc0000000u | 2u << 16 | 0x76u << 8, at[1] = 0x0c;
                    at[2] = (uint32_t)(uintptr_t)table, at[3] = (uint32_t)((uint64_t)(uintptr_t)table >> 32);
                    at[4] = 0x40000000u;
                    stay_frame(&t, i);
                }
                EXPECT(ui_masks_run == masks0 && ui_checks_run == checks0 && ui_motions_run == motions0 &&
                       ui_huds_run > huds0 + 100 && u->used_gen == 0 && u->on == 0 && u->want == want0 + 1);
                t.s->cfg.ui_masks = 1;
                uint32_t on_at = 0;
                for (int i = 0; i < 150; i++) {
                    if (i % 25 == 0)
                        ng_ui_poll(game, getpid(), ui_at, self_rd, self_wr, NULL, &seen);
                    apply->calls++;
                    render_cb->bottom = render_cb->up = render_words, render_cb->down = render_cb->top = render_words + 256;
                    ((void (*)(struct ng_apply *, uint64_t))(uintptr_t)apply->fn_after)(apply, (uint64_t)(uintptr_t)context);
                    uint32_t *at = render_cb->up;
                    at[0] = 0xc0000000u | 2u << 16 | 0x76u << 8, at[1] = 0x0c;
                    at[2] = (uint32_t)(uintptr_t)table, at[3] = (uint32_t)((uint64_t)(uintptr_t)table >> 32);
                    at[4] = 0x40000000u;
                    stay_frame(&t, i);
                    if (!on_at && u->on)
                        on_at = (uint32_t)ui_masks_run - (uint32_t)masks0;
                }
                EXPECT(ui_masks_run > masks0 + 50 && u->used_gen == u->gen && u->on == 1 && on_at >= 2);
                if (fails)
                    printf("  ui_masks 0 and back: masks %d checks %d motions %d huds %d want %u used %u on %u on after %u masks\n",
                           ui_masks_run - masks0, ui_checks_run - checks0, ui_motions_run - motions0, ui_huds_run - huds0,
                           u->want, u->used_gen, u->on, on_at);
            }
            /* the setting hud 2 (HUD Rules None) with the layer in use: no HUD rule in any block (UI_HUD 16), the HUD
             * check's half 0 once a frame all the same, for the minimap's size (UI motion's box, POST's 10-bit pass),
             * no half 1; the mask pass, its check and UI motion as before */
            {
                const int masks0 = ui_masks_run, huds0 = ui_huds_run, motions0 = ui_motions_run;
                const int32_t hud_was = t.s->cfg.hud;
                EXPECT(u->on == 1);
                t.s->cfg.hud = 2;
                ui_hud1_run = 0, ui_hud_flags_or = resolve_ui_flags_or = 0;
                for (int i = 0; i < 101; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(ui_huds_run == huds0 + 101 && ui_hud1_run == 0 && ui_masks_run == masks0 + 101 &&
                       ui_motions_run == motions0 + 202 && u->on == 1);
                EXPECT((ui_hud_flags_or & (2u | 16u)) == 2u && (resolve_ui_flags_or & (2u | 16u)) == 2u);
                if (fails)
                    printf("  ui, hud 2: HUD checks %d (half 1 %d) masks %d UI motion passes %d, flags %x, the resolves' %x\n",
                           ui_huds_run - huds0, ui_hud1_run, ui_masks_run - masks0, ui_motions_run - motions0,
                           ui_hud_flags_or, resolve_ui_flags_or);
                t.s->cfg.hud = hud_was;
                for (int i = 0; i < 20; i++)
                    ui_game_frame(&ug, i, 1, 1);
            }
            /* 10-bit buffers (core/hdr.c; here by the setting hdr=1). The layer is RGBA8 either way, so it stays named.
             * The change turns the masks off at once; the self-check, asked with UI_HDR and reading the frame as
             * 10-bit, agrees by the brightness alone (the stand-in counts no point marked, as there is no mark), and the
             * 10-bit resolve holds the UI by the masks of the masks' buffer. The HUD check's half 0 for the travel cue
             * and the minimap's size, which it reads from B's masks in every frame the mask pass ran in (UI_MASK_B in
             * its block, core/ui.c's buffer bound, the mask pass before it in the frame), also in the frames after the
             * change while the self-check has not agreed again; UI motion as with 8-bit buffers. Back to 8-bit: off at
             * once again, and on after this mode's checks agree */
            {
                const int masks0 = ui_masks_run, huds0 = ui_huds_run, motions0 = ui_motions_run;
                const uint32_t agree0 = u->agree, used0 = u->used_gen;
                ui_checks_hdr = ui_check_fmt_bad = resolve_hdr_exact = 0, resolve_hdr_ui_at = 0;
                ui_hud0_masks = ui_hud0_mask_bad = 0, ui_hud0_mask_at = 0;
                EXPECT(u->on == 1);
                t.s->cfg.hdr = 1;
                ui_game_frame(&ug, 0, 1, 0);
                const uint32_t on_at_ten = u->on;
                int on_after = -1;
                for (int i = 0; i < 200; i++) {
                    ui_game_frame(&ug, i, 1, 1);
                    if (on_after < 0 && u->on)
                        on_after = i;
                }
                EXPECT(t.s->hdr_on == 1 && on_at_ten == 0 && on_after >= 2 && u->on == 1 && u->used_gen == used0);
                EXPECT(ui_masks_run > masks0 + 150 && ui_checks_hdr > 150 && ui_check_fmt_bad == 0 && u->agree > agree0 + 150);
                EXPECT(ui_huds_run > huds0 + 150 && ui_motions_run > motions0 + 150);
                EXPECT(resolve_hdr_exact > 150 && resolve_hdr_ui_at == t.s->uimask_base);
                EXPECT(ui_hud0_masks > 150 && ui_hud0_mask_bad == 0 && ui_hud0_mask_at == t.s->uimask_base);
                if (fails)
                    printf("  ui, 10-bit: on %u (at the change %u, again after %d) masks %d checks %d (format wrong %d) agree %u "
                           "huds %d motions %d exact resolves %d\n", u->on, on_at_ten, on_after, ui_masks_run - masks0,
                           ui_checks_hdr, ui_check_fmt_bad, u->agree - agree0, ui_huds_run - huds0, ui_motions_run - motions0,
                           resolve_hdr_exact);
                /* POST's 10-bit pass takes the minimap's size from MOTION's HUD check (core/post.c post_hud_answer):
                 * its own block says Large from the frame after a check that answered so, the Default panel after
                 * one that did not. With the setting hud 2 the check's half 0 runs all the same while the layer is in
                 * use, for the size alone: once in each of these frames and no half 1, its block and the resolves'
                 * without the HUD rules (UI_HUD 16), UI motion's two halves as before, and POST's block says Large
                 * again. And the Default panel once no check has answered for a while (the stand-in leaves the word
                 * as it is from here on) */
                {
                    const int32_t sharpen_was = t.s->cfg.sharpen, hud_was = t.s->cfg.hud;
                    int large[4], other[4];
                    t.s->cfg.sharpen = 40;
                    for (int step = 0; step < 4; step++) {
                        hud0_says = step == 0 ? 1 : step == 1 ? 0 : step == 2 ? 1 : -1;
                        if (step == 2)
                            t.s->cfg.hud = 2;
                        const int huds_at = ui_huds_run, motions_at = ui_motions_run;
                        ui_hud1_run = 0, ui_hud_flags_or = resolve_ui_flags_or = 0;
                        for (int i = 0; i < 50; i++) {
                            if (i == 10)
                                sharpen_hdr_large = sharpen_hdr_default = sharpen_hdr_bad = 0;
                            ui_game_frame(&ug, i, 1, 1);
                        }
                        large[step] = sharpen_hdr_large, other[step] = sharpen_hdr_default;
                        EXPECT(sharpen_hdr_bad == 0 && large[step] + other[step] >= 40);
                        EXPECT(ui_huds_run == huds_at + 50 && ui_hud1_run == 0 && ui_motions_run == motions_at + 100);
                        EXPECT((resolve_ui_flags_or & 2u) && (ui_hud_flags_or & 16u) == (step < 2 ? 16u : 0u) &&
                               (resolve_ui_flags_or & 16u) == (step < 2 ? 16u : 0u));
                        if (fails)
                            printf("  post, 10-bit, step %d: HUD checks %d (half 1 %d) UI motion passes %d, flags %x, the "
                                   "resolves' %x\n", step, ui_huds_run - huds_at, ui_hud1_run, ui_motions_run - motions_at,
                                   ui_hud_flags_or, resolve_ui_flags_or);
                    }
                    EXPECT(large[0] >= 40 && other[0] == 0 && large[1] == 0 && large[2] >= 40 && other[2] == 0 && large[3] == 0);
                    if (fails)
                        printf("  post, 10-bit: Large / Default blocks %d / %d, %d / %d, %d / %d, %d / %d, bad %d\n", large[0],
                               other[0], large[1], other[1], large[2], other[2], large[3], other[3], sharpen_hdr_bad);
                    hud0_says = -1;
                    t.s->cfg.sharpen = sharpen_was, t.s->cfg.hud = hud_was;
                    for (int i = 0; i < 20; i++)
                        ui_game_frame(&ug, i, 1, 1);
                }
                const int checks_hdr = ui_checks_hdr;
                t.s->cfg.hdr = 0;
                ui_game_frame(&ug, 0, 1, 0);
                const uint32_t on_at_eight = u->on;
                for (int i = 0; i < 100; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(t.s->hdr_on == 0 && on_at_eight == 0 && u->on == 1 && ui_checks_hdr == checks_hdr && ui_huds_run > huds0 + 50);
                EXPECT(ui_check_fmt_bad == 0);
            }
            /* a known layer with 10-bit buffers: on at once too, with checks that find too little UI; then named again
             * without the list (as the segments after this one expect) */
            {
                char path[] = "/tmp/ng-uimask-ok-XXXXXX";
                const int fd = mkstemp(path);
                FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
                EXPECT(f != NULL);
                if (f) {
                    for (int i = 0; i < 8; i++)
                        fprintf(f, "%08x ", u->words[i]);
                    fprintf(f, "sdr\n");
                    fclose(f);
                }
                t.s->cfg.hdr = 1;
                for (int i = 0; i < 50; i++)
                    ui_game_frame(&ug, i, 1, 1);
                ui_check_few = 1;
                for (int i = 0; i < 10; i++) /* the checks still out (read a few frames later) agree */
                    ui_game_frame(&ug, i, 1, 1);
                const uint32_t gen0 = u->gen, agree0 = u->agree;
                ug.remember = path;
                u->want++;
                for (int i = 0; i < 100; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(t.s->hdr_on == 1 && u->gen > gen0 && u->used_gen == u->gen && u->known == 1 && u->on == 1 &&
                       u->agree == agree0);
                if (fails)
                    printf("  ui, known layer 10-bit: hdr %u gen %u (was %u) used %u known %u on %u agree %u (was %u)\n",
                           t.s->hdr_on, u->gen, gen0, u->used_gen, u->known, u->on, u->agree, agree0);
                ui_check_few = 0;
                /* the known layer's checks disagree while the buffers still count as 10-bit (the buffer test's frames
                 * after the game went to 8-bit), then the path is 8-bit with little HUD on screen: what the checks of
                 * the other format said about the layer does not count, the masks are on at once */
                {
                    ui_check_bad = 1;
                    for (int i = 0; i < 45; i++) /* a layer proven in this session: off after a second of them */
                        ui_game_frame(&ug, i, 1, 1);
                    EXPECT(u->on == 0);
                    ui_check_bad = 0, ui_check_few = 1;
                    t.s->cfg.hdr = 0;
                    const uint32_t want0 = u->want;
                    int on_frames = 0;
                    for (int i = 0; i < 400; i++) {
                        ui_game_frame(&ug, i, 1, 1);
                        on_frames += u->on != 0;
                    }
                    EXPECT(on_frames == 400 && u->want == want0);
                    ui_check_few = 0;
                    for (int i = 0; i < 30; i++)
                        ui_game_frame(&ug, i, 1, 1);
                    t.s->cfg.hdr = 1;
                    for (int i = 0; i < 30; i++)
                        ui_game_frame(&ug, i, 1, 1);
                }
                ug.remember = NULL;
                unlink(path);
                t.s->cfg.hdr = 0;
                u->want++;
                for (int i = 0; i < 150; i++)
                    ui_game_frame(&ug, i, 1, 1);
                EXPECT(t.s->hdr_on == 0 && u->known == 0 && u->used_gen == u->gen && u->on == 1);
            }
            /* words being written (gen marked busy) are not read: the layer in use stays, the passes keep its words
             * (the stand-in GPU refuses a mask pass with other words); then the same gen again: nothing changes */
            {
                const uint32_t gen0 = u->gen, used0 = u->used_gen;
                const int masks0 = ui_masks_run;
                u->gen = (gen0 + 7) | NG_UI_GEN_BUSY;
                u->words[0] ^= 0x100u;
                ui_game_frame(&ug, 0, 1, 0);
                ui_game_frame(&ug, 1, 1, 0);
                EXPECT(u->used_gen == used0 && ui_masks_run == masks0 + 2);
                u->words[0] ^= 0x100u;
                u->gen = gen0;
                ui_game_frame(&ug, 0, 1, 0);
                EXPECT(u->used_gen == used0 && u->on == 1 && ui_masks_run == masks0 + 3);
            }
            /* words from a walk the loader began before the core's last drop (gen_want behind want) are not taken: the
             * layer is dropped, nothing reads it */
            {
                const int masks0 = ui_masks_run;
                const uint32_t gen0 = u->gen;
                u->gen = (gen0 + 1) | NG_UI_GEN_BUSY;
                u->gen_want = u->want - 1;
                u->gen = gen0 + 1;
                ui_game_frame(&ug, 0, 1, 0);
                ui_game_frame(&ug, 1, 1, 0);
                EXPECT(u->used_gen == 0 && u->on == 0 && ui_masks_run == masks0);
                u->gen_want = u->want;
            }
            /* the image gone: the loader takes the words back (all zero), the core stops reading it */
            munmap(image, 0x2000000);
            for (int i = 0; i < 25 * 21; i++)
                ui_game_frame(&ug, i, 1, 1);
            const int masks_after = ui_masks_run;
            ui_game_frame(&ug, 0, 1, 0);
            EXPECT(u->words[0] == 0 && u->used_gen == 0 && ui_masks_run == masks_after);
            t.s->stop = 1;
            for (int i = 0; i < 40 && t.s->state != NG_ST_STOPPED; i++)
                stay_frame(&t, i);
            EXPECT(t.s->state == NG_ST_STOPPED && (t.s->released & 24) == 24); /* MOTION's memory and the masks' buffer */
            munmap(table, 4096);
            memset(ui_layer_words, 0, sizeof ui_layer_words);
        }

        /* a GPU that never answers the pattern test: nothing is ever shown */
        start(&t, argv[1], argv[2]);
        t.s->launch_at = (uint64_t)(uintptr_t)&l;
        gpu_mode = GPU_RIGHT;
        shown = 0;
        for (int i = 0; i < 700; i++) {
            if (t.s->probe_runs >= 100)
                gpu_mode = GPU_SILENT; /* from the pattern test on, the GPU answers nothing */
            frame(&t, argv[2]);
            shown += last_index != 3; /* frame() flips index 3: anything else was NG's doing */
        }
        EXPECT(t.s->copy == NG_COPY_STALLED && shown == 0 && t.s->gpu_keep == 1 && t.s->show_flips == 0);
        if (t.s->copy != NG_COPY_STALLED)
            printf("  copy %u shown %d keep %u flips %u runs %u\n", t.s->copy, shown, t.s->gpu_keep, t.s->show_flips, t.s->probe_runs);
        t.s->stop = 1;
        frame(&t, argv[2]);
        EXPECT(t.s->state == NG_ST_STOPPED && t.s->released == 1); /* the GPU memory stays: the GPU may still write it */
        gpu_mode = GPU_RIGHT;
    }
    digest_on = 0;
    printf("stream sum of test 8: %016llx\n", (unsigned long long)digest);

    /* 9. 10-bit display buffers */
    {
        struct hdr_result r;
        /* registered 10-bit and the frames are: the 10-bit path after three answers of the buffer test (16 frames
         * each), before MOTION starts. Every pass that reads or writes the game's frames then takes the 2_10_10_10
         * format: the 10-bit resolve, mix, counter and sharpening; the copy stays 8-bit (bytes as they are). No Guard:
         * 3 + 9 + 9 passes before each resolve, one more with the hole check */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 0, &r, 4);
        EXPECT(r.on == 1 && r.why == NG_HDR_TESTED && r.test == 1 && r.frames > 1400);
        EXPECT(r.first_on > 0 && r.first_on < 600 && r.mixes_checked > 100); /* the mix until MOTION starts */
        /* tester issue 2 (the yellow flash as frame generation starts with HDR on): until the path settled (three
         * answers, 48 frames) the game's frames as they are, as ps5-mvfg's copy mode; no 8-bit pass ever ran over the
         * 10-bit frames. Then the mix at once */
        EXPECT(r.early_8bit == 0 && r.held >= 47 && r.held <= 49 && r.held_out == 0 && r.early_shown > 150);
        EXPECT(r.warps == 0 && r.blends == 0 && r.overlays == 0 && r.sharpens == 0);
        EXPECT(r.warp_frames > 1500 && r.warps_hdr == r.warp_frames + r.real_frames && r.warps_hdr + r.blends_hdr == r.doubles);
        EXPECT(r.passes > 21 * r.warp_frames && r.passes <= 22 * r.warp_frames);
        EXPECT(r.overlays_hdr == 0 && r.sharpens_hdr == r.doubles && r.post_copies == r.doubles && r.wrong_mix == 0);
        /* hdr=2: back to the 8-bit passes at once, the Guard with them (its five passes again) */
        EXPECT(r.warps_hdr_after == 0 && r.warps_after == r.warp_frames_after && r.warp_frames_after > 600);
        EXPECT(r.passes_after > 26 * r.warp_frames_after && r.passes_after <= 27 * r.warp_frames_after);
        /* no UI layer is named here (core/ui.c): with 10-bit buffers and hud_fix at its default 4, ps5-mvfg's element
         * boxes (his default in HDR: the phone, the money, the bars, the popup and the notifications held while up),
         * the HUD check's half 0 (the travel cue and the holds) and half 1 (the votes) each frame, UI_BOXES and UI_HDR
         * in their blocks and the 10-bit resolve's; with 8-bit ones (hdr=2 from 2200) the HUD check each frame, no
         * half 1 and no UI_BOXES (the mark does their job there). Never paused (core/hdr.c) */
        EXPECT(r.hud1 == r.warp_frames && r.ui == 2 * r.warp_frames && r.ui_after == r.warp_frames_after);
        EXPECT((r.hud_flags & (64u | 256u)) == (64u | 256u) && (r.res_flags & 64u) && !(r.res_flags & 2u));
        EXPECT(!((r.hud_flags | r.res_flags) & 4096u)); /* hud_fix 16, the compass's box: off at the default */
        EXPECT(r.hud1_after == 0 && !((r.hud_flags_after | r.res_flags_after) & 64u));
        /* status hud_frames=: each game frame with added frames counted once, here all "10-bit by the minimap's place" */
        EXPECT(r.hud_by[2] == (uint32_t)r.warp_frames && !r.hud_by[0] && !r.hud_by[1] && !r.hud_by[3] && !r.hud_by[4] && !r.hud_by[5]);
        EXPECT(r.pauses == 0 && r.first_paused < 0 && r.copy == NG_COPY_SHOWING);
        if (fails)
            hdr_print("10-bit", &r);
        /* the same with hdr=1 (always 10-bit): on from the first frame shown, no buffer test, nothing held */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 1, &r, 4);
        EXPECT(r.on == 1 && r.why == NG_HDR_FORCED_ON && r.test == NG_HDR_TEST_NONE && r.warps == 0 && r.warps_hdr > 1500 &&
               r.ui == 2 * r.warp_frames && r.hud1 == r.warp_frames && (r.hud_flags & r.res_flags & 64u));
        EXPECT(r.held == 0 && r.early_8bit == 0);
        if (fails)
            hdr_print("hdr=1", &r);
        /* six blocks, four NG scan-out buffers (as the loader registers them): the mix into NG buffers 2 and 3 (blocks 4
         * and 5) takes the 10-bit tables too, so every mix shown is the mean of each 10-bit channel */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 1, &r, 6);
        EXPECT(r.on == 1 && r.blends == 0 && r.mixes_checked > 100 && r.mixes_high > 50 && r.wrong_mix == 0);
        EXPECT(r.ui == 2 * r.warp_frames && r.hud1 == r.warp_frames && (r.hud_flags & r.res_flags & 64u));
        if (fails)
            hdr_print("hdr=1, four NG buffers", &r);
        /* registered 8-bit and the frames are: 8-bit, the buffer test asked only for the veto and saying 8-bit */
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r, 4);
        EXPECT(r.on == 0 && r.why == NG_HDR_REGISTERED_8 && r.test == 0 && r.first_on < 0 && r.pauses == 0);
        EXPECT(r.held == 0 && r.held_out == 0); /* SDR: no hold (core/hdr.c hdr_hold is for a 10-bit registration only) */
        EXPECT(r.warps_hdr == 0 && r.blends_hdr == 0 && r.overlays_hdr == 0 && r.sharpens_hdr == 0 && r.warps > 1500);
        EXPECT(r.passes > 26 * r.warp_frames && r.passes <= 27 * r.warp_frames && r.ui == r.warp_frames);
        if (fails)
            hdr_print("registered 8-bit", &r);
        /* hud_fix (shaders/common/ng_hud.glsl), MOTION's HUD rules. At its default 4 with 8-bit buffers (above): no
         * hud_fix flag in any block, no half 1. 0 with 10-bit buffers: no element boxes, the HUD check's half 0 each
         * frame (the travel cue; no layer is named here, so no size of the minimap), as before 4 was the default */
        EXPECT(!((r.hud_flags | r.res_flags | r.hud_flags_after | r.res_flags_after) & (64u | 512u | 1024u | 4096u)) && r.hud1 == 0);
        hud_fix_now = 0;
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 0, &r, 4);
        hud_fix_now = NG_DEF_hud_fix;
        EXPECT(r.on == 1 && r.warp_frames > 1500 && r.hud1 == 0 && r.ui == r.warp_frames);
        EXPECT((r.hud_flags & 256u) && !((r.hud_flags | r.res_flags | r.hud_flags_after | r.res_flags_after) & 64u));
        EXPECT(r.passes > 21 * r.warp_frames && r.passes <= 22 * r.warp_frames); /* MOTION's own, as with 4 */
        EXPECT(r.hud1_after == 0 && r.ui_after == r.warp_frames_after);
        EXPECT(r.hud_by[2] == (uint32_t)r.warp_frames && !r.hud_by[0] && !r.hud_by[1] && !r.hud_by[3] && !r.hud_by[4] && !r.hud_by[5]);
        if (fails)
            hdr_print("10-bit, hud_fix=0", &r);
        /* 20 with 10-bit buffers: the compass's box beside the element boxes, its flag in the resolves' blocks while the
         * frames are 10-bit and not after (hdr=2 from 2200: 8-bit, where the rule per pixel by the mark runs); the passes
         * as with 4 (the rule is in the 10-bit resolve, no pass of its own) */
        hud_fix_now = 20;
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 0, &r, 4);
        hud_fix_now = NG_DEF_hud_fix;
        EXPECT(r.on == 1 && r.warp_frames > 1500 && r.hud1 == r.warp_frames && r.ui == 2 * r.warp_frames);
        EXPECT((r.res_flags & (64u | 4096u)) == (64u | 4096u) && !((r.hud_flags_after | r.res_flags_after) & (64u | 4096u)));
        if (fails)
            hdr_print("10-bit, hud_fix=20", &r);
        /* 3 with 8-bit buffers: the flag of bit 2 in the HUD check's and the resolves' blocks, no half 1; bit 1 is not
         * used (ps5-mvfg's nostillmean is same_place 2): every flag and pass as with 2 */
        static struct hdr_result r2;
        hud_fix_now = 2;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r2, 4);
        hud_fix_now = 3;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r, 4);
        hud_fix_now = NG_DEF_hud_fix;
        EXPECT(r.on == 0 && r.warps > 1500 && r.hud1 == 0 && r.ui == r.warp_frames);
        EXPECT((r.hud_flags & 512u) && (r.res_flags & 512u) && !((r.hud_flags | r.res_flags) & 64u));
        EXPECT(r.hud_flags == r2.hud_flags && r.res_flags == r2.res_flags && r.hud_flags_after == r2.hud_flags_after &&
               r.res_flags_after == r2.res_flags_after && r.passes == r2.passes && r.ui == r2.ui && r.hud1 == r2.hud1);
        /* no UI layer here, hud 0: "no layer in use" (the minimap's rings by place, the rest by the check) */
        EXPECT(r.hud_by[4] == (uint32_t)r.warp_frames && !r.hud_by[0] && !r.hud_by[2] && !r.hud_by[5]);
        if (fails)
            hdr_print("8-bit, hud_fix=3", &r);
        /* the setting hud 2 with no UI layer in use: no HUD rule in the resolves' blocks and no pass of core/ui.c's at
         * all (the HUD check's half 0 gives the minimap's size only while a layer is in use), with 8-bit and with 10-bit
         * buffers; status hud_frames= counts each frame as "none" */
        hud_now = 2;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r, 4);
        EXPECT(r.on == 0 && r.warps > 1500 && r.ui == 0 && r.ui_after == 0 && r.passes == r2.passes);
        EXPECT(!((r.res_flags | r.res_flags_after) & (16u | 64u)) && r.hud_by[1] == (uint32_t)r.warp_frames);
        if (fails)
            hdr_print("8-bit, hud=2", &r);
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 0, &r, 4);
        hud_now = NG_DEF_hud;
        EXPECT(r.on == 1 && r.warp_frames > 1500 && r.ui == 0 && r.ui_after == 0);
        EXPECT(!((r.res_flags | r.res_flags_after) & (16u | 64u)) && r.hud_by[1] == (uint32_t)r.warp_frames);
        if (fails)
            hdr_print("10-bit, hud=2", &r);
        /* 8 (ps5-mvfg's nearhudskip, the undo of his TEST 5Y): its flag in the resolves' blocks, nothing else; the passes
         * as with 2 (the HUD check's half 0 alone) */
        hud_fix_now = 8;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r, 4);
        hud_fix_now = NG_DEF_hud_fix;
        EXPECT(r.on == 0 && r.warps > 1500 && r.hud1 == 0 && r.ui == r.warp_frames && r.passes == r2.passes);
        EXPECT((r.res_flags & 1024u) && (r.res_flags_after & 1024u) && !((r.hud_flags | r.res_flags) & (64u | 512u)));
        if (fails)
            hdr_print("8-bit, hud_fix=8", &r);
        /* registered 8-bit, but the frames look 10-bit (ps5-mvfg's veto: the game switched HDR without registering, or
         * the test misreads the picture): never 10-bit, and after three such answers (48 frames) paused, the game's
         * own frames shown, nothing of NG's, until hdr=2 at 2200 forces 8-bit: then NG runs again by itself */
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 1, 0, &r, 4);
        EXPECT(r.on == 0 && r.why == NG_HDR_VETO && r.test == 1 && r.first_on < 0 && r.pauses == 1);
        EXPECT(r.copy == NG_COPY_PAUSED && r.first_paused > 0 && r.first_paused < 600 && r.paused_frames == 1600);
        EXPECT(r.warps == 0 && r.warps_hdr == 0 && r.doubles == 0 && r.ui == 0);
        EXPECT(r.warps_hdr_after == 0 && r.warps_after == r.warp_frames_after && r.warp_frames_after > 600);
        if (fails)
            hdr_print("registered 8-bit, 10-bit frames", &r);
        /* registered 10-bit and 10-bit (the path settled on 10-bit for this registration); then 8-bit frames without a
         * new registration (the game switched HDR off in its menu): the test turns the path to 8-bit, which is not how
         * NG's buffers were registered: paused at once, the dip's frames NG's no more. 10-bit frames again: on again */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_DIP, 0, &r, 4);
        EXPECT(r.on == 1 && r.why == NG_HDR_TESTED && r.pauses == 1 && r.copy == NG_COPY_SHOWING);
        EXPECT(r.first_paused > 1200 && r.first_paused < 1300 && r.paused_frames > 450 && r.paused_frames < 600);
        EXPECT(r.warps_dip < 100 && r.warps == 0 && r.warps_hdr > 900 && r.wrong_mix == 0);
        /* MOTION while the change is pending (core/hdr.c hdr_pending, as FSR3 and POST): from the test's first 8-bit
         * answer on the nearer game frame as it is, so only the frames before that answer (the test's 16, and one more:
         * it reads the game's buffer 0, which the game fills every other frame) were warped as 10-bit over the 8-bit
         * frames. Before, all until the path changed, three answers */
        EXPECT(r.warped_wrong <= 17);
        if (fails)
            hdr_print("10-bit, then 8-bit frames unregistered, then 10-bit", &r);
        /* the same, and the game registers 8-bit buffers at 1500: the pause ends with the new registration, 8-bit */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_OFF, 0, &r, 4);
        EXPECT(r.on == 0 && r.why == NG_HDR_REGISTERED_8 && r.pauses == 1 && r.copy == NG_COPY_SHOWING);
        EXPECT(r.first_paused > 1200 && r.first_paused < 1300 && r.paused_frames > 150 && r.paused_frames < 350);
        EXPECT(r.warps > 500 && r.warps_hdr > 500);
        if (fails)
            hdr_print("10-bit, then 8-bit frames, registered 8-bit", &r);
        /* registered 10-bit but the frames carry 8-bit alpha: the test says 8-bit, the path stays 8-bit */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 0, 0, &r, 4);
        EXPECT(r.on == 0 && r.why == NG_HDR_UNDECIDED && r.test == 0 && r.first_on < 0 && r.warps_hdr == 0 && r.warps > 1500);
        /* held until three answers in a row said 8-bit (48 frames), as for 10-bit: one answer does not settle the path */
        EXPECT(r.held >= 47 && r.held <= 49 && r.held_out == 0 && r.early_8bit == 0 && r.pauses == 0);
        if (fails)
            hdr_print("10-bit registered, 8-bit frames", &r);
        /* hdr=1 over 8-bit frames registered 10-bit, then hdr=0 at 1200 (the user's setting, not the game): the test
         * turns the path to 8-bit by itself, no pause (what the path settles on is learnt anew after the setting) */
        hdr_unforce_at = 1200;
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 0, 1, &r, 4);
        hdr_unforce_at = 0;
        EXPECT(r.on == 0 && r.why == NG_HDR_UNDECIDED && r.pauses == 0 && r.first_paused < 0 && r.first_on >= 0);
        EXPECT(r.warps > 900 && r.warps_hdr > 500 && r.copy == NG_COPY_SHOWING);
        EXPECT(r.held == 0); /* the path left 10-bit by hdr=1 runs on while the test decides (his forced vote stands too) */
        if (fails)
            hdr_print("hdr=1, then hdr=0 over 8-bit frames", &r);
        /* the same after hdr=0 had settled the path on 8-bit, hdr=1 from 600 on: the answer settled before the setting
         * changed is not learnt as how the buffers are registered (core/hdr.c reg_settled, anew after a change of the
         * setting), so the path hdr=1 left 10-bit is not taken for it, and no pause when the test turns it to 8-bit */
        hdr_force_at = 600, hdr_unforce_at = 1200;
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 0, 0, &r, 4);
        hdr_force_at = hdr_unforce_at = 0;
        EXPECT(r.on == 0 && r.why == NG_HDR_UNDECIDED && r.pauses == 0 && r.first_paused < 0 && r.copy == NG_COPY_SHOWING);
        if (fails)
            hdr_print("hdr=0, then hdr=1, then hdr=0 over 8-bit frames", &r);
        /* registered 10-bit, a picture the buffer test cannot tell: the hold ends after its 256 frames (ps5-mvfg's copy
         * mode has no end but an answer), then the 8-bit path as before it */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_UNSURE, 0, &r, 4);
        EXPECT(r.on == 0 && r.test == NG_HDR_TEST_UNSURE && r.held == 256 && r.held_out == 1);
        EXPECT(r.warps > 1500 && r.warps_hdr == 0 && r.copy == NG_COPY_SHOWING);
        if (fails)
            hdr_print("10-bit registered, the test never sure", &r);
        /* review: 10-bit frames, the second answer "cannot tell" (votes 1, then 0). That answer settles nothing: the hold
         * goes on until the path is 10-bit (five answers, 80 frames), and still no 8-bit pass ran over the 10-bit frames.
         * Before, it ended at the unsure answer (31 frames held) and 96 such passes ran. Nor is the registration learnt
         * as 8-bit from it (reg_on): before, the stage paused (NG_HDR_CHANGED) once the path was 10-bit, to the end */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_GAP, 0, &r, 4);
        EXPECT(r.on == 1 && r.first_on > 0 && r.early_8bit == 0 && r.held >= 78 && r.held <= 81 && r.held_out == 0);
        EXPECT(r.why == NG_HDR_TESTED && r.pauses == 0 && r.first_paused < 0 && r.copy == NG_COPY_SHOWING && r.warps_hdr > 1500);
        if (fails)
            hdr_print("10-bit, the second answer unsure", &r);
        /* registered 10-bit, nothing drawn for the first 100 frames the stage looks at (every word zero), then 10-bit
         * frames. A zero word is the same in both formats: the test cannot tell, the hold goes on, and the path turns
         * 10-bit three answers after the picture came (160 frames held at most), with no 8-bit pass over it and no
         * pause. Before, the first answer over the zero buffer said 8-bit and settled the path and the registration:
         * 8-bit passes over the 10-bit picture until the path changed, then the stage paused (NG_HDR_CHANGED) to the
         * end */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_BLACK, 0, &r, 4);
        EXPECT(r.on == 1 && r.why == NG_HDR_TESTED && r.first_on > 0 && r.first_on < 600 && r.early_8bit == 0);
        EXPECT(r.held >= 144 && r.held <= 161 && r.held_out == 0 && r.pauses == 0 && r.first_paused < 0);
        EXPECT(r.copy == NG_COPY_SHOWING && r.warps == 0 && r.warps_hdr > 1500 && r.warped_wrong == 0);
        if (fails)
            hdr_print("10-bit registered, nothing drawn at first, then 10-bit", &r);
        /* registered 10-bit, one answer of the test over 8-bit frames, then 10-bit frames: one 8-bit answer settles
         * nothing, held until the path is 10-bit (four answers, 64 frames). Before, that answer ended the hold and was
         * learnt as the registration's: 8-bit passes over the 10-bit frames, then paused (NG_HDR_CHANGED) to the end */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, HDR_TEN_ONE8, 0, &r, 4);
        EXPECT(r.on == 1 && r.why == NG_HDR_TESTED && r.early_8bit == 0 && r.held >= 63 && r.held <= 65 && r.held_out == 0);
        EXPECT(r.pauses == 0 && r.first_paused < 0 && r.copy == NG_COPY_SHOWING && r.warps_hdr > 1500 && r.warped_wrong == 0);
        if (fails)
            hdr_print("10-bit registered, one 8-bit answer, then 10-bit", &r);
        /* registered 8-bit, then anew 10-bit at 1200 with 10-bit frames (HDR switched on while the game runs). By
         * default as ps5-mvfg: no hold, NG's 8-bit passes run over the 10-bit frames until the path is 10-bit. With the
         * trial hdr_rehold=1 held as at the start until then: no 8-bit pass over them.
         * The first on the drawn counter, 300000 ticks a read (a frame of the game about half a second at the session's
         * 3 MHz): SETTLE_S passes before the test's first answer about the new buffers, 16 frames after the
         * registration, as for a game slow to flip then. The 8-bit answer about the buffers before is not learnt as
         * theirs (core/hdr.c reg_settled), so no pause when the path turns 10-bit. Before, it was, and the stage paused
         * (NG_HDR_CHANGED) to the end. The step is four times what that needs, so that fewer reads of the counter in a
         * frame still make the case. On the processor's own counter it hung on the host's load: 2 s at 3 MHz are
         * 6000000 ticks, and those 16 frames took 5700000 to 6000000 on an idle host */
        hdr_tsc_step = 300000;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, HDR_TEN_LATE, 0, &r, 4);
        hdr_tsc_step = 0;
        EXPECT(r.on == 1 && r.first_on > 1200 && r.first_on < 1300 && r.early_8bit > 0 && r.held == 0);
        EXPECT(r.held_out == 0 && r.pauses == 0 && r.copy == NG_COPY_SHOWING);
        if (fails)
            hdr_print("8-bit, then registered 10-bit", &r);
        hdr_rehold_now = 1;
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, HDR_TEN_LATE, 0, &r, 4);
        hdr_rehold_now = 0;
        EXPECT(r.on == 1 && r.first_on > 1200 && r.first_on < 1300 && r.early_8bit == 0 && r.held >= 47 && r.held <= 49);
        EXPECT(r.held_out == 0 && r.pauses == 0 && r.copy == NG_COPY_SHOWING);
        if (fails)
            hdr_print("8-bit, then registered 10-bit, hdr_rehold=1", &r);
        /* a format NG cannot read (16-bit float): NG shows nothing (core/show.c display_fits), no pass runs */
        hdr_session(&t, argv[1], argv[2], 0xc000000022000000ull, 1, 0, &r, 4);
        EXPECT(r.on == 0 && r.first_on < 0 && r.warps_hdr == 0 && r.warps == 0 && r.blends == 0 && r.passes == 0);
        if (fails)
            hdr_print("unreadable", &r);
        /* The small GPU block (core/entry.c: a game with under 2 MiB + 128 KiB of direct memory free gives the core
         * 0x80000, which has no room for the 10-bit shaders). Registered 10-bit and the frames are, hdr=0: the buffer
         * test says 10-bit, and no pass of NG's can read such frames here, so the game's frames are shown as they are,
         * the stage stays (found by the sweep: the test's answer was set back to 8-bit, which the next frame took
         * for a change of the game's HDR: "THE GAME'S HDR CHANGED" on screen, 38 pauses in 1600 frames, and an 8-bit mix
         * over the 10-bit frames each time the stage came back). hdr=2 at 2200: 8-bit by the setting, the mix again */
        hdr_small_gpu = 1;
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 0, &r, 4);
        EXPECT(r.gpu_bytes == 0x80000 && r.on == 0 && r.why == NG_HDR_NO_VARIANTS && r.test == 1 && r.frames == 0);
        EXPECT(r.pauses == 0 && r.first_paused < 0 && r.paused_frames == 0 && r.copy == NG_COPY_SHOWING);
        EXPECT(r.blends == 0 && r.warps == 0 && r.overlays == 0 && r.sharpens == 0 && r.doubles == 0 && r.held > 1600 &&
               r.held_out == 0);
        /* the 8-bit passes of the whole session: the 800 mixes after hdr=2, none over the 10-bit frames before it */
        EXPECT(r.blends_hdr == 0 && r.warps_hdr == 0 && r.overlays_hdr == 0 && r.sharpens_hdr == 0 && r.early_8bit == 800);
        if (fails)
            hdr_print("10-bit, the small GPU block", &r);
        /* the same with hdr=1 (always 10-bit): the frames are taken as 10-bit, so nothing of NG's over them either */
        hdr_session(&t, argv[1], argv[2], 0x8100000022000000ull, 1, 1, &r, 4);
        EXPECT(r.gpu_bytes == 0x80000 && r.on == 0 && r.why == NG_HDR_NO_VARIANTS && r.pauses == 0 && r.paused_frames == 0);
        EXPECT(r.blends == 0 && r.overlays == 0 && r.blends_hdr == 0 && r.doubles == 0 && r.held > 1600);
        if (fails)
            hdr_print("hdr=1, the small GPU block", &r);
        /* registered 8-bit and the frames are: the small block changes nothing, the mix each frame */
        hdr_session(&t, argv[1], argv[2], 0x8000000022000000ull, 0, 0, &r, 4);
        EXPECT(r.gpu_bytes == 0x80000 && r.on == 0 && r.why == NG_HDR_REGISTERED_8 && r.pauses == 0 && r.held == 0 &&
               r.doubles == 1600 && r.blends == r.doubles && r.blends_hdr == 0);
        if (fails)
            hdr_print("registered 8-bit, the small GPU block", &r);
        hdr_small_gpu = 0;
    }

    /* 9. FSR3 (generator 1): tests/host/fsr3_test.h */
    fsr3_tests(&t, argv[1], argv[2]);

    /* 10. the text layer: tests/host/inject_text.h */
    text_tests(&t, argv[1], argv[2]);

    /* 10. every group of passes in every session above: nothing read that the group wrote, nothing written beside a
     * pass that uses it (tests/host/hazard_test.h) */
    EXPECT(hz_hazards == 0 && hz_known > 10000);
    if (hz_hazards)
        printf("  groups: %d hazards, the first: %s\n", hz_hazards, hz_first);

    printf("%s inject_test (group check: %d passes, %d beside the one before)\n", fails ? "FAILED" : "ok", hz_known,
           hz_side_by_side);
    return fails != 0;
}
