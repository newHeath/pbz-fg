/* place.c - see place.h. SPDX-License-Identifier: GPL-3.0-or-later */
#include "place.h"

#include <stdlib.h>
#include <string.h>

#define KNOWN (sizeof ((struct ng_game *)0)->pad_known / sizeof ((struct ng_game *)0)->pad_known[0])
#define SEEN (sizeof ((struct ng_game *)0)->pad_seen / sizeof ((struct ng_game *)0)->pad_seen[0])

/* the known pieces a search keeps clear: bit i of `known` pad_known[i], bit KNOWN + i pad_seen[i] */
static int taken(const struct ng_game *game, const uint8_t *pad, uint32_t at, uint32_t known)
{
    if (pad[at - game->pad_lo] != 0)
        return 1;
    for (unsigned i = 0; i < KNOWN + SEEN; i++) {
        const struct ng_range *r = i < KNOWN ? &game->pad_known[i] : &game->pad_seen[i - KNOWN];
        if ((known >> i & 1) && r->bytes && at >= r->at && at - r->at < r->bytes)
            return 1;
    }
    return 0;
}

/* a byte of the piece is in `pad` */
static int there(const struct ng_game *game, const uint8_t *pad, const struct ng_range *r)
{
    for (uint32_t a = r->at; a - r->at < r->bytes; a++)
        if (a >= game->pad_lo && a < game->pad_hi && pad[a - game->pad_lo])
            return 1;
    return 0;
}

/* which known pieces a search keeps clear: every pad_known one (or, known_all 0, those with a byte in `raw`), and the
 * pad_seen ones with a byte in `raw` */
static uint32_t known_set(const struct ng_game *game, const uint8_t *raw, int known_all)
{
    uint32_t known = 0;
    for (unsigned i = 0; i < KNOWN + SEEN; i++) {
        const struct ng_range *r = i < KNOWN ? &game->pad_known[i] : &game->pad_seen[i - KNOWN];
        if (r->bytes && ((i < KNOWN && known_all) || there(game, raw, r)))
            known |= 1u << i;
    }
    return known;
}

/* ng_place's search with the known pieces given */
static uint32_t search(const struct ng_game *game, const uint8_t *pad, uint32_t bytes, uint32_t known)
{
    const uint32_t lo = game->pad_lo, hi = game->pad_hi;
    if (bytes == 0 || hi <= lo || hi - lo < bytes)
        return 0;
    uint32_t start = (lo + NG_PLACE_ALIGN - 1) / NG_PLACE_ALIGN * NG_PLACE_ALIGN;
    while (start + bytes <= hi) {
        /* the stretch with its margins, cut at the padding's ends */
        const uint32_t from = start - lo > NG_PLACE_MARGIN ? start - NG_PLACE_MARGIN : lo;
        const uint32_t to = hi - (start + bytes) > NG_PLACE_MARGIN ? start + bytes + NG_PLACE_MARGIN : hi;
        uint32_t bad = 0;
        int found = 0;
        for (uint32_t at = to; at > from; at--) /* the last taken byte decides where to try next */
            if (taken(game, pad, at - 1, known)) {
                bad = at - 1;
                found = 1;
                break;
            }
        if (!found)
            return start;
        start = (bad + 1 + NG_PLACE_MARGIN + NG_PLACE_ALIGN - 1) / NG_PLACE_ALIGN * NG_PLACE_ALIGN;
    }
    return 0;
}

uint32_t ng_place(const struct ng_game *game, const uint8_t *pad, uint32_t bytes)
{
    return search(game, pad, bytes, known_set(game, pad, 1));
}

/* the pieces in the order `order` gives, each one's place marked taken in `work` (a copy of pad) for the next */
static int plan_in(const struct ng_game *game, const uint8_t *pad, uint8_t *work, uint32_t known,
                   struct ng_place_piece *p, const unsigned *order, unsigned n)
{
    const uint32_t size = game->pad_hi - game->pad_lo;
    memcpy(work, pad, size);
    for (unsigned k = 0; k < n; k++)
        p[k].at = 0;
    for (unsigned k = 0; k < n; k++) {
        struct ng_place_piece *q = &p[order[k]];
        if (!q->bytes)
            continue;
        q->at = search(game, work, q->bytes, known);
        if (!q->at)
            return 0;
        memset(work + (q->at - game->pad_lo), 0xcc, q->bytes);
    }
    return 1;
}

int ng_place_plan(const struct ng_game *game, const uint8_t *pad, const uint8_t *raw, int known_all,
                  struct ng_place_piece *p, unsigned n, int *largest_first)
{
    unsigned order[NG_PLACE_PIECES] = { 0 }; /* all of it set: plan_in reads n of them, and GCC 15 cannot see n */
    if (largest_first)
        *largest_first = 0;
    if (n > NG_PLACE_PIECES || game->pad_hi <= game->pad_lo)
        return 0;
    uint8_t *work = malloc(game->pad_hi - game->pad_lo);
    if (!work)
        return 0;
    const uint32_t known = known_set(game, raw, known_all);
    for (unsigned k = 0; k < n; k++)
        order[k] = k;
    int ok = plan_in(game, pad, work, known, p, order, n);
    if (!ok) { /* the largest first (a stable sort: equal sizes keep their order) */
        for (unsigned k = 1; k < n; k++)
            for (unsigned j = k; j > 0 && p[order[j]].bytes > p[order[j - 1]].bytes; j--) {
                const unsigned t = order[j];
                order[j] = order[j - 1], order[j - 1] = t;
            }
        ok = plan_in(game, pad, work, known, p, order, n);
        if (ok && largest_first)
            *largest_first = 1;
    }
    free(work);
    if (!ok)
        for (unsigned k = 0; k < n; k++)
            p[k].at = 0;
    return ok;
}

unsigned ng_place_free(const struct ng_game *game, const uint8_t *pad, uint32_t *at, uint32_t *bytes, unsigned max)
{
    const uint32_t lo = game->pad_lo, hi = game->pad_hi, known = known_set(game, pad, 1);
    unsigned n = 0;
    uint32_t start = (lo + NG_PLACE_ALIGN - 1) / NG_PLACE_ALIGN * NG_PLACE_ALIGN;
    while (start < hi) {
        /* the margin below the start must be clear: else the next start after the last taken byte there */
        const uint32_t from = start - lo > NG_PLACE_MARGIN ? start - NG_PLACE_MARGIN : lo;
        uint32_t bad = 0;
        int found = 0;
        for (uint32_t a = start + 1; a > from; a--)
            if (taken(game, pad, a - 1, known)) {
                bad = a - 1, found = 1;
                break;
            }
        if (!found) {
            uint32_t e = start;
            while (e < hi && !taken(game, pad, e, known))
                e++;
            const uint32_t end = e == hi ? hi : e - start > NG_PLACE_MARGIN ? e - NG_PLACE_MARGIN : start;
            if (end > start) {
                if (n < max)
                    at[n] = start, bytes[n] = end - start;
                n++;
            }
            if (e == hi)
                break;
            bad = e;
        }
        start = (bad + 1 + NG_PLACE_MARGIN + NG_PLACE_ALIGN - 1) / NG_PLACE_ALIGN * NG_PLACE_ALIGN;
    }
    return n;
}

/* each of the two stretches: its start and length */
static void stretch(const struct ng_place_hold *h, int i, uint64_t *at, uint32_t *bytes)
{
    *at = i ? h->at + h->pad_from : h->at;
    *bytes = i ? h->pad : h->piece;
}

static int all_held(pid_t pid, ng_place_rd rd, uint64_t at, uint32_t bytes)
{
    static uint8_t now[NG_PLACE_HELD_MAX];
    if (!bytes || bytes > sizeof now || rd(pid, at, now, bytes) != 0)
        return 0;
    for (uint32_t i = 0; i < bytes; i++)
        if (now[i] != NG_PLACE_HELD)
            return 0;
    return 1;
}

int ng_place_hold(const struct ng_place_hold *h, pid_t pid, ng_place_wr wr)
{
    static uint8_t held[NG_PLACE_HELD_MAX];
    memset(held, NG_PLACE_HELD, sizeof held);
    int rc = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t at;
        uint32_t bytes;
        stretch(h, i, &at, &bytes);
        if (bytes > sizeof held || (bytes && wr(pid, at, held, bytes) != 0))
            rc = -1;
    }
    return rc;
}

int ng_place_still_held(const struct ng_place_hold *h, pid_t pid, ng_place_rd rd)
{
    if (!h->piece)
        return 0;
    for (int i = 0; i < 2; i++) {
        uint64_t at;
        uint32_t bytes;
        stretch(h, i, &at, &bytes);
        if ((bytes || !i) && !all_held(pid, rd, at, bytes))
            return 0;
    }
    return 1;
}

int ng_place_clear(const struct ng_place_hold *h, pid_t pid, ng_place_rd rd, ng_place_wr wr, int piece_free)
{
    static const uint8_t zero[NG_PLACE_HELD_MAX];
    int cleared = 0;
    for (int i = 0; i < 2; i++) {
        uint64_t at;
        uint32_t bytes;
        stretch(h, i, &at, &bytes);
        const int in = i ? h->pad_in : h->piece_in;
        if (!bytes || bytes > sizeof zero || (!i && !piece_free) || (!in && !all_held(pid, rd, at, bytes)))
            continue;
        if (wr(pid, at, zero, bytes) == 0)
            cleared |= 1 << i;
    }
    return cleared;
}
