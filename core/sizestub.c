/* sizestub.c - rides on the game's upscaler entry that sets its render and post-chain scales (ps5-mvfg's slot-10 hook,
 * by Sword: m3b3/upscale_live.inc ul_slot10_hook).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See common/ng_live.h. Same rules as stub.c: the page can be executed but not read, so no data, no strings, no
 * compiler-made calls; the one address is a constant inside an instruction.
 *
 * The game's function takes the object and nothing else, and returns nothing. It runs first, as the game made it;
 * then, for the one object the loader named, the mode the images are made with puts its scales over the ones the game
 * stored. Inside the game's device reset the wanted mode becomes that mode: the reset re-makes the images from these
 * sizes. Any thread of the game may call here (the size queries), so the counters are added to with one locked
 * instruction each.
 */
#include <stdint.h>

#include "../common/ng_live.h"

typedef void (*size_fn)(uint64_t);

static inline __attribute__((always_inline)) struct ng_live *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e5a49535a, %0" : "=r"(p)); /* NG_SIZESTUB_PLACEHOLDER */
    return (struct ng_live *)(uintptr_t)p;
}

__attribute__((section(".text.entry"), used))
void ng_sizestub(uint64_t self)
{
    struct ng_live *p = block();
    ((size_fn)p->fn_original)(self);
    const int in_reset = *(const volatile uint8_t *)(uintptr_t)p->in_reset == 1;
    if (in_reset) {
        const uint64_t want = p->want;
        if (want != p->applied) {
            p->applied = want;
            __atomic_add_fetch(&p->latches, 1u, __ATOMIC_RELAXED);
        }
    }
    if (self && self == p->object) {
        const uint64_t mode = p->applied;
        const uint32_t render = (uint32_t)mode, post = (uint32_t)(mode >> 32);
        volatile uint32_t *s = (volatile uint32_t *)(uintptr_t)(self + p->scales);
        /* positive floats compare as their bits */
        if (render && render <= p->top)
            s[0] = render;
        if (post)
            s[1] = post;
        if (in_reset) {
            p->last_render = s[0];
            p->last_post = s[1];
        }
    }
    if (in_reset)
        __atomic_add_fetch(&p->reset_calls, 1u, __ATOMIC_RELAXED);
    __atomic_add_fetch(&p->calls, 1u, __ATOMIC_RELAXED);
}
