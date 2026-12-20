/* inject_text.h - the text layer (core/text.c) in inject_test: the stand-in GPU's part for its pass, and its sessions.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Included by inject_test.c before main(). The stand-in does not draw: it checks each text dispatch's table where a
 * mistake would show on the console as a GPU fault or text in a wrong frame (the frame's descriptor: address, display
 * layout, 8-bit or 10-bit; the grid and the font in NG's GPU block; the dispatch covering the grid's rectangle), notes
 * which frame it went into, and how many resolves ran before it in the same flip. The 8-bit pass's picture (binding 5,
 * the intro's sunset look) is NG's block's at 0x1a0000 and holds tools/gen_sunset.py's picture there.
 *
 * Sessions on a 1920 x 1080 display with MOTION:
 *   the intro over the game's black screen after its loading screens (no upscaler, black under the logo), the world
 *   (its upscaler each frame):
 *   the intro fades, the version banner follows, then with nothing to show no text pass runs; the game's own picture
 *   under the logo: it stays its least time, then fades; NG that comes in over the game's picture shows none;
 *   the stats and the graph through camera cuts and a menu, one and two added frames: the text goes after the
 *   resolves into each added frame and the game's;
 *   paused: into the game's frame alone, the GPU marked busy while a pass is out, the stop clean;
 *   the system refuses the added frames: the reason in the game's frames while the loader waits (hold);
 *   10-bit output (hdr = 1): the 10-bit variant with 10-bit descriptors;
 *   the sunset look (intro_style 1): the picture in place of the outline over the black screen, measured as the
 *   outline is; on 10-bit frames the outline.
 * FSR3 sessions (fsr3_test.h) draw the rates too: text after its resolve, into its frames.
 *
 * The review's findings: the stand-in pass leaves a mark in each frame it draws into, and every generator's stand-in
 * (MOTION's resolve, 8-bit and 10-bit, the mix, FSR3's resolve) counts a mark in either of its two frames: the older
 * frame's text carried into an added frame and drawn again there (text_in_inputs, 0 in every session; the copies into
 * block 2 and into NG's buffers count too), and the core's own count of such flips (text_carried) is 0 at every stop.
 * Without a copy of the older frame from before its text (the game flips one buffer twice; the debug capture holds
 * block 2 until the loader read its picture, written by the stand-in as marks there) the added frames are the game's
 * newer frame as it is (text_as_is), and no session but those two has such a flip. fps_counter 0
 * with intro 0 (the debug flavour's switch): no text pass at all, no banner; the release flavour reads the constant 1,
 * the logo and the banners always on. No upscaler hook: the intro ends soon and the banner says why. No
 * loader block: the core leaves the game's spare data alone. The loader's helpers for the block and its status line.
 */
#include <time.h>

#include "../../common/ng_text.h"
#include "../../core/text.h"
#include "../../loader/text.h"

#define TEXT_MARK 0x7e5a3c1eu /* no byte the same: the stand-in game fills its frames with one byte value */
static uint64_t text_mark_off[8];
static int text_marks;

/* the stand-in pass's mark: one pixel at the corner of what it covers, in the display's layout */
static void text_mark(uint64_t frame, uint32_t width, uint32_t x, uint32_t y)
{
    const uint64_t off = ng_tiled_offset(width, x, y);
    int i = 0;
    while (i < text_marks && text_mark_off[i] != off)
        i++;
    if (i == text_marks && text_marks < 8)
        text_mark_off[text_marks++] = off;
    *(uint32_t *)(uintptr_t)(frame + off) = TEXT_MARK;
}

static int text_seen(uint64_t frame)
{
    for (int i = 0; i < text_marks && frame; i++)
        if (*(const uint32_t *)(uintptr_t)(frame + text_mark_off[i]) == TEXT_MARK)
            return 1;
    return 0;
}

static void text_game_draws(uint64_t frame)
{
    for (int i = 0; i < text_marks && frame; i++)
        *(uint32_t *)(uintptr_t)(frame + text_mark_off[i]) = 0;
}

static uint64_t t_image_at(const uint32_t *e) { return (uint64_t)e[0] << 8 | (uint64_t)(e[1] & 0xff) << 40; }
static uint64_t t_buffer_at(const uint32_t *e) { return e[0] | (uint64_t)(e[1] & 0xffff) << 32; }

/* what the stand-in game shows under the intro's logo: 0 black (its screen at the start), 1 its own picture with one
 * dark texel in 160 (both words count, as on the console). The stand-in pass counts it into the target's own place as
 * the shader does: the black texels into word 0, the others into word 1 (core/text.h TEXT_SEEN_*; the console's readings of 2026-12-09 prove the shader so: three "lit N of
 * 1000" above 1000, each lit * 1000 / black of 2072 samples). It does not read the frame, so the shader's own
 * measurement (one texel in 8 x 8 clear of the logo's outline, luminance above 0.1) is proven only on the console:
 * status.txt text_intro= lit N of 1000. Before that the stand-in game shows its loading screens: its own picture for
 * the first text_game_loading passes with the logo laid out, then the screen text_game_lit says (the logo comes only on
 * black after the game's own picture, core/text.h) */
static int text_game_lit, text_game_loading;
static int text_logo_frames; /* passes with the logo laid out */
/* the stand-in game's VI on its pause menu: 1 = the probes' run finds it (it counts every probe as passed) */
static int text_game_vi;
static uint64_t text_probe_pending; /* the frame the last probes' run read, until the pass into it */
static int text_probe_runs, text_probe_order_bad, text_mark_frames_drawn;
static int text_picture_frames, text_picture_bad; /* passes with the sunset picture laid out; 8-bit passes whose picture
                                                   * binding or block was wrong */
static const uint32_t *text_pic; /* the picture's place in NG's block, as the last 8-bit pass had it bound */

/* shaders/probe/view (core/capture.c): its picture goes into block 2 as plain rows. The stand-in finds block 2 among
 * its table's images and leaves the text pass's marks there in place of the picture: a generator that read block 2 as
 * the older frame while the capture holds it counts in text_in_inputs, and a copy of the text layer's into it while
 * the loader has not read it out wipes them */
static struct ng_launch text_l;
static int text_views;
static int text_view_gpu(const uint32_t *user)
{
    const uint8_t *const table = (const uint8_t *)(uintptr_t)(0x200000000ull | user[2]);
    const uint64_t block2 = text_l.block_at[2];
    int found = 0;
    for (uint32_t off = 0; off + 32 <= 2 * 0x100 && !found; off += 16)
        found = block2 && t_image_at((const uint32_t *)(table + off)) == block2;
    if (!found)
        return -68;
    for (int i = 0; i < text_marks; i++)
        *(uint32_t *)(uintptr_t)(block2 + text_mark_off[i]) = TEXT_MARK;
    text_views++;
    return 0;
}

static int text_gpu(uint64_t code, const uint32_t *user, const uint32_t *groups, const uint32_t *threads)
{
    const struct { uint32_t ubo[4], dst[8], grid[4], font[4], seen[4], pic[4]; } *t = (void *)(uintptr_t)(0x200000000ull | user[2]);
    const int hdr = (code & 0x1fffff) == 0xb6200;
    const uint64_t ubo = t_buffer_at(t->ubo), grid = t_buffer_at(t->grid), font = t_buffer_at(t->font), to = t_image_at(t->dst);
    const uint64_t seen = t_buffer_at(t->seen);
    /* the frame block sits in the ring at 0xb4100 + n * 0x800 of the 64 KiB-aligned GPU block; the probes' at + 0x40 */
    const uint32_t in_ring = (uint32_t)((ubo & 0xffff) - 0x4100) % 0x800;
    if ((ubo & 0xffff) < 0x4100 || (in_ring != 0 && in_ring != 0x40) || ((ubo & 0xffff) - 0x4100) / 0x800 >= 4)
        return -60;
    const int probes = in_ring == 0x40;
    const uint64_t place = ubo - in_ring;
    const uint64_t base = place - 0xb4100 - ((place & 0xffff) - 0x4100);
    if (code != base + (hdr ? 0xb6200 : 0xb0000) || font != base + 0xb8000 || (grid != base + 0xc0000 && grid != base + 0xc8000))
        return -61;
    if (seen < place + 0x80 || seen >= place + 0x80 + 3 * 16 || (seen - place) % 16 || t->seen[2] != 16)
        return -65; /* the counts under the logo: this target's own, between the frame block and the tables */
    if ((t->dst[3] & 0x01f00000) != 0x01b00000 || format_of(t->dst) != (hdr ? 50u : 56u) || !to || t->dst[4])
        return -62; /* the display's tiled layout, the frame's format */
    { /* the picture: binding 5 of both passes, its place in NG's block, tools/gen_sunset.py's head there (or the card's) */
        const uint32_t *const pic = (const uint32_t *)(uintptr_t)(base + 0x1a0000);
        text_picture_bad += t_buffer_at(t->pic) != base + 0x1a0000 || t->pic[2] != TEXT_PICTURE_BYTES ||
                            pic[0] != TEXT_PICTURE_MAGIC ||
                            (pic[1] != (TEXT_PICTURE_W | TEXT_PICTURE_H << 16) && (pic[1] & 0xffff) != pic[1] >> 16);
        text_pic = pic;
    }
    const int32_t *block = (const int32_t *)(uintptr_t)ubo;
    const uint32_t w = ((t->dst[2] & 0x3fff) << 2 | t->dst[1] >> 30) + 1, h = (t->dst[2] >> 14 & 0x3fff) + 1;
    if ((uint32_t)block[2] != w || (uint32_t)block[3] != h)
        return -63;
    const uint32_t *head = (const uint32_t *)(uintptr_t)grid;
    uint32_t *const n = (uint32_t *)(uintptr_t)seen;
    float phase;
    memcpy(&phase, &block[4], 4);
    if (probes) { /* the probes' run: one group of 8 x 8 (one probe an invocation), the mark in the grid, 8-bit only */
        if (hdr || phase != 1.0f || groups[0] != 1 || groups[1] != 1 || groups[2] != 1 || threads[0] * threads[1] < TEXT_PROBES ||
            !head[224] || (head[227] >> 8 & 255u) != TEXT_PROBES)
            return -66;
        for (uint32_t i = 0; i < TEXT_PROBES; i++) /* every probe inside the frame */
            if ((head[228 + i] & 0x1fffu) >= w || (head[228 + i] >> 13 & 0x1fffu) >= h)
                return -67;
        n[2] = text_game_vi ? TEXT_PROBES : 0, n[3] = text_game_vi ? 4u * (24u | 24u << 10 | 36u << 20) : 0;
        text_probe_runs++;
        text_probe_pending = to;
        return 0;
    }
    if (head[224]) { /* the mark: its probes ran just before, into this same frame and counts */
        text_probe_order_bad += text_probe_pending != to || phase != 0.0f;
        text_mark_frames_drawn += n[2] == TEXT_PROBES;
    }
    text_probe_pending = 0;
    const uint32_t ox = head[0] & 0xffff, oy = head[0] >> 16, sw = head[1] & 0xffff, sh = head[1] >> 16;
    if (!sw || !sh || ox + sw > w || oy + sh > h || threads[0] != 8 || threads[1] != 8 || groups[0] * 8 < sw ||
        groups[1] * 8 < sh || groups[0] * 8 >= sw + 8 || groups[1] * 8 >= sh + 8 || groups[2] != 1)
        return -64;
    if (head[221] || head[243]) { /* the logo: 160 samples, black or the picture's 159 lit and 1 black, as the shader counts */
        const int lit = text_game_lit || text_game_loading > 0;
        text_game_loading -= text_game_loading > 0;
        n[0] += lit ? 1 : 160, n[1] += lit ? 159 : 0;
        text_logo_frames++;
        text_picture_frames += head[243] != 0;
        /* the picture in place of the outline; the sunset (no card parts) in the 8-bit pass only */
        text_picture_bad += head[243] && (head[221] || (hdr && !head[246]));
    }
    text_mark(to, w, ox, oy);
    if (text_n < 4)
        text_into[text_n] = to, text_resolves[text_n] = resolve_n;
    text_n++;
    text_grid = head;
    text_passes += !hdr;
    text_hdr_passes += hdr;
    fsr3_note('t');
    return 0;
}

/* row r of the grid the GPU read last, as text */
static const char *text_row(uint32_t r)
{
    static char s[193];
    uint32_t n = 0;
    const uint16_t *cells = (const uint16_t *)(text_grid + 256);
    for (uint32_t c = 0; c < 192 && text_grid; c++) {
        const uint32_t code = cells[r * 192 + c] & 127u;
        s[n++] = code ? (char)code : ' ';
    }
    while (n && s[n - 1] == ' ')
        n--;
    s[n] = 0;
    return s;
}

static int text_grid_has(const char *what)
{
    for (uint32_t r = 0; r < 68; r++)
        if (strstr(text_row(r), what))
            return 1;
    return 0;
}

static double text_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* a 1920 x 1080 display with six blocks: NG's four scan-out buffers and two plain ones */
static uint8_t *text_mem[8];
static void text_launch(uint64_t format)
{
    memset(&text_l, 0, sizeof text_l);
    struct ng_image tiled;
    ng_image_tiled(&tiled, NG_FMT_RGBA8, 1920, 1080);
    const uint64_t bytes = (tiled.bytes + 4096 * 4 - 1) / (4096 * 4) * (4096 * 4);
    text_l.magic = NG_LAUNCH_MAGIC;
    text_l.block_bytes = bytes;
    text_l.blocks = 6, text_l.display_want = 4;
    text_l.expanded = 1, text_l.expand_calls = 1;
    text_l.game_count = 2, text_l.first_index = 2, text_l.handle = 2;
    text_l.attribute[1] = 1920ull << 32, text_l.attribute[2] = 1080;
    text_l.attribute[4] = format;
    for (int i = 0; i < 8; i++) {
        if (!text_mem[i])
            text_mem[i] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (i < 6)
            text_l.block_at[i] = (uint64_t)(uintptr_t)text_mem[i];
        else
            text_l.game_buffer[i - 6] = (uint64_t)(uintptr_t)text_mem[i];
    }
}

/* a session as scene_session starts it, with the loader's text block. calls: the upscaler runs from the start */
static void text_start(struct session *t, const char *stub, const char *core, struct scene_run *r, uint32_t added,
                       int32_t level, int32_t hdr)
{
    vblank_spin = 0, gpu_mode = GPU_RIGHT, tile_fault = 0, refuse_extra = 0;
    start(t, stub, core);
    t->s->launch_at = (uint64_t)(uintptr_t)&text_l;
    t->s->stay = 1;
    t->s->tsc_hz = 300000000ull; /* the core's clock runs about ten times fast here: its seconds pass in a test */
    t->s->cfg.enabled = 1, t->s->cfg.queue = 2, t->s->cfg.guard = 1, t->s->cfg.mode = added == 2 ? 1 : 0;
    t->s->run_mode = t->s->cfg.mode;
    t->s->cfg.fps_counter = level, t->s->cfg.intro = 1, t->s->cfg.hdr = hdr;
    t->s->cfg_set = 1;
    flip_rate = 1, rate_calls = queue_now = 0;
    text_game_lit = 0, text_game_loading = 3, text_logo_frames = 0, text_game_vi = 0;
    text_probe_runs = text_probe_order_bad = text_mark_frames_drawn = 0;
    text_picture_frames = text_picture_bad = 0;
    t->s->cfg.pause_mark = 0; /* its own session below: elsewhere the passes are those of the text alone */
    t->s->cfg.intro_style = 0; /* the outline; the sunset has its own session */
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    tx->magic = NG_TEXT_MAGIC;
    snprintf(tx->version, sizeof tx->version, "ng-test");
    tx->patches_on = 3, tx->xml_on = 1;
    tx->stats = (struct ng_stats){ 1, 55, 61, 33, 20, 2230, 180 };
    *r = (struct scene_run){ t, &text_l, core, (struct ng_apply *)((uint8_t *)t->s + NG_APPLY_OFFSET), 1, added, 1.0f, 0 };
    struct ng_apply *a = r->apply;
    a->magic = NG_APPLY_MAGIC;
    a->words_at[NG_APPLY_MOTION] = 1;
    for (int i = 0; i < 8; i++)
        a->words[NG_APPLY_MOTION][i] = 0x77770000u + (uint32_t)i;
    a->words[NG_APPLY_MOTION][1] = 0xc1d00000u, a->words[NG_APPLY_MOTION][2] = 23u | 63u << 14; /* 96 x 64 */
    a->words_at[NG_APPLY_DEPTH] = 1;
    a->words[NG_APPLY_DEPTH][0] = 0x88880000u;
}

/* a session whose flips may have the added frames as the game's newer frame as it is (text_as_is): those of the
 * windows without a copy of the older frame; every other session has none */
static int text_as_is_ok;

static void text_stop(struct session *t, const char *core)
{
    EXPECT(t->s->text_carried == 0 && (text_as_is_ok || t->s->text_as_is == 0));
    if (fails)
        printf("  stop: flips made from a frame with the text %u, the newer frame as it is %u\n", t->s->text_carried,
               t->s->text_as_is);
    text_as_is_ok = 0;
    t->s->stop = 1;
    for (int i = 0; i < 60 && t->s->state != NG_ST_STOPPED; i++)
        frame(t, core);
    EXPECT(t->s->state == NG_ST_STOPPED && (t->s->released & 3) == 3 && t->s->gpu_keep == 0);
}

/* one flip; the text passes of it checked: after the resolves, into each frame flipped, then the game's */
static int text_step(struct scene_run *r, int calls, int cut, float fov, int expect, int want_text)
{
    text_n = 0;
    const uint32_t index = r->frame & 1u;
    scene_step(r, calls, cut, fov, expect);
    if (!want_text)
        return text_n == 0;
    int bad = text_n != flip_n;
    for (int j = 0; j < flip_n - 1 && j < 3 && !bad; j++) {
        const uint32_t shown = (uint32_t)flip_log[j] - text_l.first_index;
        bad += shown >= 4 || text_into[j] != text_l.block_at[ng_launch_shown(shown)];
        bad += expect >= 0 && text_resolves[j] != (int)r->added; /* after the resolves */
    }
    if (!bad)
        bad += text_into[flip_n - 1] != text_l.game_buffer[index];
    return !bad;
}

static void text_intro_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    struct ng_text *tx;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    text_in_inputs = 0;
    /* the game's loading screens, then its black screen: no upscaler, the picture and then black under the logo.
     * Nothing before the tile test; then the intro, over the mixed frames: a few frames unseen while the pass measures
     * the loading screens and the black after them, then shown */
    int early = 0, intro_frames = 0, bad = 0, looked = 0;
    for (int i = 0; i < 800; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        early += text_n && !t->s->tile_tested;
        if (t->s->copy == NG_COPY_SHOWING && text_n) {
            intro_frames++;
            looked += tx->intro == TI_INTRO_LOOK;
            bad += text_n != 2 || text_into[1] != text_l.game_buffer[(r.frame - 1) & 1] ||
                   (tx->intro != TI_INTRO_SHOW && tx->intro != TI_INTRO_LOOK) || !text_grid || !text_grid[221];
        }
    }
    EXPECT(early == 0 && bad == 0 && intro_frames > 300 && tx->intro == TI_INTRO_SHOW && looked >= 4 && looked < 20);
    EXPECT(!text_grid_has("FGNG") && !text_grid_has("NG-TEST") && tx->intro_lit == 0); /* the logo alone: no cells */
    EXPECT(!text_grid_has("R ") && tx->banner == 0); /* fps_counter 0; the version banner waits for the intro */
    if (fails)
        printf("  intro: early %d frames %d looked %d bad %d state %u mix %u real %u\n", early, intro_frames, looked, bad,
               tx->intro, t->s->mix_frames, t->s->real_frames);
    /* the world: the upscaler each frame. The intro fades, the banner follows, then nothing */
    int fading = 0, banner = 0, after = 0, steps = 0;
    const double t0 = text_now();
    while (text_now() - t0 < 20.0 && (tx->intro != TI_INTRO_DONE || tx->banner)) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        fading += tx->intro == TI_INTRO_FADE;
        banner += tx->banner == NG_BANNER_START && text_n == 2;
        steps++;
    }
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        after += text_n;
    }
    EXPECT(tx->intro == TI_INTRO_DONE && fading > 0 && banner > 0 && after == 0 && t->s->warp_frames > 8);
    EXPECT(tx->intro_end == NG_INTRO_WORLD && tx->intro_shown_ms > 0 && tx->intro_black_ms == 0);
    /* the logos' added frames (the nearer game frame as it is, no snapshot yet) and MOTION's read no frame with NG's text */
    EXPECT(text_in_inputs == 0 && t->s->real_frames > 300);
    EXPECT(text_grid_has("PS5 FGNG NG-TEST - 30 TO 60 FPS") && text_grid_has("FRAME GEN ON: MOTION"));
    if (fails)
        printf("  world: steps %d fading %d banner %d after %d intro %u banner %u warps %u real %u text read %d\n", steps,
               fading, banner, after, tx->intro, tx->banner, t->s->warp_frames, t->s->real_frames, text_in_inputs);
    text_stop(t, core);
}

/* the game's own picture comes under the logo (its loading screen): the logo stays its least time, then fades; NG that
 * comes in when the picture is there already shows no logo. The status line says why it ended */
static void text_picture_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    for (int i = 0; i < 3000 && tx->intro != TI_INTRO_SHOW; i++)
        scene_step(&r, 0, 0, 0, -1);
    for (int i = 0; i < 20; i++)
        scene_step(&r, 0, 0, 0, -1);
    text_game_lit = 1;
    int shown = 0, faded = 0;
    const double t0 = text_now();
    while (text_now() - t0 < 10.0 && tx->intro != TI_INTRO_DONE) {
        scene_step(&r, 0, 0, 0, -1);
        shown += tx->intro == TI_INTRO_SHOW;
        faded += tx->intro == TI_INTRO_FADE;
    }
    char line[NG_TEXT_STATUS_MAX];
    ng_text_status(line, sizeof line, tx);
    EXPECT(tx->intro == TI_INTRO_DONE && tx->intro_end == NG_INTRO_PICTURE && shown > 3 && faded > 0);
    /* 159 of 160 lit: 993 of 1000 (before 2026-12-09 the core read the black ones as the samples: 159000) */
    EXPECT(tx->intro_shown_ms >= TI_INTRO_MIN_MS && tx->intro_black_ms > 0 && tx->intro_lit == 993);
    EXPECT(strstr(line, ", lit 993 of 1000") != NULL);
    EXPECT(strstr(line, "text_intro=ended by the game's own picture, shown ") != NULL);
    if (fails)
        printf("  picture: intro %u end %u shown %d faded %d shown_ms %u black_ms %u lit %u\n  %s", tx->intro, tx->intro_end,
               shown, faded, tx->intro_shown_ms, tx->intro_black_ms, tx->intro_lit, line);
    text_stop(t, core);

    /* NG comes in when the game's own picture is there: laid out unseen, measured, gone; never shown */
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    text_game_lit = 1;
    int seen_shown = 0;
    for (int i = 0; i < 800; i++) {
        scene_step(&r, 0, 0, 0, -1);
        seen_shown += tx->intro == TI_INTRO_SHOW || tx->intro == TI_INTRO_FADE;
    }
    /* it keeps looking (TI_LOOK_PICTURE_MS: the black after the game's loading screens may come many seconds later), unseen */
    EXPECT(tx->intro == TI_INTRO_LOOK && tx->intro_end == NG_INTRO_NOT_YET && seen_shown == 0 && text_logo_frames > 0);
    ng_text_status(line, sizeof line, tx);
    EXPECT(tx->intro_black_ms == 0 && tx->intro_shown_ms == 0 && /* never black: no black time */
           strstr(line, "text_intro=not over yet, lit 993 of 1000") != NULL &&
           strstr(line, "text_intro_trace=lit of 1000 each 4 s from the first look: 992") != NULL);
    if (fails)
        printf("  picture first: intro %u end %u shown %d logo frames %d\n", tx->intro, tx->intro_end, seen_shown,
               text_logo_frames);
    text_stop(t, core);
}

static void text_stats_session(struct session *t, const char *stub, const char *core, uint32_t added)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, added, 3, 0);
    text_in_inputs = 0;
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= 8 && t->s->added_per_frame == added);
    int ok = 0, n = 0;
    for (int i = 0; i < 40; i++, n++)
        ok += text_step(&r, 1, 0, 1.0f, EXP_WARP, 1);
    /* scene changes: the text is in the added frames whatever they are made of */
    ok += text_step(&r, 1, 1, 1.0f, EXP_REAL, 1), n++;
    ok += text_step(&r, 1, 0, 1.0f, EXP_WARP, 1), n++;
    ok += text_step(&r, 1, 0, 1.5f, EXP_REAL, 1), n++;
    ok += text_step(&r, 1, 0, 1.5f, EXP_WARP, 1), n++;
    for (int i = 0; i < 4; i++, n++)
        ok += text_step(&r, 0, 0, 0, EXP_REAL, 1);
    ok += text_step(&r, 1, 0, 1.5f, EXP_REAL, 1), n++;
    for (int i = 0; i < 4; i++, n++)
        ok += text_step(&r, 1, 0, 1.5f, EXP_WARP, 1);
    EXPECT(ok == n && r.bad == 0);
    /* MOTION's frames, the cuts' and the menu's (the nearer frame, scene.glsl): none had the text of the frame before */
    EXPECT(text_in_inputs == 0 && t->s->real_frames > 0);
    if (fails)
        printf("  stats: added %u text read by a resolve %d real %u\n", added, text_in_inputs, t->s->real_frames);
    /* what it shows: the counter's place (x 70, y 128 on the frame, under the game's status bars: row 8 at half size),
     * the stats, the graph */
    EXPECT(!strncmp(text_row(8), "       R ", 9) && strstr(text_row(8), "  G ") && strstr(text_row(8), "  T "));
    EXPECT(!strncmp(text_row(9), "       MOTION  ", 15) && strstr(text_row(9), "BUFFER 1920X1080") && strstr(text_row(10), "FRAME ") && strstr(text_row(10), " MS  LAG "));
    EXPECT(!strcmp(text_row(11), "       CPU  55\x7f" "C  20%") && !strcmp(text_row(12), "       GPU  61\x7f" "C  2230 MHZ"));
    EXPECT(!strcmp(text_row(13), "       FAN  33%   POWER 180 W") && !strncmp(text_row(19), "       MAX ", 11));
    EXPECT(text_grid && text_grid[22] > 20 && text_grid[22] <= 120 && text_passes > 0 && text_hdr_passes == 0);
    if (fails)
        for (uint32_t row = 7; row < 21; row++)
            printf("  row %u: %s\n", row, text_row(row));

    /* paused: the game's frames alone, the GPU busy while a pass is out; then the stop */
    t->s->cfg.enabled = 0;
    for (int i = 0; i < 40 && t->s->copy != NG_COPY_PAUSED; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->copy == NG_COPY_PAUSED);
    int paused_ok = 0, busy = 0;
    for (int i = 0; i < 20; i++) {
        text_n = 0;
        const uint32_t index = r.frame & 1u;
        scene_step(&r, 1, 0, 1.0f, -1);
        paused_ok += text_n == 1 && flip_n == 1 && text_into[0] == text_l.game_buffer[index];
        busy += t->s->gpu_busy == 1;
    }
    EXPECT(paused_ok == 20 && busy == 20 && strstr(text_row(8), "FG OFF  R "));
    if (fails)
        printf("  paused: ok %d busy %d row %s\n", paused_ok, busy, text_row(8));
    /* on again: the first added frames read the copy the paused frames left, not their text */
    t->s->cfg.enabled = 1;
    const uint32_t warps0 = t->s->warp_frames + t->s->mix_frames;
    for (int i = 0; i < 40; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->copy == NG_COPY_SHOWING && t->s->warp_frames + t->s->mix_frames > warps0 && text_in_inputs == 0);
    text_stop(t, core);
}

/* the system takes no second flip: the stage ends, the reason stays on the game's frames while the loader holds */
static void text_refused_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 1, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    for (int i = 0; i < 3000 && t->s->copy != NG_COPY_SHOWING; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    refuse_extra = 1;
    int held = 0, drawn = 0;
    for (int i = 0; i < 60; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        held += tx->hold == 1;
        drawn += t->s->copy == NG_COPY_REFUSED && text_n == 1 && text_into[0] == text_l.game_buffer[(r.frame - 1) & 1];
    }
    EXPECT(t->s->copy == NG_COPY_REFUSED && held > 40 && drawn > 40 && tx->banner == NG_BANNER_REFUSED);
    EXPECT(text_grid_has("THE SYSTEM TOOK NO ADDED FRAME: FRAME GEN STOPPED") && text_grid_has("FG OFF  R "));
    if (fails)
        printf("  refused: copy %u held %d drawn %d banner %u\n", t->s->copy, held, drawn, tx->banner);
    refuse_extra = 0;
    text_stop(t, core);
    EXPECT(tx->hold == 0 || t->s->state == NG_ST_STOPPED);
}

/* the game's frames look 10-bit on an 8-bit registration (core/hdr.c, ps5-mvfg's veto): paused, the game's frames
 * shown with the reason on them; 8-bit frames again: on again by itself */
static void text_hdr_pause_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 1, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    for (int i = 0; i < 3000 && t->s->copy != NG_COPY_SHOWING; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    scene_fill = 0xc5; /* top bytes >= 0xc0, not 0xff: 10-bit to the buffer test */
    int n = 0;
    for (; n < 200 && t->s->copy != NG_COPY_PAUSED; n++)
        scene_step(&r, 1, 0, 1.0f, -1);
    int drawn = 0, shown = 0;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        drawn += t->s->copy == NG_COPY_PAUSED && text_n == 1 && text_into[0] == text_l.game_buffer[(r.frame - 1) & 1];
        shown += tx->banner == NG_BANNER_HDR_PAUSED; /* before the start's banner: it pauses the stage (core/textinfo.c) */
    }
    EXPECT(n > 48 && n < 100 && t->s->copy == NG_COPY_PAUSED && t->s->hdr_why == NG_HDR_VETO && t->s->hdr_paused == 1);
    EXPECT(drawn == 30 && shown > 20 && tx->banner == NG_BANNER_HDR_PAUSED && text_grid_has("THE GAME'S HDR CHANGED: FRAME GEN PAUSED"));
    if (fails)
        printf("  HDR pause: after %d frames copy %u why %u drawn %d banner %u (%d frames)\n", n, t->s->copy, t->s->hdr_why, drawn,
               tx->banner, shown);
    scene_fill = -1;
    const uint32_t warps0 = t->s->warp_frames + t->s->mix_frames;
    for (int i = 0; i < 100; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->copy == NG_COPY_SHOWING && t->s->hdr_paused == 0 && t->s->hdr_pauses == 1 &&
           t->s->warp_frames + t->s->mix_frames > warps0 + 50);
    text_stop(t, core);
}

/* 10-bit output, forced: the 10-bit variant with 10-bit descriptors, nothing 8-bit */
static void text_hdr_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8100000022000000ull);
    text_start(t, stub, core, &r, 1, 2, 1);
    t->s->cfg.pause_mark = 1; /* 10-bit frames: no mark, no probes' run */
    text_in_inputs = 0;
    const int sdr0 = text_passes;
    text_hdr_passes = 0;
    for (int i = 0; i < 3000 && t->s->copy != NG_COPY_SHOWING; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    for (int i = 0; i < 300; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->hdr_on == 1 && text_hdr_passes > 200 && text_passes == sdr0 && text_grid_has("1920X1080 HDR"));
    EXPECT(text_in_inputs == 0 && warps_hdr > 100); /* the 10-bit resolve read no frame with NG's text */
    EXPECT(text_probe_runs == 0 && text_grid && text_grid[224] == 0);
    if (fails)
        printf("  10-bit: on %u passes %d / 8-bit %d\n", t->s->hdr_on, text_hdr_passes, text_passes - sdr0);
    text_stop(t, core);

    /* verify finding: paused, the game registers buffers of the other depth (core/hdr.c's decision, made only while
     * showing, is stale then). hdr = 0 (found by itself; the stand-in frames do not pass the buffer test, so the 10-bit
     * decision of the last showing frame is set by hand): an 8-bit registration takes the 8-bit pass at once, and the
     * registration the decision was made for takes it again. hdr = 1 forced: 10-bit whatever is registered, as hdr_poll */
    for (int32_t forced = 0; forced < 2; forced++) {
        text_launch(0x8100000022000000ull);
        text_start(t, stub, core, &r, 1, 1, forced);
        for (int i = 0; i < 3000 && (t->s->copy != NG_COPY_SHOWING || !t->s->hdr_on); i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        t->s->cfg.enabled = 0;
        for (int i = 0; i < 40 && t->s->copy != NG_COPY_PAUSED; i++)
            scene_step(&r, 1, 0, 1.0f, -1);
        t->s->hdr_on = 1; /* the decision at the last showing frame: 10-bit (core/hdr.c writes it only while showing) */
        int ten = 0, eight = 0, none = 0, ok = t->s->copy == NG_COPY_PAUSED;
        for (int phase = 0; phase < 3; phase++) {
            if (phase) { /* the same size, the other depth, then back */
                text_l.attribute[4] = phase == 1 ? 0x8000000022000000ull : 0x8100000022000000ull;
                text_l.expand_calls++;
            }
            const int s0 = text_passes, h0 = text_hdr_passes;
            for (int i = 0; i < 20; i++)
                scene_step(&r, 1, 0, 1.0f, -1);
            const int sdr = text_passes - s0, hdr = text_hdr_passes - h0;
            ten += sdr == 0 && hdr >= 10, eight += hdr == 0 && sdr >= 10, none += sdr == 0 && hdr == 0;
            ok += phase == 1 && !forced ? hdr == 0 && sdr >= 10 : sdr == 0 && hdr >= 10;
        }
        EXPECT(ok == 4 && t->s->copy == NG_COPY_PAUSED);
        if (fails)
            printf("  paused, registered anew (hdr %d): ok %d, 10-bit %d, 8-bit %d, none %d\n", forced, ok, ten, eight, none);
        text_stop(t, core);
    }
}

/* review: the banners follow the settings. fps_counter 0 and intro 0: no text pass at all, though there are reasons
 * for banners (the version at the start, FSR3 asked for on a display that is not 4K), showing and paused. intro is the
 * debug flavour's switch: the release flavour reads the constant 1 whatever cfg holds, so the same run has its passes
 * and its banner there (the owner's decision: the logo and the banners cannot be turned off) */
static void text_off_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    t->s->cfg.intro = 0, t->s->cfg.generator = 1;
    int passes = 0, banners = 0;
    for (int i = 0; i < 600; i++) {
        text_n = 0;
        scene_step(&r, i > 100, 0, 1.0f, -1);
        passes += text_n;
        banners += tx->banner != 0;
    }
    const uint32_t shown = t->s->warp_frames + t->s->mix_frames;
    t->s->cfg.enabled = 0;
    for (int i = 0; i < 100; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        passes += text_n;
    }
    if (debug_flavour)
        EXPECT(passes == 0 && banners == 0 && tx->frames == 0 && tx->banner == 0 && tx->hold == 0 && shown > 100 &&
               t->s->copy == NG_COPY_PAUSED);
    else
        EXPECT(passes > 0 && banners > 0 && tx->frames > 0 && shown > 100 && t->s->copy == NG_COPY_PAUSED);
    if (fails)
        printf("  off: passes %d banners %d frames %u banner %u shown %u copy %u\n", passes, banners, tx->frames,
               tx->banner, shown, t->s->copy);
    text_stop(t, core);
}

/* review: without the upscaler's hook the world is never seen: the intro ends after a short time (not 120 s over the
 * game), and the banner that says why follows it */
static void text_unhooked_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 1, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    r.apply->magic = 0;
    text_in_inputs = 0;
    int shown = 0, why = 0;
    const double t0 = text_now();
    while (text_now() - t0 < 8.0 && !(why && tx->intro == TI_INTRO_DONE)) {
        scene_step(&r, 0, 0, 0, -1);
        shown += tx->intro == TI_INTRO_SHOW;
        why += tx->banner == NG_BANNER_NO_MOTION && tx->intro == TI_INTRO_DONE;
    }
    EXPECT(shown > 0 && tx->intro == TI_INTRO_DONE && why > 0 && text_grid_has("THE GAME'S MOTION IS NOT REACHABLE"));
    EXPECT(t->s->mix_frames > 100 && text_in_inputs == 0); /* the mix read no frame with NG's text */
    if (fails)
        printf("  unhooked: shown %d intro %u banner %u after %.1f s mixes %u text read %d\n", shown, tx->intro, tx->banner,
               text_now() - t0, t->s->mix_frames, text_in_inputs);
    text_stop(t, core);
}

/* review: no block from the loader (the profile has no room, or the write failed): the text still shows, and the core
 * writes nothing into the game's spare data there */
static void text_unwritten_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 1, 0);
    uint8_t *const at = (uint8_t *)t->s + NG_TEXT_OFFSET;
    memset(at, 0, sizeof(struct ng_text));
    int passes = 0;
    for (int i = 0; i < 800; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        passes += text_n;
    }
    int written = 0;
    for (size_t i = 0; i < sizeof(struct ng_text); i++)
        written += at[i] != 0;
    EXPECT(passes > 100 && written == 0 && text_grid_has("R "));
    if (fails)
        printf("  unwritten: passes %d bytes written %d\n", passes, written);
    text_stop(t, core);
}

/* the loader's helpers (loader/text.h): the block's place cleared whether or not it went in, only where it fits; the
 * status line fits its room in the status file */
static void text_loader_tests(void)
{
    static uint8_t spare[0x1000];
    memset(spare, 0xaa, sizeof spare);
    EXPECT(ng_text_clear(getpid(), (uint64_t)(uintptr_t)spare, 0x1000, self_wr) == 0);
    int left = 0, other = 0;
    for (size_t i = 0; i < sizeof spare; i++) {
        const int in = i >= NG_TEXT_OFFSET && i < NG_TEXT_OFFSET + sizeof(struct ng_text);
        left += in && spare[i];
        other += !in && spare[i] != 0xaa;
    }
    EXPECT(left == 0 && other == 0);
    memset(spare, 0xaa, sizeof spare);
    EXPECT(!ng_text_fits(NG_TEXT_OFFSET + sizeof(struct ng_text) - 1) && ng_text_fits(0x1000));
    ng_text_clear(getpid(), (uint64_t)(uintptr_t)spare, NG_TEXT_OFFSET + sizeof(struct ng_text) - 1, self_wr);
    EXPECT(spare[NG_TEXT_OFFSET] == 0xaa); /* no room in the profile: not touched */
    /* the status lines' longest: every counter at 10 digits, each reason the intro can end by, each way it was up */
    struct ng_text most;
    memset(&most, 0xff, sizeof most);
    most.magic = NG_TEXT_MAGIC;
    char line[1024];
    int longest = 0, cut = 0;
    for (uint32_t e = 0; e <= NG_INTRO_END_COUNT; e++)
        for (uint32_t way = 0; way < 3; way++) {
            most.intro_end = e;
            most.intro_shown_ms = way ? ~0u : 0, most.intro_black_ms = way == 2 ? ~0u : 0;
            const int n = ng_text_status(line, sizeof line, &most);
            longest = n > longest ? n : longest;
            cut += n <= 0 || (e == NG_INTRO_NOT_YET) != (strstr(line, "text_intro=not over yet, lit 65535 of 1000 (first look "
                                                                       "65534 of 1000); NG could "
                                                                       "draw before frame generation (the core went in early)\n") != NULL);
            cut += e != NG_INTRO_NOT_YET && !way && !strstr(line, ", never shown, lit ");
            cut += e != NG_INTRO_NOT_YET && way == 2 && !strstr(line, ", shown 4294967295 ms, black until 4294967295 ms after ");
        }
    most.magic = 0;
    const int none = ng_text_status(line, sizeof line, &most);
    EXPECT(longest == 507 && longest < NG_TEXT_STATUS_MAX && cut == 0 && none > 0 && none < NG_TEXT_STATUS_MAX);
    if (fails)
        printf("  status lines: longest %d (room %d) cut %d\n", longest, NG_TEXT_STATUS_MAX, cut);
}

/* Unlocked (mode 3): the game's frames with the counter on them. A finished text pass leaves the GPU marked busy while
 * NG holds flip rate 0, so the stop goes through the core and the game gets its own rate back */
static void text_unlocked_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 1, 0);
    t->s->cfg.mode = t->s->run_mode = 3;
    int drawn = 0, busy = 0;
    for (int i = 0; i < 600; i++) {
        text_n = 0;
        const uint32_t index = r.frame & 1u;
        scene_step(&r, 1, 0, 1.0f, -1);
        if (i >= 400) {
            drawn += text_n == 1 && flip_n == 1 && text_into[0] == text_l.game_buffer[index];
            busy += t->s->gpu_busy == 1;
        }
    }
    EXPECT(t->s->copy == NG_COPY_PAUSED && flip_rate == 0 && drawn == 200 && busy == 200 && t->s->extra_flips == 0);
    if (fails)
        printf("  unlocked text: copy %u rate %d drawn %d busy %d\n", t->s->copy, flip_rate, drawn, busy);
    /* the counter off: the last pass ends, no next one; NG's flip rate 0 still keeps the GPU marked busy */
    t->s->cfg.fps_counter = 0, t->s->cfg.intro = 0;
    int quiet = 0;
    for (int i = 0; i < 60; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        quiet += i >= 30 && text_n == 0 && t->s->gpu_busy == 1;
    }
    EXPECT(quiet == 30 && flip_rate == 0);
    t->s->rate_restore = 1; /* the game's own rate as on the console at 60 Hz (the stand-in measures 0) */
    text_stop(t, core);
    EXPECT(flip_rate == 1);
}

/* The core went in early for the logo (loader/main.c, struct ng_shared fg_hold 1): the probe and the tests, then the
 * logo on the game's own flips over its black screen, with no flip rate, no added frame, no banner, and the upscaler's
 * hook not in yet. When the loader lets frame generation come (fg_hold 0, the hook in): the measure, then the stage,
 * and the logo stays up through both. 10-bit frames while held: no logo (their depth is decided only on the stage) */
static void text_held_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    r.apply->magic = 0;
    t->s->fg_hold = 1;
    text_in_inputs = 0;
    /* the controller's blob is not in yet (it comes with the release, after the core's Anti-Lag started) */
    struct ng_pad *pad = (struct ng_pad *)((uint8_t *)t->s + NG_PAD_OFFSET);
    memset(pad, 0, sizeof *pad);
    /* held for longer than the logo's time limit without the upscaler's hook (the black screen with ps5debug's wait):
     * while held the logo keeps the limit of a hooked game, so it stays up. The core's milliseconds, as core/text.c
     * counts them */
    const uint64_t per_ms = t->s->tsc_hz / 1000;
    uint64_t show_from = 0;
    uint32_t held_ms = 0;
    int held = 0, bad = 0, shown = 0;
    for (int i = 0; i < 100000 && (i < 600 || held_ms < TI_INTRO_BLIND_MS + 2000u); i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        if (t->s->copy != NG_COPY_HELD)
            continue;
        held++;
        bad += text_n > 1 || (text_n && text_into[0] != text_l.game_buffer[(r.frame - 1) & 1]);
        shown += tx->intro == TI_INTRO_SHOW && text_n == 1;
        if (!show_from && tx->intro == TI_INTRO_SHOW)
            show_from = rdtsc_now();
        held_ms = show_from ? (uint32_t)((rdtsc_now() - show_from) / per_ms) : 0;
    }
    EXPECT(held > 250 && bad == 0 && shown > 250 && rate_calls == 0 && t->s->show_flips == 0 && t->s->mix_frames == 0 &&
           t->s->warp_frames == 0);
    EXPECT(tx->intro == TI_INTRO_SHOW && tx->intro_end != NG_INTRO_BLIND && held_ms >= TI_INTRO_BLIND_MS + 2000u);
    EXPECT(tx->intro == TI_INTRO_SHOW && tx->banner == 0 && tx->intro_early == 1 && t->s->probe_pass == 100);
    EXPECT(pad->fn_before == 0);
    if (fails)
        printf("  held: frames %d bad %d shown %d rate calls %d show flips %u intro %u end %u for %u ms banner %u early %u\n",
               held, bad, shown, rate_calls, t->s->show_flips, tx->intro, tx->intro_end, held_ms, tx->banner,
               tx->intro_early);
    /* the loader's waits are over: the upscaler's hook and the controller's blob in (its block as loader/inject.c
     * writes it: no function yet), frame generation comes; the logo does not go away meanwhile, and the core gives the
     * controller's blob Anti-Lag's function within a few flips */
    r.apply->magic = NG_APPLY_MAGIC;
    pad->magic = NG_PAD_MAGIC;
    t->s->fg_hold = 0;
    int measured = 0, gaps = 0, showing = 0, pad_flips = -1;
    for (int i = 0; i < 300; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        measured += t->s->copy == NG_COPY_MEASURE;
        gaps += tx->intro == TI_INTRO_SHOW && !text_n;
        showing += t->s->copy == NG_COPY_SHOWING;
        if (pad_flips < 0 && pad->fn_before)
            pad_flips = i + 1;
    }
    EXPECT(measured > 30 && gaps == 0 && showing > 150 && tx->intro == TI_INTRO_SHOW && rate_calls > 0 &&
           t->s->show_flips > 100 && text_in_inputs == 0);
    EXPECT(pad_flips > 0 && pad_flips <= 30 && pad->fn_before != 0);
    if (fails)
        printf("  released: Anti-Lag's function given after %d flips\n", pad_flips);
    char line[NG_TEXT_STATUS_MAX];
    ng_text_status(line, sizeof line, tx);
    if (fails)
        printf("  released: measured %d gaps %d showing %d intro %u rate calls %d show flips %u text read %d\n", measured,
               gaps, showing, tx->intro, rate_calls, t->s->show_flips, text_in_inputs);
    /* the world: the logo fades as without the hold */
    const double t0 = text_now();
    while (text_now() - t0 < 20.0 && tx->intro != TI_INTRO_DONE)
        scene_step(&r, 1, 0, 1.0f, -1);
    ng_text_status(line, sizeof line, tx);
    EXPECT(tx->intro_end == NG_INTRO_WORLD && strstr(line, "; NG could draw before frame generation (the core went in early)\n"));
    if (fails)
        printf("  %s", line);
    text_stop(t, core);
    /* the stub took the core's function out of the controller's blob at the stop, and it is not given again */
    EXPECT(pad->fn_before == 0);
    for (int i = 0; i < 10; i++)
        frame(t, core);
    EXPECT(pad->fn_before == 0);
    memset(pad, 0, sizeof *pad);

    /* held and stopped (the loader's stop file while it waits): the stub takes the core out from the hold */
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    t->s->fg_hold = 1;
    for (int i = 0; i < 1000 && t->s->copy != NG_COPY_HELD; i++)
        scene_step(&r, 0, 0, 0, -1);
    for (int i = 0; i < 30; i++)
        scene_step(&r, 0, 0, 0, -1);
    EXPECT(t->s->copy == NG_COPY_HELD);
    text_stop(t, core);

    /* 10-bit frames (hdr 0: found by itself) while held: no text pass, the intro ends saying why */
    text_launch(0x8100000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    t->s->fg_hold = 1;
    const int sdr0 = text_passes, hdr0 = text_hdr_passes;
    for (int i = 0; i < 1000 && t->s->copy != NG_COPY_HELD; i++)
        scene_step(&r, 0, 0, 0, -1);
    for (int i = 0; i < 100; i++)
        scene_step(&r, 0, 0, 0, -1);
    ng_text_status(line, sizeof line, tx);
    EXPECT(t->s->copy == NG_COPY_HELD && text_passes == sdr0 && text_hdr_passes == hdr0 && tx->intro == TI_INTRO_DONE &&
           tx->intro_end == NG_INTRO_DEPTH && tx->intro_early == 0);
    EXPECT(strstr(line, "\ntext_intro=ended by the game's 10-bit frames, whose depth NG decides only once frame generation "
                        "runs, never shown, lit 0 of 1000\n") != NULL);
    if (fails)
        printf("  held 10-bit: copy %u passes %d / %d intro %u end %u\n  %s", t->s->copy, text_passes - sdr0,
               text_hdr_passes - hdr0, tx->intro, tx->intro_end, line);
    text_stop(t, core);
}

/* the mark in place of the game's VI (pause_mark): with nothing else to show, a pass into every frame shown, each
 * right after its probes' run into the same frame and counts; drawn only in the frames whose probes found the VI (the
 * stand-in game shows its VI from a point on), counted in mark_frames; with the mark alone the game's frame is not
 * copied first, so the generators may read the pass's frame; paused, the game's frames alone; pause_mark 0: no pass */
static void text_mark_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    t->s->cfg.intro = 0, t->s->cfg.pause_mark = 1;
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(t->s->warp_frames >= 8);
    /* the mark alone: the release flavour's logo and version banner (intro is the constant 1 there) over first */
    const double t0 = text_now();
    while (text_now() - t0 < 20.0 && (tx->intro != TI_INTRO_DONE || tx->banner))
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(tx->intro == TI_INTRO_DONE && tx->banner == 0);
    text_probe_runs = text_probe_order_bad = text_mark_frames_drawn = 0, text_in_inputs = 0;
    int ok = 0;
    for (int i = 0; i < 40; i++)
        ok += text_step(&r, 1, 0, 1.0f, EXP_WARP, 1);
    EXPECT(ok == 40 && text_probe_runs == 80 && text_probe_order_bad == 0 && text_mark_frames_drawn == 0 && tx->mark_frames == 0);
    EXPECT(text_grid && text_grid[224] && !text_grid[221] && !text_grid[3] && !text_grid_has("R "));
    EXPECT(text_in_inputs > 0); /* no copy for the mark alone: the generators read the game's frame as the pass left it */
    if (fails)
        printf("  mark, no VI: ok %d probes %d order %d drawn %d frames %u\n", ok, text_probe_runs, text_probe_order_bad,
               text_mark_frames_drawn, tx->mark_frames);
    text_game_vi = 1;
    ok = 0;
    for (int i = 0; i < 40; i++)
        ok += text_step(&r, 1, 0, 1.0f, EXP_WARP, 1);
    EXPECT(ok == 40 && text_probe_runs == 160 && text_probe_order_bad == 0 && text_mark_frames_drawn == 80);
    EXPECT(tx->mark_frames >= 36 && tx->mark_frames <= 40); /* read back when the ring place comes round */
    if (fails)
        printf("  mark, VI: ok %d probes %d drawn %d frames %u\n", ok, text_probe_runs, text_mark_frames_drawn, tx->mark_frames);
    /* paused: into the game's frames alone, the probes first */
    t->s->cfg.enabled = 0;
    for (int i = 0; i < 40 && t->s->copy != NG_COPY_PAUSED; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    int paused_ok = 0;
    const int runs0 = text_probe_runs;
    for (int i = 0; i < 20; i++) {
        text_n = 0;
        const uint32_t index = r.frame & 1u;
        scene_step(&r, 1, 0, 1.0f, -1);
        paused_ok += text_n == 1 && flip_n == 1 && text_into[0] == text_l.game_buffer[index];
    }
    EXPECT(t->s->copy == NG_COPY_PAUSED && paused_ok == 20 && text_probe_runs - runs0 == 20 && text_probe_order_bad == 0);
    /* off: the last passes end, no next one */
    t->s->cfg.pause_mark = 0;
    int quiet = 0;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        quiet += i >= 10 && text_n == 0;
    }
    EXPECT(quiet == 20);
    if (fails)
        printf("  mark paused: ok %d runs %d quiet %d\n", paused_ok, text_probe_runs - runs0, quiet);
    text_stop(t, core);
}

/* the sunset look (intro_style 1): over the black screen the picture in place of the outline, laid out unseen first
 * and measured as the outline is, faded out when the world runs; the 8-bit pass's picture binding right in every pass.
 * 10-bit frames: the outline (the picture is drawn by the 8-bit pass only) */
static void text_sunset_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    t->s->cfg.intro_style = 1;
    text_in_inputs = 0;
    const int ten0 = text_hdr_passes;
    int intro_frames = 0, bad = 0, looked = 0;
    for (int i = 0; i < 800; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        if (t->s->copy == NG_COPY_SHOWING && text_n) {
            intro_frames++;
            looked += tx->intro == TI_INTRO_LOOK;
            bad += text_n != 2 || !text_grid || !text_grid[243] || text_grid[221] || (tx->intro != TI_INTRO_SHOW && tx->intro != TI_INTRO_LOOK);
        }
    }
    EXPECT(bad == 0 && intro_frames > 300 && tx->intro == TI_INTRO_SHOW && looked >= 4 && looked < 20);
    EXPECT(text_picture_frames > 300 && text_picture_bad == 0 && tx->intro_lit == 0 && text_hdr_passes == ten0);
    /* the box in the grid the GPU read: 1128 x 360 layout texels in the middle of the 1080p frame's 3840 x 2160 */
    EXPECT(text_grid && text_grid[242] == (1356u | 900u << 16) && text_grid[243] == (2484u | 1260u << 16) &&
           text_grid[0] == (678u | 450u << 16) && text_grid[1] == (564u | 180u << 16));
    if (fails)
        printf("  sunset: frames %d looked %d bad %d picture frames %d bad %d state %u\n", intro_frames, looked, bad,
               text_picture_frames, text_picture_bad, tx->intro);
    /* the world: it fades as the outline does, then nothing */
    const double t0 = text_now();
    int fading = 0;
    while (text_now() - t0 < 20.0 && (tx->intro != TI_INTRO_DONE || tx->banner)) {
        scene_step(&r, 1, 0, 1.0f, -1);
        fading += tx->intro == TI_INTRO_FADE;
    }
    EXPECT(tx->intro == TI_INTRO_DONE && tx->intro_end == NG_INTRO_WORLD && fading > 0 && text_in_inputs == 0 &&
           text_picture_bad == 0);
    text_stop(t, core);

    /* 10-bit frames, forced: the outline, in the 10-bit pass */
    text_launch(0x8100000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 1);
    tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    t->s->cfg.intro_style = 1;
    const int hdr0 = text_hdr_passes;
    int outline = 0, picture = 0;
    for (int i = 0; i < 800; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        outline += text_n && text_grid && text_grid[221] != 0;
        picture += text_n && text_grid && text_grid[243] != 0;
    }
    EXPECT(text_hdr_passes > hdr0 + 100 && outline > 100 && picture == 0 && text_picture_frames == 0 && text_picture_bad == 0);
    if (fails)
        printf("  sunset, 10-bit: passes %d outline %d picture %d intro %u\n", text_hdr_passes - hdr0, outline, picture, tx->intro);
    text_stop(t, core);
}

/* tester issue 8: the banner "THE OUTPUT IS NOT 120 HZ" (core/text.c reasons) follows the mode the start was made for
 * (struct ng_shared run_mode, from the loader), not the Frame Rates row now (cfg.mode). The screen said no to 120 Hz:
 * a start made for 40 to 120 shows it with the row set to 30 to 60 since; a start made for 30 to 60 never shows it with
 * the row set to 40 to 120 since */
static void text_no120_session(struct session *t, const char *stub, const char *core)
{
    for (int k = 0; k < 2; k++) {
        struct scene_run r;
        text_launch(0x8000000022000000ull);
        text_l.hz_want = 1, text_l.hz_asked = 2, text_l.hz_supported = 0, text_l.hz_rc = -1;
        text_start(t, stub, core, &r, 1, 1, 0);
        t->s->run_mode = k == 0 ? 1 : 0, t->s->cfg.mode = k == 0 ? 0 : 1;
        struct ng_text *tx = (struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
        int no120 = 0;
        const double t0 = text_now();
        while (text_now() - t0 < 20.0 && (tx->intro != TI_INTRO_DONE || (k == 0 ? !no120 : tx->banner != 0))) {
            scene_step(&r, 1, 0, 1.0f, -1);
            no120 += tx->banner == NG_BANNER_NO_120HZ;
        }
        EXPECT(t->s->copy == NG_COPY_SHOWING && tx->intro == TI_INTRO_DONE && (k == 0 ? no120 > 0 : no120 == 0 && tx->banner == 0));
        if (fails)
            printf("  no 120 Hz, start's mode %d row %d: banner frames %d intro %u banner %u copy %u after %.1f s\n",
                   t->s->run_mode, t->s->cfg.mode, no120, tx->intro, tx->banner, t->s->copy, text_now() - t0);
        text_stop(t, core);
    }
}

/* review: registered 10-bit over 8-bit frames (the Pro at 13.00, core/hdr.c), hdr 0. The text waits for the buffer
 * test's 8-bit answer and 20 frames of the stage; the frames core/hdr.c hdr_hold held count for those (text_held). The
 * hold lasts until three answers in a row said 8-bit (48 frames), and the text comes with the first frame after it */
static void text_wide_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8100000022000000ull);
    scene_fill = 0x40; /* top bytes below 0xc0 in words that are not zero: 8-bit to the buffer test */
    text_start(t, stub, core, &r, 1, 1, 0);
    int shown = 0, first = -1;
    for (int i = 0; i < 3000 && first < 0; i++) {
        const int showing = t->s->copy == NG_COPY_SHOWING, passes = text_passes;
        scene_step(&r, 1, 0, 1.0f, -1);
        shown += showing;
        if (showing && text_passes != passes)
            first = shown;
    }
    EXPECT(first >= 48 && first <= 50 && t->s->hdr_held >= 47 && t->s->hdr_held <= 49 && t->s->hdr_test == 0);
    if (fails)
        printf("  10-bit registered, 8-bit frames: the text from frame %d of the stage, held %u, test %u\n", first,
               t->s->hdr_held, t->s->hdr_test);
    scene_fill = -1;
    text_stop(t, core);
}

/* the settings card's bytes in the picture's place (core/textgrid.c tq_card, tq_picture): the code's head, and the
 * texels of the card's text that draw anything, in the title's part and the lines' */
static int text_card_placed(uint32_t side, uint32_t *title, uint32_t *lines)
{
    const uint32_t n = (side + 8u) * 4u;
    *title = *lines = 0;
    if (!text_pic || text_pic[0] != TEXT_PICTURE_MAGIC || text_pic[1] != (n | n << 16))
        return 0;
    const uint8_t *const b = (const uint8_t *)text_pic;
    for (uint32_t i = TEXT_CARD_AT; i < TEXT_CARD_LINES_AT; i++)
        *title += b[i] != 0;
    for (uint32_t i = TEXT_CARD_LINES_AT; i < TEXT_CARD_END; i++)
        *lines += b[i] != 0;
    return 1;
}

/* the card as pictures in the grid the pass read last: the code, the title's and the lines' parts, and no cells */
static int text_card_laid(void)
{
    return text_grid && text_grid[243] && text_grid[246] && text_grid[250] &&
           text_grid[247] == (TEXT_CARD_AT | (uint32_t)PAL_QR << 24) &&
           text_grid[251] == (TEXT_CARD_LINES_AT | (uint32_t)PAL_QR << 24) && !text_grid_has("192.168") &&
           !text_grid_has("KEY") && !text_grid_has("SETTINGS");
}

/* the settings card (web_qr): in the game's menus, never over the game. The loader tells the core whether the Settings
 * menu is open (struct ng_webqr menu, by the game's row pool): the card all the time it is open, world or not (the
 * owner's Pro: the game draws its world behind its Settings menu at times). Else the core takes a game that draws no
 * world (it stops calling its upscaler, core/scene.c) for a menu: the pause menu, the map, a loading screen. In the
 * world nothing is laid out and the block's count stands; TEXT_QR_IDLE frames without a call put the card up, as
 * pictures (the code, its text in a real typeface); the first frame of the world again takes it away. 10-bit frames:
 * the same card. web_qr stays as set (no end of its own): the card again in each menu. The counter
 * (fps_counter) is not drawn wherever the card may show, by the card's own decision (core/text.c in_menu), also with
 * web_qr 0 */
static void text_qr_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 0);
    struct ng_webqr *const q = (struct ng_webqr *)((uint8_t *)t->s + NG_WEBQR_OFFSET);
    memset(q, 0, sizeof *q);
    q->magic = NG_WEBQR_MAGIC, q->seq = 1, q->side = 21;
    snprintf(q->addr, sizeof q->addr, "192.168.1.100:8111");
    snprintf(q->code, sizeof q->code, "482913");
    for (uint32_t i = 0; i < NG_QR_BITS; i++)
        q->bits[i] = (uint8_t)(i * 37u + 11u); /* modules of no code: the core does not read them as one */
    t->s->cfg.intro = 0, t->s->cfg.web_qr = 1;
    /* a release build shows the start logo whatever intro says (core/text.c reads the constant 1): its end first, in
     * the world. The card waits for it (qr_step), so nothing of the card's comes meanwhile */
    const struct ng_text *const qtx = (const struct ng_text *)((uint8_t *)t->s + NG_TEXT_OFFSET);
    const double qt0 = text_now();
    while (text_now() - qt0 < 20.0 && (qtx->intro != TI_INTRO_DONE || qtx->banner))
        scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(qtx->intro == TI_INTRO_DONE && qtx->banner == 0 && q->frames == 0);
    int passes = 0;
    for (int i = 0; i < 300; i++) { /* the world: a call each frame */
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        passes += text_n;
    }
    /* the world with late frames: one without a call now and then, and TEXT_QR_IDLE - 1 in a row once */
    for (int i = 0; i < 200; i++) {
        text_n = 0;
        scene_step(&r, i % 7 != 3 && !(i >= 100 && i < 100 + (int)TEXT_QR_IDLE - 1), 0, 1.0f, -1);
        passes += text_n;
    }
    for (int i = 0; i < 10; i++) { /* the last frames of the world with a call: the menu below starts from none */
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        passes += text_n;
    }
    EXPECT(passes == 0 && q->frames == 0);
    if (fails)
        printf("  qr, the world: passes %d frames %u\n", passes, q->frames);
    /* the menu (not known to the loader): no call. The card at once, as pictures: the place was quiet long enough */
    int first = -1, card = 0, other = 0;
    for (int i = 0; i < 120; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        if (!text_n)
            continue;
        first = first < 0 ? i : first;
        const int has = text_card_laid();
        card += has, other += !has;
    }
    uint32_t title = 0, lines = 0;
    EXPECT(first == (int)TEXT_QR_IDLE - 1 && card == 120 - first && other == 0 && q->frames == (uint32_t)card);
    EXPECT(text_card_placed(21, &title, &lines) && title > 2000 && lines > 2000);
    if (fails)
        printf("  qr, the menu: first %d card %d other %d frames %u; texels: title %u lines %u\n", first, card, other,
               q->frames, title, lines);
    /* the world again: the first frame with a call has no card, nor any after it; the count stands */
    uint32_t laid = q->frames;
    passes = 0;
    for (int i = 0; i < 100; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        passes += text_n;
    }
    EXPECT(passes == 0 && q->frames == laid);
    /* the menu again: the card again, at once (its pictures are in their place) */
    int again = 0, carded = 0;
    for (int i = 0; i < 40; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        again += text_n != 0;
        carded += text_n && text_card_laid();
    }
    EXPECT(again == 40 - ((int)TEXT_QR_IDLE - 1) && carded == again && q->frames == laid + (uint32_t)again);
    if (fails)
        printf("  qr, again: frames %d with the card %d count %u\n", again, carded, q->frames);
    /* the loader finds the Settings menu open: the card on every frame, also while the game draws its world, while
     * the loader goes on looking (menu_beat moves) */
    q->menu = NG_WEBQR_MENU_OPEN;
    q->menu_beat++;
    laid = q->frames;
    int world = 0;
    for (int i = 0; i < 100; i++) {
        text_n = 0;
        if (i % 3 == 0)
            q->menu_beat++;
        scene_step(&r, 1, 0, 1.0f, -1);
        world += text_n && text_card_laid();
    }
    EXPECT(world == 100 && q->frames == laid + 100u);
    /* the loader stopped looking with the menu open (its beat stands for NG_WEBQR_BEAT_MS): the card goes in the world */
    usleep((NG_WEBQR_BEAT_MS + 300u) * 1000u);
    laid = q->frames;
    int stale = 0;
    for (int i = 0; i < 20; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        stale += text_n != 0;
    }
    EXPECT(stale == 0 && q->frames == laid);
    if (fails)
        printf("  qr, beat stopped: frames with passes %d\n", stale);
    q->menu_beat++; /* and it is back with the next beat */
    text_n = 0;
    scene_step(&r, 1, 0, 1.0f, -1);
    EXPECT(text_n && text_card_laid());
    laid = q->frames;
    /* the Settings menu closed: nothing in the world, at once; frames without a call (the pause menu, the map, a
     * loading screen) put it up again, as with the menu not known */
    q->menu = NG_WEBQR_MENU_CLOSED;
    passes = 0;
    int closed_cards = 0;
    for (int i = 0; i < 60; i++) {
        text_n = 0;
        scene_step(&r, i < 10, 0, i < 10 ? 1.0f : 0.0f, -1);
        if (i < 10)
            passes += text_n;
        else
            closed_cards += text_n && text_card_laid();
    }
    EXPECT(passes == 0 && closed_cards == 50 - ((int)TEXT_QR_IDLE - 1) && q->frames == laid + (uint32_t)closed_cards);
    if (fails)
        printf("  qr, the menu known: open in the world %d, closed: world passes %d, no world %d cards\n", world, passes,
               closed_cards);
    /* not known again: the core's own test, as before (the game drew no world in the last 50 frames: at once) */
    q->menu = NG_WEBQR_MENU_UNKNOWN;
    again = 0;
    for (int i = 0; i < 20; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        again += text_n && text_card_laid();
    }
    EXPECT(again == 20);
    for (int i = 0; i < 10; i++) /* the world: gone */
        scene_step(&r, 1, 0, 1.0f, -1);
    again = 0;
    for (int i = 0; i < 20; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        again += text_n && text_card_laid();
    }
    EXPECT(again == 20 - ((int)TEXT_QR_IDLE - 1));
    /* web_qr 0 there: gone at the next frame */
    laid = q->frames;
    t->s->cfg.web_qr = 0;
    passes = 0;
    for (int i = 0; i < 40; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        passes += text_n;
    }
    EXPECT(passes == 0 && q->frames == laid);
    if (fails)
        printf("  qr, after web_qr 0: passes %d count %u\n", passes, q->frames);
    /* the counter and the menus: hidden with the card while the loader finds the Settings menu open, world or not;
     * back in the world at the first frame the menu is closed; hidden with web_qr 0 too (a frame without a pass shows
     * none either) */
    t->s->cfg.fps_counter = 1, t->s->cfg.web_qr = 1;
    q->menu = NG_WEBQR_MENU_OPEN;
    q->menu_beat++;
    const uint32_t hides0 = qtx->menu_hides;
    int hidden = 0, shown = 0, hidden_off = 0;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        if (i % 3 == 0)
            q->menu_beat++;
        scene_step(&r, i % 2, 0, i % 2 ? 1.0f : 0.0f, -1);
        hidden += text_n && text_card_laid() && !text_grid_has("R ");
    }
    q->menu = NG_WEBQR_MENU_CLOSED;
    q->menu_beat++;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        shown += text_n && text_grid_has("R ") && !text_card_laid();
    }
    /* the Settings menu closed and no world (the pause menu, the map): the card and none of the counter from the
     * TEXT_QR_IDLE-th frame without a call; the world again: the counter at once, the card gone */
    int menu_hidden = 0, world_shown = 0;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        scene_step(&r, 0, 0, 0, -1);
        menu_hidden += text_n && text_card_laid() && !text_grid_has("R ");
    }
    for (int i = 0; i < 10; i++) {
        text_n = 0;
        scene_step(&r, 1, 0, 1.0f, -1);
        world_shown += text_n && text_grid_has("R ") && !text_card_laid();
    }
    t->s->cfg.web_qr = 0;
    q->menu = NG_WEBQR_MENU_OPEN;
    q->menu_beat++;
    for (int i = 0; i < 30; i++) {
        text_n = 0;
        if (i % 3 == 0)
            q->menu_beat++;
        scene_step(&r, 1, 0, 1.0f, -1);
        hidden_off += !text_n || !text_grid_has("R ");
    }
    EXPECT(hidden == 30 && shown == 30 && menu_hidden == 30 - ((int)TEXT_QR_IDLE - 1) && world_shown == 10 &&
           hidden_off == 30);
    if (fails)
        printf("  qr, the counter in the menus: hidden %d, shown when closed %d, hidden with no world %d, shown in the "
               "world again %d, hidden with web_qr 0 %d\n", hidden, shown, menu_hidden, world_shown, hidden_off);
    /* status.txt text= menu_hides: once for each of the three menus above. Then the world in bursts, a call of the
     * upscaler each 8 frames: the counter goes away at the TEXT_QR_IDLE-th frame without one and comes back with the
     * next call, so it blinks, and each blink is counted: the count proves or rules out that on the console */
    const uint32_t hides1 = qtx->menu_hides;
    q->menu = NG_WEBQR_MENU_CLOSED;
    for (int i = 0; i < 10; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    int blinks = 0, was_shown = 1;
    for (int i = 0; i < 48; i++) {
        text_n = 0;
        scene_step(&r, i % 8 == 7, 0, i % 8 == 7 ? 1.0f : 0.0f, -1);
        const int on = text_n && text_grid_has("R ");
        blinks += was_shown && !on, was_shown = on;
    }
    EXPECT(hides1 == hides0 + 3 && blinks == 6 && qtx->menu_hides == hides1 + 6);
    if (fails)
        printf("  qr, menu_hides: the menus %u, the world in bursts: blinks %d counted %u\n", hides1 - hides0, blinks,
               qtx->menu_hides - hides1);
    t->s->cfg.fps_counter = 0;
    text_stop(t, core);

    /* 10-bit frames: the card as in 8-bit ones, the code and its text as pictures (the owner, 2026-12-10: the QR code
     * showed in SDR only), drawn by the 10-bit pass; the first time after TEXT_QR_FRAMES frames without a picture (the
     * intro is off here, so its place was never quiet before) */
    text_launch(0x8100000022000000ull);
    text_start(t, stub, core, &r, 1, 0, 1);
    struct ng_webqr *const q10 = (struct ng_webqr *)((uint8_t *)t->s + NG_WEBQR_OFFSET); /* this start's block */
    memset(q10, 0, sizeof *q10);
    q10->magic = NG_WEBQR_MAGIC, q10->seq = 1, q10->side = 21, q10->menu = NG_WEBQR_MENU_OPEN;
    snprintf(q10->addr, sizeof q10->addr, "192.168.1.100:8111");
    snprintf(q10->code, sizeof q10->code, "482913");
    t->s->cfg.intro = 0, t->s->cfg.web_qr = 1;
    const int hdr0 = text_hdr_passes;
    int text_card = 0, pictures = 0;
    for (int i = 0; i < 3000 && t->s->copy != NG_COPY_SHOWING; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    for (int i = 0; i < 100; i++) {
        text_n = 0;
        q10->menu_beat++;
        scene_step(&r, 1, 0, 1.0f, -1);
        text_card += text_n && text_grid_has("SETTINGS ON YOUR PHONE");
        pictures += text_n && text_card_laid();
    }
    uint32_t title10 = 0, lines10 = 0;
    const int placed10 = text_card_placed(21, &title10, &lines10);
    EXPECT(t->s->hdr_on == 1 && text_hdr_passes > hdr0 + 50 && text_card == 0 && pictures >= 60 && placed10 &&
           title10 > 2000 && lines10 > 2000 && text_picture_bad == 0);
    if (fails)
        printf("  qr, 10-bit: on %u passes %d text card %d pictures %d placed %d title %u lines %u bad %d\n", t->s->hdr_on,
               text_hdr_passes - hdr0, text_card, pictures, placed10, title10, lines10, text_picture_bad);
    text_stop(t, core);
}

/* one flip of a window without a copy of the older frame: no generator and no mix ran, each of NG's buffers flipped
 * holds the game's newer frame as it is (its byte), the text went into each frame flipped once, and nothing read a
 * frame with the text */
static int text_as_is_step(struct scene_run *r)
{
    const uint32_t as_is0 = r->t->s->text_as_is, mixes0 = r->t->s->mix_frames, value = scene_value(r->frame);
    const int warps0 = warps + warps_hdr, blends0 = blends + blends_hdr, in0 = text_in_inputs;
    int ok = text_step(r, 1, 0, 1.0f, -1, 1) && flip_n == (int)r->added + 1 && resolve_n == 0 && warps + warps_hdr == warps0 &&
             blends + blends_hdr == blends0 && r->t->s->mix_frames == mixes0 && r->t->s->text_as_is == as_is0 + 1 &&
             text_in_inputs == in0;
    for (int j = 0; j < flip_n - 1 && ok; j++)
        ok = *(const uint8_t *)(uintptr_t)text_l.block_at[ng_launch_shown((uint32_t)flip_log[j] - text_l.first_index)] == value;
    return ok;
}

/* the game flips the same buffer twice in a row (release builds too): the frame before has NG's text, and its copy in
 * block 2 was of the other buffer. The added frames of that flip are the game's newer frame as it is; the next flip
 * reads the copy again. With one added frame and with two, and with 10-bit frames (ten: the copy is of the bytes as
 * they are, and neither the 10-bit resolve nor the 10-bit mix runs) */
static void text_twice_session(struct session *t, const char *stub, const char *core, uint32_t added, int32_t ten)
{
    struct scene_run r;
    text_launch(ten ? 0x8100000022000000ull : 0x8000000022000000ull);
    text_start(t, stub, core, &r, added, 3, ten);
    for (int i = 0; i < 3000 && (t->s->warp_frames < 8 || t->s->hdr_on != (uint32_t)ten); i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    text_in_inputs = 0, text_as_is_ok = 1;
    int ok = 0;
    for (int i = 0; i < 10; i++) /* the stand-in's warp check knows the 8-bit resolve only */
        ok += text_step(&r, 1, 0, 1.0f, ten ? -1 : EXP_WARP, 1);
    const uint32_t as_is0 = t->s->text_as_is;
    r.frame++; /* the buffer of the flip before, drawn anew */
    const int twice = text_as_is_step(&r);
    const uint32_t warps0 = t->s->warp_frames + t->s->real_frames;
    for (int i = 0; i < 10; i++)
        ok += text_step(&r, 1, 0, 1.0f, -1, 1);
    EXPECT(ok == 20 && twice && t->s->text_as_is == as_is0 + 1 && t->s->warp_frames + t->s->real_frames >= warps0 + 10 &&
           text_in_inputs == 0 && t->s->text_carried == 0 && t->s->hdr_on == (uint32_t)ten);
    if (fails)
        printf("  twice (added %u, 10-bit %d): ok %d as is %d (%u) text read %d carried %u\n", added, ten, ok, twice,
               t->s->text_as_is - as_is0, text_in_inputs, t->s->text_carried);
    text_stop(t, core);
}

/* debug flavour: the capture (core/capture.c) holds block 2 from its frame until the loader writes capture_read, at most
 * CAPTURE_KEEP flips. Meanwhile the text layer copies nothing into block 2 (the stand-in's marks for the picture stay)
 * and the added frames are the game's newer frame as it is; once the picture is read, the copy and the generators are
 * back after one more such flip (its older frame got the text without a copy). The text is in each frame shown once */
static void text_capture_session(struct session *t, const char *stub, const char *core)
{
    struct scene_run r;
    text_launch(0x8000000022000000ull);
    text_start(t, stub, core, &r, 1, 3, 0);
    for (int i = 0; i < 3000 && t->s->warp_frames < 8; i++)
        scene_step(&r, 1, 0, 1.0f, -1);
    text_in_inputs = 0, text_as_is_ok = 1, text_views = 0;
    const uint32_t as_is0 = t->s->text_as_is;
    t->s->capture_req = t->s->capture_done + 1;
    int steps = 0, as_is = 0, kept = 0;
    for (; steps < 10 && t->s->capture_done != t->s->capture_req; steps++)
        as_is += text_as_is_step(&r);
    for (int i = 0; i < 20; i++) { /* the loader has not read the picture yet */
        as_is += text_as_is_step(&r);
        kept += text_seen(text_l.block_at[2]);
    }
    t->s->capture_read = t->s->capture_req;
    as_is += text_as_is_step(&r); /* the frame before still has its text without a copy */
    int ok = 0;
    for (int i = 0; i < 10; i++)
        ok += text_step(&r, 1, 0, 1.0f, -1, 1) && resolve_n == 1;
    EXPECT(text_views == 1 && t->s->capture_done == t->s->capture_req && t->s->capture_at == text_l.block_at[2] && steps <= 3);
    EXPECT(as_is == steps + 21 && t->s->text_as_is == as_is0 + (uint32_t)as_is && kept == 20 && ok == 10 &&
           text_in_inputs == 0 && t->s->text_carried == 0);
    if (fails)
        printf("  capture: views %d steps %d as is %d (%u) kept %d after %d text read %d carried %u\n", text_views, steps,
               as_is, t->s->text_as_is - as_is0, kept, ok, text_in_inputs, t->s->text_carried);
    /* a loader that never answers: block 2 goes back CAPTURE_KEEP (600) flips after the picture is done */
    t->s->capture_req = t->s->capture_done + 1;
    int held = 0;
    for (int i = 0; i < 700 && held == i; i++) { /* the flips in a row whose added frames are the newer frame as it is */
        const uint32_t before = t->s->text_as_is;
        scene_step(&r, 1, 0, 1.0f, -1);
        held += t->s->text_as_is == before + 1;
    }
    EXPECT(held >= 600 && held <= 604 && text_views == 2 && text_in_inputs == 0 && t->s->text_carried == 0);
    if (fails)
        printf("  capture, never read: as is for %d flips\n", held);
    text_stop(t, core);
}

static void text_tests(struct session *t, const char *stub, const char *core)
{
    text_loader_tests();
    text_off_session(t, stub, core);
    text_unhooked_session(t, stub, core);
    text_unwritten_session(t, stub, core);
    text_intro_session(t, stub, core);
    text_picture_session(t, stub, core);
    text_stats_session(t, stub, core, 1);
    text_stats_session(t, stub, core, 2);
    text_refused_session(t, stub, core);
    text_hdr_session(t, stub, core);
    text_hdr_pause_session(t, stub, core);
    text_unlocked_session(t, stub, core);
    text_no120_session(t, stub, core);
    text_wide_session(t, stub, core);
    text_held_session(t, stub, core);
    text_mark_session(t, stub, core);
    text_twice_session(t, stub, core, 1, 0);
    text_twice_session(t, stub, core, 2, 0);
    text_twice_session(t, stub, core, 1, 1);
    if (debug_flavour)
        text_capture_session(t, stub, core);
    text_sunset_session(t, stub, core);
    text_qr_session(t, stub, core); /* last: the code takes the sunset picture's place */
    for (int i = 0; i < 8; i++)
        munmap(text_mem[i], text_l.block_bytes), text_mem[i] = 0;
}
