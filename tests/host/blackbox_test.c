/* blackbox_test.c - loader/blackbox.c: the log that survives a console crash. Each line carries the two clocks, is in
 * the file when ng_bb returns, and the file stays small (one file before it kept).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   blackbox_test <scratch folder>
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../loader/blackbox.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

static char cur[400], prev[400];

static long size_of(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

static int text_of(const char *p, char *buf, size_t cap)
{
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    const size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    snprintf(cur, sizeof cur, "%s/" NG_BB_FILE, argv[1]);
    snprintf(prev, sizeof prev, "%s/" NG_BB_PREV, argv[1]);
    unlink(cur);
    unlink(prev);
    static char t[200000];

    /* before ng_bb_init, and with no folder: nothing is written anywhere */
    ng_bb("not written");
    ng_bb_init("");
    ng_bb("not written");
    EXPECT(size_of(cur) < 0);

    /* a line: "<ms> ms <YYYY-MM-DD HH:MM:SS> <text>\n", in the file at once */
    ng_bb_init(argv[1]);
    const long long ms = ng_bb_ms();
    ng_bb("about to stop pid %d", 77);
    EXPECT(text_of(cur, t, sizeof t) > 0);
    long long got = -1;
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, pid = 0, end = 0;
    EXPECT(sscanf(t, "%lld ms %d-%d-%d %d:%d:%d about to stop pid %d%n", &got, &y, &mo, &d, &h, &mi, &s, &pid, &end) == 8);
    EXPECT(got >= ms && got - ms < 5000 && y >= 2024 && mo >= 1 && mo <= 12 && pid == 77 && !strcmp(t + end, "\n"));
    /* appended, one line each, the clock does not go back */
    ng_bb("second");
    ng_bb("third");
    EXPECT(text_of(cur, t, sizeof t) > 0 && strstr(t, " second\n") && strstr(t, " third\n") && strstr(t, " second\n") < strstr(t, " third\n"));
    {
        int lines = 0;
        long long last = -1, now = 0;
        for (char *c = t; c && *c; c = strchr(c, '\n') ? strchr(c, '\n') + 1 : NULL) {
            EXPECT(sscanf(c, "%lld ms", &now) == 1 && now >= last);
            last = now, lines++;
        }
        EXPECT(lines == 3);
    }
    /* a line without the fsync: the same form, in the file in its order */
    ng_bb_nosync("held stopped, step %d", 2);
    ng_bb("resumed");
    EXPECT(text_of(cur, t, sizeof t) > 0 && strstr(t, " third\n") < strstr(t, " held stopped, step 2\n") &&
           strstr(t, " held stopped, step 2\n") < strstr(t, " resumed\n"));
    {
        long long now = 0;
        EXPECT(sscanf(strstr(t, " third\n") + 7, "%lld ms %d-%d-%d %d:%d:%d held stopped", &now, &y, &mo, &d, &h, &mi, &s) == 7);
    }

    /* a text longer than a line: cut, the line end kept */
    {
        char longer[1200];
        memset(longer, 'x', sizeof longer - 1);
        longer[sizeof longer - 1] = 0;
        unlink(cur);
        ng_bb("%s", longer);
        EXPECT(text_of(cur, t, sizeof t) > 0 && strlen(t) < 600 && t[strlen(t) - 1] == '\n' && strchr(t, '\n') == t + strlen(t) - 1);
    }

    /* the size limit: the full file becomes the one before, a new one begins; never more than the limit, and at most
     * these two files */
    unlink(cur);
    ng_bb_limit(1000);
    for (int i = 0; i < 100; i++)
        ng_bb("line %03d of the size test", i);
    EXPECT(size_of(cur) > 0 && size_of(cur) <= 1000 && size_of(prev) > 900 && size_of(prev) <= 1000);
    EXPECT(text_of(cur, t, sizeof t) > 0 && strstr(t, "line 099 of the size test\n"));
    EXPECT(text_of(prev, t, sizeof t) > 0 && !strstr(t, "line 000 ") && !strstr(t, "line 099 "));
    /* the one before holds the lines just before the current file's first */
    {
        char first[64];
        int n = -1;
        EXPECT(text_of(cur, t, sizeof t) > 0 && sscanf(strstr(t, "line "), "line %d", &n) == 1);
        snprintf(first, sizeof first, "line %03d of", n - 1);
        EXPECT(text_of(prev, t, sizeof t) > 0 && strstr(t, first));
    }
    /* a rename that fails (the name of the one before is a folder with a file in it): the full file is not emptied,
     * the new line goes on its end */
    {
        char inside[440];
        unlink(prev);
        mkdir(prev, 0777);
        snprintf(inside, sizeof inside, "%s/keep", prev);
        FILE *k = fopen(inside, "w");
        if (k)
            fclose(k);
        const long before = size_of(cur);
        ng_bb_limit((size_t)before); /* full: the next line rotates */
        ng_bb("line after a failed rotation");
        EXPECT(before > 0 && size_of(cur) > before && text_of(cur, t, sizeof t) > 0 &&
               strstr(t, "line 099 of the size test\n") && strstr(t, " line after a failed rotation\n"));
        unlink(inside);
        rmdir(prev);
        unlink(cur);
    }
    /* the default limit is 64 KiB */
    ng_bb_limit(0);
    unlink(cur);
    unlink(prev);
    for (int i = 0; i < 2000; i++)
        ng_bb("line %04d, about sixty bytes of text in each of these lines", i);
    EXPECT(size_of(cur) <= (long)NG_BB_LIMIT && size_of(prev) > (long)NG_BB_LIMIT - 200 && size_of(prev) <= (long)NG_BB_LIMIT);

    if (fails)
        return 1;
    printf("ok blackbox_test\n");
    return 0;
}
