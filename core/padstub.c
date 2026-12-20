/* padstub.c - rides on the game's read of the controller, once a frame of its simulation, on its worker threads.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See common/ng_pad.h. Same rules as stub.c: the page can be executed but not read, so no data, no strings,
 * no compiler-made calls; the one address is a constant inside an instruction.
 *
 * The core's function runs first (Anti-Lag's wait, core/antilag.c), then the system's read with the game's two
 * arguments as they came; its answer is returned. busy counts the threads inside the core's function, with locked
 * adds: more than one of the game's threads may read the controller at once.
 */
#include <stdint.h>

#include "../common/ng_pad.h"

typedef int32_t (*read_fn)(int32_t, void *);
typedef void (*before_fn)(struct ng_pad *, int32_t);

static inline __attribute__((always_inline)) struct ng_pad *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e3344505a, %0" : "=r"(p)); /* NG_PADSTUB_PLACEHOLDER */
    return (struct ng_pad *)(uintptr_t)p;
}

__attribute__((section(".text.entry"), used))
int32_t ng_padstub(int32_t handle, void *data)
{
    struct ng_pad *p = block();
    p->calls++;
    /* busy is raised before fn_before is read (a locked add orders both), so the stub can wait for the blob to be out */
    __atomic_fetch_add(&p->busy, 1u, __ATOMIC_SEQ_CST);
    const uint64_t before = p->fn_before;
    if (before)
        ((before_fn)before)(p, handle);
    __atomic_fetch_sub(&p->busy, 1u, __ATOMIC_SEQ_CST);
    return ((read_fn)p->fn_original)(handle, data);
}
