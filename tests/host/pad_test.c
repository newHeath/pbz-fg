/* pad_test.c - the controller's blob (core/padstub.c) against a stand-in controller read: the game's read still gets
 * its two arguments and gives its answer back, the core's function runs first, and the stub's way out (core/stub.c
 * pad_out: fn_before to 0, then wait until busy is 0) leaves no thread inside the core, with threads reading at once.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   pad_test <padstub.bin>
 *
 * The blob's bytes run from a page that can be executed but not read, as in the game.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../../common/ng_pad.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

typedef int32_t (*read_fn)(int32_t, void *);

static struct ng_pad p;
static read_fn blob;
static volatile int32_t got_handle;
static void *volatile got_data;
static volatile int reads, befores, before_busy_ok;
static volatile int order_ok = 1;
static volatile int inside;      /* threads inside the core's function now */
static volatile int out;         /* the stub has taken the core out: nobody may be inside from here on */
static volatile int after_out;   /* calls of the core's function that began after that */

/* the system's read: notes its arguments; the core's function has run before it */
static int32_t game_read(int32_t handle, void *data)
{
    got_handle = handle, got_data = data;
    __atomic_fetch_add(&reads, 1, __ATOMIC_SEQ_CST);
    return 0x1234 + handle;
}

/* the core's function, as Anti-Lag's: it may take a while */
static void before(struct ng_pad *b, int32_t handle)
{
    __atomic_fetch_add(&inside, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&out, __ATOMIC_SEQ_CST))
        __atomic_fetch_add(&after_out, 1, __ATOMIC_SEQ_CST);
    if (b != &p || b->busy < 1)
        before_busy_ok = 0;
    if (handle == 7 && reads != 0)
        order_ok = 0; /* the read must come after */
    __atomic_fetch_add(&befores, 1, __ATOMIC_SEQ_CST);
    usleep(200);
    __atomic_fetch_sub(&inside, 1, __ATOMIC_SEQ_CST);
}

static volatile int stop_threads;

static void *reader(void *arg)
{
    uint8_t data[64];
    const int32_t handle = (int32_t)(intptr_t)arg;
    while (!stop_threads)
        if (blob(handle, data) != 0x1234 + handle)
            __atomic_fetch_add(&fails, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: pad_test <padstub.bin>\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    uint8_t bin[0x80];
    const size_t n = fread(bin, 1, sizeof bin, f);
    fclose(f);

    p.magic = NG_PAD_MAGIC;
    p.fn_original = (uint64_t)(uintptr_t)game_read;
    uint8_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(code, bin, n);
    const uint64_t mark = NG_PADSTUB_PLACEHOLDER, at = (uint64_t)(uintptr_t)&p;
    uint8_t *m = memmem(code, n, &mark, 8);
    EXPECT(m != NULL);
    if (!m)
        return 1;
    memcpy(m, &at, 8);
    EXPECT(memmem(m + 8, n - (size_t)(m + 8 - code), &mark, 8) == NULL); /* one place to patch */
    mprotect(code, 4096, PROT_EXEC);
    blob = (read_fn)(void *)code;

    /* no core function: only the game's read */
    uint8_t data[64];
    EXPECT(blob(3, data) == 0x1234 + 3 && got_handle == 3 && got_data == data && reads == 1 && befores == 0);
    EXPECT(p.calls == 1 && p.busy == 0);

    /* the core's function first, with the block and the handle, busy raised; then the read */
    p.fn_before = (uint64_t)(uintptr_t)before;
    before_busy_ok = 1;
    reads = 0;
    EXPECT(blob(7, data) == 0x1234 + 7 && got_handle == 7 && got_data == data);
    EXPECT(befores == 1 && reads == 1 && before_busy_ok && order_ok && p.busy == 0 && p.calls == 2);

    /* four threads read at once; the stub takes the core out as core/stub.c does, and then no thread is inside */
    pthread_t th[4];
    for (int i = 0; i < 4; i++)
        pthread_create(&th[i], NULL, reader, (void *)(intptr_t)(10 + i));
    usleep(20000);
    EXPECT(befores > 4);
    p.fn_before = 0;
    __asm__ volatile("mfence" : : : "memory");
    while (p.busy)
        __asm__ volatile("pause");
    out = 1;
    EXPECT(inside == 0);
    usleep(20000);
    EXPECT(after_out == 0 && inside == 0);
    stop_threads = 1;
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    EXPECT(p.busy == 0 && before_busy_ok);

    printf("%s pad_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
