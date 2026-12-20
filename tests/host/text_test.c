/* text_test.c - the text layer's parts that need nothing of the game, on the PC: the grid and its upload choice
 * (core/textgrid.c), the lines of the rates and the stats, the graph, the banner's and the intro's clocks
 * (core/textinfo.c), the intro's sunset look: its place, and the picture (argv[1], tools/gen_sunset.py's) read as
 * shaders/text/text.comp reads it. The counter's place against the game's HUD boxes (shaders/common/ng_hud.glsl's, and
 * the minimap's and the compass's as shaders/post/sharpen.comp, argv[2], has them) at 1080p, 1440p and 4K, and
 * core/textinfo.c's (argv[3]) status bars' bottom against hud_box's. The settings card: its place, and its text made
 * from the glyph file (argv[4], tools/gen_card.py's).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../core/text.h"
#include "../../common/ng_text.h"

/* the game's HUD boxes as the resolve and the HUD check know them (plain integer logic, valid as C) */
typedef uint32_t uint;
#define float(x) ((float)(x))
#include "../../shaders/common/ng_hud.glsl"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

static struct text_draft d;

/* row r as text (cells with nothing are spaces, the end trimmed) */
static const char *row_text(uint32_t r)
{
    static char s[TEXT_COLS + 1];
    uint32_t n = 0;
    for (uint32_t c = 0; c < TEXT_COLS; c++) {
        const uint32_t code = d.grid.cells[r * TEXT_COLS + c] & 127u;
        s[n++] = code ? (char)code : ' ';
    }
    while (n && s[n - 1] == ' ')
        n--;
    s[n] = 0;
    return s;
}

/* the palette index of the first cell of `what` in row r, or -1 */
static int colour_of(uint32_t r, const char *what)
{
    const char *t = row_text(r), *at = strstr(t, what);
    return at ? (int)(d.grid.cells[r * TEXT_COLS + (uint32_t)(at - t)] >> 8 & 15u) : -1;
}

static int row_has(uint32_t r, const char *what)
{
    return strstr(row_text(r), what) != NULL;
}

static void grid_tests(void)
{
    EXPECT(tg_frame(&d, 3840, 2160) && d.grid.head.shift == 0 && d.layout_w == 3840 && d.layout_h == 2160);
    EXPECT(tg_frame(&d, 2560, 1440) && d.grid.head.shift == 0 && d.layout_w == 2560 && d.layout_h == 1440);
    EXPECT(tg_frame(&d, 1280, 720) == 0 && tg_frame(&d, 256, 8) == 0);
    EXPECT(tg_frame(&d, 1920, 1080) && d.grid.head.shift == 1 && d.layout_w == 3840 && d.layout_h == 2160);
    d.rows_lo = 0, d.rows_hi = TEXT_ROWS;
    tg_clear(&d);
    EXPECT(d.x1 == 0 && d.rows_lo == TEXT_ROWS && d.rows_hi == 0);
    /* a string: its cells, its rectangle with the shadow; lower case as capitals, unknown codes as '?' */
    EXPECT(tg_put(&d, 4, 2, "Ab\x01", 5, 1) == 7);
    EXPECT(d.grid.cells[2 * TEXT_COLS + 4] == ('A' | 0x80 | 5 << 8) && d.grid.cells[2 * TEXT_COLS + 5] == ('B' | 0x80 | 5 << 8) &&
           (d.grid.cells[2 * TEXT_COLS + 6] & 127) == '?');
    EXPECT(d.x0 == 80 && d.y0 == 64 && d.x1 == 140 + TEXT_SHADOW && d.y1 == 96 + TEXT_SHADOW && d.rows_lo == 2 && d.rows_hi == 3);
    /* a box grows it; one outside the frame is left out */
    tg_box(&d, 60, 50, 400, 200, 1, 2, 8, 0, 0, 0);
    tg_box(&d, 3800, 0, 3900, 10, 1, 2, 0, 0, 0, 0);
    EXPECT(d.grid.head.boxes == 1 && d.x0 == 60 && d.y0 == 50 && d.x1 == 400 && d.y1 == 200);
    /* half size: the dispatch covers the frame texels under it, rounded out */
    tg_finish(&d, 1920, 1080);
    EXPECT(d.grid.head.origin == (30u | 25u << 16) && d.grid.head.size == (170u | 75u << 16));
    tg_frame(&d, 3840, 2160);
    tg_finish(&d, 3840, 2160);
    EXPECT(d.grid.head.origin == (60u | 50u << 16) && d.grid.head.size == (340u | 150u << 16));
    /* the graph: its rectangle and bars */
    const uint32_t lines[3] = { 10, 20, 999 };
    tg_graph(&d, 100, 300, 580, 452, 0x1234, lines);
    for (uint32_t i = 0; i < TEXT_BARS + 5; i++)
        tg_bar(&d, i * 50, i % 3);
    EXPECT(d.grid.head.graph_n == TEXT_BARS && d.grid.head.graph_line[2] == 0 && d.grid.head.graph_pal == 0x1234);
    EXPECT(d.grid.head.bar[1] == (50 | 1 << 12) && d.grid.head.bar[119] == (0xfff | 2 << 12) && d.y1 == 452);
    /* clear: the rows written and the boxes, nothing else left */
    tg_clear(&d);
    int left = 0;
    for (uint32_t i = 0; i < TEXT_COLS * TEXT_ROWS; i++)
        left += d.grid.cells[i] != 0;
    EXPECT(left == 0 && d.grid.head.boxes == 0 && d.grid.head.graph_n == 0 && d.x1 == 0);

    /* the upload: the same draft keeps its grid; a new one goes to the other grid once no frame in flight reads it */
    struct text_up u;
    memset(&u, 0, sizeof u);
    int copy = 0;
    EXPECT(tg_pick(&u, 111, 0x100040, 0, &copy) == 1 && copy == 1);
    u.seq[1] = 1; /* frame 1 reads grid 1 */
    EXPECT(tg_pick(&u, 111, 0x100040, 0, &copy) == 1 && copy == 0);
    u.seq[1] = 2;
    EXPECT(tg_pick(&u, 222, 0x200080, 0, &copy) == 0 && copy == 1); /* grid 0 was never used: free */
    u.seq[0] = 3;
    EXPECT(tg_pick(&u, 333, 0x100030, 1, &copy) == 0 && copy == 0); /* grid 1 is read by frame 2, the GPU is at 1: grid 0 again */
    u.seq[0] = 4;
    EXPECT(tg_pick(&u, 333, 0x100030, 2, &copy) == 1 && copy == 1); /* frame 2 is done */
    u.seq[1] = 5;
    EXPECT(tg_pick(&u, 333, 0x100030, 2, &copy) == 1 && copy == 0);
    EXPECT(tg_pick(&u, 222, 0x200080, 0xffffffffu, &copy) == 1 && copy == 0); /* 4 is newer than 0xffffffff: still read */

    /* review: a frame dispatches over the size of the grid it reads. A draft that shrinks while the other grid is in
     * flight reads the old grid once more: its size, not the draft's (else its right edge is cut for a frame). Played
     * with a stand-in for the GPU's grids: what each holds, and the size the pass is dispatched over */
    struct text_head gpu_head[2];
    memset(&u, 0, sizeof u), memset(gpu_head, 0, sizeof gpu_head);
    const uint32_t sizes[6] = { 0x200140, 0x200130, 0x200140, 0x200120, 0x200120, 0x200110 };
    const uint32_t gpu_at[6] = { 0, 0, 1, 1, 3, 3 }; /* the end marker the GPU wrote last before each frame */
    int cut = 0, old_kept = 0;
    for (uint32_t f = 0; f < 6; f++) {
        const uint32_t grid = tg_pick(&u, 1000 + sizes[f], sizes[f], gpu_at[f], &copy);
        if (grid > 1) {
            cut++;
            continue;
        }
        if (copy)
            gpu_head[grid].size = sizes[f]; /* the draft goes into that grid */
        old_kept += !copy && u.sum[grid] != 1000 + sizes[f];
        cut += u.size[grid] != gpu_head[grid].size; /* the pass's size against the grid's own */
        u.seq[grid] = f + 1;
    }
    EXPECT(cut == 0 && old_kept >= 1);
    if (fails)
        printf("  grid sizes: cut %d old grid kept %d\n", cut, old_kept);
}

static struct ng_stats stats;
static struct ti_times times;

static void view_base(struct text_view *v)
{
    memset(v, 0, sizeof *v);
    v->level = 1;
    v->fps[0] = 30, v->fps[1] = 30, v->fps[2] = 60;
    v->gen = TI_GEN_MOTION;
    v->render_w = 2560, v->render_h = 1440, v->shown_w = 3840, v->shown_h = 2160;
    v->lag_ms = 33;
    v->stats = &stats;
    v->times = &times;
    v->slot = 1667;
    v->version = "1.0.0-beta1";
    v->running = 1;
}

static void compose_tests(void)
{
    struct text_view v;
    tg_frame(&d, 3840, 2160);
    /* nothing to show: nothing drawn */
    view_base(&v);
    v.level = 0;
    EXPECT(ti_compose(&d, &v) == 0 && d.x1 == 0);
    /* level 1: the rates at the top left, x 80, in the second row under the game's status bars (y 256 of 2160: they
     * end at 215, one row free between), with counter_box 0 no backing: one line of text and its shadow */
    view_base(&v);
    EXPECT(ti_compose(&d, &v) == 1);
    EXPECT(!strcmp(row_text(8), "    R 30  G 30  T 60") && colour_of(8, "R") == PAL_LABEL && colour_of(8, "30") == PAL_VALUE);
    EXPECT(d.grid.head.boxes == 0 && d.rows_lo == 8 && d.rows_hi == 9 && !row_has(9, "MOTION"));
    EXPECT(d.x0 == 80 && d.y0 == 256 && d.x1 == 20 * 20 + TEXT_SHADOW && d.y1 == 288 + TEXT_SHADOW);
    /* counter_box: one dark box behind the line, 16 texels left and right of its cells, 8 above, 10 below; its
     * opacity in percent as alpha (50: 128, 100: 255, 10: 26); the mark and a banner change neither its size nor its
     * place (ti_compose lays the counter out first) */
    static const uint32_t box_alpha[3][2] = { { 50, 128 }, { 100, 255 }, { 10, 26 } };
    for (uint32_t i = 0; i < 3; i++) {
        v.counter_box = box_alpha[i][0];
        EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && row_has(8, "R 30"));
        const struct text_box_words *b = &d.grid.head.box[0];
        EXPECT(b->a == (64u | 248u << 16) && b->z == (416u | 298u << 16) && b->c0 == b->c1 &&
               b->c0 == (0x140a0au | box_alpha[i][1] << 24) && (b->radius & 0xffffu) == 14);
        EXPECT(d.x0 == 64 && d.y0 == 248 && d.x1 == 416 && d.y1 == 298);
    }
    v.counter_box = 50, v.mark = 1, v.banner = NG_BANNER_START, v.banner_alpha = 255;
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.mark_z != 0 && d.grid.head.boxes == 1 &&
           d.grid.head.box[0].a == (64u | 248u << 16) && d.grid.head.box[0].z == (416u | 298u << 16));
    v.counter_box = 0, v.mark = 0, v.banner = 0, v.banner_alpha = 0;
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 0 && d.x0 == 80);
    v.level = 0, v.counter_box = 100; /* no counter: no box */
    EXPECT(ti_compose(&d, &v) == 0 && d.grid.head.boxes == 0);
    view_base(&v);
    v.fps[0] = v.fps[1] = v.fps[2] = -1;
    ti_compose(&d, &v);
    EXPECT(!strcmp(row_text(8), "    R --  G --  T --") && colour_of(8, "--") == PAL_LABEL);
    v.running = 0, v.fps[0] = 29;
    ti_compose(&d, &v);
    EXPECT(!strcmp(row_text(8), "    FG OFF  R 29") && colour_of(8, "FG OFF") == PAL_AMBER);
    /* 1920 x 1080: the same place on screen, twice the layout texels */
    tg_frame(&d, 1920, 1080);
    view_base(&v);
    ti_compose(&d, &v);
    EXPECT(!strcmp(row_text(8), "       R 30  G 30  T 60") && d.grid.head.boxes == 0);
    /* 2560 x 1440: the status bars end at 143.3 texels (row 5 starts under them): row 6 */
    tg_frame(&d, 2560, 1440);
    ti_compose(&d, &v);
    EXPECT(!strcmp(row_text(6), "    R 30  G 30  T 60") && d.y0 == 192 && d.grid.head.boxes == 0);
    tg_frame(&d, 3840, 2160);

    /* level 2: the stats; unknown readings as "--", warm and hot colours */
    view_base(&v);
    v.level = 2;
    stats = (struct ng_stats){ 7, 63, 75, 91, 41, 2230, 212 };
    for (int i = 0; i < 40; i++)
        ti_time(&times, 1000000ull + (uint64_t)i * 33333ull, 1000000ull);
    ti_compose(&d, &v);
    EXPECT(row_has(9, "MOTION  RENDER 2560X1440  BUFFER 3840X2160") && colour_of(9, "MOTION") == PAL_CYAN);
    EXPECT(row_has(10, "FRAME 33.3 MS  LAG 33 MS"));
    EXPECT(!strcmp(row_text(11), "    CPU  63\x7f" "C  41%") && colour_of(11, "63") == PAL_VALUE);
    EXPECT(!strcmp(row_text(12), "    GPU  75\x7f" "C  2230 MHZ") && colour_of(12, "75") == PAL_AMBER);
    EXPECT(!strcmp(row_text(13), "    FAN  91%   POWER 212 W") && colour_of(13, "91") == PAL_RED);
    EXPECT(d.grid.head.boxes == 0 && d.rows_lo == 8 && d.rows_hi == 14);
    stats.seq = 0; /* nothing sampled yet */
    v.render_w = 0, v.lag_ms = -1, v.gen = TI_GEN_MIX, v.hdr = 1;
    ti_compose(&d, &v);
    EXPECT(row_has(9, "MIX  BUFFER 3840X2160 HDR") && colour_of(9, "MIX") == PAL_AMBER && row_has(10, "LAG --"));
    EXPECT(!strcmp(row_text(11), "    CPU  --    --") && !strcmp(row_text(13), "    FAN  --    POWER --"));
    EXPECT(!row_has(14, "MAX") && d.grid.head.graph_n == 0);

    /* level 3: the graph. 33.3 ms as usual, a 60 ms frame red (over 1.75 x), a 45 ms one amber (over 1.25 x) */
    v.level = 3;
    ti_time(&times, 1000000ull + 39 * 33333ull + 60000ull, 1000000ull);
    ti_time(&times, 1000000ull + 39 * 33333ull + 60000ull + 45000ull, 1000000ull);
    ti_compose(&d, &v);
    struct ti_times_sum s;
    ti_times_sum(&times, &s);
    EXPECT(s.n == 41 && s.usual == 3325 && s.max == 6000 && s.spikes == 1);
    const struct text_head *h = &d.grid.head;
    EXPECT(h->graph_n == 41 && (h->bar[0] >> 12) == 0 && (h->bar[39] >> 12) == 2 && (h->bar[40] >> 12) == 1);
    /* 4 display frames of 16.67 ms tall: 33.3 ms is half */
    const uint32_t gh = (h->graph_z >> 16) - (h->graph_a >> 16);
    EXPECT((h->bar[0] & 0xfff) == gh * 3333 / 6668 && h->graph_line[1] == gh / 2);
    EXPECT(row_has(19, "MAX 60 MS  SPIKES 1") && colour_of(19, "60 MS") == PAL_RED && colour_of(19, "1") == PAL_RED);
    EXPECT((h->graph_a & 0xffff) == 80 && (h->graph_z & 0xffff) == 80 + TEXT_BARS * 4);
    EXPECT((h->graph_a >> 16) == 14 * TEXT_CELL_H + 4 && h->boxes == 0); /* the graph's own half-dark backing only */
}

/* the HUD that is always up, as shaders/post/sharpen.comp leaves it alone (3840 x 2160 places, x1 y1 outside): the
 * minimap's box (bottom left; ng_hud.glsl hud_post_map: the Large panel's box, which holds the Default one's) and the
 * compass's (top middle). main() checks the shader and hud_post_map still say so */
static const char *const always_hud_text =
    "hud_post_map(q.x, q.y, post.large != 0u) || (q.x >= 1320.0 && q.x < 2520.0 && q.y >= 30.0 && q.y < 170.0)";
static const int32_t always_hud[2][4] = { { 40, 1592, 950, 2150 }, { 1320, 30, 2520, 170 } };

/* do the two boxes x0 y0 x1 y1 (x1 y1 outside) share a texel */
static int meet(const int32_t a[4], const int32_t b[4])
{
    return a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
}

/* the box the counter covers on a frame of w x h (the draft's, every cell with its shadow and the graph), as places of a
 * 3840 x 2160 picture, outward; the HUD box it meets (0..4 ng_hud.glsl's elements, 5 the minimap, 6 the compass) or -1 */
static int counter_on_hud(uint32_t w, uint32_t h, int32_t at[4])
{
    const uint32_t s = d.grid.head.shift;
    at[0] = (int32_t)(((uint64_t)(d.x0 >> s) * 3840u) / w), at[1] = (int32_t)(((uint64_t)(d.y0 >> s) * 2160u) / h);
    at[2] = (int32_t)(((uint64_t)((d.x1 + (1u << s) - 1) >> s) * 3840u + w - 1) / w);
    at[3] = (int32_t)(((uint64_t)((d.y1 + (1u << s) - 1) >> s) * 2160u + h - 1) / h);
    for (uint e = 0; e < HUD_ELEMENTS; e++)
        for (int large = 0; large < 2; large++) { /* the vehicle popup's box with either minimap panel */
            const int32_t box[4] = { hud_box(e, 0u, false, large != 0), hud_box(e, 1u, false, large != 0),
                                     hud_box(e, 2u, false, large != 0), hud_box(e, 3u, false, large != 0) };
            if (meet(at, box))
                return (int)e;
        }
    for (int i = 0; i < 2; i++)
        if (meet(at, always_hud[i]))
            return 5 + i;
    return -1;
}

/* the counter covers none of the game's HUD at any level, on the PS5's outputs; its size there */
static void hud_tests(void)
{
    /* the boxes mean what they say: the counter's place before (its backing 64..436 x 56..106 at 4K) lay on the status
     * bars, and the status bars are where the counter's row is put under */
    const int32_t before[4] = { 64, 56, 436, 106 }, bars[4] = { hud_box(1u, 0u, false, false), hud_box(1u, 1u, false, false),
                                                                   hud_box(1u, 2u, false, false), hud_box(1u, 3u, false, false) };
    EXPECT(meet(before, bars) && bars[3] == 215);
    static const uint32_t out[3][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
    struct text_view v;
    for (uint32_t o = 0; o < 3; o++)
        for (uint32_t level = 1; level <= 3; level++)
            for (uint32_t running = 0; running < 4; running++) { /* 2 and 3: as 0 and 1 with counter_box 100 */
                /* the widest lines: three-figure rates, the longest sizes, HDR, every reading known */
                tg_frame(&d, out[o][0], out[o][1]);
                view_base(&v);
                v.level = level, v.running = running & 1, v.hdr = 1, v.counter_box = running < 2 ? 0 : 100;
                v.fps[0] = v.fps[1] = v.fps[2] = 120, v.lag_ms = 133, v.render_w = 2560, v.render_h = 1440;
                v.shown_w = out[o][0], v.shown_h = out[o][1];
                stats = (struct ng_stats){ 7, 100, 100, 100, 100, 2230, 212 };
                for (int i = 0; i < 120; i++)
                    ti_time(&times, 1000000ull + (uint64_t)i * 33333ull, 1000000ull);
                EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == (v.counter_box ? 1u : 0u));
                int32_t at[4];
                const int hit = counter_on_hud(out[o][0], out[o][1], at);
                EXPECT(hit < 0);
                /* at the top left: in the left fifth, its top under the status bars, the whole above the vehicle popup */
                EXPECT(at[0] < 3840 / 5 && at[1] >= 215 && at[1] < 300 && at[3] < 1515);
                if (hit >= 0 || at[0] >= 3840 / 5 || at[1] < 215 || at[1] >= 300 || at[3] >= 1515)
                    printf("  %ux%u level %u running %u: %d..%d x %d..%d on HUD box %d\n", out[o][0], out[o][1], level,
                           running, at[0], at[2], at[1], at[3], hit);
                /* level 1 is one line: R 120  G 120  T 120, 19 cells and the shadow, 35 texels high at 4K (ps5-mvfg's line was 34) */
                if (level == 1 && running == 1)
                    EXPECT(d.x1 - d.x0 == 19 * TEXT_CELL_W + TEXT_SHADOW);
                /* the details as high as before: 6 lines; and the graph 6 more. The box: 8 above, 10 below */
                if (running & 1)
                    EXPECT(d.y1 - d.y0 == (level == 1 ? 1u : level == 2 ? 6u : 12u) * TEXT_CELL_H +
                                              (v.counter_box ? 18u : TEXT_SHADOW));
            }
    tg_frame(&d, 3840, 2160);
}

/* the intro from its first look at t - 4 to the logo shown at t: the game's own picture (its loading screens) at t - 3,
 * then black at t - 2, t - 1 and t, the third in a row */
static void intro_up(struct ti_intro *in, uint32_t t, int hooked)
{
    memset(in, 0, sizeof *in);
    ti_intro_step(in, t - 4, 1, 0, 0, 1, hooked, -1);
    ti_intro_step(in, t - 3, 1, 0, 0, 1, hooked, 1);
    for (uint32_t ms = t - 2; ms <= t; ms++)
        ti_intro_step(in, ms, 1, 0, 0, 1, hooked, 0);
    EXPECT(in->state == TI_INTRO_SHOW && in->t0 == t - 4 && in->shown_at == t);
}

static void banner_intro_tests(void)
{
    struct text_view v;
    tg_frame(&d, 3840, 2160);
    /* the banner at the right edge: version and rates, then what runs */
    view_base(&v);
    v.level = 0, v.banner = NG_BANNER_START, v.banner_alpha = 255, v.mode = 1;
    EXPECT(ti_compose(&d, &v) == 1);
    const char *want = "PS5 FGNG 1.0.0-BETA1 - 40 TO 120 FPS";
    EXPECT(!strcmp(row_text(2) + 192 - 3 - strlen(want), want) && colour_of(2, "PS5") == PAL_BANNER_TITLE);
    EXPECT(row_has(3, "FRAME GEN ON: MOTION") && (uint8_t)(d.grid.head.palette[PAL_BANNER_TITLE] >> 24) == 255);
    /* Unlocked (mode 3): named so, no frame rates of the generator's */
    EXPECT(!strcmp(ti_mode_text(3), "UNLOCKED") && !strcmp(ti_mode_text(2), "60 TO 120 FPS") && !strcmp(ti_mode_text(0), "30 TO 60 FPS"));
    v.mode = 3;
    ti_compose(&d, &v);
    EXPECT(row_has(2, "PS5 FGNG 1.0.0-BETA1 - UNLOCKED"));
    v.mode = 1;
    v.banner = NG_BANNER_FSR3_4K, v.banner_alpha = 128;
    ti_compose(&d, &v);
    EXPECT(row_has(3, "FSR3 NEEDS A 4K OUTPUT: MOTION IS USED") && colour_of(3, "FSR3") == PAL_BANNER_WARN);
    EXPECT((uint8_t)(d.grid.head.palette[PAL_BANNER_WARN] >> 24) == 128);
    for (uint32_t r = NG_BANNER_FSR3_MEMORY; r < NG_BANNER_COUNT; r++)
        EXPECT(strlen(ti_banner_text(r)) > 20 && strlen(ti_banner_text(r)) < 64);

    /* the intro: the logo alone in the middle, a third of the frame wide, fading with its alpha. No version, no state,
     * no patch counts, no text at all without a refusal */
    view_base(&v);
    v.level = 0, v.intro = 1, v.intro_alpha = 200, v.patches_on = 6, v.patches_refused = 1, v.xml_on = 2;
    v.generator = 1, v.gen = TI_GEN_MIX;
    EXPECT(ti_compose(&d, &v) == 1);
    const struct text_head *h = &d.grid.head;
    EXPECT(h->logo_a == (1330u | 900u << 16) && h->logo_z == (2510u | 1260u << 16) && h->logo_pal == PAL_LOGO);
    EXPECT(h->boxes == 0 && d.rows_lo == TEXT_ROWS && !row_has(2, "PS5 FGNG") && !row_has(0, "FGNG"));
    /* the pink of the game's VI, fading with the intro; no mark without v.mark */
    EXPECT((uint8_t)(h->palette[PAL_LOGO] >> 24) == 200 && (h->palette[PAL_LOGO] & 0xffffffu) == (255u | 131u << 8 | 185u << 16));
    EXPECT(h->palette[PAL_MARK] == (255u | 131u << 8 | 185u << 16 | 255u << 24) && h->mark_z == 0);
    /* the logo's field keeps its shape: 5 layout texels a field texel at 4K */
    EXPECT((h->logo_z & 0xffff) - (h->logo_a & 0xffff) == 5 * TEXT_LOGO_W && (h->logo_z >> 16) - (h->logo_a >> 16) == 5 * TEXT_LOGO_H);
    tg_finish(&d, 3840, 2160);
    EXPECT(h->origin == (1330u | 900u << 16) && h->size == (1180u | 360u << 16));
    /* a refusal keeps its line under the logo: centred, on a dark backing that fades with it */
    v.refusal = NG_BANNER_NO_MOTION;
    ti_compose(&d, &v);
    const char *why = ti_banner_text(NG_BANNER_NO_MOTION);
    EXPECT(row_has(40, why) && colour_of(40, "THE") == PAL_INTRO_WARN && h->logo_z != 0);
    EXPECT((uint32_t)(strstr(row_text(40), why) - row_text(40)) == (192 - (uint32_t)strlen(why)) / 2);
    EXPECT(h->boxes == 1 && (h->box[0].c0 >> 24) == (150 * 200 + 127) / 255 && (h->box[0].a >> 16) >= 1260 - 10);
    /* laid out unseen (the first look, alpha 0): there all the same, so the pass measures the picture under it */
    v.refusal = 0, v.intro_alpha = 0;
    EXPECT(ti_compose(&d, &v) == 1 && h->logo_z != 0 && (h->palette[PAL_LOGO] >> 24) == 0);
    v.intro = 0;
    EXPECT(ti_compose(&d, &v) == 0 && h->logo_z == 0);
    /* 1920 x 1080: the same place on screen; 2560 x 1440: a whole number of layout texels a field texel */
    v.intro = 1, v.intro_alpha = 255;
    tg_frame(&d, 1920, 1080);
    ti_compose(&d, &v);
    tg_finish(&d, 1920, 1080);
    EXPECT(h->logo_a == (1330u | 900u << 16) && h->origin == (665u | 450u << 16) && h->size == (590u | 180u << 16));
    tg_frame(&d, 2560, 1440);
    ti_compose(&d, &v);
    EXPECT(h->logo_a == (926u | 612u << 16) && h->logo_z == (1634u | 828u << 16));
    tg_frame(&d, 3840, 2160);

    /* the pass's measurement: more than 1 in 64 texels under the logo not black is the game's own picture */
    EXPECT(ti_picture(0, 0) == -1 && ti_picture(640, 0) == 0 && ti_picture(640, 10) == 0 && ti_picture(640, 11) == 1);
    EXPECT(ti_picture(100, 100) == 1);
    /* the pass's counts as it leaves them: the black texels and the others apart, the samples the two together. The
     * console's three readings of 2026-12-09 ("lit 229222", "lit 413400", "lit 7491 of 1000") were these counts with
     * the black ones taken for the samples: 2072 samples each (one 4K frame under the old logo), 9, 5 and 244 black */
    uint32_t samples, per_mille;
    EXPECT(ti_seen(9, 2063, &samples, &per_mille) == 1 && samples == 2072 && per_mille == 995 && 2063u * 1000u / 9u == 229222u);
    EXPECT(ti_seen(5, 2067, &samples, &per_mille) == 1 && per_mille == 997 && 2067u * 1000u / 5u == 413400u);
    EXPECT(ti_seen(244, 1828, &samples, &per_mille) == 1 && per_mille == 882 && 1828u * 1000u / 244u == 7491u);
    /* a black screen: lit 0, black; all lit: the game's picture, where the old reading saw no samples at all */
    EXPECT(ti_seen(2072, 0, &samples, &per_mille) == 0 && samples == 2072 && per_mille == 0);
    EXPECT(ti_seen(0, 2072, &samples, &per_mille) == 1 && samples == 2072 && per_mille == 1000);
    EXPECT(ti_seen(0, 0, &samples, &per_mille) == -1 && samples == 0 && per_mille == 0);

    /* the intro's clock: waits for the first frame it may draw in, looks unseen while the game shows black at its
     * start and then its loading screens, shows on the third measurement in a row of the black after them, fades in,
     * shows until the world ran 1.5 s, fades out */
    struct ti_intro in;
    memset(&in, 0, sizeof in);
    uint32_t ms = 1000, a = 0;
    EXPECT(ti_intro_step(&in, ms, 0, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_WAIT);
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    for (uint32_t i = 0; i < 36; i++) /* the black at its start, past TI_LOOK_MS: no picture before it, so it does not count */
        EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, i % 3 ? 0 : -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(in.black_run == 24 && in.pictures == 0 && ms - in.t0 > TI_LOOK_MS);
    for (uint32_t i = 0; i < 300; i++) /* its loading screens */
        EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, i % 2 ? 1 : -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(in.black_run == 0 && in.pictures == 150);
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK); /* the black after them */
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, ms += 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_SHOW); /* the third */
    EXPECT(ti_intro_step(&in, ms + TI_FADE_IN_MS / 2, 1, 0, 0, 1, 1, 0) == 127);
    for (ms += TI_FADE_IN_MS; ms < 30000; ms += 33) /* the game's black screen: no upscaler, black under the logo */
        a = ti_intro_step(&in, ms, 1, 0, 0, 1, 1, (ms / 33) % 4 ? -1 : 0);
    EXPECT(a == 255 && in.state == TI_INTRO_SHOW);
    for (uint32_t i = 0; i < 40; i++, ms += 33) /* the world, one flip without a call in between */
        a = ti_intro_step(&in, ms, 1, i == 20 ? 0 : 1, 100 + i, 1, 1, -1);
    EXPECT(in.state == TI_INTRO_SHOW);
    uint32_t fade_seen = 0;
    for (uint32_t i = 0; i < 100; i++, ms += 33) {
        a = ti_intro_step(&in, ms, 1, 1, 200 + i, 1, 1, -1);
        fade_seen += a > 0 && a < 255;
    }
    EXPECT(in.state == TI_INTRO_DONE && a == 0 && fade_seen >= 22 && fade_seen <= 25);
    EXPECT(in.end == NG_INTRO_WORLD && in.shown_ms > 18000 && in.black_ms == 0);
    EXPECT(ti_intro_step(&in, ms, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_DONE); /* over for good */
    /* two misses in a row start the world's wait again */
    intro_up(&in, 4, 1);
    for (ms = 33; ms < 6000; ms += 33)
        ti_intro_step(&in, ms, 1, (ms / 33) % 30 < 28, 10, 1, 1, -1);
    EXPECT(in.state == TI_INTRO_SHOW);

    /* the game's own picture under the logo: three measurements in a row end it, not before TI_INTRO_MIN_MS; a black
     * one between starts the count again, a frame with none new does not */
    intro_up(&in, 33, 1);
    const int seq[6] = { 1, 1, 0, 1, -1, 1 };
    for (ms = 66; ms < 66 + 6 * 33; ms += 33)
        a = ti_intro_step(&in, ms, 1, 0, 0, 1, 1, seq[(ms - 66) / 33]);
    EXPECT(in.state == TI_INTRO_SHOW && in.lit_run == 2 && in.black_ms == 66 - 29 + 1); /* from the first look, at 29 */
    for (; ms < 33 + TI_INTRO_MIN_MS; ms += 33)
        a = ti_intro_step(&in, ms, 1, 0, 0, 1, 1, 1);
    EXPECT(in.state == TI_INTRO_SHOW && a == 255); /* the game moved on: the logo stays its least time */
    EXPECT(ti_intro_step(&in, 33 + TI_INTRO_MIN_MS, 1, 0, 0, 1, 1, 1) == 255 && in.state == TI_INTRO_FADE);
    EXPECT(in.end == NG_INTRO_PICTURE && in.shown_ms == TI_INTRO_MIN_MS);
    EXPECT(ti_intro_step(&in, 33 + TI_INTRO_MIN_MS + TI_FADE_MS, 1, 0, 0, 1, 1, 1) == 0 && in.state == TI_INTRO_DONE);
    /* after a long black screen: the third measurement in a row */
    intro_up(&in, 33, 1);
    ti_intro_step(&in, 5000, 1, 0, 0, 1, 1, 1);
    ti_intro_step(&in, 5033, 1, 0, 0, 1, 1, -1);
    EXPECT(ti_intro_step(&in, 5066, 1, 0, 0, 1, 1, 1) == 255 && in.state == TI_INTRO_SHOW);
    EXPECT(ti_intro_step(&in, 5099, 1, 0, 0, 1, 1, 1) == 255 && in.state == TI_INTRO_FADE && in.black_ms == 5000 - 29 + 1);
    /* NG came in after the game's own picture was there: it keeps looking, unseen, for TI_LOOK_PICTURE_MS; the
     * picture all that time (measurements or none between them), never giving way to black: no logo */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 0, 1, 0, 0, 1, 1, -1);
    EXPECT(ti_intro_step(&in, 33, 1, 0, 0, 1, 1, 1) == 0 && in.state == TI_INTRO_LOOK);
    for (ms = 66; ms < TI_LOOK_PICTURE_MS; ms += 33)
        EXPECT(ti_intro_step(&in, ms, 1, 0, 0, 1, 1, (ms / 33) % 2 ? 1 : -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, TI_LOOK_PICTURE_MS, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_DONE &&
           in.end == NG_INTRO_PICTURE_FIRST);
    EXPECT(in.shown_ms == 0 && ti_intro_step(&in, ms + 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_DONE);
    EXPECT(in.black_ms == 0); /* the screen was never black under the logo: no black time */
    /* a picture at the first look (a loading screen), black after it: the logo shows at the third measurement of black
     * in a row, a frame with none new between them does not count */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 0, 1, 0, 0, 1, 1, -1);
    ti_intro_step(&in, 33, 1, 0, 0, 1, 1, 1);
    ti_intro_step(&in, 66, 1, 0, 0, 1, 1, 1);
    EXPECT(ti_intro_step(&in, 1434, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 1467, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 1480, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 1500, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_SHOW && in.black_ms == 0);
    EXPECT(ti_intro_step(&in, 1500 + TI_FADE_IN_MS, 1, 0, 0, 1, 1, -1) == 255 && in.state == TI_INTRO_SHOW);
    /* the game's splash cards with a short dip to black between them: picture, black, picture keeps looking, unseen,
     * and the pictures until TI_LOOK_PICTURE_MS end it without a logo */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 0, 1, 0, 0, 1, 1, -1);
    ti_intro_step(&in, 33, 1, 0, 0, 1, 1, 1);
    EXPECT(ti_intro_step(&in, 66, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 99, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 132, 1, 0, 0, 1, 1, 1) == 0 && in.state == TI_INTRO_LOOK && in.black_run == 0);
    for (ms = 165; ms < TI_LOOK_PICTURE_MS; ms += 33)
        EXPECT(ti_intro_step(&in, ms, 1, 0, 0, 1, 1, (ms / 33) % 3 ? 1 : 0) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, TI_LOOK_PICTURE_MS, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_DONE &&
           in.end == NG_INTRO_PICTURE_FIRST && in.shown_ms == 0);
    /* black first, a picture, a single dip to black between two pictures: still looking, unseen; black first does not
     * make the dip's run longer (the picture set it back) */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 0, 1, 0, 0, 1, 1, -1);
    for (ms = 33; ms <= 66; ms += 33)
        EXPECT(ti_intro_step(&in, ms, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK && in.black_run == ms / 33);
    EXPECT(ti_intro_step(&in, 99, 1, 0, 0, 1, 1, 1) == 0 && in.state == TI_INTRO_LOOK && in.black_run == 0);
    EXPECT(ti_intro_step(&in, 132, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK && in.black_run == 1);
    EXPECT(ti_intro_step(&in, 165, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 198, 1, 0, 0, 1, 1, 1) == 0 && in.state == TI_INTRO_LOOK && in.black_run == 0);
    EXPECT(ti_intro_step(&in, 231, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK && in.shown_ms == 0);
    /* black only, never a picture of the game's: it keeps looking past TI_LOOK_MS, unseen, and TI_LOOK_PICTURE_MS
     * ends it without a logo, saying so (not NG_INTRO_UNMEASURED: black was measured) */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 0, 1, 0, 0, 1, 1, -1);
    EXPECT(ti_intro_step(&in, 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_LOOK);
    for (ms = 66; ms < TI_LOOK_PICTURE_MS; ms += 33)
        EXPECT(ti_intro_step(&in, ms, 1, 0, 0, 1, 1, (ms / 33) % 2 ? 0 : -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, TI_LOOK_PICTURE_MS, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_DONE &&
           in.end == NG_INTRO_BLACK_ONLY && in.shown_ms == 0 && in.black_ms == 0 && in.pictures == 0);
    EXPECT(ti_intro_step(&in, TI_LOOK_PICTURE_MS + 33, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_DONE);
    /* no measurement back in TI_LOOK_MS: no logo */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 5, 1, 0, 0, 1, 1, -1);
    EXPECT(ti_intro_step(&in, 5 + TI_LOOK_MS - 1, 1, 0, 0, 1, 1, -1) == 0 && in.state == TI_INTRO_LOOK);
    EXPECT(ti_intro_step(&in, 5 + TI_LOOK_MS, 1, 0, 0, 1, 1, -1) == 0 && in.end == NG_INTRO_UNMEASURED);
    /* not shown at all (10-bit frames while frame generation waits, core/text.c): only before the first frame it may
     * draw in; once it looked, the call changes nothing */
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 5, 0, 0, 0, 1, 1, -1);
    ti_intro_skip(&in, NG_INTRO_DEPTH);
    EXPECT(in.state == TI_INTRO_DONE && in.end == NG_INTRO_DEPTH && in.shown_ms == 0 && in.black_ms == 0);
    EXPECT(ti_intro_step(&in, 40, 1, 0, 0, 1, 1, 0) == 0 && in.state == TI_INTRO_DONE && in.end == NG_INTRO_DEPTH);
    memset(&in, 0, sizeof in);
    ti_intro_step(&in, 5, 1, 0, 0, 1, 1, -1);
    ti_intro_skip(&in, NG_INTRO_DEPTH);
    EXPECT(in.state == TI_INTRO_LOOK && in.end == NG_INTRO_NOT_YET);
    /* the time limit */
    intro_up(&in, 6, 1);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_MS - 1, 1, 0, 0, 1, 1, 0) == 255);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_MS, 1, 0, 0, 1, 1, 0) == 255 && in.state == TI_INTRO_FADE && in.end == NG_INTRO_TIME);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_MS + TI_FADE_MS / 2, 1, 0, 0, 1, 1, 0) == 128);
    /* switched off: never, or ends at once; switched off while fading keeps the reason it faded */
    memset(&in, 0, sizeof in);
    EXPECT(ti_intro_step(&in, 5, 1, 0, 0, 0, 1, -1) == 0 && in.state == TI_INTRO_DONE && in.end == NG_INTRO_OFF);
    intro_up(&in, 6, 1);
    EXPECT(ti_intro_step(&in, 40, 1, 0, 0, 0, 1, -1) == 0 && in.state == TI_INTRO_DONE && in.end == NG_INTRO_OFF);
    EXPECT(in.shown_ms == 34); /* switched off while shown: how long it was up */
    intro_up(&in, 6, 1);
    ti_intro_step(&in, 6 + TI_INTRO_MS, 1, 0, 0, 1, 1, 0);
    EXPECT(ti_intro_step(&in, 7 + TI_INTRO_MS, 1, 0, 0, 0, 1, -1) == 0 && in.end == NG_INTRO_TIME);
    /* NG came in while the world already runs (the loader sent mid-game): no intro */
    memset(&in, 0, sizeof in);
    EXPECT(ti_intro_step(&in, 5, 1, 1, TI_WORLD_CALLS, 1, 1, -1) == 0 && in.state == TI_INTRO_DONE &&
           in.end == NG_INTRO_WORLD_FIRST);
    /* review: without the upscaler's hook the world is never seen (no calls): the intro ends after a short time, not
     * after 120 s over the game */
    intro_up(&in, 6, 0);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_BLIND_MS - 1, 1, 0, 0, 1, 0, 0) == 255 && in.state == TI_INTRO_SHOW);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_BLIND_MS, 1, 0, 0, 1, 0, 0) == 255 && in.state == TI_INTRO_FADE);
    EXPECT(ti_intro_step(&in, 6 + TI_INTRO_BLIND_MS + TI_FADE_MS, 1, 0, 0, 1, 0, 0) == 0 && in.state == TI_INTRO_DONE &&
           in.end == NG_INTRO_BLIND);
    EXPECT(TI_INTRO_BLIND_MS + TI_FADE_MS <= 15000u && TI_FADE_IN_MS < TI_INTRO_MIN_MS);

    /* the banner's clock: START after the intro, each reason once, a stage's end at once */
    struct ti_banner b;
    memset(&b, 0, sizeof b);
    const uint32_t start = 1u << NG_BANNER_START, fsr = 1u << NG_BANNER_FSR3_4K, refused = 1u << NG_BANNER_REFUSED;
    EXPECT(ti_banner_step(&b, 100, start | fsr, 1, &a) == 0 && a == 0); /* the intro is up */
    EXPECT(ti_banner_step(&b, 200, start | fsr, 0, &a) == NG_BANNER_START && a == 255);
    EXPECT(ti_banner_step(&b, 200 + TI_BANNER_MS - 250, start | fsr, 0, &a) == NG_BANNER_START && a == 127);
    EXPECT(ti_banner_step(&b, 200 + TI_BANNER_MS, start | fsr, 0, &a) == NG_BANNER_FSR3_4K && a == 255);
    EXPECT(ti_banner_step(&b, 300 + TI_BANNER_MS, start | fsr | refused, 0, &a) == NG_BANNER_REFUSED);
    EXPECT(ti_banner_step(&b, 400 + TI_BANNER_MS + TI_REFUSAL_MS, start | fsr | refused, 0, &a) == 0 && a == 0);
    EXPECT(b.done == (start | fsr | refused));
    memset(&b, 0, sizeof b);
    EXPECT(ti_banner_step(&b, 10, refused, 1, &a) == NG_BANNER_REFUSED); /* also while the intro is up */
}

/* the mark in place of the game's VI: its boxes and probes scale with the output's height, the same place on screen */
static void mark_tests(void)
{
    struct text_view v;
    const struct text_head *h = &d.grid.head;
    view_base(&v);
    v.level = 0, v.mark = 1;
    tg_frame(&d, 3840, 2160);
    EXPECT(ti_compose(&d, &v) == 1 && h->logo_z == 0 && h->boxes == 0 && d.rows_lo == TEXT_ROWS);
    /* 4K: the VI's box (with 3 texels of its 1080p view around it) covered, the field's 681 layout texels wide, its
     * letters from the VI's left and top edges (54 + 4 x 2.886 = 65.5, 80 + 11.5 = 91.5: 32.8 and 45.8 at 1080p) */
    EXPECT(h->mark_a == (58u | 84u << 16) && h->mark_z == (324u | 284u << 16));
    EXPECT(h->mark_fa == (54u | 80u << 16) && h->mark_fz == (735u | 288u << 16));
    EXPECT(h->mark_pal == (PAL_MARK | TEXT_PROBES << 8 | 4u << 16 | TEXT_MARK_ALONE)); /* nothing else in the grid */
    /* the probes in frame texels, two texels each way down a column for the pink ones */
    EXPECT(h->probe[0] == (80u | 94u << 13 | TEXT_PROBE_PINK << 26 | 2u << 28));
    EXPECT(h->probe[3] == (282u | 273u << 13 | TEXT_PROBE_PINK << 26 | 2u << 28));
    EXPECT(h->probe[4] == (274u | 156u << 13 | TEXT_PROBE_COVER << 26 | 2u << 28));
    EXPECT(h->probe[8] == (36u | 182u << 13 | TEXT_PROBE_PANEL << 26 | 2u << 28));
    uint32_t pink = 0, panel = 0, cover = 0;
    for (uint32_t i = 0; i < TEXT_PROBES; i++) {
        const uint32_t kind = h->probe[i] >> 26 & 3u, x = h->probe[i] & 0x1fffu, y = h->probe[i] >> 13 & 0x1fffu;
        pink += kind == TEXT_PROBE_PINK, panel += kind == TEXT_PROBE_PANEL, cover += kind == TEXT_PROBE_COVER;
        EXPECT(x < 3840 && y < 2160 && x * 2 < 3840 / 4 && y < 2160 / 6); /* all at the top left */
    }
    EXPECT(pink == 4 && panel == 6 && cover == 4);
    tg_finish(&d, 3840, 2160);
    EXPECT(h->origin == (54u | 80u << 16) && h->size == (681u | 208u << 16)); /* the pass covers both boxes */
    /* 1080p: the same layout texels, the probes at half, one texel each way */
    tg_frame(&d, 1920, 1080);
    v.shown_w = 1920, v.shown_h = 1080;
    ti_compose(&d, &v);
    EXPECT(h->mark_a == (58u | 84u << 16) && h->mark_fz == (735u | 288u << 16));
    EXPECT(h->probe[0] == (40u | 47u << 13 | TEXT_PROBE_PINK << 26 | 1u << 28));
    tg_finish(&d, 1920, 1080);
    EXPECT(h->origin == (27u | 40u << 16) && h->size == (341u | 104u << 16));
    /* 1440p: two thirds of the 4K places */
    tg_frame(&d, 2560, 1440);
    v.shown_w = 2560, v.shown_h = 1440;
    ti_compose(&d, &v);
    EXPECT(h->mark_fa == (36u | 53u << 16) && h->probe[0] == (53u | 62u << 13 | TEXT_PROBE_PINK << 26 | 1u << 28));
    /* not 16:9: the VI's place is not known, no mark; nor without v.mark */
    tg_frame(&d, 1920, 1200);
    v.shown_w = 1920, v.shown_h = 1200;
    EXPECT(ti_compose(&d, &v) == 0 && h->mark_z == 0);
    tg_frame(&d, 3840, 2160);
    v.shown_w = 3840, v.shown_h = 2160, v.mark = 0;
    EXPECT(ti_compose(&d, &v) == 0 && h->mark_z == 0);
    /* with the rates and the intro: all of them in one draft */
    v.mark = 1, v.level = 1, v.intro = 1, v.intro_alpha = 255;
    EXPECT(ti_compose(&d, &v) == 1 && h->mark_z != 0 && h->logo_z != 0 && h->boxes == 0 && row_has(8, "R 30"));
    EXPECT(h->mark_pal == (PAL_MARK | TEXT_PROBES << 8 | 4u << 16)); /* not alone: the pass reads the frame */
    /* each of the others alone with the mark also takes the flag away: the counter, the banner, the intro */
    v.intro = 0;
    EXPECT(ti_compose(&d, &v) == 1 && !(h->mark_pal & TEXT_MARK_ALONE));
    v.level = 0, v.intro = 1;
    EXPECT(ti_compose(&d, &v) == 1 && !(h->mark_pal & TEXT_MARK_ALONE));
    v.intro = 0, v.banner = NG_BANNER_START, v.banner_alpha = 255;
    EXPECT(ti_compose(&d, &v) == 1 && !(h->mark_pal & TEXT_MARK_ALONE) && row_has(2, "PS5 FGNG"));
    v.banner_alpha = 0; /* a banner not drawn: the mark alone again */
    EXPECT(ti_compose(&d, &v) == 1 && (h->mark_pal & TEXT_MARK_ALONE) && !row_has(2, "PS5 FGNG"));
}


/* the intro's sunset look (intro_style 1): its box in place of the outline's, and the picture as the pass reads it */
static uint8_t pic[TEXT_PICTURE_BYTES];

static uint32_t pic_word(uint32_t i)
{
    return (uint32_t)pic[i * 4] | (uint32_t)pic[i * 4 + 1] << 8 | (uint32_t)pic[i * 4 + 2] << 16 | (uint32_t)pic[i * 4 + 3] << 24;
}

static uint32_t pic_index(int32_t x, int32_t y)
{
    return pic[16 + 1024 + (uint32_t)y * TEXT_PICTURE_W + (uint32_t)x];
}

/* shaders/text/text.comp picture(): the colour (multiplied by alpha, 0..1) and alpha at q, in the picture's texels */
static void pic_sample(float qx, float qy, float out[4], int *clear)
{
    const int32_t n[2] = { TEXT_PICTURE_W, TEXT_PICTURE_H };
    int32_t nx = (int32_t)qx, ny = (int32_t)qy;
    nx = nx < 0 ? 0 : nx >= n[0] ? n[0] - 1 : nx, ny = ny < 0 ? 0 : ny >= n[1] ? n[1] - 1 : ny;
    *clear = pic_index(nx, ny) == 0;
    qx -= 0.5f, qy -= 0.5f;
    qx = qx < 0 ? 0 : qx > n[0] - 1 ? (float)(n[0] - 1) : qx, qy = qy < 0 ? 0 : qy > n[1] - 1 ? (float)(n[1] - 1) : qy;
    const int32_t ix = (int32_t)qx, iy = (int32_t)qy, jx = ix + 1 < n[0] ? ix + 1 : n[0] - 1, jy = iy + 1 < n[1] ? iy + 1 : n[1] - 1;
    const float fx = qx - (float)ix, fy = qy - (float)iy;
    const uint32_t c[4] = { pic_word(4 + pic_index(ix, iy)), pic_word(4 + pic_index(jx, iy)), pic_word(4 + pic_index(ix, jy)),
                            pic_word(4 + pic_index(jx, jy)) };
    for (int k = 0; k < 4; k++) {
        const float a = (float)(c[0] >> (8 * k) & 255u), b = (float)(c[1] >> (8 * k) & 255u);
        const float e = (float)(c[2] >> (8 * k) & 255u), f = (float)(c[3] >> (8 * k) & 255u);
        out[k] = ((a + (b - a) * fx) + ((e + (f - e) * fx) - (a + (b - a) * fx)) * fy) / 255.0f;
    }
}

/* the pass over the picture's box in a frame of shown_w x shown_h: its samples of the frame (one texel in 8 x 8 where
 * the picture's nearest texel is clear), those of them under something the picture draws (must be none), the texels
 * it draws more than half */
static void pic_pass(uint32_t shown_w, uint32_t shown_h, uint32_t *samples, uint32_t *under, uint32_t *drawn, uint32_t *texels)
{
    const struct text_head *h = &d.grid.head;
    const uint32_t s = h->shift;
    const int32_t ax = (int32_t)(h->pic_a & 0xffff), ay = (int32_t)(h->pic_a >> 16);
    const int32_t zx = (int32_t)(h->pic_z & 0xffff), zy = (int32_t)(h->pic_z >> 16);
    *samples = *under = *drawn = *texels = 0;
    for (uint32_t y = 0; y < shown_h; y++)
        for (uint32_t x = 0; x < shown_w; x++) {
            const int32_t lx = (int32_t)(x << s), ly = (int32_t)(y << s);
            if (lx < ax || ly < ay || lx >= zx || ly >= zy)
                continue;
            const float qx = (((float)x + 0.5f) * (float)(1u << s) - (float)ax) / (float)(zx - ax) * TEXT_PICTURE_W;
            const float qy = (((float)y + 0.5f) * (float)(1u << s) - (float)ay) / (float)(zy - ay) * TEXT_PICTURE_H;
            float c[4];
            int clear;
            pic_sample(qx, qy, c, &clear);
            (*texels)++;
            *drawn += c[3] > 0.5f;
            if (((x | y) & 7u) == 0 && clear) {
                (*samples)++;
                *under += c[3] > 0.0f;
            }
        }
}

static void picture_tests(const char *path)
{
    struct text_view v;
    const struct text_head *h = &d.grid.head;
    /* the box: as high as the outline's, as wide as the picture's shape, in the middle, on an even layout texel */
    tg_frame(&d, 3840, 2160);
    view_base(&v);
    v.level = 0, v.intro = 1, v.intro_alpha = 128, v.intro_style = 1;
    EXPECT(ti_compose(&d, &v) == 1 && h->logo_z == 0 && h->logo_a == 0 && h->pic_pal == PAL_LOGO);
    EXPECT(h->pic_a == (1356u | 900u << 16) && h->pic_z == (2484u | 1260u << 16) && (h->palette[PAL_LOGO] >> 24) == 128);
    EXPECT(h->boxes == 0 && d.rows_lo == TEXT_ROWS && h->mark_z == 0);
    tg_finish(&d, 3840, 2160);
    EXPECT(h->origin == (1356u | 900u << 16) && h->size == (1128u | 360u << 16)); /* two frame texels a picture texel */
    /* 1080p: one frame texel a picture texel, on the frame's texels */
    tg_frame(&d, 1920, 1080);
    ti_compose(&d, &v);
    tg_finish(&d, 1920, 1080);
    EXPECT(h->pic_a == (1356u | 900u << 16) && h->origin == (678u | 450u << 16) && h->size == (564u | 180u << 16));
    /* 1440p: 1.2 frame texels a picture texel */
    tg_frame(&d, 2560, 1440);
    ti_compose(&d, &v);
    EXPECT(h->pic_a == (942u | 612u << 16) && h->pic_z == (1618u | 828u << 16));
    /* a refusal keeps its line under it; with the mark the pass reads the frame; intro_style 0: the outline, no picture */
    tg_frame(&d, 3840, 2160);
    v.refusal = NG_BANNER_NO_MOTION;
    ti_compose(&d, &v);
    EXPECT(row_has(40, ti_banner_text(NG_BANNER_NO_MOTION)) && h->pic_z != 0 && h->boxes == 1);
    v.refusal = 0, v.mark = 1;
    EXPECT(ti_compose(&d, &v) == 1 && h->pic_z != 0 && h->mark_z != 0 && !(h->mark_pal & TEXT_MARK_ALONE));
    v.mark = 0, v.intro_style = 0;
    EXPECT(ti_compose(&d, &v) == 1 && h->pic_z == 0 && h->pic_a == 0 && h->logo_z == (2510u | 1260u << 16));
    v.intro_style = 1, v.intro = 0;
    EXPECT(ti_compose(&d, &v) == 0 && h->pic_z == 0 && h->logo_z == 0);

    /* the picture: the file as core/text.h says */
    FILE *f = fopen(path, "rb");
    const size_t got = f ? fread(pic, 1, sizeof pic, f) : 0;
    const int more = f ? fgetc(f) != EOF : 1;
    if (f)
        fclose(f);
    EXPECT(got == TEXT_PICTURE_BYTES && !more);
    if (got != TEXT_PICTURE_BYTES) {
        printf("  picture: %s: %zu bytes, not %u\n", path, got, TEXT_PICTURE_BYTES);
        return;
    }
    EXPECT(pic_word(0) == TEXT_PICTURE_MAGIC && pic_word(1) == (TEXT_PICTURE_W | TEXT_PICTURE_H << 16));
    EXPECT(pic_word(2) > 64 && pic_word(2) <= 256 && pic_word(3) == 0);
    /* colours 0 and 1 draw nothing; every colour multiplied by its alpha (no channel above it) */
    EXPECT(pic_word(4) == 0 && pic_word(5) == 0);
    int bad = 0;
    for (uint32_t i = 0; i < 256; i++) {
        const uint32_t c = pic_word(4 + i), a = c >> 24;
        bad += (c & 255u) > a || (c >> 8 & 255u) > a || (c >> 16 & 255u) > a || (i >= pic_word(2) && c);
    }
    EXPECT(bad == 0);
    /* index 0: nothing drawn within 3 texels; the edge all clear; an index past the colours in use nowhere */
    uint32_t zero = 0, ink = 0, edge = 0, past = 0;
    bad = 0;
    for (int32_t y = 0; y < (int32_t)TEXT_PICTURE_H; y++)
        for (int32_t x = 0; x < (int32_t)TEXT_PICTURE_W; x++) {
            const uint32_t i = pic_index(x, y);
            zero += i == 0, ink += i >= 2, past += i >= pic_word(2);
            edge += (x < 3 || y < 3 || x >= (int32_t)TEXT_PICTURE_W - 3 || y >= (int32_t)TEXT_PICTURE_H - 3) && i != 0;
            if (i != 0)
                continue;
            for (int32_t yy = y - 3; yy <= y + 3; yy++)
                for (int32_t xx = x - 3; xx <= x + 3; xx++)
                    bad += xx >= 0 && yy >= 0 && xx < (int32_t)TEXT_PICTURE_W && yy < (int32_t)TEXT_PICTURE_H && pic_index(xx, yy) >= 2;
        }
    EXPECT(bad == 0 && edge == 0 && past == 0);
    EXPECT(ink > TEXT_PICTURE_W * TEXT_PICTURE_H / 3 && zero > TEXT_PICTURE_W * TEXT_PICTURE_H / 4);
    /* the letters where tools/gen_sunset.py puts them: 160 texels high, 10 from the top, 339 design units wide in the
     * middle (1.6 texels a unit). The F's stem opaque, the first G's counter (above its bar) and the gap after the F
     * clear, nothing above the letters' outline */
    const float left = (TEXT_PICTURE_W - 339.0f * 1.6f) / 2;
    EXPECT(pic_word(4 + pic_index((int32_t)(left + 13 * 1.6f), 90)) >> 24 == 255);
    EXPECT(pic_index((int32_t)(left + 112 * 1.6f), 58) == 0 && pic_index((int32_t)(left + 64.5f * 1.6f), 150) <= 1);
    EXPECT(pic_index((int32_t)(left + 13 * 1.6f), 4) == 0 && pic_index((int32_t)(left + 13 * 1.6f), 12) >= 2);

    /* the pass at each output: it never counts a texel it draws over; samples where it draws nothing, a fifth of the
     * box's (2133 at 4K: the outline's about 2072); the letters about half the box. At 1080p
     * one picture texel a frame texel, read at its middle: the picture's own colour */
    static const uint32_t size[3][2] = { { 3840, 2160 }, { 1920, 1080 }, { 2560, 1440 } };
    v.intro = 1, v.intro_style = 1;
    for (int k = 0; k < 3; k++) {
        tg_frame(&d, size[k][0], size[k][1]);
        ti_compose(&d, &v);
        uint32_t samples, under, drawn, texels;
        pic_pass(size[k][0], size[k][1], &samples, &under, &drawn, &texels);
        EXPECT(under == 0 && samples * 64 * 5 > texels && drawn * 3 > texels && drawn * 4 < texels * 3);
        if (fails)
            printf("  picture at %ux%u: %u samples (%u under the picture) of %u texels, %u drawn\n", size[k][0], size[k][1],
                   samples, under, texels, drawn);
    }
    tg_frame(&d, 1920, 1080);
    ti_compose(&d, &v);
    float c[4];
    int clear;
    const uint32_t x = 678 + 31, y = 450 + 90; /* the F's stem */
    pic_sample((((float)x + 0.5f) * 2 - 1356.0f) / 1128.0f * TEXT_PICTURE_W, (((float)y + 0.5f) * 2 - 900.0f) / 360.0f * TEXT_PICTURE_H,
               c, &clear);
    const uint32_t want = pic_word(4 + pic_index(31, 90));
    EXPECT(!clear && c[3] == 1.0f && (uint32_t)(c[0] * 255.0f + 0.5f) == (want & 255u) && (uint32_t)(c[2] * 255.0f + 0.5f) == (want >> 16 & 255u));
    tg_frame(&d, 3840, 2160);
}

/* --- the settings page's QR code: its picture (tq_picture) and its panel (ti_compose with qr) --- */
static uint32_t qr_pic[TEXT_PICTURE_BYTES / 4];

static uint32_t qr_texel(uint32_t x, uint32_t y, uint32_t n)
{
    const uint32_t i = y * n + x;
    return qr_pic[260 + i / 4] >> ((i & 3u) * 8u) & 255u; /* as the pass: PIC_INDEX 260 */
}

static uint32_t find_row(const char *what)
{
    for (uint32_t r = 0; r < TEXT_ROWS; r++)
        if (row_has(r, what))
            return r;
    return TEXT_ROWS;
}

static void qr_tests(void)
{
    static const char *const texts[4] = { "FGNG", "http://10.0.0.2:8111/?k=000000", "http://192.168.1.100:8111/?k=482913",
                                          "a text of seventy-eight bytes, which is the most that version 4 holds at L...." };
    for (uint32_t t = 0; t < 4; t++) {
        uint8_t bits[NG_QR_BITS];
        const uint32_t side = ng_qr_encode(texts[t], (unsigned)strlen(texts[t]), bits);
        EXPECT(side == 21u + 4u * t);
        memset(qr_pic, 0xa5, sizeof qr_pic);
        const uint32_t n = (side + 8u) * 4u, bytes = tq_picture(bits, side, qr_pic, sizeof qr_pic);
        EXPECT(bytes == 16u + 1024u + n * n && bytes <= TEXT_PICTURE_BYTES && bytes % 4u == 0);
        EXPECT(qr_pic[0] == TEXT_PICTURE_MAGIC && qr_pic[1] == (n | n << 16) &&
               qr_pic[2] == TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS && qr_pic[3] == 0);
        EXPECT(qr_pic[4] == 0 && qr_pic[5] == 0 && qr_pic[4 + TEXT_QR_LIGHT] == 0xffffffffu && qr_pic[4 + TEXT_QR_DARK] == 0xff000000u);
        /* the card's colours after them (multiplied by their alpha), each ink in 32 steps; nothing after the last */
        EXPECT(qr_pic[4 + TEXT_CARD_PAL + TEXT_CARD_LEVELS - 1u] == 0xfff2eae8u && /* the title, full */
               qr_pic[4 + TEXT_CARD_PAL + TEXT_CARD_INK_ADDR * TEXT_CARD_LEVELS + TEXT_CARD_LEVELS - 1u] == 0xffffffffu &&
               qr_pic[4 + TEXT_CARD_PAL + TEXT_CARD_INK_LABEL * TEXT_CARD_LEVELS + TEXT_CARD_LEVELS - 1u] == 0xffb29c96u &&
               qr_pic[4 + TEXT_CARD_PAL + TEXT_CARD_INK_KEY * TEXT_CARD_LEVELS + 15u] == 0x80808080u && /* half */
               qr_pic[4 + TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS] == 0 && qr_pic[4 + 255] == 0);
        EXPECT(qr_pic[bytes / 4] == 0xa5a5a5a5u); /* nothing past its end */
        uint32_t bad = 0, dark = 0;
        for (uint32_t y = 0; y < n; y++)
            for (uint32_t x = 0; x < n; x++) {
                const uint32_t mx = x / 4u, my = y / 4u, i = qr_texel(x, y, n);
                const int in = mx >= 4u && mx < side + 4u && my >= 4u && my < side + 4u;
                const uint32_t want = in && ng_qr_dark(bits, side, mx - 4u, my - 4u) ? TEXT_QR_DARK : TEXT_QR_LIGHT;
                bad += i != want, dark += i == TEXT_QR_DARK;
            }
        EXPECT(bad == 0 && dark > n * n / 8u); /* no texel that draws nothing (0, 1); the finders alone are dark enough */
        EXPECT(qr_texel(16, 16, n) == TEXT_QR_DARK && qr_texel(15, 16, n) == TEXT_QR_LIGHT && qr_texel(20, 20, n) == TEXT_QR_LIGHT &&
               qr_texel(24, 24, n) == TEXT_QR_DARK); /* the top left finder: its ring, the light ring inside, its middle */
        EXPECT(tq_picture(bits, side, qr_pic, bytes - 4u) == 0);
    }
    uint8_t none[NG_QR_BITS] = { 0 };
    EXPECT(tq_picture(none, 0, qr_pic, sizeof qr_pic) == 0 && tq_picture(none, 22, qr_pic, sizeof qr_pic) == 0 &&
           tq_picture(none, 37, qr_pic, sizeof qr_pic) == 0);

    /* the card: small, in the bottom right corner (clear of a row's description above and of the game's button hints
     * under it), no line around it; the title's picture, the code, the lines' picture, top to bottom, all centred */
    struct text_view v;
    static const uint32_t sizes[3][2] = { { 3840, 2160 }, { 2560, 1440 }, { 1920, 1080 } };
    for (uint32_t i = 0; i < 3; i++) {
        tg_frame(&d, sizes[i][0], sizes[i][1]);
        view_base(&v);
        v.level = 0, v.qr = 2, v.qr_addr = "192.168.1.100:8111", v.qr_code = "482913";
        EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && d.grid.head.pic_pal == PAL_QR);
        const struct text_box_words *b = &d.grid.head.box[0];
        EXPECT(b->border_w == 0 && (b->radius & 0xffffu) >= 8u && (b->c0 >> 24) >= 200u && (b->c1 >> 24) >= 200u);
        const struct text_part_words *tp = &d.grid.head.part[0], *lp = &d.grid.head.part[1];
        EXPECT(tp->at == (TEXT_CARD_AT | PAL_QR << 24) && tp->size == (TEXT_CARD_W | TEXT_CARD_TITLE_H << 16));
        EXPECT(lp->at == (TEXT_CARD_LINES_AT | PAL_QR << 24) && lp->size == (TEXT_CARD_W | TEXT_CARD_LINES_H << 16));
        const uint32_t bx0 = b->a & 0xffffu, by0 = b->a >> 16, bx1 = b->z & 0xffffu, by1 = b->z >> 16;
        const uint32_t px0 = d.grid.head.pic_a & 0xffffu, py0 = d.grid.head.pic_a >> 16, px1 = d.grid.head.pic_z & 0xffffu,
                       py1 = d.grid.head.pic_z >> 16;
        const uint32_t tx0 = tp->a & 0xffffu, ty0 = tp->a >> 16, tx1 = tp->z & 0xffffu, ty1 = tp->z >> 16;
        const uint32_t lx0 = lp->a & 0xffffu, ly0 = lp->a >> 16, lx1 = lp->z & 0xffffu, ly1 = lp->z >> 16;
        /* at 4K and 1080p (both laid out at 4K): its place, a picture's texel a layout texel */
        if (d.layout_h == 2160)
            EXPECT(bx0 == 3236 && by0 == 1330 && bx1 == 3700 && by1 == 1920 && tx0 == 3260 && ty0 == 1350 && tx1 == 3676 &&
                   ty1 == 1398 && px0 == 3276 && py0 == 1410 && px1 == 3660 && py1 == 1794 && lx0 == 3260 && ly0 == 1806 &&
                   lx1 == 3676 && ly1 == 1902);
        /* even, so a 1080p frame starts and ends each on a texel's edge */
        EXPECT(((bx0 | by0 | bx1 | by1 | px0 | py0 | px1 | py1 | tx0 | ty0 | tx1 | ty1 | lx0 | ly0 | lx1 | ly1) & 1u) == 0);
        /* the parts keep their pictures' shape (to a texel); the code a square, 18 % of the frame's height, about */
        EXPECT((tx1 - tx0) * TEXT_CARD_TITLE_H + TEXT_CARD_W >= (ty1 - ty0) * TEXT_CARD_W &&
               (tx1 - tx0) * TEXT_CARD_TITLE_H <= (ty1 - ty0) * TEXT_CARD_W + TEXT_CARD_W);
        EXPECT((lx1 - lx0) * TEXT_CARD_LINES_H + TEXT_CARD_W >= (ly1 - ly0) * TEXT_CARD_W &&
               (lx1 - lx0) * TEXT_CARD_LINES_H <= (ly1 - ly0) * TEXT_CARD_W + TEXT_CARD_W);
        EXPECT(px1 - px0 == py1 - py0 && (px1 - px0) * 5u < d.layout_h && (px1 - px0) * 6u > d.layout_h);
        /* the corner: its right side at 96 %, its foot at 89 % of the frame (the hints start near 94 %); its top below a
         * row's description (36 %), its left side right of 3/4 */
        EXPECT(bx1 <= d.layout_w * 97u / 100u && bx1 >= d.layout_w * 95u / 100u && by1 <= d.layout_h * 9u / 10u &&
               by1 >= d.layout_h * 85u / 100u);
        EXPECT(by0 >= d.layout_h * 36u / 100u && bx0 >= d.layout_w * 75u / 100u);
        /* inside it with room, in order: the title, the code, the lines; the code and the parts centred on it */
        EXPECT(tx0 > bx0 && tx1 < bx1 && px0 > bx0 && px1 < bx1 && lx0 == tx0 && lx1 == tx1);
        EXPECT(ty0 > by0 && ty1 < py0 && py1 < ly0 && ly1 < by1);
        EXPECT(tx0 + tx1 == bx0 + bx1 && px0 + px1 + 4u >= bx0 + bx1 && px0 + px1 <= bx0 + bx1 + 4u);
        /* nothing in the grid's cells */
        uint32_t lines = 0;
        for (uint32_t r = 0; r < TEXT_ROWS; r++)
            lines += row_text(r)[0] != 0;
        EXPECT(lines == 0);
    }
    /* the text card (10-bit frames, which have no picture pass; or a card that could not be made): the three lines in
     * the grid, centred on a card with no line around it, in the same corner */
    for (uint32_t i = 0; i < 3; i++) {
        tg_frame(&d, sizes[i][0], sizes[i][1]);
        view_base(&v);
        v.level = 0, v.qr = 1, v.qr_addr = "10.0.0.2:8111", v.qr_code = "000000";
        EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && d.grid.head.pic_z == 0 && d.grid.head.part[0].z == 0 &&
               d.grid.head.part[1].z == 0 && d.grid.head.box[0].border_w == 0);
        const struct text_box_words *b = &d.grid.head.box[0];
        const uint32_t bx0 = b->a & 0xffffu, by0 = b->a >> 16, bx1 = b->z & 0xffffu, by1 = b->z >> 16;
        const uint32_t t1 = find_row("SETTINGS ON YOUR PHONE");
        EXPECT(t1 < TEXT_ROWS && row_has(t1 + 1, "10.0.0.2:8111") && row_has(t1 + 2, "KEY 000000") &&
               t1 * TEXT_CELL_H == by0 + TEXT_CELL_H && (t1 + 4u) * TEXT_CELL_H == by1);
        EXPECT(colour_of(t1, "SETTINGS") == PAL_VALUE && colour_of(t1 + 1, "10.0.0.2") == PAL_VALUE &&
               colour_of(t1 + 2, "KEY") == PAL_LABEL && colour_of(t1 + 2, "000000") == PAL_VALUE);
        EXPECT(bx1 <= d.layout_w * 97u / 100u && bx1 >= d.layout_w * 95u / 100u && by1 <= d.layout_h * 9u / 10u &&
               by1 + TEXT_CELL_H > d.layout_h * 9u / 10u && by0 >= d.layout_h * 36u / 100u);
        uint32_t lines = 0;
        for (uint32_t r = 0; r < TEXT_ROWS; r++) {
            const char *t = row_text(r);
            uint32_t first = 0, last = (uint32_t)strlen(t);
            while (t[first] == ' ')
                first++;
            if (first == last)
                continue;
            lines++;
            EXPECT(r >= t1 && r <= t1 + 2u && first * TEXT_CELL_W >= bx0 + TEXT_CELL_W && last * TEXT_CELL_W + TEXT_CELL_W <= bx1);
            const uint32_t l = first * TEXT_CELL_W, rr = last * TEXT_CELL_W;
            EXPECT((l + rr) / 2u + TEXT_CELL_W >= (bx0 + bx1) / 2u && (l + rr) / 2u <= (bx0 + bx1) / 2u + TEXT_CELL_W);
        }
        EXPECT(lines == 3);
    }
    /* the longest address: inside the frame */
    tg_frame(&d, 2560, 1440);
    view_base(&v);
    v.level = 0, v.qr = 1, v.qr_addr = "255.255.255.255:65535", v.qr_code = "999999";
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && find_row("255.255.255.255:65535") < TEXT_ROWS &&
           (d.grid.head.box[0].z & 0xffffu) <= d.layout_w);
    /* 10-bit: the same */
    tg_frame(&d, 3840, 2160);
    view_base(&v);
    v.level = 0, v.qr = 1, v.qr_addr = "10.0.0.2:8111", v.qr_code = "000000", v.hdr = 1;
    EXPECT(ti_compose(&d, &v) == 1 && find_row("KEY 000000") < TEXT_ROWS && d.grid.head.pic_z == 0);
    /* no address from the loader: a question mark, nothing is read through a null pointer */
    v.hdr = 0, v.qr_addr = 0, v.qr_code = 0;
    EXPECT(ti_compose(&d, &v) == 1 && find_row("KEY ?") < TEXT_ROWS && find_row("KEY ?") > 0 &&
           !strcmp(row_text(find_row("KEY ?") - 1u) + strspn(row_text(find_row("KEY ?") - 1u), " "), "?"));
    /* with the counter: both (the counter under the status bars, with no backing: the card's is the one box); under
     * the intro: not the card (the picture's place is the intro's) */
    view_base(&v);
    v.qr = 2, v.qr_addr = "10.0.0.2:8111", v.qr_code = "000000";
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && d.grid.head.pic_z != 0 && d.grid.head.part[0].z != 0 &&
           row_has(8, "R 30"));
    /* the game in a menu (core/text.c in_menu: its Settings menu, the pause menu, the map): the card alone, none of the
     * counter (its lines, its graph, its box), whatever fps_counter and counter_box say; nothing at all without the card */
    v.level = 3, v.counter_box = 100, v.menu = 1;
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && d.grid.head.pic_z != 0 && d.grid.head.graph_n == 0 &&
           find_row("R 30") == TEXT_ROWS && find_row("CPU") == TEXT_ROWS);
    v.qr = 0;
    EXPECT(ti_compose(&d, &v) == 0 && d.grid.head.boxes == 0 && d.grid.head.graph_n == 0);
    v.menu = 0; /* the game again: the counter again */
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 1 && row_has(8, "R 30") && find_row("CPU") < TEXT_ROWS);
    v.qr = 2, v.counter_box = 0;
    v.level = 0, v.intro = 1, v.intro_alpha = 255, v.intro_style = 0;
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 0 && d.grid.head.pic_z == 0 && d.grid.head.part[0].z == 0 &&
           d.grid.head.part[1].z == 0 && d.grid.head.logo_z != 0 && find_row("SETTINGS") == TEXT_ROWS);
    v.qr = 1;
    EXPECT(ti_compose(&d, &v) == 1 && d.grid.head.boxes == 0 && find_row("SETTINGS") == TEXT_ROWS);
    /* the mark alone stays "alone" only without the card */
    view_base(&v);
    v.level = 0, v.mark = 1;
    EXPECT(ti_compose(&d, &v) == 1 && (d.grid.head.mark_pal & TEXT_MARK_ALONE));
    v.qr = 2, v.qr_addr = "10.0.0.2:8111", v.qr_code = "000000";
    EXPECT(ti_compose(&d, &v) == 1 && !(d.grid.head.mark_pal & TEXT_MARK_ALONE) && d.grid.head.pic_z != 0);
    /* a part's words as the pass reads them; a part refused when it does not fit its words or the frame */
    tg_frame(&d, 3840, 2160);
    tg_clear(&d);
    tg_part(&d, 1, 100, 200, 516, 296, TEXT_CARD_LINES_AT, TEXT_CARD_W, TEXT_CARD_LINES_H, PAL_QR);
    EXPECT(d.grid.head.part[1].a == (100u | 200u << 16) && d.grid.head.part[1].z == (516u | 296u << 16) &&
           d.grid.head.part[1].at == (TEXT_CARD_LINES_AT | PAL_QR << 24) && d.grid.head.part[0].z == 0 && d.x1 == 516);
    tg_clear(&d);
    tg_part(&d, 2, 100, 200, 516, 296, TEXT_CARD_AT, TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    tg_part(&d, 0, 100, 200, 100, 296, TEXT_CARD_AT, TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    tg_part(&d, 0, 100, 200, 3841, 296, TEXT_CARD_AT, TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    tg_part(&d, 0, 100, 200, 516, 296, TEXT_CARD_AT + 2u, TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    tg_part(&d, 0, 100, 200, 516, 296, 1u << 24, TEXT_CARD_W, TEXT_CARD_TITLE_H, PAL_QR);
    tg_part(&d, 0, 100, 200, 516, 296, TEXT_CARD_AT, 0, TEXT_CARD_TITLE_H, PAL_QR);
    EXPECT(d.grid.head.part[0].z == 0 && d.grid.head.part[1].z == 0 && d.x1 == 0);
    tg_frame(&d, 3840, 2160);
}

/* the settings card's text (core/textgrid.c tq_card) from the glyph file (argv[4], tools/gen_card.py's): its bytes as
 * the pass reads a part (an index a texel, TEXT_CARD_W a row) */
static uint32_t card_pic[TEXT_PICTURE_BYTES / 4];
static uint8_t card_glyphs[65536] __attribute__((aligned(16)));

static uint32_t card_texel(uint32_t at, uint32_t x, uint32_t y)
{
    const uint32_t i = at + y * TEXT_CARD_W + x;
    return card_pic[i / 4u] >> ((i & 3u) * 8u) & 255u;
}

/* texels of ink `ink` (any: ~0u) in a part of h rows, and their box x0 y0 x1 y1 */
static uint32_t card_ink_box(uint32_t at, uint32_t h, uint32_t ink, uint32_t box[4])
{
    uint32_t n = 0;
    box[0] = box[1] = ~0u, box[2] = box[3] = 0;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < TEXT_CARD_W; x++) {
            const uint32_t c = card_texel(at, x, y);
            if (!c || (ink != ~0u && (c - TEXT_CARD_PAL) / TEXT_CARD_LEVELS != ink))
                continue;
            n++;
            box[0] = x < box[0] ? x : box[0], box[1] = y < box[1] ? y : box[1];
            box[2] = x + 1u > box[2] ? x + 1u : box[2], box[3] = y + 1u > box[3] ? y + 1u : box[3];
        }
    return n;
}

static void card_tests(const char *path)
{
    uint8_t *const g = card_glyphs;
    FILE *f = fopen(path, "rb");
    const uint32_t bytes = f ? (uint32_t)fread(g, 1, sizeof card_glyphs, f) : 0;
    if (f)
        fclose(f);
    EXPECT(bytes > 4096u && bytes < sizeof card_glyphs && tq_card_ok(g, bytes));
    /* not as the core reads it: refused, and tq_card writes nothing */
    uint32_t *const h = (uint32_t *)(void *)g;
    EXPECT(!tq_card_ok(g, bytes - 4u) && !tq_card_ok(g + 4, bytes - 4u) && !tq_card_ok(0, bytes) && !tq_card_ok(g, 16));
    uint32_t keep = h[0];
    h[0] ^= 1u;
    EXPECT(!tq_card_ok(g, bytes));
    h[0] = keep, keep = h[3];
    h[3] = (TEXT_CARD_W + 4u) | TEXT_CARD_TITLE_H << 16;
    EXPECT(!tq_card_ok(g, bytes));
    h[3] = keep, keep = h[1];
    h[1] = 1000u;
    EXPECT(!tq_card_ok(g, bytes));
    h[1] = keep;
    EXPECT(tq_card_ok(g, bytes));
    memset(card_pic, 0x5a, sizeof card_pic);
    h[0] ^= 1u;
    EXPECT(tq_card(g, bytes, "192.168.1.100:8111", "482913", card_pic, sizeof card_pic) == 0 && card_pic[TEXT_CARD_AT / 4u] == 0x5a5a5a5au);
    h[0] ^= 1u;
    EXPECT(tq_card(g, bytes, "10.0.0.2:8111a", "482913", card_pic, sizeof card_pic) == 0 && /* a character without a glyph */
           tq_card(g, bytes, 0, "482913", card_pic, sizeof card_pic) == 0 && tq_card(g, bytes, "", "1", card_pic, sizeof card_pic) == 0 &&
           tq_card(g, bytes, "10.0.0.2:8111", "48a913", card_pic, sizeof card_pic) == 0 &&
           tq_card(g, bytes, "10.0.0.2:8111", "482913", card_pic, TEXT_CARD_END - 4u) == 0);
    uint32_t untouched = 0;
    for (uint32_t i = 0; i < TEXT_PICTURE_BYTES / 4u; i++)
        untouched += card_pic[i] == 0x5a5a5a5au;
    EXPECT(untouched == TEXT_PICTURE_BYTES / 4u);

    memset(card_pic, 0xa5, sizeof card_pic);
    EXPECT(tq_card(g, bytes, "192.168.1.100:8111", "482913", card_pic, sizeof card_pic) == TEXT_CARD_END);
    /* nothing before its place (the code's) nor after it; each texel nothing or a card colour */
    EXPECT(card_pic[TEXT_CARD_AT / 4u - 1u] == 0xa5a5a5a5u && card_pic[TEXT_CARD_END / 4u] == 0xa5a5a5a5u);
    uint32_t bad = 0, full = 0;
    for (uint32_t i = TEXT_CARD_AT; i < TEXT_CARD_END; i++) {
        const uint32_t c = card_pic[i / 4u] >> ((i & 3u) * 8u) & 255u;
        bad += c && (c < TEXT_CARD_PAL || c >= TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS);
        full += c && (c - TEXT_CARD_PAL) % TEXT_CARD_LEVELS == TEXT_CARD_LEVELS - 1u;
    }
    EXPECT(bad == 0 && full > 1500u);
    /* the title: its ink only, centred, a texel from each edge at least */
    uint32_t b[4], a[4], kl[4], kd[4];
    const uint32_t tn = card_ink_box(TEXT_CARD_AT, TEXT_CARD_TITLE_H, ~0u, b);
    EXPECT(tn > 1500u && card_ink_box(TEXT_CARD_AT, TEXT_CARD_TITLE_H, TEXT_CARD_INK_TITLE, b) == tn);
    EXPECT(b[0] >= 8u && b[2] + 8u <= TEXT_CARD_W && b[1] >= 1u && b[3] < TEXT_CARD_TITLE_H &&
           b[0] + b[2] + 2u >= TEXT_CARD_W && b[0] + b[2] <= TEXT_CARD_W + 2u);
    /* the lines: the address above, centred; under it the word Key left of the key's digits, the two centred together */
    const uint32_t ln = card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, ~0u, b);
    EXPECT(card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_ADDR, a) > 800u &&
           card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_LABEL, kl) > 200u &&
           card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_KEY, kd) > 400u && ln > 1500u &&
           card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_TITLE, b) == 0);
    EXPECT(a[3] <= kl[1] && a[3] <= kd[1] && kl[2] + 4u <= kd[0] && a[1] >= 1u && kl[3] < TEXT_CARD_LINES_H && kd[3] < TEXT_CARD_LINES_H);
    EXPECT(a[0] + a[2] + 8u >= TEXT_CARD_W && a[0] + a[2] <= TEXT_CARD_W + 8u);
    EXPECT(kl[0] + kd[2] + 8u >= TEXT_CARD_W && kl[0] + kd[2] <= TEXT_CARD_W + 8u);
    /* the longest address and key: inside; no key: a question mark in the key's colour */
    EXPECT(tq_card(g, bytes, "255.255.255.255:65535", "999999", card_pic, sizeof card_pic) == TEXT_CARD_END);
    EXPECT(card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_ADDR, a) > 800u && a[0] >= 2u && a[2] + 2u <= TEXT_CARD_W);
    EXPECT(tq_card(g, bytes, "10.0.0.2:8111", 0, card_pic, sizeof card_pic) == TEXT_CARD_END &&
           card_ink_box(TEXT_CARD_LINES_AT, TEXT_CARD_LINES_H, TEXT_CARD_INK_KEY, kd) > 30u && kd[2] - kd[0] < 40u &&
           tq_card(g, bytes, "10.0.0.2:8111", "", card_pic, sizeof card_pic) == TEXT_CARD_END);
    /* a glyph file at an address not a multiple of 4: refused */
    memmove(g + 1, g, bytes);
    EXPECT(!tq_card_ok(g + 1, bytes) && tq_card(g + 1, bytes, "10.0.0.2:8111", "1", card_pic, sizeof card_pic) == 0);
}

int main(int argc, char **argv)
{
    grid_tests();
    compose_tests();
    hud_tests();
    qr_tests();
    banner_intro_tests();
    mark_tests();
    if (argc > 1)
        picture_tests(argv[1]);
    else
        EXPECT(!"the sunset picture's file (argv[1])");
    /* the always-up HUD boxes hud_tests checks against: as shaders/post/sharpen.comp (argv[2]) has them */
    static char text[16384];
    FILE *f = argc > 2 ? fopen(argv[2], "rb") : NULL;
    const size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = 0;
    EXPECT(strstr(text, always_hud_text) != NULL);
    {
        const float x0 = (float)always_hud[0][0], y0 = (float)always_hud[0][1], x1 = (float)always_hud[0][2], y1 = (float)always_hud[0][3];
        EXPECT(hud_post_map(x0, y0, true) && hud_post_map(x1 - 0.5f, y1 - 0.5f, true) && !hud_post_map(x0 - 0.5f, y0, true) &&
               !hud_post_map(x0, y0 - 0.5f, true) && !hud_post_map(x1, y0, true) && !hud_post_map(x0, y1, true));
        EXPECT(hud_post_map(40.0f, 1720.0f, false) && hud_post_map(719.5f, 2149.5f, false) && !hud_post_map(720.0f, 1720.0f, false) &&
               !hud_post_map(40.0f, 1719.5f, false) && !hud_post_map(39.5f, 1720.0f, false) && !hud_post_map(40.0f, 2150.0f, false));
    }
    /* the status bars' bottom the counter is put under: core/textinfo.c's HUD_BARS_Y1 (argv[3]) is hud_box's */
    static char info[65536];
    f = argc > 3 ? fopen(argv[3], "rb") : NULL;
    const size_t m = f ? fread(info, 1, sizeof info - 1, f) : 0;
    if (f)
        fclose(f);
    info[m] = 0;
    const char *bars_y1 = strstr(info, "#define HUD_BARS_Y1 ");
    EXPECT(bars_y1 && strtoul(bars_y1 + 20, NULL, 10) == (unsigned long)hud_box(1u, 3u, false, false));
    if (argc > 4)
        card_tests(argv[4]);
    else
        EXPECT(!"the settings card's glyph file (argv[4])");
    if (fails) {
        printf("text_test: %d failed\n", fails);
        return 1;
    }
    printf("ok text_test\n");
    return 0;
}
