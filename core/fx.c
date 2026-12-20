/* fx.c - the L3+R3 effect after a live render-size change; see fx.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fx.h"

static inline uint64_t q64(uint64_t p)
{
    return *(const volatile uint64_t *)(uintptr_t)p;
}

static inline uint32_t q32(uint64_t p)
{
    return *(const volatile uint32_t *)(uintptr_t)p;
}

static inline uint8_t q8(uint64_t p)
{
    return *(const volatile uint8_t *)(uintptr_t)p;
}

static int same(const uint32_t *a, const uint32_t *b, uint32_t words)
{
    for (uint32_t i = 0; i < words; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* words of the game's memory at p */
static void take(uint32_t *out, uint64_t p, uint32_t words)
{
    for (uint32_t i = 0; i < words; i++)
        out[i] = q32(p + 4ull * i);
}

/* ticks of the clock in microseconds, at most what 32 bits hold */
static uint64_t micros(const struct ng_fx_env *env, uint64_t ticks)
{
    if (!env->hz)
        return 0;
    /* whole seconds apart: ticks * 1000000 leaves 64 bits after about an hour and a half of a 3 GHz clock */
    const uint64_t us = ticks / env->hz * 1000000ull + ticks % env->hz * 1000000ull / env->hz;
    return us < 0xffffffffull ? us : 0xffffffffull;
}

/* [p, p + n) inside one mapping with at least `need` (1 read, 3 read and write): the gate before every read of the
 * game's memory here, as his ul_mem_ok */
static int mem_ok(const struct ng_fx_env *env, uint64_t p, uint64_t n, int32_t need)
{
    struct ng_fx_vq q;
    if (p < 0x10000ull || p >= 0x0000800000000000ull || !n || env->query(env->ctx, p, &q) != 0)
        return 0;
    return (q.prot & need) == need && q.start <= p && p + n <= q.end;
}

/* the direct memory under p, or -1 */
static int64_t off_at(const struct ng_fx_env *env, uint64_t p)
{
    struct ng_fx_vq q;
    if (env->query(env->ctx, p, &q) != 0 || !(q.bits & NG_FX_DIRECT) || p < q.start || p >= q.end)
        return -1;
    return (int64_t)(q.offset + (p - q.start));
}

uint32_t ng_fx_format_bytes(uint32_t f)
{
    return f == 0u ? 0u : f <= 6u ? 1u : f <= 19u ? 2u : f <= 61u ? 4u : f <= 71u ? 8u : (f >= 75u && f <= 77u) ? 16u : 0u;
}

uint64_t ng_fx_image_bytes(uint64_t base, uint32_t w, uint32_t h, uint32_t bpp, uint64_t meta)
{
    if (bpp != 4u || !w || !h || !base || (base & (NG_FX_PAGE - 1)) || !meta || meta < base + (uint64_t)w * h * bpp ||
        meta - base > NG_FX_META_MAX)
        return 0;
    /* the compression keys: 8 KiB for each 1024 x 512 texels or part of it (his measure) */
    const uint64_t keys = (uint64_t)((w + 1023u) / 1024u) * ((h + 511u) / 512u) * 0x2000ull;
    return ((meta + keys + NG_FX_PAGE - 1) & ~(NG_FX_PAGE - 1)) - base;
}

/* a texture object's heap entry, checked: the object's table is the texture's, and the entry's word 0 is the object's
 * base >> 8 (or alt's: an entry re-pointed here before). 0 when anything is off */
static uint64_t tex_entry(const struct ng_fx_env *env, const struct ng_fx_block *f, uint64_t t, uint64_t alt)
{
    uint32_t span = f->tex_base > f->tex_size ? f->tex_base : f->tex_size;
    span = (f->tex_entry > span ? f->tex_entry : span) + 8u;
    if (!t || (t & 7) || !mem_ok(env, t, span, 1) || q64(t) != f->base + f->vt_texture)
        return 0;
    const uint64_t e = q64(t + f->tex_entry), base = q64(t + f->tex_base);
    if (!e || (e & 0x1f) || !base || (base & 0xff) || !mem_ok(env, e, 32, 3))
        return 0;
    const uint32_t w0 = q32(e);
    return w0 == (uint32_t)(base >> 8) || (alt && w0 == (uint32_t)(alt >> 8)) ? e : 0;
}

/* the texture object of the view the game's global at `global` names, or 0: the global readable, the view's table
 * the view's. The texture object itself is checked by tex_entry */
static uint64_t image(const struct ng_fx_env *env, const struct ng_fx_block *f, uint32_t global)
{
    const uint64_t at = f->base + global;
    if (!mem_ok(env, at, 8, 1))
        return 0;
    const uint64_t v = q64(at);
    if (!v || (v & 7) || !mem_ok(env, v, (uint64_t)f->view_texture + 8u, 1) || q64(v) != f->base + f->vt_view)
        return 0;
    return q64(v + f->view_texture);
}

/* the effect's state, as the game's frame reads it before it passes the render-size images on: the byte of the entry
 * of the game's table that an index picks (the game's threads read one of the two indices; both were seen equal). On
 * when either says so. An index other than 0 or 1 is not a table NG knows: taken as on, so both fixes do what they do
 * while the effect shows (the checks twice a second, and the colour image's own memory may go in, as ps5-mvfg's also
 * did with the effect off). The places are in the game's data, proved with its code by the loader */
static int effect_on(const struct ng_fx_block *f)
{
    for (uint32_t k = 0; k < 2; k++) {
        const int32_t i = (int32_t)q32(f->base + f->state_index[k]);
        if (i < 0 || i > 1 || q8(f->base + f->state + (uint64_t)f->state_step * (uint32_t)i))
            return 1;
    }
    return 0;
}

/* --- 1. the descriptors (his ul_fx_check). Returns how many of the two images are settled: re-pointed, nothing to
 * do, or no copy found --- */
static int check(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_block *f, struct ng_fx_report *rep,
                 int frame)
{
    const uint64_t t0 = env->now(env->ctx);
    int settled = 0;
    rep->checks++;
    for (uint32_t k = 0; k < 2; k++) {
        const uint64_t rt = image(env, f, f->render[k]), ot = image(env, f, f->output[k]);
        const uint64_t er = tex_entry(env, f, rt, 0);
        const uint64_t eo = er ? tex_entry(env, f, ot, q64(rt + f->tex_base)) : 0;
        if (!er || !eo)
            continue;
        const uint64_t ir = q64(rt + f->tex_size), io = q64(ot + f->tex_size);
        settled++; /* from here this image's answer is final (a failed look at the heap below takes it back) */
        rep->size_render[k] = (uint32_t)ir, rep->size_output[k] = (uint32_t)io;
        if (rt == ot || (uint32_t)ir == (uint32_t)io || (ir >> 32) != (io >> 32))
            continue; /* one image for both, or both of one size (the start's), or not the pair this is about */
        uint32_t R[8], O[8];
        take(R, er, 8);
        take(O, eo, 8);
        if (same(R, O, 4))
            continue; /* re-pointed already: the output-size image's own entry is one of the copies */
        const uint64_t key = eo ^ ((uint64_t)O[0] << 32) ^ R[0];
        if (st->failed[k] == key)
            continue; /* no copy was found for this pair before: counted once */
        rep->found[k]++;
        struct ng_fx_vq q;
        if (env->query(env->ctx, eo, &q) != 0 || (q.prot & 3) != 3 || eo < q.start || eo + 32 > q.end) {
            settled--;
            continue;
        }
        const uint64_t lo = eo - (eo - q.start < NG_FX_SCAN ? (eo - q.start) & ~31ull : NG_FX_SCAN);
        const uint64_t hi = q.end - eo < NG_FX_SCAN ? q.end : eo + NG_FX_SCAN;
        uint32_t n = 0, orphans = 0;
        for (uint64_t a = lo; a + 32 <= hi; a += 32) {
            if (q32(a) != O[0])
                continue;
            uint32_t e[8];
            take(e, a, 8);
            if (!same(e, O, 8))
                continue;
            uint64_t y = 0; /* this set's render-size entry: the nearest one, either side */
            for (uint64_t d = 32; d <= NG_FX_NEAR && !y; d += 32) {
                uint32_t c[4];
                if (a + d + 32 <= hi) {
                    take(c, a + d, 4);
                    if (same(c, R, 4))
                        y = a + d;
                }
                if (!y && a >= lo + d) {
                    take(c, a - d, 4);
                    if (same(c, R, 4))
                        y = a - d;
                }
            }
            if (!y) {
                orphans++;
                continue;
            }
            volatile uint64_t *dst = (volatile uint64_t *)(uintptr_t)a;
            for (int i = 3; i >= 0; i--) /* word 0 (the base) last */
                dst[i] = q64(y + 8ull * (uint64_t)i);
            env->flush(env->ctx, a, 32);
            n++;
        }
        rep->repointed[k] += n;
        rep->orphans[k] += orphans;
        if (n) {
            rep->last_n[k] = n;
            rep->on_frame += (uint32_t)frame;
        } else {
            rep->no_copy[k]++;
        }
        st->failed[k] = n ? 0 : key;
    }
    const uint64_t us = micros(env, env->now(env->ctx) - t0);
    if (us > rep->check_us_max)
        rep->check_us_max = (uint32_t)us;
    return settled;
}

/* at every flip with the live render below the start's size. A reset went through NG's blob (the game's images are
 * new: every pair is searched again), or the effect started: checked on the next NG_FX_TRIES flips until both are
 * settled (his ul_fx_frame), whether the effect is on or not after a reset; else twice a second while the effect is on
 * (his poll). With the effect off and nothing new, nothing of the game's is read */
static void descriptors(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep,
                        int on, uint64_t now)
{
    if (in->reset_calls != st->epoch) {
        st->epoch = in->reset_calls;
        st->tries = NG_FX_TRIES;
        st->failed[0] = st->failed[1] = 0;
    } else if (on && !st->was_on) {
        st->tries = NG_FX_TRIES;
    }
    if (on && !st->was_on)
        rep->starts++;
    st->was_on = (uint32_t)on;
    if (st->tries) {
        st->tries--;
        st->next_check = now + env->hz / 2;
        if (check(st, env, in->places, rep, 1) == 2)
            st->tries = 0;
    } else if (on && now >= st->next_check) {
        st->next_check = now + env->hz / 2;
        check(st, env, in->places, rep, 0);
    }
}

/* --- 2. the colour image's own memory (his ul_fxo_*) --- */

/* NG's memory back to the system: only where it is mapped nowhere (READY, or HELD with the addresses no longer NG's,
 * or after the game's memory went back) */
static void mem_free(struct ng_fx *st, const struct ng_fx_env *env)
{
    if (st->state != NG_FX_MEM_NONE)
        env->release(env->ctx, st->phys, st->phys_bytes);
    st->state = NG_FX_MEM_NONE;
    st->phys = 0;
    st->phys_bytes = 0;
}

/* HELD: the game's memory mapped back over the image. 0 done, 1 the addresses are not NG's any more, 2 a reset ran
 * since NG's went in (NG's stays), 3 the map failed */
static int map_back(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep)
{
    if (off_at(env, st->base) != st->phys)
        return 1;
    if (in->reset_calls != st->held_epoch)
        return 2;
    uint64_t at = st->base;
    const int32_t rc = env->map(env->ctx, &at, st->len, st->prot, 1, (int64_t)st->orig);
    if (off_at(env, st->base) != (int64_t)st->orig) {
        rep->mem_rc = rc;
        return 3;
    }
    return 0;
}

static void after_back(struct ng_fx *st, const struct ng_fx_env *env, struct ng_fx_report *rep, int r, int at_once)
{
    if (r == 0) {
        rep->backs++;
        rep->backs_now += (uint32_t)at_once;
        mem_free(st, env);
    } else if (r == 1) {
        rep->lost++;
        mem_free(st, env);
    } else if (r == 2 && !st->stale) {
        st->stale = 1;
        rep->kept++;
    }
    if (st->state != NG_FX_MEM_HELD)
        st->stale = 0;
}

/* everything of NG's under the image undone now */
static void restore_now(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep)
{
    if (st->state == NG_FX_MEM_HELD)
        after_back(st, env, rep, map_back(st, env, in, rep), 1);
    else
        mem_free(st, env);
    st->prepared = 0;
    st->back_since = 0;
    st->off_since = 0;
}

/* a flip that may wait for the GPU: at most every quarter of a second. 1 = the GPU was seen done, 0 = it was not,
 * -1 = no wait now (too soon, or nothing to tell by) */
static int gpu_done(struct ng_fx *st, const struct ng_fx_env *env, struct ng_fx_report *rep, uint64_t now)
{
    if (now < st->next_wait)
        return -1;
    const uint64_t t0 = env->now(env->ctx);
    const int r = env->caught_up(env->ctx);
    const uint64_t ticks = env->now(env->ctx) - t0;
    st->waited += ticks;
    if (r < 0)
        return -1;
    const uint64_t us = micros(env, ticks);
    if (us > rep->wait_us_max)
        rep->wait_us_max = (uint32_t)us;
    st->next_wait = now + env->hz / 4;
    rep->waits++;
    rep->waits_out += (uint32_t)(r == 0);
    return r == 1;
}

/* the game's memory back before something that needs it: at once while the effect is off (nothing uses the
 * addresses), else at a flip that sees the GPU done, or after a second without one */
static void restore_safe(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in,
                         struct ng_fx_report *rep, int effect_on, uint64_t now)
{
    if (st->state == NG_FX_MEM_HELD && effect_on && !st->stale) {
        if (!st->back_since)
            st->back_since = now | 1;
        const int done = gpu_done(st, env, rep, now) == 1;
        /* now | 1 as the start was stored: with an even `now` the start is one tick after it, and now - start wrapped
         * to 2^64 - 1 at the very flip the wait began, so the second was over before it started */
        if (!done && (now | 1) - st->back_since < env->hz)
            return;
        after_back(st, env, rep, map_back(st, env, in, rep), !done);
        if (st->state != NG_FX_MEM_HELD) {
            st->prepared = 0;
            st->back_since = 0;
        }
        return;
    }
    restore_now(st, env, in, rep);
}

/* the effect's colour object rt: its addresses and the game's memory under them. 0 = prepared, else enum ng_fx_why.
 * Who else maps that memory is not looked for (fx.h, 2.): the answer was "others" in every game seen, and getting it
 * took a walk of all the game's mappings on this flip, 18 to 24 s. The image's one mapping is all that is asked */
static uint32_t prepare(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep,
                        uint64_t rt)
{
    const struct ng_fx_block *f = in->places;
    const uint64_t er = tex_entry(env, f, rt, 0);
    if (!er)
        return NG_FX_WHY_OBJECT;
    const uint64_t base = q64(rt + f->tex_base);
    const uint32_t wh = (uint32_t)q64(rt + f->tex_size);
    const uint32_t d1 = q32(er + 4), d6 = q32(er + 24), d7 = q32(er + 28);
    const uint64_t meta = ((uint64_t)d7 << 8 | d6 >> 24) << 8;
    const uint64_t len = ng_fx_image_bytes(base, wh & 0xffffu, wh >> 16, ng_fx_format_bytes((d1 >> 20) & 0x1ffu), meta);
    rep->mem_base = base;
    rep->mem_bytes = len;
    rep->mem_format = (d1 >> 20) & 0x1ffu;
    if (!len)
        return NG_FX_WHY_LAYOUT;
    struct ng_fx_vq q;
    if (env->query(env->ctx, base, &q) != 0 || !(q.bits & NG_FX_DIRECT) || base < q.start || base + len > q.end)
        return NG_FX_WHY_MAPPING;
    if (q.mtype != (int32_t)f->mtype)
        return NG_FX_WHY_TYPE;
    const uint64_t orig = q.offset + (base - q.start);
    rep->mem_orig = orig;
    st->obj = rt, st->base = base, st->len = len, st->orig = orig, st->prot = q.prot;
    st->prep_epoch = in->reset_calls;
    st->prepared = 1;
    st->wait_tries = 0;
    return NG_FX_WHY_NONE;
}

/* new direct memory of the prepared size, zeroed through a mapping of its own (then unmapped) */
static uint32_t make_ready(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep)
{
    int64_t phys = 0;
    int32_t rc = env->alloc(env->ctx, st->len, (int32_t)in->places->mtype, &phys);
    if (rc != 0) {
        rep->mem_rc = rc;
        return rc == NG_FX_NO_ROOM ? NG_FX_WHY_ROOM : NG_FX_WHY_ALLOC;
    }
    uint64_t tmp = 0;
    rc = env->map(env->ctx, &tmp, st->len, 0x33, 0, phys);
    if (rc != 0 || !tmp) {
        env->release(env->ctx, phys, st->len);
        rep->mem_rc = rc ? rc : -1;
        return NG_FX_WHY_ALLOC;
    }
    env->zero(env->ctx, tmp, st->len);
    env->unmap(env->ctx, tmp, st->len);
    st->state = NG_FX_MEM_READY;
    st->phys = phys;
    st->phys_bytes = st->len;
    return NG_FX_WHY_NONE;
}

/* READY: NG's memory over the prepared image (how: 1 at a flip that saw the GPU done, 0 with the effect off) */
static void swap(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep, int how)
{
    uint64_t at = st->base;
    const int32_t rc = env->map(env->ctx, &at, st->len, st->prot, 1, st->phys);
    st->prepared = 0;
    if (off_at(env, st->base) == st->phys) {
        st->state = NG_FX_MEM_HELD;
        st->held_epoch = in->reset_calls;
        st->stale = 0;
        st->back_since = 0;
        rep->mem_phys = (uint64_t)st->phys;
        rep->bytes_mapped += st->len;
        if (how)
            rep->swaps_frame++;
        else
            rep->swaps_off++;
        return;
    }
    if (rc == 0 && at && at != st->base)
        env->unmap(env->ctx, at, st->len); /* it went somewhere else: out again */
    rep->mem_rc = rc;
    rep->mem_why = NG_FX_WHY_SWAP;
    st->left_obj = st->obj, st->left_epoch = in->reset_calls;
}

/* c: the render-size colour image's texture object while the effect is on (0 = not readable now) */
static void memory(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep,
                   int effect_on, uint64_t c, uint64_t now)
{
    /* a reset of NG's comes (its request waits for this), NG leaves, or the switch is off: the game's memory back */
    if (in->want != in->applied || in->leave || !in->memory) {
        if (!in->memory)
            rep->mem_why = NG_FX_WHY_SWITCH;
        restore_safe(st, env, in, rep, effect_on, now);
        return;
    }
    if (st->state == NG_FX_MEM_HELD) {
        st->back_since = 0; /* no give-back asked for (any more): one asked for later waits its own second */
        if (off_at(env, st->base) != st->phys) {
            rep->lost++;
            mem_free(st, env);
            st->stale = 0;
        }
        return;
    }
    if (st->prepared && st->prep_epoch != in->reset_calls) {
        st->prepared = 0; /* a reset since it was looked at: the game's images are new */
        mem_free(st, env);
    }
    if (!effect_on) {
        st->back_since = 0;
        if (!st->prepared || st->state != NG_FX_MEM_READY)
            return;
        if (!st->off_since) {
            st->off_since = now | 1;
        } else if (now - st->off_since >= env->hz) {
            st->off_since = 0;
            if (off_at(env, st->base) == (int64_t)st->orig)
                swap(st, env, in, rep, 0);
            else
                st->prepared = 0; /* the game mapped something else there meanwhile */
        }
        return;
    }
    st->off_since = 0;
    if (!c)
        return; /* the image cannot be read now: nothing is put in */
    if (st->left_obj == c && st->left_epoch == in->reset_calls)
        return; /* left alone in this reset's layout */
    uint32_t why = NG_FX_WHY_NONE;
    if (!st->prepared || st->obj != c) {
        st->prepared = 0;
        why = prepare(st, env, in, rep, c);
    }
    if (!why && st->state == NG_FX_MEM_READY && st->phys_bytes < st->len)
        mem_free(st, env); /* made for a smaller image */
    if (!why && st->state == NG_FX_MEM_NONE)
        why = make_ready(st, env, in, rep);
    if (why) {
        st->prepared = 0;
        st->left_obj = c, st->left_epoch = in->reset_calls;
        rep->mem_why = why;
        return;
    }
    if (st->wait_tries < NG_FX_WAIT_TRIES) {
        const int done = gpu_done(st, env, rep, now);
        st->wait_tries += (uint32_t)(done >= 0);
        if (done == 1)
            swap(st, env, in, rep, 1);
    }
}

/* n bytes of 0 at p (the core has no memset) */
static void wipe(void *p, uint64_t n)
{
    volatile uint8_t *b = p;
    for (uint64_t i = 0; i < n; i++)
        b[i] = 0;
}

void ng_fx_init(struct ng_fx *st, struct ng_fx_report *rep)
{
    wipe(st, sizeof *st);
    wipe(rep, sizeof *rep);
    rep->magic = NG_FX_MAGIC;
    rep->gate = NG_FX_NO_PLACES;
}

void ng_fx_flip(struct ng_fx *st, const struct ng_fx_env *env, const struct ng_fx_in *in, struct ng_fx_report *rep)
{
    const struct ng_fx_block *f = in->places;
    if (!f || !f->base) {
        rep->gate = NG_FX_NO_PLACES;
        return;
    }
    if (!env->query) {
        rep->gate = NG_FX_NO_QUERY;
        return;
    }
    const uint64_t now = env->now(env->ctx);
    uint64_t t_mem = now; /* from here on the flip is held by the memory part */
    st->waited = 0;
    if (!in->applied || in->pending || in->in_reset) {
        /* the start's size again, or the game's reset asked for or running: nothing is read, NG's memory goes now */
        rep->gate = in->applied ? NG_FX_RESET : NG_FX_AS_STARTED;
        st->tries = 0;
        if (st->state != NG_FX_MEM_NONE || st->prepared)
            restore_now(st, env, in, rep);
    } else {
        rep->gate = NG_FX_ACTING;
        const int on = effect_on(f);
        rep->effect = (uint32_t)on;
        descriptors(st, env, in, rep, on, now);
        t_mem = env->now(env->ctx);
        memory(st, env, in, rep, on, on ? image(env, f, f->render[0]) : 0, now);
    }
    /* how long this part held the flip, its wait for the GPU apart (gpu_done): the record keeps the longest */
    const uint64_t held = env->now(env->ctx) - t_mem;
    const uint64_t us = micros(env, held > st->waited ? held - st->waited : 0);
    if (us > rep->mem_us_max)
        rep->mem_us_max = (uint32_t)us;
    rep->mem_state = st->state == NG_FX_MEM_HELD && st->stale ? NG_FX_MEM_KEPT : st->state;
}
