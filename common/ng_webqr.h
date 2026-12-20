/* ng_webqr.h - the settings page's address for the screen (the setting web_qr): what the loader tells the core.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The loader serves NG's settings as a web page (loader/web.c). To open it from the couch, with web_qr on (the
 * default; the row "Phone Settings (QR Code)" of the FGNG tab), in the game's menus (never over the game) the text
 * layer shows a small card in the bottom right corner: "Settings on your phone", the page's address as a QR code, and
 * the address and the page's key under it (core/textinfo.c ti_compose, core/text.c qr_step). The QR
 * code is made in the loader (common/ng_qr.c); the core only gets its modules, here.
 * The block lives in the game's spare data, NG_WEBQR_OFFSET from struct ng_shared: in the room kept for that struct,
 * at its end (struct ng_shared ends before it; an assert in loader/inject.c says so), before struct
 * ng_launch. The loader writes it when the core has gone in and again when the address changes, and clears its place
 * with its other blocks.
 *
 *   L   written by the loader
 *   C   written by the core
 */
#ifndef NG_WEBQR_H
#define NG_WEBQR_H

#include <stdint.h>

#include "ng_launch.h"
#include "ng_qr.h"

#define NG_WEBQR_MAGIC  0x315251424557474eull /* "NGWEBQR1" */
#define NG_WEBQR_OFFSET 0x740u               /* from struct ng_shared */
/* menu: whether the game's Settings menu is open; not known: no table of this game, its row pool not made yet or not
 * as NG reads it, the game going, web_qr and fps_counter 0. Open shows the card, world or not (the game was seen
 * drawing its world behind its Settings menu for seconds at a time, the owner's Pro, 2026-12-10). Closed or not known:
 * a game that draws no world (no call of its upscaler) is a menu too: the pause menu, the map (core/text.c in_menu,
 * which hides the counter in the same menus) */
#define NG_WEBQR_MENU_UNKNOWN 0u
#define NG_WEBQR_MENU_CLOSED  1u
#define NG_WEBQR_MENU_OPEN    2u
/* menu_beat: the loader changes it with each write of the menu and, while it says open, at least 5 times a second.
 * An open whose beat has not moved for this long is taken as not known by the core (a loader that stopped looking
 * must not leave the card over the game) */
#define NG_WEBQR_BEAT_MS 2000u

struct ng_webqr {
    uint64_t magic;        /* L  NG_WEBQR_MAGIC; 0 = no block: the core shows nothing for web_qr */
    uint32_t seq;          /* L  a new number with each new code, never 0: the core loads the code anew */
    uint8_t side;          /* L  the code's modules a side (common/ng_qr.h): 21, 25, 29 or 33; 0 = no code, only text */
    uint8_t menu;          /* L  the game's Settings menu (NG_WEBQR_MENU_*), by its row pool (loader/gametab.c
                            *    ng_gametab_menu_open), read 25 times a second while web_qr or fps_counter is on
                            *    (loader/inject.c); the core hides the counter where it may show the card
                            *    (core/text.c in_menu) */
    uint8_t menu_beat;     /* L  written with menu, one write of both (NG_WEBQR_BEAT_MS) */
    uint8_t unused;
    char addr[24];         /* L  the page's address without "http://", for example 192.168.1.20:8111, ends in 0 */
    char code[8];          /* L  the page's code, 6 digits, ends in 0 */
    uint8_t bits[NG_QR_BITS + 3]; /* L  the modules as ng_qr_encode gives them; the 3 bytes after them are 0 */
    volatile uint32_t frames;     /* C  frames the card was laid out in, held at 0xffffffff (status.txt
                                   *    web_qr_panel=) */
};

_Static_assert(sizeof(struct ng_webqr) == 192, "struct ng_webqr is 192 bytes: its place is the last of the room before struct ng_launch");
_Static_assert(NG_WEBQR_OFFSET + sizeof(struct ng_webqr) <= NG_LAUNCH_OFFSET, "struct ng_webqr runs into struct ng_launch");

#endif
