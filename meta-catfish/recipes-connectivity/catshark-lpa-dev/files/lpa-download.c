/* SPDX-License-Identifier: MIT */
#include "lpa-download.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned fail(LpaDownload *state)
{
    state->phase = LPA_DL_ERROR;
    return LPA_DL_FAILED;
}

unsigned lpa_download_start(LpaDownload *state)
{
    memset(state, 0, sizeof(*state));
    state->next_token = 1;
    state->query_token = state->next_token++;
    return LPA_DL_QUERY;
}

unsigned lpa_download_response(LpaDownload *s, int32_t token, uint32_t event,
    uint32_t result, uint32_t profiles)
{
    if (result) return fail(s);
    if (event == 6 && token == s->query_token && s->phase == LPA_DL_BASELINE) {
        s->baseline = profiles;
        s->phase = LPA_DL_ACTIVE;
        s->add_token = s->next_token++;
        s->add_pending = 1;
        return LPA_DL_ADD;
    }
    if (event == 6 && token == s->query_token && s->phase == LPA_DL_VERIFY) {
        s->profiles = profiles;
        if (profiles <= s->baseline) return fail(s);
        s->phase = LPA_DL_FINISHED;
        return LPA_DL_DONE;
    }
    if (s->phase != LPA_DL_ACTIVE) return fail(s);
    if (event == 1 && token == s->add_token && s->add_pending) {
        s->add_pending = 0;
        s->add_accepted = 1;
        return 0;
    }
    if (event == 9 && token == s->consent_token && s->consent_pending) {
        s->consent_pending = 0;
        return s->declined ? fail(s) : 0;
    }
    return fail(s);
}

unsigned lpa_download_progress(LpaDownload *s, const LpaProgress *p)
{
    if (!p || s->phase != LPA_DL_ACTIVE || p->consent > 1 ||
        p->progress < 0 || p->progress > 100 || p->cause > 4) return fail(s);
    switch (p->status) {
    case 1: return fail(s);
    case 2: case 3: return 0;
    case 4: s->installed = 1; return 0;
    case 5:
        if (s->asking || s->consent_pending || s->installed || (p->policy & ~7U)) return fail(s);
        s->asking = 1; s->policy = p->policy;
        return LPA_DL_ASK;
    default: return fail(s);
    }
}

unsigned lpa_download_answer(LpaDownload *s, int yes)
{
    if (s->phase != LPA_DL_ACTIVE || !s->asking || s->consent_pending) return fail(s);
    s->asking = 0;
    s->consent_pending = 1;
    s->declined = !yes;
    s->consent_token = s->next_token++;
    return LPA_DL_CONSENT;
}

unsigned lpa_download_verify(LpaDownload *s, int http_idle)
{
    if (s->phase == LPA_DL_ACTIVE && s->installed && s->add_accepted &&
        !s->asking && !s->consent_pending && !s->declined && http_idle) {
        s->phase = LPA_DL_VERIFY;
        s->query_token = s->next_token++;
        return LPA_DL_QUERY;
    }
    return 0;
}

void lpa_code_free(char *code)
{
    if (code) {
        volatile unsigned char *p = (volatile unsigned char *)code;
        size_t size = strlen(code);
        while (size--) *p++ = 0;
        free(code);
    }
}

char *lpa_code_read(const char *path)
{
    struct stat st;
    char data[258] = {0}, *result = NULL;
    ssize_t size;
    size_t i;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077) || st.st_size < 1 || st.st_size > 256) goto out;
    size = read(fd, data, sizeof(data)-1);
    if (size != st.st_size) goto out;
    if (size && data[size-1] == '\n') size--;
    if (!size || size >= 256) goto out; /* Vendor QMI limit is 256 incl. NUL. */
    for (i = 0; i < (size_t)size; i++)
        if ((unsigned char)data[i] < 32 || (unsigned char)data[i] > 126) goto out;
    result = strndup(data, size);
out:
    {
        volatile char *p = data;
        for (i = 0; i < sizeof(data); i++) p[i] = 0;
    }
    close(fd);
    return result;
}
