/* text.c - the text layer on the GPU: the frame rates, the stats, the graph, the banner and the intro (what they say:
 * core/textinfo.c), drawn by one compute pass (shaders/text/text) into every frame that is shown.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Each frame a draft grid is filled in the core's memory (core/textgrid.c). When it differs from the grid the GPU
 * reads, it goes into the other of two grids in NG's GPU block, once no frame in flight reads that one (its end
 * marker is back); the frames in flight keep theirs, so a change never shows half done. The pass covers only the
 * part of the frame that has anything.
 *
 * While the stage shows added frames the pass runs after the generator, into each frame shown: the added ones (MOTION,
 * FSR3 or the mix) and the game's own, so nothing flickers and the generator read the game's newer frame before the
 * text was in it. The game's frame keeps the text while it is on screen, and it is still on screen when it is the
 * older frame of the next added ones. So before the text goes into it, the game's frame is copied as it is into block
 * 2 (one pass of shaders/probe/copy over its bytes, any pixel format), and the next frame's generators read that copy
 * as the older frame (text_older): MOTION's resolve and the Guard, FSR3's resolve, the mix, 8-bit and 10-bit alike.
 * Neither of their two frames has NG's text then, so no rule of theirs (the UI mark, the exact masks of the game's UI
 * layer, core/ui.c, which do not have NG's text either) has to know it, nothing of it is carried or mixed into an
 * added frame, and each frame shown has the text exactly once. This is ps5-mvfg's way too: its overlays went into a
 * copy of the frame, never into what the generator reads (menu.inc, the present thread's frame_copy). Without the
 * copy no generator reads the game's frame before: text_older_marked tells core/show.c when the older frame has NG's
 * text in it and no copy of it from before the text is there (a debug capture holds block 2 until the loader has read
 * its picture out; the game flipped the same buffer twice in a row), and the added frames of that frame are then the
 * game's newer frame as it is, the text drawn into them once (status.txt added_frames_text=). Which of the game's two
 * buffers has NG's text is kept apart from the copy (marked): set when the pass draws into a buffer, gone when the
 * game flips that buffer again. While the stage is paused, or after the system refused it (the banner says why), the
 * pass runs into the game's frames alone; then this file owns g->gpu_busy.
 *
 * It never draws before the tile test proved the display's layout (overlay_shader), into a frame under 1920 wide, into
 * a registration of another size than the tested one, or into 10-bit frames NG has not taken as 10-bit (then the
 * 10-bit variant shaders/text/text_hdr runs). With nothing to show (fps_counter 0, the intro and the banners over,
 * pause_mark 0 or 10-bit frames) nothing of this file runs on the GPU and the draft is not filled. The banners follow
 * the settings too: with fps_counter 0 and intro 0 (the debug build's switch; a release build reads the constant 1)
 * there is no text of NG's at all, no banner either.
 *
 * The mark (pause_mark, 8-bit frames only): NG's FGNG in place of the game's VI on its pause menu's front page
 * (core/textinfo.c ti_mark). The core does not know when the game shows that page: in every frame the pass first runs
 * once more as a single group of probes (its frame block's phase 1: PROBE_BLOCK), which reads a few texels of the
 * target as it is before the pass draws and counts those that look as the VI's (TEXT_SEEN_PROBES); the pass after it
 * covers the VI and draws the mark only when all of them did. So the decision is the frame's own, without lag, and an
 * added frame gets its own. With only the mark in the draft the game's frame is not copied into block 2 first (that
 * copy costs a whole frame's bytes, and the mark is in the draft of every 8-bit frame): the generators may then read
 * the mark in the older frame, and such a frame does not count as marked. That is harmless: the probes sit where the
 * VI and the mark look alike, so an added frame made from one frame with each still finds the VI, and its cover hides
 * whatever the generator put there.
 *
 * The intro's logo (core/textinfo.c) needs to know whether the game still shows black under it: the pass counts, in each
 * frame it draws the logo into, one texel in 8 x 8 under the logo as it was before the pass drew, only where the logo
 * draws nothing (clear of its outline: a buffer the game shows again without drawing it still holds NG's logo of
 * before), into a place of the frame's ring place for each target (SEEN): the black ones and the others, each in its
 * own word (TEXT_SEEN_BLACK, TEXT_SEEN_LIT), and the core reads the counts back when the ring place comes round again,
 * its frame done (seen_read: the samples are the two together).
 *
 * The intro's sunset look (intro_style 1, 8-bit frames): the logo as tools/gen_sunset.py's picture (core/text.h
 * TEXT_PICTURE_*), copied once into NG's block at OFF_TEXT_PICTURE and read by the 8-bit pass through binding 5, in
 * the same place and with the same fade and measurement as the outline (samples only where the picture draws nothing).
 * Without the picture in place (picture_ok 0) and on 10-bit frames the outline shows.
 *
 * The block of the loader (struct ng_text) is written to only when the loader wrote it (its magic): else the game's
 * spare data there stays as it was.
 */
#include "core.h"
#include "text.h"
#include "../common/ng_text.h"
#include "../common/ng_webqr.h"

extern const uint8_t ng_text_text[], ng_text_text_end[], ng_text_text_hdr[], ng_text_text_hdr_end[], ng_text_font[],
    ng_text_font_end[], ng_text_picture[], ng_text_picture_end[], ng_text_card[], ng_text_card_end[];

#define TEXT_RING 4u
#define TARGETS   3u /* the frames one pass is drawn into: two added frames and the game's */
#define MARKER    0x40u
#define NO_COPY   ~0u
#define SEEN      0x80u /* in a ring place: the pass's counts (TEXT_SEEN_*), 16 bytes a target */
#define PROBE_BLOCK 0x40u /* in a ring place: the frame block of the probes' run (phase 1) */
#define PROBE_TABLES (0x100u + (TARGETS + 1) * TABLE2_STEP) /* in a ring place: the probes' tables, one a target */

_Static_assert(sizeof(struct text_grid) <= TEXT_GRID_STEP, "a grid fits its place");
_Static_assert(OFF_TEXT_RING + TEXT_RING * TEXT_RING_STEP <= OFF_TEXT_CODE_HDR && OFF_TEXT_CODE_HDR < OFF_TEXT_FONT &&
               OFF_TEXT_CODE_HDR % 256u == 0, "the ring fits, then the 10-bit variant's code");
_Static_assert(OFF_TEXT_FONT + TEXT_FONT_BYTES <= OFF_TEXT_GRID && OFF_TEXT_GRID + 2 * TEXT_GRID_STEP <= TEXT_END,
               "the font and the grids fit");
_Static_assert(OFF_TEXT_PICTURE + TEXT_PICTURE_BYTES <= TEXT_PICTURE_END && TEXT_PICTURE_BYTES % 4 == 0, "the picture fits its place");
_Static_assert(PROBE_TABLES + TARGETS * TABLE2_STEP <= TEXT_RING_STEP, "a ring place holds its tables, the copy's and the probes'");
_Static_assert(UBO_BYTES <= PROBE_BLOCK && PROBE_BLOCK + UBO_BYTES <= SEEN && SEEN + TARGETS * 16 <= 0x100,
               "the counts lie between the frame blocks and the tables");
_Static_assert((OFF_TEXT_RING - OFF_TABLE2) % TABLE2_STEP == 0 && TEXT_RING_STEP % TABLE2_STEP == 0,
               "the copy's table is one table2() names");
_Static_assert(TI_GEN_MIX == GEN_MIX && TI_GEN_MOTION == GEN_MOTION && TI_GEN_FSR3 == GEN_FSR3,
               "the text layer names core/show.c's generators");

static struct text_draft draft;
static struct text_up up;
static struct ti_times times;
static struct ti_intro intro;
static struct ti_banner banner;
static struct text_view view;
static char version[32];
static const struct ngs_header *sh[2];       /* 8-bit, 10-bit */
static uint32_t state;                       /* 0 = not looked at, 1 = usable, 2 = not usable */
static uint32_t seq, barrier_no, frame_no, ring_seq[TEXT_RING], seen, wide_frames;
static uint32_t side_busy, side_at, dead;
static uint32_t copy_of = NO_COPY; /* the game's buffer that has NG's text now and whose copy without it is in block 2 */
static uint32_t marked;            /* bit i: the game's buffer i has NG's text (more than the mark) since its last flip */
static uint32_t carried_at;        /* the shown flip (g->show_flips + 1) last counted in g->text_carried */
static uint64_t calls_seen;
static int picture = -1;           /* ti_picture of the last frame done with the logo laid out; -1 = none new */
static int others;                 /* 1 = the draft has more than the mark: the game's frame is copied first */
static int picture_ok;             /* 1 = the intro's sunset picture is in NG's block and the 8-bit pass can read it */
static struct ng_text none;        /* in place of the loader's block when it wrote none */
/* the settings card (web_qr, common/ng_webqr.h): its QR code and its text take the sunset picture's place once the
 * intro is over */
static int card_ok;                /* the card's glyphs (assets/card_glyphs.bin) are as core/textgrid.c reads them */
static uint32_t qr_seq;            /* the card in the picture's place (the loader's seq); 0 = none */
static uint32_t qr_bad;            /* a seq whose card could not be made (a character without a glyph): its text card */
static int qr_wrote;               /* the picture's place was written: the sunset is gone from it */
static uint32_t qr_quiet;          /* frames in a row whose draft laid out no picture: none in flight reads the place */
static uint8_t qr_beat;            /* the block's menu_beat as last seen (common/ng_webqr.h NG_WEBQR_BEAT_MS) */
static int qr_beat_seen;           /* qr_beat holds a value seen */
static uint64_t qr_beat_at;        /* ticks() when it last changed while this core looked; 0 = not since it started */
static int qr_laid;                /* the last draft laid out a picture or a part (the sunset, the card) */
static char qr_addr[24], qr_code[8];
static uint32_t qr_idle;           /* frames of the game in a row without a call of its upscaler, up to TEXT_QR_IDLE */
static int menu_hid;               /* the last draft left the counter out for a menu (struct ng_text menu_hides) */

static struct ng_text *block(void)
{
    struct ng_text *const t = (struct ng_text *)((uint8_t *)g + NG_TEXT_OFFSET);
    return t->magic == NG_TEXT_MAGIC ? t : &none;
}

void text_renewed(uint32_t index)
{
    if (copy_of == index)
        copy_of = NO_COPY;
    marked &= ~(1u << index);
}

static int text_older_is_copy(uint32_t index)
{
    return index < 2 && copy_of == 1 - index && !capture_busy() && launch->block_at[2];
}

int text_older_marked(uint32_t index)
{
    return index < 2 && (marked >> (1 - index) & 1u) && !text_older_is_copy(index);
}

/* The older frame as a generator or the mix reads it. Never a frame with NG's text: core/show.c asks
 * text_older_marked first and runs neither then. Should one still be given such a frame, the shown flip is counted
 * once (status.txt added_frames_text=, which a console run must find at 0). The count uses the same bookkeeping
 * (marked, copy_of) as text_older_marked: it catches a generator that runs past core/show.c's check, not a buffer whose
 * text the bookkeeping missed, and not the mark alone, which is never counted as marked (above) */
uint64_t text_older(uint32_t index)
{
    if (text_older_is_copy(index))
        return launch->block_at[2];
    if (text_older_marked(index) && carried_at != g->show_flips + 1u) {
        carried_at = g->show_flips + 1u;
        g->text_carried++;
    }
    return launch->game_buffer[1 - index];
}

static uint32_t marker(void)
{
    flush(gpu + OFF_TEXT + MARKER, 4);
    return *(volatile uint32_t *)(gpu + OFF_TEXT + MARKER);
}

/* bindings: 5, or 6 with the picture (binding 5: the 8-bit pass only, core/text.h TEXT_PICTURE_*) */
static int shader_fits(const uint8_t *file, const uint8_t *end, uint32_t room, uint32_t bindings)
{
    const struct ngs_header *s = (const struct ngs_header *)file;
    if (ng_shader_check(file, (uint32_t)(end - file)) != 0)
        return 0;
    static const uint32_t stride[6] = { 16, 32, 16, 16, 16, 16 }; /* the frame block, the frame, the grid, the font, the
                                                                   * counts, the picture */
    for (uint32_t i = 0; i < bindings; i++) {
        const struct ngs_binding *b = ng_shader_binding(s, i);
        if (!b || b->stride != stride[i])
            return 0;
    }
    return s->table_bytes <= TABLE2_STEP && s->code_bytes <= room && s->address32_hi == shader->address32_hi;
}

/* once, when the tile test has passed: the shaders, the font and the picture into NG's block. 1 = usable. Without
 * the picture (a block too small for its place, a file not as core/text.h says, an 8-bit pass without its binding)
 * the intro shows the outline whatever intro_style says */
static int ready(void)
{
    if (state)
        return state == 1;
    if (!overlay_shader)
        return 0; /* the tile test has not passed (yet) */
    state = 2;
    if (!gpu || g->gpu_bytes < TEXT_END || (uint64_t)(ng_text_font_end - ng_text_font) != TEXT_FONT_BYTES ||
        !shader_fits(ng_text_text, ng_text_text_end, OFF_TEXT - OFF_TEXT_CODE, 5) ||
        !shader_fits(ng_text_text_hdr, ng_text_text_hdr_end, OFF_TEXT_FONT - OFF_TEXT_CODE_HDR, 5))
        return 0;
    sh[0] = (const struct ngs_header *)ng_text_text;
    sh[1] = (const struct ngs_header *)ng_text_text_hdr;
    const uint32_t at[2] = { OFF_TEXT_CODE, OFF_TEXT_CODE_HDR };
    for (uint32_t i = 0; i < 2; i++) {
        copy(gpu + at[i], (const uint8_t *)sh[i] + sh[i]->header_bytes, sh[i]->code_bytes);
        flush(gpu + at[i], sh[i]->code_bytes);
    }
    copy(gpu + OFF_TEXT_FONT, ng_text_font, TEXT_FONT_BYTES);
    flush(gpu + OFF_TEXT_FONT, TEXT_FONT_BYTES);
    const uint32_t *const pic = (const uint32_t *)ng_text_picture;
    picture_ok = (uint64_t)(ng_text_picture_end - ng_text_picture) == TEXT_PICTURE_BYTES && pic[0] == TEXT_PICTURE_MAGIC &&
                 pic[1] == (TEXT_PICTURE_W | TEXT_PICTURE_H << 16) && g->gpu_bytes >= TEXT_PICTURE_END &&
                 shader_fits(ng_text_text, ng_text_text_end, OFF_TEXT - OFF_TEXT_CODE, 6) &&
                 shader_fits(ng_text_text_hdr, ng_text_text_hdr_end, OFF_TEXT_FONT - OFF_TEXT_CODE_HDR, 6);
    if (picture_ok) {
        copy(gpu + OFF_TEXT_PICTURE, ng_text_picture, TEXT_PICTURE_BYTES);
        flush(gpu + OFF_TEXT_PICTURE, TEXT_PICTURE_BYTES);
    }
    card_ok = picture_ok && tq_card_ok(ng_text_card, (uint32_t)(ng_text_card_end - ng_text_card));
    *(volatile uint64_t *)(gpu + OFF_TEXT) = 0;
    *(volatile uint32_t *)(gpu + OFF_TEXT + MARKER) = 0;
    flush(gpu + OFF_TEXT, 0x80);
    for (uint32_t r = 0; r < TEXT_RING; r++) { /* the counts under the logo (seen_read) */
        uint8_t *const at = gpu + OFF_TEXT_RING + r * TEXT_RING_STEP + SEEN;
        for (uint32_t i = 0; i < TARGETS * 4; i++)
            ((volatile uint32_t *)at)[i] = 0;
        flush(at, TARGETS * 16);
    }
    draft.rows_lo = 0, draft.rows_hi = TEXT_ROWS;
    tg_clear(&draft);
    const struct ng_text *t = block();
    if (t->magic == NG_TEXT_MAGIC)
        for (uint32_t i = 0; i + 1 < sizeof version && t->version[i]; i++)
            version[i] = t->version[i];
    state = 1;
    return 1;
}

/* the frames are still the size the tile test proved, and big enough */
static int fits(void)
{
    return launch->expanded && (uint32_t)(launch->attribute[1] >> 32) == shown_w && (uint32_t)launch->attribute[2] == shown_h &&
           tg_frame(&draft, shown_w, shown_h);
}

/* how to draw into the game's frames now: 1 8-bit, 2 10-bit, 0 not at all (NG has not decided they are 8-bit).
 * hdr_on, hdr_why and hdr_format are core/hdr.c's decision at its last poll, which runs only in showing frames. On the
 * side path (paused, refused) the game may have registered buffers of the other depth since: that decision is then
 * stale, and only the registration and the setting count until showing resumes */
static uint32_t kind(int showing)
{
    const uint64_t format = launch->attribute[4];
    const uint32_t fmt = (uint32_t)(format >> 56);
    if (format != g->hdr_format) {
        const int32_t want = NG_SW(&cfg, hdr); /* 1 always 10-bit, 2 always 8-bit, as hdr_poll */
        if (fmt == 0x80u)
            return want == 1 ? 2 : 1;
        return fmt == 0x81u && want ? (want == 1 ? 2 : 1) : 0; /* 10-bit registered, not tested yet: no text */
    }
    if (g->hdr_on)
        return 2;
    wide_frames = showing && fmt == 0x81u ? wide_frames + 1 : wide_frames;
    if (fmt == 0x80u)
        return 1;
    /* registered 10-bit: 8-bit only by the setting or when the buffer test (core/hdr.c, an answer each 16 frames) said so */
    return fmt == 0x81u && (g->hdr_why == NG_HDR_FORCED_OFF || (g->hdr_why == NG_HDR_UNDECIDED && wide_frames > 20 && g->hdr_test == 0));
}

/* a frame of the game the stage showed as it is while core/hdr.c hdr_hold held it (registered 10-bit, no text drawn):
 * it counts for the wait in kind() as a frame kind() saw, so the text comes as many frames after the start as before
 * the hold */
void text_held(void)
{
    wide_frames++;
}

/* the reasons for a banner that are true now, a bit each */
static uint32_t reasons(int running, const struct ng_apply *a)
{
    const int32_t generator = NG_SW(&cfg, generator);
    uint32_t w = running ? 1u << NG_BANNER_START : 0;
    if (g->hdr_paused)
        w |= 1u << NG_BANNER_HDR_PAUSED; /* core/hdr.c: the game's buffers and NG's registration disagree */
    if (generator == 1 && g->fsr3_state == 4)
        w |= 1u << NG_BANNER_FSR3_MEMORY;
    else if (generator == 1 && g->fsr3_state == 5)
        w |= 1u << (g->fsr3_why == 1 ? NG_BANNER_FSR3_4K : NG_BANNER_FSR3_UNUSABLE);
    if (a->magic != NG_APPLY_MAGIC)
        w |= 1u << NG_BANNER_NO_MOTION;
    /* the screen's answer, or the display measured; not while a "no" waits for a display measure that will still come and
     * may find 120 Hz (common/ng_launch.h ng_mode_run_waits, common/ng_inject.h ng_display_measure_gone: the loader's
     * notification waits for it by the same rule) */
    const int video = g->fn_wait_vblank && g->fn_set_flip_rate && g->fn_flip_status;
    const int waits = !g->vblank_measured && !ng_display_measure_gone(g->copy, video) &&
                      ng_mode_run_waits(g->run_mode, launch, g->run_force, g->run_limit_back <= 0);
    if (ng_mode_asks_120hz(g->run_mode) && mode_run() == 0 && !waits)
        w |= 1u << NG_BANNER_NO_120HZ;
    if (g->copy == NG_COPY_REFUSED)
        w |= 1u << NG_BANNER_REFUSED;
    if (g->copy == NG_COPY_UNFIT && g->copy_detail == -111)
        w |= 1u << NG_BANNER_RATE;
    return w;
}

/* The game in a menu, each frame: the card's decision (qr_step), and the counter's too (struct text_view menu: no
 * counter where the card may show). The Settings menu the loader finds open (common/ng_webqr.h menu, the game's row
 * pool: the Settings screen), world or not; else idle, a game that draws no world: the pause menu, the map, a loading
 * screen (also with the Settings menu closed: the owner, 2026-12-10, the card in every menu) */
static int in_menu(int idle)
{
    const struct ng_webqr *const q = (const struct ng_webqr *)((const uint8_t *)g + NG_WEBQR_OFFSET);
    uint32_t m = q->menu;
    /* an open menu counts only while the loader goes on looking: its beat moved since this core started and within
     * NG_WEBQR_BEAT_MS. Else not known (a loader stopped or gone must not leave the card over the game) */
    const uint8_t beat = *(volatile const uint8_t *)&q->menu_beat;
    const uint64_t now = ticks();
    if (!qr_beat_seen)
        qr_beat_seen = 1, qr_beat = beat;
    else if (beat != qr_beat)
        qr_beat = beat, qr_beat_at = now ? now : 1;
    if (m == NG_WEBQR_MENU_OPEN && (!qr_beat_at || now - qr_beat_at > g->tsc_hz / 1000u * NG_WEBQR_BEAT_MS))
        m = NG_WEBQR_MENU_UNKNOWN;
    return m == NG_WEBQR_MENU_OPEN || idle;
}

/* The settings card (the setting web_qr): what this frame's draft shows of it (struct text_view qr). It is for the
 * game's menus and never lies over the game (in_menu): shown while the loader finds the Settings menu open
 * (common/ng_webqr.h menu, the game's row pool, 25 looks a second), and while idle (frame_draft: the game draws no
 * world: the pause menu, the map, a loading screen). The game draws its world behind its Settings menu at times (seen
 * on the owner's Pro): that is no end of the menu. The loader's block has the address, the page's key and the QR
 * code's modules. The card is a picture as the intro's sunset and takes its place in NG's block (the 8-bit pass's
 * binding 5): the code's picture and the card's text (core/textgrid.c tq_card: a real typeface), only once the intro
 * is over, and only after
 * TEXT_QR_FRAMES frames whose draft laid out no picture, so no pass in flight reads the place while its bytes change
 * (long over once the intro is: the card then comes at once). Nothing shows meanwhile (a new address waits the same
 * way). From then on the intro of this core is the outline
 * (frame_draft): its picture is gone. 10-bit frames show the card as well (their pass reads the picture too, at the
 * UI's paper white); a card that cannot be made (a character without a glyph) is the text card, in the text layer's
 * capitals. The block's last word counts the frames the card was laid out on (status.txt) */
/* the card laid out on this frame as how (struct text_view qr): counted in the loader's block */
static uint32_t qr_count(struct ng_webqr *q, uint32_t how)
{
    if (q->frames != 0xffffffffu)
        q->frames++;
    return how;
}

static uint32_t qr_step(uint32_t k, int menu)
{
    struct ng_webqr *const q = (struct ng_webqr *)((uint8_t *)g + NG_WEBQR_OFFSET);
    qr_quiet = qr_laid ? 0 : qr_quiet + (qr_quiet < TEXT_QR_FRAMES);
    if (!k || !menu || !NG_SW(&cfg, web_qr) || q->magic != NG_WEBQR_MAGIC || !q->seq || intro.state != TI_INTRO_DONE)
        return 0;
    /* the seq read before the block's text and again after its modules: the loader writes the seq after them
     * (loader/inject.c), so a seq that held is theirs. Ordered for the compiler too (x86 keeps loads in order) */
    const uint32_t seq = *(volatile const uint32_t *)&q->seq;
    __asm__ volatile("" ::: "memory");
    for (uint32_t i = 0; i + 1 < sizeof qr_addr; i++)
        qr_addr[i] = q->addr[i];
    for (uint32_t i = 0; i + 1 < sizeof qr_code; i++)
        qr_code[i] = q->code[i];
    view.qr_addr = qr_addr, view.qr_code = qr_code;
    if (!picture_ok || !card_ok || !q->side || qr_bad == seq) /* 8-bit and 10-bit frames alike (the owner, 2026-12-10) */
        return qr_count(q, 1);
    if (qr_seq == seq)
        return qr_count(q, 2);
    if (qr_quiet < TEXT_QR_FRAMES)
        return 0;
    uint8_t bits[NG_QR_BITS];
    const uint32_t side = q->side;
    for (uint32_t i = 0; i < NG_QR_BITS; i++)
        bits[i] = q->bits[i];
    __asm__ volatile("" ::: "memory");
    if (*(volatile const uint32_t *)&q->seq != seq) /* the loader wrote a new block meanwhile: again at the next frame */
        return 0;
    volatile uint32_t *const out = (volatile uint32_t *)(gpu + OFF_TEXT_PICTURE);
    /* the text first: it writes nothing when it cannot be made, and the place keeps what it had */
    if (!tq_card(ng_text_card, (uint32_t)(ng_text_card_end - ng_text_card), qr_addr, qr_code, out, TEXT_PICTURE_BYTES)) {
        qr_bad = seq;
        return qr_count(q, 1);
    }
    qr_wrote = 1;
    if (!tq_picture(bits, side, out, TEXT_PICTURE_BYTES)) { /* not a code: the text card */
        qr_bad = seq, qr_seq = 0;
        return qr_count(q, 1);
    }
    flush(gpu + OFF_TEXT_PICTURE, TEXT_CARD_END);
    qr_seq = seq;
    return qr_count(q, 2); /* this frame's passes are made after the place was flushed */
}

/* this frame's draft: the clocks always, the draft only when the layer may draw and has anything. k: kind(). 1 = draw */
static int frame_draft(uint32_t gen, int running, uint32_t k, uint64_t now)
{
    const int can_draw = k != 0;
    struct ng_text *t = block();
    const struct ng_apply *a = (const struct ng_apply *)((const uint8_t *)g + NG_APPLY_OFFSET);
    ti_time(&times, now, g->tsc_hz);
    seen++;
    const uint32_t ms = g->tsc_hz >= 1000 ? (uint32_t)(now / (g->tsc_hz / 1000)) : seen * 33;
    const int hooked = a->magic == NG_APPLY_MAGIC; /* without the upscaler's hook the game's world cannot be seen */
    const uint64_t total = hooked ? a->calls : 0;
    const uint32_t calls = (uint32_t)(total - calls_seen);
    calls_seen = total;
    /* frame generation waits (NG_COPY_HELD): the loader puts the upscaler's hook in when its waits are over, so the
     * logo keeps the time limit of a hooked game meanwhile, and the picture under it ends it */
    const int held = g->copy == NG_COPY_HELD;
    if (held && can_draw && !t->intro_early)
        t->intro_early = 1;
    if (picture >= 0 && intro.state != TI_INTRO_WAIT && (ms - intro.t0) / NG_INTRO_TRACE_MS < NG_INTRO_TRACE)
        t->intro_trace[(ms - intro.t0) / NG_INTRO_TRACE_MS] = (uint8_t)(t->intro_lit / 4u + 1u);
    view.intro_alpha = ti_intro_step(&intro, ms, can_draw, calls, total, NG_SW(&cfg, intro), hooked || held, picture);
    picture = -1;
    view.intro = intro.state == TI_INTRO_LOOK || intro.state == TI_INTRO_SHOW || intro.state == TI_INTRO_FADE;
    /* the banners follow the settings: with fps_counter 0 and intro 0 (debug builds only) nothing of NG's is on screen */
    const int any = NG_SW(&cfg, fps_counter) != 0 || NG_SW(&cfg, intro) != 0;
    const uint32_t want = any && !held ? reasons(running, a) : 0; /* no banner before frame generation came */
    view.banner = ti_banner_step(&banner, ms, want, (int)view.intro, &view.banner_alpha);
    if (!any)
        view.banner = 0, view.banner_alpha = 0; /* one on screen when both were switched off: gone at once */
    t->intro = intro.state;
    t->intro_end = intro.end, t->intro_shown_ms = intro.shown_ms, t->intro_black_ms = intro.black_ms;
    t->banner = view.banner;
    t->hold = !running && can_draw && !g->stop && (view.banner == NG_BANNER_REFUSED || view.banner == NG_BANNER_RATE);
    view.level = (uint32_t)NG_SW(&cfg, fps_counter);
    view.counter_box = (uint32_t)NG_SW(&cfg, counter_box);
    view.mark = NG_SW(&cfg, pause_mark) && k == 1; /* not in 10-bit frames: the VI's colours there are not measured */
    /* the sunset look: 8-bit frames only (its colours are not made for the 10-bit pass's encoding), else the outline */
    view.intro_style = NG_SW(&cfg, intro_style) == 1 && k == 1 && picture_ok && !qr_wrote;
    /* the game draws no world: no call of its upscaler for TEXT_QR_IDLE frames in a row (a menu, a pause, a loading
     * screen): the card's menu beside the Settings menu the loader finds open (in_menu), and no counter there either.
     * Without the upscaler's hook the world cannot be seen: then only a menu the loader finds open shows the card and
     * hides the counter */
    qr_idle = calls ? 0 : qr_idle + (qr_idle < TEXT_QR_IDLE);
    view.menu = (uint32_t)in_menu(hooked && qr_idle >= TEXT_QR_IDLE);
    const int hid = view.level && view.menu; /* each time the counter goes away for a menu: status.txt text= */
    t->menu_hides += hid && !menu_hid && t->menu_hides != 0xffffu;
    menu_hid = hid;
    view.qr = qr_step(k, (int)view.menu);
    others = (view.level && !view.menu) || view.intro || view.banner || view.qr;
    if (!can_draw || !g->tsc_hz || (!others && !view.mark)) {
        qr_laid = 0;
        return 0;
    }

    struct ti_times_sum s;
    ti_times_sum(&times, &s);
    const int32_t game_fps = s.mean ? (int32_t)((100000u + s.mean / 2) / s.mean) : -1;
    view.running = (uint32_t)running;
    view.fps[0] = running ? (int32_t)g->fps[0] : game_fps;
    view.fps[1] = (int32_t)g->fps[1];
    view.fps[2] = (int32_t)g->fps[2];
    if (running && !g->fps[0] && !g->fps[2])
        view.fps[0] = view.fps[1] = view.fps[2] = -1; /* not counted yet */
    view.gen = gen;
    const volatile uint32_t *w = a->words[NG_APPLY_COLOUR];
    view.render_w = a->magic == NG_APPLY_MAGIC && a->words_at[NG_APPLY_COLOUR] ? ((w[1] >> 30) | (w[2] & 0x3fff) << 2) + 1 : 0;
    view.render_h = view.render_w ? (w[2] >> 14 & 0x3fff) + 1 : 0;
    view.shown_w = shown_w, view.shown_h = shown_h;
    /* NG's delay: the game's frame waits for the flips queued before it and for its added frames */
    const uint32_t queued = (uint32_t)(g->flip_status[6] >> 32);
    view.lag_ms = running && view.fps[2] > 0 ? (int32_t)((queued + g->added_per_frame) * 1000u / (uint32_t)view.fps[2]) : -1;
    view.stats = t->magic == NG_TEXT_MAGIC ? &t->stats : 0;
    view.times = &times;
    view.slot = view.fps[2] > 0 ? 100000u / (uint32_t)view.fps[2] : (uint32_t)(g->vblank_ticks * 100000u / g->tsc_hz);
    view.version = version;
    view.mode = (uint32_t)mode_run(); /* the frame rates this start runs: 30 to 60 on an output that is not 120 Hz */
    view.generator = (uint32_t)NG_SW(&cfg, generator);
    view.hdr = g->hdr_on;
    view.patches_on = t->magic == NG_TEXT_MAGIC ? t->patches_on : 0;
    view.patches_refused = t->magic == NG_TEXT_MAGIC ? t->patches_refused : 0;
    view.xml_on = t->magic == NG_TEXT_MAGIC ? t->xml_on : 0;
    view.xml_refused = t->magic == NG_TEXT_MAGIC ? t->xml_refused : 0;
    view.refusal = 0;
    for (uint32_t r = NG_BANNER_START + 1; r < NG_BANNER_COUNT && !view.refusal; r++)
        view.refusal = want >> r & 1 ? r : 0;
    const int drawn = ti_compose(&draft, &view);
    qr_laid = draft.grid.head.pic_z != 0 || draft.grid.head.part[0].z != 0 || draft.grid.head.part[1].z != 0;
    return drawn;
}

static void table_write(uint8_t *table, const struct ngs_header *s, uint32_t frame_block, uint64_t target, uint32_t grid,
                        uint32_t format, uint32_t counts)
{
    const uint64_t base = (uint64_t)(uintptr_t)gpu;
    uint32_t entry[8];
    struct ng_image image;
    ng_desc_uniform_buffer(entry, base + frame_block, UBO_BYTES);
    copy(table + ng_shader_binding(s, 0)->offset, entry, 16);
    ng_image_tiled(&image, (enum ng_format)format, shown_w, shown_h);
    image.address = target;
    ng_desc_storage_image(entry, &image);
    copy(table + ng_shader_binding(s, 1)->offset, entry, 32);
    ng_desc_storage_buffer(entry, base + OFF_TEXT_GRID + grid * TEXT_GRID_STEP, (uint32_t)sizeof(struct text_grid));
    copy(table + ng_shader_binding(s, 2)->offset, entry, 16);
    ng_desc_storage_buffer(entry, base + OFF_TEXT_FONT, TEXT_FONT_BYTES);
    copy(table + ng_shader_binding(s, 3)->offset, entry, 16);
    ng_desc_storage_buffer(entry, base + counts, 16);
    copy(table + ng_shader_binding(s, 4)->offset, entry, 16);
    const struct ngs_binding *const pb = ng_shader_binding(s, 5); /* the picture (both passes); unread without it */
    if (pb) {
        if (picture_ok)
            ng_desc_storage_buffer(entry, base + OFF_TEXT_PICTURE, TEXT_PICTURE_BYTES);
        else
            ng_desc_storage_buffer(entry, base + OFF_TEXT_FONT, TEXT_FONT_BYTES);
        copy(table + pb->offset, entry, 16);
    }
    flush(table, TABLE2_STEP);
}

/* the counts of the frame that had this ring place before (done now), then cleared for this one. Under the logo the
 * pass counts the black texels and the others apart (TEXT_SEEN_BLACK, TEXT_SEEN_LIT): the samples are the two
 * together. (Until 2026-12-09 the black ones were read as the samples: "lit" came out above 1000, as lit / black) */
static void seen_read(uint32_t at)
{
    volatile uint32_t *const n = (volatile uint32_t *)(gpu + at);
    flush(gpu + at, TARGETS * 16);
    uint32_t black = 0, lit = 0, marks = 0;
    for (uint32_t i = 0; i < TARGETS; i++) {
        black += n[i * 4 + TEXT_SEEN_BLACK], lit += n[i * 4 + TEXT_SEEN_LIT];
        marks += n[i * 4 + TEXT_SEEN_PROBES] == TEXT_PROBES;
        for (uint32_t k = 0; k < 4; k++)
            n[i * 4 + k] = 0;
    }
    flush(gpu + at, TARGETS * 16);
    struct ng_text *const t = block();
    t->mark_frames += marks != 0 && t->mark_frames != 0xffffu;
    uint32_t samples, per_mille;
    const int p = ti_seen(black, lit, &samples, &per_mille);
    if (p < 0)
        return;
    picture = p;
    t->intro_lit = per_mille;
    if (!t->intro_first)
        t->intro_first = (uint16_t)(per_mille + 1);
}

/* the pass into each target; the last is the game's buffer `game` (0 or 1) and is copied into block 2 before the text
 * goes in when `keep`. 1 = words put, 0 = nothing put, -1 after fail() */
static int emit(struct cb_head *cb, const uint64_t *targets, uint32_t count, uint32_t ten, uint32_t game, int keep)
{
    struct ng_text *t = block();
    tg_finish(&draft, shown_w, shown_h);
    if (!(draft.grid.head.size & 0xffff) || !(draft.grid.head.size >> 16))
        return 0;
    const uint32_t ring = frame_no % TEXT_RING, done = marker();
    int fresh = 0;
    if ((int32_t)(done - ring_seq[ring]) < 0) {
        t->skipped++; /* a frame in flight still reads this place's tables: no text in this one */
        return 0;
    }
    seen_read(OFF_TEXT_RING + ring * TEXT_RING_STEP + SEEN);
    const uint32_t grid = tg_pick(&up, tg_sum(&draft), draft.grid.head.size, done, &fresh);
    if (grid > 1) {
        t->skipped++;
        return 0;
    }
    if (fresh) {
        uint8_t *const at = gpu + OFF_TEXT_GRID + grid * TEXT_GRID_STEP;
        copy(at, &draft.grid, sizeof draft.grid);
        flush(at, sizeof draft.grid);
    }
    /* the size of the grid the GPU reads: when a frame in flight kept the other grid busy that is the older one */
    const uint32_t w = up.size[grid] & 0xffff, h = up.size[grid] >> 16;
    frame_no++;
    const uint32_t place = OFF_TEXT_RING + ring * TEXT_RING_STEP;
    const struct ngs_header *s = sh[ten];
    const uint64_t base = (uint64_t)(uintptr_t)gpu, code = base + (ten ? OFF_TEXT_CODE_HDR : OFF_TEXT_CODE);
    keep = keep && others && game < 2 && launch->block_at[2] && !capture_busy(); /* the mark alone: no copy (above) */
    const int mark = draft.grid.head.mark_z != 0 && !ten;
    /* the copy's table in this ring place, with the game's buffer as it is registered now: also while paused, when
     * the stage's own tables wait for the next showing to follow a new registration */
    const uint32_t copy_table = (place + 0x100 + TARGETS * TABLE2_STEP - OFF_TABLE2) / TABLE2_STEP;
    if (keep) {
        const struct ng_image images[2] = { block_rows(launch->game_buffer[game]), block_rows(launch->block_at[2]) };
        table2_write(copy_table, copy_shader, OFF_UBO2, images, 2);
    }
    stage_block(place, shown_w, shown_h, 0.0f);
    if (mark)
        stage_block(place + PROBE_BLOCK, shown_w, shown_h, 1.0f); /* phase 1: the pass runs as the probes */
    uint32_t words[2 * NG_BARRIER_WORDS + (2 * TARGETS + 1) * NG_DISPATCH_MAX_WORDS + NG_DONE_WORDS];
    struct ng_words out = { words, words + sizeof words / sizeof words[0], 0 };
    ng_emit_barrier(&out, base + OFF_TEXT, ++barrier_no); /* what the generator and the game wrote is there first */
    /* the game's frame as it is into block 2, beside the passes into NG's frames (they read nothing of either) */
    if (keep && ng_emit_dispatch(&out, copy_shader, base + OFF_CODE2, table2(copy_table),
                                 ng_groups(COPY_WIDTH, copy_shader->workgroup[0]),
                                 ng_groups(copy_height, copy_shader->workgroup[1])) != 0) {
        fail(NG_FAIL_CMD_SPACE, -7);
        return -1;
    }
    for (uint32_t i = 0; i < count && i < TARGETS; i++) {
        uint8_t *const table = gpu + place + 0x100 + i * TABLE2_STEP;
        const uint32_t format = ten ? NG_FMT_RGB10A2 : NG_FMT_RGBA8;
        table_write(table, s, place, targets[i], grid, format, place + SEEN + i * 16);
        if (keep && i + 1 == count)
            ng_emit_barrier(&out, base + OFF_TEXT, ++barrier_no); /* the copy has read the game's frame */
        /* the probes first, one group: the dispatch's flush holds the pass until they are done, and they write only
         * this target's counts, which the pass reads */
        uint8_t *const probes = gpu + place + PROBE_TABLES + i * TABLE2_STEP;
        if (mark) {
            table_write(probes, s, place + PROBE_BLOCK, targets[i], grid, format, place + SEEN + i * 16);
            if (ng_emit_dispatch(&out, s, code, (uint64_t)(uintptr_t)probes, 1, 1) != 0) {
                fail(NG_FAIL_CMD_SPACE, -7);
                return -1;
            }
        }
        if (ng_emit_dispatch(&out, s, code, (uint64_t)(uintptr_t)table, ng_groups(w, s->workgroup[0]),
                             ng_groups(h, s->workgroup[1])) != 0) {
            fail(NG_FAIL_CMD_SPACE, -7);
            return -1;
        }
    }
    ng_emit_done(&out, base + OFF_TEXT + MARKER, ++seq);
    up.seq[grid] = seq, ring_seq[ring] = seq;
    if (put(cb, words, (uint32_t)(out.at - words)) != 0)
        return -1;
    if (game < 2) {
        copy_of = keep ? game : NO_COPY;
        /* the text in this buffer: without the copy the next frame's added frames may not read it (text_older_marked).
         * The mark alone is not counted (above): the next frame reads this buffer itself */
        marked |= others ? 1u << game : 0;
    }
    t->frames++;
    return 1;
}

int text_emit(struct cb_head *cb, uint32_t index, const uint32_t *blocks, uint32_t count, uint32_t gen, uint64_t t)
{
    side_busy = 0; /* the stage's marker covers all that is in flight now */
    const uint32_t k = ready() && fits() ? kind(1) : 0;
    if (!frame_draft(gen, 1, k, t)) /* t: show.c's, the hitch recorder's too */
        return 0;
    uint64_t targets[TARGETS];
    uint32_t n = 0;
    for (uint32_t j = 0; j < count && n + 1 < TARGETS; j++)
        if (blocks[j] < launch->blocks)
            targets[n++] = launch->block_at[blocks[j]];
    targets[n++] = launch->game_buffer[index];
    return emit(cb, targets, n, k == 2, index, 1) < 0 ? -1 : 0;
}

int text_side_busy(void)
{
    return side_busy && !dead;
}

void text_side(struct cb_head *cb, uint32_t index, int ours, uint32_t now)
{
    const uint32_t c = g->copy;
    const int early = c == NG_COPY_HELD || c == NG_COPY_MEASURE; /* before the stage (core/show.c): its copy is kept too */
    if ((c != NG_COPY_PAUSED && c != NG_COPY_REFUSED && !(c == NG_COPY_UNFIT && g->copy_detail == -111) && !early) || dead ||
        !ready())
        return;
    if (side_busy && marker() == seq)
        side_busy = 0, g->gpu_busy = rate_set; /* every pass of this state is done; Unlocked's rate may still hold */
    if (side_busy && now - side_at > COPY_TIMEOUT) {
        g->gpu_keep = 1; /* the GPU never answered: it may still write NG's memory */
        g->gpu_busy = rate_set; /* Unlocked's flip rate still to be put back (show.c unlocked_flip) */
        block()->hold = 0;
        dead = 1;
        copy_of = NO_COPY;
        return;
    }
    const uint32_t k = ours && !g->stop && fits() ? kind(0) : 0;
    /* frame generation waits (NG_COPY_HELD) and the frames are registered 10-bit: their depth is decided only once the
     * stage shows (core/hdr.c). No logo over them: it could not be drawn right */
    if (c == NG_COPY_HELD && ours && !g->stop && fits() && !k)
        ti_intro_skip(&intro, NG_INTRO_DEPTH);
    if (!frame_draft(TI_GEN_OFF, 0, k, ticks())) /* no shown frame, so no hitch: the graph's own time stamp */
        return;
    const uint64_t target = launch->game_buffer[index];
    /* paused, and before the stage: the copy, so the first added frames when it goes (on again) do not read this text.
     * After a refusal the stage does not come back: no copy */
    const int rc = emit(cb, &target, 1, k == 2, index, c == NG_COPY_PAUSED || early);
    if (rc > 0) {
        side_busy = 1, side_at = now;
        g->gpu_busy = 1; /* the stub reads it at the next flip, on this thread */
    }
}
