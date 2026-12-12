/* SPDX-License-Identifier: MIT */
#ifndef LPA_WIRE_H
#define LPA_WIRE_H
#include "lpa-http.h"
typedef struct {
    union { uint64_t bits; const void *ptr; } data;
    uint32_t count;
    uint8_t owned, pad[3];
} __attribute__((aligned(8))) LpaVector;
typedef LpaVector LpaString;
typedef struct { LpaString name, value; } LpaWireHeader;
typedef struct {
    int32_t token;
    LpaVector payload;
    LpaString content_type;
    LpaVector headers;
    LpaString url;
} LpaWireHttp;
typedef struct { uint32_t status, cause; int32_t progress; uint32_t policy; uint8_t consent; uint8_t pad[3]; } LpaProgress;
/* The adapter returns the next Binder buffer. Its data stays valid while decoding. */
typedef int (*LpaReadBuffer)(void *, const void **, size_t *);
char *lpa_string_decode(LpaReadBuffer, void *, const LpaString *);
int lpa_http_decode(LpaReadBuffer, void *, LpaHttpRequest *);
void lpa_http_request_clear(LpaHttpRequest *);
int lpa_ack_matches(int32_t expected, int32_t token, int32_t result);
#endif
