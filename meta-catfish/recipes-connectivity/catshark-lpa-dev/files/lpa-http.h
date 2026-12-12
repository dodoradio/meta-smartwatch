/* SPDX-License-Identifier: MIT */
#ifndef LPA_HTTP_H
#define LPA_HTTP_H
#include <stddef.h>
#include <stdint.h>
#define LPA_HTTP_LIMIT (1024 * 1024)
#define LPA_HEADER_LIMIT 64
typedef struct { char *name, *value; } LpaHeader;
typedef struct {
    int32_t token;
    char *url, *content_type;
    unsigned char *body;
    size_t size, header_count;
    LpaHeader headers[LPA_HEADER_LIMIT];
} LpaHttpRequest;
typedef struct {
    int32_t token;
    int success;
    long status;
    unsigned char *body;
    size_t size, header_count;
    LpaHeader headers[LPA_HEADER_LIMIT];
} LpaHttpResult;
/* All inputs are owned by the caller; returned buffers are owned by result. */
void lpa_http_run(const LpaHttpRequest *, const char *host, const char *ca,
    unsigned timeout, LpaHttpResult *);
void lpa_http_result_clear(LpaHttpResult *);
int lpa_header_valid(const char *, const char *);
#endif
