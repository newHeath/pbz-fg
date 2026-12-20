/* stub.c - the few hundred bytes NG puts into the game's code padding.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader points the game's import of its flip function at ng_stub_flip. From then on the stub runs on the
 * game's own thread once per frame. It brings the core in (common/ng_inject.h tells the steps), then calls the
 * core before each flip. It always ends in the game's own flip, whatever happens.
 *
 * Rules of this file, checked by the build (tools/check_blob.py):
 *   - The game's code pages can be executed but not read. So: no data, no strings, no jump tables, nothing
 *     reached through the instruction pointer. The one address it needs is a constant inside an instruction,
 *     which the loader patches.
 *   - No calls except through pointers from struct ng_shared. No compiler-made calls (memcpy and friends).
 */
#include <stdint.h>

#include "../common/ng_inject.h"
#include "../common/ng_apply.h"
#include "../common/ng_pad.h"
#include "../common/ng_pace.h"

typedef uint64_t (*flip_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef int32_t (*alloc_fn)(int64_t, int64_t, uint64_t, uint64_t, int32_t, int64_t *);
typedef int32_t (*map_fn)(void **, uint64_t, int32_t, int32_t, int64_t, uint64_t);
typedef int (*open_fn)(const char *, int);
typedef int64_t (*read_fn)(int, void *, uint64_t);
typedef int (*close_fn)(int);
typedef int (*entry_fn)(struct ng_shared *);
typedef int32_t (*unmap_fn)(void *, uint64_t);
typedef int32_t (*release_fn)(int64_t, uint64_t);
typedef int32_t (*join_fn)(void *, void **);

#define GO_TIMEOUT_FLIPS 3600u /* about a minute at the game's slowest */
#define ALLOC_TRIES      8u    /* the system can refuse memory for a moment; one try per flip */
#define REGION_ALIGN     0x20000u
#define PROT_CPU_RW      3
#define BUSY_SPINS       0x100000u /* a few ms at most; then the next flip looks again */

static inline __attribute__((always_inline)) struct ng_shared *shared(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e31465a5a, %0" : "=r"(p)); /* NG_STUB_PLACEHOLDER */
    return (struct ng_shared *)(uintptr_t)p;
}

static inline __attribute__((always_inline)) void fail(struct ng_shared *s, uint32_t why, int64_t detail)
{
    s->detail = detail;
    s->fail = why;
    s->state = NG_ST_FAILED;
}

static inline __attribute__((always_inline)) void load(struct ng_shared *s)
{
    int64_t phys = 0;
    int32_t rc = ((alloc_fn)s->fn_alloc_direct)(0, (int64_t)s->direct_end, s->region_bytes, REGION_ALIGN, 0, &phys);
    if (rc != 0) {
        s->detail = rc;
        if (++s->alloc_tries >= ALLOC_TRIES)
            fail(s, NG_FAIL_ALLOC, rc);
        return; /* still ARMED: the next flip tries again */
    }
    s->region_phys = (uint64_t)phys;
    /* For the CPU only: the GPU never reads the core's own memory. And it must be so: memory that was mapped for
     * the GPU, made executable and given back cannot be mapped for the GPU at the same address again in that game
     * session (0x80020016 on the console, the second probe run) - mapped for the CPU it can. */
    void *at = 0;
    rc = ((map_fn)s->fn_map_direct)(&at, s->region_bytes, PROT_CPU_RW, 0, phys, REGION_ALIGN);
    if (rc != 0 || !at) {
        if (s->fn_release_direct && ((release_fn)s->fn_release_direct)(phys, s->region_bytes) == 0)
            s->released |= 4; /* the memory that could not be mapped went back */
        fail(s, NG_FAIL_MAP, rc);
        return;
    }
    s->region = (uint64_t)(uintptr_t)at; /* from here on the stop gives it back, also after a failed read */
    const int fd = ((open_fn)s->fn_open)(s->image_path, 0);
    if (fd < 0) {
        fail(s, NG_FAIL_OPEN, fd);
        return;
    }
    volatile uint8_t *dst = (volatile uint8_t *)at; /* volatile: the loops below must stay loops, not calls */
    uint64_t done = 0;
    while (done < s->image_bytes) {
        const int64_t n = ((read_fn)s->fn_read)(fd, (void *)(uintptr_t)(dst + done), s->image_bytes - done);
        if (n <= 0)
            break;
        done += (uint64_t)n;
    }
    ((close_fn)s->fn_close)(fd);
    if (done != s->image_bytes) {
        fail(s, NG_FAIL_READ, (int64_t)done);
        return;
    }
    uint64_t sum = 1469598103934665603ull;
    for (uint64_t i = 0; i < done; i++)
        sum = (sum ^ dst[i]) * 1099511628211ull;
    for (uint64_t i = done; i < s->region_bytes; i++) /* the core's zeroed data */
        dst[i] = 0;
    s->image_sum = sum;
    s->state = NG_ST_LOADED;
}

/* The upscaler's blob calls the core no more, and is out of it: 1. Else 0, and the core's memory must stay (a core
 * that failed never cleared fn_after itself) */
static inline __attribute__((always_inline)) int apply_out(struct ng_shared *s)
{
    struct ng_apply *const a = (struct ng_apply *)((uint8_t *)s + NG_APPLY_OFFSET);
    if (a->magic != NG_APPLY_MAGIC)
        return 1;
    a->fn_after = 0;
    __asm__ volatile("mfence" : : : "memory"); /* the store is seen before busy is read, as the blob raises busy first */
    for (uint32_t i = 0; i < BUSY_SPINS && a->busy; i++)
        __asm__ volatile("pause");
    return a->busy == 0;
}

/* The controller's blob calls the core no more, and is out of it: 1. Else 0 (a thread of the game is still in
 * Anti-Lag's wait, core/antilag.c, which looks at the stop at least once a millisecond: the next flip looks again) */
static inline __attribute__((always_inline)) int pad_out(struct ng_shared *s)
{
    struct ng_pad *const p = (struct ng_pad *)((uint8_t *)s + NG_PAD_OFFSET);
    if (p->magic != NG_PAD_MAGIC)
        return 1;
    p->fn_before = 0;
    __asm__ volatile("mfence" : : : "memory"); /* the store is seen before busy is read, as the blob raises busy first */
    for (uint32_t i = 0; i < BUSY_SPINS && p->busy; i++)
        __asm__ volatile("pause");
    return p->busy == 0;
}

/* The pacer's thread (core/pace.c) runs the core's code: it ends when it sees the stop (within 2 ms), and this waits
 * until it is gone, whole, before the core's memory goes. The thread is named in the core's report, which is in the
 * core's memory: still there here, and not after, so the block forgets it */
static inline __attribute__((always_inline)) void pace_out(struct ng_shared *s)
{
    struct ng_pace *const p = (struct ng_pace *)((uint8_t *)s + NG_PACE_OFFSET);
    if (p->magic != NG_PACE_MAGIC || !p->report)
        return;
    struct ng_pace_report *const r = (struct ng_pace_report *)(uintptr_t)p->report;
    if (r->thread && p->fn_thread_join) {
        ((join_fn)p->fn_thread_join)((void *)(uintptr_t)r->thread, 0);
        r->thread = 0;
    }
    p->report = 0;
}

/* gives one block back to the system: the game needs every byte of its direct memory (the first console runs
 * left it 128 KiB and it ended soon after) */
static inline __attribute__((always_inline)) void drop(struct ng_shared *s, uint64_t at, uint64_t phys, uint64_t bytes,
                                                       uint32_t bit)
{
    if (!at || !bytes || !s->fn_munmap || !s->fn_release_direct)
        return;
    int32_t rc = ((unmap_fn)s->fn_munmap)((void *)(uintptr_t)at, bytes);
    if (rc == 0)
        rc = ((release_fn)s->fn_release_direct)((int64_t)phys, bytes);
    if (rc == 0)
        s->released |= bit;
    else
        s->release_rc = rc;
}

__attribute__((section(".text.entry"), used))
uint64_t ng_stub_flip(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    struct ng_shared *s = shared();
    s->flips++;
    const uint32_t state = s->state;
    if (s->stop && state != NG_ST_STOPPED && !(state == NG_ST_RUNNING && s->gpu_busy)) {
        /* Nothing of NG is in flight on the GPU. Memory the GPU may still write (a run that never came back)
         * stays; all else goes back. The core is not called again: its code is gone after this. */
        if (!apply_out(s) || !pad_out(s))
            return ((flip_fn)s->fn_flip)(a, b, c, d, e, f); /* a thread of the game is still in the core: next flip */
        s->core_flip = 0;
        pace_out(s);
        if (!s->gpu_busy && !s->gpu_keep) {
            /* NG's GPU block, the generator's work memory, core/ui.c's buffer: one drop in a loop (the stub's size:
             * STUB_MAX) */
            const uint64_t blocks[3][3] = { { s->gpu_base, s->gpu_phys, s->gpu_bytes },
                                            { s->motion_base, s->motion_phys, s->motion_bytes },
                                            { s->uimask_base, s->uimask_phys, s->uimask_bytes } };
#pragma clang loop unroll(disable)
            for (uint32_t i = 0; i < 3; i++)
                drop(s, blocks[i][0], blocks[i][1], blocks[i][2], i ? 4u << i : 2u); /* bits 1, 3, 4 */
        }
        drop(s, s->region, s->region_phys, s->region_bytes, 1);
        s->state = NG_ST_STOPPED;
    } else if (state == NG_ST_RUNNING) {
        if (s->core_flip) {
            /* 0 = the game's flip as it is; else the scan-out buffer to show in place of the game's, plus 1 */
            const uint64_t show = ((flip_fn)s->core_flip)(a, b, c, d, e, f);
            if (show)
                c = show - 1;
        }
    } else if (state == NG_ST_ARMED) {
        load(s);
    } else if (state == NG_ST_LOADED) {
        if (s->go)
            s->state = NG_ST_READY;
        else if (++s->waited > GO_TIMEOUT_FLIPS)
            fail(s, NG_FAIL_GO_TIMEOUT, 0);
    } else if (state == NG_ST_READY) {
        const int rc = ((entry_fn)(uintptr_t)(s->region + s->entry_offset))(s);
        if (rc == 0)
            s->state = NG_ST_RUNNING;
        else if (s->state != NG_ST_FAILED)
            fail(s, NG_FAIL_ENTRY, rc);
    }
    return ((flip_fn)s->fn_flip)(a, b, c, d, e, f);
}
