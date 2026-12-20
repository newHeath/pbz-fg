/* regstub.c - rides on the game's own registration of its scan-out buffers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See common/ng_launch.h for why. Same rules as stub.c: the page can be executed but not read, so no data, no
 * strings, no compiler-made calls; the one address is a constant inside an instruction.
 *
 * What it does on the game's first call: asks whether the screen offers 120 Hz output and requests it if the loader
 * wants it, and takes NG's blocks of
 * direct memory (all or none), then NG's menu block when the loader asked for one (after the blocks, which keep the
 * first claim on the game's memory; never given back). On that call and on
 * every later call for the same buffers: registers the game's buffers with NG's appended, in the game's one call.
 * If the system refuses that, the game's own call goes through unchanged. The game always gets its answer.
 */
#include <stdint.h>

#include "../common/ng_launch.h"

typedef int32_t (*reg_fn)(int32_t, int32_t, int32_t, void *, int32_t, void *, int32_t, void *);
typedef int32_t (*alloc_fn)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
typedef int32_t (*map_fn)(void **, uint64_t, int32_t, int32_t, int64_t, uint64_t);
typedef int32_t (*unmap_fn)(void *, uint64_t);
typedef int32_t (*release_fn)(int64_t, uint64_t);

#define BLOCK_ALIGN 0x20000u
#define BLOCK_TYPE  12   /* CPU-cached and GPU-usable; what is known to be granted at this moment */
#define BLOCK_PROT  0x33 /* CPU and GPU, read and write */

struct record { /* one scan-out buffer as the register function takes it */
    uint64_t data, meta, r0, r1;
};

static inline __attribute__((always_inline)) struct ng_launch *launch(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e3247525a, %0" : "=r"(p)); /* NG_REGSTUB_PLACEHOLDER */
    return (struct ng_launch *)(uintptr_t)p;
}

static inline __attribute__((always_inline)) void take(struct ng_launch *l)
{
    uint32_t n = l->blocks_want > NG_LAUNCH_BLOCKS ? NG_LAUNCH_BLOCKS : l->blocks_want, got = 0;
    int32_t rc = 0;
    for (; got < n; got++) {
        int64_t phys = 0;
        rc = ((alloc_fn)l->fn_alloc_direct)(0, (int64_t)l->direct_end, l->block_bytes, BLOCK_ALIGN, BLOCK_TYPE, &phys);
        if (rc != 0)
            break;
        void *at = 0;
        rc = ((map_fn)l->fn_map_direct)(&at, l->block_bytes, BLOCK_PROT, 0, phys, BLOCK_ALIGN);
        if (rc != 0 || !at) {
            ((release_fn)l->fn_release_direct)(phys, l->block_bytes);
            if (rc == 0)
                rc = -1;
            break;
        }
        l->block_at[got] = (uint64_t)(uintptr_t)at;
        l->block_phys[got] = (uint64_t)phys;
    }
    if (got < n) { /* all or none: a game short of memory keeps every byte */
        for (uint32_t i = 0; i < got; i++) {
            ((unmap_fn)l->fn_munmap)((void *)(uintptr_t)l->block_at[i], l->block_bytes);
            ((release_fn)l->fn_release_direct)((int64_t)l->block_phys[i], l->block_bytes);
            l->block_at[i] = 0;
            l->block_phys[i] = 0;
        }
        l->take_rc = rc;
        got = 0;
    }
    l->blocks = got;
}

/* NG's menu block (common/ng_gametab.h): one block of menu_bytes, as the blocks are taken; asked for only when the
 * loader wrote a size and NG's own blocks were taken. The loader fills it later and reads every answer from here */
static inline __attribute__((always_inline)) void menu(struct ng_launch *l)
{
    if (!l->menu_bytes)
        return; /* called once per game, with the blocks: menu_taken needs no look */
    int32_t rc = 1;
    if (l->blocks) {
        int64_t phys = 0;
        rc = ((alloc_fn)l->fn_alloc_direct)(0, (int64_t)l->direct_end, l->menu_bytes, BLOCK_ALIGN, BLOCK_TYPE, &phys);
        if (rc == 0) {
            void *at = 0;
            rc = ((map_fn)l->fn_map_direct)(&at, l->menu_bytes, BLOCK_PROT, 0, phys, BLOCK_ALIGN);
            if (rc != 0 || !at) {
                ((release_fn)l->fn_release_direct)(phys, l->menu_bytes);
                if (rc == 0)
                    rc = -1;
            } else {
                l->menu_phys = (uint64_t)phys;
                l->menu_at = (uint64_t)(uintptr_t)at;
            }
        }
    }
    l->menu_rc = rc;
    l->menu_taken = 1;
}

__attribute__((section(".text.entry"), used))
uint64_t ng_regstub(uint64_t handle, uint64_t set_index, uint64_t start_index, uint64_t buffers, uint64_t count,
                    uint64_t attribute, uint64_t a7, uint64_t a8)
{
    struct ng_launch *l = launch();
    l->calls++;
    if (!l->taken) {
        l->taken = 1;
        take(l);
        menu(l);
    }

    /* 120 Hz, once, before the game's first registration (where the PS Patch System's "120 Hz forced" asks too). The
     * question is put at every start, so the loader knows the screen for the next one (loader/screen.c; ps5-mvfg asks
     * it at every bring-up too); the request only when the loader wants 120 Hz (hz_want 1) */
    if (!l->hz_asked && l->fn_output_supported && l->fn_configure_output)
        ng_launch_ask_120hz(l, handle); /* common/ng_launch.h */

    const uint32_t ours = ng_launch_shown_count(l->display_want, l->blocks);
    const int same = l->expand_calls == 0 || (handle == l->handle && set_index == l->set_index &&
                                              start_index == l->start_index && count == l->game_count);
    if (ours && buffers && attribute && count && count <= NG_LAUNCH_GAME_BUFFERS && same) {
        const volatile struct record *game = (const volatile struct record *)(uintptr_t)buffers;
        volatile struct record all[NG_LAUNCH_GAME_BUFFERS + NG_LAUNCH_BLOCKS];
        for (uint64_t i = 0; i < count; i++) {
            all[i].data = game[i].data;
            all[i].meta = game[i].meta;
            all[i].r0 = game[i].r0;
            all[i].r1 = game[i].r1;
        }
        for (uint32_t i = 0; i < ours; i++) {
            /* the game's first record with NG's address: with the other fields empty the system registers the
             * buffer and then shows black (first NG launch run; ps5-mvfg notes the same) */
            all[count + i].data = l->block_at[ng_launch_shown(i)];
            all[count + i].meta = game[0].meta;
            all[count + i].r0 = game[0].r0;
            all[count + i].r1 = game[0].r1;
        }
        const int32_t rc = ((reg_fn)l->fn_register)((int32_t)handle, (int32_t)set_index, (int32_t)start_index,
                                                    (void *)(uintptr_t)all, (int32_t)(count + ours),
                                                    (void *)(uintptr_t)attribute, (int32_t)a7, (void *)(uintptr_t)a8);
        l->expand_rc = rc;
        if (rc == 0) {
            const volatile uint64_t *a = (const volatile uint64_t *)(uintptr_t)attribute;
            for (int i = 0; i < 8; i++)
                l->attribute[i] = a[i];
            for (uint64_t i = 0; i < NG_LAUNCH_GAME_BUFFERS; i++)
                l->game_buffer[i] = i < count ? game[i].data : 0;
            l->handle = handle;
            l->set_index = set_index;
            l->start_index = start_index;
            l->game_count = (uint32_t)count;
            l->first_index = (uint32_t)(start_index + count);
            l->expand_calls++;
            l->expanded = 1;
            return (uint64_t)(int64_t)rc;
        }
        l->expanded = 0; /* refused: NG's buffers are not registered; the game's own call follows */
        l->fallback++;
    } else if (l->expand_calls && handle == l->handle) {
        /* the game registered anew in a way NG cannot ride on, or another set, start or count on the same handle: NG
         * stands down (show() skips) and forgets buffers the game may free */
        l->expanded = 0;
        for (uint32_t i = 0; i < NG_LAUNCH_GAME_BUFFERS; i++)
            l->game_buffer[i] = 0;
    }
    return (uint64_t)(int64_t)((reg_fn)l->fn_register)((int32_t)handle, (int32_t)set_index, (int32_t)start_index,
                                                       (void *)(uintptr_t)buffers, (int32_t)count,
                                                       (void *)(uintptr_t)attribute, (int32_t)a7,
                                                       (void *)(uintptr_t)a8);
}
