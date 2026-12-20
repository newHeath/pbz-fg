/* sensors_test.c - loader/sensors.c's CPU use on the PC: the share of the time since the sample before, and no value
 * over a pause in sampling (the loader samples only while NG's core is in a game: the time between two games, or
 * between two tries of the core, is no interval of one second).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The system calls are stand-ins: sceKernelGetCpuUsage gives eight idle threads whose times the test sets, and the
 * clock is the test's (the link wraps clock_gettime).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>

#include "../../loader/sensors.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

static double clock_s;   /* the clock loader/sensors.c reads */
static double idle_s[8]; /* each core's idle thread's time so far */

int __wrap_clock_gettime(clockid_t id, struct timespec *ts);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    (void)id;
    ts->tv_sec = (time_t)clock_s;
    ts->tv_nsec = (long)((clock_s - (double)ts->tv_sec) * 1e9);
    return 0;
}

/* sceKernelGetCpuUsage's entry, as loader/sensors.c has it */
struct usage_time {
    int64_t sec, nsec;
};
struct usage_entry {
    int32_t lo_data;
    uint32_t tid;
    struct usage_time user, sys;
};

static int fake_usage(struct usage_entry *t, int32_t *n)
{
    for (int c = 0; c < 8; c++) {
        memset(&t[c], 0, sizeof t[c]);
        t[c].tid = 100u + (uint32_t)c;
        t[c].sys.sec = (int64_t)idle_s[c];
        t[c].sys.nsec = (int64_t)((idle_s[c] - (double)t[c].sys.sec) * 1e9);
    }
    *n = 8;
    return 0;
}

static int fake_name(uint32_t tid, char *out)
{
    snprintf(out, 0x40, "SceIdleCpu%u", tid - 100u);
    return 0;
}

int kernel_dynlib_handle(pid_t pid, const char *name, uint32_t *handle)
{
    (void)pid, (void)name;
    *handle = 1;
    return 0;
}

intptr_t kernel_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym)
{
    (void)pid, (void)handle;
    if (!strcmp(sym, "sceKernelGetCpuUsage"))
        return (intptr_t)fake_usage;
    if (!strcmp(sym, "sceKernelGetThreadName"))
        return (intptr_t)fake_name;
    return 0; /* the other readings: the console did not say */
}

/* `secs` seconds pass with every core `busy` (0..1) of the time */
static void pass(double secs, double busy)
{
    clock_s += secs;
    for (int c = 0; c < 8; c++)
        idle_s[c] += secs * (1.0 - busy);
}

int main(void)
{
    struct ng_sensors s;
    clock_s = 1000;
    ng_sensors_start();
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == -1 && s.cpu_c == -1 && s.power_w == -1); /* the first sample has no sample before it */
    /* a game: one sample a second, the CPU 80 % busy */
    for (int i = 0; i < 5; i++) {
        pass(1, 0.8);
        ng_sensors_sample(&s);
        EXPECT(s.cpu_pct == 80);
    }
    /* a tick that took its time (files, a hold of the game): still the share of that interval */
    pass(3, 0.5);
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == 50);
    /* the game closed: 10 minutes at the home screen with no sample, the CPU 5 % busy. Then the next game, the CPU
     * 80 % busy in its first second. Its first sample is not the mean of the 10 minutes: no value, and the second
     * sample is that second's */
    pass(600, 0.05);
    pass(1, 0.8);
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == -1);
    if (s.cpu_pct != -1)
        printf("  the first sample after 10 minutes without one: cpu_pct %d (the CPU is 80 %% busy)\n", s.cpu_pct);
    pass(1, 0.8);
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == 80);
    /* the 10 s between two tries of the core in one game: the same */
    pass(10, 0.2);
    pass(1, 0.9);
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == -1);
    pass(1, 0.9);
    ng_sensors_sample(&s);
    EXPECT(s.cpu_pct == 90);
    printf("%s sensors_test\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
