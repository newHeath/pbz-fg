/* web.h - see web.c. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NG_LOADER_WEB_H
#define NG_LOADER_WEB_H

#include <stddef.h>
#include <stdint.h>

#include "../common/ng_switch.h"
#include "../common/ng_webqr.h"

/* the page (web/index.html with the settings table in it, tools/gen_webui.py), gzip: a file of each build */
extern const unsigned char ng_webui_gz[];
extern const unsigned ng_webui_gz_len;

#define NG_WEB_REQ_MAX  1536u /* a request's head: longer ones are refused */
#define NG_WEB_OUT_MAX  4096u /* an answer made here (the settings as JSON), and a file's piece */
#define NG_WEB_CLIENTS  4u
#define NG_WEB_KEY_LEN  6u
#define NG_WEB_TRIES    5u     /* wrong codes in a row before the lock */
#define NG_WEB_LOCK_MS  60000  /* then no code is taken for this long */

/* the loader's side (tests/host/web_test.c brings its own) */
struct ng_web_host {
    const char *dir;      /* NG's folder: web-key.txt (the page's code), web.txt (the address, for the player),
                           * settings.txt, status.txt and report.zip in it */
    const char *version, *flavour;
    /* NG's start-screen mark, the sunset picture as the text pass gets it (tools/gen_sunset.py, core/text.h
     * TEXT_PICTURE_*): the page draws it as its logo. The loader has it inside the core's image (ng_web_picture):
     * nothing is carried twice. NULL = none, the page then writes the mark as text */
    const unsigned char *picture;
    unsigned picture_len;
    int (*load)(struct ng_cfg *cfg); /* settings.txt as the loader reads it now, the preset applied */
    /* JSON members about the game now, each followed by a comma, for example "game":"running", ; what snprintf
     * returns. May be NULL */
    int (*live)(char *out, size_t cap);
    long long (*now_ms)(void);
    void (*random)(void *out, size_t n);
};

/* --- the server --- */
/* Listen on `port` (the setting web_port). 0 = listening, or -1: asked again by itself every few seconds (the port
 * may be an older loader's for a moment). Nothing blocks: the sockets are served from ng_web_wait and ng_web_poll */
int ng_web_start(const struct ng_web_host *host, int port);
void ng_web_stop(void);    /* every socket closed: nothing listens */
int ng_web_on(void);       /* 1 = started (listening or still asking for its port) */
/* A nap of `ms`, as usleep, the page's clients served meanwhile; without a server usleep itself */
void ng_web_wait(unsigned ms);
void ng_web_poll(void);    /* what is there now, no wait */
unsigned ng_web_opens(void); /* pages given to a browser that came with the right code (the QR code's address) */
int ng_web_changed(void);    /* 1 = the page set a setting since this was last asked: the loader reads its settings anew */
/* 1 = the page set Write Report Off and then On since this was last asked (the page: "turn it Off and On for one now").
 * The loader reads the setting once a tick, so both taps inside one tick leave it On at every read and the turn is not
 * seen there (loader/report.h ng_report_turned_on); as the menu's rows, loader/gametab.h ng_gametab_turned_on. An Off
 * the loader's read saw is not kept here: the On after it is seen by that read */
int ng_web_report_asked(void);
/* The page's address for the screen (common/ng_webqr.h): the block as the core gets it; magic 0 while nothing listens
 * or the console's address is not known. seq changes when the address or the code does. frames is left alone */
void ng_web_qr(struct ng_webqr *out);
/* status.txt's line; what snprintf returns. Neither the address nor the code: status.txt goes into a tester's report */
int ng_web_status(char *out, size_t cap);

/* The game's Settings menu as the loader keeps it in the game's block (common/ng_webqr.h menu and menu_beat), one
 * look at the game's row pool at a time (loader/inject.c, 25 a second): open 1 open, 0 closed, -1 not readable; on 0
 * when web_qr and fps_counter are both 0 (nothing uses the menu then). Returns 1 when menu and beat are to be written
 * into the game. A closed menu at once (the card never stays over the game); a pool that cannot be read keeps the last
 * answer for NG_WEB_MENU_FAILS looks, then not known; an open menu changes its beat each NG_WEB_MENU_BEAT_LOOKS looks */
#define NG_WEB_MENU_FAILS      25
#define NG_WEB_MENU_BEAT_LOOKS 5
struct ng_web_menu {
    uint8_t menu, beat; /* as written into the game */
    unsigned fails;     /* looks in a row that could not read the pool */
    unsigned looks;     /* looks since the beat last changed */
};
int ng_web_menu_look(struct ng_web_menu *m, int on, int open);
/* 1 = the game's Settings menu is looked at (ng_web_menu_look's on): the settings card (web_qr) shows in it, or the
 * counter (fps_counter) hides in it, as in the game's other menus (core/text.c in_menu); 0 = neither, nothing uses
 * the menu then */
int ng_web_menu_wanted(const struct ng_cfg *cfg);

/* --- the pieces, apart from the sockets (tests/host/web_test.c) --- */
enum { NG_WEB_GET, NG_WEB_POST, NG_WEB_OTHER };
struct ng_web_req {
    int method;
    int gzip;       /* 1 = the client takes gzip */
    char path[24];  /* without the query; "" = one this server has no answer for */
    char key[8];    /* k=: the page's code; "" = none, or not 6 digits */
    char name[40];  /* name=: a setting; "" = none, or not a name */
    char value[16]; /* value=: a number; "" = none, or not a number */
};
/* A request's head. 1 = whole and read into q; 0 = not whole yet; -1 = not a request (or NG_WEB_REQ_MAX bytes without
 * its end) */
int ng_web_parse(const char *buf, unsigned len, struct ng_web_req *q);
/* The settings as JSON: {"version":..,"build":..,"auth":a,<live>"s":{"<name>":[value,by preset],..}}. DEBUG settings
 * only in the debug build. Returns the length, or -1 when cap is too small */
int ng_web_state(char *out, size_t cap, const struct ng_cfg *cfg, int auth, const char *version, const char *flavour,
                 const char *live);
/* One setting from the page: 0 = name and value are one of this build's settings and in its range (*number the
 * value), else the reason as text in *why */
int ng_web_check(const char *name, const char *value, int *number, const char **why);
/* The sunset picture inside the core's image `img`: its head (the magic, the size `size` = width | height << 16, at
 * most 256 colours, a zero word) with `bytes` bytes from it inside the image. NULL when it is not there, or there
 * more than once */
const unsigned char *ng_web_picture(const unsigned char *img, unsigned len, uint32_t magic, uint32_t size, unsigned bytes);
/* The text of the QR code: http://<addr>/?k=<code>. Returns its length, 0 when it does not fit cap */
unsigned ng_web_url(char *out, size_t cap, const char *addr, const char *code);

#endif
