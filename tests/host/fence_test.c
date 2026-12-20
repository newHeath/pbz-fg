/* fence_test.c - loader/fence.h: no write into a game that is on its way out; loader/access.h: reads and writes only
 * by the system's call, the raw way only into a stopped game that is alive, short copies seen, the counts.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <string.h>

#include "../../loader/access.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

static uint8_t mem[64];
static int is_gone, rd_fails, reads;

static int rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    (void)pid;
    reads++;
    if (rd_fails || at + n > sizeof mem)
        return -1;
    memcpy(buf, mem + at, n);
    return 0;
}

static int gone(pid_t pid)
{
    (void)pid;
    return is_gone;
}

/* --- loader/access.h against a stand-in game: 3 pages, the system's call and the raw way --- */
static uint8_t game[0x3000];
static int sys_in_fails, sys_out_fails, raw_fails, raw_out_fails, game_stopped, game_gone_now, proc_stale;
static size_t out_short = (size_t)-1, in_short = (size_t)-1; /* the system's call copies only this many bytes (and says 0) */
static int out_last_only; /* the system's call copies only the last byte: a copy with a hole, which no check sees */
static unsigned out_calls, in_calls, raw_calls, raw_out_calls;

static int sys_out(pid_t pid, intptr_t at, void *buf, size_t n)
{
    (void)pid;
    out_calls++;
    if (sys_out_fails || (size_t)at + n > sizeof game)
        return -1;
    if (out_last_only)
        ((uint8_t *)buf)[n - 1] = game[at + n - 1];
    else
        memcpy(buf, game + at, n < out_short ? n : out_short);
    return 0;
}

static int sys_in(pid_t pid, const void *buf, intptr_t at, size_t n)
{
    (void)pid;
    in_calls++;
    if (sys_in_fails || (size_t)at + n > sizeof game)
        return -1;
    memcpy(game + at, buf, n < in_short ? n : in_short);
    return 0;
}

static int raw_out(pid_t pid, intptr_t at, void *buf, size_t n)
{
    (void)pid;
    raw_out_calls++;
    if (raw_out_fails || (size_t)at + n > sizeof game)
        return -1;
    memcpy(buf, game + at, n);
    return 0;
}

static int raw_in(pid_t pid, const void *buf, intptr_t at, size_t n)
{
    (void)pid;
    raw_calls++;
    if (raw_fails || (size_t)at + n > sizeof game)
        return -1;
    memcpy(game + at, buf, n);
    return 0;
}

static int g_stopped(pid_t pid)
{
    (void)pid;
    return game_gone_now ? -1 : game_stopped;
}

static int g_gone(pid_t pid)
{
    (void)pid;
    return game_gone_now;
}

static int g_proc_ok(pid_t pid)
{
    (void)pid;
    return !proc_stale;
}

static const struct ng_access_os access_os = { sys_out, sys_in, raw_out, raw_in, g_stopped, g_gone, g_proc_ok };
static struct ng_access acc;

static int a_rd(pid_t pid, uint64_t at, void *buf, size_t n)
{
    return ng_access_rd(&acc, pid, at, buf, n);
}

static int a_wr(pid_t pid, uint64_t at, const void *buf, size_t n)
{
    return ng_access_wr(&acc, a_rd, pid, at, buf, n);
}

static void game_reset(void)
{
    for (size_t i = 0; i < sizeof game; i++)
        game[i] = (uint8_t)(i * 7 + 1);
    sys_in_fails = sys_out_fails = raw_fails = raw_out_fails = game_stopped = game_gone_now = out_last_only = proc_stale = 0;
    out_short = in_short = (size_t)-1;
    out_calls = in_calls = raw_calls = raw_out_calls = 0;
    acc = (struct ng_access){ .os = &access_os };
}

static void test_access(void)
{
    uint8_t buf[0x2000], src[0x2000];
    char line[512];

    /* a read across a page border: two calls, all of it */
    game_reset();
    EXPECT(a_rd(7, 0xff0, buf, 0x20) == 0 && !memcmp(buf, game + 0xff0, 0x20) && acc.reads == 1 && !acc.read_fails);
    EXPECT(out_calls == 2);

    /* a game byte that is the mark itself: read twice, and right */
    game_reset();
    game[0x10f] = NG_ACCESS_MARK;
    EXPECT(a_rd(7, 0x100, buf, 0x10) == 0 && buf[0xf] == NG_ACCESS_MARK && out_calls == 2 && !acc.read_short);
    game[0x10f] = (uint8_t)~NG_ACCESS_MARK; /* and its opposite: once */
    out_calls = 0;
    EXPECT(a_rd(7, 0x100, buf, 0x10) == 0 && buf[0xf] == (uint8_t)~NG_ACCESS_MARK && out_calls == 1);

    /* the system's call says 0 but copied nothing, or only a part (the 09:02 close: the rows read as zeros): a failure */
    game_reset();
    out_short = 0;
    memset(buf, 0, sizeof buf);
    EXPECT(a_rd(7, 0x100, buf, 0x40) == -1 && acc.read_fails == 1 && acc.read_short == 1);
    out_short = 0x20;
    EXPECT(a_rd(7, 0x100, buf, 0x40) == -1 && acc.read_fails == 2 && acc.read_short == 2);
    out_short = (size_t)-1;
    EXPECT(a_rd(7, 0x100, buf, 0x40) == 0 && acc.read_fails == 2);
    /* the call itself fails, the game runs: a failure, no raw read */
    sys_out_fails = 1;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && acc.read_fails == 3 && raw_out_calls == 0 && !acc.reads_raw);

    /* a failed read leaves the caller's buffer as it was: not the mark, not half of a copy (seen: a 4-byte 2 became
     * 0xa5000002, and a caller that used it wrote the menu rows) */
    {
        uint32_t v = 2;
        sys_out_fails = 1;
        EXPECT(a_rd(7, 0x100, &v, 4) == -1 && v == 2);
        sys_out_fails = 0, out_short = 2;
        EXPECT(a_rd(7, 0x100, &v, 4) == -1 && v == 2);
        out_short = 0;
        EXPECT(a_rd(7, 0x100, &v, 4) == -1 && v == 2);
        out_short = (size_t)-1;
        /* across a page border: the piece that failed is as it was, the one before holds what was read */
        uint8_t two[8];
        memset(two, 0x11, sizeof two);
        out_short = 3;
        EXPECT(a_rd(7, 0xffe, two, 8) == -1 && !memcmp(two, game + 0xffe, 2) && two[2] == 0x11 && two[4] == 0x11 &&
               two[7] == 0x11);
        out_short = (size_t)-1;
    }

    /* the raw read: only for a game held stopped, alive, whose proc in the SDK's cache is the system's */
    game_reset();
    sys_out_fails = 1, game_stopped = 1;
    memset(buf, 0, 0x20);
    EXPECT(a_rd(7, 0xff0, buf, 0x20) == 0 && !memcmp(buf, game + 0xff0, 0x20) && acc.reads_raw == 2 && !acc.read_fails);
    proc_stale = 1, raw_out_calls = 0;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && raw_out_calls == 0 && acc.read_fails == 1);
    proc_stale = 0, game_gone_now = 1;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && raw_out_calls == 0 && acc.read_fails == 2);
    game_gone_now = 0, game_stopped = 0;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && raw_out_calls == 0 && acc.read_fails == 3);
    /* a raw read that copies short is a failure too */
    game_stopped = 1, raw_out_fails = 1;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && raw_out_calls == 1 && acc.read_fails == 4 && acc.reads_raw == 2);
    /* the system's call works again: no raw read */
    sys_out_fails = 0, raw_out_fails = 0, raw_out_calls = 0;
    EXPECT(a_rd(7, 0x100, buf, 8) == 0 && raw_out_calls == 0 && acc.reads_raw == 2);
    /* the system's call says 0 but copies short, the game held stopped: no raw read (the SDK's raw call would only
     * repeat the system's call: crt1.o kernel_proc_copyout), a failure, short counted once */
    out_short = 2;
    EXPECT(a_rd(7, 0x100, buf, 8) == -1 && raw_out_calls == 0 && acc.reads_raw == 2 && acc.read_fails == 5 &&
           acc.read_short == 1);
    out_short = (size_t)-1;

    /* a write: the system's call, read back */
    game_reset();
    for (size_t i = 0; i < sizeof src; i++)
        src[i] = (uint8_t)(i * 13 + 5);
    EXPECT(a_wr(7, 0x800, src, 0x1000) == 0 && !memcmp(game + 0x800, src, 0x1000) && acc.writes_system == 2 &&
           !acc.writes_raw && raw_calls == 0);

    /* the system's call refuses (a page of the game's code), the game runs: no raw way, the write fails */
    game_reset();
    sys_in_fails = 1;
    EXPECT(a_wr(7, 0x100, src, 8) == -1 && raw_calls == 0 && acc.raw_refused == 1 && acc.write_fails == 1);
    EXPECT(memcmp(game + 0x100, src, 8) != 0);
    /* held stopped and alive: the raw way, read back */
    game_stopped = 1;
    EXPECT(a_wr(7, 0x100, src, 8) == 0 && raw_calls == 1 && acc.writes_raw == 1 && !memcmp(game + 0x100, src, 8));
    /* stopped but gone (on its way out): no raw way */
    game_reset();
    sys_in_fails = 1, game_stopped = 1, game_gone_now = 1;
    EXPECT(a_wr(7, 0x100, src, 8) == -1 && raw_calls == 0 && acc.raw_refused == 1);
    /* stopped and alive, but the SDK's proc for the pid is another process's: no raw way */
    game_reset();
    sys_in_fails = 1, game_stopped = 1, proc_stale = 1;
    EXPECT(a_wr(7, 0x100, src, 8) == -1 && raw_calls == 0 && acc.raw_refused == 1 && memcmp(game + 0x100, src, 8) != 0);

    /* the system's call says 0 but wrote nothing, and the read-back copies nothing either: not taken as written (the
     * read-back's buffer starts as the opposite of what was written) */
    game_reset();
    in_short = 0, out_short = 0;
    EXPECT(a_wr(7, 0x200, src, 0x10) == -1 && acc.write_fails == 1 && !acc.writes_system);
    /* the read-back copies all but the last byte: refused too */
    in_short = 0, out_short = 0xf;
    EXPECT(a_wr(7, 0x200, src, 0x10) == -1 && acc.write_fails == 2);
    /* nothing written, the read-back copies all of it: it sees the old bytes */
    in_short = 0, out_short = (size_t)-1;
    EXPECT(a_wr(7, 0x200, src, 0x10) == -1 && acc.write_fails == 3);
    /* nothing written, the game's last byte happens to be the one written, and the read-back copies only that byte: the
     * other bytes hold the opposite of what was written, so it does not compare equal (the buffer is not left as it
     * was, which could be anything) */
    game[0x20f] = src[0xf];
    out_last_only = 1;
    EXPECT(a_wr(7, 0x200, src, 0x10) == -1 && acc.write_fails == 4);
    out_last_only = 0;
    /* the same game stopped: still no raw way. The system's call said 0, and the SDK's raw call would only call it
     * again and say 0 too (crt1.o kernel_proc_copyin): the raw way is for an error of the system's call only */
    game_stopped = 1, raw_calls = 0;
    EXPECT(a_wr(7, 0x200, src, 0x10) == -1 && raw_calls == 0 && !acc.writes_raw && !acc.raw_refused &&
           acc.write_fails == 5);
    /* stopped, and the system's call gives an error: the raw way puts it in */
    in_short = (size_t)-1, sys_in_fails = 1;
    EXPECT(a_wr(7, 0x200, src, 0x10) == 0 && raw_calls == 1 && acc.writes_raw == 1 && !memcmp(game + 0x200, src, 0x10));

    /* fenced: the fence's word gone, nothing more is written by either way */
    game_reset();
    const uint64_t magic = 0x32484e55414c474eull;
    memcpy(game + 0x2000, &magic, 8);
    ng_fence_set(&acc.fence, 7, 0x2000, magic);
    EXPECT(a_wr(7, 0x100, src, 8) == 0 && acc.fence.checked == 1);
    /* the word cannot be read once (the system's call failed): that write is refused, the fence is not lost */
    sys_out_fails = 1, in_calls = 0;
    EXPECT(a_wr(7, 0x100, src, 8) == -1 && in_calls == 0 && !acc.fence.lost && acc.fence.unread == 1);
    sys_out_fails = 0;
    EXPECT(a_wr(7, 0x100, src, 8) == 0 && !acc.fence.lost && acc.fence.refused == 1);
    memset(game + 0x2000, 0, 8);
    game_stopped = 1;
    in_calls = raw_calls = 0;
    EXPECT(a_wr(7, 0x100, src, 8) == -1 && in_calls == 0 && raw_calls == 0 && acc.fence.lost && acc.fence.refused == 2);

    /* the status line */
    EXPECT(ng_access_status(line, sizeof line, &acc, 2) > 0 && strstr(line, "game_access=reads ") &&
           strstr(line, "pieces read by the raw path 0") && strstr(line, "writes by the system's call 2, writes by the raw path 0") &&
           strstr(line, "refused by the fence 2 (word unread 1)") &&
           strstr(line, "ticks cut short 2\n"));
    EXPECT(ng_access_status(line, 16, &acc, 0) == 0);

    /* the core's memory for the map entry change: only the range the loader asked for (image 0x400000..0x1400000,
     * shared block 0x1200000..0x1210000, 0x3e0000 bytes asked, aligned to 0x20000) */
    const uint64_t want = 0x3e0000, al = 0x20000;
#define REGION_OK(at, n) ng_access_region_ok(at, n, want, al, 0x400000, 0x1400000, 0x1200000, 0x1210000)
    EXPECT(REGION_OK(0x200000000ull, want) && REGION_OK(0x1400000, want) && REGION_OK(0x400000 - want, want));
    EXPECT(!REGION_OK(0, want) && !REGION_OK(0x200000000ull, want + 0x20000) && !REGION_OK(0x200000000ull, 0));
    EXPECT(!REGION_OK(0x200004000ull, want) && !REGION_OK(0x400000 - want + 0x20000, want) && !REGION_OK(0x1200000, want));
    EXPECT(!REGION_OK(0x13e0000, want) && !REGION_OK(0xfffffffffffe0000ull, want));
    EXPECT(ng_access_region_ok(0x1300000, 0x20000, 0x20000, al, 0x400000, 0x1000000, 0x1200000, 0x1210000) &&
           !ng_access_region_ok(0x1200000, 0x20000, 0x20000, al, 0x400000, 0x1000000, 0x1200000, 0x1210000) &&
           !ng_access_region_ok(0x11e0000, 0x40000, 0x40000, al, 0x400000, 0x1000000, 0x1200000, 0x1210000));
#undef REGION_OK
}

int main(void)
{
    const uint64_t magic = 0x32484e55414c474eull;
    struct ng_fence f;
    char line[256];

    /* no fence: every write goes, nothing is read, no status line */
    ng_fence_clear(&f);
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 1 && reads == 0 && ng_fence_status(line, sizeof line, &f) == 0);

    /* fenced and alive: the word is read each time */
    memcpy(mem + 16, &magic, 8);
    ng_fence_set(&f, 7, 16, magic);
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 1 && ng_fence_ok(&f, 7, rd, gone) == 1 && reads == 2 && f.checked == 2 && !f.refused);
    /* another process (the next game before its fence is set) is not this fence's */
    EXPECT(ng_fence_ok(&f, 8, rd, gone) == 1 && reads == 2);

    /* the game is closing: its memory reads as zeros while the system still lists it. Refused, and for good */
    memset(mem, 0, sizeof mem);
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && f.lost == 1 && f.refused == 1);
    memcpy(mem + 16, &magic, 8); /* whatever shows there later */
    reads = 0;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && reads == 0 && f.refused == 2);
    EXPECT(ng_fence_status(line, sizeof line, &f) > 0 && strstr(line, "2 refused") && strstr(line, "taken as ended"));

    /* the system says gone: refused without trusting the word */
    ng_fence_set(&f, 7, 16, magic);
    is_gone = 1;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && f.lost);
    is_gone = 0;

    /* the word cannot be read: that write is refused, but the fence is not lost (one failed read of the debugger call
     * is no proof that the game ended); the next write asks again, and goes when the word reads right */
    ng_fence_set(&f, 7, 16, magic);
    rd_fails = 1;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && !f.lost && f.unread == 1 && f.refused == 1);
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && !f.lost && f.unread == 2 && f.refused == 2);
    rd_fails = 0;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 1 && !f.lost && f.refused == 2);
    EXPECT(ng_fence_status(line, sizeof line, &f) > 0 && strstr(line, "2 refused (2 with the word unread)") &&
           !strstr(line, "ended"));
    /* unread, then the system says gone: lost */
    rd_fails = 1;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && !f.lost);
    is_gone = 1;
    EXPECT(ng_fence_ok(&f, 7, rd, gone) == 0 && f.lost);
    is_gone = 0, rd_fails = 0;

    /* a new game: the fence starts afresh */
    ng_fence_clear(&f);
    ng_fence_set(&f, 9, 16, magic);
    EXPECT(ng_fence_ok(&f, 9, rd, gone) == 1 && !f.lost && ng_fence_status(line, sizeof line, &f) > 0 && !strstr(line, "ended"));

    /* a line that does not fit gives 0 */
    EXPECT(ng_fence_status(line, 8, &f) == 0);

    test_access();
    if (fails)
        return 1;
    printf("ok fence_test\n");
    return 0;
}
