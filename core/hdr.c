/* hdr.c - HDR output: the game's frames in 10-bit (2:10:10:10) display buffers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * With HDR output each pixel of the game's display buffers is one 32-bit word: three 10-bit channels and a 2-bit
 * alpha, not four bytes. NG's passes read and write those buffers; as 8-bit images they would mix packed words as
 * bytes (green and yellow frames). So with 10-bit buffers the passes get image descriptors with the 2_10_10_10
 * format word (gpu/ng_gpu.h NG_FMT_RGB10A2): the GPU decodes each texel on every read, filtered reads too, and
 * encodes on every write. That is ps5-mvfg's hardware path for FSR3 (Sword: his m3b3 fsr3_hw_hdr_prepare,
 * format word 50 on 3840 x 2160 images in the 64KB_R_X layout, seen working on a base PS5); his MOTION unpacked the
 * words in the shader only because his driver took no 10-bit storage image. NG writes its own descriptors.
 *
 * Three passes need more than the descriptor, because they tell the game's UI by its 8-bit alpha mark, which a
 * 2-bit alpha cannot carry: the resolve, the sharpening and the counter have 10-bit variants, the same source files
 * built with NG_HDR=1 (shaders/{motion,post,probe}/passes.txt). The mix needs none: it only mixes. MOTION's Character
 * guard is not run with 10-bit buffers (motion.c), as in ps5-mvfg (mvfg.inc guard_dispatch: MOTION's Guard is SDR
 * only; its last step leaves the game's UI alone by the 8-bit mark).
 *
 * When is it 10-bit? ps5-mvfg's rules (mvfg.inc, the poll around its line 1385; the detector mvfg_detect_hdr):
 *   - the setting `hdr`: 1 = always, 2 = never (his switches hdr / sdr: forced either way, the veto included);
 *   - else the pixel format the game registered its display buffers with (struct ng_launch attribute[4], his
 *     reg_shared attr1 +0x20): top byte 0x80 = 8 bits per channel, never 10-bit (the buffer test alone once took SDR
 *     frames for 10-bit on a base PS5: a flashing yellow wash); 0x81 = 10 bits registered, but a Pro at 13.00
 *     showed 0x81.. over 8-bit content, so the buffer test decides; anything else = a format the passes cannot read;
 *   - the buffer test: the top byte of 4096 pixels spread over the game's buffer. 8-bit buffers carry alpha there
 *     (0xff, or a value the game left); a 10-bit pixel has its 2-bit alpha in the top two bits (opaque: >= 0xc0)
 *     over six bits of a colour channel, so it varies with the picture. Three answers in a row must agree before
 *     the path changes (a black or a white screen says nothing).
 *     NG's own, where his has no rule: a pixel whose whole word is zero (a buffer not drawn yet, a cleared one, the
 *     spare rows) is the same in both formats, so it does not count for 8-bit. His test took a buffer of mostly such
 *     pixels for 8-bit: at a start that settled the path and the registration on 8-bit before the game's first
 *     picture, NG's 8-bit passes then ran over the 10-bit picture until the path changed, and the stage paused for a
 *     change of the game's that was none (NG_HDR_CHANGED).
 * Stricter than his where NG can afford it: only the 0x81 registration lets the test decide (he also let it decide
 * with nothing registered; NG's buffers ride on a registration, so there always is one). Until the test has agreed
 * three times, and in every case it is unsure, the path stays 8-bit. Before three answers in a row have agreed with
 * the path, 8-bit as 10-bit (in the core's life, or since a change of the setting hdr; with the trial hdr_rehold=1 also since the game's
 * last registration) the stage shows the game's own frames on a 0x81
 * registration (hdr_hold, his copy mode until the test has answered: mvfg.inc g_fg_copy = !g_fg_hdr_voted), for
 * HOLD_MAX frames at most; otherwise NG does what it does with 8-bit buffers. His copy mode for a format the passes cannot read is
 * NG's stage refusing such a registration: the game's own frames are shown (core/show.c display_fits).
 *
 * His pause (mvfg.inc mvfg_check_reg_format, fg_wanted in his loop): while either of these holds, the stage pauses as
 * with `enabled` 0 (core/show.c), the game's own frames are shown, and it comes back by itself once neither does:
 *   - the veto: registered 8-bit, and the buffer test says 10-bit three answers in a row (the game switched HDR
 *     without registering again, or the test misreads the picture: paused, not guessed). One 8-bit answer ends it;
 *   - the change: the answer the path settled on after the game's last registration (no change of the path pending,
 *     the registration at least 2 s old) is how NG's buffers were registered; a later answer that differs (HDR
 *     switched in the game without registering again) would show NG's frames in the other format. Back to the settled
 *     answer, or a new registration, ends it.
 * Not while the setting `hdr` forces the path (his forced switches clear the veto). NG's setting is live, and a change
 * of it is no change of the game's: what the path settles on is learnt anew after it, from the buffer test. While paused this way core/show.c keeps polling (hdr_watch): only then, so a pause
 * by `enabled` 0 reads nothing of the game's.
 *
 * MOTION's and FSR3's use of the game's UI layer runs with 10-bit buffers too (core/ui.c), and FSR3 itself: his
 * hardware path, the same shaders with the 2_10_10_10 descriptors (core/fsr3.c). While a change of the path is
 * pending (hdr_pending), FSR3 shows the game's frames as they are, as his did; so does MOTION (core/motion.c; his
 * MOTION ran on), and POST leaves them alone (core/post.c).
 *
 * The test reads 256 pixels a frame of the game (16 frames for one answer of 4096), on the game's flip thread: with a
 * 0x81 registration for the path, with a 0x80 one for the veto.
 */
#include "core.h"

extern const uint8_t ng_motion_resolve[], ng_post_sharpen[];
extern const uint8_t ng_motion_resolve_hdr[], ng_motion_resolve_hdr_end[], ng_motion_resolve_hdr_lean[],
    ng_motion_resolve_hdr_lean_end[], ng_post_sharpen_hdr[], ng_post_sharpen_hdr_end[], ng_probe_overlay_hdr[],
    ng_probe_overlay_hdr_end[];

enum { V_RESOLVE, V_RESOLVE_LEAN, V_SHARPEN, V_OVERLAY, V_COUNT };
#define SAMPLES   4096u /* pixels in one answer of the buffer test (ps5-mvfg's) */
#define PER_FRAME 256u
#define VOTES     3u    /* answers in a row that must agree before the path changes (and before the veto pauses) */
#define SETTLE_S  2u    /* seconds after a registration before the answer counts as how NG's buffers were registered */
#define HOLD_MAX  256u  /* frames of the game hdr_hold waits for a settled answer at most (16 answers of the test) */

static uint32_t state; /* 0 = not looked at, 1 = the variants are usable, 2 = not usable here */
static uint32_t code_off[V_COUNT];
static uint32_t on, votes, sampled, high, full; /* high: top bytes >= 0xc0; full: top bytes 0xff */
static uint32_t empty;                          /* sampled pixels whose whole word is zero: they say nothing */
static uint32_t run, run_of;                    /* definite answers in a row that said the same (up to VOTES), and what */
static uint32_t path;                           /* what NG's passes take: on, but 8-bit where the variants are not usable.
                                                 * `on` stays the test's answer: its votes, found and reg_on go by it */
static uint32_t found;                          /* the test's path before usable(): what the game's frames are */
static uint32_t settled;                        /* VOTES answers in a row agreed with the path (or 8-bit registered): hdr_hold */
static uint32_t reg_settled;                    /* the same, about the buffers of the game's last registration: reg_on */
static uint32_t hold_frames;                    /* frames hdr_hold held for the settled answer it waits for */
static uint32_t veto_votes;                     /* 10-bit answers in a row on an 8-bit registration */
static int32_t reg_on = -1;                     /* the settled answer for the last registration; -1 = not yet */
static uint32_t reg_calls, reg_seen;            /* the registration (launch->expand_calls) reg_on belongs to */
static uint64_t reg_change_at;                  /* when it changed after the first one seen (0 = not since) */
static uint32_t pause;                          /* 0, NG_HDR_VETO or NG_HDR_CHANGED */
static int32_t want_before;                     /* the setting hdr at the last poll */

static void tables_write(void);

static const struct ngs_header *variant(uint32_t v)
{
    return (const struct ngs_header *)(v == V_RESOLVE      ? ng_motion_resolve_hdr
                                       : v == V_RESOLVE_LEAN ? ng_motion_resolve_hdr_lean
                                       : v == V_SHARPEN    ? ng_post_sharpen_hdr
                                                           : ng_probe_overlay_hdr);
}

/* The 10-bit variant of a shader shares its tables: every binding the variant has must sit where the 8-bit
 * shader's does, with the same kind and size. own: a binding the variant alone has (0: none), which the pass's code
 * writes for it (the sharpening's block 3, core/post.c: a uniform block as binding 0's, inside the table, after
 * every binding the two share) */
static int same_table(const struct ngs_header *sdr, const struct ngs_header *v, unsigned own)
{
    const struct ngs_binding *const first = ng_shader_binding(v, 0);
    for (unsigned b = 0; b < 16; b++) {
        const struct ngs_binding *x = ng_shader_binding(v, b), *y = ng_shader_binding(sdr, b);
        if (x && own && b == own) {
            if (y || !first || x->type != first->type || x->stride != first->stride || x->offset + x->stride > TABLE2_STEP)
                return 0;
            for (unsigned k = 0; k < 16; k++) {
                const struct ngs_binding *z = k != own ? ng_shader_binding(v, k) : 0;
                if (z && z->offset + z->stride > x->offset)
                    return 0;
            }
            continue;
        }
        if (x && (!y || x->type != y->type || x->stride != y->stride || x->offset != y->offset))
            return 0;
    }
    return own == 0 || ng_shader_binding(v, own) != 0;
}

/* once, when the 10-bit path is first wanted: are the variants there, do they fit NG's block, may they use the 8-bit
 * shaders' tables? Then their code and tables go into place, before any frame uses them (an 8-bit session writes
 * nothing of this file's). 1 = usable */
static int usable(void)
{
    if (state)
        return state == 1;
    state = 2;
    static const uint8_t *const files[V_COUNT] = { ng_motion_resolve_hdr, ng_motion_resolve_hdr_lean,
                                                   ng_post_sharpen_hdr, ng_probe_overlay_hdr };
    static const uint8_t *const ends[V_COUNT] = { ng_motion_resolve_hdr_end, ng_motion_resolve_hdr_lean_end,
                                                  ng_post_sharpen_hdr_end, ng_probe_overlay_hdr_end };
    static const uint8_t *const sdr[V_COUNT] = { ng_motion_resolve, ng_motion_resolve, ng_post_sharpen,
                                                 ng_probe_overlay };
    if (!gpu || g->gpu_bytes < OFF_HDR_END)
        return 0; /* the GPU block is the small one: no room for the variants */
    uint32_t at = OFF_HDR_CODE;
    for (uint32_t v = 0; v < V_COUNT; v++) {
        const struct ngs_header *sh = variant(v);
        if (ng_shader_check(files[v], (uint32_t)(ends[v] - files[v])) != 0 || sh->table_bytes > TABLE2_STEP ||
            sh->address32_hi != shader->address32_hi || !same_table((const struct ngs_header *)sdr[v], sh, v == V_SHARPEN ? 3 : 0))
            return 0;
        code_off[v] = at;
        at += (sh->code_bytes + MOTION_CODE_ALIGN - 1) & ~(MOTION_CODE_ALIGN - 1);
        if (at > OFF_HDR_END)
            return 0;
    }
    for (uint32_t v = 0; v < V_COUNT; v++) {
        const struct ngs_header *sh = variant(v);
        copy(gpu + code_off[v], (const uint8_t *)sh + sh->header_bytes, sh->code_bytes);
        flush(gpu + code_off[v], sh->code_bytes);
    }
    state = 1;
    tables_write();
    return 1;
}

/* the test's counts, for an answer from the start */
static void test_restart(void)
{
    sampled = high = full = empty = 0;
}

/* the buffer test, PER_FRAME pixels at a time: 1 = 10-bit, 0 = 8-bit, -1 = cannot tell, -2 = not done yet.
 * ps5-mvfg's mvfg_detect_hdr: the same pixels, the same numbers. Not every pixel is opaque: a buffer has spare
 * rows below the picture, and they stay zero. NG's own: a pixel whose whole word is zero is not counted for 8-bit
 * (the file's head); with none of them the answers are his */
static int buffer_test(void)
{
    const uint64_t texels = launch->block_bytes / 4, at = launch->game_buffer[0];
    if (!at || !texels)
        return -1;
    for (uint32_t n = 0; n < PER_FRAME && sampled < SAMPLES; n++, sampled++) {
        const uint64_t px = ((uint64_t)sampled * 2654435761ull + 12345ull) % texels;
        const volatile uint32_t *word = (const volatile uint32_t *)(uintptr_t)(at + px * 4);
        flush((const void *)word, 4); /* the GPU wrote it: not a line the CPU may still hold */
        const uint32_t v = *word, b = v >> 24;
        high += b >= 0xc0u;
        full += b == 0xffu;
        empty += v == 0;
    }
    if (sampled < SAMPLES)
        return -2;
    const uint32_t h = high, f = full, e = empty;
    test_restart();
    if (h >= SAMPLES * 19u / 20u && f < SAMPLES * 9u / 10u)
        return 1;
    if (f >= SAMPLES * 19u / 20u || h + e < SAMPLES / 2u)
        return 0;
    return -1;
}

/* the path, and his pause, for this frame. showing: the stage shows NG's frames (else it is paused for HDR) */
static void poll(int showing)
{
    const uint64_t format = launch->attribute[4];
    const uint32_t kind = (uint32_t)(format >> 56);
    const int32_t want = NG_SW(&cfg, hdr);
    uint32_t why;
    g->hdr_format = format;
    if (launch->expand_calls != reg_calls) { /* registered anew: how NG's buffers are registered is learnt again */
        if (reg_seen)
            reg_change_at = ticks() | 1;
        reg_seen = 1, reg_calls = launch->expand_calls, reg_on = -1;
        /* the test's answers were about the buffers registered before: none yet for these */
        test_restart(), run = 0, reg_settled = 0;
        /* the trial hdr_rehold=1: hdr_hold holds them as it held the first ones. With 0, as ps5-mvfg, the answer
         * settled before stands for hdr_hold: no hold. Either way reg_on below is learnt only from an answer about the
         * new buffers. Learnt from the answer settled before, it would take the old format for theirs whenever the
         * test has not answered about them SETTLE_S after the registration (a game slow to flip then, or pictures the
         * test cannot tell), and a path that changed then would pause the stage (NG_HDR_CHANGED) until the next
         * registration */
        if (NG_SW(&cfg, hdr_rehold))
            settled = 0, hold_frames = 0;
        g->hdr_test = NG_HDR_TEST_NONE;
    }
    if (want != want_before) { /* the setting changed: what the path settles on from now is learnt anew, from the test */
        want_before = want;
        reg_on = -1, settled = 0, reg_settled = 0, hold_frames = 0, run = 0;
    }
    int tested = 0;
    if (want == 1 || want == 2) {
        on = want == 1;
        why = on ? NG_HDR_FORCED_ON : NG_HDR_FORCED_OFF;
        votes = 0, veto_votes = 0, reg_on = -1;
    } else if (kind == 0x81u) {
        tested = 1, veto_votes = 0;
        const int d = buffer_test();
        if (d != -2) {
            g->hdr_test = d < 0 ? NG_HDR_TEST_UNSURE : (uint32_t)d;
            run = d < 0 ? 0 : run && (uint32_t)d == run_of ? run + (run < VOTES) : 1;
            run_of = (uint32_t)d;
            if (d < 0 || (uint32_t)d == on)
                votes = 0;
            else if (++votes >= VOTES)
                on = (uint32_t)d, votes = 0;
            /* VOTES definite answers in a row the path agrees with: the same for 8-bit as for 10-bit, whose answers
             * turned the path. One 8-bit answer settled it before (as his copy mode ends at the first definite
             * answer): a single one over a 10-bit picture, and NG's 8-bit passes ran over it, the registration learnt
             * as 8-bit (reg_on) */
            const uint32_t agree = run >= VOTES && run_of == on;
            settled |= agree, reg_settled |= agree;
        }
        why = on ? NG_HDR_TESTED : NG_HDR_UNDECIDED;
    } else if (kind == 0x80u) {
        /* never 10-bit; the test only for the veto (his: 8-bit registered, the detector asked all the same) */
        tested = 1, on = 0, votes = 0, settled = 1, reg_settled = 1;
        const int d = buffer_test();
        if (d != -2) {
            g->hdr_test = d < 0 ? NG_HDR_TEST_UNSURE : (uint32_t)d;
            veto_votes = d == 0 ? 0 : d == 1 && veto_votes < VOTES ? veto_votes + 1 : veto_votes;
        }
        why = NG_HDR_REGISTERED_8;
    } else {
        on = 0, votes = 0, veto_votes = 0;
        why = format ? NG_HDR_UNREADABLE : NG_HDR_NONE;
    }
    if (!tested) {
        test_restart(), run = 0; /* a test starts afresh when it is asked again */
        g->hdr_test = NG_HDR_TEST_NONE;
    }
    found = on;
    /* his mvfg_check_reg_format: learnt from a settled answer only, a new registration at least SETTLE_S old. Settled:
     * a definite answer about the buffers of that registration has agreed with the path (reg_settled), and no change
     * is pending. His detector answered at every poll (about 0.5 s), so by then it had answered about the new
     * buffers; NG's first answer about them takes 16 frames of the game, which a game slow to flip may not show within
     * SETTLE_S. His g_fg_hdr_voted && !g_fg_hdr_votes also takes a "cannot tell" right after a dissenting answer
     * (votes back to 0): over 10-bit frames whose second answer cannot tell, the 8-bit path then, and a pause
     * (NG_HDR_CHANGED) once the path is 10-bit */
    if (!want && reg_on < 0 && reg_settled && !votes &&
        (!reg_change_at || (g->tsc_hz && ticks() - reg_change_at > SETTLE_S * g->tsc_hz)))
        reg_on = (int32_t)found;
    pause = want ? 0 : veto_votes >= VOTES ? NG_HDR_VETO : reg_on >= 0 && (uint32_t)reg_on != found ? NG_HDR_CHANGED : 0;
    /* 10-bit frames and no 10-bit shaders in this GPU block: hdr_hold shows the game's frames as they are. `on` is
     * left as it is: set back to 8-bit here, the next poll took the test's own answer for a change of the game's
     * (NG_HDR_CHANGED: a pause for a reason that is not true, ended and begun again with every third answer) */
    path = on;
    if (path && !usable()) {
        path = 0;
        why = NG_HDR_NO_VARIANTS;
    }
    g->hdr_votes = votes;
    g->hdr_why = pause ? pause : why;
    g->hdr_on = path;
    g->hdr_frames += showing && path;
    g->hdr_pauses += pause && !g->hdr_paused;
    g->hdr_paused = pause != 0;
}

/* once a frame of the game the stage shows, before anything of NG's for that frame is written: the path for it */
void hdr_poll(void)
{
    poll(1);
}

/* core/show.c, each frame of the game while the stage is paused: only while it is paused for HDR (hdr_paused), so
 * that the pause can end */
void hdr_watch(void)
{
    if (pause)
        poll(0);
}

/* his pause: the stage must not show NG's frames now */
int hdr_paused(void)
{
    return pause != 0;
}

/* the path may change within the next answers of the buffer test (his g_fg_hdr_votes; not while the setting forces
 * it): FSR3 and MOTION show the game's frames as they are until it has decided, POST leaves them alone */
int hdr_pending(void)
{
    return !NG_SW(&cfg, hdr) && votes > 0;
}

/* ps5-mvfg's copy mode (mvfg.inc g_fg_copy = !g_fg_hdr_voted: "until the detector says something definite, generation
 * stays in copy mode - a guess here writes garbage into our display buffers"): 1 = core/show.c shows this frame of the
 * game as it is, nothing of NG's written for it. While the buffers are registered 10-bit (0x81), the setting hdr is 0,
 * the path is 8-bit and VOTES answers of the buffer test in a row have not agreed with the path yet (poll: an answer
 * "cannot tell", or one still short of VOTES, settles nothing). NG's passes would read 10-bit words as bytes
 * meanwhile: the likely cause of the yellow flash for 1.2 to 1.6 s at the start of frame generation with HDR on (tester
 * issue 2). His detector reads its 4096 pixels at once, at each poll of his worker (about 0.5 s); his copy mode ends at
 * its first definite answer, and his MOTION then runs 8-bit until the path changes (two polls more over 10-bit frames).
 * NG holds until the path agrees with an answer, as his FSR3 shows real frames only while votes are pending, "~1 s at a
 * start" (his fsr3_hw_hdr_prepare `pending`; NG's FSR3 by hdr_pending): 48 frames of the game, over 8-bit frames as
 * over 10-bit ones. His copy mode still flips copies of the real frame into his generated slots, so his flips keep
 * their cadence; a frame NG holds is the game's flip alone (core/show.c leaves it out of the measure of the flip rate).
 * Once settled it does not hold again for a dissenting answer, nor for a new registration (his copy mode neither; a
 * 0x80 registration settles it too, as it sets his vote): only after a change of the setting, which is learnt anew
 * (poll), and then only while the path is 8-bit (a path left 10-bit by hdr=1 runs on, as his forced switch leaves his
 * vote).
 * The console trial hdr_rehold=1 holds again after a new 0x81 registration too: else, as his MOTION, NG's passes run
 * 8-bit over the frames of a 10-bit registration made mid-session (HDR switched on in the game) for the three answers
 * the path takes to change (tests/host/inject_test.c HDR_TEN_LATE).
 * The text layer draws nothing into such frames (core/text.c kind: 10-bit registered and not taken as 10-bit, no 8-bit
 * answer); they count for its wait all the same (text_held). His copy mode has no end but an answer; NG's ends after
 * HOLD_MAX frames of the game, so a picture the test never settles does not keep frame generation off: then the 8-bit
 * path as before (struct ng_shared hdr_held_out). Called after hdr_poll, in the frames the stage shows.
 * The same for frames taken as 10-bit where the 10-bit shaders are not usable (NG_HDR_NO_VARIANTS: the small GPU
 * block): no pass of NG's can read them, an 8-bit one would mix their words as bytes. Those are held for as long as
 * that lasts (counted in hdr_held too) */
int hdr_hold(void)
{
    if (on && !path) {
        g->hdr_held++;
        return 1;
    }
    if (NG_SW(&cfg, hdr) || (uint32_t)(launch->attribute[4] >> 56) != 0x81u || on || settled || hold_frames > HOLD_MAX)
        return 0;
    if (++hold_frames > HOLD_MAX) {
        g->hdr_held_out++;
        return 0;
    }
    g->hdr_held++;
    return 1;
}

uint32_t hdr_format(void)
{
    return path ? NG_FMT_RGB10A2 : NG_FMT_RGBA8;
}

/* the mix's and the counter's tables over 10-bit buffers, next to the 8-bit ones: written when the path is first
 * used, then whenever show.c's tables_refresh writes those (nothing of NG's is in flight then) */
void hdr_tables(void)
{
    if (state == 1)
        tables_write();
}

static void tables_write(void)
{
    const struct ngs_header *blend = (const struct ngs_header *)ng_probe_blend;
    for (uint32_t k = 0; k < 4; k++) /* NG's four scan-out buffers, as show.c's tables_refresh */
        for (uint32_t c = 0; c < 2 && launch->block_at[ng_launch_shown(k)]; c++) {
            struct ng_image images[3];
            const uint64_t at[3] = { launch->game_buffer[1 - c], launch->game_buffer[c], launch->block_at[ng_launch_shown(k)] };
            for (uint32_t i = 0; i < 3; i++) {
                ng_image_linear(&images[i], NG_FMT_RGB10A2, COPY_WIDTH, copy_height);
                images[i].address = at[i];
            }
            table2_write(TABLE_HDR + HDR_MIX + k * 2 + c, blend, OFF_UBO3, images, 3);
            images[0].address = launch->block_at[2]; /* the older frame from the text layer's copy (core/text.c) */
            table2_write(TABLE_HDR + HDR_MIX_CLEAN + k * 2 + c, blend, OFF_UBO3, images, 3);
        }
    const struct ngs_header *o = variant(V_OVERLAY);
    for (uint32_t c = 0; c < 2 && overlay_shader; c++) { /* as show.c's, with the 10-bit format */
        uint8_t *const table = gpu + OFF_HDR_TABLE + (HDR_COUNTER + c) * TABLE2_STEP;
        uint32_t entry[8];
        struct ng_image shown;
        ng_image_tiled(&shown, NG_FMT_RGB10A2, shown_w, shown_h);
        shown.address = launch->game_buffer[c];
        ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + OFF_UBO4, UBO_BYTES);
        copy(table + ng_shader_binding(o, 0)->offset, entry, 16);
        ng_desc_storage_image(entry, &shown);
        copy(table + ng_shader_binding(o, 1)->offset, entry, 32);
        ng_desc_uniform_buffer(entry, (uint64_t)(uintptr_t)gpu + OFF_OVERLAY, 16);
        copy(table + ng_shader_binding(o, 2)->offset, entry, 16);
        flush(table, TABLE2_STEP);
    }
}

/* this frame's runs of show.c on the 10-bit path: the counter's variant and both their tables */
void hdr_runs(struct run *runs, uint32_t count)
{
    if (!path)
        return;
    for (uint32_t i = 0; i < count; i++) {
        if (runs[i].sh == overlay_shader && runs[i].table >= TABLE_OVERLAY && runs[i].table < TABLE_OVERLAY + 2) {
            runs[i].sh = variant(V_OVERLAY);
            runs[i].code_at = code_off[V_OVERLAY];
            runs[i].table = TABLE_HDR + HDR_COUNTER + runs[i].table - TABLE_OVERLAY;
        } else if (runs[i].code_at == OFF_CODE3 && runs[i].table >= 1 && runs[i].table < 5) { /* the mix, NG buffers 0, 1 */
            runs[i].table = TABLE_HDR + HDR_MIX + runs[i].table - 1;
        } else if (runs[i].code_at == OFF_CODE3 && runs[i].table >= TABLE_MIX2 && runs[i].table < TABLE_MIX2 + 4) {
            runs[i].table = TABLE_HDR + HDR_MIX + 4 + runs[i].table - TABLE_MIX2; /* the mix, NG buffers 2, 3 */
        } else if (runs[i].code_at == OFF_CODE3 && runs[i].table >= TABLE_MIX_CLEAN && runs[i].table < TABLE_MIX_CLEAN + 8) {
            runs[i].table = TABLE_HDR + HDR_MIX_CLEAN + runs[i].table - TABLE_MIX_CLEAN; /* the older frame from block 2 */
        }
    }
}

/* the shader a pass of MOTION or POST runs: on the 10-bit path its variant, where it has one */
void hdr_shader(const struct ngs_header *sdr, const struct ngs_header **sh, uint64_t *code)
{
    if (!path)
        return;
    const uint32_t v = sdr == (const struct ngs_header *)ng_motion_resolve
                           ? (pbz_direct_mode() && !pbz_mfsr_mode() && mode_run() != 0 ? V_RESOLVE_LEAN : V_RESOLVE)
                       : sdr == (const struct ngs_header *)ng_post_sharpen ? V_SHARPEN
                                                                            : V_COUNT;
    if (v == V_COUNT)
        return;
    *sh = variant(v);
    *code = (uint64_t)(uintptr_t)gpu + code_off[v];
}
