/* live.c - the render size and the output changed while the game runs, the texture LOD bias below the output, and the
 * heat haze's input cleared after a reset: ps5-mvfg's Upscaling page (Sword: m3b3/upscale_live.inc, lod_bias.inc).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * His method, his order. The game's own TAA upscaler sets its render and post-chain scales in one entry of its table
 * (the profile's live.size_slot). With live_taa the loader points that entry at the size blob (core/sizestub.c), which
 * puts the wanted scales over the game's own, and takes a new mode only inside the game's device reset. The loader
 * asks for that reset as the game's own setter does (one byte, 1), only while the renderer is up, no reset is asked
 * for or running and the TAA upscaler is the one in use; the game's render thread does the rest at a point of its
 * own. A reset that did not take the mode (no call of the entry inside it) is asked again: 3 one after another, then
 * one every 5 s, 15 in all. live_taa 0: first back to the size the game started with (the same way), then the game's
 * own entry back; when the resets do not take it, the blob stays in, passing the size the images were made with, until
 * a later reset of the game's own takes it. The game's images re-made at another size are a new set for the core
 * (core/motion.c: the words of its images change), so no frame is made across a reset.
 *
 * His render rows: 1440p (as the game started), 1080p (1/2 of the 3840-wide display), 720p (1/3), only when the game
 * started at 1440p or 1080p, never above the size it started with. His output rows: 1440p, or the display's size (post
 * chain 1.0: 3840 x 2160, the game's display buffers; the console scales them to the TV) only when the game started at
 * its own 2/3 and 2/3; at the display's size the render is 1/2 of it at most. A render row lowers the render scale
 * only: the TAA upscales it to the post chain. The launch size (Launch Render Size, games/gta6/patches.c render_size)
 * gives both scales its share, so its post chain is that size too: 1080p there is not TAA Render 1080p here (the reason
 * the two differ is in patches.c).
 *
 * The texture LOD bias (lod_bias) is the upscaler's blob's (core/applystub.c): this file only says it is wanted, and
 * only with live_taa (the rows of the section Game TAA do nothing while TAA Live Sizes is Off).
 *
 * The heat haze (his #194): a reset frees the haze's 1/8-size targets and makes them again without clearing their
 * memory; the second one is the distortion input and nothing writes it, so after some resets far detail turned to
 * "wavy glass". Once after each change of that image (its object, its memory, or a reset of NG's), when it is a
 * single-level 2D image without compression of at most 8 MiB, it is cleared. What NG does otherwise than he does:
 *   - only with haze_fix=1 (off by default until a console run proves this way; his is on unless nohazefix), and only
 *     after a reset that went through NG's blob in this run (reset_calls not 0). A game's start gets zeroed pages, so
 *     at the game's own size there is nothing to gain. His also runs after the game's own resets (an HDR change) on
 *     PSSR; NG's only where the live render is usable (the TAA upscaler);
 *   - he clears it on the render thread right after the game's apply, in the same frame. Here the loader does it at
 *     its next tick (half a second at most later; a GPU pass may already read the image then), with the game held
 *     (SIGSTOP: a short hitch, longer for a large image: every 4 KiB piece is written and read back), after checking
 *     again that no reset is asked for or running, that no reset went through the blob since the tick began, and
 *     that the image is still the same one. A hold that lands inside the game's free of the image, between the free
 *     and its pointer set to 0, still passes that check (the window is a few instructions long);
 *   - his range check (sceKernelQueryMemoryProtection: the whole image inside one CPU read-write mapping) is a call of
 *     the game's own process; the loader cannot make it. Instead the image is written by the system's debugger call
 *     only, never by the page-table way (loader/access.h), which ignores page protection: that call refuses a page
 *     that is not mapped, not one of a neighbour's mapping. Where it cannot write (firmware 11.60 is seen so),
 *     nothing is cleared and status.txt says so.
 *
 * The L3+R3 effect at a lower render (his ul_fx_check and the effect's own memory) is the core's (core/fx.c): it must
 * write the game's descriptor heap through the game's own mapping and map memory in the game's process. This file
 * gives it the profile's places in struct ng_fx_block (common/ng_fx.h), reads what it did for status.txt, holds NG's
 * reset requests until the game's memory is back under the effect's colour image (at most FX_WAIT_TICKS: the core puts
 * it back within a second once it sees the new mode), and asks for the same before NG's core leaves (ng_live_leave).
 * What the core did with the colour image's memory also goes into the black box, one line at each change (fx_said):
 * when a game ends by itself, the last such line says whether NG's memory was under the image then, and since when
 * (a crash minutes after a live render change on a base PS5, tester row B5-27, could not be told from the game's own
 * without it).
 *
 * Writes into the game (the size entry, the reset byte, the haze's image) are made with the game held. Every place is
 * the profile's, used only when the profile's proofs hold (games/gta6/game.c).
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "live.h"
#include "preset.h"
#include "reset.h"
#include "../common/ng_fx.h"

#define TRIES_FAST 3   /* resets asked for one mode, one after another */
#define TRIES_SLOW 12  /* then one every SLOW_TICKS, before giving up */
#define SLOW_TICKS 10u /* 5 s of ticks */
#define HAZE_MAX   (8u << 20)
#define END_WAIT_MS 6000u
#define FX_WAIT_TICKS 6u     /* a reset of NG's waits at most 3 s for the game's memory under the effect's image */
#define FX_LEAVE_MS   1500u  /* NG leaves: the wait for the same */
#define FX_SAY_TICKS  20u    /* 10 s: the least time between two black box lines for ordinary changes of the effect */
#define FX_SAY_LINES  32u    /* lines for ordinary changes in one run; from then on one for every FX_SAY_EVERY-th */
#define FX_SAY_EVERY  64u

static struct {
    int usable;               /* the proofs held, the size entry was the game's, struct ng_live went in */
    char why[160];            /* why not */
    uint64_t block_at, stub_at, slot_at, original, object;
    uint64_t fx_at;           /* struct ng_fx_block in the spare data */
    unsigned tick;
    /* the game as it started (read once, with the entry the game's) */
    int ready;
    uint32_t top, top_h, post0;
    int out_ok, render_ok;
    char ready_said[300];
    /* the entry and the mode */
    int hooked, removing, stuck;
    uint64_t mode;            /* the wanted mode, as written into struct ng_live */
    int tries;
    unsigned next_try;
    int req_open;
    uint64_t req_calls;       /* reset_calls when the reset was asked for */
    unsigned asked, ran, untaken;
    struct ng_live seen;      /* the block as last read */
    uint32_t sizes[4], scales[2];
    /* the heat haze */
    uint64_t hz_gen;
    unsigned hz_n;
    uint32_t hz_why, hz_w, hz_h, hz_fmt, hz_sw;
    uint64_t hz_bytes, hz_nonzero, hz_base;
    /* the LOD bias */
    int lod_places;
    uint8_t lod_sent;
    uint8_t lod_gated; /* lod_bias=1 while live_taa is 0: nothing asked (status.txt says why) */
    struct ng_apply lod;      /* the apply block's last copy */
    uint32_t lod_now;
    /* the L3+R3 effect (core/fx.c): the core's record as last read, while the core runs */
    int fx_core;              /* 1 = the core runs (the ticks): its record may be read */
    int fx_read;              /* 1 = `fx` is the core's record of this run */
    struct ng_fx_report fx;
    unsigned fx_waits;        /* ticks a reset of NG's waited for the game's memory under the effect's image */
    unsigned fx_forced;       /* resets asked for after that wait ran out */
    char fx_left[160];        /* what became of it when NG left */
    struct fx_said {          /* the record's numbers in the black box's last line of it (fx_say) */
        uint32_t starts, repointed, mem_state, mem_why, mem_rc, swaps, backs, lost, kept;
    } fx_said, fx_seen;       /* fx_seen: the numbers fx_say last took, said or left out */
    unsigned fx_said_tick;    /* the tick of the last ordinary change taken, said or left out */
    unsigned fx_lines;        /* such lines in this run */
    unsigned fx_changes;      /* ordinary changes taken in this run (FX_SAY_LINES, FX_SAY_EVERY) */
    unsigned fx_left_out;     /* ordinary changes left out since the last line */
    unsigned fx_left_all;     /* and in this run */
    /* the start */
    char start_said[200];
} L;

static void note(const struct ng_live_io *io, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note(const struct ng_live_io *io, const char *fmt, ...)
{
    if (!io->note)
        return;
    char line[440]; /* the black box takes about 470 characters of text (loader/blackbox.c); fx_say's line needs 440 */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    io->note(line);
}

static int rd_at(const struct ng_live_io *io, uint64_t at, void *buf, size_t n)
{
    return io->rd(io->pid, at, buf, n);
}

static int wr_at(const struct ng_live_io *io, uint64_t at, const void *buf, size_t n)
{
    return io->wr(io->pid, at, buf, n);
}

static const char *mode_name(uint64_t m)
{
    const uint32_t r = (uint32_t)m, post = (uint32_t)(m >> 32);
    if (post)
        return r == NG_LIVE_THIRD ? "the display's size out, 1/3 in" : "the display's size out, 1/2 in";
    return r == NG_LIVE_HALF ? "1080p" : r == NG_LIVE_THIRD ? "720p" : "as the game started";
}

int ng_live_begin(const struct ng_game *g, const struct ng_live_io *io, int which, uint64_t block_at, uint64_t fx_at,
                  uint64_t stub_at, struct ng_apply *a)
{
    /* kept: the heat haze's last image (the same game may be probed again) and what the game's start did */
    const uint64_t keep_hz = L.hz_gen;
    char said[sizeof L.start_said];
    memcpy(said, L.start_said, sizeof said);
    memset(&L, 0, sizeof L);
    L.hz_gen = keep_hz;
    memcpy(L.start_said, said, sizeof said);
    const struct ng_live_places *v = &g->live;
    if (!v->size_slot) {
        snprintf(L.why, sizeof L.why, "not known for this game");
        return 0;
    }
    if (which != (int)v->upscaler) {
        snprintf(L.why, sizeof L.why, "the game's TAA upscaler is not the one in use (%s): a PS5 Pro on PSSR keeps its size",
                 which >= 0 ? g->upscaler[which].name : "not known");
        return 0;
    }
    for (unsigned i = 0; i < sizeof v->proof / sizeof v->proof[0] && v->proof[i].bytes; i++) {
        uint8_t now[8];
        if (rd_at(io, io->base + v->proof[i].at, now, v->proof[i].bytes) != 0 ||
            memcmp(now, v->proof[i].was, v->proof[i].bytes)) {
            snprintf(L.why, sizeof L.why, "the game's code at %#x is not as NG knows it: nothing of the live render is used",
                     v->proof[i].at);
            return 0;
        }
    }
    /* the texture LOD bias's places: proven above, whatever the size entry holds. The apply blob writes the mode into
     * the object it compares the field of view with (fov_object): only when that is this upscaler's */
    const struct ng_upscaler *u = &g->upscaler[v->upscaler];
    if (a->fov_object == io->base + u->object) {
        a->lod_mode = v->lod_mode, a->lod_sizes = v->sizes;
        L.lod_places = 1;
    } else {
        note(io, "live: the apply block's field of view object is not the TAA upscaler's: lod_bias is not used");
    }
    L.slot_at = io->base + u->table + 8ull * v->size_slot;
    L.original = io->base + v->size_fn;
    L.object = io->base + u->object;
    uint64_t now = 0;
    if (rd_at(io, L.slot_at, &now, 8) != 0 || now != L.original) {
        /* an earlier run's blob may still be in, with its block: neither is touched */
        snprintf(L.why, sizeof L.why, "the size entry holds %#llx, not the game's function %#llx: left as it is",
                 (unsigned long long)now, (unsigned long long)L.original);
        return 0;
    }
    struct ng_live b;
    memset(&b, 0, sizeof b);
    b.magic = NG_LIVE_MAGIC;
    b.fn_original = L.original;
    b.object = L.object;
    b.in_reset = io->base + v->in_reset;
    b.scales = v->scales;
    if (wr_at(io, block_at, &b, sizeof b) != 0) {
        snprintf(L.why, sizeof L.why, "its block could not be written");
        return 0;
    }
    L.block_at = block_at, L.stub_at = stub_at;
    /* the L3+R3 effect's places, for the core (core/fx.c): only for a profile that knows them; base 0 = none */
    struct ng_fx_block x;
    memset(&x, 0, sizeof x);
    if (v->fx.render[0]) {
        const struct ng_fx_places *p = &v->fx;
        x.base = io->base;
        for (unsigned k = 0; k < 2; k++)
            x.render[k] = p->render[k], x.output[k] = p->output[k], x.state_index[k] = p->state_index[k];
        x.vt_texture = p->vt_texture, x.vt_view = p->vt_view;
        x.reset_pending = v->reset_pending;
        x.state = p->state, x.state_step = p->state_step;
        x.view_texture = p->view_texture, x.tex_base = p->tex_base, x.tex_size = p->tex_size, x.tex_entry = p->tex_entry;
        x.mtype = p->mtype;
    }
    if (wr_at(io, fx_at, &x, sizeof x) == 0)
        L.fx_at = fx_at;
    else
        note(io, "live: the L3+R3 effect's block could not be written: its fix is not used");
    L.usable = 1;
    return 1;
}

/* the game's state as the reset request needs it */
struct game_now {
    uint8_t up, pending, in_reset;
    uint32_t kind;
    uint64_t active, slot;
};

static int game_now(const struct ng_game *g, const struct ng_live_io *io, struct game_now *n)
{
    const struct ng_live_places *v = &g->live;
    memset(n, 0, sizeof *n);
    return rd_at(io, io->base + v->renderer_up, &n->up, 1) == 0 && rd_at(io, io->base + v->reset_pending, &n->pending, 1) == 0 &&
                   rd_at(io, io->base + v->in_reset, &n->in_reset, 1) == 0 && rd_at(io, io->base + v->kind, &n->kind, 4) == 0 &&
                   rd_at(io, io->base + g->upscaler_active, &n->active, 8) == 0 && rd_at(io, L.slot_at, &n->slot, 8) == 0
               ? 0
               : -1;
}

/* the reset can be asked for now: ps5-mvfg's ul_request_reset */
static int reset_allowed(const struct ng_game *g, const struct game_now *n)
{
    return n->up == 1 && !n->pending && !n->in_reset && n->kind == g->live.kind_this && n->active == L.object;
}

/* the core's record of the L3+R3 effect (core/fx.c), read now: 0 = read */
static int fx_record(const struct ng_live_io *io, struct ng_fx_report *r)
{
    uint64_t at = 0;
    return L.fx_core && L.fx_at && rd_at(io, L.fx_at + offsetof(struct ng_fx_block, report), &at, 8) == 0 && at &&
                   rd_at(io, at, r, sizeof *r) == 0 && r->magic == NG_FX_MAGIC
               ? 0
               : -1;
}

/* NG's memory is under the effect's colour image now: a reset of NG's waits until the core has put the game's back */
static int fx_holds(const struct ng_live_io *io)
{
    struct ng_fx_report r;
    return fx_record(io, &r) == 0 && r.mem_state == NG_FX_MEM_HELD;
}

/* the colour image's own memory, and why the core left an image alone, in words (enum ng_fx_mem, enum ng_fx_why) */
static const char *const fx_state[] = { "none of NG's", "NG's memory taken, not in yet",
                                        "NG's memory under the effect's colour image",
                                        "NG's memory kept there after a reset NG did not see coming" };
static const char *const fx_why[] = { "-",
                                      "not a texture object NG knows",
                                      "not the layout NG knows",
                                      "not inside one mapping of the game's direct memory",
                                      "the game's memory there is of another type",
                                      "the game has too little direct memory free",
                                      "the system gave no memory",
                                      "NG's memory could not be mapped over it",
                                      "the switch fx_memory is 0" };

/* The core's record as this tick read it, for the black box: one line when its numbers are not those last taken.
 * NG's memory lost or kept after a reset (the evidence when a game ends by itself) is said at once: the core does each
 * a few times a game at most. Every other change (NG's memory put in or put back, an image left alone, starts of the
 * effect and re-pointed entries: the player's L3+R3 each time) is said at most every FX_SAY_TICKS, with what changed
 * since the line before, and of those only the first FX_SAY_LINES in a run, then every FX_SAY_EVERY-th: the next line
 * and status.txt say how many were left out. So a game played with the effect does not fill the file; status.txt has
 * the counts of the last tick. A record that says nothing yet (no live render below the start's size: all of it 0)
 * gives no line */
static void fx_say(const struct ng_live_io *io)
{
    const struct ng_fx_report *r = &L.fx;
    const struct fx_said now = { r->starts, r->repointed[0] + r->repointed[1], r->mem_state, r->mem_why, (uint32_t)r->mem_rc,
                                 r->swaps_frame + r->swaps_off, r->backs, r->lost, r->kept };
    const struct fx_said *was = &L.fx_said;
    if (!memcmp(&now, &L.fx_seen, sizeof now))
        return;
    const int evidence = now.lost != L.fx_seen.lost || now.kept != L.fx_seen.kept;
    if (!evidence && L.fx_lines && L.tick - L.fx_said_tick < FX_SAY_TICKS)
        return; /* taken at a later tick: the record keeps its numbers */
    L.fx_seen = now;
    char cap[64] = "";
    if (!evidence) {
        L.fx_said_tick = L.tick, L.fx_changes++;
        if (L.fx_changes > FX_SAY_LINES && L.fx_changes % FX_SAY_EVERY) {
            L.fx_left_out++, L.fx_left_all++;
            return;
        }
        if (L.fx_changes == FX_SAY_LINES)
            snprintf(cap, sizeof cap, "; from here on a line for every %uth change only", FX_SAY_EVERY);
    }
    char left[48] = "";
    if (L.fx_left_out)
        snprintf(left, sizeof left, "; %u changes left out before it", L.fx_left_out);
    note(io, "live: the L3+R3 effect: %u starts seen, %u entries re-pointed; its colour image: %s; NG's memory put in %u "
             "times, put back %u, lost %u, kept after a reset %u; last left alone: %s (rc %#x); since the line before: %u "
             "starts, %u put in, %u put back%s%s",
         now.starts, now.repointed, now.mem_state < sizeof fx_state / sizeof fx_state[0] ? fx_state[now.mem_state] : "?",
         now.swaps, now.backs, now.lost, now.kept, now.mem_why < sizeof fx_why / sizeof fx_why[0] ? fx_why[now.mem_why] : "?",
         (unsigned)now.mem_rc, now.starts - was->starts, now.swaps - was->swaps, now.backs - was->backs, left, cap);
    L.fx_said = now, L.fx_lines++, L.fx_left_out = 0;
}

/* the game's own reset asked for, as its setter does: with the game held, the conditions read again first */
static int ask_reset(const struct ng_game *g, const struct ng_live_io *io, const char *why)
{
    if (io->hold() != 0)
        return 0;
    struct game_now n;
    const int held = fx_holds(io), wait = held && L.fx_waits < FX_WAIT_TICKS;
    const int ok = !wait && game_now(g, io, &n) == 0 && reset_allowed(g, &n) &&
                   ng_reset_request(io->pid, io->base, &g->live, io->rd, io->wr) == 1;
    io->resume();
    if (wait) {
        if (!L.fx_waits++)
            note(io, "live: the game's reset waits for the game's memory to go back under the L3+R3 effect's image");
        return 0;
    }
    if (held && ok) {
        L.fx_forced++;
        note(io, "live: the game's reset asked for with NG's memory still under the L3+R3 effect's image (waited %u ticks)",
             L.fx_waits);
    }
    L.fx_waits = 0;
    if (!ok)
        return 0;
    L.req_open = 1;
    L.req_calls = L.seen.reset_calls;
    L.asked++;
    note(io, "live: the game's reset asked for (%s): wanted %s, images made with %s", why, mode_name(L.mode),
         mode_name(L.seen.applied));
    return 1;
}

/* the wanted mode into struct ng_live, with the game held: a thread inside a reset of the game's own never reads half
 * of it. And not while such a reset runs (the game's byte, read in the same hold): the blob takes `want` at each call
 * of the size function inside a reset (core/sizestub.c), so a mode written between two of them gave one reset two
 * sizes. 0 then, as for a write that failed: the callers try again at their next look */
static int put_mode(const struct ng_game *g, const struct ng_live_io *io, uint64_t m)
{
    if (io->hold() != 0)
        return 0;
    uint8_t in_reset = 1;
    const int ok = rd_at(io, io->base + g->live.in_reset, &in_reset, 1) == 0 && !in_reset &&
                   wr_at(io, L.block_at + offsetof(struct ng_live, want), &m, 8) == 0;
    io->resume();
    return ok;
}

/* the size entry from `from` to `to`, with the game held */
static int set_entry(const struct ng_live_io *io, uint64_t from, uint64_t to)
{
    if (io->hold() != 0)
        return 0;
    uint64_t now = 0;
    const int ok = rd_at(io, L.slot_at, &now, 8) == 0 && now == from && wr_at(io, L.slot_at, &to, 8) == 0;
    io->resume();
    return ok;
}

/* the game as it started: read once, with the entry still the game's (ps5-mvfg's ul_install) */
static void read_start(const struct ng_game *g, const struct ng_live_io *io, const struct game_now *n)
{
    if (!reset_allowed(g, n) || n->slot != L.original)
        return;
    const uint32_t s = L.scales[0], h = L.sizes[1];
    if (s < 0x3e000000u || s > NG_LIVE_ONE || h < 360u || h > 2160u) { /* 0.125 to 1.0, a height that makes sense */
        snprintf(L.ready_said, sizeof L.ready_said, "the game's render scale %#x and height %u look wrong: not used", s, h);
        return;
    }
    L.top = s, L.top_h = h, L.post0 = L.scales[1];
    L.out_ok = s == NG_LIVE_TWO_THIRDS && L.post0 == NG_LIVE_TWO_THIRDS;
    L.render_ok = h == 1440u || h == 1080u;
    if (wr_at(io, L.block_at + offsetof(struct ng_live, top), &L.top, 4) != 0)
        return;
    L.ready = 1;
    snprintf(L.ready_said, sizeof L.ready_said, "the game started at render %ux%u, output %ux%u (scales %#x / %#x)%s%s",
             L.sizes[0], L.sizes[1], L.sizes[2], L.sizes[3], s, L.post0,
             L.render_ok ? "" : "; live_render: not at this start (not started at 1440p or 1080p)",
             L.out_ok ? "" : "; live_output: not at this start (not started at the game's own 1440p)");
    note(io, "live: ready: %s", L.ready_said);
}

/* the mode the settings ask for: ps5-mvfg's ul_switch_mode */
static uint64_t mode_wanted(const struct ng_cfg *cfg)
{
    const int out4k = L.out_ok && NG_SW(cfg, live_output) == 1;
    int r = L.render_ok ? NG_SW(cfg, live_render) : 0;
    if (r == 1 && L.top_h == 1080u)
        r = 0; /* the size it started with */
    if (out4k && r == 0)
        r = 1; /* 4K: 1080p in at most, one mode for the same images */
    uint32_t bits = r == 1 ? NG_LIVE_HALF : r == 2 ? NG_LIVE_THIRD : 0;
    if (bits > L.top)
        bits = 0;
    return bits | (uint64_t)(out4k ? NG_LIVE_ONE : 0u) << 32;
}

/* the heat haze's input: ps5-mvfg's ul_haze_after_reset */
static uint32_t hz_bpp(uint32_t f)
{
    return f == 0u ? 0u : f <= 6u ? 1u : f <= 19u ? 2u : f <= 61u ? 4u : f <= 71u ? 8u : (f >= 75u && f <= 77u) ? 16u : 0u;
}

/* level 0 in whole swizzle blocks (256 B / 4 KiB / 64 KiB; a 2D block is 2^ceil(n/2) x 2^floor(n/2) texels,
 * n = log2(block bytes / texel bytes)); 0: linear or a mode not handled */
static uint64_t hz_size(uint32_t w, uint32_t h, uint32_t bpp, uint32_t sw)
{
    uint32_t lb = 0;
    if (sw >= 1u && sw <= 3u)
        lb = 8;
    else if ((sw >= 4u && sw <= 7u) || (sw >= 20u && sw <= 23u))
        lb = 12;
    else if ((sw >= 8u && sw <= 11u) || (sw >= 16u && sw <= 19u) || (sw >= 24u && sw <= 27u))
        lb = 16;
    const uint32_t eb = bpp == 1u ? 0u : bpp == 2u ? 1u : bpp == 4u ? 2u : bpp == 8u ? 3u : bpp == 16u ? 4u : 99u;
    if (!lb || eb > lb)
        return 0;
    const uint32_t n = lb - eb, bw = 1u << ((n + 1u) / 2u), bh = 1u << (n / 2u);
    return (uint64_t)((w + bw - 1u) / bw * bw) * (uint64_t)((h + bh - 1u) / bh * bh) * bpp;
}

/* an image object's 8 descriptor words, three pointers away (object +8, +0x28, +0x18), as the game reads them */
static int image_words(const struct ng_live_io *io, uint64_t obj, uint64_t *desc, uint32_t t[8])
{
    uint64_t p = obj;
    static const uint32_t step[3] = { 8, 0x28, 0x18 };
    for (int i = 0; i < 3; i++)
        if (!p || rd_at(io, p + step[i], &p, 8) != 0)
            return -1;
    *desc = p;
    return p && rd_at(io, p, t, 32) == 0 ? 0 : -1;
}

static const char *const hz_said[] = { "cleared", "not a single-level 2D image", "format or layout not handled",
                                       "compressed", "larger than 8 MiB", "a read of it failed",
                                       ("not written: the system's debugger call did not take it (the page-table way "
                                        "is not used for it)") };
enum { HZ_SAID = sizeof hz_said / sizeof hz_said[0] };

static void haze(const struct ng_game *g, const struct ng_live_io *io, const struct ng_cfg *cfg, const struct game_now *n)
{
    /* off, or no reset through NG's blob yet: nothing (an image that changed meanwhile is looked at once it is on) */
    if (NG_SW(cfg, haze_fix) != 1 || !L.seen.reset_calls || n->pending || n->in_reset)
        return;
    uint64_t obj = 0, desc = 0;
    uint32_t t[8];
    if (rd_at(io, io->base + g->live.haze, &obj, 8) != 0 || !obj || image_words(io, obj, &desc, t) != 0)
        return;
    const uint64_t gen = obj ^ (((uint64_t)t[1] << 32 | t[0]) << 3) ^ (L.seen.reset_calls << 47);
    if (gen == L.hz_gen)
        return;
    const uint64_t base = ((uint64_t)(t[1] & 0xffu) << 32 | t[0]) << 8;
    const uint64_t meta = ((uint64_t)t[7] << 8 | (t[6] >> 24)) << 8;
    const uint32_t w = ((t[1] >> 30) | ((t[2] & 0xfffu) << 2)) + 1u, h = ((t[2] >> 14) & 0x3fffu) + 1u;
    const uint32_t fmt = (t[1] >> 20) & 0x1ffu, sw = (t[3] >> 20) & 0x1fu;
    const uint64_t bytes = hz_size(w, h, hz_bpp(fmt), sw);
    uint32_t why = 0;
    uint64_t nonzero = 0;
    if ((t[3] >> 28) != 9u || ((t[3] >> 12) & 0xffu) != 0u || !base || w > 4096u || h > 4096u)
        why = 1; /* not 2D, or base / last level not 0 */
    else if (!bytes)
        why = 2;
    else if (meta || ((t[6] >> 21) & 1u))
        why = 3;
    else if (bytes > HAZE_MAX)
        why = 4;
    else {
        if (io->hold() != 0)
            return; /* asked again at the next tick */
        struct game_now again;
        uint64_t obj2 = 0, desc2 = 0, calls = 0;
        uint32_t t2[8];
        if (game_now(g, io, &again) != 0 || again.pending || again.in_reset ||
            rd_at(io, L.block_at + offsetof(struct ng_live, reset_calls), &calls, 8) != 0 || calls != L.seen.reset_calls ||
            rd_at(io, io->base + g->live.haze, &obj2, 8) != 0 || obj2 != obj || image_words(io, obj2, &desc2, t2) != 0 ||
            desc2 != desc || memcmp(t2, t, sizeof t)) {
            io->resume();
            return; /* a reset came in between: looked at again */
        }
        static uint64_t chunk[8192]; /* 64 KiB */
        static const uint64_t zero[8192];
        for (uint64_t o = 0; o < bytes && !why; o += sizeof chunk) {
            const size_t part = bytes - o < sizeof chunk ? (size_t)(bytes - o) : sizeof chunk;
            if (rd_at(io, base + o, chunk, part) != 0) {
                why = 5;
                break;
            }
            for (size_t i = 0; i < part / 8; i++)
                nonzero += chunk[i] != 0;
            if (io->wr_sys(io->pid, base + o, zero, part) != 0)
                why = 6; /* the pieces before it are cleared */
        }
        io->resume();
    }
    L.hz_gen = gen;
    L.hz_n++;
    L.hz_why = why, L.hz_w = w, L.hz_h = h, L.hz_fmt = fmt, L.hz_sw = sw, L.hz_bytes = bytes, L.hz_nonzero = nonzero;
    L.hz_base = base;
    note(io, "live: the heat haze's input %ux%u (format %u, layout %u, %llu bytes): %s; %llu of %llu words were not 0", w,
         h, fmt, sw, (unsigned long long)bytes, hz_said[why], (unsigned long long)nonzero, (unsigned long long)(bytes / 8));
}

/* the block, the object's sizes and scales */
static int read_block(const struct ng_game *g, const struct ng_live_io *io)
{
    return rd_at(io, L.block_at, &L.seen, sizeof L.seen) == 0 && L.seen.magic == NG_LIVE_MAGIC &&
                   rd_at(io, L.object + g->live.sizes, L.sizes, sizeof L.sizes) == 0 &&
                   rd_at(io, L.object + g->live.scales, L.scales, sizeof L.scales) == 0
               ? 0
               : -1;
}

static void lod_tick(const struct ng_game *g, const struct ng_live_io *io, const struct ng_cfg *cfg, uint64_t apply_at,
                     const struct ng_apply *a)
{
    if (!L.lod_places)
        return;
    if (a)
        L.lod = *a;
    const uint8_t want = (uint8_t)(NG_SW(cfg, live_taa) == 1 && NG_SW(cfg, lod_bias) == 1); /* its row under TAA Live Sizes */
    L.lod_gated = NG_SW(cfg, lod_bias) == 1 && !want;
    if (want != L.lod_sent && wr_at(io, apply_at + offsetof(struct ng_apply, lod_want), &want, 1) == 0) {
        L.lod_sent = want;
        note(io, "live: texture detail %s", want ? "AUTO (below the output)" : "the game's own");
    }
    rd_at(io, io->base + g->live.lod_now, &L.lod_now, 4);
}

void ng_live_tick(const struct ng_game *g, const struct ng_live_io *io, const struct ng_cfg *cfg, uint64_t apply_at,
                  const struct ng_apply *a)
{
    L.tick++;
    lod_tick(g, io, cfg, apply_at, a);
    if (!L.usable)
        return;
    struct game_now n;
    if (game_now(g, io, &n) != 0 || read_block(g, io) != 0)
        return;
    L.fx_core = 1;
    struct ng_fx_report fx;
    if (fx_record(io, &fx) == 0) {
        L.fx = fx, L.fx_read = 1;
        fx_say(io);
    }
    haze(g, io, cfg, &n);
    if (!L.ready)
        read_start(g, io, &n);
    if (!L.ready)
        return;
    L.hooked = n.slot == L.stub_at;
    /* the Upscaler setting */
    const int taa = NG_SW(cfg, live_taa) == 1;
    if (taa && !L.hooked) {
        if (n.slot == L.original && set_entry(io, L.original, L.stub_at)) {
            L.hooked = 1;
            L.tries = 0;
            note(io, "live: the game's TAA (live_taa=1): the size entry points at NG's blob");
        }
    } else if (taa && (L.removing || L.stuck)) {
        L.removing = L.stuck = 0;
        L.tries = 0;
        note(io, "live: live_taa=1 again: NG's blob stays in");
    } else if (!taa && L.hooked && !L.removing && !L.stuck) {
        L.removing = 1;
        L.tries = 0;
        note(io, "live: live_taa=0: %s", L.seen.applied ? "back to the size the game started with first, then the entry"
                                                         : "the game's entry back");
    }
    if (!L.hooked)
        return;
    const uint64_t m = L.removing || L.stuck ? 0 : mode_wanted(cfg);
    if (m != L.mode && put_mode(g, io, m)) {
        note(io, "live: %s -> %s (images made with %s)", mode_name(L.mode), mode_name(m), mode_name(L.seen.applied));
        L.mode = m;
        L.tries = 0;
    }
    /* the reset ran: the game put both bytes back to 0 */
    if (L.req_open && !n.pending && !n.in_reset) {
        L.req_open = 0;
        L.ran++;
        const int taken = L.seen.reset_calls != L.req_calls;
        L.untaken += !taken;
        note(io, "live: the game's reset ran: images made with %s, calls of the entry inside resets %llu%s",
             mode_name(L.seen.applied), (unsigned long long)L.seen.reset_calls,
             taken ? "" : " - none inside this one: the mode was not taken");
    }
    /* the wanted mode is not the one the images were made with: the game's reset */
    if (!L.req_open && L.mode != L.seen.applied) {
        if (L.tries < TRIES_FAST || (L.tries < TRIES_FAST + TRIES_SLOW && L.tick >= L.next_try)) {
            if (ask_reset(g, io, L.tries ? "the last reset did not take the mode" : "the mode changed")) {
                L.tries++;
                L.next_try = L.tick + SLOW_TICKS;
            }
        } else if (L.tries == TRIES_FAST + TRIES_SLOW) {
            L.tries++;
            note(io, "live: %d resets did not take %s: no more asked until it is changed again (a reset of the game's "
                     "own still takes it)", TRIES_FAST + TRIES_SLOW, mode_name(L.mode));
            if (L.removing) {
                L.removing = 0;
                L.stuck = 1;
                note(io, "live: live_taa=0: the size the game started with did not come back; NG's blob stays in, "
                         "passing %s, until a reset of the game's own takes it", mode_name(L.seen.applied));
            }
        }
    } else if (L.mode == L.seen.applied) {
        L.fx_waits = 0; /* no reset of NG's wanted any more: a later one waits for the effect's memory anew */
    }
    /* stuck, and a reset of the game's own took the size it started with after all */
    if (L.stuck && !taa && !L.seen.applied) {
        L.stuck = 0;
        L.removing = 1;
    }
    /* live_taa 0, the images at the size the game started with, no reset asked for or running: the game's entry back */
    if (L.removing && !L.req_open && !L.mode && !L.seen.applied && !n.pending && !n.in_reset &&
        set_entry(io, L.stub_at, L.original)) {
        L.hooked = L.removing = 0;
        note(io, "live: the game's size entry is back (%llu calls through NG's blob, %llu inside resets)",
             (unsigned long long)L.seen.calls, (unsigned long long)L.seen.reset_calls);
    }
}

void ng_live_leave(const struct ng_live_io *io)
{
    /* NG's memory for the effect's colour image, under it (HELD) or taken and not in yet (READY): the core gives it
     * back before it goes, else it stays taken from the game's direct memory for the game's life */
    struct ng_fx_report r;
    const int was = L.usable && fx_record(io, &r) == 0 ? (int)r.mem_state : NG_FX_MEM_NONE;
    if (was == NG_FX_MEM_HELD || was == NG_FX_MEM_READY) {
        const uint8_t one = 1;
        unsigned t = 0;
        int done = 0;
        if (wr_at(io, L.fx_at + offsetof(struct ng_fx_block, leave), &one, 1) == 0)
            for (; t < FX_LEAVE_MS && !done; t += 100) {
                io->wait_ms(100);
                done = fx_record(io, &r) == 0 && r.mem_state != NG_FX_MEM_HELD && r.mem_state != NG_FX_MEM_READY;
            }
        if (fx_record(io, &r) == 0)
            L.fx = r;
        snprintf(L.fx_left, sizeof L.fx_left, "%s",
                 !done && was == NG_FX_MEM_HELD
                     ? "NG's memory stays under the effect's colour image for the game's life (not put back in time)"
                 : !done ? "NG's memory taken for the effect's colour image stays taken for the game's life (not given "
                           "back in time)"
                 : r.mem_state == NG_FX_MEM_KEPT ? "NG's memory stays under the effect's colour image for the game's life "
                                                   "(a reset ran while it was in)"
                 : was == NG_FX_MEM_HELD ? "the game's memory is back under the effect's colour image"
                                         : "NG's memory taken for the effect's colour image is given back (it was not in yet)");
        note(io, "live: NG leaves: %s (%u ms)", L.fx_left, t);
    }
    L.fx_core = 0; /* the core goes: its record is not read again */
}

int ng_live_end(const struct ng_game *g, const struct ng_live_io *io, uint64_t apply_at)
{
    L.fx_core = 0;
    const uint8_t off = 0;
    if (L.lod_places && L.lod_sent && wr_at(io, apply_at + offsetof(struct ng_apply, lod_want), &off, 1) == 0)
        L.lod_sent = 0; /* the next call of the game's apply puts its own mode back; the stop does it if none comes */
    if (!L.usable || !L.ready)
        return 1;
    struct game_now n;
    if (game_now(g, io, &n) != 0 || n.slot != L.stub_at)
        return 1;
    int asked = 0;
    for (unsigned t = 0; t < END_WAIT_MS; t += 100) {
        /* the start's size wanted: again at each look until it went in (not written while a reset of the game's runs) */
        if (L.mode && put_mode(g, io, 0))
            L.mode = 0;
        if (game_now(g, io, &n) != 0 || read_block(g, io) != 0)
            break;
        if (L.req_open && !n.pending && !n.in_reset)
            L.req_open = 0;
        if (!L.seen.applied && !L.mode)
            break;
        if (!L.mode && !L.req_open && asked < TRIES_FAST && ask_reset(g, io, "NG leaves"))
            asked++;
        io->wait_ms(100);
    }
    note(io, "live: NG leaves: images made with %s", mode_name(L.seen.applied));
    return !L.seen.applied && !L.mode;
}

int ng_live_unhook(const struct ng_game *g, const struct ng_live_io *io, uint64_t apply_at)
{
    /* the game's own LOD bias mode back, when the blob's is in (the game's apply was not called since lod_want 0) */
    struct ng_apply a;
    if (rd_at(io, apply_at, &a, sizeof a) == 0 && a.magic == NG_APPLY_MAGIC && a.lod_active && a.fov_object && a.lod_mode) {
        uint32_t mode = 0;
        if (rd_at(io, a.fov_object + a.lod_mode, &mode, 4) == 0 && mode == 1u &&
            wr_at(io, a.fov_object + a.lod_mode, (const void *)&a.lod_saved, 4) == 0) {
            const uint8_t zero = 0;
            wr_at(io, apply_at + offsetof(struct ng_apply, lod_active), &zero, 1);
        }
    }
    /* what the game's size entry holds now decides, not what this run knows: an earlier run's blob may be in it */
    const struct ng_live_places *v = &g->live;
    if (!v->size_slot)
        return NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK;
    const uint64_t slot_at = io->base + g->upscaler[v->upscaler].table + 8ull * v->size_slot, original = io->base + v->size_fn;
    uint64_t now = 0;
    if (rd_at(io, slot_at, &now, 8) != 0)
        return 0; /* not known: everything stays */
    if (now == original)
        return NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK;
    if (!L.usable || now != L.stub_at)
        return NG_LIVE_FREE_PIECE; /* another blob than this run's: it reads struct ng_live, which stays */
    struct ng_live b;
    if (rd_at(io, L.block_at, &b, sizeof b) != 0 || b.applied != 0 || b.want != 0)
        return 0;
    uint8_t pending = 1, in_reset = 1;
    if (rd_at(io, io->base + v->reset_pending, &pending, 1) != 0 || rd_at(io, io->base + v->in_reset, &in_reset, 1) != 0 ||
        pending || in_reset || wr_at(io, slot_at, &original, 8) != 0)
        return 0;
    L.hooked = 0;
    return NG_LIVE_FREE_PIECE | NG_LIVE_FREE_BLOCK;
}

void ng_live_reset(void)
{
    memset(&L, 0, sizeof L);
}

int ng_live_start(const struct ng_cfg *cfg, const char *settings_path)
{
    memset(&L, 0, sizeof L); /* a new game: nothing of the last one's is said */
    int lines = 0, failed = 0;
    const int keep = NG_SW(cfg, live_keep) == 1;
    if (!keep) {
        static const char *const names[] = { "live_taa", "live_render", "live_output" };
        const int32_t now[] = { NG_SW(cfg, live_taa), NG_SW(cfg, live_render), NG_SW(cfg, live_output) };
        for (int i = 0; i < 3; i++)
            if (now[i]) {
                if (ng_settings_set(settings_path, names[i], 0) == 0)
                    lines++;
                else
                    failed = 1;
            }
    }
    snprintf(L.start_said, sizeof L.start_said, "%s%s",
             keep ? "live_keep=1: live_taa, live_render and live_output as they were"
                  : "each start begins at the game's own size (live_keep=0)",
             failed ? "; settings.txt could NOT be changed" : "");
    return failed ? -1 : lines;
}

static int add(int n, int part, size_t cap)
{
    return part <= 0 ? n : (size_t)n + (size_t)part < cap ? n + part : (int)cap - 1;
}

/* the L3+R3 effect's lines (core/fx.c) */
static int fx_status(char *out, size_t cap)
{
    static const char *const gate[] = { "on (a live render below the start's size)",
                                        "off: no places for it (not this game, or the live render not usable)",
                                        "off: the system's sceKernelVirtualQuery was not found",
                                        "waiting: the game's images are at the size it started with",
                                        "waiting: the game's device reset is asked for or runs" };
    const struct ng_fx_report *r = &L.fx;
    int n = 0;
    n = add(n, snprintf(out, cap, "fx_fix=%s; the effect %s (%u starts seen); ",
                        r->gate < sizeof gate / sizeof gate[0] ? gate[r->gate] : "?",
                        r->gate != NG_FX_ACTING ? "not read" : r->effect ? "on" : "off", r->starts), cap);
    for (unsigned k = 0; k < 2; k++)
        n = add(n, snprintf(out + n, cap - (size_t)n,
                            "%s: found %u, %u entries re-pointed (last %u), render %ux%u, output %ux%u, %u copies left, "
                            "%u checks without a copy; ",
                            k ? "mask" : "colour", r->found[k], r->repointed[k], r->last_n[k], r->size_render[k] & 0xffffu,
                            r->size_render[k] >> 16, r->size_output[k] & 0xffffu, r->size_output[k] >> 16, r->orphans[k],
                            r->no_copy[k]), cap);
    n = add(n, snprintf(out + n, cap - (size_t)n,
                        "%u of the checks that re-pointed ran on the frames after a reset or a start of the effect; %u checks, "
                        "the longest %u us\n",
                        r->on_frame, r->checks, r->check_us_max), cap);
    n = add(n, snprintf(out + n, cap - (size_t)n,
                        "fx_memory=%s; image at %#llx (format %u), %#llx bytes, the game's direct memory %#llx; NG's "
                        "direct %#llx; put in %u times at a finished frame, %u with the effect off "
                        "(%llu bytes remapped); put back %u (%u without a finished frame), lost %u, kept after a reset %u; "
                        "GPU waits %u (%u saw no end, the longest %u us); a flip held at most %u us by it, the waits "
                        "apart; last left alone: %s (rc %#x); resets asked with it in %u; black box "
                        "lines %u, changes left out of them %u%s%s\n",
                        r->mem_state < sizeof fx_state / sizeof fx_state[0] ? fx_state[r->mem_state] : "?",
                        (unsigned long long)r->mem_base,
                        r->mem_format, (unsigned long long)r->mem_bytes, (unsigned long long)r->mem_orig,
                        (unsigned long long)r->mem_phys, r->swaps_frame, r->swaps_off, (unsigned long long)r->bytes_mapped,
                        r->backs, r->backs_now, r->lost, r->kept, r->waits, r->waits_out, r->wait_us_max, r->mem_us_max,
                        r->mem_why < sizeof fx_why / sizeof fx_why[0] ? fx_why[r->mem_why] : "?", (unsigned)r->mem_rc, L.fx_forced,
                        L.fx_lines, L.fx_left_all, L.fx_left[0] ? "; NG left: " : "", L.fx_left), cap);
    return n;
}

int ng_live_status(char *out, size_t cap)
{
    int n = 0;
    if (!cap)
        return 0;
    out[0] = 0;
    if (L.start_said[0])
        n = add(n, snprintf(out + n, cap - (size_t)n, "live_start=%s\n", L.start_said), cap);
    if (!L.usable && !L.lod_places) {
        if (L.why[0])
            n = add(n, snprintf(out + n, cap - (size_t)n, "live=off: %s\n", L.why), cap);
        return n;
    }
    if (!L.usable)
        n = add(n, snprintf(out + n, cap - (size_t)n, "live=off: %s\n", L.why), cap);
    else if (!L.ready)
        n = add(n, snprintf(out + n, cap - (size_t)n, "live=waiting for the game to draw with its TAA upscaler%s%s\n",
                            L.ready_said[0] ? "; " : "", L.ready_said), cap);
    else
        n = add(n, snprintf(out + n, cap - (size_t)n,
                            "live=%s: images made with %s, wanted %s; render %ux%u, output %ux%u; resets asked %u, ran %u, "
                            "%u of them did not take the mode%s; %s\n",
                            L.stuck ? "stuck (live_taa=0, NG's blob stays in until a reset of the game's own)"
                            : L.hooked ? (L.removing ? "on, going back to the size the game started with" : "on")
                                       : "ready, off (the game's own size entry)",
                            mode_name(L.seen.applied), mode_name(L.mode), L.sizes[0], L.sizes[1], L.sizes[2], L.sizes[3],
                            L.asked, L.ran, L.untaken,
                            L.tries > TRIES_FAST + TRIES_SLOW ? "; given up for this mode" : "", L.ready_said), cap);
    if (L.lod_places) {
        float bias;
        memcpy(&bias, &L.lod_now, 4);
        if (L.lod.lod_refused)
            n = add(n, snprintf(out + n, cap - (size_t)n, "lod_bias=refused: the game's mode was %u, not 0 to 2: nothing written\n",
                                L.lod.lod_refused - 1u), cap);
        else
            n = add(n, snprintf(out + n, cap - (size_t)n, "lod_bias=%s; the samplers made with %.3f; mode writes %u\n",
                                L.lod_sent           ? (L.lod.lod_active ? "AUTO, in (the render is below the output)"
                                                                         : "AUTO, not needed (the render is the output's size)")
                                : L.lod_gated        ? "the game's own: TAA Live Sizes (live_taa) is Off"
                                                     : "the game's own",
                                (double)bias, (unsigned)L.lod.lod_writes), cap);
    }
    if (L.fx_read)
        n = add(n, fx_status(out + n, cap - (size_t)n), cap);
    if (L.hz_n) {
        n = add(n, snprintf(out + n, cap - (size_t)n, "heat_haze=%s: %ux%u, %llu bytes, %llu of %llu words were not 0 (%u times)\n",
                            hz_said[L.hz_why < HZ_SAID ? L.hz_why : 0], L.hz_w, L.hz_h, (unsigned long long)L.hz_bytes,
                            (unsigned long long)L.hz_nonzero, (unsigned long long)(L.hz_bytes / 8), L.hz_n), cap);
    }
    return n;
}
