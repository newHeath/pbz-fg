/* blackbox.c - the loader's log that survives a console crash (see blackbox.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "blackbox.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char file[200], prev[200];
static size_t limit = NG_BB_LIMIT;

void ng_bb_init(const char *dir)
{
    file[0] = prev[0] = 0;
    if (!dir || !dir[0])
        return;
    if (snprintf(file, sizeof file, "%s/" NG_BB_FILE, dir) >= (int)sizeof file ||
        snprintf(prev, sizeof prev, "%s/" NG_BB_PREV, dir) >= (int)sizeof prev)
        file[0] = prev[0] = 0;
}

void ng_bb_limit(size_t bytes)
{
    limit = bytes ? bytes : NG_BB_LIMIT;
}

long long ng_bb_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000ll + t.tv_nsec / 1000000;
}

static void line_out(int sync, const char *fmt, va_list ap)
{
    if (!file[0])
        return;
    char line[512];
    const time_t now = time(NULL);
    struct tm tm;
    char wall[32] = "?";
    if (gmtime_r(&now, &tm))
        strftime(wall, sizeof wall, "%Y-%m-%d %H:%M:%S", &tm);
    int n = snprintf(line, sizeof line, "%lld ms %s ", ng_bb_ms(), wall);
    if (n < 0 || n >= (int)sizeof line - 2)
        return;
    const int k = vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    if (k < 0)
        return;
    n += k;
    if (n > (int)sizeof line - 2) /* cut: the line end stays */
        n = (int)sizeof line - 2;
    line[n++] = '\n';

    int fd = open(file, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0 && (size_t)st.st_size + (size_t)n > limit) {
        /* full: it becomes the file before (that one is dropped), and a new one begins with this line. Lines written
         * without fsync go to the disk first: the next fsync is on the new file */
        fsync(fd);
        close(fd);
        /* a failed rename leaves this file where it is: it grows on, never emptied (its lines are the newest) */
        const int moved = rename(file, prev) == 0;
        fd = open(file, O_WRONLY | O_CREAT | O_APPEND | (moved ? O_TRUNC : 0), 0666);
        if (fd < 0)
            return;
    }
    (void)!write(fd, line, (size_t)n);
    if (sync)
        fsync(fd); /* on the disk before the loader goes on: the point of this log. With it the lines before */
    close(fd);
}

void ng_bb(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    line_out(1, fmt, ap);
    va_end(ap);
}

void ng_bb_nosync(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    line_out(0, fmt, ap);
    va_end(ap);
}
