/* web.c - NG's settings as a web page, served by the loader.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A phone or a PC on the console's network opens http://<the console's address>:<web_port>/ and gets one page
 * (web/index.html, with the settings table of switches/switches.def in it: tools/gen_webui.py) that shows every
 * setting of this build and changes them. The setting web_qr puts the page's address on the screen as a QR code
 * (common/ng_webqr.h, core/text.c), for the couch.
 *
 * What the page can do is what a line in settings.txt can do, no more: a change is one call of ng_settings_set
 * (loader/preset.c), the same call a row of the FGNG tab makes, and the loader's tick takes it from the file as it
 * takes any edit (loader/main.c tick, loader/gametab.c for the rows).
 *
 *   GET  /                      the page (gzip)
 *   GET  /logo.bin              NG's start-screen mark as the text pass gets it; the page draws it (its logo, its icon)
 *   GET  /api/state[?k=<code>]  the settings as JSON (ng_web_state), and whether the code is right
 *   POST /api/set?k=<code>&name=<setting>&value=<number>   one setting; answers as /api/state
 *   GET  /status.txt?k=<code>   status.txt as it is
 *   GET  /report.zip?k=<code>   the tester's report, when there is one
 *   GET  /report-prev.zip?k=<code>   the one before (loader/report.c keeps a problem's there through later games)
 *
 * The code: 6 digits, made once (web-key.txt in NG's folder; remove the file for a new one). Reading the settings
 * needs none; a change, status.txt and the report need it, so a web page of somebody else's that the player's browser
 * has open cannot change the console's settings: it cannot know the code. The QR code's address carries it. After
 * NG_WEB_TRIES wrong codes in a row no code is taken for a minute. The address with the code is also in web.txt in
 * NG's folder, and not in status.txt (which goes into a tester's report).
 *
 * No thread, no memory taken while it runs: one listening socket and up to NG_WEB_CLIENTS clients with fixed
 * buffers, none of them blocking, served from the loader's own waits (ng_web_wait in place of a sleep): the wait for
 * a game, the twice-a-second loop while NG's core is in the game, the waits between games. Not in the stops of the
 * game's start, where the game is held: a page asked for then is answered a moment later. One request a
 * connection ("Connection: close").
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "preset.h"
#include "web.h"
#include "../common/ng_qr.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define READ_LIMIT_MS 5000  /* a client that does not finish its request */
#define SEND_LIMIT_MS 20000 /* a client that does not take its answer */
#define RETRY_MS      5000  /* the port asked for again; the console's address looked up again */
#define SEND_BUDGET   65536u /* bytes of one answer in one pass: a big report does not hold the loader's loop */

struct client {
    int fd;            /* -1 = free */
    int answering;     /* 0 = its request is being read, 1 = its answer is being sent */
    long long since;   /* when it came, then when its answer began */
    unsigned got;      /* bytes of the request so far */
    unsigned head_len, head_sent;
    const unsigned char *body; /* in memory: the page, or out */
    unsigned body_len, body_sent;
    int file;          /* >= 0: sent after the head, file_left bytes of it still to read, a piece at a time in out */
    long long file_left;
    unsigned piece_len, piece_sent;
    char req[NG_WEB_REQ_MAX];
    char head[400];
    char out[NG_WEB_OUT_MAX];
};

static struct {
    const struct ng_web_host *host;
    int started, port, listen_fd, bind_errno, ready;
    long long bind_next, addr_next, accept_next, locked_until;
    char key[NG_WEB_KEY_LEN + 2];
    char addr[24];     /* a.b.c.d:port; "" = the console's address is not known */
    char url[64];      /* the address the last QR code was made for */
    uint32_t seq;
    unsigned fails;    /* wrong codes in a row */
    unsigned pages, opens, requests, sets, refused;
    int changed;       /* a setting was set by the page since ng_web_changed was last asked */
    int report_off, report_asked; /* Write Report set Off, and then On, since ng_web_report_asked was last asked */
    struct client c[NG_WEB_CLIENTS];
} W;

/* --- the pieces without sockets --- */
static int digit(char ch)
{
    return ch >= '0' && ch <= '9';
}

static int lower(char ch)
{
    return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch;
}

/* one value of the query into out when it is what its kind allows (0 a setting's name, 1 a number, 2 the code),
 * else out stays "" */
static void param(const char *v, unsigned n, char *out, unsigned cap, int kind)
{
    out[0] = 0;
    if (!n || n >= cap || (kind == 2 && n != NG_WEB_KEY_LEN))
        return;
    for (unsigned i = 0; i < n; i++) {
        const char ch = v[i];
        const int ok = kind == 0 ? (ch >= 'a' && ch <= 'z') || digit(ch) || ch == '_' : digit(ch) || (kind == 1 && !i && ch == '-' && n > 1);
        if (!ok)
            return;
    }
    memcpy(out, v, n);
    out[n] = 0;
}

int ng_web_parse(const char *buf, unsigned len, struct ng_web_req *q)
{
    unsigned end = 0;
    for (unsigned i = 0; i + 3 < len && !end; i++)
        if (buf[i] == '\r' && !memcmp(buf + i, "\r\n\r\n", 4))
            end = i;
    if (!end)
        return len >= NG_WEB_REQ_MAX ? -1 : 0;
    memset(q, 0, sizeof *q);
    unsigned line = 0, m = 0;
    while (line < end && buf[line] != '\r')
        line++;
    while (m < line && buf[m] != ' ')
        m++;
    q->method = m == 3 && !memcmp(buf, "GET", 3) ? NG_WEB_GET : m == 4 && !memcmp(buf, "POST", 4) ? NG_WEB_POST : NG_WEB_OTHER;
    const unsigned t0 = m + 1;
    unsigned t1 = t0, p1 = t0;
    while (t1 < line && buf[t1] != ' ')
        t1++;
    if (t0 >= line || t1 >= line || buf[t0] != '/' || line - t1 != 9 || memcmp(buf + t1, " HTTP/1.", 8))
        return -1;
    while (p1 < t1 && buf[p1] != '?')
        p1++;
    if (p1 - t0 < sizeof q->path) {
        int ok = 1;
        for (unsigned i = t0; i < p1; i++)
            ok = ok && ((buf[i] >= 'a' && buf[i] <= 'z') || digit(buf[i]) || buf[i] == '/' || buf[i] == '.' || buf[i] == '-' || buf[i] == '_');
        if (ok)
            memcpy(q->path, buf + t0, p1 - t0);
    }
    for (unsigned a = p1 + 1; a < t1;) {
        unsigned e = a, eq = a;
        while (e < t1 && buf[e] != '&')
            e++;
        while (eq < e && buf[eq] != '=')
            eq++;
        if (eq < e) {
            const unsigned k = eq - a, n = e - eq - 1;
            if (k == 1 && buf[a] == 'k')
                param(buf + eq + 1, n, q->key, sizeof q->key, 2);
            else if (k == 4 && !memcmp(buf + a, "name", 4))
                param(buf + eq + 1, n, q->name, sizeof q->name, 0);
            else if (k == 5 && !memcmp(buf + a, "value", 5))
                param(buf + eq + 1, n, q->value, sizeof q->value, 1);
        }
        a = e + 1;
    }
    static const char want[] = "accept-encoding:";
    for (unsigned a = line + 2; a < end;) {
        unsigned e = a, i = 0;
        while (e < end && buf[e] != '\r')
            e++;
        while (i < sizeof want - 1 && a + i < e && lower(buf[a + i]) == want[i])
            i++;
        for (unsigned g = a + i; i == sizeof want - 1 && g + 4 <= e; g++)
            if (lower(buf[g]) == 'g' && lower(buf[g + 1]) == 'z' && lower(buf[g + 2]) == 'i' && lower(buf[g + 3]) == 'p')
                q->gzip = 1;
        a = e + 2;
    }
    return 1;
}

int ng_web_state(char *out, size_t cap, const struct ng_cfg *cfg, int auth, const char *version, const char *flavour,
                 const char *live)
{
    int n = snprintf(out, cap, "{\"version\":\"%s\",\"build\":\"%s\",\"auth\":%d,%s\"s\":{", version, flavour, auth, live ? live : "");
    if (n < 0 || (size_t)n >= cap)
        return -1;
    int first = 1;
    for (unsigned i = 0; i < ng_switch_count; i++) {
        const struct ng_switch_row *r = &ng_switch_table[i];
#ifndef NG_DEBUG_BUILD
        if (r->cls == NG_DEBUG)
            continue;
#endif
        const int32_t v = *(const int32_t *)(const void *)((const char *)cfg + r->offset);
        const int w = snprintf(out + n, cap - (size_t)n, "%s\"%s\":[%d,%d]", first ? "" : ",", r->name, (int)v, ng_preset_sets(r->name) ? 1 : 0);
        if (w < 0 || (size_t)w >= cap - (size_t)n)
            return -1;
        n += w, first = 0;
    }
    if ((size_t)n + 3 > cap)
        return -1;
    out[n++] = '}', out[n++] = '}', out[n] = 0;
    return n;
}

int ng_web_check(const char *name, const char *value, int *number, const char **why)
{
    struct ng_cfg t;
    ng_cfg_defaults(&t);
    const int r = !name[0] ? -1 : !value[0] ? -2 : ng_cfg_set(&t, name, (unsigned)strlen(name), value, (unsigned)strlen(value));
    for (unsigned i = 0; !r && i < ng_switch_count; i++)
        if (!strcmp(ng_switch_table[i].name, name)) {
            *number = *(const int32_t *)(const void *)((const char *)&t + ng_switch_table[i].offset);
            return 0;
        }
    *why = r == -2 ? "not a number" : r == -3 ? "out of the setting's range" : "no such setting";
    return -1;
}

const unsigned char *ng_web_picture(const unsigned char *img, unsigned len, uint32_t magic, uint32_t size, unsigned bytes)
{
    const unsigned char *found = NULL;
    for (unsigned i = 0; bytes >= 16 && i + bytes <= len; i++) {
        uint32_t w[4];
        if (img[i] != (magic & 255u))
            continue;
        memcpy(w, img + i, sizeof w);
        if (w[0] != magic || w[1] != size || !w[2] || w[2] > 256u || w[3])
            continue;
        if (found)
            return NULL;
        found = img + i;
    }
    return found;
}

unsigned ng_web_url(char *out, size_t cap, const char *addr, const char *code)
{
    const int n = snprintf(out, cap, "http://%s/?k=%s", addr, code);
    return n > 0 && (size_t)n < cap ? (unsigned)n : 0;
}

/* --- the code --- */
static void key_load(void)
{
    char path[200], t[16];
    memset(t, 0, sizeof t);
    if (snprintf(path, sizeof path, "%s/web-key.txt", W.host->dir) >= (int)sizeof path)
        path[0] = 0;
    const int fd = path[0] ? open(path, O_RDONLY) : -1;
    const ssize_t n = fd >= 0 ? read(fd, t, sizeof t - 1) : -1;
    if (fd >= 0)
        close(fd);
    int good = n >= (ssize_t)NG_WEB_KEY_LEN && (t[NG_WEB_KEY_LEN] == 0 || t[NG_WEB_KEY_LEN] == '\n' || t[NG_WEB_KEY_LEN] == '\r');
    for (unsigned i = 0; good && i < NG_WEB_KEY_LEN; i++)
        good = digit(t[i]);
    if (good) {
        memcpy(W.key, t, NG_WEB_KEY_LEN);
        W.key[NG_WEB_KEY_LEN] = 0;
        return;
    }
    uint32_t r = 0;
    W.host->random(&r, sizeof r);
    snprintf(W.key, sizeof W.key, "%06u", (unsigned)(r % 1000000u));
    const int out = path[0] ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600) : -1;
    if (out >= 0) {
        const ssize_t done = write(out, W.key, NG_WEB_KEY_LEN) + write(out, "\n", 1);
        (void)done; /* not written: the code holds until the loader ends, the next loader makes another */
        close(out);
    }
}

/* a code as sent: 1 = right, 0 = none or wrong, -1 = no code is taken now (too many wrong ones) */
static int key_try(const char *k)
{
    const long long now = W.host->now_ms();
    if (now < W.locked_until)
        return -1;
    if (!k[0])
        return 0;
    unsigned differ = 0;
    for (unsigned i = 0; i < NG_WEB_KEY_LEN; i++)
        differ |= (unsigned)(k[i] ^ W.key[i]);
    if (!differ) {
        W.fails = 0;
        return 1;
    }
    W.refused++;
    if (++W.fails >= NG_WEB_TRIES) {
        W.fails = 0;
        W.locked_until = now + NG_WEB_LOCK_MS;
    }
    return 0;
}

/* --- the console's address --- */
/* The address this console has on its network, host order; 0 = none found. A UDP socket "connected" to an address
 * sends nothing: the system only picks the interface it would send from, and that interface's address is read back.
 * The first address is one no network has (192.0.2.1, kept for documents: it goes by the default route); the others
 * are the usual home routers, for a network without a default route */
static uint32_t local_addr(void)
{
    static const uint32_t far[] = { 0xc0000201u, 0xc0a80101u, 0xc0a80001u, 0x0a000001u, 0xac100001u };
    for (unsigned i = 0; i < sizeof far / sizeof far[0]; i++) {
        const int s = socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0)
            return 0;
        struct sockaddr_in to, me;
        memset(&to, 0, sizeof to);
        memset(&me, 0, sizeof me);
        to.sin_family = AF_INET;
        to.sin_port = htons(9);
        to.sin_addr.s_addr = htonl(far[i]);
        socklen_t n = sizeof me;
        const int ok = connect(s, (const struct sockaddr *)&to, sizeof to) == 0 && getsockname(s, (struct sockaddr *)&me, &n) == 0;
        close(s);
        const uint32_t a = ntohl(me.sin_addr.s_addr);
        if (ok && a && a >> 24 != 127)
            return a;
    }
    return 0;
}

static void addr_set(uint32_t a)
{
    char t[sizeof W.addr], path[200], text[160];
    snprintf(t, sizeof t, "%u.%u.%u.%u:%d", (unsigned)(a >> 24), (unsigned)(a >> 16 & 255u), (unsigned)(a >> 8 & 255u), (unsigned)(a & 255u), W.port);
    if (!strcmp(t, W.addr))
        return;
    memcpy(W.addr, t, sizeof W.addr);
    /* for the player, by FTP: the page's address with its code. Not status.txt: that file goes into a report */
    if (snprintf(path, sizeof path, "%s/web.txt", W.host->dir) >= (int)sizeof path)
        return;
    const int n = snprintf(text, sizeof text, "FGNG settings page, for a phone or a PC on this network:\nhttp://%s/?k=%s\n", W.addr, W.key);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        const ssize_t done = write(fd, text, (size_t)n);
        (void)done;
        close(fd);
    }
}

static void addr_refresh(long long now)
{
    if (now < W.addr_next)
        return;
    W.addr_next = now + RETRY_MS;
    const uint32_t a = local_addr();
    if (a)
        addr_set(a); /* none found: one learnt from a client's connection stays */
}

/* --- the sockets --- */
static int nonblock(int fd)
{
    const int f = fcntl(fd, F_GETFL, 0);
    return f < 0 ? -1 : fcntl(fd, F_SETFL, f | O_NONBLOCK);
}

static int try_listen(void)
{
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        W.bind_errno = errno;
        return -1;
    }
    const int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)W.port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (const struct sockaddr *)&a, sizeof a) != 0 || listen(s, 8) != 0 || nonblock(s) != 0) {
        W.bind_errno = errno;
        close(s);
        return -1;
    }
    W.listen_fd = s, W.bind_errno = 0;
    return 0;
}

static void drop(struct client *c)
{
    if (c->file >= 0)
        close(c->file);
    if (c->fd >= 0)
        close(c->fd);
    c->fd = c->file = -1;
}

static void answer(struct client *c, int status, const char *type, const char *more, const unsigned char *body, unsigned len)
{
    const char *const said = status == 200 ? "OK" : status == 400 ? "Bad Request" : status == 403 ? "Forbidden" : status == 404 ? "Not Found"
                           : status == 405 ? "Method Not Allowed" : status == 406 ? "Not Acceptable" : status == 429 ? "Too Many Requests"
                           : "Internal Server Error";
    /* the picture is the same for a build's whole life: a browser may keep it. Everything else is asked for anew */
    const int n = snprintf(c->head, sizeof c->head,
                           "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n%sCache-Control: %s\r\n"
                           "X-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n", status, said, type, len, more,
                           status == 200 && body && body == W.host->picture ? "max-age=3600" : "no-store");
    c->head_len = n > 0 && (size_t)n < sizeof c->head ? (unsigned)n : 0;
    c->head_sent = 0;
    c->body = body, c->body_len = len, c->body_sent = 0;
    c->piece_len = c->piece_sent = 0;
    c->answering = 1;
    c->since = W.host->now_ms();
}

static void text(struct client *c, int status, const char *what)
{
    const int n = snprintf(c->out, sizeof c->out, "%s\n", what);
    answer(c, status, "text/plain; charset=utf-8", "", (const unsigned char *)c->out, (unsigned)n);
}

static void json_error(struct client *c, int status, const char *what)
{
    const int n = snprintf(c->out, sizeof c->out, "{\"error\":\"%s\"}", what);
    answer(c, status, "application/json", "", (const unsigned char *)c->out, (unsigned)n);
}

static void state(struct client *c, int auth)
{
    struct ng_cfg cfg;
    char live[256];
    W.host->load(&cfg);
    live[0] = 0;
    if (W.host->live) {
        const int n = W.host->live(live, sizeof live);
        if (n < 0 || (size_t)n >= sizeof live)
            live[0] = 0;
    }
    const int n = ng_web_state(c->out, sizeof c->out, &cfg, auth, W.host->version, W.host->flavour, live);
    if (n < 0)
        text(c, 500, "the settings do not fit the answer");
    else
        answer(c, 200, "application/json", "", (const unsigned char *)c->out, (unsigned)n);
}

/* a file of NG's folder as the answer; its length is what it has now */
static void file(struct client *c, const char *name, const char *type, const char *more)
{
    char path[200];
    struct stat st;
    const int fd = snprintf(path, sizeof path, "%s/%s", W.host->dir, name) < (int)sizeof path ? open(path, O_RDONLY) : -1;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0 || st.st_size > 0x7fffffff) {
        if (fd >= 0)
            close(fd);
        text(c, 404, "there is no such file now");
        return;
    }
    answer(c, 200, type, more, NULL, (unsigned)st.st_size);
    c->body_len = 0; /* the length above is the file's */
    c->file = fd, c->file_left = st.st_size;
}

static void route(struct client *c, const struct ng_web_req *q)
{
    const int get = q->method == NG_WEB_GET;
    const int keyed = !strcmp(q->path, "/api/set") || !strcmp(q->path, "/status.txt") || !strcmp(q->path, "/report.zip") ||
                      !strcmp(q->path, "/report-prev.zip");
    if (q->method == NG_WEB_OTHER || (q->method == NG_WEB_POST) != !strcmp(q->path, "/api/set")) {
        text(c, 405, "GET, or POST for /api/set");
    } else if (!strcmp(q->path, "/") || !strcmp(q->path, "/index.html")) {
        if (!q->gzip) {
            text(c, 406, "this page is for a browser (one that takes gzip)");
            return;
        }
        W.pages++;
        if (q->key[0] && key_try(q->key) == 1)
            W.opens++;
        answer(c, 200, "text/html; charset=utf-8", "Content-Encoding: gzip\r\n", ng_webui_gz, ng_webui_gz_len);
    } else if (!strcmp(q->path, "/logo.bin") && W.host->picture) {
        answer(c, 200, "application/octet-stream", "", W.host->picture, W.host->picture_len);
    } else if (!strcmp(q->path, "/api/state")) {
        state(c, key_try(q->key));
    } else if (keyed) {
        const int a = key_try(q->key);
        int v = 0;
        const char *why = "";
        char path[200];
        if (a != 1)
            json_error(c, a < 0 ? 429 : 403, a < 0 ? "too many wrong codes: wait a minute" : "the code is not right");
        else if (get && q->path[1] == 's')
            file(c, "status.txt", "text/plain; charset=utf-8", "");
        else if (!strcmp(q->path, "/report.zip"))
            file(c, "report.zip", "application/zip", "Content-Disposition: attachment; filename=\"report.zip\"\r\n");
        else if (get)
            file(c, "report-prev.zip", "application/zip", "Content-Disposition: attachment; filename=\"report-prev.zip\"\r\n");
        else if (ng_web_check(q->name, q->value, &v, &why) != 0)
            json_error(c, 400, why);
        else if (snprintf(path, sizeof path, "%s/settings.txt", W.host->dir) >= (int)sizeof path || ng_settings_set(path, q->name, v) != 0)
            json_error(c, 500, "settings.txt could not be written");
        else {
            W.sets++;
            W.changed = 1;
            if (!strcmp(q->name, "report")) { /* Off and On between two looks of the loader: ng_web_report_asked */
                W.report_asked |= v == 1 && W.report_off;
                W.report_off = v == 0;
            }
            state(c, 1);
        }
    } else {
        text(c, 404, "no such page");
    }
}

static int again(ssize_t n)
{
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
}

/* as much of the answer as the socket takes now: 1 = all of it, 0 = more later, -1 = the client is gone */
static int push(struct client *c)
{
    unsigned budget = SEND_BUDGET;
    while (c->head_sent < c->head_len) {
        const ssize_t n = send(c->fd, c->head + c->head_sent, c->head_len - c->head_sent, MSG_NOSIGNAL);
        if (n <= 0)
            return again(n);
        c->head_sent += (unsigned)n;
    }
    while (c->body_sent < c->body_len) {
        const ssize_t n = send(c->fd, c->body + c->body_sent, c->body_len - c->body_sent, MSG_NOSIGNAL);
        if (n <= 0)
            return again(n);
        c->body_sent += (unsigned)n;
    }
    while (c->file >= 0) {
        if (c->piece_sent == c->piece_len) {
            if (c->file_left <= 0)
                break;
            if (!budget)
                return 0;
            const size_t want = c->file_left < (long long)sizeof c->out ? (size_t)c->file_left : sizeof c->out;
            const ssize_t r = read(c->file, c->out, want);
            if (r <= 0)
                return -1; /* the file got shorter meanwhile: the client sees an answer cut short */
            c->piece_len = (unsigned)r, c->piece_sent = 0;
            c->file_left -= r;
            budget = budget > (unsigned)r ? budget - (unsigned)r : 0;
        }
        const ssize_t n = send(c->fd, c->out + c->piece_sent, c->piece_len - c->piece_sent, MSG_NOSIGNAL);
        if (n <= 0)
            return again(n);
        c->piece_sent += (unsigned)n;
    }
    return 1;
}

static void pushed(struct client *c)
{
    const int r = push(c);
    if (!r)
        return;
    if (r > 0) { /* all sent: this side's end said, and what the client still sent taken, so the close resets nothing */
        char rest[256];
        shutdown(c->fd, SHUT_WR);
        for (int i = 0; i < 8 && recv(c->fd, rest, sizeof rest, 0) > 0; i++)
            ;
    }
    drop(c);
}

static void pull(struct client *c)
{
    const ssize_t n = recv(c->fd, c->req + c->got, NG_WEB_REQ_MAX - c->got, 0);
    if (n <= 0) {
        if (again(n) < 0 || n == 0)
            drop(c);
        return;
    }
    c->got += (unsigned)n;
    struct ng_web_req q;
    const int r = ng_web_parse(c->req, c->got, &q);
    if (!r)
        return;
    W.requests++;
    if (r < 0) {
        W.refused++;
        text(c, 400, "not a request this page answers");
    } else {
        route(c, &q);
    }
    pushed(c); /* most answers go in this one send */
}

static void take(long long now)
{
    for (;;) {
        struct client *c = NULL;
        for (unsigned i = 0; i < NG_WEB_CLIENTS && !c; i++)
            if (W.c[i].fd < 0)
                c = &W.c[i];
        if (!c)
            return;
        struct sockaddr_in me;
        socklen_t n = sizeof me;
        const int fd = accept(W.listen_fd, NULL, NULL);
        if (fd < 0) {
            if (again(-1) < 0)
                W.accept_next = now + 1000; /* not "none waiting": the listening socket is left alone for a second */
            return;
        }
        if (nonblock(fd) != 0) {
            close(fd);
            continue;
        }
#ifdef SO_NOSIGPIPE
        const int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        memset(&me, 0, sizeof me);
        if (!W.addr[0] && getsockname(fd, (struct sockaddr *)&me, &n) == 0 && ntohl(me.sin_addr.s_addr) >> 24 != 127 && me.sin_addr.s_addr)
            addr_set(ntohl(me.sin_addr.s_addr)); /* the address this client reached the console at */
        c->fd = fd, c->file = -1;
        c->answering = 0, c->got = 0;
        c->since = now;
    }
}

/* one look at every socket, up to wait_ms for something to do */
static void pass(int wait_ms)
{
    struct pollfd p[NG_WEB_CLIENTS + 1];
    struct client *who[NG_WEB_CLIENTS + 1];
    unsigned n = 0;
    int room = 0;
    const long long now = W.host->now_ms();
    if (W.listen_fd < 0 && now >= W.bind_next && try_listen() != 0)
        W.bind_next = now + RETRY_MS;
    addr_refresh(now);
    for (unsigned i = 0; i < NG_WEB_CLIENTS; i++) {
        struct client *c = &W.c[i];
        if (c->fd >= 0 && now - c->since > (c->answering ? SEND_LIMIT_MS : READ_LIMIT_MS))
            drop(c);
        if (c->fd < 0) {
            room = 1;
            continue;
        }
        p[n].fd = c->fd, p[n].events = c->answering ? POLLOUT : POLLIN, p[n].revents = 0;
        who[n++] = c;
    }
    if (W.listen_fd >= 0 && room && now >= W.accept_next) {
        p[n].fd = W.listen_fd, p[n].events = POLLIN, p[n].revents = 0;
        who[n++] = NULL;
    }
    if (!n) {
        if (wait_ms > 0)
            usleep((useconds_t)wait_ms * 1000u);
        return;
    }
    if (poll(p, n, wait_ms) <= 0)
        return;
    for (unsigned i = 0; i < n; i++) {
        if (!p[i].revents)
            continue;
        if (!who[i])
            take(now);
        else if (who[i]->answering)
            pushed(who[i]);
        else
            pull(who[i]);
    }
}

/* --- for the loader --- */
int ng_web_start(const struct ng_web_host *host, int port)
{
    if (W.started && W.port == port)
        return W.listen_fd >= 0 ? 0 : -1;
    if (W.started)
        ng_web_stop();
    if (!W.ready) {
        for (unsigned i = 0; i < NG_WEB_CLIENTS; i++)
            W.c[i].fd = W.c[i].file = -1;
        signal(SIGPIPE, SIG_IGN); /* a client that went away while its answer was sent must not end the loader */
        W.ready = 1;
    }
    W.host = host, W.port = port, W.listen_fd = -1;
    W.started = 1;
    W.addr[0] = 0;
    W.bind_next = W.addr_next = W.accept_next = 0;
    key_load();
    if (!W.seq) /* the QR code's number: not one an earlier loader's block in the game may still have */
        host->random(&W.seq, sizeof W.seq);
    if (try_listen() != 0)
        W.bind_next = host->now_ms() + RETRY_MS;
    addr_refresh(host->now_ms());
    return W.listen_fd >= 0 ? 0 : -1;
}

void ng_web_stop(void)
{
    if (!W.started)
        return;
    for (unsigned i = 0; i < NG_WEB_CLIENTS; i++)
        drop(&W.c[i]);
    if (W.listen_fd >= 0)
        close(W.listen_fd);
    W.listen_fd = -1;
    W.started = 0;
    W.addr[0] = 0;
    char path[200];
    if (snprintf(path, sizeof path, "%s/web.txt", W.host->dir) < (int)sizeof path)
        unlink(path); /* the address in it is nobody's now */
}

int ng_web_on(void)
{
    return W.started;
}

void ng_web_wait(unsigned ms)
{
    if (!W.started) {
        usleep(ms * 1000u);
        return;
    }
    const long long end = W.host->now_ms() + (long long)ms;
    for (long long left = ms; left > 0; left = end - W.host->now_ms())
        pass((int)left);
}

void ng_web_poll(void)
{
    if (W.started)
        pass(0);
}

unsigned ng_web_opens(void)
{
    return W.opens;
}

int ng_web_changed(void)
{
    const int was = W.changed;
    W.changed = 0;
    return was;
}

int ng_web_report_asked(void)
{
    const int was = W.report_asked;
    W.report_asked = W.report_off = 0;
    return was;
}

void ng_web_qr(struct ng_webqr *out)
{
    struct ng_webqr b;
    char url[sizeof W.url];
    memset(&b, 0, sizeof b);
    const unsigned n = W.started && W.listen_fd >= 0 && W.addr[0] ? ng_web_url(url, sizeof url, W.addr, W.key) : 0;
    if (n && out->magic == NG_WEBQR_MAGIC && out->seq == W.seq && !strcmp(url, W.url))
        return; /* the block is this address's already: the code is not made again */
    if (n) {
        if (strcmp(url, W.url)) { /* a new address or code: a new number, never 0 */
            memcpy(W.url, url, sizeof W.url);
            W.seq = W.seq + 1 ? W.seq + 1 : 1;
        }
        b.magic = NG_WEBQR_MAGIC;
        b.seq = W.seq;
        b.side = (uint8_t)ng_qr_encode(url, n, b.bits);
        snprintf(b.addr, sizeof b.addr, "%s", W.addr);
        snprintf(b.code, sizeof b.code, "%s", W.key);
    }
    b.menu = out->menu; /* the menu's word is loader/inject.c's, kept with each new address */
    memcpy((void *)out, &b, offsetof(struct ng_webqr, frames)); /* frames is the core's */
}

int ng_web_menu_wanted(const struct ng_cfg *cfg)
{
    return NG_SW(cfg, web_qr) != 0 || NG_SW(cfg, fps_counter) != 0;
}

int ng_web_menu_look(struct ng_web_menu *m, int on, int open)
{
    uint8_t v;
    if (!on) {
        m->fails = 0;
        v = NG_WEBQR_MENU_UNKNOWN; /* a later 1 never finds an old "open" there */
    } else if (open < 0) {
        if (++m->fails < NG_WEB_MENU_FAILS)
            return 0; /* the last answer stands; an open one stops beating, so the core lets it go by itself */
        v = NG_WEBQR_MENU_UNKNOWN;
    } else {
        m->fails = 0;
        v = open ? NG_WEBQR_MENU_OPEN : NG_WEBQR_MENU_CLOSED;
    }
    if (v != m->menu || (v == NG_WEBQR_MENU_OPEN && ++m->looks >= NG_WEB_MENU_BEAT_LOOKS)) {
        m->menu = v, m->beat++, m->looks = 0;
        return 1;
    }
    return 0;
}

int ng_web_status(char *out, size_t cap)
{
    if (!W.started)
        return snprintf(out, cap, "web=off (the setting web is 0)\n");
    if (W.listen_fd < 0)
        return snprintf(out, cap, "web=port %d could not be taken (errno %d): asked again every %d s\n", W.port, W.bind_errno, RETRY_MS / 1000);
    return snprintf(out, cap, "web=the settings page listens on port %d (its address and key: web.txt, or the QR code of web_qr)%s: "
                              "%u pages, %u with the code, %u requests, %u settings set, %u wrong codes or bad requests\n",
                    W.port, W.addr[0] ? "" : ", the console's address is not known yet", W.pages, W.opens, W.requests, W.sets, W.refused);
}
