/* textinfo.c - what the text layer shows: the frame rates, the stats, the frame time graph, the banner, the intro.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The layout follows ps5-mvfg's stats overlay and banner (menu_draw.h md_render_stats, md_ft_graph, by Sword):
 *   top left   R n  G n  T n: frames of the game, added frames, shown frames per second (setting fps_counter 1),
 *              then the generator and the sizes, the frame time and NG's delay, CPU, GPU, fan, power (2), then a
 *              bar a frame of the game for the last 120 (3): cyan as usual, amber over 1.25 x, red over 1.75 x the
 *              usual one, lines a display frame apart, the longest and the spikes (over 1.5 x) below. Under the
 *              game's status bars (its health bar), clear of all of its HUD; text with its shadow, as his rows, on a
 *              dark box of the opacity counter_box sets (0: none, as his), the graph on his half-dark backing. None
 *              of it in the game's menus, where the settings card may show (text_view menu)
 *   top right  the banner: NG's version and frame rates at the start, or why something did not run, in plain words
 *   centre     the intro: NG's logo on the black that follows the game's loading screens at its start
 *   top left   on the game's pause menu: NG's mark FGNG in place of the game's VI, where the pass finds the VI
 * Nothing here knows the game: core/text.c hands everything in through struct text_view. No libc.
 */
#include "text.h"

#include "../common/ng_text.h"

#define RGBA(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)

/* a line built in place, at most 63 characters */
struct line {
    char s[64];
    uint32_t n;
};

static void l_start(struct line *l)
{
    l->n = 0, l->s[0] = 0;
}

static void l_add(struct line *l, const char *t)
{
    while (t && *t && l->n < sizeof l->s - 1)
        l->s[l->n++] = *t++;
    l->s[l->n] = 0;
}

static void l_num(struct line *l, int32_t v)
{
    if (v < 0) {
        l_add(l, "--");
        return;
    }
    char tmp[12];
    uint32_t k = 0, u = (uint32_t)v;
    do
        tmp[k++] = (char)('0' + u % 10), u /= 10;
    while (u && k < sizeof tmp);
    while (k && l->n < sizeof l->s - 1)
        l->s[l->n++] = tmp[--k];
    l->s[l->n] = 0;
}

/* hundredths of a ms as "33.3" */
static void l_ms(struct line *l, uint32_t v)
{
    v = (v + 5) / 10;
    l_num(l, (int32_t)(v / 10));
    char tail[3] = { '.', (char)('0' + v % 10), 0 };
    l_add(l, tail);
}

static uint32_t put_num(struct text_draft *d, uint32_t col, uint32_t row, int32_t v, const char *unit, uint32_t colour)
{
    struct line l;
    l_start(&l);
    l_num(&l, v);
    if (v >= 0)
        l_add(&l, unit);
    return tg_put(d, col, row, l.s, v < 0 ? PAL_LABEL : colour, 1);
}

static uint32_t level_colour(int32_t v, int32_t warm, int32_t hot)
{
    return v >= hot ? PAL_RED : v >= warm ? PAL_AMBER : PAL_VALUE;
}

/* the game's VI on its pause menu's front page, measured on a console capture (4K output, looked at as 1920 x 1080):
 * outline capitals of a 2.85 texel stroke in RGB 255 131 185 with a soft edge, sharp corners, 92.3 texels high from
 * y 45.7, the V's left corner at x 32.6 and the I from x 124.3 to 157.8, on a flat panel of RGB 24 24 36 that fills
 * the left 544 texels. Places here in hundredths of a texel of that 1920 x 1080 view; on screen they scale with the
 * output's height */
#define MARK_R 255u
#define MARK_G 131u
#define MARK_B 185u
/* NG's mark: its letters' left and top edges where the VI's are, as high, its G's middle over the I's middle
 * (tools/gen_font.py LOGO_G_MID); the field's box is the letters' box with TEXT_LOGO_PAD field texels around */
static const uint32_t mark_field[3] = { 2683, 3993, 34036 }; /* x0, y0, width (236 field texels of 1.4422) */
static const uint32_t mark_cover[4] = { 2900, 4200, 16200, 14200 }; /* the VI with 3 texels around it: x0 y0 x1 y1 */
/* the probes, each a texel of the frame before the pass drew: pink where the VI's stroke and NG's letters' stroke
 * lie on each other (the V's top over the F's top, the I's top and bottom over the G's), the panel's colour clear of
 * both (inside the I, between and inside the V's arms, around). So a frame with NG's mark in place of the VI, and an
 * added frame made from one of each, look the same to them as a frame with the VI: frames NG adds from the game's
 * frame with the mark still get it */
static const uint16_t mark_probes[TEXT_PROBES][3] = {
    { 4000, 4710, TEXT_PROBE_PINK }, { 5200, 4710, TEXT_PROBE_PINK }, { 14105, 4710, TEXT_PROBE_PINK },
    { 14105, 13650, TEXT_PROBE_PINK }, { 13700, 7800, TEXT_PROBE_COVER }, { 7650, 6200, TEXT_PROBE_COVER },
    { 6300, 7500, TEXT_PROBE_COVER }, { 9500, 6600, TEXT_PROBE_COVER }, { 1800, 9100, TEXT_PROBE_PANEL },
    { 9500, 3400, TEXT_PROBE_PANEL }, { 9500, 15000, TEXT_PROBE_PANEL }, { 10000, 12200, TEXT_PROBE_PANEL },
    { 4000, 12500, TEXT_PROBE_PANEL }, { 16500, 4200, TEXT_PROBE_PANEL },
};

static uint32_t fade(uint32_t rgba, uint32_t alpha)
{
    return (rgba & 0xffffffu) | ((rgba >> 24) * alpha + 127) / 255 << 24;
}

const char *ti_mode_text(uint32_t mode)
{
    return mode == 1 ? "40 TO 120 FPS" : mode == 2 ? "60 TO 120 FPS" : mode == 3 ? "UNLOCKED" : "30 TO 60 FPS";
}

const char *ti_banner_text(uint32_t banner)
{
    switch (banner) {
    case NG_BANNER_FSR3_MEMORY: return "FSR3 GOT TOO LITTLE MEMORY: MOTION IS USED";
    case NG_BANNER_FSR3_4K: return "FSR3 NEEDS A 4K OUTPUT: MOTION IS USED";
    case NG_BANNER_FSR3_UNUSABLE: return "FSR3 CANNOT RUN HERE: MOTION IS USED";
    case NG_BANNER_HDR_PAUSED: return "THE GAME'S HDR CHANGED: FRAME GEN PAUSED";
    case NG_BANNER_NO_MOTION: return "THE GAME'S MOTION IS NOT REACHABLE: FRAMES ARE ONLY MIXED";
    case NG_BANNER_NO_120HZ: return "THE OUTPUT IS NOT 120 HZ: IT RUNS AS 30 TO 60 FPS";
    case NG_BANNER_REFUSED: return "THE SYSTEM TOOK NO ADDED FRAME: FRAME GEN STOPPED";
    case NG_BANNER_RATE: return "THE SYSTEM REFUSED THE FRAME RATE: FRAME GEN DID NOT START";
    default: return "";
    }
}

static const char *gen_name(uint32_t gen)
{
    return gen == TI_GEN_MOTION ? "MOTION" : gen == TI_GEN_FSR3 ? "FSR3" : gen == TI_GEN_MIX ? "MIX" : "OFF";
}

/* --- frame times --- */
void ti_time(struct ti_times *t, uint64_t ticks, uint64_t tsc_hz)
{
    if (t->last && tsc_hz && ticks > t->last) {
        uint64_t v = (ticks - t->last) * 100000u / tsc_hz;
        t->t[t->next] = (uint16_t)(v > 65535u ? 65535u : v);
        t->next = (t->next + 1) % TEXT_BARS;
        t->n += t->n < TEXT_BARS;
    }
    t->last = ticks;
}

uint32_t ti_time_at(const struct ti_times *t, uint32_t i)
{
    return t->t[(t->next + TEXT_BARS - t->n + i) % TEXT_BARS];
}

void ti_times_sum(const struct ti_times *t, struct ti_times_sum *out)
{
    enum { BINS = 201 }; /* 0.5 ms steps to 100 ms */
    uint16_t hist[BINS];
    for (uint32_t b = 0; b < BINS; b++)
        ((volatile uint16_t *)hist)[b] = 0;
    uint32_t max = 0, mode = 0;
    uint64_t mean = 0;
    for (uint32_t i = 0; i < t->n; i++) {
        const uint32_t v = ti_time_at(t, i), b = v / 50;
        hist[b < BINS - 1 ? b : BINS - 1]++;
        max = v > max ? v : max;
        if (i + 30 >= t->n)
            mean += v;
    }
    for (uint32_t b = 1; b < BINS - 1; b++)
        mode = hist[b] > hist[mode] ? b : mode;
    out->n = t->n;
    out->usual = t->n ? mode * 50 + 25 : 0;
    out->max = max;
    out->mean = t->n ? (uint32_t)(mean / (t->n < 30 ? t->n : 30)) : 0;
    out->spikes = 0;
    for (uint32_t i = 0; i < t->n; i++)
        out->spikes += ti_time_at(t, i) * 2 > out->usual * 3;
}

/* --- the parts of the picture --- */
static void palette(struct text_draft *d, const struct text_view *v)
{
    tg_palette(d, PAL_VALUE, RGBA(242, 244, 250, 255));
    tg_palette(d, PAL_LABEL, RGBA(176, 182, 204, 255));
    tg_palette(d, PAL_CYAN, RGBA(110, 220, 255, 255));
    tg_palette(d, PAL_AMBER, RGBA(255, 196, 96, 255));
    tg_palette(d, PAL_RED, RGBA(255, 92, 110, 255));
    tg_palette(d, PAL_PINK, RGBA(255, 120, 230, 255));
    tg_palette(d, PAL_GREEN, RGBA(120, 230, 160, 255));
    tg_palette(d, PAL_LINE, RGBA(255, 255, 255, 255));
    /* the logo and the mark: the pink of the game's VI (owner's decision 2026-12-09: the same mark in both places) */
    tg_palette(d, PAL_LOGO, fade(RGBA(MARK_R, MARK_G, MARK_B, 255), v->intro_alpha));
    tg_palette(d, PAL_MARK, RGBA(MARK_R, MARK_G, MARK_B, 255));
    tg_palette(d, PAL_QR, RGBA(255, 255, 255, 255));
    tg_palette(d, PAL_INTRO_WARN, fade(RGBA(255, 196, 96, 255), v->intro_alpha));
    tg_palette(d, PAL_BANNER_TITLE, fade(RGBA(255, 120, 230, 255), v->banner_alpha));
    tg_palette(d, PAL_BANNER_TEXT, fade(RGBA(176, 182, 204, 255), v->banner_alpha));
    tg_palette(d, PAL_BANNER_WARN, fade(RGBA(255, 196, 96, 255), v->banner_alpha));
}

static void graph(struct text_draft *d, const struct text_view *v, uint32_t col, uint32_t row)
{
    const uint32_t x0 = col * TEXT_CELL_W, y0 = row * TEXT_CELL_H + 4, x1 = x0 + TEXT_BARS * 4,
                   y1 = (row + 5) * TEXT_CELL_H - 4, h = y1 - y0;
    const uint32_t slot = v->slot > 200 && v->slot < 5000 ? v->slot : 1667; /* hundredths of a ms */
    const uint32_t lines[3] = { h / 4, h / 2, h * 3 / 4 }; /* the graph is 4 display frames tall */
    struct ti_times_sum s;
    ti_times_sum(v->times, &s);
    tg_graph(d, x0, y0, x1, y1, PAL_CYAN | PAL_AMBER << 4 | PAL_RED << 8 | PAL_LINE << 12, lines);
    for (uint32_t i = 0; i < s.n; i++) {
        const uint32_t t = ti_time_at(v->times, i);
        uint32_t bar = (uint32_t)((uint64_t)t * h / (4u * slot));
        bar = bar < 2 ? 2 : bar > h ? h : bar;
        tg_bar(d, bar, t * 4 > s.usual * 7 ? 2 : t * 4 > s.usual * 5 ? 1 : 0);
    }
    struct line l;
    uint32_t x = tg_put(d, col, row + 5, "MAX ", PAL_LABEL, 1);
    l_start(&l);
    if (s.n) {
        l_num(&l, (int32_t)((s.max + 50) / 100));
        l_add(&l, " MS");
    } else {
        l_add(&l, "--");
    }
    x = tg_put(d, x, row + 5, l.s, !s.n ? PAL_LABEL : s.max * 2 > s.usual * 3 ? PAL_RED : PAL_VALUE, 1);
    x = tg_put(d, x + 2, row + 5, "SPIKES ", PAL_LABEL, 1);
    put_num(d, x, row + 5, s.n ? (int32_t)s.spikes : -1, "", s.spikes ? PAL_RED : PAL_VALUE);
}

/* the game's status bars (its health bar) at the top left end at y 215 of a 3840 x 2160 picture: ps5-mvfg's BOX_BARS,
 * 60..540 x 45..215 (mvfg.comp; NG's shaders/common/ng_hud.glsl hud_box 1). The counter starts in the second row below
 * them, one row free between (the owner's call, 2026-12-10: a little lower than right under them); tests/host/text_test.c
 * checks it against every HUD box of the game NG knows, at 1080p, 1440p and 4K, and this value against hud_box's. With
 * a banner up at the top right (the first seconds of a start, a refusal) or the mark at the top left, the pass's one
 * rectangle reaches from them down to the counter's last row */
#define HUD_BARS_Y1 215u

/* top left, under the game's status bars: the rates (level 1), the stats (2), the graph (3) */
static void rates(struct text_draft *d, const struct text_view *v)
{
    const uint32_t shift = d->grid.head.shift;
    const uint32_t bars = (HUD_BARS_Y1 * d->layout_h + 2159u) / 2160u; /* their bottom in layout texels */
    const uint32_t col = ((64u << shift) + TEXT_CELL_W - 1) / TEXT_CELL_W, row = (bars + TEXT_CELL_H - 1) / TEXT_CELL_H + 1;
    uint32_t x = col;
    if (!v->running)
        x = tg_put(d, x, row, "FG OFF  ", PAL_AMBER, 1);
    x = tg_put(d, x, row, "R ", PAL_LABEL, 1);
    x = put_num(d, x, row, v->fps[0], "", PAL_VALUE);
    if (v->running) {
        x = tg_put(d, x + 2, row, "G ", PAL_LABEL, 1);
        x = put_num(d, x, row, v->fps[1], "", PAL_VALUE);
        x = tg_put(d, x + 2, row, "T ", PAL_LABEL, 1);
        put_num(d, x, row, v->fps[2], "", PAL_VALUE);
    }
    if (v->level >= 2) {
        const struct ng_stats *st = v->stats && v->stats->seq ? v->stats : 0;
        struct line l;
        /* MOTION  RENDER 2560X1440  BUFFER 3840X2160: the game's render size (the colour input of its upscaler) and
         * the size of the display buffers it draws its frames into, NG's frames' size (the console scales them to the
         * TV: 3840 x 2160 also at a 1440p video output) */
        uint32_t r = row + 1;
        x = tg_put(d, col, r, gen_name(v->gen), v->gen == TI_GEN_MIX || v->gen == TI_GEN_OFF ? PAL_AMBER : PAL_CYAN, 1);
        l_start(&l);
        if (v->render_w) {
            l_add(&l, "RENDER "), l_num(&l, (int32_t)v->render_w), l_add(&l, "X"), l_num(&l, (int32_t)v->render_h);
            l_add(&l, "  ");
        }
        l_add(&l, "BUFFER "), l_num(&l, (int32_t)v->shown_w), l_add(&l, "X"), l_num(&l, (int32_t)v->shown_h);
        if (v->hdr)
            l_add(&l, " HDR");
        tg_put(d, x + 2, r, l.s, PAL_VALUE, 1);
        /* FRAME 33.3 MS  LAG 50 MS */
        r++;
        struct ti_times_sum s;
        ti_times_sum(v->times, &s);
        x = tg_put(d, col, r, "FRAME ", PAL_LABEL, 1);
        l_start(&l);
        if (s.n)
            l_ms(&l, s.mean), l_add(&l, " MS");
        else
            l_add(&l, "--");
        x = tg_put(d, x, r, l.s, s.n ? PAL_VALUE : PAL_LABEL, 1);
        x = tg_put(d, x + 2, r, "LAG ", PAL_LABEL, 1);
        put_num(d, x, r, v->lag_ms, " MS", PAL_VALUE);
        /* CPU 63°C 41%   GPU 71°C 2230 MHZ   FAN 38%   POWER 212 W (the degree sign is the font's 0x7f) */
        const int32_t cpu_c = st ? st->cpu_c : -1, soc_c = st ? st->soc_c : -1, fan = st ? st->fan_pct : -1;
        const int32_t use = st ? st->cpu_pct : -1, mhz = st ? st->gpu_mhz : -1, watts = st ? st->power_w : -1;
        r++;
        tg_put(d, col, r, "CPU", PAL_LABEL, 1);
        put_num(d, col + 5, r, cpu_c, "\x7f" "C", level_colour(cpu_c, NG_STATS_TEMP_WARM, NG_STATS_TEMP_HOT));
        put_num(d, col + 11, r, use, "%", PAL_VALUE);
        r++;
        tg_put(d, col, r, "GPU", PAL_LABEL, 1);
        put_num(d, col + 5, r, soc_c, "\x7f" "C", level_colour(soc_c, NG_STATS_TEMP_WARM, NG_STATS_TEMP_HOT));
        put_num(d, col + 11, r, mhz, " MHZ", PAL_VALUE);
        r++;
        tg_put(d, col, r, "FAN", PAL_LABEL, 1);
        put_num(d, col + 5, r, fan, "%", level_colour(fan, NG_STATS_FAN_WARM, NG_STATS_FAN_HOT));
        tg_put(d, col + 11, r, "POWER ", PAL_LABEL, 1);
        put_num(d, col + 17, r, watts, " W", PAL_VALUE);
        if (v->level >= 3 && v->times)
            graph(d, v, col, r + 1);
    }
    /* the setting counter_box: a dark box behind the lines, of that opacity in percent (0: none). ti_compose lays the
     * counter out first, so the draft's box is the counter's alone: every line with its shadow, and the graph. 16
     * texels left and right of the cells, 8 above and 10 below, as before the counter moved under the status bars:
     * at 4K its top (248) stays a row's height under them (215) */
    if (v->counter_box) {
        const uint32_t back = fade(RGBA(10, 10, 20, 255), (v->counter_box * 255u + 50u) / 100u);
        tg_box(d, (int32_t)d->x0 - 16, (int32_t)d->y0 - 8, (int32_t)(d->x1 - TEXT_SHADOW) + 16,
               (int32_t)(d->y1 - TEXT_SHADOW) + 10, back, back, 14, 0, 0, 0);
    }
}

/* top right: two lines, right-aligned */
static void banner(struct text_draft *d, const struct text_view *v)
{
    struct line a, b;
    l_start(&a);
    l_add(&a, "PS5 FGNG ");
    l_add(&a, v->version);
    l_add(&a, " - ");
    l_add(&a, ti_mode_text(v->mode));
    l_start(&b);
    if (v->banner == NG_BANNER_START) {
        l_add(&b, "FRAME GEN ON: ");
        l_add(&b, gen_name(v->gen == TI_GEN_OFF ? TI_GEN_MIX : v->gen));
        if (v->hdr)
            l_add(&b, ", 10-BIT HDR");
    } else {
        l_add(&b, ti_banner_text(v->banner));
    }
    const uint32_t cols = d->layout_w / TEXT_CELL_W, row = ((64u << d->grid.head.shift) / TEXT_CELL_H);
    tg_put(d, cols - 3 - a.n, row, a.s, PAL_BANNER_TITLE, 1);
    tg_put(d, cols - 3 - b.n, row + 1, b.s, v->banner == NG_BANNER_START ? PAL_BANNER_TEXT : PAL_BANNER_WARN, 1);
}

/* the centre: the logo, NG's mark FGNG alone (owner's decisions 2026-12-09: the word alone, as the outline mark that
 * takes the VI's place on the pause menu; version, state and patches are in status.txt and in the FGNG tab), in place
 * of the game's black screen after its loading screens, about a third of the frame wide. The letters are the font file's field
 * (tools/gen_font.py), so the outline keeps sharp edges at this size; its stroke grows with the letters, as the VI's
 * would. A refusal still gets its line under it: the player must see that NG is not doing its job.
 * intro_style 1 (v->intro_style): the sunset picture in its place (tools/gen_sunset.py), as high as the outline's box
 * (its letters as high as the outline's letters) and as wide as its own shape makes it (1128 x 360 at 4K), on an even
 * layout texel so its texels lie on a 1080p frame's; the same fade (PAL_LOGO's alpha) */
static void intro(struct text_draft *d, const struct text_view *v)
{
    const uint32_t w = d->layout_w / 3 / TEXT_LOGO_W * TEXT_LOGO_W, h = w * TEXT_LOGO_H / TEXT_LOGO_W;
    const uint32_t x0 = (d->layout_w - w) / 2, y0 = (d->layout_h - h) / 2;
    if (v->intro_style) {
        const uint32_t pw = h * TEXT_PICTURE_W / TEXT_PICTURE_H, px = (d->layout_w - pw) / 2 & ~1u;
        tg_picture(d, px, y0, px + pw, y0 + h, PAL_LOGO);
    } else {
        tg_logo(d, x0, y0, x0 + w, y0 + h, PAL_LOGO);
    }
    if (!v->refusal)
        return;
    const char *t = ti_banner_text(v->refusal);
    const uint32_t n = tg_len(t), cols = d->layout_w / TEXT_CELL_W, col = (cols - n) / 2;
    const uint32_t row = (y0 + h) / TEXT_CELL_H + 1;
    tg_box(d, (int32_t)((col - 1) * TEXT_CELL_W), (int32_t)(row * TEXT_CELL_H) - 10, (int32_t)((col + n + 1) * TEXT_CELL_W),
           (int32_t)((row + 1) * TEXT_CELL_H) + 10, fade(RGBA(10, 10, 20, 150), v->intro_alpha),
           fade(RGBA(10, 10, 20, 110), v->intro_alpha), 14, 0, 0, 0);
    tg_put(d, col, row, t, PAL_INTRO_WARN, 1);
}

/* The settings card (the setting web_qr; core/text.c qr_step lays it out only in the game's menus, never over the game):
 * small, in the bottom right corner, above the game's button hints (the last 6 % of the frame) and below a row's
 * description in the FGNG tab (the right half's top, down to about 36 % for its longest texts). A dark rounded card
 * with no line around it (the owner's call, 2026-12-10): the title "Settings on your phone", the page's address as a QR
 * code, and under it the address itself (the console's IP and port) and the page's key, for a browser without a
 * camera. Laid out in the texels of a 4K frame (CARD_*) and scaled to the frame's height (card_px). v->qr 2: the title
 * and the two lines are pictures in a real typeface (core/textgrid.c tq_card), in NG's picture place with the code;
 * v->qr 1 (a card that could not be made; 10-bit frames show v->qr 2 too since 2026-12-10): the text card, the three
 * lines in the grid's capitals without the code */
enum {
    CARD_W = 464, CARD_H = 590,          /* the card */
    CARD_RIGHT = 140, CARD_FOOT = 240,   /* from the frame's right edge and its foot: as the earlier panel's corner */
    CARD_PAD = 24, CARD_TOP = 20, CARD_GAP = 12, CARD_RADIUS = 20,
    CARD_QR = 384,                       /* the code: 18 % of the frame's height */
    CARD_QR_AT = CARD_TOP + TEXT_CARD_TITLE_H + CARD_GAP,
    CARD_LINES_AT = CARD_QR_AT + CARD_QR + CARD_GAP
};
_Static_assert(CARD_PAD * 2 + TEXT_CARD_W == CARD_W && CARD_QR <= TEXT_CARD_W, "the card's parts fit its width");
_Static_assert(CARD_LINES_AT + TEXT_CARD_LINES_H < CARD_H, "the card's parts fit its height");
#define CARD_BACK0 RGBA(26, 26, 38, 232) /* the card, top to foot: near the game's pause panel (24, 24, 36) */
#define CARD_BACK1 RGBA(14, 14, 22, 232)

/* v texels of a 4K frame in this frame's layout texels: scaled by its height, and even, so that on a 1080p frame (two
 * layout texels a texel) each part starts and ends on a texel's edge */
static uint32_t card_px(const struct text_draft *d, uint32_t v)
{
    return (uint32_t)(((uint64_t)v * d->layout_h + 2160u) / 4320u) * 2u;
}

static void qr_card(struct text_draft *d)
{
    const uint32_t w = card_px(d, CARD_W), h = card_px(d, CARD_H), right = card_px(d, CARD_RIGHT), foot = card_px(d, CARD_FOOT);
    if (d->layout_w < w + right || d->layout_h < h + foot)
        return;
    const uint32_t x1 = (d->layout_w - right) & ~1u, y1 = (d->layout_h - foot) & ~1u, x0 = x1 - w, y0 = y1 - h;
    tg_box(d, (int32_t)x0, (int32_t)y0, (int32_t)x1, (int32_t)y1, CARD_BACK0, CARD_BACK1, card_px(d, CARD_RADIUS), 0, 0, 0);
    const uint32_t tx0 = x0 + card_px(d, CARD_PAD), tx1 = x0 + card_px(d, CARD_PAD + TEXT_CARD_W);
    tg_part(d, 0, tx0, y0 + card_px(d, CARD_TOP), tx1, y0 + card_px(d, CARD_TOP + TEXT_CARD_TITLE_H), TEXT_CARD_AT,
            TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    const uint32_t side = card_px(d, CARD_QR), qx = x0 + card_px(d, (CARD_W - CARD_QR) / 2), qy = y0 + card_px(d, CARD_QR_AT);
    tg_picture(d, qx, qy, qx + side, qy + side, PAL_QR);
    tg_part(d, 1, tx0, y0 + card_px(d, CARD_LINES_AT), tx1, y0 + card_px(d, CARD_LINES_AT + TEXT_CARD_LINES_H),
            TEXT_CARD_LINES_AT, TEXT_CARD_W, TEXT_CARD_LINES_H, PAL_QR);
}

static void qr_text_card(struct text_draft *d, const struct text_view *v)
{
    static const char title[] = "SETTINGS ON YOUR PHONE";
    const uint32_t cols = d->layout_w / TEXT_CELL_W, rows = d->layout_h / TEXT_CELL_H;
    struct line a, b;
    l_start(&a);
    l_add(&a, v->qr_addr && v->qr_addr[0] ? v->qr_addr : "?");
    l_start(&b);
    l_add(&b, v->qr_code && v->qr_code[0] ? v->qr_code : "?");
    /* the inner width in cells: the longest line; even, so the middle is a cell's edge */
    uint32_t wide = sizeof title - 1u;
    wide = a.n > wide ? a.n : wide;
    wide = (wide + 1u) & ~1u;
    const uint32_t margin = cols * 4u / 100u; /* from the right edge, as the game's hints */
    const uint32_t row1 = rows * 9u / 10u;    /* the card's last row ends here */
    if (cols < wide + 4u + margin || row1 < 5u)
        return;
    const uint32_t col1 = cols - margin, col0 = col1 - wide - 4u, row0 = row1 - 5u; /* a free row above and below */
    tg_box(d, (int32_t)(col0 * TEXT_CELL_W), (int32_t)(row0 * TEXT_CELL_H), (int32_t)(col1 * TEXT_CELL_W),
           (int32_t)(row1 * TEXT_CELL_H), CARD_BACK0, CARD_BACK1, 18, 0, 0, 0);
    const uint32_t mid = (col0 + col1) / 2u;
    tg_put(d, mid - (sizeof title - 1u) / 2u, row0 + 1u, title, PAL_VALUE, 0);
    tg_put(d, mid - a.n / 2u, row0 + 2u, a.s, PAL_VALUE, 0);
    const uint32_t x = tg_put(d, mid - (4u + b.n) / 2u, row0 + 3u, "KEY ", PAL_LABEL, 0);
    tg_put(d, x, row0 + 3u, b.s, PAL_VALUE, 0);
}

/* top left: the place of NG's mark over the game's VI. Only for a 16:9 frame up to 3840 wide (the PS5's outputs): the
 * VI's place on any other is not known */
void ti_mark(struct text_draft *d, uint32_t shown_w, uint32_t shown_h)
{
    if (!shown_h || shown_w * 9u != shown_h * 16u || shown_w > TEXT_COLS * TEXT_CELL_W)
        return;
    const uint32_t lh = d->layout_h, reach = shown_h >= 2000u ? 2u : 1u;
    uint32_t field[4], box[4], probe[TEXT_PROBES], cover = 0;
    field[0] = (mark_field[0] * lh + 54000u) / 108000u, field[1] = (mark_field[1] * lh + 54000u) / 108000u;
    const uint32_t fw = (mark_field[2] * lh + 54000u) / 108000u;
    field[2] = field[0] + fw, field[3] = field[1] + (fw * TEXT_LOGO_H + TEXT_LOGO_W / 2) / TEXT_LOGO_W;
    for (uint32_t i = 0; i < 4; i++) /* outward: the VI's soft edge stays inside */
        box[i] = (mark_cover[i] * lh + (i < 2 ? 0u : 107999u)) / 108000u;
    for (uint32_t i = 0; i < TEXT_PROBES; i++) {
        const uint32_t x = mark_probes[i][0] * shown_h / 108000u, y = mark_probes[i][1] * shown_h / 108000u;
        probe[i] = x | y << 13 | (uint32_t)mark_probes[i][2] << 26 | reach << 28;
        cover += mark_probes[i][2] == TEXT_PROBE_COVER;
    }
    tg_mark(d, box, field, PAL_MARK, probe, TEXT_PROBES, cover);
}

int ti_compose(struct text_draft *d, const struct text_view *v)
{
    tg_clear(d);
    palette(d, v);
    const int counter = v->level && !v->menu; /* none in the game's menus, where the card may show (owner, 2026-12-10) */
    if (counter)
        rates(d, v); /* first: its box (counter_box) is the draft's box after it */
    if (v->mark)
        ti_mark(d, v->shown_w, v->shown_h);
    const int others = counter || (v->banner && v->banner_alpha) || v->intro || v->qr;
    if (v->qr == 2 && !v->intro) /* the picture's place is the intro's while the intro is up */
        qr_card(d);
    else if (v->qr && !v->intro)
        qr_text_card(d, v);
    if (v->banner && v->banner_alpha)
        banner(d, v);
    if (v->intro)
        intro(d, v);
    if (d->grid.head.mark_z && !others) /* only the mark: the pass need not read the frame where the probes fail */
        d->grid.head.mark_pal |= TEXT_MARK_ALONE;
    return d->x1 != 0;
}

/* --- the intro's and the banner's clocks --- */
int ti_picture(uint32_t samples, uint32_t lit)
{
    return !samples ? -1 : (uint64_t)lit * 64u > samples; /* more than 1 in 64 not black: the game drew there */
}

int ti_seen(uint32_t black, uint32_t lit, uint32_t *samples, uint32_t *per_mille)
{
    *samples = black + lit;
    *per_mille = *samples ? (uint32_t)((uint64_t)lit * 1000u / *samples) : 0;
    return ti_picture(*samples, lit);
}

static uint32_t intro_end(struct ti_intro *s, uint32_t end)
{
    s->state = TI_INTRO_DONE, s->end = s->end ? s->end : end; /* switched off while fading: the reason it faded */
    return 0;
}

uint32_t ti_intro_step(struct ti_intro *s, uint32_t ms, int can_draw, uint32_t calls, uint64_t total, int on, int hooked,
                       int picture)
{
    if (calls) {
        s->miss = 0;
        if (!s->world_at)
            s->world_at = ms + 1; /* 0 = no run of the world */
    } else if (++s->miss >= 2) { /* one flip without a call may be timing (core/scene.c) */
        s->world_at = 0;
    }
    const int world = s->world_at && ms + 1 - s->world_at >= TI_WORLD_MS;
    if ((s->state == TI_INTRO_SHOW || s->state == TI_INTRO_FADE) && picture == 1 && !s->black_ms)
        s->black_ms = ms - s->t0 + 1; /* black while the logo was up: a picture there at the first look is no black */
    if (s->state != TI_INTRO_DONE && !on) {
        if (s->state == TI_INTRO_SHOW)
            s->shown_ms = ms - s->shown_at ? ms - s->shown_at : 1;
        return intro_end(s, NG_INTRO_OFF);
    }
    if (s->state == TI_INTRO_WAIT) {
        if (can_draw && (world || total >= TI_WORLD_CALLS))
            return intro_end(s, NG_INTRO_WORLD_FIRST); /* the world runs already: no intro */
        if (!can_draw)
            return 0;
        s->state = TI_INTRO_LOOK, s->t0 = ms;
        return 0;
    }
    if (s->state == TI_INTRO_LOOK) {
        /* laid out unseen: the measurements say when the game's loading screens give way to black */
        if (world)
            return intro_end(s, NG_INTRO_WORLD_FIRST);
        /* black counts only after the game's own picture (its loading screens): the black at its start, before any
         * picture, keeps it looking. After a picture black counts only TI_LIT_RUNS measurements in a row: a short dip
         * to black between two of the game's own pictures (splash cards) is not the black that follows them. Without
         * a picture yet, black_run counts every black measurement so far: only a picture sets it back to 0 */
        s->black_run = picture == 0 ? s->black_run + 1 : picture == 1 ? 0 : s->black_run;
        if (picture == 1)
            s->pictures++;
        if (!s->pictures && !s->black_run) /* nothing measured yet */
            return ms - s->t0 >= TI_LOOK_MS ? intro_end(s, NG_INTRO_UNMEASURED) : 0;
        if (!s->pictures) /* only black so far */
            return ms - s->t0 >= TI_LOOK_PICTURE_MS ? intro_end(s, NG_INTRO_BLACK_ONLY) : 0;
        if (s->black_run < TI_LIT_RUNS)
            return ms - s->t0 >= TI_LOOK_PICTURE_MS ? intro_end(s, NG_INTRO_PICTURE_FIRST) : 0;
        s->state = TI_INTRO_SHOW, s->shown_at = ms, s->lit_run = 0;
    }
    if (s->state == TI_INTRO_SHOW) {
        const uint32_t up = ms - s->shown_at;
        s->lit_run = picture == 1 ? s->lit_run + 1 : picture == 0 ? 0 : s->lit_run;
        const uint32_t end = world && up >= TI_INTRO_MIN_MS ? NG_INTRO_WORLD
                             : s->lit_run >= TI_LIT_RUNS && up >= TI_INTRO_MIN_MS ? NG_INTRO_PICTURE
                             : up >= (hooked ? TI_INTRO_MS : TI_INTRO_BLIND_MS) ? (hooked ? NG_INTRO_TIME : NG_INTRO_BLIND)
                                                                               : NG_INTRO_NOT_YET;
        const uint32_t a = up < TI_FADE_IN_MS ? up * 255 / TI_FADE_IN_MS : 255;
        if (end == NG_INTRO_NOT_YET)
            return a;
        s->state = TI_INTRO_FADE, s->fade_at = ms, s->from = a, s->end = end, s->shown_ms = up ? up : 1;
    }
    if (s->state == TI_INTRO_FADE) {
        const uint32_t gone = ms - s->fade_at;
        if (gone < TI_FADE_MS)
            return s->from - gone * s->from / TI_FADE_MS;
        s->state = TI_INTRO_DONE;
    }
    return 0;
}

void ti_intro_skip(struct ti_intro *s, uint32_t end)
{
    if (s->state == TI_INTRO_WAIT)
        intro_end(s, end);
}

static int ends_stage(uint32_t r) /* and the pause for HDR (core/hdr.c): frame gen is off until it ends */
{
    return r == NG_BANNER_REFUSED || r == NG_BANNER_RATE || r == NG_BANNER_HDR_PAUSED;
}

uint32_t ti_banner_step(struct ti_banner *b, uint32_t ms, uint32_t want, int intro, uint32_t *alpha)
{
    *alpha = 0;
    want &= ~b->done & ~1u;
    uint32_t urgent = 0; /* a stage that ended goes before everything else */
    for (uint32_t r = 1; r < NG_BANNER_COUNT; r++)
        urgent |= ends_stage(r) ? want & 1u << r : 0;
    if (b->now) {
        const uint32_t len = b->now == NG_BANNER_START ? TI_BANNER_MS : TI_REFUSAL_MS, t = ms - b->since;
        if (t < len && (ends_stage(b->now) || !urgent)) {
            *alpha = len - t < TI_BANNER_FADE_MS ? (len - t) * 255 / TI_BANNER_FADE_MS : 255;
            return b->now;
        }
        b->done |= 1u << b->now;
        want &= ~(1u << b->now), urgent &= ~(1u << b->now);
        b->now = 0;
    }
    uint32_t next = 0;
    for (uint32_t r = 1; r < NG_BANNER_COUNT && !next; r++)
        next = (urgent || !intro) && want >> r & 1 && (!urgent || ends_stage(r)) ? r : 0;
    if (!next)
        return 0;
    b->now = next, b->since = ms;
    *alpha = 255;
    return next;
}
