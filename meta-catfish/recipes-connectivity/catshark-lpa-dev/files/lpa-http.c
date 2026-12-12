/* SPDX-License-Identifier: MIT */
#include "lpa-http.h"
#include <curl/curl.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int lpa_header_valid(const char *name, const char *value)
{
    const unsigned char *p;
    if (!name || !*name || !value || strlen(name) > 256 || strlen(value) > 8192)
        return 0;
    for (p = (const unsigned char *)name; *p; p++)
        if (!isalnum(*p) && !strchr("!#$%&'*+-.^_`|~", *p)) return 0;
    for (p = (const unsigned char *)value; *p; p++)
        if ((*p < 32 && *p != '\t') || *p == 127) return 0;
    return 1;
}

static int reserved(const char *name)
{
    return !strcasecmp(name, "Host") || !strcasecmp(name, "Content-Length") ||
        !strcasecmp(name, "Transfer-Encoding") || !strcasecmp(name, "Connection") ||
        !strcasecmp(name, "Proxy-Authorization") || !strcasecmp(name, "Expect");
}

static size_t body_cb(char *data, size_t unit, size_t count, void *opaque)
{
    LpaHttpResult *result = opaque;
    size_t size;
    void *next;
    if (unit && count > LPA_HTTP_LIMIT / unit) return 0;
    size = unit * count;
    if (size > LPA_HTTP_LIMIT - result->size) return 0;
    next = realloc(result->body, result->size + size + 1);
    if (!next) return 0;
    result->body = next;
    memcpy(result->body + result->size, data, size);
    result->size += size;
    result->body[result->size] = 0;
    return size;
}

static void clear_headers(LpaHttpResult *result)
{
    size_t i;
    for (i = 0; i < result->header_count; i++) {
        free(result->headers[i].name);
        free(result->headers[i].value);
    }
    result->header_count = 0;
}

static size_t header_cb(char *data, size_t unit, size_t count, void *opaque)
{
    LpaHttpResult *result = opaque;
    size_t size;
    char *line, *colon, *value, *end;
    if (unit && count > 16384 / unit) return 0;
    size = unit * count;
    if (size < 2) return 0;
    if (size >= 5 && !memcmp(data, "HTTP/", 5)) {
        clear_headers(result); /* Interim response headers are not final headers. */
        return size;
    }
    if (size == 2 && !memcmp(data, "\r\n", 2)) return size;
    line = strndup(data, size);
    if (!line) return 0;
    colon = strchr(line, ':');
    if (!colon) { free(line); return 0; }
    *colon = 0;
    value = colon + 1;
    while (*value == ' ' || *value == '\t') value++;
    end = line + size;
    while (end > value && (end[-1] == '\r' || end[-1] == '\n')) *--end = 0;
    if (!lpa_header_valid(line, value)) { free(line); return 0; }
    if (!reserved(line)) {
        LpaHeader *header;
        if (result->header_count == LPA_HEADER_LIMIT) { free(line); return 0; }
        header = &result->headers[result->header_count];
        header->name = strdup(line);
        header->value = strdup(value);
        if (!header->name || !header->value) {
            free(header->name); free(header->value); free(line); return 0;
        }
        result->header_count++;
    }
    free(line);
    return size;
}

void lpa_http_result_clear(LpaHttpResult *result)
{
    clear_headers(result);
    free(result->body);
    memset(result, 0, sizeof(*result));
}

void lpa_http_run(const LpaHttpRequest *request, const char *host, const char *ca,
    unsigned timeout, LpaHttpResult *result)
{
    CURLU *url = NULL;
    CURL *curl = NULL;
    struct curl_slist *headers = NULL, *next;
    char *scheme = NULL, *urlhost = NULL, *user = NULL, *fragment = NULL;
    size_t i;
    CURLcode code = CURLE_FAILED_INIT;
    memset(result, 0, sizeof(*result));
    result->token = request->token;
    if (!request->url || !host || !*host || request->size > LPA_HTTP_LIMIT ||
        (request->size && !request->body) || request->header_count > LPA_HEADER_LIMIT)
        goto out;
    url = curl_url();
    if (!url || curl_url_set(url, CURLUPART_URL, request->url, 0) ||
        curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) || strcmp(scheme, "https") ||
        curl_url_get(url, CURLUPART_HOST, &urlhost, 0) || strcasecmp(host, urlhost) ||
        !curl_url_get(url, CURLUPART_USER, &user, 0) ||
        !curl_url_get(url, CURLUPART_FRAGMENT, &fragment, 0)) goto out;
    for (i = 0; i <= request->header_count; i++) {
        const char *name = i ? request->headers[i-1].name : "Content-Type";
        const char *value = i ? request->headers[i-1].value : request->content_type;
        char *line;
        if (!value || !lpa_header_valid(name, value) || reserved(name) ||
            (i && !strcasecmp(name, "Content-Type"))) goto out;
        line = malloc(strlen(name) + strlen(value) + 3);
        if (!line) goto out;
        sprintf(line, "%s: %s", name, value);
        next = curl_slist_append(headers, line);
        free(line);
        if (!next) goto out;
        headers = next;
    }
    curl = curl_easy_init();
    if (!curl) goto out;
#define SET(option, value) do { if (curl_easy_setopt(curl, option, value)) goto out; } while (0)
    SET(CURLOPT_URL, request->url);
    SET(CURLOPT_PROTOCOLS_STR, "https");
    SET(CURLOPT_FOLLOWLOCATION, 0L);
    SET(CURLOPT_SSL_VERIFYPEER, 1L);
    SET(CURLOPT_SSL_VERIFYHOST, 2L);
    SET(CURLOPT_PROXY, "");
    if (ca) SET(CURLOPT_CAINFO, ca);
    SET(CURLOPT_CONNECTTIMEOUT, 5L);
    SET(CURLOPT_TIMEOUT, (long)(timeout ? timeout : 20));
    SET(CURLOPT_NOSIGNAL, 1L);
    SET(CURLOPT_HTTPHEADER, headers);
    SET(CURLOPT_POST, 1L);
    SET(CURLOPT_POSTFIELDS, request->size ? (char *)request->body : "");
    SET(CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)request->size);
    SET(CURLOPT_WRITEFUNCTION, body_cb);
    SET(CURLOPT_WRITEDATA, result);
    SET(CURLOPT_HEADERFUNCTION, header_cb);
    SET(CURLOPT_HEADERDATA, result);
    code = curl_easy_perform(curl);
    if (code == CURLE_OK && curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result->status) == CURLE_OK)
        result->success = result->status == 200;
out:
    if (!result->success) {
        /* A failure completion contains no partial or error-page payload. */
        free(result->body); result->body = NULL; result->size = 0;
        clear_headers(result);
    }
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    curl_url_cleanup(url);
    curl_free(scheme); curl_free(urlhost); curl_free(user); curl_free(fragment);
}
