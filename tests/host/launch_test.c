/* launch_test.c - the registration blob (core/regstub.c) against a stand-in system.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The blob's bytes run from a page that can be executed but not read, as in the game.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../../common/ng_launch.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

struct record {
    uint64_t data, meta, r0, r1;
};
typedef uint64_t (*reg_entry)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static int allocs, maps, unmaps, releases, refuse_alloc_at, refuse_map_at, refuse_big;
static int64_t held; /* bytes of direct memory out */
static struct record seen[16];
static int seen_count, reg_calls;
static uint64_t seen_args[4];

static int32_t fake_alloc(int64_t lo, int64_t hi, uint64_t bytes, uint64_t align, int32_t type, int64_t *phys)
{
    (void)lo;
    if (hi != 0x380000000ll || align != 0x20000 || type != 12)
        return -9;
    if (++allocs == refuse_alloc_at)
        return (int32_t)0x80020023;
    held += (int64_t)bytes;
    *phys = 0x100000000ll * allocs;
    return 0;
}
static int32_t fake_map(void **at, uint64_t bytes, int32_t prot, int32_t flags, int64_t phys, uint64_t align)
{
    (void)flags, (void)phys;
    if (prot != 0x33 || align != 0x20000)
        return -9;
    if (++maps == refuse_map_at)
        return (int32_t)0x80020016;
    *at = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return 0;
}
static int32_t fake_munmap(void *at, uint64_t bytes)
{
    unmaps++;
    return munmap(at, bytes);
}
static int32_t fake_release(int64_t phys, uint64_t bytes)
{
    (void)phys;
    releases++;
    held -= (int64_t)bytes;
    return 0;
}
static int32_t fake_register(int32_t handle, int32_t set, int32_t start, void *buffers, int32_t count, void *attr,
                             int32_t a7, void *a8)
{
    reg_calls++;
    seen_args[0] = (uint64_t)handle, seen_args[1] = (uint64_t)set, seen_args[2] = (uint64_t)start;
    seen_args[3] = (uint64_t)a7 + (uint64_t)(uintptr_t)a8 + (uint64_t)(uintptr_t)attr;
    seen_count = count;
    memcpy(seen, buffers, sizeof(struct record) * (size_t)(count > 16 ? 16 : count));
    if (refuse_big && count > 2)
        return (int32_t)0x8029000a;
    return 0;
}

static int output_calls, output_offered = 1, output_reg_calls = -1; /* reg_calls when 120 Hz was requested */
static int output_refuse; /* 1 = the request is refused */
static int32_t fake_supported(int32_t handle, uint32_t request, const void *a, const void *b, const void *c)
{
    (void)a, (void)b, (void)c;
    output_calls++;
    return handle == 7 && request == NG_OUTPUT_120HZ ? output_offered : -1;
}
static int32_t fake_configure(int32_t handle, uint32_t request, const void *a, const void *b, const void *c)
{
    (void)a, (void)b, (void)c;
    output_calls++;
    output_reg_calls = reg_calls;
    if (output_refuse)
        return (int32_t)0x8029000b;
    return handle == 7 && request == NG_OUTPUT_120HZ ? 0 : -1;
}

static struct ng_launch *l;
static reg_entry entry;

static void start(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        exit(2);
    uint8_t blob[4096];
    const size_t n = fread(blob, 1, sizeof blob, f);
    fclose(f);
    l = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    l->magic = NG_LAUNCH_MAGIC;
    l->fn_register = (uint64_t)(uintptr_t)fake_register;
    l->fn_alloc_direct = (uint64_t)(uintptr_t)fake_alloc;
    l->fn_map_direct = (uint64_t)(uintptr_t)fake_map;
    l->fn_munmap = (uint64_t)(uintptr_t)fake_munmap;
    l->fn_release_direct = (uint64_t)(uintptr_t)fake_release;
    l->direct_end = 0x380000000ull;
    l->block_bytes = 33423360;
    l->blocks_want = 4;
    l->display_want = 2;
    uint8_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(code, blob, n);
    const uint64_t placeholder = NG_REGSTUB_PLACEHOLDER, address = (uint64_t)(uintptr_t)l;
    uint8_t *at = memmem(code, n, &placeholder, 8);
    EXPECT(at != NULL);
    if (at)
        memcpy(at, &address, 8);
    mprotect(code, 4096, PROT_EXEC);
    entry = (reg_entry)(uintptr_t)code;
    allocs = maps = unmaps = releases = reg_calls = 0;
    held = 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: launch_test <regstub.bin>\n");
        return 2;
    }
    struct record game[2] = { { 0x1111000, 1, 2, 3 }, { 0x2222000, 4, 5, 6 } };
    uint64_t attr[8] = { 10, 11, 12, 13, 14, 15, 16, 17 };

    /* 1. the usual start: four blocks taken, two of them appended to the game's two */
    start(argv[1]);
    uint64_t rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && reg_calls == 1 && seen_count == 4 && seen_args[0] == 7);
    EXPECT(l->blocks == 4 && l->expanded == 1 && l->first_index == 2 && l->game_count == 2 && l->calls == 1);
    EXPECT(held == 4 * 33423360ll && allocs == 4 && maps == 4);
    EXPECT(!memcmp(&seen[0], &game[0], sizeof game) && seen[2].data == l->block_at[0] && seen[3].data == l->block_at[1]);
    EXPECT(seen[2].meta == 1 && seen[2].r0 == 2 && seen[3].r1 == 3 && l->block_at[2] && l->block_at[3]);
    EXPECT(l->game_buffer[0] == 0x1111000 && l->game_buffer[1] == 0x2222000 && l->game_buffer[2] == 0);
    EXPECT(l->attribute[0] == 10 && l->attribute[7] == 17);
    EXPECT(l->menu_taken == 0 && l->menu_at == 0); /* no menu block asked for: none taken */
    /* the game registers the same buffers again, with a new first one: NG's ride again, nothing new is taken */
    game[0].data = 0x3333000;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 4 && allocs == 4 && l->expand_calls == 2 && l->game_buffer[0] == 0x3333000);
    /* another set of buffers on the same handle goes through unchanged, and NG stands down: the buffers it rode on
     * may be gone (show() skips while expanded is 0) */
    rc = entry(7, 1, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 2 && l->expanded == 0 && seen_args[1] == 1 && l->game_buffer[0] == 0 && l->game_buffer[1] == 0);
    /* the old set again: NG's ride again */
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 4 && l->expanded == 1 && l->expand_calls == 3 && l->game_buffer[0] == 0x3333000);
    /* another start index, then another count: the same */
    rc = entry(7, 0, 1, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 2 && l->expanded == 0 && l->game_buffer[0] == 0 && l->expand_calls == 3);
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(l->expanded == 1 && l->game_buffer[1] == 0x2222000);
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 1, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 1 && l->expanded == 0 && l->game_buffer[0] == 0 && l->game_buffer[1] == 0);
    /* another handle (another output) is left alone */
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    rc = entry(8, 1, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 2 && l->expanded == 1 && l->game_buffer[0] == 0x3333000);

    /* 2. the third block is refused: none is kept, the game's call goes unchanged */
    start(argv[1]);
    refuse_alloc_at = 3;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 2 && l->blocks == 0 && l->expanded == 0 && held == 0);
    EXPECT(l->take_rc == (int32_t)0x80020023 && unmaps == 2 && releases == 2 && l->block_at[0] == 0);
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(allocs == 3 && seen_count == 2); /* asked once per game, not again */
    refuse_alloc_at = 0;

    /* 3. a block that cannot be mapped goes back too */
    start(argv[1]);
    refuse_map_at = 2;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 2 && l->blocks == 0 && held == 0 && l->take_rc == (int32_t)0x80020016);
    refuse_map_at = 0;

    /* 4. the system refuses the larger registration: the game's own goes through, the memory stays NG's */
    start(argv[1]);
    refuse_big = 1;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && reg_calls == 2 && seen_count == 2 && l->expanded == 0 && l->fallback == 1 && l->blocks == 4);
    EXPECT(l->expand_rc == (int32_t)0x8029000a);
    refuse_big = 0;

    /* 5. more game buffers than NG can copy: left alone */
    start(argv[1]);
    struct record many[9] = { { 0 } };
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)many, 9, (uint64_t)(uintptr_t)attr, 5, 0);
    EXPECT(rc == 0 && seen_count == 9 && l->expanded == 0 && l->blocks == 4);

    /* 6. six blocks: four of them appended (blocks 0, 1, 4, 5), and 120 Hz asked for once, before the registration */
    start(argv[1]);
    l->blocks_want = 6, l->display_want = 4;
    l->fn_output_supported = (uint64_t)(uintptr_t)fake_supported;
    l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure;
    l->hz_want = 1;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 6 && l->blocks == 6 && l->expanded == 1 && l->first_index == 2);
    EXPECT(seen[2].data == l->block_at[0] && seen[3].data == l->block_at[1] && seen[4].data == l->block_at[4] &&
           seen[5].data == l->block_at[5]);
    EXPECT(output_calls == 2 && output_reg_calls == 0 && l->hz_asked == 2 && l->hz_supported == 1 && l->hz_rc == 0);
    EXPECT(ng_launch_120hz(l) == 1 && ng_mode_run(1, l) == 1 && ng_mode_run(2, l) == 2);
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && output_calls == 2 && l->expand_calls == 2);
    /* a screen without 120 Hz: asked, not requested; a 120 Hz mode runs as 30 to 60 */
    start(argv[1]);
    l->blocks_want = 6, l->display_want = 4;
    l->fn_output_supported = (uint64_t)(uintptr_t)fake_supported;
    l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure;
    l->hz_want = 1;
    output_offered = 0, output_calls = 0;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && output_calls == 1 && l->hz_supported == 0 && l->hz_rc == -1 && l->expanded == 1 && l->hz_asked == 2);
    EXPECT(ng_launch_120hz(l) == 0 && ng_mode_run(1, l) == 0 && ng_mode_run(2, l) == 0 && ng_mode_run(3, l) == 3 &&
           ng_mode_run(0, l) == 0);
    /* the system's refusal (an error code) counts as none */
    start(argv[1]);
    l->fn_output_supported = (uint64_t)(uintptr_t)fake_supported;
    l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure;
    l->hz_want = 1;
    output_offered = (int32_t)0x80290001, output_calls = 0;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && output_calls == 1 && l->hz_asked == 2 && ng_mode_run(1, l) == 0);
    /* offered, but the request refused: 30 to 60 */
    start(argv[1]);
    l->fn_output_supported = (uint64_t)(uintptr_t)fake_supported;
    l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure;
    l->hz_want = 1;
    output_offered = 1, output_calls = 0, output_refuse = 1;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && output_calls == 2 && l->hz_supported == 1 && l->hz_rc == (int32_t)0x8029000b &&
           ng_launch_120hz(l) == 0 && ng_mode_run(1, l) == 0);
    output_refuse = 0;
    /* the question at every start, the request only with hz_want 1: a 30 to 60 start (0) and a start made for 30 to 60
     * because the screen had no 120 Hz last time (2) learn the screen and change nothing */
    for (uint32_t want = 0; want <= 2; want += 2) {
        start(argv[1]);
        l->fn_output_supported = (uint64_t)(uintptr_t)fake_supported;
        l->fn_configure_output = (uint64_t)(uintptr_t)fake_configure;
        l->hz_want = want;
        output_offered = 1, output_calls = 0, output_reg_calls = -1;
        rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
        EXPECT(rc == 0 && output_calls == 1 && output_reg_calls == -1 && l->hz_asked == 2 && l->hz_supported == 1 &&
               l->hz_rc == -1 && l->expanded == 1);
        EXPECT(ng_launch_120hz(l) == (want == 2 ? 0 : -1) && ng_mode_run(1, l) == (want == 2 ? 0 : 1));
    }
    /* no answer: the system's functions not found. Nothing asked, nothing known, the mode as set */
    start(argv[1]);
    l->hz_want = 1;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && l->hz_asked == 0 && ng_launch_120hz(l) == -1 && ng_mode_run(1, l) == 1);
    EXPECT(ng_launch_120hz(NULL) == -1 && ng_mode_run(2, NULL) == 2);
    /* the start's mode from what the screen was at the last start */
    EXPECT(ng_mode_launch(1, 0) == 0 && ng_mode_launch(2, 0) == 0 && ng_mode_launch(1, 1) == 1 &&
           ng_mode_launch(1, NG_SCREEN_UNKNOWN) == 1 && ng_mode_launch(3, 0) == 3 && ng_mode_launch(0, 1) == 0);

    /* the display as the core measured it (ng_display_120hz): 115 to 125 Hz is 120 Hz, a frame of 10 ms or more is not,
     * between and not measured are neither */
    {
        const uint64_t hz = 1600000000ull; /* ticks a second */
        EXPECT(ng_display_120hz(hz * 1000 / 119880, hz) == 1 && ng_display_120hz(hz / 60, hz) == 0 &&
               ng_display_120hz(hz * 20873 / 1000000, hz) == 0 && ng_display_120hz(hz / 100, hz) == 0 &&
               ng_display_120hz(hz / 101, hz) == -1 && ng_display_120hz(hz / 126, hz) == -1 &&
               ng_display_120hz(0, hz) == -1 && ng_display_120hz(hz / 120, 0) == -1);
        /* 40 to 120's second added frame (ng_display_adds_two, core/show.c and status.txt added_why=): a display frame
         * under 10 ms only; 10 ms exactly, 60 Hz and a VRR screen's idle rate give one; nothing known gives one */
        {
            static const uint64_t vb_ns[] = { 0, 1, 8342000, 9999999, 10000000, 16683000, 20873000 };
            static const uint64_t tsc[] = { 0, 1000000000ull };
            for (unsigned i = 0; i < sizeof vb_ns / sizeof vb_ns[0]; i++)
                for (unsigned j = 0; j < 2; j++)
                    EXPECT(ng_display_adds_two(vb_ns[i], tsc[j]) ==
                           (tsc[j] && vb_ns[i] && vb_ns[i] * 100 < tsc[j])); /* core/show.c's test before */
            EXPECT(ng_display_adds_two(8342000, 1000000000ull) && ng_display_adds_two(9999999, 1000000000ull) &&
                   !ng_display_adds_two(10000000, 1000000000ull) && !ng_display_adds_two(16683000, 1000000000ull) &&
                   !ng_display_adds_two(20873000, 1000000000ull) && !ng_display_adds_two(0, 1000000000ull) &&
                   !ng_display_adds_two(8342000, 0) && ng_display_adds_two(hz * 1000 / 119880, hz));
        }
        /* the mode a start runs by everything known (ng_mode_run_at). 1 = 120 Hz measured, 0 = not, -1 = not yet */
        struct ng_launch a;
        memset(&a, 0, sizeof a);
        a.magic = NG_LAUNCH_MAGIC, a.hz_want = 1, a.hz_asked = 2;
        /* granted: the mode as set, whatever the measure (as before) */
        a.hz_supported = 1, a.hz_rc = 0;
        EXPECT(ng_mode_run_at(1, &a, 0, 0, 1) == 1 && ng_mode_run_at(1, &a, -1, 0, 1) == 1 && ng_mode_run_at(2, &a, 1, 0, 1) == 2);
        /* refused, or none offered: 30 to 60; with force_120hz=1 not when the display measures 120 Hz and the frame limit
         * stayed lifted (ps5-mvfg decides by the measure); with 0 as before, whatever the measure */
        a.hz_rc = (int32_t)0x8029000b;
        EXPECT(ng_mode_run_at(1, &a, 0, 0, 1) == 0 && ng_mode_run_at(1, &a, -1, 0, 1) == 0 &&
               ng_mode_run_at(1, &a, 1, 0, 1) == 0 && ng_mode_run_at(1, &a, 1, 1, 0) == 0 &&
               ng_mode_run_at(1, &a, 1, 1, 1) == 1 && ng_mode_run_at(1, &a, 0, 1, 1) == 0 && ng_mode_run_at(1, &a, -1, 1, 1) == 0);
        /* the measure a "no" may be overruled by (ng_display_120hz_sure): both waits answered and each 120 Hz alone. One
         * wait refused and back at once beside one full 60 Hz frame averages 8.34 ms: not taken, the start stays 30 to 60 */
        {
            const uint64_t w120 = hz * 1000 / 119880, w60 = hz * 1000 / 59940, avg = (0 + w60) / 2;
            EXPECT(ng_display_120hz(avg, hz) == 1 && ng_display_120hz_sure(avg, 0, w60, 0, hz) == -1 &&
                   ng_display_120hz_sure(avg, 0, w60, (int32_t)0x80290001, hz) == -1 &&
                   ng_display_120hz_sure(w120, w120, w120, (int32_t)0x80290001, hz) == -1 &&
                   ng_display_120hz_sure(w120, w120 - hz / 20000, w120 + hz / 20000, 0, hz) == 1 &&
                   ng_display_120hz_sure(w60, w60, w60, 0, hz) == 0 && ng_display_120hz_sure(w60, 0, w60, 5, hz) == 0 &&
                   ng_display_120hz_sure(0, 0, 0, 0, hz) == -1);
            EXPECT(ng_mode_run_at(1, &a, ng_display_120hz_sure(avg, 0, w60, 0, hz), 1, 1) == 0 &&
                   ng_mode_run_at(1, &a, ng_display_120hz_sure(w120, w120, w120, 0, hz), 1, 1) == 1);
        }
        a.hz_supported = 0, a.hz_rc = -1;
        EXPECT(ng_mode_run_at(1, &a, 0, 0, 1) == 0 && ng_mode_run_at(2, &a, 1, 1, 1) == 2 && ng_mode_run_at(2, &a, 1, 0, 1) == 0 &&
               ng_mode_run_at(3, &a, 0, 0, 1) == 3 && ng_mode_run_at(0, &a, 1, 2, 1) == 0);
        /* forced (force_120hz=2): the mode as set, except a start made for 30 to 60 (hz_want 2: frame limit not lifted) and
         * a start whose frame limit the loader put back (limit_back: the game held at 1/N, so 30 to 60 whatever the switch) */
        EXPECT(ng_mode_run_at(1, &a, 0, 2, 1) == 1 && ng_mode_run_at(1, &a, 0, 2, 0) == 0 && ng_mode_run_at(1, &a, 1, 2, 0) == 0);
        /* the measure waits (ng_mode_run_waits): a "no" at a start made for the mode, the frame limit lifted, force 1 (with 0
         * and 2 the measure changes nothing of a "no": nothing waits, as before) */
        EXPECT(ng_mode_run_waits(1, &a, 1, 1) && ng_mode_run_waits(2, &a, 1, 1) && !ng_mode_run_waits(1, &a, 0, 1) &&
               !ng_mode_run_waits(1, &a, 2, 1) && !ng_mode_run_waits(1, &a, 1, 0) && !ng_mode_run_waits(0, &a, 1, 1) &&
               !ng_mode_run_waits(1, NULL, 1, 1));
        a.hz_want = 2;
        EXPECT(ng_mode_run_at(1, &a, 1, 2, 1) == 0 && ng_mode_run_at(2, &a, 1, 1, 1) == 0 && !ng_mode_run_waits(1, &a, 1, 1));
        /* no answer: the measure, as before (a frame of 10 ms or more: 30 to 60); forced: as set */
        a.hz_want = 1, a.hz_asked = 0;
        EXPECT(ng_mode_run_at(1, &a, 0, 0, 1) == 0 && ng_mode_run_at(1, &a, -1, 0, 1) == 1 && ng_mode_run_at(1, &a, 1, 0, 1) == 1 &&
               ng_mode_run_at(1, &a, 0, 1, 1) == 0 && ng_mode_run_at(1, &a, 0, 2, 1) == 1 && ng_mode_run_at(1, NULL, 0, 0, 1) == 0 &&
               ng_mode_run_at(1, NULL, 0, 2, 1) == 1 && !ng_mode_run_waits(1, &a, 1, 1));
        /* today's ng_mode_run with the measure not in: the same answers */
        a.hz_asked = 2, a.hz_supported = 1, a.hz_rc = 0;
        EXPECT(ng_mode_run_at(1, &a, -1, 0, 1) == ng_mode_run(1, &a) && !ng_mode_run_waits(1, &a, 1, 1));
        a.hz_rc = 5;
        EXPECT(ng_mode_run_at(1, &a, -1, 0, 1) == ng_mode_run(1, &a));
        /* the display the core runs on at the measure (ng_display_taken): the measure, or 119.88 Hz with force_120hz=2
         * when the measure says no. Never with 0 where both waits are the measure, nor with 1 but by the VRR rule (below:
         * both waits at a VRR screen's lowest rate, 20.873 ms, are its second shape), for a 120 Hz measure, a measure
         * between, or a start that runs no 120 Hz mode */
        const uint64_t idle = hz * 20873 / 1000000, at120 = hz * 1000 / 119880, at60 = hz * 1000 / 59940;
        const uint64_t slow11 = hz * 11 / 1000; /* a slow wait of no known shape */
        a.hz_rc = 0;
        EXPECT(ng_display_taken(idle, idle, idle, 0, hz, &a, 1, 0) == idle &&
               ng_display_taken(idle, idle, idle, 0, hz, &a, 1, 1) == at120 &&
               ng_display_taken(slow11, slow11, slow11, 0, hz, &a, 1, 1) == slow11 &&
               ng_display_taken(at60, at60, at60, 0, hz, &a, 1, 1) == at60 &&
               ng_display_taken(at60, at60, at60, 0, hz, &a, 1, 2) == at120 &&
               ng_display_taken(idle, idle, idle, 0, hz, &a, 2, 2) == at120 &&
               ng_display_taken(at120, at120, at120, 0, hz, &a, 1, 2) == at120 &&
               ng_display_taken(hz / 101, hz / 101, hz / 101, 0, hz, &a, 1, 2) == hz / 101 &&
               ng_display_taken(idle, idle, idle, 0, hz, &a, 0, 2) == idle &&
               ng_display_taken(idle, idle, idle, 0, hz, &a, 3, 2) == idle);
        /* the flip check (ng_display_check, force_120hz=1): only when the system granted 120 Hz, the start runs a 120 Hz
         * mode and the bare vblanks came 10 ms or more apart in no shape the VRR rule takes: an output at 60 Hz (16.68
         * ms) or waits of 11 ms; never with 0 or 2, a 120 Hz measure or a refusal, nor where both waits are a VRR
         * screen's lowest rate (20.873 ms: the VRR rule, no check) */
        /* the measure taken again (ng_display_again): a start the VRR rule could take (force_120hz=1, a 120 Hz mode, 120
         * Hz granted) whose two answered waits it did not take. A base PS5's start of 2026-12-19, 20.375 and 20.863 ms
         * on a screen with VRR: not taken by either shape, so measured again; and so two 120 Hz frames (an output at a
         * fixed 120 Hz, or a screen with VRR whose waits each ended at a flip), two 60 Hz frames, 50 Hz. Not again: waits
         * the rule takes (both shapes); a wait refused; force_120hz 0 or 2; a mode that asks no 120 Hz; a "no" or no
         * answer from the system; no launch block; no clock */
        {
            const uint64_t s0 = hz * 20375 / 1000000, s1 = hz * 20863 / 1000000;
            const uint64_t w8 = hz * 8319 / 1000000, w20 = hz * 20884 / 1000000;
            EXPECT(!ng_display_vrr(s0, s1, 0, hz, &a, 1, 1) && !ng_display_waits_idle(s0, s1, 0, hz) &&
                   !ng_display_waits_vrr(s0, s1, 0, hz) && ng_display_again(s0, s1, 0, hz, &a, 1, 1) &&
                   ng_display_again(s0, s1, 0, hz, &a, 2, 1) && ng_display_again(s1, s0, 0, hz, &a, 1, 1) &&
                   ng_display_again(at120, at120, 0, hz, &a, 1, 1) && ng_display_again(at60, at60, 0, hz, &a, 1, 1) &&
                   ng_display_again(hz / 50, hz / 50, 0, hz, &a, 1, 1));
            EXPECT(!ng_display_again(w8, w20, 0, hz, &a, 1, 1) && !ng_display_again(w20, w8, 0, hz, &a, 1, 1) &&
                   !ng_display_again(s1, w20, 0, hz, &a, 1, 1) && !ng_display_again(s0, s1, (int32_t)0x80290001, hz, &a, 1, 1) &&
                   !ng_display_again(s0, s1, 0, hz, &a, 1, 0) && !ng_display_again(s0, s1, 0, hz, &a, 1, 2) &&
                   !ng_display_again(s0, s1, 0, hz, &a, 0, 1) && !ng_display_again(s0, s1, 0, hz, &a, 3, 1) &&
                   !ng_display_again(s0, s1, 0, hz, NULL, 1, 1) && !ng_display_again(s0, s1, 0, 0, &a, 1, 1));
            a.hz_rc = (int32_t)0x8029000b;
            EXPECT(!ng_display_again(s0, s1, 0, hz, &a, 1, 1));
            a.hz_asked = 0;
            EXPECT(!ng_display_again(s0, s1, 0, hz, &a, 1, 1));
            a.hz_asked = 2, a.hz_rc = 0;
            EXPECT(ng_display_again(s0, s1, 0, hz, &a, 1, 1) && NG_VRR_MEASURES == 3);
        }
        EXPECT(ng_display_check(slow11, slow11, slow11, 0, hz, &a, 1, 1) && ng_display_check(at60, at60, at60, 0, hz, &a, 1, 1) &&
               ng_display_check(slow11, slow11, slow11, 0, hz, &a, 2, 1) && !ng_display_check(slow11, slow11, slow11, 0, hz, &a, 1, 0) &&
               !ng_display_check(slow11, slow11, slow11, 0, hz, &a, 1, 2) && !ng_display_check(at120, at120, at120, 0, hz, &a, 1, 1) &&
               !ng_display_check(hz / 101, hz / 101, hz / 101, 0, hz, &a, 1, 1) &&
               !ng_display_check(slow11, slow11, slow11, 0, hz, &a, 0, 1) && !ng_display_check(slow11, slow11, slow11, 0, hz, &a, 3, 1) &&
               !ng_display_check(slow11, slow11, slow11, 0, hz, NULL, 1, 1) && !ng_display_check(idle, idle, idle, 0, hz, &a, 1, 1) &&
               !ng_display_check(idle, idle, idle, 0, hz, &a, 2, 1));
        /* the VRR rule (ng_display_vrr, force_120hz=1): the console's case, a PS5 Pro with VRR on and 120 Hz granted, the
         * waits 8.319 and 20.884 ms (their mean 14.60 ms gave 40 to 120 one added frame): the core runs on 119.88 Hz, two
         * added frames, no flip check, whichever wait came first, in 40 to 120 and 60 to 120 */
        {
            const uint64_t w8 = hz * 8319 / 1000000, w20 = hz * 20884 / 1000000, mean = (w8 + w20) / 2;
            EXPECT(ng_display_120hz(mean, hz) == 0 && ng_display_waits_vrr(w8, w20, 0, hz) &&
                   ng_display_waits_vrr(w20, w8, 0, hz) && ng_display_vrr(w8, w20, 0, hz, &a, 1, 1) &&
                   ng_display_vrr(w20, w8, 0, hz, &a, 2, 1));
            EXPECT(ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 1) == at120 &&
                   ng_display_taken(mean, w20, w8, 0, hz, &a, 2, 1) == at120 &&
                   !ng_display_check(mean, w8, w20, 0, hz, &a, 1, 1) && !ng_display_check(mean, w20, w8, 0, hz, &a, 2, 1) &&
                   ng_display_adds_two(ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 1), hz));
            /* the mode itself is the grant's, as before (NG_RUN_GRANTED): the rule changes only the display frame */
            EXPECT(ng_mode_run_at(1, &a, ng_display_120hz_sure(mean, w8, w20, 0, hz), 1, 1) == 1);
            /* the VRR screen's waits with the slow one anywhere from 10 ms to its lowest rate, 60 Hz frames left out */
            EXPECT(ng_display_taken(mean, w8, hz / 99, 0, hz, &a, 1, 1) == at120 &&
                   ng_display_taken(mean, w8, hz * 155 / 10000, 0, hz, &a, 1, 1) == at120 &&
                   ng_display_taken(mean, w8, hz * 18 / 1000, 0, hz, &a, 1, 1) == at120);
            /* an output at a fixed 60 Hz with one fault of about 8 ms in the measure, granted: never 119.88 Hz, the flip
             * check as before. The first wait (not timed) returned at once or the thread woke late from it: a 120 Hz
             * frame beside a 60 Hz one, either order. The thread woke 8.34 ms late from the first timed wait: 25.0 and
             * 8.34 ms, two 60 Hz frames together (a mean of 16.68 ms), either order. Likewise an output at a fixed
             * 120 Hz whose wait missed a vblank (8.34 and 16.68 ms) */
            {
                const uint64_t late[][2] = { { at120, at60 }, { at60, at120 }, { hz * 8 / 1000 + 1, at60 },
                                             { 2 * at60 - at120, at120 }, { at120, 2 * at60 - at120 },
                                             { at120, 2 * at120 } };
                for (unsigned i = 0; i < sizeof late / sizeof late[0]; i++) {
                    const uint64_t m = (late[i][0] + late[i][1]) / 2;
                    EXPECT(!ng_display_waits_vrr(late[i][0], late[i][1], 0, hz) &&
                           ng_display_taken(m, late[i][0], late[i][1], 0, hz, &a, 1, 1) == m &&
                           ng_display_check(m, late[i][0], late[i][1], 0, hz, &a, 1, 1) &&
                           !ng_display_adds_two(ng_display_taken(m, late[i][0], late[i][1], 0, hz, &a, 1, 1), hz));
                }
            }
            /* not taken: force_120hz=0 (the rule from before: the measure, no flip check) and 2 (its own rule, 119.88 Hz
             * all the same); a wait refused (the flip check, as before); a wait between 8.7 and 10 ms beside a slow one;
             * a start that runs no 120 Hz mode; a "no" or no answer from the system */
            EXPECT(ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 0) == mean && !ng_display_check(mean, w8, w20, 0, hz, &a, 1, 0) &&
                   ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 2) == at120 && !ng_display_vrr(w8, w20, 0, hz, &a, 1, 2) &&
                   ng_display_taken(mean, w8, w20, (int32_t)0x80290001, hz, &a, 1, 1) == mean &&
                   ng_display_check(mean, w8, w20, (int32_t)0x80290001, hz, &a, 1, 1));
            EXPECT(!ng_display_waits_vrr(hz * 95 / 10000, w20, 0, hz) && !ng_display_waits_vrr(w8, w8, 0, hz) &&
                   !ng_display_waits_vrr(w20, w20, 0, hz) && !ng_display_waits_vrr(0, w20, 0, hz) &&
                   !ng_display_vrr(w8, w20, 0, hz, &a, 0, 1) && !ng_display_vrr(w8, w20, 0, hz, &a, 3, 1) &&
                   ng_display_taken(mean, w8, w20, 0, hz, &a, 0, 1) == mean && !ng_display_vrr(w8, w20, 0, hz, NULL, 1, 1));
            /* the current rule unchanged where both waits are 16.68 ms (an output at 60 Hz in spite of the grant): the
             * measure, the flip check, one added frame */
            EXPECT(ng_display_taken(at60, at60, at60, 0, hz, &a, 1, 1) == at60 && ng_display_check(at60, at60, at60, 0, hz, &a, 1, 1) &&
                   !ng_display_adds_two(ng_display_taken(at60, at60, at60, 0, hz, &a, 1, 1), hz));
            a.hz_rc = (int32_t)0x8029000b;
            EXPECT(!ng_display_vrr(w8, w20, 0, hz, &a, 1, 1) && ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 1) == mean);
            a.hz_asked = 0;
            EXPECT(!ng_display_vrr(w8, w20, 0, hz, &a, 1, 1) && ng_display_taken(mean, w8, w20, 0, hz, &a, 1, 1) == mean);
            a.hz_asked = 2, a.hz_rc = 0;
        }
        /* the VRR rule's second shape (ng_display_waits_idle): both waits at a VRR screen's lowest rate, as when no flip
         * of the game's waited while the core measured. The console's numbers: ps5-mvfg's driver 20.873 ms (both), NG's
         * starts on a PS5 Pro with VRR on and 120 Hz granted 20.884, 20.867, 20.870, 20.876, 20.896 and 20.881 ms, here
         * paired as two waits of one measure, either order. Before: the measure (20.87 ms), the flip check, which cannot
         * pass at one added frame, and 2x in 40 to 120 for the whole start. Now: 119.88 Hz, no check, two added frames;
         * in 60 to 120 one added frame either way (the rule changes the display frame, never the mode) */
        {
            static const uint32_t seen_us[][2] = { { 20873, 20873 }, { 20884, 20867 }, { 20870, 20876 }, { 20896, 20881 },
                                                   { 20867, 20896 } };
            for (unsigned i = 0; i < sizeof seen_us / sizeof seen_us[0]; i++)
                for (int order = 0; order < 2; order++) {
                    const uint64_t w0 = hz * seen_us[i][order] / 1000000, w1 = hz * seen_us[i][!order] / 1000000;
                    const uint64_t m = (w0 + w1) / 2;
                    EXPECT(ng_display_waits_idle(w0, w1, 0, hz) && !ng_display_waits_vrr(w0, w1, 0, hz) &&
                           ng_display_120hz(m, hz) == 0 && ng_display_vrr(w0, w1, 0, hz, &a, 1, 1) &&
                           ng_display_vrr(w0, w1, 0, hz, &a, 2, 1));
                    EXPECT(ng_display_taken(m, w0, w1, 0, hz, &a, 1, 1) == at120 && !ng_display_check(m, w0, w1, 0, hz, &a, 1, 1) &&
                           ng_display_adds_two(ng_display_taken(m, w0, w1, 0, hz, &a, 1, 1), hz) &&
                           ng_display_taken(m, w0, w1, 0, hz, &a, 2, 1) == at120 && !ng_display_check(m, w0, w1, 0, hz, &a, 2, 1));
                    /* the mode is the grant's, as before (NG_RUN_GRANTED) */
                    EXPECT(ng_mode_run_at(1, &a, ng_display_120hz_sure(m, w0, w1, 0, hz), 1, 1) == 1);
                    /* force_120hz=0: the rule from before, the measure and no check; 2: its own 119.88 Hz, not the rule */
                    EXPECT(ng_display_taken(m, w0, w1, 0, hz, &a, 1, 0) == m && !ng_display_check(m, w0, w1, 0, hz, &a, 1, 0) &&
                           !ng_display_vrr(w0, w1, 0, hz, &a, 1, 2) && ng_display_taken(m, w0, w1, 0, hz, &a, 1, 2) == at120);
                }
            /* the band: 20.6 to 21.2 ms, both ends in; just past either end, and every wait a fixed output gives without a
             * fault, out: 50 and 100 Hz (20.0 ms), 60 Hz (16.68, 33.37 ms), 120 Hz (8.34, 16.68, 25.02 ms) */
            const uint64_t lo = (hz * 206 + 9999) / 10000, hi = hz * 212 / 10000;
            EXPECT(ng_display_vrr_idle(lo, hz) && ng_display_vrr_idle(hi, hz) && !ng_display_vrr_idle(lo - 1, hz) &&
                   !ng_display_vrr_idle(hi + 1, hz) &&
                   !ng_display_vrr_idle(hz / 50, hz) && !ng_display_vrr_idle(at60, hz) && !ng_display_vrr_idle(2 * at60, hz) &&
                   !ng_display_vrr_idle(at120, hz) && !ng_display_vrr_idle(3 * at120, hz) && !ng_display_vrr_idle(0, hz) &&
                   !ng_display_vrr_idle(idle, 0));
            const uint64_t w = hz * 20876 / 1000000, w50 = hz / 50;
            /* not taken: one wait out of the band (a 60 Hz frame, 50 Hz's 20.0 ms, 11 ms); a wait refused; a start that
             * runs no 120 Hz mode; a "no" or no answer from the system; then the flip check where its terms hold */
            EXPECT(!ng_display_waits_idle(w, at60, 0, hz) && !ng_display_waits_idle(at60, w, 0, hz) &&
                   !ng_display_waits_idle(w50, w50, 0, hz) && !ng_display_waits_idle(w, w50, 0, hz) &&
                   !ng_display_waits_idle(w, slow11, 0, hz) && !ng_display_waits_idle(w, w, (int32_t)0x80290001, hz));
            EXPECT(ng_display_taken(w50, w50, w50, 0, hz, &a, 1, 1) == w50 && ng_display_check(w50, w50, w50, 0, hz, &a, 1, 1) &&
                   ng_display_taken(w, w, w, (int32_t)0x80290001, hz, &a, 1, 1) == w &&
                   ng_display_check(w, w, w, (int32_t)0x80290001, hz, &a, 1, 1) && !ng_display_vrr(w, w, 0, hz, &a, 0, 1) &&
                   !ng_display_vrr(w, w, 0, hz, &a, 3, 1) && ng_display_taken(w, w, w, 0, hz, &a, 0, 1) == w &&
                   !ng_display_vrr(w, w, 0, hz, NULL, 1, 1));
            /* an output at a fixed 60 Hz with one fault in the measure: the thread woke 4.2 ms late from the first timed
             * wait (20.88 and 12.48 ms), or from the untimed one (a wait of 20.88 ms and a 60 Hz frame): never both in
             * the band, so the measure and the flip check as before. Only two late wakes in one measure (4.2 then 8.4
             * ms) give it, and then the rule takes 119.88 Hz: the risk the rule carries, named in its comment */
            const uint64_t late = hz * 4200 / 1000000;
            EXPECT(!ng_display_waits_idle(at60 + late, at60 - late, 0, hz) && !ng_display_waits_idle(at60 + late, at60, 0, hz) &&
                   ng_display_check((2 * at60) / 2, at60 + late, at60 - late, 0, hz, &a, 1, 1) &&
                   ng_display_waits_idle(at60 + late, at60 + late, 0, hz));
            a.hz_rc = (int32_t)0x8029000b;
            EXPECT(!ng_display_vrr(w, w, 0, hz, &a, 1, 1) && ng_display_taken(w, w, w, 0, hz, &a, 1, 1) == w);
            a.hz_asked = 0;
            EXPECT(!ng_display_vrr(w, w, 0, hz, &a, 1, 1) && ng_display_taken(w, w, w, 0, hz, &a, 1, 1) == w);
            a.hz_asked = 2, a.hz_rc = 0;
        }
        a.hz_rc = (int32_t)0x8029000b; /* refused: no flip check (the output is not 120 Hz as far as the system says) */
        EXPECT(!ng_display_check(idle, idle, idle, 0, hz, &a, 1, 1) && !ng_display_check(slow11, slow11, slow11, 0, hz, &a, 1, 1) &&
               ng_display_taken(idle, idle, idle, 0, hz, &a, 1, 2) == at120 && ng_display_taken(idle, idle, idle, 0, hz, &a, 1, 1) == idle);
        /* a run of flips at 12.5 ms a flip or less is 120 Hz output (ng_flip_period_120hz); 59.94 Hz flips (16.683 ms) and
         * the VRR idle period (20.873 ms) are not: an output really at 60 Hz never gets 119.88 Hz from the check. The
         * trial flip_wide (wide 1): 15.0 ms or less, and still no 60 Hz run */
        EXPECT(ng_flip_period_120hz(at120, hz, 0) && ng_flip_period_120hz(hz / 80, hz, 0) && !ng_flip_period_120hz(hz / 80 + 1, hz, 0) &&
               !ng_flip_period_120hz(at60, hz, 0) && !ng_flip_period_120hz(idle, hz, 0) && !ng_flip_period_120hz(0, hz, 0) &&
               !ng_flip_period_120hz(at120, 0, 0) && NG_FLIP_CHECK_RUNS >= 2 && ng_vblank_119hz(hz) == at120);
        /* first_twice's copy (ng_first_twice): only where the game's own time is the frame's flips and one more on the
         * display; 40 to 120 (3 flips): from 4 display frames, 33.3 ms; 60 to 120 (2 flips): from 3, 25.0 ms; 30 to 60
         * on a 120 Hz output (2 flips, each up 2 display frames): from 6, 50.0 ms. Not in between (the rule before: from
         * 1.1 x the mode's frame time), not on a frame the flip queue held, not without a time or a display frame */
        EXPECT(ng_first_twice(4 * at120, 3, 1, at120, 0) && ng_first_twice(5 * at120, 3, 1, at120, 0) &&
               !ng_first_twice(4 * at120 - 1, 3, 1, at120, 0) && !ng_first_twice(at120 * 33 / 10, 3, 1, at120, 0) &&
               ng_first_twice(3 * at120, 2, 1, at120, 0) && !ng_first_twice(3 * at120 - 1, 2, 1, at120, 0) &&
               !ng_first_twice(at120 * 22 / 10, 2, 1, at120, 0) && ng_first_twice(6 * at120, 2, 2, at120, 0) &&
               !ng_first_twice(6 * at120 - 1, 2, 2, at120, 0) && ng_first_twice(3 * at60, 2, 1, at60, 0) &&
               !ng_first_twice(4 * at120, 3, 1, at120, 1) && !ng_first_twice(0, 3, 1, at120, 0) &&
               !ng_first_twice(4 * at120, 3, 1, 0, 0) && !ng_first_twice(4 * at120, 0, 1, at120, 0) &&
               !ng_first_twice(4 * at120, 3, 0, at120, 0));
        EXPECT(ng_flip_limit_us(0) == 12500 && ng_flip_limit_us(1) == 15000 && ng_flip_period_120hz(hz / 80 + 1, hz, 1) &&
               ng_flip_period_120hz(hz * 3 / 200, hz, 1) && !ng_flip_period_120hz(hz * 3 / 200 + 1, hz, 1) &&
               !ng_flip_period_120hz(at60, hz, 1) && !ng_flip_period_120hz(idle, hz, 1) && !ng_flip_period_120hz(0, hz, 1) &&
               !ng_flip_period_120hz(at120, 0, 1));
        /* the flip check's runs (ng_flip_run, core/show.c flip_check_look): read at every frame, as the core reads the flip
         * status; a run ends where two flips or more came since the anchor */
        {
            struct ng_flip_anchor an = { 0, 0 };
            const uint64_t t0 = hz * 10; /* the processor's clock, 10 s in */
            /* 59.94 Hz flips read once a flip, then once every two: every run 16.68 ms a flip, never 120 Hz */
            uint64_t p = 0, runs = 0, short_runs = 0;
            for (uint64_t k = 1; k <= 40; k++) {
                const uint64_t at = t0 + k * at60, step = k < 20 ? 1 : 2;
                if (k % step)
                    continue;
                p = ng_flip_run(&an, k, at, at + hz / 1000, hz);
                runs += p != 0, short_runs += ng_flip_period_120hz(p, hz, 0) + ng_flip_period_120hz(p, hz, 1);
                EXPECT(!p || (p >= at60 - 1 && p <= at60 + 1));
            }
            EXPECT(runs >= 15 && short_runs == 0);
            /* VRR at 120 Hz with flips at 8.34 ms (the game's and NG's two added ones): runs at 120 Hz */
            an = (struct ng_flip_anchor){ 0, 0 }, runs = 0, short_runs = 0;
            for (uint64_t k = 1; k <= 30; k += 3) {
                p = ng_flip_run(&an, k, t0 + k * at120, t0 + k * at120 + hz / 2000, hz);
                runs += p != 0, short_runs += ng_flip_period_120hz(p, hz, 0);
            }
            EXPECT(runs == 9 && short_runs == 9);
            /* VRR at 120 Hz with one frame added (40 to 120 before the check passed): the added flip and the game's go up
             * 8.34 ms apart, then the screen waits for the game's next frame; the core reads the flip status once a frame
             * of the game, after both. A game at 35 FPS (28.57 ms) gives runs of 14.29 ms, one capped at 39.96 FPS
             * (25.025 ms) runs of 12.51: none at 12.5 ms or less, all at 15.0 or less (flip_wide=1) */
            static const uint64_t frame_ns[2] = { 28571428, 25025000 };
            for (int c = 0; c < 2; c++) {
                const uint64_t frame = frame_ns[c] * hz / 1000000000u;
                uint64_t wide_runs = 0;
                an = (struct ng_flip_anchor){ 0, 0 }, runs = 0, short_runs = 0;
                for (uint64_t f = 1; f <= 30; f++) {
                    const uint64_t at = t0 + f * frame + at120; /* the game's flip, after the added one */
                    p = ng_flip_run(&an, 2 * f, at, at + hz / 2000, hz);
                    runs += p != 0, short_runs += ng_flip_period_120hz(p, hz, 0), wide_runs += ng_flip_period_120hz(p, hz, 1);
                }
                EXPECT(runs == 29 && short_runs == 0 && wide_runs == 29);
            }
            /* one flip more than the anchor: no run, the anchor stays (no run of one flip) */
            an = (struct ng_flip_anchor){ 0, 0 };
            EXPECT(ng_flip_run(&an, 10, t0, t0, hz) == 0 && an.count == 10 && ng_flip_run(&an, 11, t0 + at120, t0 + at120, hz) == 0 &&
                   an.count == 10 && an.at == t0 && ng_flip_run(&an, 12, t0 + 2 * at120, t0 + 2 * at120, hz) == at120 &&
                   an.count == 12);
            /* a stale time (more than a second old) or one later than now: no run, the anchor starts again */
            EXPECT(ng_flip_run(&an, 14, t0, t0 + hz + 1, hz) == 0 && an.count == 0 &&
                   ng_flip_run(&an, 14, t0 + 3 * at120, t0 + 3 * at120 - 1, hz) == 0 && an.count == 0);
            /* a count that went back (the flip status of a new registration): the anchor there, no run */
            an = (struct ng_flip_anchor){ 20, t0 };
            EXPECT(ng_flip_run(&an, 5, t0 + at120, t0 + at120, hz) == 0 && an.count == 5);
            /* the same time twice (the status not yet moved on): no run */
            an = (struct ng_flip_anchor){ 20, t0 };
            EXPECT(ng_flip_run(&an, 23, t0, t0, hz) == 0 && an.count == 23);
            EXPECT(ng_flip_time_ok(t0, t0, hz) && ng_flip_time_ok(t0, t0 + hz, hz) && !ng_flip_time_ok(t0, t0 + hz + 1, hz) &&
                   !ng_flip_time_ok(t0 + 1, t0, hz));
        }
        /* why a start runs its mode (ng_mode_run_why): one reason a case, the texts of status.txt take it from there */
        {
            int why = -1;
            a.hz_want = 1, a.hz_asked = 2, a.hz_supported = 1, a.hz_rc = 0;
            EXPECT(ng_mode_run_why(1, &a, 0, 1, 1, &why) == 1 && why == NG_RUN_GRANTED);
            EXPECT(ng_mode_run_why(0, &a, 0, 1, 1, &why) == 0 && why == NG_RUN_AS_SET);
            a.hz_rc = 5;
            EXPECT(ng_mode_run_why(1, &a, 1, 1, 1, &why) == 1 && why == NG_RUN_NO_MEASURED);
            EXPECT(ng_mode_run_why(1, &a, 1, 0, 1, &why) == 0 && why == NG_RUN_NO);
            EXPECT(ng_mode_run_why(1, &a, -1, 1, 1, &why) == 0 && why == NG_RUN_NO);
            EXPECT(ng_mode_run_why(1, &a, 0, 2, 1, &why) == 1 && why == NG_RUN_FORCED);
            EXPECT(ng_mode_run_why(1, &a, 1, 1, 0, &why) == 0 && why == NG_RUN_LIMIT_BACK);
            a.hz_want = 2;
            EXPECT(ng_mode_run_why(1, &a, 1, 2, 1, &why) == 0 && why == NG_RUN_MADE_FOR_60);
            a.hz_want = 1, a.hz_asked = 0;
            EXPECT(ng_mode_run_why(1, &a, 0, 0, 1, &why) == 0 && why == NG_RUN_NONE_SLOW);
            EXPECT(ng_mode_run_why(1, &a, -1, 0, 1, &why) == 1 && why == NG_RUN_NONE);
            EXPECT(ng_mode_run_why(1, &a, 1, 0, 1, &why) == 1 && why == NG_RUN_NONE);
            EXPECT(ng_mode_run_why(1, &a, 0, 2, 1, &why) == 1 && why == NG_RUN_FORCED);
            EXPECT(ng_mode_run_why(1, &a, -1, 2, 1, &why) == 1 && why == NG_RUN_NONE); /* forced changes nothing there */
        }
        /* The core's decision at the display measure (core/tests.c: mode_run, ng_display_taken, ng_display_check; core/show.c
         * show_rate's flip rate and the frames added) against the rule from before force_120hz (h-base: ng_mode_run, the
         * slow test with no answer, the measure as the display frame, `fast` and show_rate's band on it), over every
         * reachable state: with force_120hz=0 the same everywhere; with 1 (the default) the same everywhere except the
         * three cases it adds: a "no" overruled by a sure 120 Hz measure; where 120 Hz was granted, the VRR rule (one wait
         * alone a 120 Hz frame, the other slow: 119.88 Hz, no flip check) and else the flip check where the bare vblanks
         * came 10 ms or more apart. Within it the one proven case (a PS5 Pro, SDR, 120 Hz granted, no VRR: both waits
         * 8.34 ms, answered) runs exactly as before */
        {
            const uint64_t dur[] = { 0, at120, at60, idle, hz / 104, hz / 130, hz * 1000 / 119000 };
            const int32_t wants[] = { 0, 1, 2 }, askeds[] = { 0, 2 }, sups[] = { 1, 0, (int32_t)0x80290005 },
                          rcs[] = { 0, (int32_t)0x8029000b };
            long same = 0, overruled = 0, vrr_taken = 0, checked = 0, other = 0, proven = 0;
            for (int mode = 0; mode <= 3; mode++)
                for (unsigned iw = 0; iw < 3; iw++)
                    for (unsigned ia = 0; ia < 2; ia++)
                        for (unsigned is = 0; is < 3; is++)
                            for (unsigned ir = 0; ir < 2; ir++)
                                for (unsigned im = 0; im < 7; im++)
                                    for (unsigned w = 0; w < 5; w++)
                                        for (int kept = 0; kept <= 1; kept++)
                                            for (int force = 0; force <= 1; force++) {
                                                struct ng_launch b;
                                                memset(&b, 0, sizeof b);
                                                b.magic = NG_LAUNCH_MAGIC, b.hz_want = (uint32_t)wants[iw], b.hz_asked = (uint32_t)askeds[ia];
                                                b.hz_supported = sups[is], b.hz_rc = rcs[ir];
                                                const int answer = ng_launch_120hz(&b);
                                                if (!kept && answer != 0)
                                                    continue; /* the loader puts the frame limit back only after a "no" */
                                                const uint64_t m = dur[im];
                                                /* the waits: both the measure, one refused at once beside a double one,
                                                 * both answered with one refusal code, both off by a little, one a
                                                 * 120 Hz frame and the other the rest of the measure (VRR) */
                                                const uint64_t w0 = w == 1 ? 0 : w == 3 ? m - m / 200 : w == 4 ? at120 : m,
                                                               w1 = w == 1   ? 2 * m
                                                                    : w == 3 ? m + m / 200
                                                                    : w == 4 && m > at120 ? 2 * m - at120 : m;
                                                const int32_t rc = w == 2 ? (int32_t)0x80290001 : 0;
                                                /* before */
                                                const int base_run0 = ng_mode_run(mode, &b);
                                                const int slow = answer < 0 && m && m * 100 >= hz;
                                                const int base_run = ng_mode_asks_120hz(base_run0) && slow ? 0 : base_run0;
                                                const int base_fast = m && m * 100 < hz;
                                                const int base_show = base_run == 3 ? 0 : base_run;
                                                const int base_added = base_show == 1 && base_fast ? 2 : 1;
                                                const int base_rate = base_show == 0 && m && m * 115 < hz && m * 125 > hz;
                                                /* now */
                                                const int run = ng_mode_run_at(mode, &b, ng_display_120hz_sure(m, w0, w1, rc, hz),
                                                                               force, kept);
                                                const uint64_t v = ng_display_taken(m, w0, w1, rc, hz, &b, run, force);
                                                const int check = ng_display_check(m, w0, w1, rc, hz, &b, run, force);
                                                const int fast = v && v * 100 < hz, show = run == 3 ? 0 : run;
                                                const int added = show == 1 && fast ? 2 : 1;
                                                const int rate = show == 0 && ng_display_120hz(v, hz) == 1;
                                                const int equal = run == base_run && v == m && added == base_added &&
                                                                  rate == base_rate && !check;
                                                const int is_overrule = force == 1 && answer == 0 && b.hz_want == 1 && kept &&
                                                                        ng_mode_asks_120hz(mode) && w != 1 && w != 2 &&
                                                                        ng_display_120hz(m, hz) == 1;
                                                const int is_vrr = force == 1 && answer == 1 && ng_mode_asks_120hz(mode) &&
                                                                   (ng_display_waits_vrr(w0, w1, rc, hz) ||
                                                                    ng_display_waits_idle(w0, w1, rc, hz));
                                                const int is_check = force == 1 && answer == 1 && ng_mode_asks_120hz(mode) &&
                                                                     ng_display_120hz(m, hz) == 0 && !is_vrr;
                                                if (equal)
                                                    same++;
                                                else if (is_overrule && run == mode && base_run == 0 && v == m && !check)
                                                    overruled++;
                                                else if (is_vrr && run == base_run && v == at120 && !check &&
                                                         added == (show == 1 ? 2 : 1) && rate == base_rate)
                                                    vrr_taken++;
                                                else if (is_check && check && run == base_run && v == m && added == base_added)
                                                    checked++;
                                                else
                                                    other++;
                                                EXPECT(force == 1 || equal);
                                                EXPECT(!equal || (!is_overrule && !is_check && !is_vrr));
                                                if (answer == 1 && w == 0 && m == at120 && force == 1) {
                                                    proven++;
                                                    /* rate by `show`: Unlocked (mode 3) is modelled as 30 to 60 here */
                                                    EXPECT(equal && run == mode && v == m && !check &&
                                                           added == (mode == 1 ? 2 : 1) && rate == (show == 0));
                                                }
                                            }
            EXPECT(other == 0 && overruled > 0 && vrr_taken > 0 && checked > 0 && same > 10000 && proven > 0);
            if (other || !overruled || !vrr_taken || !checked)
                printf("  before/now: same %ld overruled %ld vrr %ld checked %ld other %ld proven %ld\n", same, overruled,
                       vrr_taken, checked, other, proven);
        }
    }

    /* 7. NG's menu block (loader/gametab.c asks with menu_bytes): taken after NG's blocks, the same way, once */
    start(argv[1]);
    l->menu_bytes = 0x20000;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && seen_count == 4 && l->blocks == 4 && l->expanded == 1 && allocs == 5 && maps == 5);
    EXPECT(l->menu_taken == 1 && l->menu_rc == 0 && l->menu_at != 0 && l->menu_phys == 0x500000000ull &&
           held == 4 * 33423360ll + 0x20000);
    const uint64_t menu_at = l->menu_at;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(allocs == 5 && l->menu_at == menu_at); /* once per game */
    /* NG's blocks refused: the menu block is not asked for (1), nothing more taken */
    start(argv[1]);
    l->menu_bytes = 0x20000;
    refuse_alloc_at = 3;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && l->blocks == 0 && allocs == 3 && held == 0 && l->menu_taken == 1 && l->menu_rc == 1 && l->menu_at == 0);
    /* the menu block refused by the system: NG's blocks stay, the answer is kept */
    start(argv[1]);
    l->menu_bytes = 0x20000;
    refuse_alloc_at = 5;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && l->blocks == 4 && l->expanded == 1 && l->menu_taken == 1 && l->menu_rc == (int32_t)0x80020023 &&
           l->menu_at == 0 && held == 4 * 33423360ll);
    refuse_alloc_at = 0;
    /* ... or it cannot be mapped: given back */
    start(argv[1]);
    l->menu_bytes = 0x20000;
    refuse_map_at = 5;
    rc = entry(7, 0, 0, (uint64_t)(uintptr_t)game, 2, (uint64_t)(uintptr_t)attr, 0, 0);
    EXPECT(rc == 0 && l->blocks == 4 && l->menu_taken == 1 && l->menu_rc == (int32_t)0x80020016 && l->menu_at == 0 &&
           releases == 1 && held == 4 * 33423360ll);
    refuse_map_at = 0;

    printf("%s launch_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
