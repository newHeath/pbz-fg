/* pbz-m2inj.c - launch-time RegisterBuffers2 hook tester for PPSA34579 (Phantom Blade Zero).
 * Appends 4 extra 4K display buffers at startup and dumps the game's buffer records,
 * SceVideoOutBufferAttribute2 (SDR8 vs HDR10), and free direct memory.
 */
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include <ps5/kernel.h>
#include <ps5/klog.h>
#include <ps5/mdbg.h>

#include "reghook_blob.h"
#include "reg_shared.h"

#define TITLE_ID "PPSA34579"
#define AUTHID_DEBUGGER UINT64_C(0x4800000000010003)
#define VA_REG_STUB  0x9058800u
#define VA_REG_GOT   0xb9812b8u
#define VA_CAVE      0x905e400u
#define VA_CAVE_END  0x905f400u
#define VA_DATA      0xbf96000u
#define VA_EBOOT_END 0xbf98000u
#define BUF_BYTES    33423360ULL
#define NBUF         4
#define POLL_MS      30
#define WAIT_LAUNCH_S 120
#define WAIT_REG_S   90

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fputs(line, stdout);
    fflush(stdout);
    klog_printf("pbz-m2inj: %s", line);
}
static void sleep_ms(long ms) {
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}
static void raise_rights(void) {
    static const uint8_t caps[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    const pid_t self = getpid();
    if (kernel_get_ucred_authid(self) != AUTHID_DEBUGGER) {
        (void)kernel_set_ucred_authid(self, AUTHID_DEBUGGER);
        (void)kernel_set_ucred_caps(self, caps);
    }
}
static pid_t find_game(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t len = 0;
    if (sysctl(mib, 4, NULL, &len, NULL, 0) != 0 || len == 0)
        return -1;
    len += len / 4;
    uint8_t *buf = malloc(len);
    if (!buf || sysctl(mib, 4, buf, &len, NULL, 0) != 0) {
        free(buf);
        return -1;
    }
    pid_t found = 0;
    for (uint8_t *p = buf; p + sizeof(int) <= buf + len;) {
        const struct kinfo_proc *ki = (const struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        app_info_t ai;
        memset(&ai, 0, sizeof(ai));
        if (sceKernelGetAppInfo(ki->ki_pid, &ai) == 0 && strstr(ki->ki_comm, "eboot") != NULL)
            for (size_t o = 0; o + 9 <= sizeof(ai); o++)
                if (memcmp((const char *)&ai + o, TITLE_ID, 9) == 0)
                    found = ki->ki_pid;
        p += ki->ki_structsize;
    }
    free(buf);
    return found;
}
static int proc_alive(pid_t pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid};
    static unsigned char buf[8192];
    size_t len = sizeof(buf);
    return (sysctl(mib, 4, buf, &len, NULL, 0) == 0 && len != 0 && ((struct kinfo_proc *)buf)->ki_pid == pid);
}
static int proc_stopped(pid_t pid) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid};
    static unsigned char buf[8192];
    size_t len = sizeof(buf);
    if (sysctl(mib, 4, buf, &len, NULL, 0) != 0 || len == 0)
        return -1;
    return ((struct kinfo_proc *)buf)->ki_stat == 4;
}
static int rd(pid_t pid, uintptr_t addr, void *dst, size_t n) {
    memset(dst, 0, n);
    return mdbg_copyout(pid, (intptr_t)addr, dst, n);
}
static int wr(pid_t pid, uintptr_t addr, const void *src, size_t n) {
    uint8_t *back = malloc(n);
    if (!back)
        return -1;
    int ok = (kernel_proc_copyin(pid, src, (intptr_t)addr, n) == 0 && rd(pid, addr, back, n) == 0 &&
              memcmp(back, src, n) == 0);
    if (!ok)
        ok = (mdbg_copyin(pid, src, (intptr_t)addr, n) == 0 && rd(pid, addr, back, n) == 0 && memcmp(back, src, n) == 0);
    free(back);
    return ok ? 0 : -1;
}
static int set_got(pid_t pid, uintptr_t got, uint64_t value) {
    int stopped = (kill(pid, SIGSTOP) == 0);
    if (stopped)
        for (int i = 0; i < 50 && proc_stopped(pid) != 1; i++)
            sleep_ms(2);
    const int r = wr(pid, got, &value, 8);
    if (stopped)
        for (int i = 0; i < 10; i++) {
            kill(pid, SIGCONT);
            sleep_ms(3);
            if (proc_stopped(pid) == 0)
                break;
        }
    return r;
}
static uintptr_t lib_sym(pid_t pid, const char *const *libs, int nlibs, const char *sym) {
    for (int i = 0; i < nlibs; i++) {
        uint32_t h = 0;
        if (kernel_dynlib_handle(pid, libs[i], &h) == 0) {
            const intptr_t a = kernel_dynlib_dlsym(pid, h, sym);
            if (a)
                return (uintptr_t)a;
        }
    }
    return 0;
}

static int try_install(pid_t pid, uintptr_t *data_out) {
    const uintptr_t base = (uintptr_t)kernel_dynlib_mapbase_addr(pid, 0);
    if (!base)
        return 0;
    uint8_t stub[6];
    if (rd(pid, base + VA_REG_STUB, stub, 6) != 0 || stub[0] != 0xff || stub[1] != 0x25)
        return 0;
    int32_t disp = 0;
    memcpy(&disp, stub + 2, 4);
    const uintptr_t got = base + VA_REG_STUB + 6 + (intptr_t)disp;
    if (got != base + VA_REG_GOT)
        return 0;
    const uintptr_t cave = base + VA_CAVE, data = base + VA_DATA;
    uint64_t cur = 0;
    if (rd(pid, got, &cur, 8) != 0)
        return 0;
    *data_out = data;
    if (cur == cave)
        return 1;
    if (!cur || (cur >= base && cur < base + VA_EBOOT_END))
        return 0;

    const char *const kl[] = {"libkernel.sprx", "libkernel_sys.sprx", "libkernel_web.sprx"};
    const uintptr_t fa = lib_sym(pid, kl, 3, "sceKernelAllocateDirectMemory");
    const uintptr_t fm = lib_sym(pid, kl, 3, "sceKernelMapDirectMemory");
    const uintptr_t fmm = lib_sym(pid, kl, 3, "mmap");
    const uintptr_t fdms = lib_sym(pid, kl, 3, "sceKernelGetDirectMemorySize");
    const uintptr_t fav = lib_sym(pid, kl, 3, "sceKernelAvailableDirectMemorySize");
    if (!fa || !fm)
        return 0;

    static uint8_t blob[VA_CAVE_END - VA_CAVE];
    if (reghook_blob_len > sizeof(blob)) {
        out("ABORT: reghook_blob_len %u > cave %zu\n", reghook_blob_len, sizeof(blob));
        return -1;
    }
    memcpy(blob, reghook_blob, reghook_blob_len);
    int nph = 0;
    for (unsigned i = 0; i + 8 <= reghook_blob_len; i++) {
        uint64_t v;
        memcpy(&v, blob + i, 8);
        if (v == REG_PLACEHOLDER) {
            uint64_t da = data;
            memcpy(blob + i, &da, 8);
            nph++;
        }
    }
    if (nph < 1) {
        out("ABORT: placeholder x%d\n", nph);
        return -1;
    }
    out("blob placeholders patched: %d\n", nph);
    struct reg_shared s;
    memset(&s, 0, sizeof(s));
    s.magic = REG_MAGIC;
    s.orig_register = cur;
    s.fn_alloc = fa;
    s.fn_map = fm;
    s.fn_mmap = fmm;
    s.fn_dms = fdms;
    s.fn_avail = fav;
    s.want_expand = 1;
    s.nbuf = NBUF;
    s.buf_bytes = BUF_BYTES;
    s.want_mod_region = 0;
    s.mod_mem_type = 12;
    if (wr(pid, data, &s, sizeof(s)) != 0 || wr(pid, cave, blob, reghook_blob_len) != 0)
        return 0;
    if (set_got(pid, got, cave) != 0)
        return 0;
    out("hooked %s pid %d (base %#lx)\n", TITLE_ID, pid, (unsigned long)base);
    return 1;
}

int main(void) {
    out("pbz-m2inj: waiting up to %d s for fresh %s launch...\n", WAIT_LAUNCH_S, TITLE_ID);
    raise_rights();
    if (find_game() > 0) {
        out("%s is already running. Close it first, then send this again.\n", TITLE_ID);
        return 1;
    }
    pid_t hooked = 0;
    uintptr_t data = 0;
    const int iters = WAIT_LAUNCH_S * 1000 / POLL_MS;
    for (int i = 0; i < iters && !hooked; i++) {
        pid_t pid = find_game();
        const int t = pid > 0 ? try_install(pid, &data) : 0;
        if (t < 0)
            return 2;
        if (t > 0)
            hooked = pid;
        else
            sleep_ms(POLL_MS);
        if (i % (8000 / POLL_MS) == (8000 / POLL_MS) - 1)
            out("...waiting for %s launch (%ds)\n", TITLE_ID, (i + 1) * POLL_MS / 1000);
    }
    if (!hooked) {
        out("no %s process became hookable in time\n", TITLE_ID);
        return 1;
    }
    out("waiting for startup RegisterBuffers2 (up to %d s)...\n", WAIT_REG_S);
    struct reg_shared s;
    const int riters = WAIT_REG_S * 1000 / POLL_MS;
    for (int i = 0; i < riters; i++) {
        if (!proc_alive(hooked)) {
            out("process ended before registering\n");
            return 1;
        }
        rd(hooked, data, &s, sizeof(s));
        if (s.seen_calls > 0 && (s.expanded || s.fallback))
            break;
        sleep_ms(POLL_MS);
    }
    rd(hooked, data, &s, sizeof(s));
    out("seen_calls %lu | handle %#lx set %lu start %lu count %lu attr %#lx | game_bufs %#lx %#lx\n",
        (unsigned long)s.seen_calls, (unsigned long)s.last[0], (unsigned long)s.last[1],
        (unsigned long)s.last[2], (unsigned long)s.last[3], (unsigned long)s.last[4],
        (unsigned long)s.game_bufs[0], (unsigned long)s.game_bufs[1]);
    for (int i = 0; i < NBUF; i++)
        out("  our buf[%d] alloc_rc %ld phys %#lx map_rc %ld virt %#lx\n", i, (long)s.alloc_rc[i],
            (unsigned long)s.buf_phys[i], (long)s.map_rc[i], (unsigned long)s.buf_virt[i]);
    out("dms %#llx (%lld MiB) avail_rc %#lx avail_size %#llx (%lld MiB) avail_phys %#llx\n",
        (unsigned long long)s.dms, (long long)(s.dms >> 20), (unsigned long)(uint64_t)s.avail_rc,
        (unsigned long long)s.avail_size, (long long)(s.avail_size >> 20), (unsigned long long)s.avail_phys);
    out("raw_attr[0..3]: %#018lx %#018lx %#018lx %#018lx\n",
        (unsigned long)s.raw_attr[0], (unsigned long)s.raw_attr[1],
        (unsigned long)s.raw_attr[2], (unsigned long)s.raw_attr[3]);
    out("combined registration: expanded %lu count %lu our_start %lu rc %#lx (%ld) fallback %lu\n",
        (unsigned long)s.expanded, (unsigned long)s.final_count, (unsigned long)s.our_start,
        (unsigned long)(uint64_t)s.expand_rc, (long)s.expand_rc, (unsigned long)s.fallback);
    out("pbz-m2inj: done\n");
    return 0;
}
