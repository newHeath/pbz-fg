/* ng_qr.h - a QR code of a short text, for the address of the settings page (loader/web.c): see ng_qr.c.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef NG_QR_H
#define NG_QR_H

#include <stdint.h>

#define NG_QR_MAX_SIDE  33u /* version 4 */
#define NG_QR_MAX_TEXT  78u /* its bytes at error correction level L */
#define NG_QR_BITS      ((NG_QR_MAX_SIDE * NG_QR_MAX_SIDE + 7u) / 8u)

/* The code of `len` bytes of text: the smallest of versions 1 to 4 that holds them (17, 32, 53, 78 bytes), byte mode,
 * error correction level L, the mask of the lowest penalty. bits: module (x, y) is bit (y * side + x) % 8 of byte
 * (y * side + x) / 8, 1 = dark; the bytes past the last module are 0. Returns the side in modules (21, 25, 29 or 33),
 * or 0 when the text is empty or too long */
unsigned ng_qr_encode(const char *text, unsigned len, uint8_t bits[NG_QR_BITS]);

static inline int ng_qr_dark(const uint8_t *bits, unsigned side, unsigned x, unsigned y)
{
    const unsigned i = y * side + x;
    return bits[i >> 3] >> (i & 7u) & 1;
}

#endif
