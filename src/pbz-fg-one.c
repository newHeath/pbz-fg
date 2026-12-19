/* pbz-fg-one.c - Single one-shot PS5 payload for Phantom Blade Zero (PPSA34579) 4K 60fps HDR10 MVFG.
 * Send ONCE before launching Phantom Blade Zero:
 *   1. Arms the startup RegisterBuffers2 swapchain hook and waits for PPSA34579 launch.
 *   2. Waits 10 s after swapchain registration for UE5's renderer to initialize.
 *   3. Automatically injects native 10-bit HDR10 MVFG (pbz-mvfg).
 * v0.3: native PS5 notifications for loaded / game detected / active.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int pbz_m2inj_main(void);
extern int pbz_m3b3c_main(void);

typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t*, size_t, int);

static void pbz_notify(const char *msg)
{
    notify_request_t req;
    memset(&req, 0, sizeof req);
    strncpy(req.message, msg, sizeof req.message - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

static int pbz_file_has(const char *path, const char *needle)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, f))
    {
        if (strstr(line, needle))
        {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

int main(void) {
    unlink("/data/pbz-fg-off");
    unlink("/data/pbz-mvfg-off");
    unlink("/data/pbz-lsfg-run.txt");

    pbz_notify("PBZ FG v0.3 loaded - launch Phantom Blade Zero");
    printf("pbz-fg: [1/2] arming startup swapchain hook (send before launching PPSA34579)...\n");
    fflush(stdout);
    int r1 = pbz_m2inj_main();
    if (r1 != 0) {
        printf("pbz-fg: m2inj returned %d (if game is already running with hook installed, continuing to inject...)\n", r1);
        fflush(stdout);
        pbz_notify("PBZ FG v0.3: startup hook already present - continuing");
    } else {
        printf("pbz-fg: [2/2] swapchain captured! Waiting 30 s for game load before injecting MVFG...\n");
        fflush(stdout);
        pbz_notify("PBZ FG v0.3: game detected - injecting in 30s");
        sleep(30);
    }

    const int r2 = pbz_m3b3c_main();
    if (r2 == 0) {
        int ready = 0;
        for (int i = 0; i < 90; i++) {
            if (pbz_file_has("/data/pbz-lsfg-run.txt", "mvfg: ON")) {
                ready = 1;
                break;
            }
            sleep(1);
        }
        if (ready)
            pbz_notify("PBZ FG v0.3 active - Quality mode + Motion Blur Off");
        else
            pbz_notify("PBZ FG v0.3 injected - waiting for gameplay (check /data/pbz-worker.txt)");
    } else {
        pbz_notify("PBZ FG v0.3: injection failed - check /data/pbz-worker.txt");
    }
    return r2;
}
