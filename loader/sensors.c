/* loader/sensors.c - temperatures, fan, CPU use, GPU clock and power, read in the loader's own process.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The game's process may not make these calls (ps5-mvfg found: 0x80020002 there), so the loader samples and
 * hands the numbers on. The calls and what their answers mean follow ps5-mvfg's sensors.inc, which follows
 * PrefBar (X1NONs/PrefBar, GPL-3.0). CPU use = 100 % minus each core's idle thread's share of the time.
 */
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "sensors.h"

struct usage_time {
    int64_t sec, nsec;
};
struct usage_entry {
    int32_t lo_data;
    uint32_t tid;
    struct usage_time user, sys;
};
_Static_assert(sizeof(struct usage_entry) == 0x28, "sceKernelGetCpuUsage's entry is 0x28 bytes");

#define THREADS_MAX 3072
#define CORES 8
#define PAUSE_S 5.0 /* longer than this since the sample before: a pause in sampling, no interval of CPU use */

static struct usage_entry threads[THREADS_MAX];
static int (*cpu_temp)(int *);
static int (*soc_temp)(int, int *);
static int (*fan_duty)(uint16_t *, uint64_t *);
static int (*cpu_usage)(struct usage_entry *, int32_t *);
static int (*thread_name)(uint32_t, char *);
static int (*soc_clock)(uint32_t *);
static int (*soc_power)(uint32_t *);
static unsigned idle_known;       /* one bit for each core whose idle thread is found */
static uint32_t idle_tid[CORES];
static double idle_before[CORES], time_before;
static int cpu_pct = -1;

/* a function of this process's libkernel, by name (the fan duty is only in libkernel_sys) */
static void *symbol(const char *name)
{
    static const char *const libs[] = { "libkernel_sys.sprx", "libkernel.sprx", "libkernel_web.sprx" };
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        uint32_t handle = 0;
        if (kernel_dynlib_handle(getpid(), libs[i], &handle) == 0) {
            const intptr_t at = kernel_dynlib_dlsym(getpid(), handle, name);
            if (at)
                return (void *)at;
        }
    }
    return NULL;
}

void ng_sensors_start(void)
{
    cpu_temp = (int (*)(int *))symbol("sceKernelGetCpuTemperature");
    soc_temp = (int (*)(int, int *))symbol("sceKernelGetSocSensorTemperature");
    fan_duty = (int (*)(uint16_t *, uint64_t *))symbol("sceKernelGetCurrentFanDuty");
    cpu_usage = (int (*)(struct usage_entry *, int32_t *))symbol("sceKernelGetCpuUsage");
    thread_name = (int (*)(uint32_t, char *))symbol("sceKernelGetThreadName");
    soc_clock = (int (*)(uint32_t *))symbol("sceKernelGetSocClock");
    soc_power = (int (*)(uint32_t *))symbol("sceKernelGetSocPowerConsumption");
    time_before = 0;
    idle_known = 0;
    cpu_pct = -1;
}

static void sample_cpu_use(void)
{
    int32_t n = THREADS_MAX;
    if (cpu_usage(threads, &n) != 0 || n <= 0)
        return;
    if (n > THREADS_MAX)
        n = THREADS_MAX;
    if (idle_known != (1u << CORES) - 1 && thread_name) /* each core's idle thread, until all are known */
        for (int i = 0; i < n; i++) {
            char name[0x40] = { 0 };
            if (thread_name(threads[i].tid, name) != 0 || strncmp(name, "SceIdleCpu", 10) != 0 || name[10] < '0' ||
                name[10] >= '0' + CORES || name[11])
                continue;
            const int core = name[10] - '0';
            if (!(idle_known & (1u << core)))
                idle_tid[core] = threads[i].tid, idle_known |= 1u << core;
        }
    double idle[CORES] = { 0 };
    unsigned seen = 0;
    for (int core = 0; core < CORES; core++)
        if (idle_known & (1u << core))
            for (int i = 0; i < n; i++)
                if (threads[i].tid == idle_tid[core]) {
                    const struct usage_entry *t = &threads[i];
                    idle[core] = (double)(t->user.sec + t->sys.sec) + (double)(t->user.nsec + t->sys.nsec) * 1e-9;
                    seen |= 1u << core;
                    break;
                }
    idle_known = seen; /* a core whose idle thread is gone is looked for again */
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const double now = (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    /* The loader samples only while NG's core is in a game. Over the time between two games, or between two tries of
     * the core, the share would be the mean of that whole time, not of the last second: a pause in sampling is not
     * one long interval. No value then, and the next sample counts from here */
    if (time_before > 0 && now - time_before > PAUSE_S) {
        cpu_pct = -1;
    } else if (time_before > 0 && now - time_before > 0.2) {
        double busy = 0;
        int cores = 0;
        for (int core = 0; core < CORES; core++)
            if (seen & (1u << core)) {
                double share = (idle[core] - idle_before[core]) / (now - time_before);
                share = share < 0 ? 0 : share > 1 ? 1 : share;
                busy += 1.0 - share, cores++;
            }
        cpu_pct = cores ? (int)(busy * 100.0 / cores + 0.5) : -1;
    }
    memcpy(idle_before, idle, sizeof idle);
    time_before = now;
}

void ng_sensors_sample(struct ng_sensors *out)
{
    int v = 0;
    *out = (struct ng_sensors){ -1, -1, -1, -1, -1, -1 };
    if (cpu_temp && cpu_temp(&v) == 0 && v > 0 && v < 150)
        out->cpu_c = v;
    if (soc_temp && soc_temp(0, &v) == 0 && v > 0 && v < 150)
        out->soc_c = v;
    uint16_t duty = 0;
    uint64_t chassis = 0;
    if (fan_duty && fan_duty(&duty, &chassis) == 0 && duty <= 1024u)
        out->fan_pct = (int)(((uint32_t)duty * 100u + 512u) / 1024u); /* a Q10 duty */
    uint32_t domain[32] = { 0 };
    if (soc_clock && soc_clock(domain) == 0 && domain[20] >= 100u && domain[20] <= 5000u)
        out->gpu_mhz = (int)domain[20];
    uint32_t lane[28] = { 0 };
    if (soc_power && soc_power(lane) == 0) {
        uint64_t mw = 0;
        for (int i = 0; i < 8; i++)
            mw += lane[i * 3];
        if (mw > 0 && mw < 1000000u)
            out->power_w = (int)(mw / 1000u);
    }
    if (cpu_usage)
        sample_cpu_use();
    out->cpu_pct = cpu_pct;
}
