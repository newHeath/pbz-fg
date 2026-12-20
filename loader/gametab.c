/* gametab.c - see gametab.h. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game keeps FGNG's rows in its own Settings menu; it never saves their values. So the loader writes each row's
 * value from settings.txt before the menu can open, reads the rows twice a second while it stays, and keeps
 * settings.txt (every line it does not change stays as it is) and the core's settings in step with them.
 *
 * A row's word counts as the player's change only once the game has built FGNG's page and has not built it again
 * since the last look: before that, and right after each build, the loader writes the settings into every row that
 * differs and reads nothing from them (whatever the game may write there while it builds the page never reaches
 * settings.txt). Even then a changed row is taken only when two ticks in a row read the same new value, and a tick
 * where more than 2 rows changed at once is left whole. A page counter that reads 0 after a build, or less than
 * before, means the game's memory went: nothing is written into the rows then.
 *
 * Restore Default and Restore All on FGNG's tab: the game resets a row to the default the loader keeps in the row's
 * record (the preset's value or NG's default) and lights the two buttons for rows away from it. The code counts each
 * row's reset (RESETS); the loader reads the counts with the rows and puts the reset rows' lines of settings.txt
 * behind a # (restores), so they follow the Preset again.
 *
 * "Changed at once" means changed since the tick before read them: a row that waits for its second read and still
 * holds its value does not count again, so changes made on neighbouring ticks never add up to a refusal that stays.
 * A game whose memory is going answers a read with an empty copy, which leaves the buffer as it was: every buffer is
 * zeroed before its read, and the rows are written only when FGNG's hook, read before and after the rows, still
 * jumps to FGNG's code.
 *
 * NG's menu block. The rows past the first rows_base live in a block of NG's (common/ng_gametab.h), which the launch
 * blob takes at the game's first register call when the launch asked for it (only when NG takes its own blocks at
 * that start, and only with FGNG's own tab). Once the blob has it, the loader checks its address and that it reads
 * all zero, writes its content (the rows' values from the settings), reads all of it back, and only then, with the
 * Settings menu closed and the game's row pool large enough for every row and section header and the margin, writes
 * the code's word MENU: from the next build of FGNG's page on, the code adds the block's rows after the image's, and
 * the text piece answers their keys and the description keys of the rows of FGNG Graphics (the block's second key
 * list; the game's PS5 text data has no text under them). Anything not as expected leaves MENU 0: the tab shows the
 * image's rows, as before the block, and status.txt game_menu_block= says why. A later run of the loader never fills a block: it takes
 * the block's rows over only when MENU is the launch block's block and the block holds what this build would write.
 *
 * The second tab "FGNG Graphics" (menu_graphics, a DEBUG switch, 1: always on in the release build). The game's
 * "Graphics" settings page has no tab on PS5. The tab piece adds a second tab with that page id once the loader sets
 * the code's word GTAB, so the game's page build puts its own Graphics rows there; FGNG's rows stay in the tab "FGNG
 * Settings". Every row of a
 * page comes from the game's row pool, and a full pool stops the game when the page is built. The Settings screen
 * builds one page at a time and frees the rows of the one before (games/gta6/gametab.py), so the pool must hold the
 * largest page. At the launch stop, while the game has not made its pool yet, the loader puts in a patch that makes
 * it 3 times larger (80 rows on the console). While the game runs it reads the pool: when it holds the whole Graphics
 * page and a margin, the tab shows the whole page; when it holds only the page without the game's first Graphics
 * structure (80 rows), the loader takes that structure off the page first; when it holds less, it refuses. It turns
 * the tab on only while no row is in use, which means the Settings menu is closed. Otherwise status.txt says why it
 * waits or refuses. After each build of the Graphics page it reads the pool again (status.txt says how many rows the
 * page took): when more rows are in use than it counted, it turns the tab off again (GTAB = 2, kept for the game's
 * life). The tab comes and goes at the next opening of the Settings menu, when the game builds its tab list.
 *
 * Each time it turns the tab on, whole page or not, the loader first writes the game's words of route NG_GT_PRUNE: the
 * Graphics rows that are of no use on a PS5 (PC only, no title, a guessed name) leave the page, and the rows the game
 * gives no bound get one (games/gta6/graphics_titles.py). Every such word must hold the game's bytes or NG's, or the tab
 * is refused; a write that fails puts the game's bytes back and refuses the tab. The DEBUG switch menu_graphics_all = 1
 * writes the game's bytes instead (every row, for console probes); a change of it is taken while the menu is closed.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../common/ng_inject.h"
#include "../common/ng_launch.h"
#include "../common/ng_switch.h"
#include "access.h"
#include "gametab.h"
#include "place.h"
#include "preset.h"
#include "reset.h"
#include "undo.h"

#define NG_GT_ROWS 64
#define NG_GT_CHUNKS 64
#define NG_GT_BUF (24u << 10) /* every piece's bytes for this base */

static struct {
    const struct ng_gametab *tab;
    struct ng_patch_io io;
    struct ng_cfg cfg; /* the settings the rows show: ng_gametab_prepare's, then each tick's */
    char settings[128];
    int prepared, ran, added, route;
    uint32_t code_at;
    char why[240];
    uint32_t last[NG_GT_ROWS]; /* each row's value as last written or seen */
    uint32_t prev[NG_GT_ROWS]; /* each row as the tick before read it from a live game (or as last written) */
    uint32_t pending[NG_GT_ROWS]; /* a changed value read on the tick before, not taken yet (when pending_set) */
    uint8_t pending_set[NG_GT_ROWS];
    unsigned from_menu, from_file, file_failed;
    unsigned closing; /* looks refused: the counter dropped, FGNG's hook did not answer, or a row held a value its
                       * widget cannot give */
    unsigned too_many; /* ticks left because more than 2 rows changed since the tick before */
    unsigned lost; /* menu changes not taken yet when the page was built again: the settings went back in */
    unsigned took; /* menu changes the poll took at a rebuild, not yet handed to a tick's cfg */
    /* the ON/OFF rows a caller turns into an act (ng_gametab_turned_on): watched also between ticks (ng_gametab_watch);
     * a look of the menu found the row Off, then a later one On (before the setting followed, or not) */
    uint8_t watched[NG_GT_ROWS], off_seen[NG_GT_ROWS], turned_on[NG_GT_ROWS];
    /* the rows' second descriptions (ng_gametab_wait_texts): 1 = the row's text object points at it; the state a held
     * write could not give, plus 1 (0 none), not tried again until the row asks for the other; the writes and refusals */
    uint8_t wait_shown[NG_GT_ROWS], wait_gave[NG_GT_ROWS];
    unsigned wait_writes, wait_refused;
    char wait_why[120];
    unsigned watch_looks, turns; /* looks between ticks that read the watched rows; Off and On turns seen */
    /* Restore Default and Restore All (restores): the code's RESETS bytes at the last look (resets_known 0: not looked
     * at yet), the presses seen, and the rows whose lines went behind a # */
    uint8_t resets_seen[NG_GT_ROWS];
    int resets_known;
    unsigned restore_one, restore_all, restored;
    uint32_t calls, calls_seen, tabs;
    /* the second tab "FGNG Graphics" (menu_graphics = 1) */
    int graphics; /* NG_GR_* */
    int graphics_whole; /* with the whole Graphics page (the pool is large enough), else without its first structure */
    int graphics_all; /* the PRUNE words as last written or read: 0 NG's (the rows of use on a PS5), 1 the game's (every
                       * row, menu_graphics_all = 1), -1 not known */
    char graphics_why[320]; /* its longest text is 274 characters */
    uint32_t gcalls, gtabs; /* the code's counts at the last look: builds of the Graphics page, second tabs added */
    uint32_t graphics_used; /* the most rows of the pool seen in use right after a build of the Graphics page; ~0 none */
    int grow; /* NG_GROW_*: the larger pool asked for at the launch stop */
    uint32_t grow_rows; /* NG_GROW_LATE: the rows the pool already held at the stop */
    char grow_why[200];
    /* the game's row pool at the last look: 0 not read, 1 not as NG reads it, 2 read */
    int pool_state;
    int pool_none; /* the pool's pointer read 0: not made yet (no Settings menu open since the game started) */
    uint32_t pool_rows, pool_used, pool_used_max, pool_size_seen, pool_mark_seen;
    uint64_t pool_store; /* its rows (pool +0x00) */
    /* NG's menu block (NG_MB_*): the launch block and the menu block (real addresses), where the block may not be (the
     * game's image, NG's spare block), the system's answer, the code's count of builds with the block's rows */
    int menu;
    uint64_t launch_at, menu_at, img_lo, img_hi, blk_lo, blk_hi;
    int32_t menu_rc;
    uint32_t mcalls;
    char menu_why[240];
    /* the pause image (pause_image, read at the game's start: 2 in a release build; NG_IM_*, stage 2's NG_I2_*): the
     * hook's state, stage 2's state, the piece's counts at the last look, NG's object (a real address) once it is
     * ready, the menu block once it was checked for the image (its address) */
    int img, img_mode, img_step, img2;
    uint32_t img_seen, img_answered;
    uint64_t img_obj, img_block;
    /* the mark's look (pause_image_style; read only as IMG_SUNSET) and the quad's scale in percent (200 in a release
     * build, pause_image_scale in the debug build, 100 = off), both read at the game's start; the scale armed (IMG_MODE
     * 3) or why not; qm_hook's count of scaled builds and the return address of the last request for the VI (IMG_FROM,
     * a real address; 0 = none yet) */
    int img_style, img_scale, img_scaled_in;
    uint32_t img_scaled;
    uint64_t img_from;
    char img_scale_why[240];
    /* the quad maker's hook (route NG_GT_QUAD, NG_IM_*: in only with the scale armed) and why it is not in or was left
     * in at NG's stop; the trace (pause_image_trace=): path D's caller and frame at the last request img_hook answered
     * there (IMG_CALLER, IMG_FRAME; 0 = none yet), the last build qm_hook scaled (QM_FROM, QM_WH; 0 = none yet) and
     * the calls with NG's fill and another image (QM_MISS) */
    int qm;
    char qm_why[200];
    uint64_t img_caller, qm_from;
    uint8_t img_frame[48], qm_wh[8];
    uint32_t qm_miss;
    char img_why[320], img2_why[440]; /* img_why: a line with menu_why (240) in it */
    /* stage 2: a check of the live texture that failed at the last tick (its object's address and why), counted only
     * when the next tick reads the same; NG's object written and waiting for the core's flush (its address, the
     * request's number, 0 = not asked yet); the live texture it was checked against (0 = not checked yet); IMG_OBJ's
     * write at the publish failed, so IMG_OBJ may hold part of it */
    uint64_t img_doubt_at, img_ready_at, img_live;
    uint32_t img_flush_req;
    int img_checked, img_torn;
    char img_doubt[200];
    /* the size of the menu block asked for at the launch (the rows' part alone unless pause_image = 2) */
    uint64_t menu_want;
    const struct ng_game *game; /* the game's own places (its device reset's bytes) */
    int model;                  /* the console's model, for the rows' defaults (ng_gametab_model) */
    uint64_t dflt[NG_GT_ROWS];  /* each row's default as last written (a double's bits); 0 with dflt_set 0: not yet */
    uint8_t dflt_set[NG_GT_ROWS];
} S;

/* FGNG Graphics over a restart (graphics_keep, gfx_step): the game's settings manager M and its rows as NG reads them */
#define NG_GT_KEEP 64
enum { NG_GX_OFF, NG_GX_WAIT, NG_GX_REFUSED, NG_GX_ON };
static struct gx {
    int state;                    /* NG_GX_* */
    char why[200];
    int proved;                   /* the game's code under ENGINE_PROOFS read as shipped: 1 yes, -1 no (or ENGINE_PRESET
                                   * neither the game's nor the preset's) */
    int taken_over;               /* the loader came into a running start (ng_gametab_attach) */
    uint64_t m;                   /* the manager */
    int have_base, preset;        /* this start's game values taken; the PS5 preset in at this start (1) or not (0) */
    uint32_t base[NG_GT_KEEP];    /* this start's game values (E1 before any write of NG's) */
    uint8_t base_known[NG_GT_KEEP]; /* 0: taken over at its line's value, which an earlier run may have applied */
    uint32_t seen[NG_GT_KEEP];    /* the game's values as last taken (E1, or the third container while it waits) */
    uint32_t pend[NG_GT_KEEP];    /* a change read once, not taken yet */
    uint8_t pend_set[NG_GT_KEEP];
    uint8_t wrote[NG_GT_KEEP];    /* written into C2 for the apply asked for */
    uint8_t refused[NG_GT_KEEP];  /* the game did not take NG's apply of it: not applied again at this start */
    uint8_t rec_done[NG_GT_KEEP]; /* the record's default: 1 NG's (rec), 2 another's (left alone) */
    uint8_t rec[NG_GT_KEEP][8];   /* what NG last wrote there */
    uint32_t gcalls;              /* the Graphics page's builds at the last settled look */
    int closed;                   /* ticks in a row the Settings menu was seen closed */
    int idle;                     /* ticks in a row the manager was idle */
    int asked;                    /* an apply was asked for: its result is read once the game took the request byte */
    int reset_due;                /* a deferred row was applied: its device reset is not asked for yet */
    int deferred_seen;            /* the last look found a change of the game's own waiting for its device reset */
    int cut;                      /* settings.txt is 8 KiB or more: read up to its last whole line */
    unsigned applies, set_back, by_game, learned, forgot, carried, resets, resets_game, not_taken, refused_lines, failed;
    char result[120];             /* the last apply's result */
    unsigned row_fails;           /* writes of a kept row into C2 that failed (the apply not asked for then) */
    unsigned fail_said[2];        /* the last such line's failed row (plus 1; 0 none yet) and rows in before it */
    unsigned put_backs;           /* looks whose row write failed after other rows went in (gx_put_back): at
                                   * GX_TRIES NG gives up the apply for the rest of the start */
    unsigned c2_left;             /* rows of NG's that may be left in C2 with no apply asked (gx_put_back, or the
                                   * game took its manager meanwhile): 0 again once C2 equals C1 */
    unsigned stale;               /* looks in a row that found C2 not C1 with all else idle */
    unsigned levels;              /* times NG set such a C2 to C1 at this start (gx_c2_level): at most GX_TRIES */
    unsigned to_apply;            /* kept rows whose line differs from the game's applied value at the last look */
    char wait[160];               /* why a kept row is not applied now */
    char bad[120];                /* the lines refused (out of range) */
} G;
#define GX_WHY(...) snprintf(G.why, sizeof G.why, __VA_ARGS__)
#define GX_TRIES 3 /* rounds of a failed row write and its put back at one start before NG gives up (gx_step) */

/* The kept rows in the black box (ng_gametab_said). A game ended after Global Illumination Quality and Hair Quality were
 * raised on FGNG Graphics (tester row B5-31), and one when four rows were applied at once (row 91); status.txt has
 * counts but no times, so nothing told NG's apply at a game's start from the game's own apply in the menu. gx_step
 * makes a line here at each step, main's tick writes them: NG's apply asked for (each row's word before and after),
 * what the game took of it, the device reset for it, a change of the player's kept or forgotten, and a change of the
 * game's own that waits for its device reset (the whole page then goes in inside that reset; NG writes none of it).
 * No kept row and no change: no line. Words are the raw ones of the gfx_ lines */
#define GX_SAID 6
static struct {
    char line[GX_SAID][440]; /* the black box takes about 470 characters of text (loader/blackbox.c) */
    unsigned n, dropped; /* lines waiting; lines that found no room since the last one that did */
} gx_said;

static void gx_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void gx_say(const char *fmt, ...)
{
    if (gx_said.n == GX_SAID) {
        gx_said.dropped++;
        return;
    }
    char *const line = gx_said.line[gx_said.n++];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(line, sizeof gx_said.line[0] - 40, fmt, ap); /* room for the dropped lines' count */
    va_end(ap);
    if (k < 0)
        line[0] = 0;
    if (gx_said.dropped) {
        snprintf(line + strlen(line), sizeof gx_said.line[0] - strlen(line), " (%u lines before it not said)", gx_said.dropped);
        gx_said.dropped = 0;
    }
}

int ng_gametab_said(char *out, size_t cap)
{
    if (!gx_said.n || !cap)
        return 0;
    const int n = snprintf(out, cap, "%s", gx_said.line[0]);
    gx_said.n--;
    memmove(gx_said.line[0], gx_said.line[1], (size_t)gx_said.n * sizeof gx_said.line[0]);
    return n < 0 ? 0 : (size_t)n < cap ? n : (int)cap - 1;
}

/* a row for such a line, added to `list` while it has room (*shown counts those): "Title <was> -> <now>" ("Title
 * <now>" when both are the same), and " (reset)" for a row the game applies only inside its device reset */
#define GX_LIST 240
static void gx_row(char *list, size_t cap, unsigned *shown, const struct ng_gametab_keep *k, uint32_t was, uint32_t now)
{
    const size_t at = strlen(list);
    char from[16] = "";
    if (at + strlen(k->title) + 56 >= cap)
        return;
    if (was != now)
        snprintf(from, sizeof from, "%u -> ", (unsigned)was);
    snprintf(list + at, cap - at, "%s%s %s%u%s", at ? ", " : "", k->title, from, (unsigned)now, k->deferred ? " (reset)" : "");
    ++*shown;
}

/* ... and the rows that found no room in it */
static void gx_more(char *list, size_t cap, unsigned rows, unsigned shown)
{
    if (rows > shown)
        snprintf(list + strlen(list), cap - strlen(list), "%s%u more", shown ? ", " : "", rows - shown);
}

/* the pause image's hook: not asked for (pause_image = 0), not put in (img_why says why), put in at this start, put in
 * by an earlier run of the loader, taken out at NG's stop, left in at NG's stop (img_why says why) */
enum { NG_IM_OFF, NG_IM_NOT_IN, NG_IM_IN, NG_IM_EARLIER, NG_IM_OUT, NG_IM_LEFT };
/* stage 2 (pause_image = 2): not asked for; waiting (img2_why); NG's object written, waiting for the core to push it
 * out of the CPU's cache; NG's object ready (IMG_OBJ written; img_checked says whether the live texture was checked);
 * the check failed, or IMG_OBJ's write failed, and the piece does not stop answering yet (IMG_MODE, and after a failed
 * IMG_OBJ write IMG_OBJ too, written to 0 again each tick); refused or withdrawn for the game's life (img2_why) */
enum { NG_I2_NONE, NG_I2_WAIT, NG_I2_FLUSH, NG_I2_READY, NG_I2_WITHDRAW, NG_I2_REFUSED };
#define IM_WHY(...) snprintf(S.img_why, sizeof S.img_why, __VA_ARGS__)
#define I2_WHY(...) snprintf(S.img2_why, sizeof S.img2_why, __VA_ARGS__)
/* the code's words (struct ng_gametab_image words_at): u64 IMG_OBJ, u32 IMG_MODE, IMG_SEEN, IMG_ANSWERED, the
 * loader's own u32 IMG_CHECKED (1 once the live texture was checked; for a later run's line, the piece never reads it),
 * u64 IMG_FROM (the piece keeps the return address of the last request for the VI), f32 IMG_SCALE (the quad's factor,
 * read by qm_hook only with IMG_MODE 3) and u32 IMG_SCALED (qm_hook's count of the builds it scaled) */
#define IW_OBJ 0u
#define IW_MODE 8u
#define IW_SEEN 12u
#define IW_ANSWERED 16u
#define IW_CHECKED 20u
#define IW_FROM 24u
#define IW_SCALE 32u
#define IW_SCALED 36u
/* and with IMG_MODE 3 (pause_image_scale): u64 IMG_FILL (path D's fill style from the last request img_hook answered
 * there, qm_hook's gate), u64 IMG_CALLER (path D's return address then), IMG_FRAME (0x30 bytes of path D's frame then,
 * from [rbp-0x60]: IF_*), u64 QM_FROM and two f32 QM_WH (the return address and the width and height before the scale
 * of the last build qm_hook scaled), u32 QM_MISS (calls of the quad maker with that fill and another image) */
#define IW_FILL 40u
#define IW_CALLER 48u
#define IW_FRAME 56u
#define IW_QM_FROM 104u
#define IW_QM_WH 112u
#define IW_QM_MISS 120u
#define IW_BYTES 128u
/* in the copy of path D's frame: the rect (4 f32, the record's +0x28), the flag (u32), the width and height (2 f32),
 * the fill style (u64) */
#define IF_RECT 0u
#define IF_FLAG 0x14u
#define IF_WH 0x18u
#define IF_FILL 0x28u
#define IF_BYTES 0x30u
/* IMG_MODE with pause_image = 2: NG's object answers; and its quad on path D scaled by IMG_SCALE */
#define IMG_MODE_ANSWER 2u
#define IMG_MODE_SCALE 3u
#define NG_IMG_TEXELS_MAX 0x20000u

/* NG's texels for the pause image, made at build time (tools/gen_pause_image.py, tools/bin2c.py): NG's mark FGNG on one
 * line in two looks (pause_image_style: 0 the pink outline, 1 the sunset; the sunset in the debug build only), each
 * twice: laid out for path D's quad grown 2 times (the release's 200 %), its top at texel row 16 so that the grown quad
 * shows it where the VI's top is and not over the menu's rows (work/reports/pause-v2/quad-size.md 3.1); and at the VI's
 * own size, its top at texel row 33 (the VI's top; the pink one the old mark's texels byte for byte), for a quad the
 * scale was refused for */
extern const unsigned char ng_pause_pink_line_bin[], ng_pause_sunset_line_bin[], ng_pause_pink_x2_bin[],
    ng_pause_sunset_x2_bin[];
extern const unsigned ng_pause_pink_line_bin_len, ng_pause_sunset_line_bin_len, ng_pause_pink_x2_bin_len,
    ng_pause_sunset_x2_bin_len;
#ifdef NG_DEBUG_BUILD
/* and in the debug build a test card (pause_image_step = 2) and the mark laid out for a quad grown 3 times
 * (pause_image_scale 250 and above), its top at texel row 11 */
extern const unsigned char ng_pause_card_bin[], ng_pause_pink_x3_bin[], ng_pause_sunset_x3_bin[];
extern const unsigned ng_pause_card_bin_len, ng_pause_pink_x3_bin_len, ng_pause_sunset_x3_bin_len;
#endif

/* NG's menu block: no rows past the image's, or the table has none; asked for at the launch, the blob's answer not
 * read yet; filled and read back, MENU not written yet; MENU written (or taken over): the block's rows are live;
 * refused (MENU stays 0 for the game's life) */
enum { NG_MB_NONE, NG_MB_ASKED, NG_MB_FILLED, NG_MB_LIVE, NG_MB_REFUSED };

enum { NG_GR_OFF, NG_GR_WAIT, NG_GR_ON, NG_GR_REFUSED, NG_GR_TURNED_OFF };
/* the larger pool: not asked (menu_graphics = 0, or menu_page = 1), put in at the stop, the pool was made before the
 * stop, refused; a later run of the loader found it in, or not */
enum { NG_GROW_NONE, NG_GROW_IN, NG_GROW_LATE, NG_GROW_REFUSED, NG_GROW_SEEN, NG_GROW_NOT_SEEN };
/* the code's four words for the second tab (struct ng_gametab gwords_at): GTAB is 0 (no tab), 1 (the tab) or 2 (turned
 * off by the loader, for the game's life) */
enum { GW_TAB, GW_CALLS, GW_LAST, GW_TABS, GW_WORDS };
#define GTAB_ON 1u
#define GTAB_TURNED_OFF 2u

static uint8_t buf[NG_GT_BUF], zero[4096], have[4096], mbuf[4096];
static int prune_read(const struct ng_gametab *t);
static void image_launch(const struct ng_gametab *t);
static void image_attach(const struct ng_gametab *t);
static void image_tick(const struct ng_gametab *t);

void ng_gametab_reset(void)
{
    memset(&S, 0, sizeof S);
    memset(&G, 0, sizeof G);
    memset(&gx_said, 0, sizeof gx_said);
}

static void pool_look(const struct ng_gametab *t);

int ng_gametab_added(void)
{
    return S.added;
}

uint32_t ng_gametab_code_at(void)
{
    return S.added ? S.code_at : 0;
}

static void plan_clear(void);

int ng_gametab_menu_open(void)
{
    const struct ng_gametab *t = S.tab; /* the game's table, also with game_menu 0: the pool is the game's own */
    if (!t || !S.io.rd)
        return -1;
    pool_look(t);
    return S.pool_state != 2 ? -1 : S.pool_used != 0;
}

void ng_gametab_prepare(const struct ng_cfg *cfg, const char *settings_path)
{
    plan_clear(); /* an earlier start's plan, not taken: not this start's */
    memset(&S, 0, sizeof S);
    memset(&G, 0, sizeof G);
    memset(&gx_said, 0, sizeof gx_said);
    S.prepared = 1;
    S.cfg = *cfg;
    snprintf(S.settings, sizeof S.settings, "%s", settings_path ? settings_path : "");
}

static const struct ng_gametab *tab_for(const struct ng_game *game)
{
    for (unsigned i = 0; i < ng_gametab_count; i++)
        if (!strcmp(ng_gametabs[i]->title_id, game->title_id) && !strcmp(ng_gametabs[i]->version, game->version))
            return ng_gametabs[i];
    return NULL;
}

static int32_t *field(struct ng_cfg *cfg, const struct ng_gametab_row *r)
{
    return (int32_t *)((char *)cfg + r->offset);
}

/* a row the loader keeps in step: the image's always, the menu block's once its rows are live */
static int row_live(const struct ng_gametab_row *r)
{
    return !r->space || S.menu == NG_MB_LIVE;
}

/* where a row's value word is in the game */
static uint64_t row_at(const struct ng_gametab_row *r)
{
    return (r->space ? S.menu_at : S.io.base) + r->word;
}

/* the switch's value as the row shows it */
static uint32_t to_row(const struct ng_gametab_row *r, int32_t v)
{
    if (r->values) {
        for (int32_t i = 0; i <= r->max; i++)
            if (r->values[i] == v)
                return (uint32_t)i;
        return 0;
    }
    if (r->bytes == 1)
        return v != 0;
    return (uint32_t)(v < r->min ? r->min : v > r->max ? r->max : v);
}

static int32_t from_row(const struct ng_gametab_row *r, uint32_t w)
{
    if (r->bytes == 1)
        return w != 0;
    if (r->values)
        return r->values[w];
    return (int32_t)w;
}

/* the hook that jumps to the text piece (find_text = 1), or the tab hook */
static const struct ng_gametab_chunk *hook(const struct ng_gametab *t, int find_text)
{
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        int32_t rel;
        if (c->kind != NG_GT_HOOK || c->bytes < 5)
            continue;
        memcpy(&rel, c->now + 1, 4);
        if (find_text ? (int64_t)c->at + 5 + rel == (int64_t)t->code_origin + t->text_hook : c->route == NG_GT_OWN_TAB)
            return c;
    }
    return NULL;
}

const char *ng_gametab_other_mod(const struct ng_game *game, const struct ng_patch_io *io)
{
    const struct ng_gametab *t = tab_for(game);
    uint8_t at[16];
    for (unsigned i = 0; t && i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->kind == NG_GT_HOOK && c->other && c->bytes <= sizeof at && io->rd(io->pid, io->base + c->at, at, c->bytes) == 0 &&
            !memcmp(at, c->other, c->bytes))
            return "VI-Patch's \"Unlock hidden settings\" is in this game: FGNG cannot run with it. Start the game "
                   "without the VI-Patch payload: FGNG has its patches built in";
    }
    return NULL;
}

/* The layouts (S.route): 0 = FGNG's own tab (and with menu_graphics = 1 the second tab), 1 = a section of the game's
 * Display tab (menu_page = 1). A piece goes in with the rest at the launch unless it belongs to another layout; the
 * game's words for the second tab never do (the Graphics word is written while the game runs, the larger pool's patch
 * on its own), nor do the pause image's hooks (on their own, only with pause_image = 1 or 2, the quad maker's only with
 * the scale) */
static int at_launch(const struct ng_gametab_chunk *c, int route)
{
    if (c->route == NG_GT_GRAPHICS || c->route == NG_GT_CAPACITY || c->route == NG_GT_PRUNE || c->route == NG_GT_IMAGE ||
        c->route == NG_GT_QUAD)
        return 0;
    return !(c->route == NG_GT_OWN_TAB && route == 1);
}

static uint32_t page_of(const struct ng_gametab *t, int route)
{
    return route == 1 ? t->page_display : t->page_own;
}

/* every piece for this base, code place and layout, with the rows' values filled in, as patch lines */
static int build(const struct ng_gametab *t, uint64_t base, uint32_t code_at, int route, struct ng_patch_line *line,
                 unsigned *lines)
{
    const int64_t moved = (int64_t)code_at - (int64_t)t->code_origin;
    const uint32_t page = page_of(t, route);
    uint32_t used = 0;
    unsigned n = 0;
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (!at_launch(c, route))
            continue;
        if (n >= NG_GT_CHUNKS || used + c->bytes > sizeof buf || c->bytes > sizeof zero)
            return -1;
        uint8_t *b = buf + used;
        memcpy(b, c->now, c->bytes);
        for (unsigned k = 0; k < c->ptr_count; k++) {
            uint64_t v;
            memcpy(&v, b + c->ptrs[k], 8);
            v += base;
            memcpy(b + c->ptrs[k], &v, 8);
        }
        for (unsigned k = 0; k < c->cptr_count; k++) {
            uint64_t v;
            memcpy(&v, b + c->cptrs[k], 8);
            v += base + (uint64_t)moved;
            memcpy(b + c->cptrs[k], &v, 8);
        }
        for (unsigned k = 0; k < c->rel_count; k++) {
            int32_t v;
            memcpy(&v, b + c->rels[k], 4);
            v = (int32_t)(c->kind == NG_GT_CODE ? v - moved : v + moved);
            memcpy(b + c->rels[k], &v, 4);
        }
        if (c->kind == NG_GT_DATA)
            for (unsigned p = 0; p < t->pages; p++)
                if (t->page_at[p] >= c->at && t->page_at[p] + 4 <= c->at + c->bytes)
                    memcpy(b + (t->page_at[p] - c->at), &page, 4);
        if (c->kind == NG_GT_VALUES)
            for (unsigned r = 0; r < t->rows; r++) {
                const struct ng_gametab_row *row = &t->row[r];
                if (row->space)
                    continue; /* the menu block's: written when the block is filled */
                if (row->word < c->at || row->word + 4 > c->at + c->bytes)
                    return -1;
                const uint32_t w = to_row(row, *field(&S.cfg, row));
                memcpy(b + (row->word - c->at), &w, 4);
                S.last[r] = S.prev[r] = w;
            }
        line[n++] = (struct ng_patch_line){ c->kind == NG_GT_CODE ? code_at : c->at, c->bytes, c->was ? c->was : zero, b };
        used += c->bytes;
    }
    *lines = n;
    return 0;
}

/* a new start: what ng_gametab_prepare gave is kept, the rest cleared */
static void begin(const struct ng_patch_io *io)
{
    struct ng_cfg keep = S.cfg;
    const int prepared = S.prepared;
    char settings[sizeof S.settings];
    memcpy(settings, S.settings, sizeof settings);
    memset(&S, 0, sizeof S);
    memset(&G, 0, sizeof G);
    memset(&gx_said, 0, sizeof gx_said);
    S.prepared = prepared, S.cfg = keep;
    memcpy(S.settings, settings, sizeof settings);
    if (!S.prepared)
        ng_cfg_defaults(&S.cfg);
    S.ran = 1;
    S.io = *io;
    S.graphics_used = ~0u;
}

/* the launch's plan for the code (ng_gametab_plan): taken by the next ng_gametab_launch */
static struct {
    int set;
    uint32_t at;
    char why[240];
} code_plan;

static void plan_clear(void)
{
    memset(&code_plan, 0, sizeof code_plan);
}

void ng_gametab_plan(uint32_t code_at, const char *why)
{
    code_plan.set = 1, code_plan.at = code_at;
    snprintf(code_plan.why, sizeof code_plan.why, "%s", why ? why : "");
}

uint32_t ng_gametab_code_bytes(const struct ng_game *game, const struct ng_patch_io *io)
{
    const struct ng_gametab *t = tab_for(game);
    struct ng_cfg cfg = S.cfg;
    if (!S.prepared)
        ng_cfg_defaults(&cfg);
    if (!t || !NG_SW(&cfg, game_menu) || t->rows > NG_GT_ROWS || t->chunks > NG_GT_CHUNKS || ng_gametab_other_mod(game, io))
        return 0;
    return t->code_bytes;
}

/* where the code goes: first the places NG's own two pieces will take at the probe (the same search on the same
 * padding finds them again then: the code keeps its margin from them), then the code. 0 = no room, why says so. With
 * the launch's plan (ng_gametab_plan) the place planned together with NG's other pieces, no search of its own */
static uint32_t code_place(const struct ng_game *game, const struct ng_gametab *t, const struct ng_patch_io *io,
                           uint32_t stub_bytes, uint32_t apply_bytes, char *why, size_t cap)
{
    if (code_plan.set) {
        code_plan.set = 0;
        if (!code_plan.at)
            snprintf(why, cap, "%s", code_plan.why[0] ? code_plan.why
                                                      : "no room for its code in the game's code padding beside NG's own "
                                                        "pieces (status.txt padding=)");
        return code_plan.at;
    }
    const uint32_t pad_bytes = game->pad_hi - game->pad_lo;
    uint8_t *pad = pad_bytes ? malloc(pad_bytes) : NULL;
    if (!pad || io->rd(io->pid, io->base + game->pad_lo, pad, pad_bytes) != 0) {
        free(pad);
        snprintf(why, cap, "the game's code padding cannot be read");
        return 0;
    }
    uint32_t at = 0;
    if (stub_bytes) {
        ng_patch_mark_pad(game, pad, stub_bytes); /* as the probe marks it */
        const uint32_t stub = ng_place(game, pad, stub_bytes);
        if (stub)
            memset(pad + (stub - game->pad_lo), 0xcc, stub_bytes);
        const uint32_t apply = stub && apply_bytes ? ng_place(game, pad, apply_bytes) : stub;
        if (!stub || !apply) {
            snprintf(why, cap, "the game's code padding has no room for NG's own pieces (status.txt padding= says what "
                               "is in it): the rows are left out so frame generation keeps its place");
            free(pad);
            return 0;
        }
        memset(pad + (apply - game->pad_lo), 0xcc, apply_bytes);
    }
    at = ng_place(game, pad, t->code_bytes);
    free(pad);
    if (!at)
        snprintf(why, cap, "no room for its %u bytes of code in the game's code padding beside NG's own pieces "
                           "(status.txt padding= says what is in it)", t->code_bytes);
    return at;
}

/* The larger row pool for the whole Graphics page (menu_graphics = 1), in the launch stop, on its own: whatever
 * happens to it, FGNG's rows stay. Only while the pool pointer reads 0 (the game has not made its pool yet); the
 * patch's line must hold the game's bytes. Whether the game takes it is read later, from the pool itself */
static void grow_at_launch(const struct ng_gametab *t, const struct ng_patch_io *io)
{
    uint64_t q = 1;
    if (!t->pool_at || io->rd(io->pid, io->base + t->pool_at, &q, 8) != 0) {
        S.grow = NG_GROW_REFUSED;
        snprintf(S.grow_why, sizeof S.grow_why, "the game's pool pointer could not be read");
        return;
    }
    if (q) {
        uint32_t rows = 0;
        S.grow = NG_GROW_LATE;
        S.grow_rows = io->rd(io->pid, q + 0x0C, &rows, 4) == 0 ? rows : 0;
        return;
    }
    struct ng_patch_line line[4];
    unsigned n = 0;
    for (unsigned i = 0; i < t->chunks && n < 4; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->route == NG_GT_CAPACITY && c->kind == NG_GT_GAME && c->was)
            line[n++] = (struct ng_patch_line){ c->at, c->bytes, c->was, c->now };
    }
    char why[160];
    const struct ng_patch_def def = { "game_menu_pool", "a larger row pool for the game's Settings pages (the whole "
                                      "Graphics page in the tab FGNG Graphics)", "NG", 0, 1, (uint16_t)n, line };
    const int r = n ? ng_patch_apply_def(io, &def, why, sizeof why) : 3;
    if (r == 3) {
        S.grow = NG_GROW_REFUSED;
        snprintf(S.grow_why, sizeof S.grow_why, "%s", n ? why : "this game's table has no line for it");
        return;
    }
    S.grow = NG_GROW_IN;
}

#define MB_WHY(...) snprintf(S.menu_why, sizeof S.menu_why, __VA_ARGS__)

/* where the launch block is, and where the menu block may not be */
static void menu_places(const struct ng_game *game)
{
    S.launch_at = S.io.base + game->shared_at + NG_LAUNCH_OFFSET;
    S.img_lo = S.io.base, S.img_hi = S.io.base + game->image_end;
    S.blk_lo = S.io.base + game->shared_at, S.blk_hi = S.blk_lo + game->shared_bytes;
}

static int menu_has_rows(const struct ng_gametab *t)
{
    return t->menu_chunks && t->menu_bytes && t->rows > t->rows_base;
}

/* the block is wanted: for its rows, or for the pause image's stage 2 */
static int menu_wanted(const struct ng_gametab *t)
{
    return menu_has_rows(t) || (S.img_mode == 2 && t->image && t->menu_bytes);
}

/* The size of the menu block to ask for: all of it with pause_image = 2, else only the rows' part before the pause
 * image's (whole steps of 128 KiB, the blob's alignment), so a start without stage 2 takes no memory for the image */
static uint64_t menu_size(const struct ng_gametab *t)
{
    if (!t->image || S.img_mode == 2)
        return t->menu_bytes;
    const uint64_t rows = ((uint64_t)t->image->block_texels + 0x1ffffu) & ~(uint64_t)0x1ffffu;
    return rows && rows < t->menu_bytes ? rows : t->menu_bytes;
}

/* The menu block's piece c as this build writes it into a block at S.menu_at: the block's pointers and the game's
 * relocated; with_values: the rows' values from the settings (else their words stay 0) */
static int menu_piece(const struct ng_gametab *t, const struct ng_gametab_chunk *c, uint8_t *b, int with_values)
{
    if (c->bytes > sizeof mbuf || c->at + c->bytes > t->menu_content)
        return -1;
    memcpy(b, c->now, c->bytes);
    for (unsigned k = 0; k < c->ptr_count; k++) {
        uint64_t v;
        memcpy(&v, b + c->ptrs[k], 8);
        v += S.io.base;
        memcpy(b + c->ptrs[k], &v, 8);
    }
    for (unsigned k = 0; k < c->mptr_count; k++) {
        uint64_t v;
        memcpy(&v, b + c->mptrs[k], 8);
        v += S.menu_at;
        memcpy(b + c->mptrs[k], &v, 8);
    }
    for (unsigned r = 0; with_values && r < t->rows; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        if (row->space && row->word >= c->at && row->word + 4 <= c->at + c->bytes) {
            const uint32_t w = to_row(row, *field(&S.cfg, row));
            memcpy(b + (row->word - c->at), &w, 4);
        }
    }
    return 0;
}

/* In the launch stop, the game held, after FGNG's pieces went in: the launch block (written just before) asks the
 * blob for the menu block, only when NG takes its own blocks at this start and the rows have FGNG's own tab */
static void menu_launch(const struct ng_game *game, const struct ng_gametab *t)
{
    menu_places(game);
    if (!menu_wanted(t))
        return;
    S.menu = NG_MB_REFUSED;
    if (S.route) {
        MB_WHY("refused: menu_page=1 puts the rows on the game's Display tab; the block's rows go only into FGNG's own tab");
        return;
    }
    struct ng_launch l;
    memset(&l, 0, sizeof l);
    if (S.io.rd(S.io.pid, S.launch_at, &l, sizeof l) != 0 || l.magic != NG_LAUNCH_MAGIC) {
        MB_WHY("refused: NG's launch block could not be read");
        return;
    }
    if (!l.blocks_want) {
        MB_WHY("refused: NG takes no memory at this start (the game's memory budget was not lowered: status.txt "
               "launch_budget=)");
        return;
    }
    if (l.menu_bytes || l.menu_taken) {
        MB_WHY("refused: the launch block already asks for a menu block");
        return;
    }
    const uint64_t want = menu_size(t), at = S.launch_at + offsetof(struct ng_launch, menu_bytes);
    uint64_t back = 0;
    if (S.io.wr(S.io.pid, at, &want, 8) != 0 || S.io.rd(S.io.pid, at, &back, 8) != 0 || back != want) {
        const uint64_t none = 0;
        S.io.wr(S.io.pid, at, &none, 8);
        MB_WHY("refused: the launch block's word that asks for it could not be written");
        return;
    }
    S.menu = NG_MB_ASKED;
    S.menu_want = want;
    MB_WHY("waiting: asked for at the launch; the launch blob takes it at the game's first register call");
}

/* the size of NG's quad in a release build, in percent: 200, the size the owner chose on the console (twice the VI's
 * place). The debug build's pause_image_scale starts there too, for trials of other sizes */
#define IMG_SCALE_RELEASE 200
_Static_assert(NG_DEF_pause_image_scale == IMG_SCALE_RELEASE, "pause_image_scale's default is the release's size");

/* the sunset look (pause_image_style 1, read at the game's start). A release build has the pink outline alone (no such
 * switch): the constant leaves the sunset's texels unnamed there, so the linker's --gc-sections leaves them out */
#ifdef NG_DEBUG_BUILD
#define IMG_SUNSET (S.img_style == 1)
#else
#define IMG_SUNSET 0
#endif

/* pause_image, pause_image_style, pause_image_step and the quad's scale as read at the game's start; until the hook is
 * in, the line says why it is not */
static void image_begin(const char *why)
{
    S.img_mode = NG_SW(&S.cfg, pause_image);
    S.img_style = NG_SW(&S.cfg, pause_image_style);
    S.img_step = NG_SW(&S.cfg, pause_image_step);
#ifdef NG_DEBUG_BUILD
    S.img_scale = NG_SW(&S.cfg, pause_image_scale);
#else
    S.img_scale = IMG_SCALE_RELEASE;
#endif
    S.img = S.img_mode ? NG_IM_NOT_IN : NG_IM_OFF;
    IM_WHY("%s", why);
}

void ng_gametab_launch(const struct ng_game *game, const struct ng_patch_io *io, uint32_t stub_bytes, uint32_t apply_bytes)
{
    begin(io);
    image_begin("its piece is in FGNG's code, which is not in the game (game_menu= says why)");
#define NO(...) \
    do { \
        snprintf(S.why, sizeof S.why, __VA_ARGS__); \
        return; \
    } while (0)
    const struct ng_gametab *t = tab_for(game);
    S.game = game;
    if (!t)
        NO("NG has no rows for %s %s", game->title_id, game->version);
    S.tab = t;
    if (!NG_SW(&S.cfg, game_menu))
        NO("setting game_menu = 0");
    S.route = NG_SW(&S.cfg, menu_page) != 0;
    if (t->rows > NG_GT_ROWS || t->chunks > NG_GT_CHUNKS)
        NO("the table is larger than the loader takes");
    const char *other = ng_gametab_other_mod(game, io);
    if (other)
        NO("%s", other);
    char why[240]; /* as long as the plan's own (code_plan.why) */
    const uint32_t at = code_place(game, t, io, stub_bytes, apply_bytes, why, sizeof why);
    if (!at)
        NO("%s", why);

    static struct ng_patch_line line[NG_GT_CHUNKS];
    unsigned lines = 0;
    if (build(t, io->base, at, S.route, line, &lines) != 0)
        NO("the table does not fit the loader");
    const struct ng_patch_def def = { "game_menu", "FGNG's rows in the game's Settings menu",
                                      "NG; how the game takes rows and adds a tab: VI-Patch (ZiZc3)", 0, 1, (uint16_t)lines, line };
    const int r = ng_patch_apply_def(io, &def, why, sizeof why);
    if (r == 3)
        NO("%s", why);
    S.added = 1;
    S.code_at = at;
    S.resets_known = 1; /* RESETS as the patch leaves them, zeros: a press before the first look counts (restores) */
    snprintf(S.why, sizeof S.why, "%s", r == 2 ? "already in this game" : "put in");
    menu_launch(game, t);
    if (NG_SW(&S.cfg, menu_graphics)) {
        S.graphics = S.route ? NG_GR_REFUSED : NG_GR_WAIT;
        snprintf(S.graphics_why, sizeof S.graphics_why, "%s",
                 S.route ? "refused: menu_page=1 puts FGNG's rows on the Display tab with no tab hook, and it wins over "
                           "menu_graphics=1"
                         : "waiting: the game's row pool was not read yet");
        if (!S.route)
            grow_at_launch(t, io);
    }
    image_launch(t);
#undef NO
}

/* A later run of the loader: a row's text object (desc_ptr) holds what ng_gametab_wait_texts can leave there: its own
 * description, or, where `menu_at` names NG's menu block (0: none), its second one. `want` holds the bytes this build
 * writes at [at, at + bytes) in the row space `space` (`base` its start); where a row's pointer read from the game is
 * one of the two, its bytes go into `want` and `shown` gets the row's state (1 = the second description). Any other
 * pointer is left as this build writes it, so the compare refuses */
static void wait_attach(const struct ng_gametab *t, uint8_t *want, uint64_t at, uint32_t bytes, int space, uint64_t base,
                        uint64_t menu_at, uint8_t *shown)
{
    for (unsigned r = 0; r < t->rows && r < NG_GT_ROWS; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        if (!row->wait_text || row->space != space || row->desc_ptr + 8 <= at || row->desc_ptr >= at + bytes)
            continue;
        const uint64_t own = base + row->desc_text, second = menu_at ? menu_at + row->wait_text : 0;
        uint64_t v = 0;
        if (S.io.rd(S.io.pid, base + row->desc_ptr, &v, 8) != 0 || (v != own && (!second || v != second)))
            continue;
        uint8_t b[8];
        memcpy(b, &v, 8);
        for (uint32_t k = 0; k < 8; k++)
            if (row->desc_ptr + k >= at && row->desc_ptr + k < at + bytes)
                want[row->desc_ptr + k - at] = b[k];
        shown[r] = v == second;
    }
}

/* A later run of the loader: the menu block's rows are taken over only when the code's word MENU is the block the
 * launch block names and the block holds what this build would write there (the rows' values left out, the rows' text
 * objects at either of their descriptions: wait_attach). It never fills a block and never writes MENU */
static void menu_attach(const struct ng_game *game, const struct ng_gametab *t, int route)
{
    menu_places(game);
    if (!menu_has_rows(t))
        return;
    uint64_t word = 0;
    struct ng_launch l;
    memset(&l, 0, sizeof l);
    S.menu = NG_MB_REFUSED;
    if (S.io.rd(S.io.pid, S.io.base + t->menu_word_at, &word, 8) != 0 || S.io.rd(S.io.pid, S.launch_at, &l, sizeof l) != 0 ||
        l.magic != NG_LAUNCH_MAGIC) {
        MB_WHY("refused: the code's word MENU or the launch block could not be read");
        return;
    }
    if (!word) {
        MB_WHY("refused: an earlier run of the loader %s; its rows stay out until the game starts again (a later run never "
               "fills a block)", l.menu_at ? "took the block but did not publish its rows" : "took no menu block");
        return;
    }
    if (route || word != l.menu_at) {
        MB_WHY("refused: the code's word MENU (%#llx) is not the launch block's menu block (%#llx): the rows in it are "
               "left as they are and not kept in step", (unsigned long long)word, (unsigned long long)l.menu_at);
        return;
    }
    S.menu_at = word;
    S.menu_want = l.menu_bytes;
    uint8_t shown[NG_GT_ROWS] = { 0 };
    for (unsigned i = 0; i < t->menu_chunks; i++) {
        const struct ng_gametab_chunk *c = &t->menu_chunk[i];
        if (menu_piece(t, c, mbuf, 0) != 0 || S.io.rd(S.io.pid, S.menu_at + c->at, have, c->bytes) != 0)
            goto differs;
        for (unsigned r = 0; r < t->rows; r++) { /* the values are the player's */
            const struct ng_gametab_row *row = &t->row[r];
            if (row->space && row->word >= c->at && row->word + 4 <= c->at + c->bytes)
                memcpy(mbuf + (row->word - c->at), have + (row->word - c->at), 4);
            /* and the rows' defaults the earlier run's: row_defaults writes the preset's on this console over the
             * generated ones (a Pro with AUTO, any other preset, HDR output), and a block that differed there was not
             * taken over */
            if (row->space && row->dflt && row->dflt >= c->at && row->dflt + 8 <= c->at + c->bytes)
                memcpy(mbuf + (row->dflt - c->at), have + (row->dflt - c->at), 8);
        }
        wait_attach(t, mbuf, c->at, c->bytes, 1, S.menu_at, S.menu_at, shown);
        if (memcmp(mbuf, have, c->bytes))
            goto differs;
    }
    for (unsigned r = 0; r < t->rows; r++)
        if (t->row[r].space) {
            S.last[r] = 0;
            if (S.io.rd(S.io.pid, S.menu_at + t->row[r].word, &S.last[r], t->row[r].bytes) != 0)
                goto differs;
            S.prev[r] = S.last[r];
        }
    S.io.rd(S.io.pid, S.io.base + t->mcalls_at, &S.mcalls, 4);
    for (unsigned r = 0; r < t->rows && r < NG_GT_ROWS; r++)
        if (t->row[r].space)
            S.wait_shown[r] = shown[r];
    S.menu = NG_MB_LIVE;
    MB_WHY("live at %#llx: taken over from an earlier run of the loader", (unsigned long long)S.menu_at);
    return;
differs:
    S.menu_at = 0;
    MB_WHY("refused: the block at %#llx does not hold what this build writes there: its rows are left as they are and "
           "not kept in step", (unsigned long long)word);
}

void ng_gametab_attach(const struct ng_game *game, const struct ng_patch_io *io)
{
    begin(io);
    image_begin("the game was already running when the loader came: the hook is written only at a game start");
    const struct ng_gametab *t = tab_for(game);
    S.game = game;
    S.tab = t; /* as at a launch: the game's own row pool is read (ng_gametab_menu_open) also when no code is taken over */
    /* nothing is written into a running game: only rows an earlier run of the loader put in are taken over */
    snprintf(S.why, sizeof S.why, "the game was already running when the loader came");
    const struct ng_gametab_chunk *text = t ? hook(t, 1) : NULL, *tab = t ? hook(t, 0) : NULL;
    uint8_t site[16];
    if (!text || !tab || text->bytes > sizeof site || tab->bytes > sizeof site || t->rows > NG_GT_ROWS ||
        t->chunks > NG_GT_CHUNKS || io->rd(io->pid, io->base + text->at, site, text->bytes) != 0)
        return;
    /* the code is where the text site jumps; the layout is the one whose tab site the game holds */
    int32_t rel;
    memcpy(&rel, site + 1, 4);
    const uint32_t at = (uint32_t)((int64_t)text->at + 5 + rel - t->text_hook);
    if (site[0] != text->now[0] || at < game->pad_lo || at + t->code_bytes > game->pad_hi)
        return;
    if (io->rd(io->pid, io->base + tab->at, site, tab->bytes) != 0)
        return;
    const int route = !memcmp(site, tab->was, tab->bytes);
    static struct ng_patch_line line[NG_GT_CHUNKS];
    unsigned lines = 0;
    if (build(t, io->base, at, route, line, &lines) != 0)
        return;
    /* the image rows' text objects may point at their second descriptions in the block the code's word MENU names: the
     * block itself is checked below (menu_attach) */
    uint64_t menu_word = 0;
    if (route || !t->menu_word_at || io->rd(io->pid, io->base + t->menu_word_at, &menu_word, 8) != 0)
        menu_word = 0;
    uint8_t shown[NG_GT_ROWS] = { 0 };
    for (unsigned i = 0, k = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (!at_launch(c, route))
            continue;
        const struct ng_patch_line *l = &line[k++];
        if (c->kind == NG_GT_VALUES || (t->calls_at >= c->at && t->calls_at < c->at + c->bytes) ||
            (t->gwords_at >= c->at && t->gwords_at < c->at + c->bytes) ||
            (t->image && t->image->words_at >= c->at && t->image->words_at < c->at + c->bytes))
            continue; /* the values are the player's, the counters, the context, the second tab's and the pause image's
                       * words the code's */
        if (l->bytes > sizeof have || io->rd(io->pid, io->base + l->at, have, l->bytes) != 0)
            return;
        memcpy(mbuf, l->now, l->bytes);
        for (uint32_t k = 0; t->menu_word_at && k < 16; k++) /* MENU and MCALLS: the loader's and the code's */
            if (t->menu_word_at + k >= l->at && t->menu_word_at + k < l->at + l->bytes)
                mbuf[t->menu_word_at + k - l->at] = have[t->menu_word_at + k - l->at];
        for (uint32_t k = 0; k < t->rows; k++) /* RESETS: the code's counts */
            if (t->resets_at + k >= l->at && t->resets_at + k < l->at + l->bytes)
                mbuf[t->resets_at + k - l->at] = have[t->resets_at + k - l->at];
        /* the rows' defaults: the earlier run's (row_defaults: the preset's on this console, written over the generated
         * ones). Compared with this build's, a Pro with the preset AUTO, any other preset or HDR output made the later
         * run refuse the whole tab ("the game was already running when the loader came"): rows and settings.txt out
         * of step for that game */
        for (uint32_t k = 0; k < t->rows; k++) {
            const struct ng_gametab_row *row = &t->row[k];
            if (!row->space && row->dflt && row->dflt >= l->at && row->dflt + 8 <= l->at + l->bytes)
                memcpy(mbuf + (row->dflt - l->at), have + (row->dflt - l->at), 8);
        }
        wait_attach(t, mbuf, l->at, l->bytes, 0, io->base, menu_word, shown);
        if (memcmp(have, mbuf, l->bytes))
            return;
    }
    for (unsigned r = 0; r < t->rows; r++)
        if (!t->row[r].space && io->rd(io->pid, io->base + t->row[r].word, &S.last[r], t->row[r].bytes) != 0)
            return;
    menu_attach(game, t, route);
    for (unsigned r = 0; r < t->rows && r < NG_GT_ROWS; r++) {
        if (t->row[r].space || !shown[r])
            continue;
        if (S.menu != NG_MB_LIVE) { /* a second description in a block not taken over: not what this build leaves */
            snprintf(S.why, sizeof S.why, "refused: the text object of the row %s points into NG's menu block, which is "
                     "not taken over", t->row[r].name);
            return;
        }
        S.wait_shown[r] = 1;
    }
    memcpy(S.prev, S.last, sizeof S.prev);
    io->rd(io->pid, io->base + t->calls_at, &S.calls, 4);
    S.calls_seen = S.calls;
    S.tab = t;
    S.route = route;
    S.code_at = at;
    S.added = 1;
    G.taken_over = 1; /* FGNG Graphics' kept rows: this start's values are what the game holds now, but where an
                       * earlier run may have applied a line */
    snprintf(S.why, sizeof S.why, "put in by an earlier run of the loader");
    /* the second tab as an earlier run left it: its word GTAB, and the game's words */
    uint32_t w[GW_WORDS] = { 0 };
    S.graphics_used = ~0u;
    if (route == 0 && io->rd(io->pid, io->base + t->gwords_at, w, sizeof w) == 0) {
        S.gcalls = w[GW_CALLS], S.gtabs = w[GW_TABS];
        if (w[GW_TAB] == GTAB_ON) {
            S.graphics = NG_GR_ON;
            S.graphics_whole = 1;
            for (unsigned i = 0; i < t->chunks; i++) {
                const struct ng_gametab_chunk *c = &t->chunk[i];
                if (c->route == NG_GT_GRAPHICS && (c->bytes > sizeof have || io->rd(io->pid, io->base + c->at, have, c->bytes) != 0 ||
                                                    !memcmp(have, c->now, c->bytes)))
                    S.graphics_whole = 0;
            }
            S.graphics_all = prune_read(t);
            snprintf(S.graphics_why, sizeof S.graphics_why, "on: an earlier run of the loader turned the tab \"%s\" on (%s, %s)",
                     t->graphics_tab_title, S.graphics_whole ? "the whole Graphics page" : "without the game's first Graphics structure",
                     S.graphics_all == 0 ? "only the rows of use on a PS5" : S.graphics_all == 1 ? "every row" : "some rows hidden");
        } else if (w[GW_TAB] == GTAB_TURNED_OFF) {
            S.graphics = NG_GR_TURNED_OFF;
            snprintf(S.graphics_why, sizeof S.graphics_why, "turned off by an earlier run of the loader (a build of the "
                     "Graphics page took more rows than counted): it stays off until the game starts again");
        } else if (NG_SW(&S.cfg, menu_graphics)) {
            S.graphics = NG_GR_WAIT;
            snprintf(S.graphics_why, sizeof S.graphics_why, "waiting: the game's row pool was not read yet");
        }
    }
    for (unsigned i = 0; i < t->chunks; i++) { /* the larger pool: only the launch puts it in */
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->route == NG_GT_CAPACITY && c->bytes <= sizeof have && io->rd(io->pid, io->base + c->at, have, c->bytes) == 0)
            S.grow = !memcmp(have, c->now, c->bytes) ? NG_GROW_SEEN : S.graphics != NG_GR_OFF ? NG_GROW_NOT_SEEN : S.grow;
    }
    image_attach(t);
}

/* a changed row counts only when two ticks in a row read it: a tick that cannot be taken breaks the run */
static void forget_pending(void)
{
    memset(S.pending_set, 0, sizeof S.pending_set);
}

/* a watched row as a look of the live menu found it (ng_gametab_turned_on): Off, or On after an Off */
static void turn_seen(unsigned r, uint32_t w)
{
    if (!S.watched[r])
        return;
    if (!w)
        S.off_seen[r] = 1;
    else if (S.off_seen[r])
        S.off_seen[r] = 0, S.turned_on[r] = 1, S.turns++;
}

/* NG wrote the row (the settings in it): what the looks found before is not the player's turn */
static void turn_forget(unsigned r)
{
    S.off_seen[r] = 0, S.turned_on[r] = 0;
}

/* FGNG's text hook still jumps to FGNG's code: the game answers as a live one. The site is zeroed before its read,
 * so an empty copy from a game whose memory is going never passes */
static int hook_answers(const struct ng_gametab *t)
{
    const struct ng_gametab_chunk *text = hook(t, 1);
    uint8_t site[16] = { 0 };
    int32_t rel;
    if (!text || text->bytes > sizeof site || text->bytes < 5 || S.io.rd(S.io.pid, S.io.base + text->at, site, text->bytes) != 0)
        return 0;
    memcpy(&rel, site + 1, 4);
    return site[0] == text->now[0] && (uint32_t)((int64_t)text->at + 5 + rel - t->text_hook) == S.code_at;
}

/* the rows show the settings; nothing is read from them as the player's. A game whose memory is going answers a read
 * with an empty copy, and the zeros left in the buffer would differ from most settings: nothing is written unless
 * FGNG's hook answers on a read before the rows' reads and on one after them. Returns how many rows differed, or -1
 * when the game did not answer so and nothing was written */
static int push_rows(const struct ng_gametab *t, const struct ng_cfg *cfg)
{
    uint32_t now[NG_GT_ROWS];
    memset(now, 0, sizeof now);
    if (!hook_answers(t))
        return -1;
    for (unsigned r = 0; r < t->rows; r++)
        if (row_live(&t->row[r]) && S.io.rd(S.io.pid, row_at(&t->row[r]), &now[r], t->row[r].bytes) != 0)
            return -1;
    if (!hook_answers(t))
        return -1;
    int differed = 0;
    for (unsigned r = 0; r < t->rows; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        if (!row_live(row))
            continue;
        const uint32_t want = to_row(row, *field((struct ng_cfg *)cfg, row));
        if (now[r] != want) {
            differed++;
            S.io.wr(S.io.pid, row_at(row), &want, row->bytes);
        }
        S.last[r] = S.prev[r] = want;
    }
    return differed;
}


/* the blob took the block: its address checked, all zero, its content written and read back; MENU stays 0 */
static void menu_fill(const struct ng_gametab *t)
{
    struct ng_launch l;
    memset(&l, 0, sizeof l);
    if (S.io.rd(S.io.pid, S.launch_at, &l, sizeof l) != 0 || l.magic != NG_LAUNCH_MAGIC)
        return; /* not answered as a live game: a later look */
    if (!l.menu_taken)
        return;
    S.menu_rc = l.menu_rc;
    if (l.menu_rc != 0 || !l.menu_at) {
        S.menu = NG_MB_REFUSED;
        if (l.menu_rc == 1)
            MB_WHY("refused: not asked for by the launch blob, NG's own memory was not taken at this start");
        else
            MB_WHY("refused: the system did not give it (answer %#x)", (unsigned)l.menu_rc);
        return;
    }
    if (!ng_access_region_ok(l.menu_at, l.menu_bytes, S.menu_want, 0x20000, S.img_lo, S.img_hi, S.blk_lo, S.blk_hi) ||
        t->menu_content > S.menu_want) {
        S.menu = NG_MB_REFUSED;
        MB_WHY("refused: the launch block names a block at %#llx of %#llx bytes, which is not one NG asked for",
               (unsigned long long)l.menu_at, (unsigned long long)l.menu_bytes);
        return;
    }
    if (!hook_answers(t))
        return;
    S.menu_at = l.menu_at;
    if (!menu_has_rows(t)) { /* asked for the pause image alone: its part is checked when the image is built */
        S.img_block = S.menu_at;
        S.menu = NG_MB_NONE;
        S.menu_why[0] = 0;
        return;
    }
    for (unsigned i = 0; i < t->menu_chunks; i++) { /* a fresh block: all zero (a buffer an empty copy leaves is not) */
        const struct ng_gametab_chunk *c = &t->menu_chunk[i];
        memset(have, 0xa5, sizeof have);
        if (c->bytes > sizeof have || S.io.rd(S.io.pid, S.menu_at + c->at, have, c->bytes) != 0 || memcmp(have, zero, c->bytes)) {
            S.menu = NG_MB_REFUSED;
            MB_WHY("refused: the block at %#llx is not all zero at +%#x: nothing written into it",
                   (unsigned long long)S.menu_at, c->at);
            return;
        }
    }
    for (unsigned i = 0; i < t->menu_chunks; i++) {
        const struct ng_gametab_chunk *c = &t->menu_chunk[i];
        memset(have, 0xa5, sizeof have);
        if (menu_piece(t, c, mbuf, 1) != 0 || S.io.wr(S.io.pid, S.menu_at + c->at, mbuf, c->bytes) != 0 ||
            S.io.rd(S.io.pid, S.menu_at + c->at, have, c->bytes) != 0 || memcmp(have, mbuf, c->bytes)) {
            S.menu = NG_MB_REFUSED;
            MB_WHY("refused: the block at %#llx could not be written at +%#x (or did not read back): MENU stays 0",
                   (unsigned long long)S.menu_at, c->at);
            return;
        }
    }
    for (unsigned r = 0; r < t->rows; r++)
        if (t->row[r].space)
            S.last[r] = S.prev[r] = to_row(&t->row[r], *field(&S.cfg, &t->row[r]));
    S.menu = NG_MB_FILLED;
    S.img_block = S.menu_at; /* the pause image's part (after the rows' content) is checked when the image is built */
    MB_WHY("filled at %#llx and read back; waiting for the game's row pool", (unsigned long long)S.menu_at);
}

/* filled: MENU written last, with the Settings menu closed and the pool large enough for every row and header */
static void menu_publish(const struct ng_gametab *t)
{
    pool_look(t);
    if (S.pool_state != 2) {
        MB_WHY("filled at %#llx; waiting: the game's row pool is %s", (unsigned long long)S.menu_at,
               S.pool_state ? "not as NG reads it" : "not made yet");
        return;
    }
    const uint32_t need = t->rows + t->sections + t->graphics_margin;
    if (S.pool_rows < need) {
        S.menu = NG_MB_REFUSED;
        MB_WHY("refused: the game's row pool holds %u rows; with the block's rows FGNG's page needs %u (%u rows, %u section "
               "headers, %u kept free)", S.pool_rows, need, t->rows, t->sections, t->graphics_margin);
        return;
    }
    if (S.pool_used) {
        MB_WHY("filled at %#llx; waiting for the Settings menu to close (%u rows of the game's row pool in use)",
               (unsigned long long)S.menu_at, S.pool_used);
        return;
    }
    if (!hook_answers(t))
        return;
    const uint64_t v = S.menu_at;
    uint64_t back = 0;
    if (S.io.wr(S.io.pid, S.io.base + t->menu_word_at, &v, 8) != 0 ||
        S.io.rd(S.io.pid, S.io.base + t->menu_word_at, &back, 8) != 0 || back != v) {
        const uint64_t none = 0;
        S.io.wr(S.io.pid, S.io.base + t->menu_word_at, &none, 8);
        S.menu = NG_MB_REFUSED;
        MB_WHY("refused: the code's word MENU could not be written");
        return;
    }
    S.menu = NG_MB_LIVE;
    MB_WHY("live at %#llx: its rows show from the next opening of the Settings menu", (unsigned long long)S.menu_at);
}

/* the menu block, one step a poll: after the launch only (a later run takes it over or leaves it, menu_attach) */
static void menu_step(const struct ng_gametab *t)
{
    if (S.menu == NG_MB_ASKED)
        menu_fill(t);
    if (S.menu == NG_MB_FILLED)
        menu_publish(t);
}

static int write_settings(const struct ng_cfg *cfg, const uint8_t *changed, int hide);

/* The page built again before a changed row's second read. A row whose word still holds the value the tick before
 * read is that second read (the build left the player's value in it): taken into S.cfg and settings.txt, as the tick
 * takes it. Read as push_rows reads, between two answers of FGNG's hook. Returns the rows taken */
static unsigned take_pending(const struct ng_gametab *t)
{
    uint32_t now[NG_GT_ROWS];
    uint8_t changed[NG_GT_ROWS] = { 0 };
    unsigned waiting = 0, taken = 0;
    for (unsigned r = 0; r < t->rows; r++)
        waiting += S.pending_set[r];
    if (!S.calls_seen || !waiting || !hook_answers(t))
        return 0;
    for (unsigned r = 0; r < t->rows; r++) {
        now[r] = 0;
        /* at the row's own word: a menu block row (space 1) is not in the game's image */
        if (S.pending_set[r] && row_live(&t->row[r]) &&
            S.io.rd(S.io.pid, row_at(&t->row[r]), &now[r], t->row[r].bytes) != 0)
            return 0;
    }
    if (!hook_answers(t))
        return 0;
    for (unsigned r = 0; r < t->rows; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        if (!S.pending_set[r] || !row_live(row) || now[r] != S.pending[r] || now[r] < (uint32_t)row->min ||
            now[r] > (uint32_t)row->max)
            continue;
        S.pending_set[r] = 0;
        const int32_t v = from_row(row, now[r]);
        if (*field(&S.cfg, row) != v) {
            *field(&S.cfg, row) = v;
            changed[r] = 1;
            taken++;
            S.from_menu++;
        }
    }
    if (taken && write_settings(&S.cfg, changed, 0) != 0)
        S.file_failed++;
    return taken;
}

/* ng_gametab_poll; `menu` 0 (ng_gametab_rows_tick) leaves the menu block as it is */
static enum ng_gametab_poll_result look(int menu)
{
    const struct ng_gametab *t = S.tab;
    if (!S.added || !t)
        return NG_GT_POLL_OFF;
    uint32_t calls = 0;
    if (S.io.rd(S.io.pid, S.io.base + t->calls_at, &calls, 4) != 0) {
        forget_pending();
        return NG_GT_POLL_REFUSED; /* the game is going */
    }
    /* The counter only grows while the game runs. 0 after a build, or less than before, means the page's memory went
     * (a closing game): nothing is written into it, and the last count stays for status.txt. */
    if (calls < S.calls_seen) {
        S.closing++;
        forget_pending();
        return NG_GT_POLL_REFUSED;
    }
    S.calls = calls;
    if (menu)
        menu_step(t); /* the game answers as a live one */
    S.io.rd(S.io.pid, S.io.base + t->tabs_at, &S.tabs, 4);
    if (S.menu == NG_MB_LIVE)
        S.io.rd(S.io.pid, S.io.base + t->mcalls_at, &S.mcalls, 4);
    if (calls == S.calls_seen && calls != 0)
        return NG_GT_POLL_BUILT; /* built, and not again since the last look */
    /* not built yet, or built again since the last look: the rows get the settings, with a change the build left in
     * its row taken first */
    S.took += take_pending(t);
    if (push_rows(t, &S.cfg) < 0) {
        S.closing++;
        forget_pending();
        return NG_GT_POLL_REFUSED;
    }
    /* built again before a changed row's second read, and the build changed the row: the settings went back in and
     * that change is lost (the page's build wins); status.txt counts it */
    for (unsigned r = 0; r < t->rows; r++) {
        S.lost += S.pending_set[r];
        turn_forget(r);
    }
    forget_pending();
    S.calls_seen = calls; /* not built yet: stays 0 */
    return NG_GT_POLL_SETTINGS;
}

enum ng_gametab_poll_result ng_gametab_poll(void)
{
    return look(1);
}

/* settings.txt with the lines of the changed switches replaced (or added); with `hide`, put behind a # instead (none
 * added), so each follows the preset again or NG's default; every other line stays */
static int write_settings(const struct ng_cfg *cfg, const uint8_t *changed, int hide)
{
    static char in[8192], out[8192 + 1024];
    const struct ng_gametab *t = S.tab;
    if (!S.settings[0])
        return -1;
    int fd = open(S.settings, O_RDONLY);
    if (fd < 0 && errno != ENOENT) /* a file that is there and cannot be opened is never replaced by the changed lines */
        return -1;
    /* a read that fills the buffer may have cut the file: 8192 bytes or more are refused, as loader/preset.c does */
    ssize_t n = fd >= 0 ? read(fd, in, sizeof in) : 0;
    if (fd >= 0)
        close(fd);
    if (n < 0 || n == (ssize_t)sizeof in)
        return -1;
    uint8_t done[NG_GT_ROWS] = { 0 };
    size_t o = 0;
    if (!n) { /* no file, or an empty one: the file NG makes here begins with the version line, as every file it writes
               * whole. Without it the next start would read the new lines as those of beta1's first-run file
               * (ng_settings_migrate) and put the player's Write Report Off behind a # */
        static const char mark[] = NG_SETTINGS_MARK_LINE;
        memcpy(out, mark, sizeof mark - 1);
        o = sizeof mark - 1;
    }
    /* by length, as the settings are parsed (common/ng_switch.c): a NUL byte in the file stops nothing, and every line
     * that does not change is copied as it is */
    for (char *p = in; p < in + n;) {
        char *end = memchr(p, '\n', (size_t)(in + n - p));
        const size_t len = end ? (size_t)(end - p) + 1 : (size_t)(in + n - p);
        const char *q = p;
        while (q < p + len && (*q == ' ' || *q == '\t'))
            q++;
        int hit = -1;
        for (unsigned r = 0; r < t->rows && hit < 0; r++) {
            const size_t k = strlen(t->row[r].name);
            if (changed[r] && (size_t)(p + len - q) > k && !memcmp(q, t->row[r].name, k) &&
                (q[k] == '=' || q[k] == ' ' || q[k] == '\t'))
                hit = (int)r;
        }
        if (hit >= 0 && hide) {
            if (len + 2 >= sizeof out - o)
                return -1;
            out[o++] = '#';
            memcpy(out + o, p, len);
            o += len;
            if (!end)
                out[o++] = '\n';
        } else if (hit >= 0) {
            const int w = snprintf(out + o, sizeof out - o, "%s=%d\n", t->row[hit].name,
                                   (int)*field((struct ng_cfg *)cfg, &t->row[hit]));
            if (w < 0 || (size_t)w >= sizeof out - o)
                return -1;
            o += (size_t)w;
            done[hit] = 1;
        } else {
            if (len + 1 >= sizeof out - o)
                return -1;
            memcpy(out + o, p, len);
            o += len;
            if (!end)
                out[o++] = '\n';
        }
        p += len;
    }
    for (unsigned r = 0; r < t->rows && !hide; r++)
        if (changed[r] && !done[r]) {
            const int w = snprintf(out + o, sizeof out - o, "%s=%d\n", t->row[r].name, (int)*field((struct ng_cfg *)cfg, &t->row[r]));
            if (w < 0 || (size_t)w >= sizeof out - o)
                return -1;
            o += (size_t)w;
        }
    char tmp[sizeof S.settings + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", S.settings);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return -1;
    const ssize_t put = write(fd, out, o);
    close(fd);
    if (put != (ssize_t)o || rename(tmp, S.settings) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* The game's row pool, read only: how many rows it holds and how many are in use. An empty copy from a game whose
 * memory is going reads as no pool, or as one that is not as NG reads it */
static void pool_look(const struct ng_gametab *t)
{
    uint64_t q = 0;
    uint8_t h[0x30];
    memset(h, 0, sizeof h);
    const int got = t->pool_at && S.io.rd(S.io.pid, S.io.base + t->pool_at, &q, 8) == 0;
    S.pool_none = got && !q;
    if (!got || !q || S.io.rd(S.io.pid, q, h, sizeof h) != 0) {
        S.pool_state = 0;
        return;
    }
    uint32_t size, rows, used, mark;
    memcpy(&size, h + 0x08, 4);
    memcpy(&rows, h + 0x0C, 4);
    memcpy(&used, h + 0x10, 4);
    memcpy(&mark, h + 0x28, 4);
    S.pool_size_seen = size, S.pool_mark_seen = mark;
    if (size != t->pool_row_bytes || mark != t->pool_mark || used > rows) {
        S.pool_state = 1;
        return;
    }
    S.pool_state = 2;
    S.pool_rows = rows, S.pool_used = used;
    memcpy(&S.pool_store, h, 8);
    if (used > S.pool_used_max)
        S.pool_used_max = used;
}

#define GR_WHY(...) snprintf(S.graphics_why, sizeof S.graphics_why, __VA_ARGS__)

/* the code's words for the second tab; a zeroed buffer, so an empty copy reads as all 0 */
static int gwords_read(const struct ng_gametab *t, uint32_t w[GW_WORDS])
{
    memset(w, 0, GW_WORDS * sizeof w[0]);
    return S.io.rd(S.io.pid, S.io.base + t->gwords_at, w, GW_WORDS * sizeof w[0]);
}

/* GTAB to `v`: the tab piece reads it each time the game builds its tab list (the Settings menu opens) */
static int gtab_set(const struct ng_gametab *t, uint32_t v)
{
    uint32_t back = ~v;
    return S.io.wr(S.io.pid, S.io.base + t->gwords_at + 4 * GW_TAB, &v, 4) == 0 &&
                   S.io.rd(S.io.pid, S.io.base + t->gwords_at + 4 * GW_TAB, &back, 4) == 0 && back == v
               ? 0
               : -1;
}

/* A game word of the second tab as the game ships it (ng = 0) or as NG writes it (ng = 1), with the game's base added
 * to its pointers: the game's own (wptrs) or the ones into NG's data (ptrs). c->bytes is at most 16 (checked first) */
static void game_word(const struct ng_gametab_chunk *c, int ng, uint8_t *out)
{
    const uint16_t *at = ng ? c->ptrs : c->wptrs;
    const unsigned n = ng ? c->ptr_count : c->wptr_count;
    memcpy(out, ng ? c->now : c->was, c->bytes);
    for (unsigned k = 0; k < n; k++) {
        uint64_t v;
        if (at[k] + 8u > c->bytes)
            continue;
        memcpy(&v, out + at[k], 8);
        v += S.io.base;
        memcpy(out + at[k], &v, 8);
    }
}

/* the second tab's words written while the game runs: the first Graphics structure's, and the rows hidden or bounded */
static int second_tab_word(const struct ng_gametab_chunk *c)
{
    return c->route == NG_GT_GRAPHICS || c->route == NG_GT_PRUNE;
}

/* Every game word of `route` to NG's bytes (ng = 1) or the game's (ng = 0), each read back. Returns 0, or -1 at the
 * first that could not be written (its place in *bad) */
static int words_set(const struct ng_gametab *t, int route, int ng, uint32_t *bad)
{
    uint8_t want[16], now[16];
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->route != route || c->kind != NG_GT_GAME || !c->was || c->bytes > sizeof want)
            continue;
        game_word(c, ng, want);
        memset(now, 0, sizeof now);
        if (S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) == 0 && !memcmp(now, want, c->bytes))
            continue; /* already so */
        memset(now, 0, sizeof now);
        if (S.io.wr(S.io.pid, S.io.base + c->at, want, c->bytes) != 0 ||
            S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) != 0 || memcmp(now, want, c->bytes)) {
            *bad = c->at;
            return -1;
        }
    }
    return 0;
}

/* The PRUNE words for menu_graphics_all = `all`: 1 the game's bytes (every row), 0 NG's (only the rows of use on a
 * PS5, with their ranges). Only while no Graphics page is alive (the Settings menu closed). A write that fails puts
 * the game's bytes back: the page is then as the game ships it. Returns 0, or -1 (the word's place in *bad) */
static int prune_set(const struct ng_gametab *t, int all, uint32_t *bad)
{
    if (words_set(t, NG_GT_PRUNE, !all, bad) == 0) {
        S.graphics_all = all;
        return 0;
    }
    uint32_t again = 0;
    S.graphics_all = words_set(t, NG_GT_PRUNE, 0, &again) == 0 ? 1 : -1;
    return -1;
}

/* the PRUNE words as the game holds them: 0 all NG's, 1 all the game's, -1 neither or not read */
static int prune_read(const struct ng_gametab *t)
{
    uint8_t now[16], want[16];
    int ng = 1, game = 1;
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->route != NG_GT_PRUNE)
            continue;
        memset(now, 0, sizeof now);
        if (c->kind != NG_GT_GAME || !c->was || c->bytes > sizeof now || S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) != 0)
            return -1;
        game_word(c, 1, want);
        ng &= !memcmp(now, want, c->bytes);
        game_word(c, 0, want);
        game &= !memcmp(now, want, c->bytes);
    }
    return ng ? 0 : game ? 1 : -1;
}

/* the Settings menu is closed and the pool has room. The rows of no use on a PS5 leave the page first and some rows
 * get their range (the PRUNE words; every row with menu_graphics_all = 1). Without room for the whole page the game's
 * first Graphics structure leaves the page too (with room, it is put back if an earlier run of the loader had taken it
 * off: no Graphics page is alive while GTAB is not 1 and the menu is closed). Then GTAB = 1. Every game word is read
 * first and must hold the game's bytes or NG's; a game that stops answering in between leaves everything for a later
 * tick */
static void graphics_on(const struct ng_gametab *t, int whole)
{
    uint8_t now[16], was[16], ng[16];
    int any = 0;
    const struct ng_gametab_chunk *odd = NULL;
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (!second_tab_word(c))
            continue;
        memset(now, 0, sizeof now);
        if (c->kind != NG_GT_GAME || !c->was || c->bytes > sizeof now || S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) != 0)
            return;
        game_word(c, 0, was);
        game_word(c, 1, ng);
        if (!odd && memcmp(now, was, c->bytes) && memcmp(now, ng, c->bytes))
            odd = c;
        any |= c->route == NG_GT_GRAPHICS;
    }
    if (!hook_answers(t))
        return; /* the reads may be an empty copy */
    if (!any || odd) {
        S.graphics = NG_GR_REFUSED;
        if (!any)
            GR_WHY("refused: this game's table has no word for the game's first Graphics structure");
        else if (odd->route == NG_GT_GRAPHICS)
            GR_WHY("refused: the game's word that takes its first Graphics structure off the page holds neither the game's "
                   "bytes nor NG's (another mod?)");
        else
            GR_WHY("refused: the game's word at %#x that hides a Graphics row or gives it its range holds neither the "
                   "game's bytes nor NG's (another mod?)", odd->at);
        return;
    }
    const int all = NG_SW(&S.cfg, menu_graphics_all) != 0;
    uint32_t bad = 0;
    if (prune_set(t, all, &bad) != 0) {
        S.graphics = NG_GR_REFUSED;
        GR_WHY("refused: the game's word at %#x that hides a Graphics row or gives it its range could not be written "
               "(the game's bytes %s)", bad, S.graphics_all == 1 ? "were put back" : "could not all be put back");
        return;
    }
    for (unsigned i = 0; i < t->chunks; i++) {
        const struct ng_gametab_chunk *c = &t->chunk[i];
        if (c->route != NG_GT_GRAPHICS)
            continue;
        const uint8_t *want = whole ? c->was : c->now;
        memset(now, 0, sizeof now);
        if (S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) == 0 && !memcmp(now, want, c->bytes))
            continue; /* already so */
        memset(now, 0, sizeof now);
        if (S.io.wr(S.io.pid, S.io.base + c->at, want, c->bytes) != 0 ||
            S.io.rd(S.io.pid, S.io.base + c->at, now, c->bytes) != 0 || memcmp(now, want, c->bytes)) {
            S.io.wr(S.io.pid, S.io.base + c->at, c->now, c->bytes); /* off the page: that can only leave rows out */
            S.graphics = NG_GR_REFUSED;
            GR_WHY("refused: the game's word at %#x could not be written", c->at);
            return;
        }
    }
    if (gtab_set(t, GTAB_ON) != 0) {
        gtab_set(t, 0);
        S.graphics = NG_GR_REFUSED;
        GR_WHY("refused: the code's word that adds the tab could not be written");
        return;
    }
    S.graphics = NG_GR_ON;
    S.graphics_whole = whole;
    S.graphics_used = ~0u;
    const char *rows = all ? "every row (menu_graphics_all=1)" : "only the rows of use on a PS5";
    if (whole)
        GR_WHY("on: the tab \"%s\" shows the whole Graphics page, %s, from the next opening of the Settings menu (the "
               "game's row pool holds %u rows; the page takes %u at most)", t->graphics_tab_title, rows, S.pool_rows,
               t->graphics_rows_full);
    else
        GR_WHY("on: the tab \"%s\" shows the Graphics page without the game's first Graphics structure, %s, from the "
               "next opening of the Settings menu (the game's row pool holds %u rows, the whole page needs %u; without "
               "it the page takes %u at most)", t->graphics_tab_title, rows, S.pool_rows,
               t->graphics_rows_full + t->graphics_margin, t->graphics_rows);
}

/* Once a tick, after a poll that found the game alive: the pool for status.txt; the second tab turned on when the
 * pool has room and the Settings menu is closed, off when the setting says 0, and checked after each build of the
 * Graphics page */
static void graphics_step(const struct ng_gametab *t)
{
    uint32_t w0[GW_WORDS], w1[GW_WORDS];
    int gw = gwords_read(t, w0) == 0;
    pool_look(t);
    /* the words did not move while the pool was read: the pool holds the page built last (or nothing, closed) */
    gw = gw && gwords_read(t, w1) == 0 && !memcmp(w0, w1, sizeof w0) && hook_answers(t);
    if (gw)
        S.gcalls = w1[GW_CALLS], S.gtabs = w1[GW_TABS];
    if (!NG_SW(&S.cfg, menu_graphics)) {
        if (S.graphics == NG_GR_ON && gw && w1[GW_TAB] == GTAB_ON) {
            if (gtab_set(t, 0) == 0) {
                S.graphics = NG_GR_OFF;
                GR_WHY("off: menu_graphics=0; the tab \"%s\" goes at the next opening of the Settings menu",
                       t->graphics_tab_title);
            }
        } else if (S.graphics == NG_GR_WAIT) {
            S.graphics = NG_GR_OFF;
            GR_WHY("off (menu_graphics=0)");
        }
        return;
    }
    if (S.graphics == NG_GR_OFF) { /* turned on in settings.txt while the game runs */
        S.graphics = S.route ? NG_GR_REFUSED : NG_GR_WAIT;
        GR_WHY("%s", S.route ? "refused: menu_page=1 puts FGNG's rows on the Display tab with no tab hook, and it wins "
                               "over menu_graphics=1"
                             : "waiting: the game's row pool was not read yet");
    }
    if (S.graphics == NG_GR_ON) {
        /* menu_graphics_all changed in settings.txt (or an earlier run left the rows otherwise): taken while the
         * Settings menu is closed, so no Graphics page is alive */
        const int all = NG_SW(&S.cfg, menu_graphics_all) != 0;
        uint32_t bad = 0;
        if (all != S.graphics_all && gw && S.pool_state == 2 && !S.pool_used) {
            if (prune_set(t, all, &bad) == 0)
                GR_WHY("on: the tab \"%s\" shows %s from the next opening of the Settings menu", t->graphics_tab_title,
                       all ? "every row of the Graphics page (menu_graphics_all=1)" : "only the Graphics rows of use on a PS5");
            else if (gtab_set(t, GTAB_TURNED_OFF) == 0) {
                S.graphics = NG_GR_TURNED_OFF;
                GR_WHY("turned off: the game's word at %#x that hides a Graphics row or gives it its range could not be "
                       "written: the tab \"%s\" goes at the next opening of the Settings menu and stays off until the game "
                       "starts again", bad, t->graphics_tab_title);
            }
            return;
        }
        if (!gw || S.pool_state != 2 || w1[GW_LAST] != t->page_graphics || !w1[GW_CALLS] || !S.pool_used)
            return;
        /* the Graphics page was built last and is alive: every row in use is its own */
        if (S.graphics_used == ~0u || S.pool_used > S.graphics_used)
            S.graphics_used = S.pool_used;
        const uint32_t most = S.graphics_whole ? t->graphics_rows_full : t->graphics_rows;
        if (S.pool_used > most && gtab_set(t, GTAB_TURNED_OFF) == 0) {
            S.graphics = NG_GR_TURNED_OFF;
            GR_WHY("turned off: right after a build of the Graphics page %u rows of the game's row pool were in use, more "
                   "than the %u counted: the tab \"%s\" goes at the next opening of the Settings menu and stays off until "
                   "the game starts again", S.pool_used, most, t->graphics_tab_title);
        }
        return;
    }
    if (S.graphics != NG_GR_WAIT)
        return;
    if (S.pool_state != 2) {
        if (S.pool_state)
            GR_WHY("waiting: the game's row pool is not as NG reads it (row size %#x, word +0x28 %#x)", S.pool_size_seen,
                   S.pool_mark_seen);
        else
            GR_WHY("waiting: the game's row pool is not made yet");
        return;
    }
    const uint32_t part = t->graphics_rows + t->graphics_margin, whole = t->graphics_rows_full + t->graphics_margin;
    if (S.pool_rows < part || S.pool_rows < t->rows + t->graphics_margin) {
        S.graphics = NG_GR_REFUSED;
        GR_WHY("refused: the game's row pool holds %u rows; the Graphics page without its first structure takes %u at "
               "most, and %u are kept free", S.pool_rows, t->graphics_rows, t->graphics_margin);
        return;
    }
    if (S.pool_used) {
        GR_WHY("waiting for the Settings menu to close (%u rows of the game's row pool in use)", S.pool_used);
        return;
    }
    if (!gw)
        return;
    graphics_on(t, S.pool_rows >= whole);
}

#undef GR_WHY

/* ---- the pause menu's image (pause_image) ----
 *
 * The game's pause menu shows its "VI" mark as a texture of one of its texture dictionaries, and every request for it
 * comes through the game's texture lookup (struct ng_gametab_image). With pause_image = 1 or 2 the loader writes, in
 * the launch stop and on its own, first the code's word IMG_MODE and then a jump at the lookup's first byte into the
 * piece img_hook, all or none, and only where the lookup's first 9 bytes are as the game ships them. pause_image = 1,
 * the proof: the piece asks the game for one of the same dictionary's icons in place of the VI. pause_image = 2: the
 * piece answers with NG's own texture object, once the loader has built it (IMG_OBJ). The hook is taken out at NG's
 * stop (ng_gametab_image_out); the piece and NG's object stay for the game's life.
 *
 * Stage 2's object is made from the table alone (the template of the object, the game's descriptor words, the
 * texture's name) and NG's own texels, so it is built as soon as NG's menu block is taken, before the pause menu's
 * dictionary is loaded: the first opening of the menu already gets NG's image. NG's texels, descriptor, name entry and
 * object go into NG's menu block (after the rows' content, which must read all zero there), each read back. The
 * system's writes stay in the CPU's cache, which the GPU does not see, so NG's core is asked to flush that part of the
 * block (struct ng_shared flush_req), and only after it says so is IMG_OBJ written, last. NG's object holds no pointer
 * into the game's dictionary: it stays right when the dictionary goes.
 *
 * The live texture is still checked: once the dictionary is loaded (the menu opened) it is looked up as the game's own
 * lookup walks the texture store, and the live texture object, its descriptor and its name entry must be as NG read
 * them on the console (every byte the table marks, its pointers to itself, its name). A check that fails on two ticks
 * in a row (one tick can read the dictionary while the closing menu takes it down) withdraws NG's object: IMG_MODE goes
 * to 0 and the game shows its own VI from then on. The line pause_image= says whether NG's object is ready and not yet
 * checked, ready and checked, or withdrawn or refused, and why. With pause_image_step = 1 (a copy of the game's own
 * texels) the object needs the live texels, so it is built only after the check passed, and a failed check refuses it
 * before anything answers. Anything else not as expected refuses stage 2 for the game's life (IMG_OBJ stays 0).
 *
 * The picture: NG's mark FGNG on one line at the VI's top, in the look pause_image_style picks (the pink outline, the
 * mark as it has always been, or the sunset). The piece keeps the return address of the last request for the VI
 * (IMG_FROM) and the line names the call it belongs to (the table's callers: which path of the game draws the VI).
 *
 * The scale (200 % in a release build, the size the owner chose; in the debug build pause_image_scale, 200 by default,
 * 100 = off): the quad NG's image is drawn on is built by the game's quad maker, first right after path D's request and
 * again each time the draw command's size-only form rebuilds it at the element's own size, with no request for the
 * texture (work/reports/pause-v2/quad-size-2.md). So the scale sits in a second hook, at the quad maker's first byte
 * (route NG_GT_QUAD, the piece qm_hook), written with the lookup's in the same all-or-none write, after IMG_SCALE and
 * IMG_MODE 3, only where path D's function, the quad maker, the resize handler and the image maker's image class are as
 * NG read them and the quad maker's first 6 bytes are the game's; otherwise IMG_MODE is 2, no second hook, and the line
 * says why. img_hook (mode 3) answers as with 2 and keeps path D's fill style (IMG_FILL); qm_hook scales the width and
 * height of a call with that fill and NG's image (the caller's own copy, so each build once) by IMG_SCALE. Both pieces
 * keep a trace for the line pause_image_trace=. The second hook is taken out with the first at NG's stop. The picture
 * is then, with pause_image_step 0, the one-line mark laid out for the grown quad (2x; 3x only in the debug build, from
 * 250 up), whose top stays where the VI's is and which ends above the menu's rows; with the scale refused, the mark at
 * the VI's own size. */

/* a hook's chunk of the pause image: route NG_GT_IMAGE (the texture lookup's) or NG_GT_QUAD (the quad maker's) */
static const struct ng_gametab_chunk *hook_chunk(const struct ng_gametab *t, uint8_t route)
{
    for (unsigned i = 0; t->image && i < t->chunks; i++)
        if (t->chunk[i].kind == NG_GT_HOOK && t->chunk[i].route == route && t->chunk[i].bytes >= 5 &&
            t->chunk[i].bytes <= 16 && t->chunk[i].rel_count == 1 && t->chunk[i].rels[0] == 1)
            return &t->chunk[i];
    return NULL;
}

static const struct ng_gametab_chunk *image_chunk(const struct ng_gametab *t)
{
    return hook_chunk(t, NG_GT_IMAGE);
}

/* NG's bytes at the hook's site for the code at code_at */
static void image_site_now(const struct ng_gametab *t, const struct ng_gametab_chunk *c, uint32_t code_at, uint8_t *out)
{
    int32_t rel;
    memcpy(out, c->now, c->bytes);
    memcpy(&rel, out + 1, 4);
    rel = (int32_t)(rel + ((int64_t)code_at - (int64_t)t->code_origin));
    memcpy(out + 1, &rel, 4);
}

/* the pieces' counts, the last request's return address and the scale's trace; the counts only grow while the game
 * runs and the addresses are 0 only before their first write, so a read that comes back empty changes nothing */
static void image_counts(const struct ng_gametab *t)
{
    uint8_t w[IW_BYTES] = { 0 };
    if (S.io.rd(S.io.pid, S.io.base + t->image->words_at + IW_SEEN, w + IW_SEEN, IW_BYTES - IW_SEEN) != 0)
        return;
    uint32_t seen, answered, scaled, miss;
    uint64_t from, caller, qfrom;
    memcpy(&seen, w + IW_SEEN, 4);
    memcpy(&answered, w + IW_ANSWERED, 4);
    memcpy(&scaled, w + IW_SCALED, 4);
    memcpy(&miss, w + IW_QM_MISS, 4);
    memcpy(&from, w + IW_FROM, 8);
    memcpy(&caller, w + IW_CALLER, 8);
    memcpy(&qfrom, w + IW_QM_FROM, 8);
    if (seen > S.img_seen)
        S.img_seen = seen;
    if (answered > S.img_answered)
        S.img_answered = answered;
    if (scaled > S.img_scaled)
        S.img_scaled = scaled;
    if (miss > S.qm_miss)
        S.qm_miss = miss;
    if (from)
        S.img_from = from;
    if (caller) { /* written by img_hook with the frame, at path D's answer */
        S.img_caller = caller;
        memcpy(S.img_frame, w + IW_FRAME, IF_BYTES);
    }
    if (qfrom) { /* written by qm_hook with the size, at a scaled build */
        S.qm_from = qfrom;
        memcpy(S.qm_wh, w + IW_QM_WH, 8);
    }
}

/* read only: every check's bytes as the table has them; else the first that differs (its address), 0 = all as read */
static uint32_t image_code_differs(const struct ng_gametab_check *k, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        if (k[i].bytes > sizeof have)
            return k[i].at;
        memset(have, 0, k[i].bytes);
        if (S.io.rd(S.io.pid, S.io.base + k[i].at, have, k[i].bytes) != 0 || memcmp(have, k[i].was, k[i].bytes))
            return k[i].at;
    }
    return 0;
}

/* the scale with pause_image = 2 (200 % in a release build, pause_image_scale in the debug build; 100 there = off):
 * IMG_MODE 3 and the quad maker's hook only where path D's function, the quad maker, the resize handler and the image
 * maker's image class are as NG read them in the dump, and the quad maker's first bytes are the game's (or NG's hook
 * already); else IMG_MODE 2, no second hook, the mark at the VI's own size, and the line says why. 1 = armed */
#define SCALE_KEPT "the quad keeps the game's size, NG's mark the VI's (1x)"
static int image_scale_ok(const struct ng_gametab *t, const uint8_t *qnow)
{
    const struct ng_gametab_image *im = t->image;
    const struct ng_gametab_chunk *q = hook_chunk(t, NG_GT_QUAD);
    if (S.img_mode != 2 || S.img_scale <= 100)
        return 0;
    if (!im->quad || !im->quads || !im->quad_back || !q) {
        snprintf(S.img_scale_why, sizeof S.img_scale_why, "NG's quad at %d %% refused: this game's table has no quad to "
                 "scale; " SCALE_KEPT, S.img_scale);
        return 0;
    }
    const uint32_t at = image_code_differs(im->quad, im->quads);
    if (at) {
        snprintf(S.img_scale_why, sizeof S.img_scale_why, "NG's quad at %d %% refused: the game's code at %#x is not as NG "
                 "read it (path D's quad); " SCALE_KEPT, S.img_scale, at);
        return 0;
    }
    uint8_t site[16] = { 0 };
    if (S.io.rd(S.io.pid, S.io.base + q->at, site, q->bytes) != 0) {
        snprintf(S.img_scale_why, sizeof S.img_scale_why, "NG's quad at %d %% refused: the %u bytes at %#x (the quad "
                 "maker's first) cannot be read; " SCALE_KEPT, S.img_scale, q->bytes, q->at);
        return 0;
    }
    if (memcmp(site, q->was, q->bytes) && memcmp(site, qnow, q->bytes)) {
        snprintf(S.img_scale_why, sizeof S.img_scale_why, "NG's quad at %d %% refused: the %u bytes at %#x (the quad "
                 "maker's first) are not the game's (another mod, or another version of the game); " SCALE_KEPT,
                 S.img_scale, q->bytes, q->at);
        return 0;
    }
    return 1;
}

/* In the launch stop, after FGNG's pieces and the menu block's request: IMG_MODE, then the hook, all or none */
static void image_launch(const struct ng_gametab *t)
{
    if (!S.img_mode)
        return;
    const struct ng_gametab_image *im = t->image;
    const struct ng_gametab_chunk *c = image_chunk(t);
    if (!im || !c) {
        IM_WHY("this game's table has no pause image");
        return;
    }
    if (S.img_mode == 2) {
        const uint32_t at = image_code_differs(im->maker, im->makers);
        if (at) {
            IM_WHY("the game's code at %#x is not as NG read it (stage 2 answers through the game's own tail and image "
                   "maker): not written", at);
            return;
        }
        if (S.menu != NG_MB_ASKED) {
            IM_WHY("stage 2 needs NG's menu block, which was not asked for: %s", S.menu_why[0] ? S.menu_why : "no block");
            return;
        }
    }
    uint8_t site[16] = { 0 }, now[16];
    image_site_now(t, c, S.code_at, now);
    if (S.io.rd(S.io.pid, S.io.base + c->at, site, c->bytes) != 0) {
        IM_WHY("the %u bytes at %#x cannot be read: not written", c->bytes, c->at);
        return;
    }
    if (memcmp(site, c->was, c->bytes) && memcmp(site, now, c->bytes)) {
        IM_WHY("the %u bytes at %#x are not the game's (another mod, or another version of the game): not written",
               c->bytes, c->at);
        return;
    }
    /* the scale (IMG_MODE 3) only with its factor written before the mode that reads it, and the quad maker's hook
     * last, in the same write: all or none */
    const struct ng_gametab_chunk *q = hook_chunk(t, NG_GT_QUAD);
    uint8_t qnow[16] = { 0 };
    if (q)
        image_site_now(t, q, S.code_at, qnow);
    const int scaled = image_scale_ok(t, qnow);
    const uint32_t mode = scaled ? IMG_MODE_SCALE : (uint32_t)S.img_mode;
    const float factor = (float)S.img_scale / 100.0f;
    const struct ng_patch_line line[4] = { { im->words_at + IW_SCALE, 4, zero, (const uint8_t *)&factor },
                                           { im->words_at + IW_MODE, 4, zero, (const uint8_t *)&mode },
                                           { c->at, c->bytes, c->was, now },
                                           { q ? q->at : 0, q ? q->bytes : 0, q ? q->was : zero, qnow } };
    const struct ng_patch_def def = { "pause_image", "the pause menu's image: NG's hook at the game's texture lookup", "NG",
                                      0, 1, scaled ? 4 : 2, scaled ? line : line + 1 };
    char why[200];
    if (ng_patch_apply_def(&S.io, &def, why, sizeof why) == 3) {
        IM_WHY("%s", why);
        return;
    }
    S.img = NG_IM_IN;
    S.img_scaled_in = scaled;
    S.qm = scaled ? NG_IM_IN : NG_IM_OFF;
    if (S.img_mode == 2) {
        S.img2 = NG_I2_WAIT;
        I2_WHY("waiting: NG's menu block is not taken yet");
    }
}

/* A later run of the loader writes nothing: it reads what an earlier run left */
static void image_attach(const struct ng_gametab *t)
{
    const struct ng_gametab_chunk *c = t->image ? image_chunk(t) : NULL;
    uint8_t site[16] = { 0 }, now[16];
    if (!c)
        return;
    image_site_now(t, c, S.code_at, now);
    if (S.io.rd(S.io.pid, S.io.base + c->at, site, c->bytes) != 0 || memcmp(site, now, c->bytes)) {
        if (S.img_mode)
            IM_WHY("not in this game: a later run of the loader writes no hook (it comes at the game's next start)");
        return;
    }
    uint8_t w[IW_BYTES] = { 0 };
    if (S.io.rd(S.io.pid, S.io.base + t->image->words_at, w, sizeof w) != 0)
        return;
    uint32_t mode, checked;
    float factor;
    memcpy(&S.img_obj, w + IW_OBJ, 8);
    memcpy(&mode, w + IW_MODE, 4);
    memcpy(&checked, w + IW_CHECKED, 4);
    memcpy(&factor, w + IW_SCALE, 4);
    S.img = NG_IM_EARLIER;
    S.img_scaled_in = mode == IMG_MODE_SCALE;
    if (S.img_scaled_in) { /* stage 2 with NG's quad scaled: the earlier run's factor, and its quad maker's hook */
        mode = 2;
        S.img_scale = factor > 0.0f && factor < 10.0f ? (int)(factor * 100.0f + 0.5f) : 0;
        const struct ng_gametab_chunk *q = hook_chunk(t, NG_GT_QUAD);
        uint8_t qsite[16] = { 0 }, qnow[16];
        if (q)
            image_site_now(t, q, S.code_at, qnow);
        if (q && S.io.rd(S.io.pid, S.io.base + q->at, qsite, q->bytes) == 0 && !memcmp(qsite, qnow, q->bytes))
            S.qm = NG_IM_EARLIER;
        else {
            S.qm = NG_IM_NOT_IN;
            snprintf(S.qm_why, sizeof S.qm_why, "the quad maker's hook is not in this game (its site does not hold NG's "
                     "bytes): nothing scales the quad");
        }
    }
    S.img_mode = (int)mode;
    image_counts(t);
    if (mode == 2) {
        S.img2 = S.img_obj ? NG_I2_READY : NG_I2_REFUSED;
        S.img_checked = checked == 1;
        if (S.img_obj && S.img_checked)
            I2_WHY("ready, checked: at %#llx (built and checked by an earlier run of the loader)", (unsigned long long)S.img_obj);
        else if (S.img_obj)
            I2_WHY("ready, not yet checked against the game's own: at %#llx (built by an earlier run of the loader; a "
                   "later run does not check it)", (unsigned long long)S.img_obj);
        else
            I2_WHY("refused: the earlier run did not build it, or withdrew it, and a later run never builds it");
    } else if (mode == 0) {
        S.img2 = NG_I2_REFUSED;
        I2_WHY("not answering: IMG_MODE is 0, so the piece passes every request (an earlier run of the loader withdrew "
               "or refused NG's image, or NG's stop began to take the hook out)");
    }
}

/* the live texture object's dictionary entry: 0 found (*tex), 1 not there (the pause menu's dictionary not loaded),
 * 2 the dictionary has no such texture. Read as the game's own lookup reads it; a read that fails or comes back empty
 * reads as not there */
static int image_find(const struct ng_gametab_image *im, uint64_t *tex)
{
    const uint64_t b = S.io.base;
    uint32_t count = 0, stride = 0, head = 0xffffffffu;
    uint64_t buckets = 0, entries = 0, pool = 0;
    if (S.io.rd(S.io.pid, b + im->txd_count, &count, 4) || S.io.rd(S.io.pid, b + im->txd_buckets, &buckets, 8) ||
        S.io.rd(S.io.pid, b + im->txd_entries, &entries, 8) || S.io.rd(S.io.pid, b + im->txd_pool, &pool, 8) ||
        S.io.rd(S.io.pid, b + im->txd_stride, &stride, 4) || !count || !buckets || !entries || !pool || !stride ||
        S.io.rd(S.io.pid, buckets + 4 * (im->key % count), &head, 4))
        return 1;
    uint32_t value = 0xffffffffu;
    for (unsigned steps = 0; head != 0xffffffffu && steps < 64; steps++) {
        uint8_t e[16] = { 0 };
        uint64_t key;
        if (S.io.rd(S.io.pid, entries + 16ull * head, e, sizeof e))
            return 1;
        memcpy(&key, e, 8);
        if (key == im->key) {
            memcpy(&value, e + 8, 4);
            break;
        }
        memcpy(&head, e + 12, 4);
    }
    const uint32_t slot = value & 0x3fffffu;
    uint64_t dict = 0, hashes = 0, objects = 0;
    uint16_t n = 0;
    if (value == 0xffffffffu || slot == 0x3fffffu ||
        S.io.rd(S.io.pid, pool + (uint32_t)(slot * stride), &dict, 8) || !dict ||
        S.io.rd(S.io.pid, dict + im->dict_hashes, &hashes, 8) || S.io.rd(S.io.pid, dict + im->dict_count, &n, 2) ||
        S.io.rd(S.io.pid, dict + im->dict_objects, &objects, 8) || !n || !hashes || !objects)
        return 1;
    static uint32_t h[4096];
    if (n > sizeof h / sizeof h[0] || S.io.rd(S.io.pid, hashes, h, 4u * n))
        return 1;
    for (unsigned i = 0; i < n; i++)
        if (h[i] == im->hash) {
            *tex = 0;
            return S.io.rd(S.io.pid, objects + 8ull * i, tex, 8) || !*tex ? 1 : 0;
        }
    return 2;
}

static uint32_t image_joaat(const uint8_t *s, size_t n)
{
    uint32_t h = 0;
    for (size_t i = 0; i < n && s[i]; i++) {
        h += s[i];
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    return h + (h << 15);
}

/* `n` bytes into NG's menu block at `at`, in pieces of 4 KiB, each read back; 0 = all went in */
static int image_put(uint64_t at, const uint8_t *b, uint32_t n)
{
    for (uint32_t o = 0; o < n; o += sizeof have) {
        const uint32_t k = n - o < sizeof have ? n - o : (uint32_t)sizeof have;
        memset(have, 0xa5, k);
        if (S.io.wr(S.io.pid, at + o, b + o, k) != 0 || S.io.rd(S.io.pid, at + o, have, k) != 0 || memcmp(have, b + o, k))
            return -1;
    }
    return 0;
}

static uint64_t q_at(const uint8_t *b, unsigned off)
{
    uint64_t v;
    memcpy(&v, b + off, 8);
    return v;
}

#define I2_REFUSE(...) \
    do { \
        S.img2 = NG_I2_REFUSED; \
        I2_WHY(__VA_ARGS__); \
        return; \
    } while (0)

/* what a look at the live texture found (image_check): as NG read it on the console; its dictionary not loaded; the
 * game did not answer as a live one (a later tick); a check failed once (read again at the next tick); the same check
 * failed on two ticks in a row */
enum { IC_OK, IC_ABSENT, IC_LATER, IC_DOUBT, IC_FAILED };

/* A check of the live texture that failed. The pause menu's dictionary is loaded when the menu opens and unloaded
 * when it closes, so one tick can read it while it is being taken down: it counts (IC_FAILED) only when the tick
 * before read the same at the same place; otherwise the next tick reads again (IC_DOUBT). S.img_doubt says what */
#define IC_DOUBT_(at_, ...) \
    do { \
        snprintf(S.img_doubt, sizeof S.img_doubt, __VA_ARGS__); \
        S.img_doubt_at = (at_); \
        return had_doubt && doubt_at == (at_) && !strcmp(doubt, S.img_doubt) ? IC_FAILED : IC_DOUBT; \
    } while (0)

/* NG's object as the table has it: the template, its pointers to the game's moved to this start's base */
static void image_template(const struct ng_gametab_image *im, uint8_t *obj)
{
    memcpy(obj, im->object, im->object_bytes);
    for (unsigned k = 0; k < im->gptrs; k++) {
        const uint64_t v = q_at(obj, im->gptr[k]) + S.io.base;
        memcpy(obj + im->gptr[k], &v, 8);
    }
}

/* NG's name entry: 8 zero bytes, the texture's name, zeros to the entry's end (as the console read the live one) */
static void image_name(const struct ng_gametab_image *im, uint8_t *name)
{
    memset(name, 0, im->name_bytes);
    memcpy(name + 8, im->name, strlen(im->name));
}

/* The live texture, read as the game's own lookup reads it, against what NG read on the console: every byte of its
 * object the table checks, its pointers to itself, its descriptor (the game's words with its texels' address) and its
 * name entry (NG's own, up to the name's end). IC_OK sets *live_at and *texels_at (the object and its texels) */
static int image_check(const struct ng_gametab *t, uint64_t *live_at, uint64_t *texels_at)
{
    const struct ng_gametab_image *im = t->image;
    uint8_t live[256], obj[256], name[64], ours[64];
    /* the last tick's doubt, if any: a doubt counts only on two ticks in a row */
    char doubt[sizeof S.img_doubt];
    const int had_doubt = S.img_doubt[0] != 0;
    const uint64_t doubt_at = S.img_doubt_at;
    memcpy(doubt, S.img_doubt, sizeof doubt);
    S.img_doubt[0] = 0;
    S.img_doubt_at = 0;
    uint64_t T = 0;
    const int found = image_find(im, &T);
    if (found == 2)
        IC_DOUBT_(0, "the pause menu's dictionary %#llx has no texture %#x", (unsigned long long)im->key, im->hash);
    if (found)
        return IC_ABSENT;
    /* the live object as NG read it on the console: every byte the table checks, its pointers to itself */
    memset(live, 0, sizeof live);
    if (S.io.rd(S.io.pid, T, live, im->object_bytes) || !hook_answers(t))
        return IC_LATER;
    image_template(im, obj);
    for (unsigned i = 0; i < im->object_bytes; i++)
        if (im->checked[i] && live[i] != obj[i]) {
            uint32_t r, e;
            memcpy(&r, live + (i & ~3u), 4);
            memcpy(&e, obj + (i & ~3u), 4);
            IC_DOUBT_(T, "the live texture object at %#llx differs at +%#x (read %#010x, NG expects %#010x)",
                      (unsigned long long)T, i & ~3u, r, e);
        }
    const uint64_t texels = q_at(live, im->at_texels), live_desc = q_at(live, im->at_desc), live_name = q_at(live, im->at_name);
    if (q_at(live, im->at_self) != T || q_at(live, im->at_self2) != T + im->self2_to || !texels || texels % 256 ||
        !live_desc || !live_name)
        IC_DOUBT_(T, "the live texture object at %#llx does not point at itself, or has no texels, descriptor or name",
                  (unsigned long long)T);
    /* its descriptor: the game's words, the address its texels */
    uint32_t w[8] = { 0 };
    if (S.io.rd(S.io.pid, live_desc, w, sizeof w) || !hook_answers(t))
        return IC_LATER;
    for (unsigned k = 0; k < 8; k++) {
        const uint32_t want = k == 0 ? (uint32_t)(texels >> 8) : k == 1 ? (im->desc[1] & ~0xffu) | (uint32_t)((texels >> 40) & 0xff)
                                                                        : im->desc[k];
        if (w[k] != want)
            IC_DOUBT_(T, "the live texture's descriptor word %u is %#010x, NG expects %#010x", k, w[k], want);
    }
    /* its name entry: 8 zero bytes, then the table's name (whose joaat is the texture's hash) and its NUL */
    memset(name, 0xa5, sizeof name);
    if (S.io.rd(S.io.pid, live_name, name, im->name_bytes) || !hook_answers(t))
        return IC_LATER;
    image_name(im, ours);
    if (memcmp(name, ours, 8 + strlen(im->name) + 1) || image_joaat(name + 8, im->name_bytes - 8) != im->hash)
        IC_DOUBT_(T, "the live texture's name entry is not 8 zero bytes and \"%s\" (whose joaat is %#x)", im->name, im->hash);
    *live_at = T;
    *texels_at = texels;
    return IC_OK;
}

#undef IC_DOUBT_

static void image_publish(const struct ng_gametab *t);
static void image_withdraw(const struct ng_gametab *t);

/* the one-line mark for a grown quad: 2 (the release's 200 %) or, in the debug build from pause_image_scale 250 up, 3
 * (the picture laid out for the nearest scale), only with the scale armed (IMG_MODE 3) and pause_image_step 0; else 0,
 * the mark at the VI's own size */
static int image_line_for(void)
{
    if (!S.img_scaled_in || S.img_step != 0)
        return 0;
#ifdef NG_DEBUG_BUILD
    if (S.img_scale >= 250)
        return 3;
#endif
    return 2;
}

/* the picture NG's texels show, for the line */
static const char *image_picture(void)
{
    static char said[200];
    const char *look = IMG_SUNSET ? "the sunset (pause_image_style=1)" : "pink outline";
    if (S.img_step == 1)
        return "a copy of the game's own texels, pause_image_step=1";
    if (S.img_step == 2)
        return "the test card, pause_image_step=2";
    if (image_line_for()) {
        snprintf(said, sizeof said, "NG's mark FGNG on one line, %s, laid out for path D's quad at %dx (its top at texel "
                 "row %d)", look, image_line_for(), image_line_for() == 2 ? 16 : 11);
        return said;
    }
    snprintf(said, sizeof said, "NG's mark FGNG on one line, %s", look);
    return said;
}

/* NG's texels for the mark in its look (pause_image_style): laid out for the grown quad when the scale is armed, else
 * at the VI's own size; in the debug build also the test card (pause_image_step 2) or the mark for 3x */
static void image_source(const unsigned char **src, unsigned *len)
{
    const int s = image_line_for();
    if (s == 2 && IMG_SUNSET)
        *src = ng_pause_sunset_x2_bin, *len = ng_pause_sunset_x2_bin_len;
    else if (s == 2)
        *src = ng_pause_pink_x2_bin, *len = ng_pause_pink_x2_bin_len;
    else if (IMG_SUNSET)
        *src = ng_pause_sunset_line_bin, *len = ng_pause_sunset_line_bin_len;
    else
        *src = ng_pause_pink_line_bin, *len = ng_pause_pink_line_bin_len;
#ifdef NG_DEBUG_BUILD
    if (S.img_step == 2)
        *src = ng_pause_card_bin, *len = ng_pause_card_bin_len;
    else if (s == 3)
        *src = IMG_SUNSET ? ng_pause_sunset_x3_bin : ng_pause_pink_x3_bin,
        *len = IMG_SUNSET ? ng_pause_sunset_x3_bin_len : ng_pause_pink_x3_bin_len;
#endif
}

/* stage 2, one step a tick: NG's object built and written, or why not yet, or refused. NG's object, descriptor and
 * name entry come from the table alone, and the texels from the build (the mark, or the test card): with
 * pause_image_step 0 or 2 they are built as soon as NG's menu block is taken, before the pause menu's dictionary is
 * loaded, and the live texture is checked once it is (image_verify). With pause_image_step = 1 the texels are a copy
 * of the game's own, so the object waits for the live texture and its check */
static void image_build(const struct ng_gametab *t)
{
    const struct ng_gametab_image *im = t->image;
    static uint8_t tex[NG_IMG_TEXELS_MAX];
    uint8_t obj[256], name[64];
    uint32_t w[8];
    if (!S.img_block) {
        if (S.menu == NG_MB_ASKED)
            I2_WHY("waiting: NG's menu block is not taken yet (the launch blob takes it at the game's first register call)");
        else
            I2_REFUSE("refused: NG's menu block: %s", S.menu_why[0] ? S.menu_why : "not taken");
        return;
    }
    if (im->object_bytes > sizeof obj || im->name_bytes > sizeof name || im->name_bytes < 9 || !im->name ||
        8 + strlen(im->name) + 1 > im->name_bytes || im->texel_bytes > sizeof tex || im->block_object + im->object_bytes > S.menu_want)
        I2_REFUSE("refused: the table's image is larger than the loader takes");
    uint64_t live = 0, texels = 0;
    if (S.img_step == 1) {
        switch (image_check(t, &live, &texels)) {
        case IC_ABSENT:
            I2_WHY("waiting: the pause menu's dictionary %#llx is not loaded (open the pause menu)", (unsigned long long)im->key);
            return;
        case IC_LATER:
            return; /* the game did not answer as a live one: a later tick */
        case IC_DOUBT:
            I2_WHY("waiting: read again at the next tick: %s", S.img_doubt);
            return;
        case IC_FAILED:
            I2_REFUSE("refused: %s", S.img_doubt);
        }
        memset(tex, 0, im->texel_bytes);
        for (uint32_t o = 0; o < im->texel_bytes; o += 4096)
            if (S.io.rd(S.io.pid, texels + o, tex + o, im->texel_bytes - o < 4096 ? im->texel_bytes - o : 4096))
                return;
    } else {
        /* NG's texels: the mark in its look, or in the debug build the test card or the mark for the grown quad */
        const unsigned char *src;
        unsigned src_len;
        image_source(&src, &src_len);
        if (src_len != im->texel_bytes)
            I2_REFUSE("refused: this build's image has %u bytes, the texture %u", src_len, im->texel_bytes);
        memcpy(tex, src, src_len);
    }
    if (!hook_answers(t))
        return;
    /* NG's part of the block reads all zero (nothing of anybody's is there), then everything goes in, each read back */
    const uint64_t blk = S.img_block;
    for (uint32_t o = im->block_texels; o < im->block_object + im->object_bytes; o += sizeof have) {
        const uint32_t k = im->block_object + im->object_bytes - o < sizeof have ? im->block_object + im->object_bytes - o
                                                                                  : (uint32_t)sizeof have;
        memset(have, 0xa5, k);
        if (S.io.rd(S.io.pid, blk + o, have, k) || memcmp(have, zero, k))
            I2_REFUSE("refused: NG's menu block at %#llx is not all zero at +%#x: nothing written", (unsigned long long)blk, o);
    }
    const uint64_t at_tex = blk + im->block_texels, at_desc = blk + im->block_desc, at_name = blk + im->block_name,
                   at_obj = blk + im->block_object;
    /* the descriptor: the game's words, the address NG's texels */
    for (unsigned k = 0; k < 8; k++)
        w[k] = im->desc[k];
    w[0] = (uint32_t)(at_tex >> 8);
    w[1] = (w[1] & ~0xffu) | (uint32_t)((at_tex >> 40) & 0xff);
    image_name(im, name);
    image_template(im, obj);
    for (unsigned i = 0; i < im->object_bytes; i++) /* NG's fields: what the template does not check */
        if (!im->checked[i])
            obj[i] = 0;
    const uint64_t self2 = at_obj + im->self2_to;
    memcpy(obj + im->at_texels, &at_tex, 8);
    memcpy(obj + im->at_self2, &self2, 8);
    memcpy(obj + im->at_name, &at_name, 8);
    memcpy(obj + im->at_refs, &im->refs, 2);
    memcpy(obj + im->at_self, &at_obj, 8);
    memcpy(obj + im->at_desc, &at_desc, 8);
    if (image_put(at_tex, tex, im->texel_bytes) || image_put(at_desc, (const uint8_t *)w, sizeof w) ||
        image_put(at_name, name, im->name_bytes) || image_put(at_obj, obj, im->object_bytes))
        I2_REFUSE("refused: NG's menu block at %#llx could not be written (or did not read back): IMG_OBJ stays 0",
                  (unsigned long long)blk);
    /* the system's writes stay in the CPU's cache: the core pushes them out before the game may use them */
    S.img_ready_at = at_obj;
    S.img_live = live;
    S.img_checked = S.img_step == 1; /* pause_image_step = 1 was checked above */
    S.img_flush_req = 0;
    S.img2 = NG_I2_FLUSH;
    image_publish(t);
}

/* the line's word for a ready object */
static void image_ready_why(void)
{
    if (S.img_checked)
        I2_WHY("ready, checked: at %#llx (%s; the live texture %#llx)", (unsigned long long)S.img_obj, image_picture(),
               (unsigned long long)S.img_live);
    else
        I2_WHY("ready, not yet checked against the game's own: at %#llx (%s); the check waits for the pause menu's "
               "dictionary %#llx (it is loaded when the menu opens)", (unsigned long long)S.img_obj, image_picture(),
               (unsigned long long)S.tab->image->key);
}

/* NG's object is in the block: the core is asked to flush NG's part of the block (struct ng_shared flush_req) and,
 * once it says it did, IMG_OBJ is written, last. The request is written again when it is not there (the loader writes
 * the whole shared block when the core goes in). While the core does not answer (it is not in, or it failed), the
 * game keeps its own VI */
static void image_publish(const struct ng_gametab *t)
{
    const struct ng_gametab_image *im = t->image;
    const uint64_t sh = S.blk_lo, at = S.img_block + im->block_texels,
                   n = (uint64_t)im->block_object + im->object_bytes - im->block_texels;
    uint64_t f_at = 0, f_bytes = 0;
    uint32_t f_req = 0, f_done = 0;
    if (S.io.rd(S.io.pid, sh + offsetof(struct ng_shared, flush_at), &f_at, 8) ||
        S.io.rd(S.io.pid, sh + offsetof(struct ng_shared, flush_bytes), &f_bytes, 8) ||
        S.io.rd(S.io.pid, sh + offsetof(struct ng_shared, flush_req), &f_req, 4) ||
        S.io.rd(S.io.pid, sh + offsetof(struct ng_shared, flush_done), &f_done, 4) || !hook_answers(t))
        return; /* the game did not answer as a live one: a later tick */
    if (!S.img_flush_req || f_req != S.img_flush_req || f_at != at || f_bytes != n) {
        uint32_t req = f_done + 1u;
        if (!req)
            req = 1;
        if (S.io.wr(S.io.pid, sh + offsetof(struct ng_shared, flush_at), &at, 8) ||
            S.io.wr(S.io.pid, sh + offsetof(struct ng_shared, flush_bytes), &n, 8) ||
            S.io.wr(S.io.pid, sh + offsetof(struct ng_shared, flush_req), &req, 4))
            req = 0;
        S.img_flush_req = req;
        I2_WHY("waiting: NG's object is written at %#llx; NG's core has not yet pushed it out of the CPU's cache (it does "
               "at its next frame, once it runs)", (unsigned long long)S.img_ready_at);
        return;
    }
    if (f_done != f_req) {
        I2_WHY("waiting: NG's object is written at %#llx; NG's core has not yet pushed it out of the CPU's cache (it does "
               "at its next frame, once it runs)", (unsigned long long)S.img_ready_at);
        return;
    }
    uint64_t back = 0;
    const uint64_t word = S.io.base + im->words_at + IW_OBJ, at_obj = S.img_ready_at;
    if (S.io.wr(S.io.pid, word, &at_obj, 8) || S.io.rd(S.io.pid, word, &back, 8) || back != at_obj) {
        /* part of NG's address may have gone in: IMG_OBJ may point anywhere while IMG_MODE is 2 */
        S.img_torn = 1;
        image_withdraw(t);
        return;
    }
    S.img_obj = at_obj;
    S.img2 = NG_I2_READY;
    if (S.img_checked) { /* for a later run's line; nothing in the game reads it */
        const uint32_t one = 1;
        S.io.wr(S.io.pid, S.io.base + im->words_at + IW_CHECKED, &one, 4);
    }
    image_ready_why();
}

/* The piece stops answering with NG's object: NG's object did not pass the check of the live texture, or IMG_OBJ's
 * write at the publish failed (S.img_torn). IMG_MODE goes to 0 first and is read back: the piece then passes every
 * request whatever IMG_OBJ holds, and between 2 (or 3, the scale) and 0 only the low byte differs, so a write that
 * failed part way leaves the old value or 0 and never a third value. IMG_OBJ is written only when it may already hold part of a failed write:
 * while IMG_MODE is 2 or 3 and IMG_OBJ holds NG's whole object, a write of 0 that failed part way could leave a pointer
 * to anywhere, which the piece would hand to the game's image maker. So after a failed check IMG_OBJ keeps NG's object
 * (whole, and no longer read once IMG_MODE is 0); after a torn publish it goes to 0 as well, and either word at 0
 * stops the answers. When nothing that stops them goes in, the words are written again at the next tick. NG's object
 * and texels stay for the game's life (an image the game made from them may still use them) */
static void image_withdraw(const struct ng_gametab *t)
{
    const uint64_t words = S.io.base + t->image->words_at, none = 0;
    const uint32_t off = 0;
    uint64_t back = 1;
    uint32_t mode = 2;
    const int mode_off =
        !S.io.wr(S.io.pid, words + IW_MODE, &off, 4) && !S.io.rd(S.io.pid, words + IW_MODE, &mode, 4) && mode == 0;
    const int obj_off = S.img_torn && !S.io.wr(S.io.pid, words + IW_OBJ, &none, 8) &&
                        !S.io.rd(S.io.pid, words + IW_OBJ, &back, 8) && back == 0;
    if (S.img_torn) {
        if (!mode_off && !obj_off) {
            S.img2 = NG_I2_WITHDRAW;
            I2_WHY("withdrawing: the code's word IMG_OBJ could not be written (part of it may have gone in); neither "
                   "IMG_MODE nor IMG_OBJ could be written to 0 yet: both written again at the next tick");
            return;
        }
        S.img_obj = 0;
        S.img2 = NG_I2_REFUSED;
        I2_WHY("refused: the code's word IMG_OBJ could not be written; %s: the piece passes every request",
               mode_off ? "IMG_MODE is 0" : "IMG_OBJ is 0 again");
        return;
    }
    if (!mode_off) {
        S.img2 = NG_I2_WITHDRAW;
        I2_WHY("withdrawing: the game's own texture is not as NG read it on the console (%s); IMG_MODE could not be "
               "written to 0 yet: written again at the next tick (IMG_OBJ keeps NG's whole object until then)",
               S.img_doubt);
        return;
    }
    S.img_obj = 0;
    S.img2 = NG_I2_REFUSED;
    I2_WHY("withdrawn: the game's own texture is not as NG read it on the console (%s); IMG_MODE is 0: the piece "
           "passes every request and the game shows its own VI", S.img_doubt);
}

/* NG's object answers, not yet checked: once the pause menu's dictionary is loaded the live texture is checked as
 * before a build; the same failure on two ticks in a row withdraws NG's object */
static void image_verify(const struct ng_gametab *t)
{
    uint64_t live = 0, texels = 0;
    switch (image_check(t, &live, &texels)) {
    case IC_ABSENT:
        image_ready_why();
        return;
    case IC_LATER:
        return; /* the game did not answer as a live one: a later tick */
    case IC_DOUBT:
        I2_WHY("ready, not yet checked against the game's own: at %#llx (%s); read again at the next tick: %s",
               (unsigned long long)S.img_obj, image_picture(), S.img_doubt);
        return;
    case IC_FAILED:
        image_withdraw(t);
        return;
    }
    S.img_checked = 1;
    S.img_live = live;
    const uint32_t one = 1; /* for a later run's line; nothing in the game reads it */
    S.io.wr(S.io.pid, S.io.base + t->image->words_at + IW_CHECKED, &one, 4);
    image_ready_why();
}

#undef I2_REFUSE

/* once a tick, after a poll that found the game alive */
static void image_tick(const struct ng_gametab *t)
{
    if (!t->image || (S.img != NG_IM_IN && S.img != NG_IM_EARLIER))
        return;
    image_counts(t);
    if (S.img != NG_IM_IN || S.img_mode != 2)
        return; /* a later run of the loader only reads */
    if (S.img2 == NG_I2_WAIT)
        image_build(t);
    else if (S.img2 == NG_I2_FLUSH)
        image_publish(t);
    else if (S.img2 == NG_I2_READY && !S.img_checked)
        image_verify(t);
    else if (S.img2 == NG_I2_WITHDRAW)
        image_withdraw(t);
}

/* every byte of the site is the game's or NG's (a write of the game's bytes that went in part way) */
static int image_site_mix(const uint8_t *site, const uint8_t *was, const uint8_t *now, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        if (site[i] != was[i] && site[i] != now[i])
            return 0;
    return 1;
}

/* the hook is in this game and not taken out yet (loader/inject.c takes it out with the game held) */
int ng_gametab_image_in(void)
{
    return S.tab && image_chunk(S.tab) && (S.img == NG_IM_IN || S.img == NG_IM_EARLIER);
}

/* one hook's site back to the game's bytes, only where it holds NG's: 1 = the game's bytes there, -1 = left (why says
 * why) */
static int image_site_out(const struct ng_gametab *t, const struct ng_gametab_chunk *c, char *why, size_t cap)
{
    uint8_t now[16], site[16];
    image_site_now(t, c, S.code_at, now);
    int read = -1;
    for (int i = 0; i < NG_SLOT_READS && read; i++) {
        memset(site, 0, sizeof site);
        read = S.io.rd(S.io.pid, S.io.base + c->at, site, c->bytes);
    }
    /* NG's bytes: the game's go back. A write that failed part way leaves each byte the game's or NG's, which is no
     * instruction stream at all: written again, up to NG_SLOT_READS times, until the site reads as the game's */
    if (!read && !memcmp(site, now, c->bytes)) {
        for (int i = 0; i < NG_SLOT_READS; i++) {
            if (S.io.wr(S.io.pid, S.io.base + c->at, c->was, c->bytes) == 0) {
                memcpy(site, c->was, c->bytes);
                break;
            }
            memset(site, 0, sizeof site);
            read = S.io.rd(S.io.pid, S.io.base + c->at, site, c->bytes);
            if (read || !image_site_mix(site, c->was, now, c->bytes) || !memcmp(site, c->was, c->bytes))
                break;
        }
    }
    if (!read && !memcmp(site, c->was, c->bytes))
        return 1;
    snprintf(why, cap, "%s", read ? "the hook's site could not be read: left as it is (the piece passes every request)"
                         : image_site_mix(site, c->was, now, c->bytes)
                             ? "the game's bytes could not be written back: the hook's site holds part of NG's bytes"
                             : "the hook's site holds neither the game's bytes nor NG's: left as it is (the piece passes "
                               "every request)");
    return -1;
}

int ng_gametab_image_out(void)
{
    const struct ng_gametab *t = S.tab;
    const struct ng_gametab_chunk *c = t ? image_chunk(t) : NULL;
    if (!c || (S.img != NG_IM_IN && S.img != NG_IM_EARLIER))
        return 0;
    image_counts(t);
    const uint32_t none = 0;
    /* from here on both pieces pass everything: img_hook answers nothing, qm_hook's gate wants IMG_MODE 3 */
    S.io.wr(S.io.pid, S.io.base + t->image->words_at + IW_MODE, &none, 4);
    const int out = image_site_out(t, c, S.img_why, sizeof S.img_why);
    S.img = out == 1 ? NG_IM_OUT : NG_IM_LEFT;
    const struct ng_gametab_chunk *q = hook_chunk(t, NG_GT_QUAD);
    int qout = 1;
    if (q && (S.qm == NG_IM_IN || S.qm == NG_IM_EARLIER)) {
        qout = image_site_out(t, q, S.qm_why, sizeof S.qm_why);
        S.qm = qout == 1 ? NG_IM_OUT : NG_IM_LEFT;
    }
    return out == 1 && qout == 1 ? 1 : -1;
}

/* the line's words on who asked last (IMG_FROM): the return address as an offset in the game's image, and the path's
 * letter when it is one of the lookup's known calls; and the scale of NG's quad */
static void image_from_text(const struct ng_gametab_image *im, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    if (S.img_from) {
        const uint64_t off = S.img_from - S.io.base;
        const struct ng_gametab_caller *k = NULL;
        for (unsigned i = 0; S.img_from >= S.io.base && i < im->callers; i++)
            if (im->caller[i].back == off)
                k = &im->caller[i];
        if (k)
            n = (size_t)snprintf(out, cap, "; asked last from +%#llx (path %s: %s)", (unsigned long long)off, k->path, k->what);
        else if (S.img_from >= S.io.base && off < 0x100000000ull)
            n = (size_t)snprintf(out, cap, "; asked last from +%#llx (none of the known calls)", (unsigned long long)off);
        else
            n = (size_t)snprintf(out, cap, "; asked last from %#llx (outside the game's image)", (unsigned long long)S.img_from);
    }
    if (n >= cap)
        return;
    if (S.img_scaled_in)
        snprintf(out + n, cap - n, "; NG's quad scaled to %d %% at the quad maker: %u build%s", S.img_scale, S.img_scaled,
                 S.img_scaled == 1 ? "" : "s");
    else if (S.img_scale_why[0])
        snprintf(out + n, cap - n, "; %s", S.img_scale_why);
}

/* the line pause_image= */
static int image_status(char *out, size_t cap)
{
    const struct ng_gametab *t = S.tab;
    const struct ng_gametab_image *im = t ? t->image : NULL;
    if (S.img == NG_IM_OFF)
        return snprintf(out, cap, "pause_image=off (pause_image=0): no hook\n");
    if (S.img == NG_IM_NOT_IN || !im)
        return snprintf(out, cap, "pause_image=not in: %s\n", S.img_why);
    const struct ng_gametab_chunk *c = image_chunk(t);
    char head[120], what[560], tail[344], from[320]; /* tail: a line with img_why in it */
    snprintf(head, sizeof head, "pause_image=%d%s: hook at %#x%s", S.img_mode, S.img_mode == 1 ? " (proof)" : "",
             c ? c->at : 0, S.img == NG_IM_EARLIER ? ", put in by an earlier run of the loader" : "");
    if (S.img_mode == 1)
        snprintf(what, sizeof what, "the pause menu's image %#x of dictionary %#llx asked %u time%s, answered %u time%s "
                 "with the icon %#x", im->hash, (unsigned long long)im->key, S.img_seen, S.img_seen == 1 ? "" : "s",
                 S.img_answered, S.img_answered == 1 ? "" : "s", im->icon);
    else
        snprintf(what, sizeof what, "NG's image %s; asked %u time%s, answered %u time%s",
                 S.img2_why, S.img_seen, S.img_seen == 1 ? "" : "s",
                 S.img_answered, S.img_answered == 1 ? "" : "s");
    image_from_text(im, from, sizeof from);
    tail[0] = 0;
    if (S.img == NG_IM_OUT)
        snprintf(tail, sizeof tail, "; taken out at NG's stop");
    else if (S.img == NG_IM_LEFT)
        snprintf(tail, sizeof tail, "; at NG's stop: %s", S.img_why);
    return snprintf(out, cap, "%s; %s%s%s\n", head, what, from, tail);
}

/* a return address as an offset in the game's image, and its name when the list has it */
static int image_back_text(char *out, size_t cap, uint64_t back, const struct ng_gametab_caller *k, unsigned n)
{
    if (back < S.io.base || back - S.io.base >= 0x100000000ull)
        return snprintf(out, cap, "%#llx (outside the game's image)", (unsigned long long)back);
    const uint64_t off = back - S.io.base;
    for (unsigned i = 0; k && i < n; i++)
        if (k[i].back == off)
            return snprintf(out, cap, "+%#llx (%s, %s)", (unsigned long long)off, k[i].path, k[i].what);
    return snprintf(out, cap, "+%#llx", (unsigned long long)off);
}

/* The line pause_image_trace= (only with the scale armed): what img_hook kept at the last request it answered on path D
 * (path D's caller, the size before the scale, the rect, the flag, the fill style), and what qm_hook kept (its builds
 * scaled, the last one's caller and size before the scale, the calls with NG's fill and another image); and the quad
 * maker's hook at NG's stop */
static int image_trace(char *out, size_t cap)
{
    const struct ng_gametab *t = S.tab;
    const struct ng_gametab_image *im = t ? t->image : NULL;
    const struct ng_gametab_chunk *q = t ? hook_chunk(t, NG_GT_QUAD) : NULL;
    if (!im || !q || S.qm == NG_IM_OFF || (S.img != NG_IM_IN && S.img != NG_IM_EARLIER && S.img != NG_IM_OUT &&
                                           S.img != NG_IM_LEFT))
        return 0;
    char d[400], m[400], who[160], tail[240];
    if (S.img_caller) {
        float r[4], wh[2];
        uint32_t flag;
        uint64_t fill;
        memcpy(r, S.img_frame + IF_RECT, sizeof r);
        memcpy(&flag, S.img_frame + IF_FLAG, 4);
        memcpy(wh, S.img_frame + IF_WH, sizeof wh);
        memcpy(&fill, S.img_frame + IF_FILL, 8);
        image_back_text(who, sizeof who, S.img_caller, im->d_caller, im->d_callers);
        snprintf(d, sizeof d, "path D's last answer: called from %s, size %.2f x %.2f before the scale, rect %.2f %.2f "
                 "%.2f %.2f, flag %u, fill %#llx", who, (double)wh[0], (double)wh[1], (double)r[0], (double)r[1],
                 (double)r[2], (double)r[3], flag, (unsigned long long)fill);
    } else
        snprintf(d, sizeof d, "path D's last answer: none yet");
    if (S.qm == NG_IM_NOT_IN)
        snprintf(m, sizeof m, "the quad maker's hook at %#x: %s", q->at, S.qm_why);
    else if (S.qm_from) {
        float wh[2];
        memcpy(wh, S.qm_wh, sizeof wh);
        image_back_text(who, sizeof who, S.qm_from, im->quad_caller, im->quad_callers);
        snprintf(m, sizeof m, "the quad maker's hook at %#x%s: %u build%s scaled, the last from %s, size %.2f x %.2f before "
                 "the scale", q->at, S.qm == NG_IM_EARLIER ? " (put in by an earlier run of the loader)" : "", S.img_scaled,
                 S.img_scaled == 1 ? "" : "s", who, (double)wh[0], (double)wh[1]);
    } else
        snprintf(m, sizeof m, "the quad maker's hook at %#x%s: no build scaled yet", q->at,
                 S.qm == NG_IM_EARLIER ? " (put in by an earlier run of the loader)" : "");
    tail[0] = 0;
    if (S.qm == NG_IM_OUT)
        snprintf(tail, sizeof tail, "; the quad maker's hook taken out at NG's stop");
    else if (S.qm == NG_IM_LEFT)
        snprintf(tail, sizeof tail, "; the quad maker's hook at NG's stop: %s", S.qm_why);
    return snprintf(out, cap, "pause_image_trace=%s; %s; %u call%s with NG's fill and another image%s\n", d, m, S.qm_miss,
                    S.qm_miss == 1 ? "" : "s", tail);
}

/* Restore Default (the selected row) and Restore All (every row of the page) on FGNG's tab: the game resets a row to its
 * record's default, which row_defaults keeps at the preset's value or NG's default, and shows it at once; on its way it
 * asks the row's attribute object one question (games/<name>/gametab.py RESET_ASK), and the code adds 1 to the row's
 * byte in RESETS for it (gametab_caves.S attr_note). `now`: the bytes as this tick read them; a row whose byte moved
 * since the last look was reset. A look where every row the page shows moved (the menu block's too once it is live) is
 * Restore All; any other look is a Restore Default for each row that moved, two presses on two rows within one tick
 * too. The game asks the question also for a row it never resets (struct ng_gametab_row keep: its record's flag 0x4,
 * the Preset, Auto-Launch, Web Settings Page, Phone Settings and Write Report), so such a row's count is never a reset.
 * A start the loader made begins from the zeros its patch wrote (ng_gametab_launch); a later run of the loader takes
 * the counts of its first look as they are. The reset rows' lines in settings.txt go behind a #, so each row follows
 * the Preset again, or NG's default where the preset does not set it: the value the game wrote into it, which `cfg`
 * takes at once (the tick then writes nothing back into the row). `seen`: the rows' words as this tick read them */
static void restores(const struct ng_gametab *t, struct ng_cfg *cfg, const uint8_t *now, const uint32_t *seen)
{
    if (!S.resets_known) { /* a later run's first look: what the counts are now is no press */
        memcpy(S.resets_seen, now, t->rows);
        S.resets_known = 1;
        return;
    }
    uint8_t asked[NG_GT_ROWS] = { 0 };
    unsigned n = 0, k = 0;
    for (unsigned r = 0; r < t->rows; r++)
        n += asked[r] = now[r] != S.resets_seen[r];
    memcpy(S.resets_seen, now, t->rows);
    if (!n)
        return;
    for (unsigned r = 0; r < t->rows; r++) {
        asked[r] = asked[r] && !t->row[r].keep;
        k += asked[r];
    }
    if (n == (S.menu == NG_MB_LIVE ? t->rows : t->rows_base))
        S.restore_all++;
    else
        S.restore_one += k;
    if (!k)
        return;
    for (unsigned r = 0; r < t->rows; r++)
        if (asked[r]) { /* the row as it is now is no change of the player's: the settings go into it */
            S.pending_set[r] = 0;
            S.last[r] = S.prev[r] = seen[r];
            *field(cfg, &t->row[r]) = from_row(&t->row[r], seen[r]);
        }
    if (write_settings(cfg, asked, 1) != 0)
        S.file_failed++;
    else
        S.restored += k;
}

/* --- FGNG Graphics over a restart (graphics_keep; work/reports/engine/02.md) ---
 * The game does not keep the Graphics rows' values over a restart on the PS5. NG keeps a row the player changed on the
 * tab in settings.txt (gfx_<name>=<raw word>, common/ng_switch.h ng_cfg_gfx_entry) and sets it again at each start,
 * through the game's own way: the pending container C2, then the request byte M+0x22F0, which the game's update
 * 0x17519B0 applies (C2 into C1). Only while the manager is idle on two ticks in a row: loaded, both request bytes 0,
 * the Settings menu closed, and C2 equal to C1 but for the container's header word and the root's string (the apply
 * copies all of C2: a stale C2 would set other settings back). A C2 that is not C1 with all else idle is an old one
 * (the game's own reset path and its start leave it so, for a whole start): NG sets it to C1 first, with the game held (gx_c2_level). A row the game applies only in its device reset gets
 * that reset asked for (loader/reset.c) once the game has taken the apply, so the reset rebuilds with the new value. A
 * row the game does not take from NG's apply is not applied again at this start; a row the game sets back later (a
 * sign-out) is, at most 3 times. A player who never changed a row has no line, and NG writes nothing into the manager.
 * The values the game starts with depend on the PS5 preset (ENGINE_PRESET). A line is the value the player chose, not
 * a step from the start's value, and the game's apply takes it the same with the preset in or out: a start with the
 * other keeps the lines and applies them, and the mark of the start they were kept at (gfx__ps5preset) is set to this
 * start's first. A line at this start's own value is not applied. Forget Graphics Changes (graphics_forget,
 * ng_gametab_forget) takes them all out.
 * The game's Restore Default and Restore All give a row the default of its member record, and so does its defaults
 * fill at a sign-out (0x3F71D00: its visitor 0xA2B31B0 has the same readers at +0x38 / +0x70 / +0x80). NG writes this
 * start's game value there only while the Settings menu is open with the tab on (the rows the game resets at all:
 * struct ng_gametab_keep reset), so Restore gives this start's value, and the row's line is forgotten when the row is
 * back at it; the game's own bytes go back when the menu closes. */

#define GX_PRESET "_ps5preset" /* gfx__ps5preset=<0|1>: the last start the lines were kept at had the PS5 preset in */

static uint32_t gx_word(const struct ng_gametab_keep *k, const uint8_t *root)
{
    uint32_t w = 0;
    memcpy(&w, root + k->off, k->bytes);
    return w;
}

/* the record's default for the game's own reset: a double, or the raw u32 for an enum (graphics_titles.py) */
static void gx_default(const struct ng_gametab_keep *k, uint32_t w, uint8_t out[8])
{
    double d = (double)w;
    if (k->type == 7) {
        float f;
        memcpy(&f, &w, 4);
        d = (double)f;
    } else if (k->type == 0)
        d = w ? 1.0 : 0.0;
    if (k->type == 14) {
        const uint64_t q = w;
        memcpy(out, &q, 8);
    } else
        memcpy(out, &d, 8);
}

/* the manager, with every table checked; 0 = not there (G.why says why) */
static uint64_t gx_manager(const struct ng_gametab *t)
{
    const struct ng_gametab_engine *e = t->engine;
    const uint64_t b = S.io.base;
    if (G.proved == 0) {
        G.proved = 1;
        for (unsigned i = 0; i < e->proofs && G.proved == 1; i++) {
            uint8_t now[16];
            if (e->proof[i].bytes > sizeof now || S.io.rd(S.io.pid, b + e->proof[i].at, now, e->proof[i].bytes) != 0 ||
                memcmp(now, e->proof[i].was, e->proof[i].bytes) != 0)
                G.proved = -1, GX_WHY("the game's code at %#x is not as NG read it", e->proof[i].at);
        }
    }
    if (G.proved < 0)
        return 0;
    uint64_t w = 0, vt = 0, m = 0, q[4] = { 0 };
    if (S.io.rd(S.io.pid, b + e->holder, &w, 8) != 0 || !w) {
        GX_WHY("waiting: the game's settings manager is not made yet");
        return 0;
    }
    if (S.io.rd(S.io.pid, w, &vt, 8) != 0 || vt != b + e->holder_vt || S.io.rd(S.io.pid, w + 8, &m, 8) != 0 || !m ||
        S.io.rd(S.io.pid, m, &vt, 8) != 0 || vt != b + e->mgr_vt) {
        GX_WHY("the holder at %#x or its manager is not the class NG read", e->holder);
        return 0;
    }
    if (S.io.rd(S.io.pid, m + e->c1, &q[0], 8) != 0 || S.io.rd(S.io.pid, m + e->c2, &q[1], 8) != 0 ||
        S.io.rd(S.io.pid, m + e->c1 + e->root, &q[2], 8) != 0 || S.io.rd(S.io.pid, m + e->c2 + e->root, &q[3], 8) != 0 ||
        q[0] != b + e->container_vt || q[1] != b + e->container_vt || q[2] != b + e->root_vt || q[3] != b + e->root_vt) {
        GX_WHY("the manager's first two containers are not the class NG read");
        return 0;
    }
    return m;
}

/* where C2 first differs from C1 (from compare_from on, but for the header word and the root's string): 0 = nowhere,
 * ~0 = not read */
static uint8_t gx_c2_seen[0x800]; /* C2 from compare_from on, as the last gx_c2_differs read it (gx_c2_level) */

static uint32_t gx_c2_differs(const struct ng_gametab_engine *e, uint64_t m)
{
    static uint8_t c1[0x800];
    uint8_t *const c2 = gx_c2_seen;
    const uint32_t n = e->container_bytes - e->compare_from;
    if (n > sizeof c1 || S.io.rd(S.io.pid, m + e->c1 + e->compare_from, c1, n) != 0 ||
        S.io.rd(S.io.pid, m + e->c2 + e->compare_from, c2, n) != 0)
        return ~0u;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t at = e->compare_from + i;
        if ((at >= e->header && at < e->header + 4) || (at >= e->root + e->text_from && at < e->root + e->text_to))
            continue;
        if (c1[i] != c2[i])
            return at;
    }
    return 0;
}

/* C2 set to C1 where gx_c2_differs compares them, for the kept rows' apply. With both request bytes 0 a C2 that is not
 * C1 holds nothing the game still wants: the game writes C2 whole right before each apply it asks for through it
 * (SetSettings 0x6F772CD, the load's end 0x6F73C8E, 0x6F78A4F: the copy, then the request byte), and its update reads
 * C2 only while that byte is set. But not every change of C1 goes through C2: a change for the game's device reset
 * goes into C3 and from there into C1 (0x6F77950), and the start's and a sign-out's defaults go into C1 at once
 * (0x3F72D37). C2 then stays as it was, for the whole start when the load's end took the reset's way (the saved
 * settings differ from the defaults in a row the game applies only in its reset), until the player applies a row of
 * the other kind in the Settings menu. The kept rows waited that long, and the game's apply of such a C2 would set
 * every other setting back. So NG gives C2 the bytes of C1, which is what the game's own copy 0x3F73070 does but for
 * the root's string (assigned there, left as it is here, as the compare leaves it out): plain bytes, only from the
 * first to the last that differs in each of the three parts around the header word and the string.
 * The game writes C2 and then sets its request byte on a thread of its own, so the check of the request bytes and the
 * writes are one step only while the game cannot run: the whole of it is done with the game held (gx_held, as the live
 * patches and the rows' descriptions: loader/inject.c ng_inject_held), and without a hold nothing is written. Before
 * this, the game could set a request byte and write C2 between NG's check and its up to three writes, and NG's bytes
 * went over the game's new ones. A hold can stop the game inside its copy of C2, before the request byte: so C2 must
 * also still be what this tick's look read (gx_c2_seen, read while the game ran); a C2 that changed since is one the
 * game is writing, and it is left alone. The request bytes are read again after the writes: with the game held they
 * cannot have changed, and one set all the same says the hold did not keep the game. Returns in `rc` 0 = done, 1 = the
 * game took its manager meanwhile (a request byte set: nothing is written when it was set at the check), 2 = the game
 * is writing C2 (it changed since the look: nothing is written), -1 = a read or write failed */
struct gx_level {
    const struct ng_gametab_engine *e;
    uint64_t m;
    int rc;
};

static int gx_c2_level(const struct ng_gametab_engine *e, uint64_t m)
{
    static uint8_t c1[0x800], c2[0x800];
    const uint32_t from = e->compare_from, n = e->container_bytes - from;
    const uint32_t part[3][2] = { { from, e->header },
                                  { e->header + 4, e->root + e->text_from },
                                  { e->root + e->text_to, e->container_bytes } };
    uint8_t a = 1, d = 1;
    if (n > sizeof c1 || S.io.rd(S.io.pid, m + e->c1 + from, c1, n) != 0 || S.io.rd(S.io.pid, m + e->c2 + from, c2, n) != 0 ||
        S.io.rd(S.io.pid, m + e->apply, &a, 1) != 0 || S.io.rd(S.io.pid, m + e->deferred, &d, 1) != 0)
        return -1;
    if (a || d)
        return 1;
    if (memcmp(c2, gx_c2_seen, n) != 0)
        return 2;
    for (unsigned p = 0; p < 3; p++) {
        uint32_t lo = part[p][0], hi = part[p][1];
        while (lo < hi && c1[lo - from] == c2[lo - from])
            lo++;
        while (hi > lo && c1[hi - 1 - from] == c2[hi - 1 - from])
            hi--;
        if (lo < hi && S.io.wr(S.io.pid, m + e->c2 + lo, c1 + (lo - from), hi - lo) != 0)
            return -1;
    }
    if (S.io.rd(S.io.pid, m + e->apply, &a, 1) != 0 || S.io.rd(S.io.pid, m + e->deferred, &d, 1) != 0)
        return -1;
    return a || d;
}

static void gx_c2_level_held(void *arg)
{
    struct gx_level *l = arg;
    l->rc = gx_c2_level(l->e, l->m);
}

/* how the game is held for gx_c2_level: main's (ng_gametab_holder); NULL = no way to hold it, so C2 is never set */
static int (*gx_held)(void (*fn)(void *arg), void *arg, char *why, size_t cap);

void ng_gametab_holder(int (*held)(void (*fn)(void *arg), void *arg, char *why, size_t cap))
{
    gx_held = held;
}

/* The records' defaults: this start's values (on = 1: the Settings menu open with the tab on), or the game's own bytes
 * again (on = 0). Only where a record holds the game's bytes or NG's last write; another's are left alone and counted.
 * A row whose start value is not known (taken over from an earlier run) keeps the game's */
static void gx_records(const struct ng_gametab *t, int on)
{
    for (unsigned i = 0; i < t->keeps && t->keeps <= NG_GT_KEEP; i++) {
        const struct ng_gametab_keep *k = &t->keep[i];
        uint8_t now[8], want[8];
        if (!k->reset || G.rec_done[i] == 2 || (on ? !G.base_known[i] : G.rec_done[i] != 1))
            continue;
        if (on)
            gx_default(k, G.base[i], want);
        else
            memcpy(want, k->was, 8);
        const uint64_t at = S.io.base + k->record + 0x24;
        if (S.io.rd(S.io.pid, at, now, 8) != 0)
            continue;
        const int ours = G.rec_done[i] == 1 && memcmp(now, G.rec[i], 8) == 0;
        if (memcmp(now, k->was, 8) != 0 && !ours && memcmp(now, want, 8) != 0) {
            G.rec_done[i] = 2; /* neither the game's bytes nor NG's: left alone */
            G.failed++;
            continue;
        }
        if (memcmp(now, want, 8) != 0 && S.io.wr(S.io.pid, at, want, 8) != 0)
            continue;
        G.rec_done[i] = (uint8_t)on;
        memcpy(G.rec[i], want, 8);
    }
}

/* the line of row i: set to the value (with the start's mark first, when the file does not hold it yet), or forgotten
 * when it is this start's game value. Returns 1 when the line was set (the mark is in the file then) */
static int gx_learn(const struct ng_gametab_keep *k, unsigned i, uint32_t w, int marked)
{
    char name[NG_CFG_GFX_NAME + 8];
    snprintf(name, sizeof name, "gfx_%s", k->name);
    const int back = G.base_known[i] && w == G.base[i];
    int rc;
    if (back)
        rc = ng_settings_unset(S.settings, name, 0);
    else
        rc = (marked ? 0 : ng_settings_set_word(S.settings, "gfx_" GX_PRESET, (uint32_t)G.preset)) != 0
                 ? -1
                 : ng_settings_set_word(S.settings, name, w);
    if (rc != 0)
        S.file_failed++;
    else if (back)
        G.forgot++;
    else
        G.learned++;
    return rc == 0 && !back;
}

/* The device reset for a deferred row NG applied, asked once the game took the apply (the reset then builds with the
 * new value). A reset already asked for or running comes after the apply too: the game's update does not apply while
 * a reset runs (the request byte stayed 1 through it, console fact 17), so it is enough. With the renderer not up
 * yet, asked again at the next tick */
static void gx_reset(void)
{
    const int rc = ng_reset_request(S.io.pid, S.io.base, &S.game->live, S.io.rd, S.io.wr);
    if (rc == 1) {
        G.resets++, G.reset_due = 0;
        gx_say("graphics_keep: the game's device reset asked for: it builds with the kept rows the game applies only "
               "inside it (apply %u)", G.applies);
    } else if (rc == 2) {
        G.resets_game++, G.reset_due = 0;
        gx_say("graphics_keep: a device reset of the game's is asked for or runs already: it builds with the kept rows "
               "the game applies only inside it, NG asks for none (apply %u)", G.applies);
    }
}

/* A kept row's write into C2 failed (or C2's word before it did not answer) after other rows went in: C2 then differs
 * from C1 at those rows, and every later look waited for "the game's pending settings differ" for the rest of the
 * start (the game writes C2 only whole, right before it asks for its own apply: work/reports/engine/02.md 1.2; its
 * update reads C2 only while the request byte is set). So each row NG wrote in this look goes back to the word C2 held
 * just before NG's write, and the failed row too when its write was tried (part of it may be in): the same places,
 * sizes and writer as the apply's writes, with the game's own words. Only while both request bytes still read 0, as
 * they did for the apply's writes, and only where C2 holds NG's word. The failed row is put back only when each of its
 * bytes is NG's or the game's word before (what a write that went in part way leaves); any other byte means the game
 * wrote the row meanwhile: it is left alone and *other is set (the line says so).
 * Then C2 equals C1 again and a later look applies. Returns the rows that may still hold NG's word (status.txt) */
static unsigned gx_put_back(const struct ng_gametab *t, uint64_t m, const uint32_t *want, const uint32_t *was,
                            const uint8_t *in, unsigned last, int tried, int *other)
{
    *other = 0;
    const struct ng_gametab_engine *e = t->engine;
    uint8_t a = 1, d = 1;
    const int idle = S.io.rd(S.io.pid, m + e->apply, &a, 1) == 0 && S.io.rd(S.io.pid, m + e->deferred, &d, 1) == 0 &&
                     !a && !d;
    unsigned left = 0;
    for (unsigned i = 0; i <= last; i++) {
        const struct ng_gametab_keep *k = &t->keep[i];
        const int failed = i == last;
        if (failed ? !tried : !in[i])
            continue;
        const uint64_t at = m + e->c2 + e->root + k->off;
        uint32_t now = 0;
        if (!idle || S.io.rd(S.io.pid, at, &now, k->bytes) != 0) {
            left++;
            continue;
        }
        if (failed ? now == was[i] : now != want[i])
            continue; /* the game's word (nothing of the failed write went in), or no longer NG's word */
        if (failed) {
            uint8_t nb[4], wb[4], gb[4];
            memcpy(nb, &now, 4), memcpy(wb, &want[i], 4), memcpy(gb, &was[i], 4);
            unsigned b = 0;
            while (b < k->bytes && (nb[b] == wb[b] || nb[b] == gb[b]))
                b++;
            if (b < k->bytes) {
                *other = 1; /* a byte neither NG's nor the game's before: the game wrote the row meanwhile */
                continue;
            }
        }
        if (S.io.wr(S.io.pid, at, &was[i], k->bytes) != 0)
            left++;
    }
    return left;
}

/* The kept rows into C2 and then the request byte: gx_step's apply, run with the game held where it can be (gx_held).
 * The game writes C2 whole and then sets its request byte on a thread of its own (gx_c2_level), and its update applies
 * C2 as soon as a request byte is set: an apply asked for by NG while the game is inside its copy would apply a C2 that
 * is half the game's new one. So the look's findings are read again here, with the game held: both request bytes 0 and
 * C2 equal to C1 (a hold can stop the game inside its copy, which C2 then shows). If not, nothing is written and the
 * next looks wait for the game. Without a hold the same is done with the game running, as it was before: the rows are
 * a few words, the game's own apply takes them along or writes over them, and only a copy of the game's that is under
 * way in those microseconds meets NG's request byte */
struct gx_rows {
    const struct ng_gametab *t;
    uint64_t m;
    const uint32_t *want;
    const uint8_t *has, *e1;
};

static void gx_rows_apply(void *arg)
{
    const struct gx_rows *const r = arg;
    const struct ng_gametab *const t = r->t;
    const struct ng_gametab_engine *const e = t->engine;
    const uint64_t m = r->m;
    const uint32_t *const want = r->want;
    const uint8_t *const has = r->has, *const e1 = r->e1;
    uint8_t a = 1, d = 1;
    if (S.io.rd(S.io.pid, m + e->apply, &a, 1) != 0 || S.io.rd(S.io.pid, m + e->deferred, &d, 1) != 0 || a || d ||
        gx_c2_differs(e, m) != 0) {
        G.idle = 0; /* the game took its manager since the look: the next looks say what they wait for */
        return;
    }
    int any = 0;
    char list[GX_LIST] = "";
    unsigned rows = 0, shown = 0;
    uint32_t was[NG_GT_KEEP];      /* C2's word of each row NG wrote, as read just before NG's write */
    uint8_t in[NG_GT_KEEP] = { 0 }; /* written into C2 in this look */
    for (unsigned i = 0; i < t->keeps; i++) {
        const struct ng_gametab_keep *k = &t->keep[i];
        if (!has[i] || G.refused[i] || gx_word(k, e1) == want[i])
            continue;
        const uint64_t at = m + e->c2 + e->root + k->off;
        was[i] = 0;
        const int read = S.io.rd(S.io.pid, at, &was[i], k->bytes) == 0;
        if (!read || S.io.wr(S.io.pid, at, &want[i], k->bytes) != 0) {
            /* rows may be in C2 already: put back (gx_put_back), and a line says so (once for the same row and the
             * same rows before it; the tick tries again) */
            G.row_fails++;
            int other = 0;
            const unsigned left = gx_put_back(t, m, want, was, in, i, read, &other);
            memset(G.wrote, 0, sizeof G.wrote);
            G.c2_left = left;
            if (G.fail_said[0] != i + 1 || G.fail_said[1] != rows || other) {
                G.fail_said[0] = i + 1, G.fail_said[1] = rows;
                gx_more(list, sizeof list, rows, shown);
                char after[160] = "";
                if (left)
                    snprintf(after, sizeof after, ", %u row%s of NG's not put back (the game took its settings manager, "
                             "or a read or write failed): they may stay there", left, left == 1 ? "" : "s");
                else if (rows)
                    snprintf(after, sizeof after, ", the rows put back to the game's words");
                gx_say("graphics_keep: the write of the kept row %s into the game's pending settings failed, after %u "
                       "row%s went in%s%s; the apply is not asked for%s%s (failed writes at this start: %u)", k->title,
                       rows, rows == 1 ? "" : "s", rows ? ": " : "", list, after,
                       other ? "; the failed row left alone, the game wrote another word there meanwhile" : "",
                       G.row_fails);
            }
            /* each such round writes up to 2 x rows + 1 words into the game: at most GX_TRIES at a start */
            if (rows && ++G.put_backs == GX_TRIES)
                gx_say("graphics_keep: a row's write into the game's pending settings failed after other rows went in, "
                       "each time put back: the kept rows' apply given up for this start after %u tries; the rows are "
                       "applied at the next game start", GX_TRIES);
            return;
        }
        any = 1, G.wrote[i] = in[i] = 1;
        rows++;
        gx_row(list, sizeof list, &shown, k, gx_word(k, e1), want[i]);
    }
    if (!any)
        return;
    gx_more(list, sizeof list, rows, shown);
    a = d = 1;
    const int answered = S.io.rd(S.io.pid, m + e->apply, &a, 1) == 0 && S.io.rd(S.io.pid, m + e->deferred, &d, 1) == 0;
    if (!answered || a || d) {
        /* the game took the manager meanwhile: an apply of its own takes C2 as it is, a change for its device reset
         * leaves it (the game puts that one into C3); or its request bytes did not answer. NG's rows may stay in C2 */
        memset(G.wrote, 0, sizeof G.wrote);
        G.c2_left = rows;
        gx_say("graphics_keep: %u kept row%s went into the game's pending settings, then %s: the apply is not asked for, "
               "the rows may stay there: %s", rows, rows == 1 ? "" : "s",
               answered ? "the game took its settings manager (a request byte of its own set)"
                        : "the game's request bytes did not answer",
               list);
        return;
    }
    const uint8_t one = 1;
    if (S.io.wr(S.io.pid, m + e->apply, &one, 1) != 0) {
        memset(G.wrote, 0, sizeof G.wrote);
        G.c2_left = rows;
        gx_say("graphics_keep: %u kept row%s went into the game's pending settings, then the write of its request byte "
               "failed: the apply is not asked for, the rows stay there: %s", rows, rows == 1 ? "" : "s", list);
        return;
    }
    if (G.applies)
        G.set_back++;
    G.applies++;
    G.asked = 1, G.idle = 0;
    gx_say("graphics_keep: apply %u of this start asked for (the kept rows into the game's pending settings, then its "
           "request byte): %s%s", G.applies, list,
           G.applies > 1 ? "; the game had set them back" : "");
    for (unsigned i = 0; i < t->keeps; i++)
        if (has[i] && !G.refused[i])
            G.seen[i] = want[i]; /* NG's own write: not a change of the player's */
}

static void gx_step(const struct ng_gametab *t, const struct ng_cfg *cfg)
{
    const struct ng_gametab_engine *e = t->engine;
    if (!t->keep || !e || !S.game || t->keeps > NG_GT_KEEP)
        return;
    if (!NG_SW(cfg, graphics_keep)) {
        G.state = NG_GX_OFF;
        G.stale = 0;
        gx_records(t, 0);
        return;
    }
    G.state = NG_GX_WAIT;
    const uint64_t m = gx_manager(t);
    if (!m) {
        if (G.proved < 0 || strncmp(G.why, "waiting", 7))
            G.state = NG_GX_REFUSED;
        G.idle = 0, G.stale = 0;
        return;
    }
    if (G.m && G.m != m) /* a new manager: a new start of its settings */
        memset(&G.have_base, 0, sizeof G - offsetof(struct gx, have_base));
    G.m = m;
    int32_t state = 0;
    uint8_t bits = 0, apply = 1, deferred = 1;
    static uint8_t e1[0x220], r3[0x220];
    if (S.io.rd(S.io.pid, m + e->state, &state, 4) != 0 || S.io.rd(S.io.pid, m + e->bits, &bits, 1) != 0 ||
        S.io.rd(S.io.pid, m + e->apply, &apply, 1) != 0 || S.io.rd(S.io.pid, m + e->deferred, &deferred, 1) != 0 ||
        S.io.rd(S.io.pid, m + e->c1 + e->root, e1, sizeof e1) != 0 ||
        (deferred && S.io.rd(S.io.pid, m + e->c3 + e->root, r3, sizeof r3) != 0)) {
        GX_WHY("waiting: the manager did not answer");
        G.idle = 0, G.stale = 0;
        return;
    }
    const int loaded = state == 2 && (bits & 8);
    if (!loaded) {
        GX_WHY("waiting: the game's settings are not loaded yet");
        G.idle = 0, G.stale = 0;
        return;
    }
    /* a change of the game's own that waits for its device reset, seen first at this look: said for the black box. The
     * game puts the whole page into its third container and applies it inside that reset (the player applied a row of
     * that kind in the menu). NG writes nothing there. A look twice a second can miss a short wait */
    if (deferred && !G.deferred_seen) {
        char list[GX_LIST] = "";
        unsigned rows = 0, shown = 0;
        for (unsigned i = 0; i < t->keeps; i++) {
            const uint32_t was = gx_word(&t->keep[i], e1), now = gx_word(&t->keep[i], r3);
            if (was == now)
                continue;
            rows++;
            gx_row(list, sizeof list, &shown, &t->keep[i], was, now);
        }
        gx_more(list, sizeof list, rows, shown);
        gx_say("graphics: the game holds a change of its own for its device reset (NG wrote none of it); %u FGNG Graphics "
               "row%s differ%s from the applied ones%s%s", rows, rows == 1 ? "" : "s", rows == 1 ? "s" : "", rows ? ": " : "",
               list);
    }
    G.deferred_seen = deferred != 0;
    /* the Settings menu: open, closed (the row pool read with no row in use, or not made yet), or not known (a pool
     * not as NG reads it, or no answer): then nothing is applied */
    pool_look(t);
    const int menu_open = S.pool_state == 2 && S.pool_used;
    const int menu_closed = (S.pool_state == 2 && !S.pool_used) || S.pool_none;
    G.closed = menu_closed ? G.closed + 1 : 0;
    uint32_t w[GW_WORDS];
    const int gw = gwords_read(t, w) == 0;
    /* the lines; a file of 8 KiB or more is read up to its last whole line, as the settings are */
    static char text[8192];
    int fd = S.settings[0] ? open(S.settings, O_RDONLY) : -1;
    ssize_t n = fd >= 0 ? read(fd, text, sizeof text) : 0;
    if (fd >= 0)
        close(fd);
    G.cut = n == (ssize_t)sizeof text;
    if (n < 0)
        n = 0;
    while (G.cut && n > 0 && text[n - 1] != '\n')
        n--;
    uint32_t want[NG_GT_KEEP];
    uint8_t has[NG_GT_KEEP] = { 0 };
    unsigned lines = 0;
    for (unsigned i = 0; i < t->keeps; i++)
        lines += has[i] = (uint8_t)ng_cfg_gfx_value(text, (unsigned)n, t->keep[i].name, &want[i]);
    uint32_t mark = ~0u;
    int marked = ng_cfg_gfx_value(text, (unsigned)n, GX_PRESET, &mark);
    if (!G.have_base) { /* this start's values: before NG writes anything */
        if (apply || deferred) {
            GX_WHY("waiting: the game is applying settings of its own");
            return;
        }
        if (!gw) {
            GX_WHY("waiting: FGNG's code did not answer");
            return;
        }
        uint8_t p[4];
        if (S.io.rd(S.io.pid, S.io.base + e->preset_at, p, 4) != 0) {
            GX_WHY("waiting: the game's code did not answer");
            return;
        }
        if (memcmp(p, e->preset_was, 4) && memcmp(p, e->preset_now, 4)) {
            G.proved = -1, G.state = NG_GX_REFUSED;
            GX_WHY("the game's code at %#x is neither as the game ships it nor as the PS5 preset writes it", e->preset_at);
            return;
        }
        G.preset = !memcmp(p, e->preset_now, 4);
        for (unsigned i = 0; i < t->keeps; i++) {
            G.base[i] = G.seen[i] = gx_word(&t->keep[i], e1);
            /* taken over: a row at its line's value may be an earlier run's apply, not the game's start value */
            G.base_known[i] = !(G.taken_over && has[i] && want[i] == G.base[i]);
        }
        if (lines && (!marked || mark != (uint32_t)G.preset)) { /* kept at a start with other values: kept for this one */
            if (ng_settings_set_word(S.settings, "gfx_" GX_PRESET, (uint32_t)G.preset) != 0)
                S.file_failed++;
            else
                G.carried++, marked = 1, mark = (uint32_t)G.preset;
        }
        G.have_base = 1, G.gcalls = w[GW_CALLS];
    }
    G.state = NG_GX_ON;
    G.why[0] = 0;
    gx_records(t, S.graphics == NG_GR_ON && menu_open);
    unsigned bad = 0;
    G.bad[0] = 0;
    for (unsigned i = 0; i < t->keeps; i++) {
        const struct ng_gametab_keep *k = &t->keep[i];
        if (!has[i] || (want[i] >= k->lo && want[i] <= k->hi))
            continue;
        if (strlen(G.bad) + strlen(k->name) + 8 < sizeof G.bad)
            snprintf(G.bad + strlen(G.bad), sizeof G.bad - strlen(G.bad), "%sgfx_%s", bad ? ", " : "", k->name);
        bad++;
        has[i] = 0;
    }
    G.refused_lines = bad;
    /* what the game holds now: the deferred container while a deferred change waits for the reset */
    const uint8_t *now = deferred ? r3 : e1;
    if (G.asked) { /* an apply of NG's asked for: its result once the game took the request byte */
        if (apply) {
            snprintf(G.result, sizeof G.result, "asked, the game has not applied it yet");
            return;
        }
        G.asked = 0;
        unsigned off = 0;
        for (unsigned i = 0; i < t->keeps; i++) {
            if (!G.wrote[i])
                continue;
            const uint32_t v = gx_word(&t->keep[i], e1);
            if (v != G.seen[i]) /* not taken: not applied again at this start */
                G.refused[i] = 1, G.seen[i] = v, G.not_taken++, off++;
            else
                G.reset_due |= t->keep[i].deferred;
        }
        memset(G.wrote, 0, sizeof G.wrote);
        if (off)
            snprintf(G.result, sizeof G.result, "applied, %u row%s not taken by the game", off, off == 1 ? "" : "s");
        else
            snprintf(G.result, sizeof G.result, "applied");
        gx_say("graphics_keep: the game took apply %u: %s%s", G.applies, G.result,
               G.reset_due ? "; its device reset is asked for next" : "");
    }
    if (G.reset_due)
        gx_reset();
    /* the player's changes: only while the Settings menu is open or after a build of the Graphics page, until the menu
     * was closed on two ticks and the game applied what it left with */
    const int built = (gw && w[GW_CALLS] > G.gcalls) || menu_open;
    unsigned changes = 0;
    char kept[GX_LIST] = "", back[GX_LIST] = "";
    unsigned kept_n = 0, kept_shown = 0, back_n = 0, back_shown = 0;
    for (unsigned i = 0; i < t->keeps; i++) {
        const struct ng_gametab_keep *k = &t->keep[i];
        const uint32_t v = gx_word(k, now);
        if (v == G.seen[i]) {
            G.pend_set[i] = 0;
            continue;
        }
        changes++;
        if (!built || v < k->lo || v > k->hi) { /* not the player's: the game's own (a sign-out sets its defaults back) */
            G.seen[i] = v;
            G.pend_set[i] = 0;
            G.by_game++;
            continue;
        }
        if (!G.pend_set[i] || G.pend[i] != v) { /* taken on two equal reads */
            G.pend[i] = v, G.pend_set[i] = 1;
            continue;
        }
        G.pend_set[i] = 0;
        G.seen[i] = v;
        G.refused[i] = 0;
        const unsigned learned = G.learned, forgot = G.forgot;
        if (gx_learn(k, i, v, marked && mark == (uint32_t)G.preset))
            marked = 1, mark = (uint32_t)G.preset;
        if (G.learned != learned)
            kept_n++, gx_row(kept, sizeof kept, &kept_shown, k, G.base[i], v);
        else if (G.forgot != forgot)
            back_n++, gx_row(back, sizeof back, &back_shown, k, v, v);
        has[i] = !(G.base_known[i] && v == G.base[i]), want[i] = v;
    }
    /* the player's changes this look took, for the black box: the game has applied them (or holds them for its reset) */
    if (kept_n) {
        gx_more(kept, sizeof kept, kept_n, kept_shown);
        gx_say("graphics_keep: %u change%s of the player's on FGNG Graphics kept for the next starts (this start's game "
               "value -> the new one): %s", kept_n, kept_n == 1 ? "" : "s", kept);
    }
    if (back_n) {
        gx_more(back, sizeof back, back_n, back_shown);
        gx_say("graphics_keep: %u row%s of FGNG Graphics back at this start's game value, no longer kept: %s", back_n,
               back_n == 1 ? "" : "s", back);
    }
    unsigned waiting = 0;
    for (unsigned i = 0; i < t->keeps; i++)
        waiting += G.pend_set[i];
    if (!waiting && gw && G.closed >= 2 && !apply && !deferred)
        G.gcalls = w[GW_CALLS]; /* settled: a later change without a build is the game's */
    /* the apply: once at the start, then again when the game set a kept row back (at most 3 times) */
    unsigned differ = 0;
    for (unsigned i = 0; i < t->keeps; i++)
        differ += has[i] && !G.refused[i] && gx_word(&t->keep[i], e1) != want[i];
    G.to_apply = differ;
    static const char differs[] = "the game's pending settings differ from its applied ones";
    uint32_t c2 = 0;
    const char *wait = apply || deferred  ? "the game is applying settings of its own"
                       : menu_open        ? "the Settings menu is open"
                       : !menu_closed     ? "the game's row pool is not as NG reads it (the Settings menu may be open)"
                       : changes          ? "a change of the game's is being read"
                       : G.reset_due      ? "the device reset for the last apply is not asked for yet"
                       : (c2 = gx_c2_differs(e, m)) == ~0u ? "the manager did not answer"
                       : c2               ? differs
                                          : NULL;
    G.idle = wait ? 0 : G.idle + 1;
    G.stale = wait == differs ? G.stale + 1 : 0;
    if (!wait)
        G.c2_left = 0; /* C2 equals C1: nothing of NG's left there */
    G.wait[0] = 0;
    if (!differ)
        return;
    if (G.applies && G.set_back >= 3)
        return;
    if (G.put_backs >= GX_TRIES) { /* given up: no more writes at this start (gx_put_back's rounds) */
        snprintf(G.wait, sizeof G.wait, "a row's write failed each time: given up for this start after %u tries; the "
                 "rows are applied at the next game start", GX_TRIES);
        return;
    }
    /* a C2 that is not C1 on two looks in a row, with all else idle and a kept row to apply: set to C1 (gx_c2_level),
     * with the game held, so the next looks find the manager idle and the apply is asked for. At most GX_TRIES times
     * at a start, a hold that could not be had included: a stop that does not hold costs the game up to 500 ms
     * (loader/hold.h) */
    if (wait == differs && G.stale >= 2 && G.levels < GX_TRIES) {
        struct gx_level l = { e, m, -1 };
        char why[120] = "there is no way to hold it";
        const int held = gx_held && gx_held(gx_c2_level_held, &l, why, sizeof why) == 0;
        const int rc = l.rc;
        G.levels++, G.stale = 0;
        char not_held[280];
        snprintf(not_held, sizeof not_held, "the game could not be held for NG's write (%s), NG wrote nothing, %s", why,
                 G.levels < GX_TRIES ? "tried again at a later look" : "not tried again at this start");
        gx_say("graphics_keep: the game's pending settings differed from its applied ones at container +%#x with no "
               "apply asked for (old ones: the game writes them only for an apply of its own that is not for its device "
               "reset); %s (time %u of at most %u at this start)", c2,
               !held     ? not_held
               : rc == 0 ? "NG set them to the applied ones, the kept rows' apply is asked for next"
               : rc == 1 ? "the game took its settings manager meanwhile (a request byte of its own set), NG wrote no more"
               : rc == 2 ? "the game is writing them (they changed since NG's look), NG wrote nothing"
               : G.levels < GX_TRIES ? "a read or write of NG's there failed, tried again at a later look"
                                     : "a read or write of NG's there failed, not tried again at this start",
               G.levels, GX_TRIES);
    }
    if (wait) {
        if (wait == differs)
            snprintf(G.wait, sizeof G.wait, "waiting: %s at container +%#x", wait, c2);
        else
            snprintf(G.wait, sizeof G.wait, "waiting: %s", wait);
        return;
    }
    if (G.idle < 2)
        return;
    struct gx_rows r = { t, m, want, has, e1 };
    char why[120];
    if (!gx_held || gx_held(gx_rows_apply, &r, why, sizeof why) != 0)
        gx_rows_apply(&r); /* no hold to be had (a debugger on the game, or the stop not taken): as before the hold */
}

static unsigned forget_acts; /* Forget Graphics Changes done since the loader was sent (ng_gametab_forget) */

int ng_gametab_forget(const char *settings)
{
    const int lines = ng_settings_count(settings, "gfx_", 1), mark = ng_settings_count(settings, "gfx_" GX_PRESET, 0);
    if (lines < 0 || mark < 0 || ng_settings_unset(settings, "gfx_", 1) != 0)
        return -1;
    forget_acts++;
    return lines - mark;
}

int ng_gametab_forget_step(struct ng_cfg *cfg, const char *settings, struct ng_once *once, char *bb, size_t bb_cap,
                           char *note, size_t note_cap)
{
    if (!NG_SW(cfg, graphics_forget) || !ng_settings_once(settings, "graphics_forget", 0, once))
        return 0;
    cfg->graphics_forget = 0;
    const int rows = once->stuck ? -1 : ng_gametab_forget(settings);
    if (rows < 0) {
        snprintf(bb, bb_cap, "graphics_forget: settings.txt could NOT be written: the FGNG Graphics lines stay");
        snprintf(note, note_cap, "Forget Graphics Changes: the settings file could not be written. Nothing was forgotten.");
        return 1;
    }
    snprintf(bb, bb_cap, "graphics_forget: %d FGNG Graphics line%s forgotten: the next game start has the game's own values",
             rows, rows == 1 ? "" : "s");
    if (rows)
        snprintf(note, note_cap, "FGNG Graphics: %d change%s forgotten. The next game start has the game's own values.", rows,
                 rows == 1 ? "" : "s");
    else
        snprintf(note, note_cap, "FGNG Graphics: no change was kept. Nothing to forget.");
    return 1;
}

static int gx_status(char *out, size_t cap)
{
    const struct ng_gametab *t = S.tab;
    if (!t || !t->keep)
        return 0;
    if (G.state == NG_GX_OFF)
        return snprintf(out, cap, "game_graphics_kept=off (graphics_keep=0): FGNG Graphics' rows are the game's at each "
                        "start\n");
    if (G.state == NG_GX_REFUSED)
        return snprintf(out, cap, "game_graphics_kept=refused: %s; nothing written into the game's settings\n", G.why);
    if (G.state == NG_GX_WAIT || !G.have_base)
        return snprintf(out, cap, "game_graphics_kept=%s\n", G.why[0] ? G.why : "waiting: not looked at yet");
    char rows[480] = "", refused[240] = "", over[144] = "", left[288] = "", due[96] = "";
    unsigned kept = 0, unknown = 0, resets = 0, no = 0;
    for (unsigned i = 0; i < t->keeps; i++) {
        unknown += !G.base_known[i];
        resets += t->keep[i].reset && G.base_known[i] && G.rec_done[i] != 2;
        if (G.refused[i]) {
            if (strlen(refused) + strlen(t->keep[i].title) + 4 < sizeof refused)
                snprintf(refused + strlen(refused), sizeof refused - strlen(refused), "%s%s", no ? ", " : ": ",
                         t->keep[i].title);
            no++;
        }
        if (G.base_known[i] && G.seen[i] != G.base[i]) {
            if (strlen(rows) + strlen(t->keep[i].title) + 24 < sizeof rows)
                snprintf(rows + strlen(rows), sizeof rows - strlen(rows), "%s%s %u", kept ? ", " : ": ", t->keep[i].title,
                         (unsigned)G.seen[i]);
            kept++;
        }
    }
    if (G.c2_left)
        snprintf(left, sizeof left, "; %u row%s of NG's may be left in the game's pending settings (a write failed, or "
                 "the game took its settings manager meanwhile): no apply until they match its applied ones (NG sets "
                 "them to those before an apply, at most %u times at a start)", G.c2_left, G.c2_left == 1 ? "" : "s", GX_TRIES);
    if (G.to_apply)
        snprintf(due, sizeof due, "; %u kept line%s not applied yet (the game still has its own value there)",
                 G.to_apply, G.to_apply == 1 ? "" : "s");
    if (unknown)
        snprintf(over, sizeof over, "; taken over from an earlier run: this start's values not known for %u row%s (their "
                 "lines are never forgotten in this run)", unknown, unknown == 1 ? "" : "s");
    return snprintf(out, cap, "game_graphics_kept=%u row%s off this start's game value%s%s%s; apply %u time%s (%s), %u device "
                    "reset%s asked (%u more done by a reset of the game's); %u set back by the game and set again, %u not "
                    "taken by the game (not applied again at this start%s), %u changes of the game's own not taken; %u "
                    "lines written, %u forgotten (back at this start's value), %u times kept for a start with other "
                    "graphics than when they were kept, %u times all forgotten by Forget Graphics Changes; Restore gives "
                    "this start's value on %u rows while the Settings menu is open%s%s%s%s%s%s\n",
                    kept, kept == 1 ? "" : "s", rows, due, over, G.applies, G.applies == 1 ? "" : "s",
                    G.wait[0] ? G.wait : G.result[0] ? G.result : "nothing to apply", G.resets, G.resets == 1 ? "" : "s",
                    G.resets_game, G.set_back, G.not_taken, refused, G.by_game, G.learned, G.forgot, G.carried,
                    forget_acts, resets,
                    G.failed ? " (a record not as NG read it was left alone)" : "",
                    G.refused_lines ? "; lines refused (out of the row's range): " : "", G.bad,
                    G.cut ? "; settings.txt is 8 KiB or more: new rows cannot be kept" : "",
                    S.file_failed ? "; settings.txt could NOT be written" : "", left);
}

void ng_gametab_model(int model)
{
    S.model = model;
}

/* Each live row's default for the game's own reset (struct ng_gametab_row dflt): the preset's value, or NG's default,
 * as the row shows it. Written when it changed (a preset chosen, the output's HDR followed) */
static void row_defaults(const struct ng_gametab *t, const struct ng_cfg *cfg)
{
    struct ng_cfg def;
    ng_preset_defaults(&def, cfg->preset, S.model);
    for (unsigned r = 0; r < t->rows; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        if (!row_live(row) || !row->dflt)
            continue;
        const double d = (double)to_row(row, *field(&def, row));
        uint64_t bits;
        memcpy(&bits, &d, 8);
        const uint64_t at = (row->space ? S.menu_at : S.io.base) + row->dflt;
        uint64_t have = ~bits;
        if (!S.dflt_set[r] && S.io.rd(S.io.pid, at, &have, 8) == 0 && have == bits)
            S.dflt[r] = bits, S.dflt_set[r] = 1; /* as the generator or an earlier run wrote it */
        if (S.dflt_set[r] && S.dflt[r] == bits)
            continue;
        if (S.io.wr(S.io.pid, at, &d, 8) == 0)
            S.dflt[r] = bits, S.dflt_set[r] = 1;
    }
}

/* ng_gametab_tick (`all` 1) and ng_gametab_rows_tick (0: FGNG's rows only) */
static int tick(struct ng_cfg *cfg, int all)
{
    const struct ng_gametab *t = S.tab;
    if (!S.added || !t)
        return 0;
    S.cfg = *cfg; /* what main's tick read from settings.txt */
    S.took = 0;   /* one a poll took between ticks is in settings.txt, which main's tick read */
    const enum ng_gametab_poll_result polled = look(all);
    if (all && (polled == NG_GT_POLL_SETTINGS || polled == NG_GT_POLL_BUILT)) {
        graphics_step(t);
        image_tick(t);
        gx_step(t, cfg);
    } else if (polled == NG_GT_POLL_SETTINGS || polled == NG_GT_POLL_BUILT)
        gx_records(t, 0); /* NG's core is not in the game: the records' defaults are the game's own again */
    if (polled == NG_GT_POLL_SETTINGS || polled == NG_GT_POLL_BUILT)
        row_defaults(t, cfg);
    if (S.took) { /* a change taken at a rebuild (take_pending): cfg follows at once */
        S.took = 0;
        *cfg = S.cfg;
        return 1;
    }
    if (polled != NG_GT_POLL_BUILT)
        return 0; /* the page was not built yet, or built again: the rows got the settings, nothing is the player's;
                   * or the game did not answer as a live one: nothing more is read from it */
    uint8_t changed[NG_GT_ROWS] = { 0 }, resets[NG_GT_ROWS] = { 0 };
    int any = 0;
    uint32_t now[NG_GT_ROWS];
    /* the reset counts first: a reset between the two reads then shows as a changed row, taken as the reset at the
     * next tick, never as a change of the player's */
    if (S.io.rd(S.io.pid, S.io.base + t->resets_at, resets, t->rows) != 0) {
        forget_pending();
        return 0;
    }
    for (unsigned r = 0; r < t->rows; r++) {
        now[r] = 0;
        if (row_live(&t->row[r]) && S.io.rd(S.io.pid, row_at(&t->row[r]), &now[r], t->row[r].bytes) != 0) {
            forget_pending();
            return 0; /* the game is going: nothing more */
        }
    }
    /* A game that is closing still answers reads for a moment, with zeros where its memory already went: that is not
     * the player. The rows count only when, after they were read, the page's counter and the jump into FGNG's code
     * are still what they were, and no changed row holds a value its widget cannot give. The player changes one row
     * at a time: more than 2 rows changed at once is not the player either, and the whole tick is left.
     * "At once" counts the rows that differ from what the tick before read (from a live game): a row that waits for
     * its second read and holds its value is not counted again. A tick left for this still becomes the read the next
     * tick counts from, so rows that keep their new values are taken two ticks later and nothing stays refused. */
    {
        uint32_t calls = 0;
        unsigned changes = 0;
        if (S.io.rd(S.io.pid, S.io.base + t->calls_at, &calls, 4) != 0) {
            forget_pending();
            return 0;
        }
        if (calls > S.calls_seen)
            return 0; /* built again while the rows were read: the next poll gives the rows the settings */
        if (calls != S.calls_seen || !hook_answers(t)) {
            S.closing++;
            forget_pending();
            return 0;
        }
        for (unsigned r = 0; r < t->rows; r++)
            if (row_live(&t->row[r]) && now[r] != S.last[r] &&
                (now[r] < (uint32_t)t->row[r].min || now[r] > (uint32_t)t->row[r].max)) {
                S.closing++;
                forget_pending();
                return 0;
            }
        for (unsigned r = 0; r < t->rows; r++)
            if (row_live(&t->row[r])) {
                changes += now[r] != S.prev[r];
                S.prev[r] = now[r];
            }
        if (changes > 2) {
            S.too_many++;
            forget_pending();
            return 0;
        }
    }
    restores(t, cfg, resets, now); /* only from a look the game answered as a live one, not a closing game's counts */
    for (unsigned r = 0; r < t->rows; r++)
        if (row_live(&t->row[r]))
            turn_seen(r, now[r]);
    for (unsigned r = 0; r < t->rows; r++) {
        const struct ng_gametab_row *row = &t->row[r];
        const uint32_t w = now[r];
        if (!row_live(row))
            continue;
        if (w != S.last[r]) { /* changed in the menu, or a glitch of one read: taken when the tick before read the same */
            if (!S.pending_set[r] || S.pending[r] != w) {
                S.pending[r] = w;
                S.pending_set[r] = 1;
                continue; /* nothing written into the row while it is not settled */
            }
            S.pending_set[r] = 0;
            S.last[r] = w;
            const int32_t v = from_row(row, w);
            if (*field(cfg, row) != v) {
                *field(cfg, row) = v;
                changed[r] = 1;
                any = 1;
                S.from_menu++;
            }
            continue;
        }
        S.pending_set[r] = 0; /* back to what it was: the read before was not the player's */
        const uint32_t want = to_row(row, *field(cfg, row));
        if (want != w && S.io.wr(S.io.pid, row_at(row), &want, row->bytes) == 0) { /* changed in settings.txt */
            S.last[r] = S.prev[r] = want; /* the next read of it is not a change */
            S.from_file++;
            turn_forget(r);
        }
    }
    if (any && write_settings(cfg, changed, 0) != 0)
        S.file_failed++;
    S.cfg = *cfg;
    return any;
}

int ng_gametab_tick(struct ng_cfg *cfg)
{
    return tick(cfg, 1);
}

int ng_gametab_turned_on(const char *name)
{
    const struct ng_gametab *t = S.tab;
    for (unsigned r = 0; S.added && t && r < t->rows; r++)
        if (t->row[r].bytes == 1 && !strcmp(t->row[r].name, name)) {
            S.watched[r] = 1;
            const int on = S.turned_on[r];
            S.turned_on[r] = 0;
            return on;
        }
    return 0;
}

void ng_gametab_watch(void)
{
    const struct ng_gametab *t = S.tab;
    if (!S.added || !t || !S.calls_seen)
        return;
    uint32_t now[NG_GT_ROWS], calls = 0;
    unsigned any = 0;
    for (unsigned r = 0; r < t->rows; r++)
        any += S.watched[r] && row_live(&t->row[r]);
    /* read as the tick reads: the page not built again since the tick (else its rows are the settings, not the
     * player's), between two answers of FGNG's hook, each value one its widget can give */
    if (!any || S.io.rd(S.io.pid, S.io.base + t->calls_at, &calls, 4) != 0 || calls != S.calls_seen || !hook_answers(t))
        return;
    for (unsigned r = 0; r < t->rows; r++) {
        now[r] = 0;
        if (S.watched[r] && row_live(&t->row[r]) && S.io.rd(S.io.pid, row_at(&t->row[r]), &now[r], t->row[r].bytes) != 0)
            return;
    }
    if (!hook_answers(t))
        return;
    S.watch_looks++;
    for (unsigned r = 0; r < t->rows; r++)
        if (S.watched[r] && row_live(&t->row[r]) && now[r] >= (uint32_t)t->row[r].min && now[r] <= (uint32_t)t->row[r].max)
            turn_seen(r, now[r]);
}

int ng_gametab_rows_tick(struct ng_cfg *cfg)
{
    return tick(cfg, 0);
}

/* --- a row's description while its change waits for the next start ---
 * A row with a second description (struct ng_gametab_row wait_text: those that take effect at the next game start) shows
 * it while its change waits; its text object's string pointer is moved between the two, only where it holds one of
 * them, with the game held (no read of the game's text can see half a pointer). The second descriptions are in NG's
 * menu block, so only once its rows are live. Whether the game's description panel reads the text again while it shows
 * the row is not proven: the notification (loader/restart.c) says it as well */

/* the row's wanted state: 1 = its second description; -1 = none to show (no second description, no block) */
static int wait_want(const struct ng_gametab_row *r, int (*waits)(const char *name))
{
    if (!r->wait_text || S.menu != NG_MB_LIVE || !S.added || S.route != 0)
        return -1;
    return waits(r->name) == 1;
}

int ng_gametab_wait_due(int (*waits)(const char *name))
{
    for (unsigned i = 0; S.tab && i < S.tab->rows && i < NG_GT_ROWS; i++) {
        const int want = wait_want(&S.tab->row[i], waits);
        if (want < 0 || want == S.wait_shown[i]) {
            if (want >= 0)
                S.wait_gave[i] = 0;
            continue;
        }
        if (S.wait_gave[i] != want + 1)
            return 1;
    }
    return 0;
}

int ng_gametab_wait_texts(int (*waits)(const char *name))
{
    int moved = 0;
    for (unsigned i = 0; S.tab && i < S.tab->rows && i < NG_GT_ROWS; i++) {
        const struct ng_gametab_row *r = &S.tab->row[i];
        const int want = wait_want(r, waits);
        if (want < 0 || want == S.wait_shown[i] || S.wait_gave[i] == want + 1)
            continue;
        const uint64_t own = (r->space ? S.menu_at : S.io.base) + r->desc_text, second = S.menu_at + r->wait_text;
        const uint64_t at = (r->space ? S.menu_at : S.io.base) + r->desc_ptr, to = want ? second : own;
        uint64_t have = 0, back = 0;
        if (S.io.rd(S.io.pid, at, &have, 8) != 0 || (have != own && have != second)) {
            S.wait_gave[i] = (uint8_t)(want + 1), S.wait_refused++;
            snprintf(S.wait_why, sizeof S.wait_why, "%s: its text object holds %#llx, neither of its descriptions", r->name,
                     (unsigned long long)have);
            continue;
        }
        if (have != to &&
            (S.io.wr(S.io.pid, at, &to, 8) != 0 || S.io.rd(S.io.pid, at, &back, 8) != 0 || back != to)) {
            S.io.wr(S.io.pid, at, &have, 8);
            S.wait_gave[i] = (uint8_t)(want + 1), S.wait_refused++;
            snprintf(S.wait_why, sizeof S.wait_why, "%s: its text object could not be written", r->name);
            continue;
        }
        S.wait_shown[i] = (uint8_t)want, S.wait_gave[i] = 0, S.wait_writes++, moved++;
    }
    return moved;
}

void ng_gametab_wait_refused(int (*waits)(const char *name), const char *why)
{
    for (unsigned i = 0; S.tab && i < S.tab->rows && i < NG_GT_ROWS; i++) {
        const int want = wait_want(&S.tab->row[i], waits);
        if (want >= 0 && want != S.wait_shown[i] && S.wait_gave[i] != want + 1)
            S.wait_gave[i] = (uint8_t)(want + 1), S.wait_refused++;
    }
    snprintf(S.wait_why, sizeof S.wait_why, "%s", why);
}

int ng_gametab_status(char *out, size_t cap)
{
    if (!cap)
        return 0;
    int n;
    if (!S.ran)
        n = snprintf(out, cap, "game_menu=not added: the launch did not reach the game's start\n");
    else if (!S.added)
        n = snprintf(out, cap, "game_menu=not added: %s\n", S.why);
    else {
        char where[160];
        if (S.route == 1)
            snprintf(where, sizeof where, "on the game's Display tab (menu_page=1)");
        else if (S.graphics == NG_GR_ON)
            snprintf(where, sizeof where, "in its own tab \"%s\", with a second tab \"%s\" for the game's Graphics page "
                     "(menu_graphics=1)", S.tab->tab_title, S.tab->graphics_tab_title);
        else
            snprintf(where, sizeof where, "in its own tab \"%s\"", S.tab->tab_title);
        const unsigned block = S.tab->rows - S.tab->rows_base;
        n = snprintf(out, cap,
                     "game_menu=added: %u rows %s of the game's Settings menu (%u in the game's memory, %u in NG's menu "
                     "block%s), code at %#x (%s)\n"
                     "game_menu_game=FGNG's page built %u time%s, tab added %u time%s\n"
                     "game_menu_changes=%u from the menu, %u from settings.txt%s; %u turned Off and On (Write Report), "
                     "%u looks between ticks\n"
                     "game_menu_refused=%u looks the game did not answer as a live one (the game was closing: page counter "
                     "dropped, FGNG's hook gone, or a row held a value its widget cannot give), %u ticks with more than 2 "
                     "rows changed at once (left for one tick), %u menu changes lost to a page rebuild (the settings went "
                     "back in)\n",
                     S.menu == NG_MB_LIVE ? S.tab->rows : S.tab->rows_base, where, S.tab->rows_base, block,
                     !block || S.menu == NG_MB_LIVE ? "" : ", not shown: see game_menu_block=", S.code_at, S.why, S.calls,
                     S.calls == 1 ? "" : "s", S.tabs,
                     S.tabs == 1 ? "" : "s", S.from_menu, S.from_file,
                     S.file_failed ? "; settings.txt could NOT be written" : "", S.turns, S.watch_looks,
                     S.closing, S.too_many, S.lost);
        int m = 0;
        if (n > 0 && (size_t)n < cap) { /* Restore Default and Restore All (restores) */
            m = snprintf(out + n, cap - (size_t)n, "game_menu_restore=Restore Default %u, Restore All %u (presses seen on "
                         "FGNG's tab); %u rows back to the preset or default\n", S.restore_one, S.restore_all,
                         S.restored);
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap) { /* the second descriptions of the rows whose change waits for the next start */
            unsigned shown = 0;
            for (unsigned i = 0; i < S.tab->rows && i < NG_GT_ROWS; i++)
                shown += S.wait_shown[i];
            m = snprintf(out + n, cap - (size_t)n, "game_menu_wait_texts=%u rows show that their change waits for the next "
                         "start; %u moves, %u refused%s%s\n", shown, S.wait_writes, S.wait_refused,
                         S.wait_why[0] ? ", the last: " : "", S.wait_why);
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap) {
            /* NG's menu block: taken or refused, its size, how many rows are on */
            if (!block)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_block=none: every row is in the game's memory\n");
            else if (S.menu == NG_MB_LIVE)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_block=%s; %u of its %#x bytes filled, %u rows on (%u rows "
                             "in all), FGNG's page built with them %u time%s; %u descriptions of FGNG Graphics' rows on\n",
                             S.menu_why, S.tab->menu_content, (unsigned)(S.menu_want ? S.menu_want : S.tab->menu_bytes), block,
                             S.tab->rows, S.mcalls, S.mcalls == 1 ? "" : "s", S.tab->graphics_descs);
            else
                m = snprintf(out + n, cap - (size_t)n, "game_menu_block=%s; 0 of its %u rows on: FGNG Settings shows its "
                             "first %u rows\n", S.menu_why[0] ? S.menu_why : "not asked for", block, S.tab->rows_base);
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap) {
            if (S.pool_state == 2)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool=the game's row pool holds %u rows, %u in use at the "
                             "last look, at most %u seen in use\n", S.pool_rows, S.pool_used, S.pool_used_max);
            else if (S.pool_state == 1)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool=not as NG reads it (row size %#x, word +0x28 %#x)\n",
                             S.pool_size_seen, S.pool_mark_seen);
            else
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool=not read (not made yet, or the game did not answer)"
                             "%s\n", S.pool_used_max ? "; it was read before" : "");
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap) {
            char seen[200] = "";
            if (S.gcalls || S.gtabs || S.graphics_used != ~0u)
                snprintf(seen, sizeof seen, "; the Graphics page built %u time%s, the tab added %u time%s%s", S.gcalls,
                         S.gcalls == 1 ? "" : "s", S.gtabs, S.gtabs == 1 ? "" : "s",
                         S.graphics_used != ~0u ? ", at most " : "");
            if (S.graphics_used != ~0u && strlen(seen) + 64 < sizeof seen)
                snprintf(seen + strlen(seen), sizeof seen - strlen(seen), "%u rows of the pool in use right after its builds",
                         S.graphics_used);
            m = snprintf(out + n, cap - (size_t)n, "game_menu_graphics=%s%s\n",
                         S.graphics_why[0] ? S.graphics_why : "off (menu_graphics=0)", seen);
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap && S.grow != NG_GROW_NONE) {
            /* the larger pool, and the answer to console probe L1: was the pool made before NG's launch stop? */
            if (S.grow == NG_GROW_IN)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool_start=the pool was not made yet at NG's launch stop: "
                             "the patch for a pool %u times larger was put in (game_menu_pool= says what the game made)\n",
                             S.tab->pool_grow_times);
            else if (S.grow == NG_GROW_LATE)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool_start=the game had made its pool before NG's launch "
                             "stop (%u rows): not changed\n", S.grow_rows);
            else if (S.grow == NG_GROW_REFUSED)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool_start=refused: %s\n", S.grow_why);
            else if (S.grow == NG_GROW_SEEN)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool_start=an earlier run of the loader put the patch for a "
                             "larger pool in at the launch stop\n");
            else
                m = snprintf(out + n, cap - (size_t)n, "game_menu_pool_start=the patch for a larger pool is not in this game\n");
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
        if (n > 0 && (size_t)n < cap) {
            /* rows that show the game's Stepper on a borrowed list, by name and list id (for the screen check). The
             * image's rows always; the menu block's only while the block is live (else those rows are not on the page) */
            char lists[640] = "";
            unsigned k = 0, off = 0;
            for (unsigned r = 0; r < S.tab->rows; r++) {
                if (!S.tab->row[r].list)
                    continue;
                if (!row_live(&S.tab->row[r])) {
                    off++;
                    continue;
                }
                if (strlen(lists) + 48 < sizeof lists)
                    snprintf(lists + strlen(lists), sizeof lists - strlen(lists), "%s%s %#x", k ? ", " : "",
                             S.tab->row[r].name, S.tab->row[r].list);
                k++;
            }
            char more[96] = "";
            if (off)
                snprintf(more, sizeof more, "; %u more in NG's menu block, not on (game_menu_block= says why)", off);
            if (k)
                m = snprintf(out + n, cap - (size_t)n, "game_menu_lists=%u row%s show the game's Stepper with FGNG's "
                             "names: %s%s\n", k, k == 1 ? "" : "s", lists, more);
            else
                m = snprintf(out + n, cap - (size_t)n, "game_menu_lists=none: named rows show a number, the names in "
                             "their description%s\n", more);
            if (m < 0 || (size_t)m >= cap - (size_t)n)
                m = 0;
            n += m;
        }
    }
    if (S.ran && n > 0 && (size_t)n < cap) { /* FGNG Graphics over a restart */
        const int m = gx_status(out + n, cap - (size_t)n);
        if (m > 0 && (size_t)m < cap - (size_t)n)
            n += m;
    }
    if (S.ran && n > 0 && (size_t)n < cap) { /* the pause image's line */
        const int m = image_status(out + n, cap - (size_t)n);
        if (m > 0 && (size_t)m < cap - (size_t)n)
            n += m;
    }
    if (S.ran && n > 0 && (size_t)n < cap) { /* and with the scale, its trace */
        const int m = image_trace(out + n, cap - (size_t)n);
        if (m > 0 && (size_t)m < cap - (size_t)n)
            n += m;
    }
    if (n < 0 || (size_t)n >= cap) {
        out[0] = 0;
        return 0;
    }
    return n;
}
