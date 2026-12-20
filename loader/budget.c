/* budget.c - see budget.h. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "budget.h"

static struct {
    int known;            /* the profile has the places */
    int proved;           /* the check's code read as the game ships it: 1 yes, -1 no, 0 not read yet */
    uint32_t proof_at;    /* the place whose bytes were others */
    unsigned tick;        /* looks at this game */
    unsigned looks, failed; /* looks that read the places, and looks whose reads failed */
    uint64_t in_use, most, budget; /* the last look's */
    uint8_t on, refused;
    unsigned refused_looks; /* looks that saw the check's mark */
    int mark_unsaid;        /* the mark was seen since the last line (or the last one left out) */
    unsigned said_tick;     /* the look of the last line, or of the last one left out; 0 = none yet */
    unsigned due;           /* lines due in this game: said or left out (NG_BUDGET_LINES, NG_BUDGET_EVERY) */
    unsigned lines;         /* lines said in this game */
    unsigned left_out;      /* lines left out since the last line said */
    unsigned left_all;      /* and in this game */
    uint64_t most_said;     /* the most so far in the last line (or the last one left out) */
} B;

void ng_budget_reset(void)
{
    memset(&B, 0, sizeof B);
}

static unsigned long long mib(uint64_t bytes)
{
    return (unsigned long long)(bytes >> 20);
}

int ng_budget_tick(const struct ng_game *g, pid_t pid, uint64_t base, ng_budget_rd rd, char *out, size_t cap)
{
    const struct ng_budget_use *u = &g->budget_use;
    B.known = u->in_use != 0;
    if (!B.known || B.proved < 0)
        return 0;
    B.tick++;
    if (!B.proved) {
        for (unsigned i = 0; i < sizeof u->proof / sizeof u->proof[0] && u->proof[i].bytes; i++) {
            uint8_t now[8];
            if (u->proof[i].bytes > sizeof now || rd(pid, base + u->proof[i].at, now, u->proof[i].bytes) != 0) {
                B.failed++;
                return 0; /* not read: asked again at the next look */
            }
            if (memcmp(now, u->proof[i].was, u->proof[i].bytes)) {
                B.proved = -1, B.proof_at = u->proof[i].at;
                return 0;
            }
        }
        B.proved = 1;
    }
    uint64_t in_use = 0, most = 0, budget = 0;
    uint8_t on = 0, refused = 0;
    if (rd(pid, base + u->in_use, &in_use, 8) != 0 || rd(pid, base + u->most, &most, 8) != 0 ||
        rd(pid, base + u->on, &on, 1) != 0 || rd(pid, base + u->refused, &refused, 1) != 0 ||
        rd(pid, base + g->budget_at[0], &budget, 8) != 0) {
        B.failed++;
        return 0;
    }
    B.looks++;
    B.in_use = in_use, B.most = most, B.budget = budget, B.on = on, B.refused = refused;
    B.refused_looks += refused != 0;
    if (most < B.most_said)
        B.most_said = most; /* the game began its count anew: the next step up from here is said */
    B.mark_unsaid |= refused != 0;
    const int grew = most - B.most_said >= NG_BUDGET_STEP;
    if (!grew && !B.mark_unsaid)
        return 0;
    if (B.said_tick && B.tick - B.said_tick < NG_BUDGET_SAY_TICKS)
        return 0; /* said at a later look: what is due stays due */
    const int mark = B.mark_unsaid;
    B.most_said = most, B.mark_unsaid = 0, B.said_tick = B.tick, B.due++;
    if (B.due > NG_BUDGET_LINES && B.due % NG_BUDGET_EVERY) {
        B.left_out++, B.left_all++;
        return 0;
    }
    char seen[120] = "", left[100] = "";
    if (mark)
        snprintf(seen, sizeof seen, "; its budget check refused a request (the mark seen on %u look%s so far)", B.refused_looks,
                 B.refused_looks == 1 ? "" : "s");
    if (B.left_out)
        snprintf(left, sizeof left, "; %u line%s left out before it", B.left_out, B.left_out == 1 ? "" : "s");
    else if (B.due == NG_BUDGET_LINES)
        snprintf(left, sizeof left, "; from here on a line for every %uth only", NG_BUDGET_EVERY);
    const int n = snprintf(out, cap, "gpu_budget: the game counts %llu MiB of its GPU memory in use, %llu MiB the most so "
                           "far, of a budget of %llu MiB (budget byte %u)%s%s", mib(in_use), mib(most), mib(budget), on, seen,
                           left);
    if (n <= 0 || (size_t)n >= cap)
        return 0;
    B.lines++, B.left_out = 0;
    return n;
}

int ng_budget_status(char *out, size_t cap)
{
    int n = 0;
    if (!B.known)
        return 0;
    if (B.proved < 0)
        n = snprintf(out, cap, "gpu_budget=not read: the game's code at %#x is not as NG knows it\n", B.proof_at);
    else if (!B.looks)
        n = snprintf(out, cap, "gpu_budget=not read yet (%u looks failed)\n", B.failed);
    else
        n = snprintf(out, cap, "gpu_budget=in use %llu MiB (%#llx), the most so far %llu MiB (%#llx), budget %llu MiB (%#llx), "
                     "budget byte %u (0: the game's check takes the budget as 0); the check's mark for a refused request: %u "
                     "now, seen on %u of %u looks (the game clears it itself: a look twice a second can miss "
                     "one); %u looks failed; black box lines %u, left out %u; the game's own counters, read only\n",
                     mib(B.in_use), (unsigned long long)B.in_use, mib(B.most), (unsigned long long)B.most, mib(B.budget),
                     (unsigned long long)B.budget, B.on, B.refused, B.refused_looks, B.looks, B.failed, B.lines,
                     B.left_all);
    return n > 0 && (size_t)n < cap ? n : 0;
}
