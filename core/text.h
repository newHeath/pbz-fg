/* text.h - the parts of the text layer that need nothing of the game: the draft of a frame's grid and the choice of
 * the GPU's grid (core/textgrid.c), what is shown and the intro's and the banner's clocks (core/textinfo.c).
 * core/text.c puts them on the GPU. The PC test builds the two files alone (tests/host/text_test.c).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NG_CORE_TEXT_H
#define NG_CORE_TEXT_H

#include <stdint.h>

#include "../common/ng_qr.h"
#include "../common/ng_stats.h"

#define TEXT_COLS       192u
#define TEXT_ROWS       68u
#define TEXT_CELL_W     20u     /* layout texels */
#define TEXT_CELL_H     32u
#define TEXT_BOXES      16u
#define TEXT_BARS       120u    /* frames of the game in the graph */
#define TEXT_SHADOW     3u      /* shaders/text/text.comp SHADOW */
#define TEXT_GLYPH_BYTES 15360u /* tools/gen_font.py: 96 glyphs of 40 words */
#define TEXT_LOGO_W     236u    /* NG's mark after them, FGNG: a distance field of a byte a texel (tools/gen_font.py) */
#define TEXT_LOGO_H     72u
#define TEXT_LOGO_PAD   4u      /* field texels left of and above the letters */
#define TEXT_LOGO_INK   64u     /* the letters' height in field texels */
#define TEXT_FONT_BYTES (TEXT_GLYPH_BYTES + TEXT_LOGO_W * TEXT_LOGO_H) /* the whole file, binding 3 */
/* the intro's sunset look (intro_style 1): tools/gen_sunset.py's picture, binding 5 of the 8-bit pass. A head of 4
 * words (TEXT_PICTURE_MAGIC, width | height << 16, the colours in use, 0), 256 colours RGBA8 multiplied by their
 * alpha, then an index a texel, a byte each. Index 0 and 1 draw nothing; 0 also means nothing drawn within 3 texels:
 * the intro measures the game's black screen there only. A picture texel is half a layout texel at 4K (1:1 on a 1080p
 * frame); its letters stand as high as the outline's in the intro (TEXT_LOGO_INK of TEXT_LOGO_H) */
#define TEXT_PICTURE_MAGIC 0x3150474Eu /* "NGP1" */
#define TEXT_PICTURE_W     564u
#define TEXT_PICTURE_H     180u
#define TEXT_PICTURE_BYTES (16u + 1024u + TEXT_PICTURE_W * TEXT_PICTURE_H)
/* the settings page's QR code (the setting web_qr, common/ng_webqr.h): a picture as the sunset's, in the sunset's
 * place once the intro is over (the 8-bit pass's binding 5 reads either), made by tq_picture from the code's
 * modules: TEXT_QR_QUIET light modules around the code (the standard's quiet zone), TEXT_QR_SCALE texels a module (the
 * pass reads the picture bilinear: a module's edge is soft over one texel, a quarter of a module) */
#define TEXT_QR_QUIET   4u
#define TEXT_QR_SCALE   4u
#define TEXT_QR_MAX     ((NG_QR_MAX_SIDE + 2u * TEXT_QR_QUIET) * TEXT_QR_SCALE) /* texels a side */
#define TEXT_QR_LIGHT   2u      /* the picture's colours: 0 and 1 draw nothing (the intro measures the frame there) */
#define TEXT_QR_DARK    3u
#define TEXT_QR_FRAMES  32u     /* frames without a picture laid out before the picture's place gets other bytes */
/* Beside the Settings menu the loader finds open (common/ng_webqr.h menu), the game's menus are a game that draws no
 * world: its upscaler was not called for this many frames of the game in a row (the pause menu, the map, a loading
 * screen; core/scene.c calls two such frames stale, more here so that no single late frame of the world puts the card
 * over the game or takes the counter away). The first frame with a call takes the card away and brings the counter
 * back (core/text.c in_menu) */
#define TEXT_QR_IDLE    6u
_Static_assert(16u + 1024u + TEXT_QR_MAX * TEXT_QR_MAX <= TEXT_PICTURE_BYTES, "a QR code's picture fits the sunset's place");
/* The card's text (core/textinfo.c qr_card): two pictures in the same place after the QR code's largest, each an index a
 * texel into the code's palette (tq_card): the title, and the address over the page's key. Their texels are drawn one
 * to one in layout texels (a pixel of a 4K frame; a 1080p frame averages two by two), from the glyphs of a real
 * typeface (assets/card_glyphs.bin, tools/gen_card.py: Ubuntu Sans, mixed case, antialiased), carried in the core */
#define TEXT_CARD_MAGIC    0x3143474Eu /* "NGC1": the glyph file's head (tools/gen_card.py) */
#define TEXT_CARD_TITLE    0x100u      /* its two strings; the other items are characters */
#define TEXT_CARD_KEY      0x101u
#define TEXT_CARD_W        416u        /* both pictures' width: a multiple of 4 (a word a write) */
#define TEXT_CARD_TITLE_H  48u
#define TEXT_CARD_LINES_H  96u
#define TEXT_CARD_AT       (16u + 1024u + TEXT_QR_MAX * TEXT_QR_MAX) /* the title's texels in the place, bytes */
#define TEXT_CARD_LINES_AT (TEXT_CARD_AT + TEXT_CARD_W * TEXT_CARD_TITLE_H)
#define TEXT_CARD_END      (TEXT_CARD_LINES_AT + TEXT_CARD_W * TEXT_CARD_LINES_H)
#define TEXT_CARD_LEVELS   32u         /* coverage steps of a colour in the palette */
#define TEXT_CARD_PAL      (TEXT_QR_DARK + 1u) /* the first: colour c, coverage step s (1..32) at this + c * 32 + s - 1 */
enum { TEXT_CARD_INK_TITLE, TEXT_CARD_INK_ADDR, TEXT_CARD_INK_LABEL, TEXT_CARD_INK_KEY, TEXT_CARD_INKS };
_Static_assert(TEXT_CARD_AT % 4u == 0 && TEXT_CARD_LINES_AT % 4u == 0 && TEXT_CARD_W % 4u == 0 && TEXT_CARD_END <= TEXT_PICTURE_BYTES &&
                   TEXT_CARD_PAL + TEXT_CARD_INKS * TEXT_CARD_LEVELS <= 256u,
               "the card's pictures and colours fit the picture's place");
#define TEXT_PARTS 2u /* pictures beside the picture (shaders/text/text.comp PARTS_AT): the card's text */
#define TEXT_MIN_W      1920u   /* frames narrower get no text */

/* the probes for the game's VI (core/textinfo.c ti_mark, shaders/text/text.comp mark_probe): each reads one texel, a
 * stroke probe the most pink of 2 x reach + 1 texels down a column */
#define TEXT_PROBES      14u
#define TEXT_PROBE_PANEL 0u /* the panel's colour */
#define TEXT_PROBE_PINK  1u /* the VI's pink */
#define TEXT_PROBE_COVER 3u /* the panel's colour, and the cover's colour is their mean */
/* in mark_pal: the grid holds nothing but the mark (core/textinfo.c ti_compose). When the probes did not pass, the pass
 * then leaves every group at once, before it reads the frame */
#define TEXT_MARK_ALONE  (1u << 24)
/* what each target's pass leaves in its 16 bytes of binding 4 (core/text.c reads them back when the frame is done) */
enum {
    TEXT_SEEN_BLACK,  /* texels sampled under the intro's logo that were black */
    TEXT_SEEN_LIT,    /* ... that were not black: the samples are the two together */
    TEXT_SEEN_PROBES, /* the probes for the VI that passed: all of them = the mark was drawn */
    TEXT_SEEN_COVER   /* the sum of the cover probes' colours, 10 bits each: red | green << 10 | blue << 20 */
};

/* the grid as shaders/text/text.comp reads it */
struct text_box_words {
    uint32_t a, z, c0, c1, radius, border, border_w, unused;
};
/* a picture beside the picture (the card's text): its box (layout texels, x1 y1 outside; z 0 = none), where its texels
 * start in binding 5 (bytes, a multiple of 4) | the palette index whose alpha fades it << 24, and its width | height << 16
 * in texels (drawn over the box, bilinear; one to one when the box is that size) */
struct text_part_words {
    uint32_t a, z, at, size;
};
struct text_head {
    uint32_t origin, size, shift, boxes; /* frame texels; shift 1: a frame texel is two layout texels */
    uint32_t palette[16];
    uint32_t graph_a, graph_z, graph_n, graph_pal; /* layout texels; bars in use; palette indexes, 4 bits each */
    uint32_t graph_line[3];
    uint32_t unused[5];
    struct text_box_words box[TEXT_BOXES];
    uint16_t bar[TEXT_BARS]; /* height | kind << 12 */
    uint32_t logo_a, logo_z;  /* the intro's logo: layout texels, x1 y1 outside; logo_z 0 = none */
    uint32_t logo_pal;        /* palette index of its outline */
    /* the mark in place of the game's VI (core/textinfo.c ti_mark): drawn only where the pass's probes found the VI */
    uint32_t mark_a, mark_z;  /* the box covered with the panel's colour: layout texels, x1 y1 outside; mark_z 0 = none */
    uint32_t mark_fa, mark_fz; /* the field's box (the letters at TEXT_LOGO_PAD in it): layout texels */
    uint32_t mark_pal;        /* palette index of its outline | probes << 8 | probes that give the cover's colour << 16
                               * | TEXT_MARK_ALONE */
    uint32_t probe[TEXT_PROBES]; /* frame texels: x | y << 13 | kind << 26 | reach << 28 (TEXT_PROBE_*) */
    /* the intro's logo as the sunset picture (intro_style 1), in place of logo_a .. logo_pal: layout texels, x1 y1
     * outside; pic_z 0 = none. pic_pal: the palette index whose alpha fades it */
    uint32_t pic_a, pic_z, pic_pal;
    struct text_part_words part[TEXT_PARTS];
    uint32_t unused2[33 - 5 - TEXT_PROBES - 3 - 4 * TEXT_PARTS];
};
_Static_assert(sizeof(struct text_head) == 1024, "the cells start at word 256 (shaders/text/text.comp)");
_Static_assert(__builtin_offsetof(struct text_head, logo_a) == 220 * 4 && __builtin_offsetof(struct text_head, mark_a) == 223 * 4 &&
                   __builtin_offsetof(struct text_head, probe) == 228 * 4 && __builtin_offsetof(struct text_head, pic_a) == 242 * 4 &&
                   __builtin_offsetof(struct text_head, part) == 245 * 4,
               "the words shaders/text/text.comp reads: LOGO_AT, MARK_AT, PROBES_AT, PICTURE_AT, PARTS_AT");
struct text_grid {
    struct text_head head;
    uint16_t cells[TEXT_COLS * TEXT_ROWS]; /* code | shadow 0x80 | palette << 8 */
};

/* the palette. PAL_QR: opaque, for the QR code's picture (its alpha is the picture's fade) */
enum { PAL_NONE, PAL_VALUE, PAL_LABEL, PAL_CYAN, PAL_AMBER, PAL_RED, PAL_PINK, PAL_GREEN, PAL_LINE,
       PAL_LOGO, PAL_MARK, PAL_QR, PAL_INTRO_WARN, PAL_BANNER_TITLE, PAL_BANNER_TEXT, PAL_BANNER_WARN };

/* this frame's grid, filled on the CPU */
struct text_draft {
    struct text_grid grid;
    uint32_t x0, y0, x1, y1;        /* layout texels with anything, x1 y1 outside; x1 = 0: nothing */
    uint32_t rows_lo, rows_hi;      /* rows with cells in them */
    uint32_t layout_w, layout_h;    /* the frame in layout texels */
};

/* the frame's size: 0 = too small for text. Then tg_clear */
int tg_frame(struct text_draft *d, uint32_t shown_w, uint32_t shown_h);
void tg_clear(struct text_draft *d);
void tg_palette(struct text_draft *d, uint32_t index, uint32_t rgba);
/* a string from cell (col, row) in palette colour `colour`, with a shadow or not; returns the cell after it.
 * Lower case is drawn as capitals */
uint32_t tg_put(struct text_draft *d, uint32_t col, uint32_t row, const char *s, uint32_t colour, uint32_t shadow);
uint32_t tg_len(const char *s);
/* a box in layout texels: c0 to c1 (RGBA8) top to bottom, or left to right, rounded, with a border */
void tg_box(struct text_draft *d, int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t c0, uint32_t c1, uint32_t radius,
            uint32_t along_x, uint32_t border, uint32_t border_w);
/* the intro's logo (the font file's field, as an outline) over the box x0 y0 to x1 y1 in layout texels, its colour a
 * palette index */
void tg_logo(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour);
/* the intro's logo as the sunset picture (binding 5) over the box x0 y0 to x1 y1, faded by the alpha of palette index
 * `colour` */
void tg_picture(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t colour);
/* A QR code's picture for binding 5, from its modules (common/ng_qr.h ng_qr_encode: `side` a side): the head, the
 * colours (light, dark, both opaque) and an index a texel, written word by word from the first, each word once (out
 * may be the GPU's memory). Returns the bytes written, a multiple of 4, or 0 when side is no code's or cap is too
 * small */
uint32_t tq_picture(const uint8_t *bits, uint32_t side, volatile uint32_t *out, uint32_t cap);
/* a picture beside the picture (binding 5's texels from byte `at`, width w, height h) over the box x0 y0 to x1 y1,
 * faded by the alpha of palette index `colour`; `slot` < TEXT_PARTS */
void tg_part(struct text_draft *d, uint32_t slot, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t at, uint32_t w,
             uint32_t h, uint32_t colour);
/* the glyph file (tools/gen_card.py) is one the card can use: its head and every item in it. 1 = yes */
int tq_card_ok(const uint8_t *glyphs, uint32_t bytes);
/* the card's two pictures into the place of tq_picture's (out its first word): the title at TEXT_CARD_AT, the address
 * (for example 192.168.1.20:8111) over "Key" and the page's key at TEXT_CARD_LINES_AT, each line centred, in the
 * colours of tq_picture's palette; written word by word, each word once. Returns TEXT_CARD_END, or 0 when cap is too
 * small, the file not one tq_card_ok takes, a line too wide or a character without a glyph (nothing is written then) */
uint32_t tq_card(const uint8_t *glyphs, uint32_t bytes, const char *addr, const char *key, volatile uint32_t *out, uint32_t cap);
/* the mark in place of the game's VI: the cover's box and the field's box (layout texels, x0 y0 x1 y1), its colour (a
 * palette index), the probes (count of them, the first `cover` of TEXT_PROBE_COVER kind counted as such by the caller) */
void tg_mark(struct text_draft *d, const uint32_t box[4], const uint32_t field[4], uint32_t colour, const uint32_t *probe,
             uint32_t count, uint32_t cover);
/* the graph's place and its lines; its bars by tg_bar, oldest first */
void tg_graph(struct text_draft *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t pal, const uint32_t line[3]);
void tg_bar(struct text_draft *d, uint32_t height, uint32_t kind);
/* the part of the frame the pass covers (head origin and size), in frame texels */
void tg_finish(struct text_draft *d, uint32_t shown_w, uint32_t shown_h);
uint64_t tg_sum(const struct text_draft *d);

/* the two grids in NG's GPU block: the frames in flight keep the one they were given. size: the part of the frame
 * each covers (its head's size): a pass is dispatched over the size of the grid it reads, not the draft's */
struct text_up {
    uint32_t now, ok[2], seq[2];
    uint64_t sum[2];
    uint32_t size[2];
};
/* the grid this frame reads, from the draft's sum and size and the end marker the GPU wrote last; *copy = 1: the
 * draft must go into it first. 2 = none (never after the first frame) */
uint32_t tg_pick(struct text_up *u, uint64_t sum, uint32_t size, uint32_t marker, int *copy);

/* --- what is shown (core/textinfo.c) --- */

/* the frame times of the game, in hundredths of a ms, oldest first */
struct ti_times {
    uint16_t t[TEXT_BARS];
    uint32_t n, next;
    uint64_t last;
};
void ti_time(struct ti_times *t, uint64_t ticks, uint64_t tsc_hz);
uint32_t ti_time_at(const struct ti_times *t, uint32_t i); /* i = 0 the oldest */
/* the usual frame time (the most common 0.5 ms step), the longest, how many over 1.5 x usual, the mean of the last 30 */
struct ti_times_sum {
    uint32_t usual, max, spikes, mean, n;
};
void ti_times_sum(const struct ti_times *t, struct ti_times_sum *out);

enum { TI_GEN_MIX, TI_GEN_MOTION, TI_GEN_FSR3, TI_GEN_OFF }; /* the first three: core.h's GEN_* */
enum { TI_INTRO_WAIT, TI_INTRO_LOOK, TI_INTRO_SHOW, TI_INTRO_FADE, TI_INTRO_DONE };

struct text_view {
    uint32_t level;           /* the setting fps_counter: 0 nothing, 1 the rates, 2 the stats, 3 the stats and the graph */
    uint32_t counter_box;     /* the setting counter_box: the box behind those lines, its opacity in percent; 0 = none */
    int32_t fps[3];           /* R G T; -1 = not known */
    uint32_t gen;             /* TI_GEN_* this frame */
    uint32_t render_w, render_h, shown_w, shown_h; /* render 0 = not known */
    int32_t lag_ms;           /* -1 = not known */
    const struct ng_stats *stats; /* 0 = none */
    const struct ti_times *times;
    uint32_t slot;            /* the display's frame, hundredths of a ms; 0 = not known */
    const char *version;      /* 0 = not known */
    uint32_t mode, generator, hdr; /* the settings mode and generator; 1 = 10-bit output */
    uint32_t banner, banner_alpha; /* enum ng_text_banner, 0..255 */
    uint32_t intro;           /* 1 = the intro's logo is laid out (its alpha may be 0: the picture under it is measured) */
    uint32_t intro_alpha;     /* 0..255 */
    uint32_t intro_style;     /* 1 = the logo as the sunset picture (intro_style; 8-bit frames, the picture loaded) */
    uint32_t running;         /* 1 = the stage shows added frames, 0 = it is paused */
    uint32_t patches_on, patches_refused, xml_on, xml_refused;
    uint32_t refusal;         /* the first refusal now (enum ng_text_banner), for the intro's last line; 0 = none */
    uint32_t mark;            /* 1 = look for the game's VI and put NG's mark in its place (pause_mark; 8-bit frames) */
    uint32_t qr;              /* the settings card (web_qr): 0 = none; 1 = the text card, the address and the page's
                               * key in the grid's capitals; 2 = the card as pictures, the QR code and its text in a
                               * real typeface (NG's picture place holds them: core/textgrid.c tq_card, 8-bit frames) */
    const char *qr_addr;      /* for example 192.168.1.20:8111; with qr */
    const char *qr_code;      /* the page's key, 6 digits; with qr */
    uint32_t menu;            /* 1 = the game is in a menu (core/text.c in_menu, the card's own decision: its
                               * Settings menu, or no world drawn): no counter there, whatever level says */
};
/* the draft for this frame; 0 = nothing to draw */
int ti_compose(struct text_draft *d, const struct text_view *v);
const char *ti_mode_text(uint32_t mode);
const char *ti_banner_text(uint32_t banner);

/* the intro: the logo in the middle of the screen on the black that follows the game's loading screens (its own logo
 * movie skipped or not). From the first frame the layer may draw in, the logo is laid out unseen (alpha 0) and the
 * pass measures the game's picture under it (ti_picture). Black counts only after the game's own picture was measured
 * at least once: the game's black screen at its start, before any picture, keeps it looking, unseen. After a picture,
 * TI_LIT_RUNS measurements of black in a row (a dip to black between two pictures is not the black after them): the
 * logo fades in over TI_FADE_IN_MS. The world running ends it before it is shown (TI_WORLD_CALLS calls of the upscaler
 * seen before the first look, or the upscaler in each frame for TI_WORLD_MS while it looks); so does TI_LOOK_PICTURE_MS from the first look with pictures that never gave way to black, or with only black
 * and never a picture; or no measurement at all within TI_LOOK_MS: no intro. Shown, it stays TI_INTRO_MIN_MS at least,
 * then until the game's own picture is under it TI_LIT_RUNS measurements in a row or the world runs (the upscaler in
 * each frame for TI_WORLD_MS); or until TI_INTRO_MS passed. Then it fades out over TI_FADE_MS.
 * Without the upscaler's hook NG cannot see the world: the intro ends after TI_INTRO_BLIND_MS (the banner saying so
 * follows it) */
#define TI_INTRO_MS       120000u
#define TI_INTRO_BLIND_MS 10000u
#define TI_INTRO_MIN_MS   5000u /* the owner: longer than 2 s; the world does not cut it short either */
#define TI_LOOK_MS        1000u
#define TI_LOOK_PICTURE_MS 90000u /* seen on the console: about 0.8 s of black at the game's start, then its loading screens for many seconds, the black after them */
#define TI_LIT_RUNS       3u
#define TI_WORLD_MS       1500u
#define TI_FADE_IN_MS     600u
#define TI_FADE_MS        800u
#define TI_WORLD_CALLS    60u
struct ti_intro {
    uint32_t state, t0, shown_at, fade_at, from, world_at, miss, lit_run;
    uint32_t pictures; /* measurements of the game's own picture while it looked, before the logo was shown */
    uint32_t black_run; /* measurements of black in a row while it looked (before any picture: all of them) */
    uint32_t end;      /* enum ng_intro_end (common/ng_text.h) */
    uint32_t shown_ms; /* the logo was up this long before its fade; 0 = never */
    uint32_t black_ms; /* from the first frame the layer could draw to the first measurement of the game's own picture
                        * while the logo was up: when the black it came on ended; 0 = none seen */
};
/* the pass's measurement (core/text.c): of `samples` texels under the logo where it draws nothing (clear of its
 * outline), `lit` were not black. 1 = the game's own picture, 0 = black, -1 = nothing measured */
int ti_picture(uint32_t samples, uint32_t lit);
/* the pass's counts of one frame (TEXT_SEEN_BLACK and TEXT_SEEN_LIT of each target, added up) as a measurement:
 * *samples and *per_mille (texels not black, per 1000) set; returns ti_picture */
int ti_seen(uint32_t black, uint32_t lit, uint32_t *samples, uint32_t *per_mille);
/* the mark's place for a frame of shown_w x shown_h (the game's VI scales with the output's height), into the draft */
void ti_mark(struct text_draft *d, uint32_t shown_w, uint32_t shown_h);
/* once a frame of the game. ms: a millisecond clock; can_draw: the layer may draw this frame; calls: the upscaler's
 * calls since the frame before; total: all its calls so far; on: the setting intro; hooked: the upscaler's hook is
 * in (calls and total mean something); picture: ti_picture of a frame drawn with the logo laid out, -1 = none new.
 * Returns the alpha, 0..255; the logo is laid out in TI_INTRO_LOOK, TI_INTRO_SHOW and TI_INTRO_FADE */
uint32_t ti_intro_step(struct ti_intro *s, uint32_t ms, int can_draw, uint32_t calls, uint64_t total, int on, int hooked,
                       int picture);
/* the intro will not be shown (end: enum ng_intro_end): only while it waits for its first frame, before it looked */
void ti_intro_skip(struct ti_intro *s, uint32_t end);

/* the banner: each reason once, START after the intro (stage-ending reasons at once), TI_BANNER_MS each (refusals
 * TI_REFUSAL_MS), the last TI_BANNER_FADE_MS fading */
#define TI_BANNER_MS      6000u
#define TI_REFUSAL_MS     10000u
#define TI_BANNER_FADE_MS 500u
struct ti_banner {
    uint32_t done, now, since;
};
/* want: a bit for each reason true now; intro: 1 while the intro is up. Returns the reason on screen (0 none) and its
 * alpha in *alpha */
uint32_t ti_banner_step(struct ti_banner *b, uint32_t ms, uint32_t want, int intro, uint32_t *alpha);

#endif
