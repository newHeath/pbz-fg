/* applystub.c - rides on the game's call of its upscaler, once a frame, on the render thread.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * See common/ng_apply.h. Same rules as stub.c: the page can be executed but not read, so no data, no strings,
 * no compiler-made calls; the one address is a constant inside an instruction.
 *
 * The third argument is the upscaler's input: a row of pointers to image objects (colour first, depth second,
 * motion sixth). From an image object the game's GPU description of it is three pointers away. This blob copies
 * that description. It changes one thing only when the loader asks: the texture LOD bias's mode in the game's TAA
 * upscaler, before the game's function reads it (lod below; the setting lod_bias). The game's function gets its six
 * arguments as they came, and its result is returned; after it the core is called, when it has asked for that.
 */
#include <stdint.h>

#include "../common/ng_apply.h"

typedef uint64_t (*apply_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef void (*after_fn)(struct ng_apply *, uint64_t);

#define THREAD_CONTEXT 0x28u /* the render thread keeps its context's address this far below its thread pointer */

#define IN_COLOUR 0x00u
#define IN_DEPTH  0x08u
#define IN_MOTION 0x28u
#define IN_CUT    0x3du
#define IN_FOV    0x48u

static inline __attribute__((always_inline)) struct ng_apply *block(void)
{
    uint64_t p;
    __asm__ volatile("movabsq $0x5a5a474e3341505a, %0" : "=r"(p)); /* NG_APPLYSTUB_PLACEHOLDER */
    return (struct ng_apply *)(uintptr_t)p;
}

static inline __attribute__((always_inline)) uint64_t at(uint64_t address)
{
    return *(const volatile uint64_t *)(uintptr_t)address;
}

static inline __attribute__((always_inline)) void note(struct ng_apply *p, uint64_t input, uint32_t offset, uint32_t which)
{
    const uint64_t object = at(input + offset);
    uint64_t words = 0;
    if (object)
        words = at(object + 8);
    if (words)
        words = at(words + 0x28);
    if (words)
        words = at(words + 0x18);
    p->object[which] = object;
    p->words_at[which] = words;
    for (uint32_t i = 0; i < 8; i++)
        p->words[which][i] = words ? ((const volatile uint32_t *)(uintptr_t)words)[i] : 0;
}

/* the texture LOD bias's mode in the object o, before the game's function reads it (ps5-mvfg's lb_apply_before) */
static inline __attribute__((always_inline)) void lod(struct ng_apply *p, uint64_t o)
{
    volatile uint32_t *const mode = (volatile uint32_t *)(uintptr_t)(o + p->lod_mode);
    int on = p->lod_want && !p->lod_refused;
    if (on) { /* only below the output */
        const uint32_t render_w = *(const volatile uint32_t *)(uintptr_t)(o + p->lod_sizes);
        const uint32_t output_w = *(const volatile uint32_t *)(uintptr_t)(o + p->lod_sizes + 8u);
        on = render_w && render_w < output_w;
    }
    if (!on) {
        if (p->lod_active) { /* the game's own mode back */
            *mode = p->lod_saved;
            p->lod_active = 0;
            p->lod_writes++;
        }
        return;
    }
    if (!p->lod_active) {
        const uint32_t was = *mode;
        if (was > 2u) {
            p->lod_refused = was + 1u;
            return;
        }
        p->lod_saved = was;
        p->lod_active = 1;
    }
    if (*mode != 1u) { /* the first write, or again after the game's reset put its own back */
        *mode = 1u;
        p->lod_writes++;
    }
}

__attribute__((section(".text.entry"), used))
uint64_t ng_applystub(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    struct ng_apply *p = block();
    if (p->lod_mode && b && b == p->fov_object)
        lod(p, b);
    if (c) {
        p->seq++;
        note(p, c, IN_COLOUR, NG_APPLY_COLOUR);
        note(p, c, IN_DEPTH, NG_APPLY_DEPTH);
        note(p, c, IN_MOTION, NG_APPLY_MOTION);
        p->cut = *(const volatile uint8_t *)(uintptr_t)(c + IN_CUT);
        p->fov = *(const volatile uint32_t *)(uintptr_t)(c + IN_FOV);
        p->cuts += p->cut != 0;
        /* the upscaler's last field of view and its limit, before the game's function writes this one over it;
         * only from the object the loader named (b is the upscaler called: another one has other fields there) */
        const uint64_t o = p->fov_object;
        p->fov_read = o && b == o;
        if (o && b == o) {
            p->fov_was = *(const volatile uint32_t *)(uintptr_t)(o + p->fov_last);
            p->fov_limit = *(const volatile uint32_t *)(uintptr_t)(o + p->fov_last + 4);
        }
        p->seq++;
    }
    p->calls++;
    const uint64_t result = ((apply_fn)p->fn_original)(a, b, c, d, e, f);
    /* the game has recorded its upscaler: the core may add its snapshot of the motion and depth images to the same
     * command stream. busy is raised before fn_after is read, so the core can wait for the blob to be out. */
    p->busy++;
    __asm__ volatile("mfence" : : : "memory"); /* busy is seen before fn_after is read: x86 may let the load pass the store */
    const uint64_t after = p->fn_after;
    if (after) {
        uint64_t self;
        __asm__ volatile("movq %%fs:0, %0" : "=r"(self));
        ((after_fn)after)(p, at(self - THREAD_CONTEXT));
    }
    p->busy--;
    return result;
}
