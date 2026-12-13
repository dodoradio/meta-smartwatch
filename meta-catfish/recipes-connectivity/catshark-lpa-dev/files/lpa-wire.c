/* SPDX-License-Identifier: MIT */
#include "lpa-wire.h"
#include <stdlib.h>
#include <string.h>
_Static_assert(sizeof(LpaWireHttp) == 72, "HIDL HTTP layout");
_Static_assert(sizeof(LpaWireHeader) == 32, "HIDL header layout");
_Static_assert(sizeof(LpaProgress) == 20, "HIDL progress layout");
_Static_assert(sizeof(LpaUserRequest) == 104, "HIDL user request layout");
_Static_assert(sizeof(LpaUserResponse) == 72, "HIDL user response layout");

int lpa_ack_matches(int32_t expected, int32_t token, int32_t result)
{
    return expected == token && result == 0;
}

static int buffer(LpaReadBuffer read, void *ctx, const LpaVector *vec,
    size_t size, const void **data)
{
    size_t actual;
    if (!vec->data.ptr) { *data = NULL; return size == 0; }
    return read(ctx, data, &actual) && *data == vec->data.ptr && actual == size;
}

char *lpa_string_decode(LpaReadBuffer read, void *ctx, const LpaString *str)
{
    const void *data;
    if (str->count > 8192 || !buffer(read, ctx, str, str->count + 1, &data) ||
        !data || ((const char *)data)[str->count] || memchr(data, 0, str->count))
        return NULL;
    return strndup(data, str->count);
}

void lpa_http_request_clear(LpaHttpRequest *request)
{
    size_t i;
    free(request->url); free(request->content_type); free(request->body);
    for (i = 0; i < request->header_count; i++) {
        free(request->headers[i].name); free(request->headers[i].value);
    }
    memset(request, 0, sizeof(*request));
}

int lpa_http_decode(LpaReadBuffer read, void *ctx, LpaHttpRequest *request)
{
    const void *data;
    const LpaWireHttp *wire;
    const LpaWireHeader *headers;
    size_t size, i;
    memset(request, 0, sizeof(*request));
    if (!read(ctx, &data, &size) || !data || size != sizeof(*wire)) return 0;
    wire = data;
    request->token = wire->token;
    if (wire->payload.count > LPA_HTTP_LIMIT || wire->headers.count > LPA_HEADER_LIMIT ||
        !buffer(read, ctx, &wire->payload, wire->payload.count, &data)) goto fail;
    request->size = wire->payload.count;
    if (request->size) {
        request->body = malloc(request->size);
        if (!request->body) goto fail;
        memcpy(request->body, data, request->size);
    }
    request->content_type = lpa_string_decode(read, ctx, &wire->content_type);
    if (!request->content_type ||
        !buffer(read, ctx, &wire->headers, wire->headers.count * sizeof(*headers), &data)) goto fail;
    headers = data;
    for (i = 0; i < wire->headers.count; i++) {
        LpaHeader *header = &request->headers[request->header_count++];
        header->name = lpa_string_decode(read, ctx, &headers[i].name);
        header->value = lpa_string_decode(read, ctx, &headers[i].value);
        if (!lpa_header_valid(header->name, header->value)) goto fail;
    }
    request->url = lpa_string_decode(read, ctx, &wire->url);
    if (!request->url || !lpa_header_valid("Content-Type", request->content_type)) goto fail;
    return 1;
fail:
    lpa_http_request_clear(request);
    return 0;
}
