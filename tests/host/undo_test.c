/* undo_test.c - loader/undo.h against a stand-in game whose writes can go in and still fail their read-back: a slot
 * NG may have pointed at its blob is never taken as the game's, the launch's changes come out all together, the
 * settings and the core's stop request are written again until one went in.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "../../loader/undo.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

/* the stand-in game: 64 KiB at address 0 */
static uint8_t mem[0x10000];
static int rd_fails;     /* reads that fail from now on (-1: all) */
static int wr_lands;     /* 1: a write goes in even when it is said to fail */
static int wr_fails;     /* writes that fail from now on (-1: all) */
static unsigned reads, writes;

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    reads++;
    if (rd_fails) {
        if (rd_fails > 0)
            rd_fails--;
        return -1;
    }
    if (at + n > sizeof mem)
        return -1;
    memcpy(buf, mem + at, n);
    return 0;
}

static int wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    (void)pid;
    writes++;
    if (at + n > sizeof mem)
        return -1;
    if (wr_fails) {
        if (wr_fails > 0)
            wr_fails--;
        if (wr_lands)
            memcpy(mem + at, buf, n); /* in, and its read-back failed */
        return -1;
    }
    memcpy(mem + at, buf, n);
    return 0;
}

static uint64_t u64(uint64_t at)
{
    uint64_t v;
    memcpy(&v, mem + at, 8);
    return v;
}

static void set64(uint64_t at, uint64_t v)
{
    memcpy(mem + at, &v, 8);
}

static void reset(void)
{
    memset(mem, 0, sizeof mem);
    rd_fails = wr_lands = wr_fails = 0;
    reads = writes = 0;
}

#define SLOT 0x100u
#define GAME 0x7000123400ull
#define BLOB 0x7000ab0000ull

static void test_slots(void)
{
    /* the write goes in: NG's */
    reset();
    set64(SLOT, GAME);
    EXPECT(ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_OURS && u64(SLOT) == BLOB);
    /* the write went in but said it failed (its read-back failed), the slot reads again: NG's, not the game's */
    reset();
    set64(SLOT, GAME);
    wr_fails = 1, wr_lands = 1;
    EXPECT(ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_OURS && u64(SLOT) == BLOB);
    /* ... and the slot cannot be read right after it: taken as NG's (its blob must stay) */
    reset();
    set64(SLOT, GAME);
    wr_fails = 1, wr_lands = 1, rd_fails = -1;
    EXPECT(ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_UNKNOWN && reads == NG_SLOT_READS);
    /* ... a read fails twice, the third goes in: decided by it */
    reset();
    set64(SLOT, GAME);
    wr_fails = 1, wr_lands = 1, rd_fails = NG_SLOT_READS - 1;
    EXPECT(ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_OURS);
    /* the write did not go in: the game's */
    reset();
    set64(SLOT, GAME);
    wr_fails = 1;
    EXPECT(ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && u64(SLOT) == GAME);

    /* put back right after the hook, the game held: the game's value goes in whatever a read says */
    reset();
    set64(SLOT, BLOB);
    rd_fails = -1;
    EXPECT(ng_slot_back(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && u64(SLOT) == GAME);
    reset();
    set64(SLOT, BLOB);
    wr_fails = -1, rd_fails = -1; /* nothing goes in or out: stays NG's */
    EXPECT(ng_slot_back(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_UNKNOWN && u64(SLOT) == BLOB);
    reset();
    set64(SLOT, BLOB);
    wr_fails = 1, wr_lands = 1; /* in, its read-back failed, the slot reads the game's value */
    EXPECT(ng_slot_back(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME);

    /* the hook out at the end */
    reset();
    set64(SLOT, BLOB);
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && u64(SLOT) == GAME);
    reset();
    set64(SLOT, GAME); /* never changed (its write did not go in): out, nothing written */
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && writes == 0);
    reset();
    set64(SLOT, BLOB);
    wr_fails = 1, wr_lands = 1; /* in, read-back failed, read again: out */
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && u64(SLOT) == GAME);
    reset();
    set64(SLOT, BLOB);
    wr_fails = -1; /* not written: the blob stays */
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_OURS && u64(SLOT) == BLOB);
    reset();
    set64(SLOT, BLOB);
    rd_fails = -1; /* cannot be read: nothing written, the blob stays */
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_UNKNOWN && writes == 0 && u64(SLOT) == BLOB);
    reset();
    set64(SLOT, 0x7000cd0000ull); /* another mod's hook over NG's: left as it is, NG's blob stays */
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_UNKNOWN && writes == 0);

    /* the probe's whole life as inject.c runs it: the upscaler's entry went in, its read-back failed, the hook out
     * at the end. The old rule (hooked = the write's answer) took it as never hooked and cleared its blob under the
     * game's jump; now the blob stays until the slot holds the game's value */
    reset();
    set64(SLOT, GAME);
    wr_fails = 1, wr_lands = 1, rd_fails = NG_SLOT_READS; /* the read-back and the reads after it fail */
    enum ng_slot_state in = ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME);
    if (in == NG_SLOT_UNKNOWN)
        in = ng_slot_back(rd, wr, 1, SLOT, BLOB, GAME);
    EXPECT(in == NG_SLOT_GAME && u64(SLOT) == GAME); /* put back while held: the blob may be cleared */
    reset();
    set64(SLOT, GAME);
    wr_fails = 2, wr_lands = 1, rd_fails = -1; /* the put-back says it failed too, nothing can be read */
    in = ng_slot_hook(rd, wr, 1, SLOT, BLOB, GAME);
    if (in == NG_SLOT_UNKNOWN)
        in = ng_slot_back(rd, wr, 1, SLOT, BLOB, GAME);
    EXPECT(in != NG_SLOT_GAME); /* hooked: never cleared */
    rd_fails = 0;
    EXPECT(ng_slot_unhook(rd, wr, 1, SLOT, BLOB, GAME) == NG_SLOT_GAME && u64(SLOT) == GAME); /* out at the end */
}

static void test_launch(void)
{
    struct ng_game game;
    memset(&game, 0, sizeof game);
    game.budget_value = 0x185c00000ull, game.budget_lowered = 0x145c00000ull;
    game.budget_at[0] = 0x1000, game.budget_at[1] = 0x1010, game.budget_at[2] = 0x1020;
    const uint8_t was0[8] = { 0x48, 0x89, 0x07, 0x90, 0x90, 0x90, 0x90, 0x90 }, nop[8] = { 0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0 };
    game.unlock[0].at = 0x2000, game.unlock[0].bytes = 8;
    memcpy(game.unlock[0].was, was0, 8), memcpy(game.unlock[0].now, nop, 8);
    game.unlock[1].at = 0x2100, game.unlock[1].bytes = 8;
    memcpy(game.unlock[1].was, was0, 8), memcpy(game.unlock[1].now, nop, 8);
    game.unlock[2].at = 0x2200, game.unlock[2].bytes = 4;
    memcpy(game.unlock[2].was, "\x11\x11\x11\x11", 4), memcpy(game.unlock[2].now, "\x22\x22\x22\x22", 4);

    /* as inject.c's launch: the budget lowered in 3 places, the frame limit's first place, then its second fails */
    reset();
    for (int i = 0; i < 3; i++)
        set64(game.budget_at[i], game.budget_value);
    for (int i = 0; i < 3; i++)
        memcpy(mem + game.unlock[i].at, game.unlock[i].was, game.unlock[i].bytes);
    static uint8_t before[sizeof mem];
    memcpy(before, mem, sizeof mem);
    int budget = 0, unlocked = 0, ok = 1;
    for (int i = 0; ok && i < 3; i++) {
        ok = wr(1, game.budget_at[i], &game.budget_lowered, 8) == 0;
        budget += ok;
    }
    for (int i = 0; ok && i < 3; i++) {
        if (i == 1)
            wr_fails = 1;
        ok = wr(1, game.unlock[i].at, game.unlock[i].now, game.unlock[i].bytes) == 0;
        unlocked += ok;
    }
    EXPECT(!ok && budget == 3 && unlocked == 1 && u64(0x1000) == game.budget_lowered && !memcmp(mem + 0x2000, nop, 8));
    EXPECT(ng_launch_undo(&game, wr, 1, 0, unlocked, budget) == 0);
    EXPECT(!memcmp(mem, before, sizeof mem)); /* the game as it was: no budget lowered, no frame limit lifted */
    /* a put-back that fails is counted */
    wr_fails = 1;
    EXPECT(ng_launch_undo(&game, wr, 1, 0, 1, 3) == 1);

    /* a write that went in but whose read-back failed (the second unlock place, then the second budget place): the
     * place it was sent to goes back too (inject.c counts the places tried). The old count (writes that went in)
     * left that place changed */
    for (int which = 0; which < 2; which++) {
        reset();
        memcpy(mem, before, sizeof mem);
        int budget_tried = 0, unlock_tried = 0;
        ok = 1;
        for (int i = 0; ok && i < 3; i++) {
            budget_tried = i + 1;
            if (which == 1 && i == 1)
                wr_fails = 1, wr_lands = 1;
            ok = wr(1, game.budget_at[i], &game.budget_lowered, 8) == 0;
        }
        for (int i = 0; ok && i < 3; i++) {
            unlock_tried = i + 1;
            if (which == 0 && i == 1)
                wr_fails = 1, wr_lands = 1;
            ok = wr(1, game.unlock[i].at, game.unlock[i].now, game.unlock[i].bytes) == 0;
        }
        EXPECT(!ok && (which ? budget_tried == 2 && unlock_tried == 0 && u64(0x1010) == game.budget_lowered
                             : budget_tried == 3 && unlock_tried == 2 && !memcmp(mem + 0x2100, nop, 8)));
        EXPECT(ng_launch_undo(&game, wr, 1, 0, unlock_tried, budget_tried) == 0);
        EXPECT(!memcmp(mem, before, sizeof mem));
    }
}

static void test_send(void)
{
    struct ng_cfg want, sent;
    memset(&want, 0, sizeof want);
    memset(&sent, 0, sizeof sent);
    reset();
    /* nothing changed: nothing written */
    EXPECT(ng_send_changed(wr, 1, 0x3000, &want, &sent, sizeof sent) == 0 && writes == 0);
    /* a setting changed, its write refused once (the fence's word unread): asked again on the next tick. The old rule
     * compared with the settings before the tick and never wrote it again */
    want.sharpen = 40;
    wr_fails = 1;
    EXPECT(ng_send_changed(wr, 1, 0x3000, &want, &sent, sizeof sent) == 0 && sent.sharpen == 0);
    EXPECT(ng_send_changed(wr, 1, 0x3000, &want, &sent, sizeof sent) == 1 && sent.sharpen == 40);
    EXPECT(!memcmp(mem + 0x3000, &want, sizeof want));
    writes = 0;
    EXPECT(ng_send_changed(wr, 1, 0x3000, &want, &sent, sizeof sent) == 0 && writes == 0);
}

/* the stand-in core: answers STOPPED on the read after its stop word went in */
#define SHARED 0x8000u
static unsigned naps;
static void nap(unsigned ms)
{
    (void)ms;
    naps++;
    uint32_t stop;
    memcpy(&stop, mem + SHARED + offsetof(struct ng_shared, stop), 4);
    if (stop) {
        const uint32_t st = NG_ST_STOPPED;
        memcpy(mem + SHARED + offsetof(struct ng_shared, state), &st, 4);
    }
}

static void test_stop(void)
{
    static struct ng_shared end;
    int asked = 0;
    const uint32_t running = NG_ST_RUNNING, released = 0x1b;
    const uint64_t magic = NG_SHARED_MAGIC;
    _Static_assert(SHARED + sizeof(struct ng_shared) <= sizeof mem, "the stand-in's shared block fits");
    /* the first write of the request refused: asked again, the core stops */
    reset();
    memcpy(mem + SHARED, &magic, 8);
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &running, 4);
    memcpy(mem + SHARED + offsetof(struct ng_shared, released), &released, 4);
    wr_fails = 1;
    naps = 0;
    EXPECT(ng_stop_wait(rd, wr, 1, SHARED, 150, nap, &end, &asked) == 1 && asked && end.state == NG_ST_STOPPED &&
           end.released == released && naps == 1);
    /* never let in: not asked, no answer, every pass waited */
    reset();
    memcpy(mem + SHARED, &magic, 8);
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &running, 4);
    wr_fails = -1;
    naps = 0;
    EXPECT(ng_stop_wait(rd, wr, 1, SHARED, 150, nap, &end, &asked) == 0 && !asked && naps == 150 && end.magic == magic);
    /* the block cannot be read: no answer, nothing of it taken */
    reset();
    rd_fails = -1;
    naps = 0;
    EXPECT(ng_stop_wait(rd, wr, 1, SHARED, 150, nap, &end, &asked) == 0 && asked && end.magic == 0 && naps == 150);
    /* one read of the block refused (the first, which comes before the core's answer on the console): read again on the
     * next pass, the core's STOPPED is seen. Before, the wait ended there and the hook came out under a running core */
    reset();
    memcpy(mem + SHARED, &magic, 8);
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &running, 4);
    memcpy(mem + SHARED + offsetof(struct ng_shared, released), &released, 4);
    rd_fails = 1;
    naps = 0;
    EXPECT(ng_stop_wait(rd, wr, 1, SHARED, 150, nap, &end, &asked) == 1 && asked && end.state == NG_ST_STOPPED &&
           end.released == released && naps == 2 && writes == 1);
}

/* the probe's flip slot left UNKNOWN: the stub told to pass flips on before the slot is put back */
static void test_quiet(void)
{
    const uint32_t armed = NG_ST_ARMED;
    uint32_t state, stop;
    /* the state's write refused once, then in */
    reset();
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &armed, 4);
    wr_fails = 1;
    EXPECT(ng_stub_quiet(rd, wr, 1, SHARED) == 1);
    memcpy(&state, mem + SHARED + offsetof(struct ng_shared, state), 4);
    EXPECT(state == NG_ST_STOPPED);
    /* in, its read-back failed: read again, it is there */
    reset();
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &armed, 4);
    wr_fails = 1, wr_lands = 1;
    EXPECT(ng_stub_quiet(rd, wr, 1, SHARED) == 1 && writes == 1);
    /* the state never goes in (NG_SLOT_READS refusals): the stop asked in its place, which the stub honours when ARMED */
    reset();
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &armed, 4);
    wr_fails = NG_SLOT_READS;
    EXPECT(ng_stub_quiet(rd, wr, 1, SHARED) == 2);
    memcpy(&stop, mem + SHARED + offsetof(struct ng_shared, stop), 4);
    memcpy(&state, mem + SHARED + offsetof(struct ng_shared, state), 4);
    EXPECT(stop == 1 && state == NG_ST_ARMED);
    /* nothing goes in: said so (the old code wrote once and went on as if the stub were quiet) */
    reset();
    memcpy(mem + SHARED + offsetof(struct ng_shared, state), &armed, 4);
    wr_fails = -1;
    EXPECT(ng_stub_quiet(rd, wr, 1, SHARED) == 0 && writes == 2 * NG_SLOT_READS);
}

int main(void)
{
    test_slots();
    test_launch();
    test_send();
    test_stop();
    test_quiet();
    printf("%s undo_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
