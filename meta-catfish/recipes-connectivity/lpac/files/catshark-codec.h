/* SPDX-License-Identifier: MIT */
#ifndef CATSHARK_CODEC_H
#define CATSHARK_CODEC_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

#define CATSHARK_HEX_LIMIT 8192
static int catshark_p2(const char *text, int32_t *value)
{
    char *end;
    long number;
    if (!text) { *value = -1; return 1; }
    if (!*text || (*text != '-' && (*text < '0' || *text > '9'))) return 0;
    errno = 0;
    number = strtol(text, &end, 10);
    if (errno || *end || number < -1 || number > 255) return 0;
    *value = number;
    return 1;
}
static int catshark_nibble(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int catshark_hex(const char *hex, size_t length, unsigned char *bytes)
{
    size_t i;
    if (!hex || length > CATSHARK_HEX_LIMIT || (length & 1)) return 0;
    for (i = 0; i < length; i += 2) {
        int high = catshark_nibble(hex[i]), low = catshark_nibble(hex[i + 1]);
        if (high < 0 || low < 0) return 0;
        if (bytes) bytes[i / 2] = (high << 4) | low;
    }
    return 1;
}
static int catshark_apdu_valid(const uint8_t *tx, size_t length)
{
    /* Short APDU case 2 (Le) or 3 (Lc+data); no extended/case-4 encoding. */
    return tx && length >= 5 && length <= 261 &&
        (length == 5 || (tx[4] &&
         (length == (size_t)tx[4] + 5)));
}
#endif
