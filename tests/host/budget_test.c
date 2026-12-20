/* budget_test.c - loader/budget.c: the game's own count of its GPU memory, read for a report (tester rows 81 and B5-27:
 * games on a base PS5 that ended by themselves, and nothing said how near its budget the game was). Against a stand-in
 * game: the profile's proofs and its four places. The loader only reads; a line for the black box when the most so far
 * grew by 256 MiB since the last line and when the check's mark for a refused request is seen, at most one every 20
 * looks, 32 a game and then every 64th (a count the game begins anew and fills again, a mark at each look: the file is
 * not written at each look); no line while nothing changes; a failed read says nothing and ends nothing; code that is
 * not the game's as shipped: the places are never read; each game's start reads the proofs again, the same pid or not.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../../loader/budget.h"

extern const struct ng_game ng_game_gta6;

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

#define BASE 0x0000000000400000ull
#define MIB(n) ((uint64_t)(n) << 20)

static const struct ng_game *g = &ng_game_gta6;
static uint64_t in_use, most, budget;
static uint8_t on, refused;
static int fail_places; /* reads of the four places and the budget fail */
static int fail_proofs; /* reads of the check's code fail */
static int other_code;  /* the check's first place holds other bytes */
static unsigned place_reads, proof_reads, other_reads;

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    const struct ng_budget_use *u = &g->budget_use;
    const uint64_t rva = at - BASE;
    for (unsigned i = 0; i < sizeof u->proof / sizeof u->proof[0] && u->proof[i].bytes; i++)
        if (rva == u->proof[i].at && n == u->proof[i].bytes) {
            proof_reads++;
            if (fail_proofs)
                return -1;
            memcpy(buf, u->proof[i].was, n);
            if (other_code && i == 0)
                ((uint8_t *)buf)[1] ^= 0xff;
            return 0;
        }
    const void *from = rva == u->in_use && n == 8             ? (const void *)&in_use
                       : rva == u->most && n == 8             ? (const void *)&most
                       : rva == g->budget_at[0] && n == 8     ? (const void *)&budget
                       : rva == u->on && n == 1               ? (const void *)&on
                       : rva == u->refused && n == 1          ? (const void *)&refused
                                                              : NULL;
    if (!from) {
        other_reads++; /* nothing else of the game is read */
        return -1;
    }
    place_reads++;
    if (fail_places)
        return -1;
    memcpy(buf, from, n);
    return 0;
}

static char line[400], st[1024];

static int look(pid_t pid)
{
    line[0] = 0;
    return ng_budget_tick(g, pid, BASE, rd, line, sizeof line);
}

/* looks until one gives a line: the looks taken, that one's included (0: none in 5000) */
static int until_line(pid_t pid)
{
    for (int k = 1; k <= 5000; k++)
        if (look(pid) > 0)
            return k;
    return 0;
}

int main(void)
{
    /* the profile: the four places and the proofs of the check's code that uses them */
    const struct ng_budget_use *u = &g->budget_use;
    EXPECT(u->in_use == 0x0e55d3a0 && u->most == 0x0e3bd3f8 && u->on == 0x0e55d398 && u->refused == 0x0e55d390);
    unsigned proofs = 0;
    while (proofs < sizeof u->proof / sizeof u->proof[0] && u->proof[proofs].bytes)
        proofs++;
    EXPECT(proofs == 6);
    /* each proof is a 7-byte instruction whose last 4 address bytes (or the 4 before an immediate byte) name one of
     * the places from the instruction's end: the same places the loader reads */
    for (unsigned i = 0; i < proofs; i++) {
        const struct ng_budget_proof *p = &u->proof[i];
        const int imm = p->was[0] == 0x80 || p->was[0] == 0xc6; /* cmpb / movb with a byte after the address */
        int32_t rel;
        memcpy(&rel, p->was + (imm ? 2 : 3), 4);
        const uint32_t names = p->at + p->bytes + (uint32_t)rel;
        EXPECT(p->bytes == 7 && (names == u->in_use || names == u->most || names == u->on || names == u->refused));
    }
    /* the budget the check compares with is one of the places NG lowers at launch */
    EXPECT(g->budget_at[0] && g->budget_lowered == 0x145c00000ull);

    /* before any look: no status line */
    EXPECT(ng_budget_status(st, sizeof st) == 0);

    /* a game NG has no places for: nothing read, no line, no status */
    struct ng_game none = *g;
    memset(&none.budget_use, 0, sizeof none.budget_use);
    line[0] = 0;
    EXPECT(ng_budget_tick(&none, 5, BASE, rd, line, sizeof line) == 0 && !proof_reads && !place_reads &&
           ng_budget_status(st, sizeof st) == 0);

    /* the first look: the proofs once, then the places; the most so far is 256 MiB or more above nothing said: a line */
    in_use = MIB(3000), most = MIB(3100), budget = g->budget_lowered, on = 1, refused = 0;
    EXPECT(look(10) > 0 && proof_reads == proofs && place_reads == 5 && !other_reads);
    EXPECT(!strcmp(line, "gpu_budget: the game counts 3000 MiB of its GPU memory in use, 3100 MiB the most so far, of a "
                         "budget of 5212 MiB (budget byte 1)"));
    EXPECT(ng_budget_status(st, sizeof st) > 0 &&
           strstr(st, "gpu_budget=in use 3000 MiB (0xbb800000), the most so far 3100 MiB (0xc1c00000), budget 5212 MiB "
                      "(0x145c00000), budget byte 1 (0: the game's check takes the budget as 0); the check's mark for a "
                      "refused request: 0 now, seen on 0 of 1 looks (") == st &&
           strstr(st, "; 0 looks failed; black box lines 1, left out 0; the game's own counters, read only\n"));
    /* the proofs are not read again; while nothing grew by the step: no line */
    in_use = MIB(3050), most = MIB(3355);
    for (int i = 0; i < 50; i++)
        EXPECT(look(10) == 0);
    EXPECT(proof_reads == proofs && place_reads == 5 * 51);
    EXPECT(ng_budget_status(st, sizeof st) > 0 && strstr(st, "in use 3050 MiB") && strstr(st, "the most so far 3355 MiB") &&
           strstr(st, "seen on 0 of 51 looks"));
    /* 256 MiB above the last line: one line, then none */
    most = MIB(3356), in_use = MIB(3356);
    EXPECT(look(10) > 0 && strstr(line, "3356 MiB of its GPU memory in use, 3356 MiB the most so far") &&
           !strstr(line, "refused"));
    EXPECT(look(10) == 0);
    /* a failed read: no line, nothing ends, the last numbers stay; the next good look goes on */
    fail_places = 1;
    most = MIB(5000);
    EXPECT(look(10) == 0 && look(10) == 0);
    EXPECT(ng_budget_status(st, sizeof st) > 0 && strstr(st, "the most so far 3356 MiB") && strstr(st, "; 2 looks failed;"));
    fail_places = 0;
    /* ... the step up came 4 looks after the last line: it waits for the 20th look after it, then is said */
    EXPECT(until_line(10) == 17 && strstr(line, "5000 MiB the most so far") && !strstr(line, "refused"));
    /* the check refused a request: a line at the 20th look after the last one, with the numbers at the budget (the
     * most so far is not a step up) */
    in_use = MIB(5200), most = MIB(5205), refused = 1;
    EXPECT(until_line(10) == 20 &&
           !strcmp(line, "gpu_budget: the game counts 5200 MiB of its GPU memory in use, 5205 MiB the most so far, of a "
                         "budget of 5212 MiB (budget byte 1); its budget check refused a request (the mark seen on 20 looks "
                         "so far)"));
    /* ... the mark seen at every look: a line every 20 looks, not at each */
    EXPECT(until_line(10) == 20 && strstr(line, "(the mark seen on 40 looks so far)"));
    /* ... cleared by the game: nothing; status has the count */
    refused = 0;
    EXPECT(look(10) == 0);
    EXPECT(ng_budget_status(st, sizeof st) > 0 && strstr(st, "refused request: 0 now, seen on 40 of "));
    /* ... seen at one look only, between two lines: said at the 20th look all the same */
    refused = 1;
    EXPECT(look(10) == 0);
    refused = 0;
    EXPECT(until_line(10) == 18 && strstr(line, "(the mark seen on 41 looks so far)"));
    /* the game began its count anew (the most so far below the last line's): the next step up from there is said */
    most = MIB(1000), in_use = MIB(900);
    EXPECT(look(10) == 0);
    most = MIB(1255);
    EXPECT(look(10) == 0);
    most = MIB(1256);
    EXPECT(until_line(10) == 18 && strstr(line, "1256 MiB the most so far"));
    /* a budget byte of 0 is said as it is */
    on = 0, most = MIB(1600);
    EXPECT(until_line(10) == 20 && strstr(line, "(budget byte 0)"));
    on = 1;
    EXPECT(ng_budget_status(st, sizeof st) > 0 && strstr(st, "; black box lines 8, left out 0;"));
    /* a count that is not only a high-water mark (begun anew and filled again at each look) and the mark at each look:
     * one line every 20 looks, never more; 32 lines a game (8 above), then one for every 64th due, with the count left
     * out before it. 2400 looks: the lines due 9 to 128; said: 9 to 32, 64 and 128 */
    refused = 1;
    int said = 0, since = 0, gap_ok = 1;
    for (int i = 0; i < 2400; i++) {
        most = i & 1 ? MIB(1300) : MIB(1000);
        since++;
        if (look(10) > 0) {
            gap_ok &= since >= 20;
            said++, since = 0;
            if (strstr(line, "; from here on a line for every 64th only"))
                EXPECT(said == 24);
            if (strstr(line, "left out before it"))
                EXPECT((said == 25 && strstr(line, "; 31 lines left out before it")) ||
                       (said == 26 && strstr(line, "; 63 lines left out before it")));
        }
    }
    EXPECT(gap_ok && said == 26);
    EXPECT(ng_budget_status(st, sizeof st) > 0 && strstr(st, "; black box lines 34, left out 94;"));
    refused = 0;

    /* a new game (its start: loader/main.c run_once), with the same pid as the last one: nothing of the last one, its
     * proofs are read again */
    ng_budget_reset();
    EXPECT(ng_budget_status(st, sizeof st) == 0);
    proof_reads = place_reads = 0;
    most = MIB(2000), in_use = MIB(1900);
    EXPECT(look(10) > 0 && proof_reads == proofs && place_reads == 5 && strstr(line, "2000 MiB the most so far"));
    /* another game: one proof that cannot be read: asked again at the next look, the places not read before it holds */
    ng_budget_reset();
    proof_reads = place_reads = 0;
    fail_proofs = 1;
    EXPECT(look(11) == 0 && proof_reads == 1 && place_reads == 0);
    EXPECT(ng_budget_status(st, sizeof st) > 0 && !strcmp(st, "gpu_budget=not read yet (1 looks failed)\n"));
    fail_proofs = 0;
    EXPECT(look(11) > 0 && proof_reads == 1 + proofs && place_reads == 5 && strstr(line, "2000 MiB the most so far"));
    /* code that is not the game's as shipped (another version, a patch on the check): the places are never read */
    ng_budget_reset();
    proof_reads = place_reads = 0;
    other_code = 1;
    for (int i = 0; i < 5; i++)
        EXPECT(look(12) == 0);
    EXPECT(proof_reads == 1 && place_reads == 0);
    EXPECT(ng_budget_status(st, sizeof st) > 0 &&
           !strcmp(st, "gpu_budget=not read: the game's code at 0x8480dd2 is not as NG knows it\n"));
    other_code = 0;
    EXPECT(look(12) == 0 && place_reads == 0); /* not looked at again in this game */
    /* a buffer too small for the line: none, never a cut one */
    char small[40];
    ng_budget_reset();
    most = MIB(4000);
    EXPECT(ng_budget_tick(g, 13, BASE, rd, small, sizeof small) == 0);
    EXPECT(!other_reads);

    if (fails) {
        printf("budget_test: %d FAILED\n", fails);
        return 1;
    }
    printf("ok budget_test\n");
    return 0;
}
