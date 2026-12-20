/* web_test.c - loader/web.c on the PC: its pieces, and the server itself answering over the loopback.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   web_test <dir>                           the tests; <dir> gets the files (settings.txt, status.txt, the code)
 *   web_test --serve <dir> <port> [picture]  the page served from <dir> until the program is ended, for a look at it
 *                                            in a browser ([picture]: build/text_sunset.bin, the page's logo)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "../../common/ng_patch.h"
#include "../../loader/preset.h"
#include "../../loader/web.h"

static int fails;
#define EXPECT(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++; \
        } \
    } while (0)

static char dir[160], settings[200];
static long long skew; /* added to the clock: the test's way past the server's time limits */
static int port;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000 + skew;
}

static int load(struct ng_cfg *cfg)
{
    return ng_settings_load(settings, cfg, NG_MODEL_PRO);
}

static int live(char *out, size_t cap)
{
    return snprintf(out, cap, "\"game\":\"running\",\"fps\":[40.0,120.0],");
}

static void fill(void *out, size_t n)
{
    static unsigned v = 482913u; /* the first code of a new folder: 482913 */
    for (size_t i = 0; i < n; i++)
        ((unsigned char *)out)[i] = (unsigned char)(v >> (8 * (i & 3)));
    v += 7;
}

static uint32_t picture[4 + 256 + 8];
static struct ng_web_host host = { dir, "1.0.0-test", "release", NULL, 0, load, live, now_ms, fill };

static void put(const char *name, const char *text, size_t len)
{
    char path[240];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(text, 1, len, f) != len || fclose(f) != 0) {
        printf("cannot write %s\n", path);
        exit(2);
    }
}

static size_t get(const char *name, char *out, size_t cap)
{
    char path[240];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    const size_t n = f ? fread(out, 1, cap - 1, f) : 0;
    if (f)
        fclose(f);
    out[n] = 0;
    return n;
}

/* --- a client: one request, the whole answer (the server closes when it has sent it) --- */
static char reply[400000];
static size_t reply_len;

static int dial(void)
{
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_port = htons((uint16_t)port), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s < 0 || connect(s, (const struct sockaddr *)&a, sizeof a) != 0) {
        if (s >= 0)
            close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    return s;
}

/* the status of the answer (0 = none came in `passes` looks), its body at *body */
static int ask(const char *req, int passes, const char **body, size_t *body_len)
{
    reply_len = 0, reply[0] = 0;
    const int s = dial();
    if (s < 0)
        return -1;
    int closed = send(s, req, strlen(req), MSG_NOSIGNAL) != (ssize_t)strlen(req);
    for (int i = 0; i < passes && !closed; i++) {
        ng_web_poll();
        const ssize_t n = recv(s, reply + reply_len, sizeof reply - 1 - reply_len, 0);
        if (n > 0)
            reply_len += (size_t)n;
        else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            closed = 1;
        else
            usleep(300);
    }
    close(s);
    reply[reply_len] = 0;
    const char *b = reply_len ? strstr(reply, "\r\n\r\n") : NULL;
    if (body)
        *body = b ? b + 4 : reply;
    if (body_len)
        *body_len = b ? reply_len - (size_t)(b + 4 - reply) : 0;
    return closed && !strncmp(reply, "HTTP/1.1 ", 9) ? atoi(reply + 9) : 0;
}

#define GET(path) "GET " path " HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept-Encoding: gzip, deflate\r\n\r\n"
#define POST(path) "POST " path " HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\n\r\n"

/* --- the pieces --- */
static void parse_tests(void)
{
    struct ng_web_req q;
    const char *t = "GET / HTTP/1.1\r\nHost: x\r\nAccept-Encoding: br, GZIP\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && q.method == NG_WEB_GET && !strcmp(q.path, "/") && q.gzip && !q.key[0]);
    EXPECT(ng_web_parse(t, (unsigned)strlen(t) - 1, &q) == 0 && ng_web_parse(t, 3, &q) == 0 && ng_web_parse(t, 0, &q) == 0);
    t = "POST /api/set?k=123456&name=web_port&value=-12&x=1 HTTP/1.0\r\naccept-encoding:identity\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && q.method == NG_WEB_POST && !strcmp(q.path, "/api/set") && !q.gzip);
    EXPECT(!strcmp(q.key, "123456") && !strcmp(q.name, "web_port") && !strcmp(q.value, "-12"));
    /* what is not a code, a name, a number: left out, never passed on */
    t = "GET /api/state?k=12345&name=Sharpen&value=4x HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && !q.key[0] && !q.name[0] && !q.value[0] && !strcmp(q.path, "/api/state"));
    t = "GET /api/state?k=1234567&name=a%20b&value=- HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && !q.key[0] && !q.name[0] && !q.value[0]);
    t = "GET /api/state?k=12345a&value=12345678901234567890 HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && !q.key[0] && !q.value[0]);
    /* a path with anything else in it, or too long: none this server has */
    t = "GET /../data/x%00 HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && !q.path[0]);
    t = "GET /a/very/long/path/that/does/not/fit HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && !q.path[0]);
    t = "DELETE /api/set HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == 1 && q.method == NG_WEB_OTHER);
    /* not HTTP */
    t = "GET /\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == -1);
    t = "hello there\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == -1);
    t = "GET  HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == -1);
    t = "GET x HTTP/1.1\r\n\r\n";
    EXPECT(ng_web_parse(t, (unsigned)strlen(t), &q) == -1);
    static char big[NG_WEB_REQ_MAX + 8];
    memset(big, 'a', sizeof big);
    memcpy(big, "GET /", 5);
    EXPECT(ng_web_parse(big, NG_WEB_REQ_MAX - 1, &q) == 0 && ng_web_parse(big, NG_WEB_REQ_MAX, &q) == -1);

    int v = -1;
    const char *why = "";
    EXPECT(ng_web_check("sharpen", "40", &v, &why) == 0 && v == 40);
    EXPECT(ng_web_check("web_port", "65535", &v, &why) == 0 && v == 65535);
    EXPECT(ng_web_check("sharpen", "101", &v, &why) != 0 && strstr(why, "range"));
    EXPECT(ng_web_check("sharpen", "", &v, &why) != 0 && strstr(why, "number"));
    EXPECT(ng_web_check("nosuch", "1", &v, &why) != 0 && strstr(why, "no such"));
    EXPECT(ng_web_check("", "1", &v, &why) != 0 && strstr(why, "no such"));
#ifdef NG_DEBUG_BUILD
    EXPECT(ng_web_check("capture", "1", &v, &why) == 0 && v == 1);
#else
    EXPECT(ng_web_check("capture", "1", &v, &why) != 0 && strstr(why, "no such")); /* a DEBUG setting: not in this build */
    /* the logos are forced in a release build: the page cannot turn them off */
    EXPECT(ng_web_check("intro", "0", &v, &why) != 0 && strstr(why, "no such"));
    EXPECT(ng_web_check("pause_image", "0", &v, &why) != 0 && strstr(why, "no such"));
    EXPECT(ng_web_check("pause_image_style", "1", &v, &why) != 0 && strstr(why, "no such"));
#endif

    char url[64];
    EXPECT(ng_web_url(url, sizeof url, "192.168.1.20:8111", "482913") == 34 && !strcmp(url, "http://192.168.1.20:8111/?k=482913"));
    EXPECT(ng_web_url(url, sizeof url, "255.255.255.255:65535", "000000") == 38 && ng_web_url(url, 30, "192.168.1.20:8111", "482913") == 0);

    /* every setting at its longest value, the longest live text: the answer fits its place */
    static char out[NG_WEB_OUT_MAX];
    struct ng_cfg cfg;
    for (unsigned i = 0; i < ng_switch_count; i++)
        *(int32_t *)(void *)((char *)&cfg + ng_switch_table[i].offset) = -2147483647 - 1;
    static const char longest[] = "\"game\":\"a-state-of-forty-characters-or-so-is-long\",\"fps\":[1000.0,1000.0],";
    const int n = ng_web_state(out, sizeof out, &cfg, -1, "1.0.0-beta1-and-more", "release", longest);
    EXPECT(n > 0 && n < (int)sizeof out - 256 && out[n - 1] == '}' && out[n - 2] == '}' && (int)strlen(out) == n);
    EXPECT(strstr(out, "\"auth\":-1,\"game\"") && strstr(out, "\"s\":{\"") && strstr(out, "\"web_qr\":[-2147483648,"));
    EXPECT(ng_web_state(out, 64, &cfg, 1, "v", "release", "") == -1 && ng_web_state(out, (size_t)n, &cfg, -1, "1.0.0-beta1-and-more", "release", longest) == -1);
#ifdef NG_DEBUG_BUILD
    EXPECT(strstr(out, "\"capture\":[") != NULL);
#else
    EXPECT(strstr(out, "\"capture\":[") == NULL);
#endif

    /* the picture inside a core's image: found once, not found twice, not found cut short */
    static unsigned char img[4096];
    const uint32_t head[4] = { 0x3150474eu, 8u | 4u << 16, 5, 0 };
    memcpy(img + 1001, head, sizeof head);
    EXPECT(ng_web_picture(img, sizeof img, head[0], head[1], 16 + 1024 + 32) == img + 1001);
    EXPECT(ng_web_picture(img, 1001 + 1071, head[0], head[1], 16 + 1024 + 32) == NULL && ng_web_picture(img, sizeof img, head[0], 9u | 4u << 16, 1072) == NULL);
    memcpy(img + 2500, head, sizeof head);
    EXPECT(ng_web_picture(img, sizeof img, head[0], head[1], 16 + 1024 + 32) == NULL);
    EXPECT(ng_web_picture(img, 8, head[0], head[1], 16) == NULL && ng_web_picture(img, sizeof img, head[0], head[1], 0) == NULL);
}

/* --- the server --- */
static void server_tests(void)
{
    const char *body;
    size_t n;
    char file[20000], key[8], req[300];
    put("settings.txt", "preset=0\nsharpen=10\n", 20);
    static char status[10000];
    for (size_t i = 0; i < sizeof status; i++)
        status[i] = (char)('a' + i % 23);
    put("status.txt", status, sizeof status);
    picture[0] = 0x3150474eu, picture[1] = 8u | 4u << 16, picture[2] = 4;
    host.picture = (const unsigned char *)picture, host.picture_len = sizeof picture;

    EXPECT(!ng_web_on() && ng_web_opens() == 0);
    for (port = 18111; port < 18140 && ng_web_start(&host, port) != 0; port++)
        ng_web_stop();
    EXPECT(ng_web_on() && port < 18140);
    EXPECT(get("web-key.txt", key, sizeof key) == 7 && key[6] == '\n' && !strncmp(key, "482913", 6));
    key[6] = 0;

    /* the page: gzip as made at build time, only for a client that takes gzip */
    EXPECT(ask(GET("/"), 4000, &body, &n) == 200 && n == ng_webui_gz_len && !memcmp(body, ng_webui_gz, n));
    EXPECT(strstr(reply, "Content-Encoding: gzip\r\n") && strstr(reply, "Content-Type: text/html; charset=utf-8\r\n") &&
           strstr(reply, "Cache-Control: no-store\r\n") && strstr(reply, "Connection: close\r\n") && strstr(reply, "nosniff"));
    EXPECT(ask(GET("/index.html"), 4000, &body, &n) == 200 && n == ng_webui_gz_len);
    EXPECT(ask("GET / HTTP/1.1\r\nHost: x\r\n\r\n", 4000, &body, &n) == 406);
    EXPECT(ng_web_opens() == 0);
    snprintf(req, sizeof req, "GET /?k=%s HTTP/1.1\r\nAccept-Encoding: gzip\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 200 && ng_web_opens() == 1); /* the QR code's address */
    EXPECT(ask(GET("/logo.bin"), 4000, &body, &n) == 200 && n == sizeof picture && !memcmp(body, picture, n) && strstr(reply, "max-age="));

    /* the settings, without the code and with it */
    EXPECT(ask(GET("/api/state"), 4000, &body, &n) == 200 && strstr(body, "\"auth\":0,") && strstr(body, "\"sharpen\":[10,0]") &&
           strstr(body, "\"version\":\"1.0.0-test\"") && strstr(body, "\"game\":\"running\",\"fps\":[40.0,120.0],") && body[n - 1] == '}');
    snprintf(req, sizeof req, "GET /api/state?k=%s HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"auth\":1,"));

    /* a change: only with the code, only a setting of this build in its range; the file gets that one line */
    EXPECT(ask(POST("/api/set?name=sharpen&value=40"), 4000, &body, &n) == 403 && strstr(body, "\"error\":"));
    EXPECT(ask(POST("/api/set?k=000001&name=sharpen&value=40"), 4000, &body, &n) == 403);
    get("settings.txt", file, sizeof file);
    EXPECT(!strcmp(file, "preset=0\nsharpen=10\n"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=sharpen&value=40 HTTP/1.1\r\nContent-Length: 0\r\n\r\n", key);
    EXPECT(ng_web_changed() == 0); /* nothing was set so far */
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"auth\":1,") && strstr(body, "\"sharpen\":[40,0]"));
    EXPECT(ng_web_changed() == 1 && ng_web_changed() == 0); /* told once: the loader reads its settings anew */
    /* Write Report Off and On on the page between two looks of the loader: asked for, once. On alone, or an Off the
     * loader's look came after (its own read of the setting sees that turn), asks for nothing here */
    {
        char on[160], off[160];
        snprintf(on, sizeof on, "POST /api/set?k=%s&name=report&value=1 HTTP/1.1\r\nContent-Length: 0\r\n\r\n", key);
        snprintf(off, sizeof off, "POST /api/set?k=%s&name=report&value=0 HTTP/1.1\r\nContent-Length: 0\r\n\r\n", key);
        EXPECT(ng_web_report_asked() == 0);
        EXPECT(ask(on, 4000, &body, &n) == 200 && ng_web_report_asked() == 0);
        EXPECT(ask(off, 4000, &body, &n) == 200 && ask(on, 4000, &body, &n) == 200);
        EXPECT(ng_web_report_asked() == 1 && ng_web_report_asked() == 0);
        EXPECT(ask(off, 4000, &body, &n) == 200 && ng_web_report_asked() == 0);
        EXPECT(ask(on, 4000, &body, &n) == 200 && ng_web_report_asked() == 0);
        EXPECT(ask(off, 4000, &body, &n) == 200 && ask(off, 4000, &body, &n) == 200 && ask(on, 4000, &body, &n) == 200 &&
               ask(on, 4000, &body, &n) == 200 && ng_web_report_asked() == 1);
        EXPECT(ng_web_changed() == 1);
        put("settings.txt", "preset=0\nsharpen=40\n", 20); /* as the lines below expect it */
    }
    get("settings.txt", file, sizeof file);
    EXPECT(!strcmp(file, "preset=0\nsharpen=40\n"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=color&value=2 HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"color\":[2,0]"));
    get("settings.txt", file, sizeof file);
    EXPECT(!strcmp(file, "preset=0\nsharpen=40\ncolor=2\n"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=sharpen&value=101 HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 400 && strstr(body, "range"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=nosuch&value=1 HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 400 && strstr(body, "no such"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=sharpen HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 400);
    snprintf(req, sizeof req, "GET /api/set?k=%s&name=sharpen&value=5 HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 405); /* a link somebody opens changes nothing */
    EXPECT(ask(POST("/api/state"), 4000, &body, &n) == 405);
    get("settings.txt", file, sizeof file);
    EXPECT(!strcmp(file, "preset=0\nsharpen=40\ncolor=2\n"));

    /* the files: with the code; status.txt in pieces (longer than the server's buffer); no report yet, then each one */
    EXPECT(ask(GET("/status.txt"), 4000, &body, &n) == 403);
    snprintf(req, sizeof req, "GET /status.txt?k=%s HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 200 && n == sizeof status && !memcmp(body, status, n) && strstr(reply, "Content-Length: 10000\r\n"));
    snprintf(req, sizeof req, "GET /report.zip?k=%s HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 404);
    put("report.zip", "PK\x05\x06zip", 7);
    EXPECT(ask(req, 4000, &body, &n) == 200 && n == 7 && !memcmp(body, "PK\x05\x06zip", 7) && strstr(reply, "filename=\"report.zip\""));
    EXPECT(ask(GET("/report.zip"), 4000, &body, &n) == 403);
    snprintf(req, sizeof req, "GET /report-prev.zip?k=%s HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 404);
    put("report-prev.zip", "PK\x05\x06old", 7);
    EXPECT(ask(req, 4000, &body, &n) == 200 && n == 7 && !memcmp(body, "PK\x05\x06old", 7) && strstr(reply, "filename=\"report-prev.zip\""));
    EXPECT(ask(GET("/report-prev.zip"), 4000, &body, &n) == 403);

    /* what the server has no answer for */
    EXPECT(ask(GET("/nosuch"), 4000, &body, &n) == 404 && ask(GET("/settings.txt"), 4000, &body, &n) == 404 &&
           ask(GET("/web-key.txt"), 4000, &body, &n) == 404 && ask(GET("/../settings.txt"), 4000, &body, &n) == 404);
    EXPECT(ask("DELETE / HTTP/1.1\r\n\r\n", 4000, &body, &n) == 405 && ask("what is this\r\n\r\n", 4000, &body, &n) == 400);

    /* wrong codes: after NG_WEB_TRIES in a row none is taken for a minute, the right one neither */
    snprintf(req, sizeof req, "GET /api/state?k=%s HTTP/1.1\r\n\r\n", key);
    for (unsigned i = 0; i < NG_WEB_TRIES - 1; i++)
        EXPECT(ask(GET("/api/state?k=999999"), 4000, &body, &n) == 200 && strstr(body, "\"auth\":0,"));
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"auth\":1,")); /* a right one between: the count starts anew */
    for (unsigned i = 0; i < NG_WEB_TRIES; i++)
        EXPECT(ask(GET("/api/state?k=999999"), 4000, &body, &n) == 200 && strstr(body, "\"auth\":0,"));
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"auth\":-1,"));
    snprintf(req, sizeof req, "POST /api/set?k=%s&name=sharpen&value=41 HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 429);
    skew += NG_WEB_LOCK_MS - 2000;
    EXPECT(ask(req, 4000, &body, &n) == 429);
    skew += 2001;
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"sharpen\":[41,0]"));

    /* clients that say nothing hold every place, the next one waits; they are dropped after 5 s, it is served */
    int idle[NG_WEB_CLIENTS];
    for (unsigned i = 0; i < NG_WEB_CLIENTS; i++)
        idle[i] = dial();
    for (int i = 0; i < 50; i++)
        ng_web_poll();
    EXPECT(ask(GET("/api/state"), 60, &body, &n) == 0);
    skew += 5001;
    EXPECT(ask(GET("/api/state"), 4000, &body, &n) == 200);
    for (unsigned i = 0; i < NG_WEB_CLIENTS; i++) {
        char t[8];
        ng_web_poll();
        EXPECT(idle[i] >= 0 && recv(idle[i], t, sizeof t, 0) == 0); /* closed by the server */
        close(idle[i]);
    }
    /* a request in two pieces; and a client that leaves before its answer */
    {
        const int s = dial();
        const char *a = "GET /api/st", *b = "ate HTTP/1.1\r\n\r\n";
        char t[4096];
        ssize_t got = 0;
        EXPECT(send(s, a, strlen(a), MSG_NOSIGNAL) == (ssize_t)strlen(a));
        for (int i = 0; i < 20; i++)
            ng_web_poll();
        EXPECT(recv(s, t, sizeof t, 0) < 0);
        EXPECT(send(s, b, strlen(b), MSG_NOSIGNAL) == (ssize_t)strlen(b));
        for (int i = 0; i < 4000 && got <= 0; i++) {
            ng_web_poll();
            got = recv(s, t, sizeof t - 1, 0);
        }
        EXPECT(got > 12 && !strncmp(t, "HTTP/1.1 200", 12));
        close(s);
        const int gone = dial();
        snprintf(req, sizeof req, "GET /status.txt?k=%s HTTP/1.1\r\n\r\n", key);
        EXPECT(send(gone, req, strlen(req), MSG_NOSIGNAL) == (ssize_t)strlen(req));
        close(gone);
        for (int i = 0; i < 200; i++)
            ng_web_poll();
        EXPECT(ask(GET("/api/state"), 4000, &body, &n) == 200); /* the server lives */
    }

    /* the wait is a wait: about its time without a client, and it serves one that comes meanwhile */
    const long long t0 = now_ms();
    ng_web_wait(60);
    EXPECT(now_ms() - t0 >= 60 && now_ms() - t0 < 400);
    {
        const int s = dial();
        const char *a = GET("/api/state");
        char t[4096];
        EXPECT(send(s, a, strlen(a), MSG_NOSIGNAL) == (ssize_t)strlen(a));
        ng_web_wait(100);
        const ssize_t got = recv(s, t, sizeof t - 1, 0);
        EXPECT(got > 12 && !strncmp(t, "HTTP/1.1 200", 12));
        close(s);
    }

    /* the address for the screen: the QR code of http://<address>/?k=<code> (a PC without a network has none) */
    struct ng_webqr b, again;
    memset(&b, 0x55, sizeof b);
    b.frames = 1234;
    ng_web_qr(&b);
    EXPECT(b.frames == 1234);
    if (b.magic) {
        char url[64], want[40];
        uint8_t bits[NG_QR_BITS];
        const unsigned len = ng_web_url(url, sizeof url, b.addr, b.code);
        snprintf(want, sizeof want, ":%d", port);
        EXPECT(b.magic == NG_WEBQR_MAGIC && b.seq && !strcmp(b.code, key) && strstr(b.addr, want) && len && b.side == ng_qr_encode(url, len, bits) &&
               !memcmp(bits, b.bits, sizeof bits) && (b.side == 25 || b.side == 29));
        again = b;
        ng_web_qr(&again);
        EXPECT(!memcmp(&again, &b, sizeof b)); /* the same address: the same block, the same number */
        EXPECT(get("web.txt", file, sizeof file) > 0 && strstr(file, url) && strstr(file, "\n"));
    } else {
        printf("note: this PC has no network address: the QR block's content is not checked\n");
        EXPECT(b.seq == 0 && b.side == 0 && b.addr[0] == 0);
    }
    char st[400];
    EXPECT(ng_web_status(st, sizeof st) < (int)sizeof st && strstr(st, "web=the settings page listens on port") && !strstr(st, key) &&
           (!b.magic || !strstr(st, b.addr)) && st[strlen(st) - 1] == '\n');

    /* stopped: nothing listens, no block, the address file gone; started again: the same code */
    ng_web_stop();
    EXPECT(!ng_web_on() && dial() < 0);
    ng_web_qr(&b);
    EXPECT(b.magic == 0 && b.seq == 0 && b.frames == 1234 && get("web.txt", file, sizeof file) == 0);
    EXPECT(ng_web_status(st, sizeof st) > 0 && strstr(st, "web=off"));
    const long long t1 = now_ms();
    ng_web_wait(30); /* without a server: a sleep */
    EXPECT(now_ms() - t1 >= 30);
    EXPECT(ng_web_start(&host, port) == 0);
    snprintf(req, sizeof req, "GET /api/state?k=%s HTTP/1.1\r\n\r\n", key);
    EXPECT(ask(req, 4000, &body, &n) == 200 && strstr(body, "\"auth\":1,"));
    /* a port that is taken: not listening, and the loader's waits go on */
    const int other = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_port = htons((uint16_t)(port + 40)), a.sin_addr.s_addr = htonl(INADDR_ANY);
    EXPECT(bind(other, (const struct sockaddr *)&a, sizeof a) == 0 && listen(other, 1) == 0);
    EXPECT(ng_web_start(&host, port + 40) == -1 && ng_web_on());
    ng_web_wait(20);
    EXPECT(ng_web_status(st, sizeof st) > 0 && strstr(st, "could not be taken"));
    close(other);
    skew += 5001; /* asked again after 5 s: now it is free */
    ng_web_wait(20);
    EXPECT(ng_web_status(st, sizeof st) > 0 && strstr(st, "listens on port"));
    ng_web_stop();
}

/* the game's Settings menu as the loader writes it into the game (loader/web.c ng_web_menu_look, loader/inject.c) */
static void menu_look_tests(void)
{
    /* looked at while the card or the counter is on: the counter hides in the menu with the card Off too */
    struct ng_cfg c;
    ng_cfg_defaults(&c);
    EXPECT(c.web_qr == 1 && c.fps_counter == 0 && ng_web_menu_wanted(&c) == 1); /* Phone Settings On by default */
    c.web_qr = 0;
    EXPECT(ng_web_menu_wanted(&c) == 0);
    c.fps_counter = 1;
    EXPECT(ng_web_menu_wanted(&c) == 1);
    c.fps_counter = 3, c.web_qr = 1;
    EXPECT(ng_web_menu_wanted(&c) == 1);

    struct ng_web_menu m = { NG_WEBQR_MENU_UNKNOWN, 7, 0, 0 };
    /* web_qr and fps_counter 0: not known, nothing to write while it stays so */
    EXPECT(ng_web_menu_look(&m, 0, -1) == 0 && m.menu == NG_WEBQR_MENU_UNKNOWN && m.beat == 7);
    /* open: written at once with a new beat; then a new beat each NG_WEB_MENU_BEAT_LOOKS looks, nothing between */
    EXPECT(ng_web_menu_look(&m, 1, 1) == 1 && m.menu == NG_WEBQR_MENU_OPEN && m.beat == 8);
    int writes = 0;
    for (int i = 0; i < 10 * NG_WEB_MENU_BEAT_LOOKS; i++)
        writes += ng_web_menu_look(&m, 1, 1);
    EXPECT(writes == 10 && m.beat == 18 && m.menu == NG_WEBQR_MENU_OPEN);
    /* closed: at the first look (the card never stays over the game), and no beat while it stays closed */
    EXPECT(ng_web_menu_look(&m, 1, 0) == 1 && m.menu == NG_WEBQR_MENU_CLOSED && m.beat == 19);
    writes = 0;
    for (int i = 0; i < 100; i++)
        writes += ng_web_menu_look(&m, 1, 0);
    EXPECT(writes == 0 && m.beat == 19);
    /* open again; a pool that cannot be read keeps the answer for NG_WEB_MENU_FAILS - 1 looks, without a beat (the
     * core then lets an open go by itself, common/ng_webqr.h NG_WEBQR_BEAT_MS), then not known */
    EXPECT(ng_web_menu_look(&m, 1, 1) == 1 && m.menu == NG_WEBQR_MENU_OPEN);
    const uint8_t beat = m.beat;
    writes = 0;
    for (int i = 0; i < NG_WEB_MENU_FAILS - 1; i++)
        writes += ng_web_menu_look(&m, 1, -1);
    EXPECT(writes == 0 && m.menu == NG_WEBQR_MENU_OPEN && m.beat == beat);
    EXPECT(ng_web_menu_look(&m, 1, -1) == 1 && m.menu == NG_WEBQR_MENU_UNKNOWN);
    EXPECT(ng_web_menu_look(&m, 1, -1) == 0 && m.menu == NG_WEBQR_MENU_UNKNOWN);
    /* one good look ends the run of failures: the next failures again wait */
    EXPECT(ng_web_menu_look(&m, 1, 0) == 1 && m.menu == NG_WEBQR_MENU_CLOSED);
    EXPECT(ng_web_menu_look(&m, 1, -1) == 0 && m.menu == NG_WEBQR_MENU_CLOSED && m.fails == 1);
    EXPECT(ng_web_menu_look(&m, 1, 1) == 1 && m.fails == 0);
    /* both 0 with the menu open: not known at once */
    EXPECT(ng_web_menu_look(&m, 0, 1) == 1 && m.menu == NG_WEBQR_MENU_UNKNOWN);
    EXPECT(ng_web_menu_look(&m, 0, 1) == 0);
    /* the beat wraps without a stop: 300 open looks, a change each NG_WEB_MENU_BEAT_LOOKS */
    m.beat = 250;
    EXPECT(ng_web_menu_look(&m, 1, 1) == 1 && m.beat == 251);
    writes = 0;
    for (int i = 0; i < 300; i++)
        writes += ng_web_menu_look(&m, 1, 1);
    EXPECT(writes == 300 / NG_WEB_MENU_BEAT_LOOKS && m.beat == (uint8_t)(251 + 300 / NG_WEB_MENU_BEAT_LOOKS));
}

int main(int argc, char **argv)
{
    if (argc >= 4 && !strcmp(argv[1], "--serve")) {
        snprintf(dir, sizeof dir, "%s", argv[2]);
        snprintf(settings, sizeof settings, "%s/settings.txt", dir);
        mkdir(dir, 0777);
        static unsigned char pic[200000];
        FILE *f = argc > 4 ? fopen(argv[4], "rb") : NULL;
        const size_t n = f ? fread(pic, 1, sizeof pic, f) : 0;
        if (f)
            fclose(f);
        host.picture = n ? pic : NULL, host.picture_len = (unsigned)n;
        char t[64];
        if (get("status.txt", t, sizeof t) == 0)
            put("status.txt", "version=1.0.0-test\nstate=running\n", 33);
        if (ng_web_start(&host, atoi(argv[3])) != 0) {
            printf("port %s could not be taken\n", argv[3]);
            return 1;
        }
        get("web-key.txt", t, sizeof t);
        printf("serving %s at http://127.0.0.1:%s/?k=%.6s\n", dir, argv[3], t);
        fflush(stdout);
        for (;;)
            ng_web_wait(200);
    }
    if (argc < 2) {
        printf("web_test <dir>\n");
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[1]);
    snprintf(settings, sizeof settings, "%s/settings.txt", dir);
    mkdir(dir, 0777);
    char path[240];
    static const char *const old[] = { "web-key.txt", "web.txt", "report.zip", "report-prev.zip", "settings.txt", "status.txt" };
    for (unsigned i = 0; i < sizeof old / sizeof old[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, old[i]);
        unlink(path);
    }
    parse_tests();
    menu_look_tests();
    server_tests();
    if (fails) {
        printf("web_test: %d failed\n", fails);
        return 1;
    }
    printf("ok web_test\n");
    return 0;
}
