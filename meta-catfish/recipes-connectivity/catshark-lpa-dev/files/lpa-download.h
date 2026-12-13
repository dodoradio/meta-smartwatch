/* SPDX-License-Identifier: MIT */
#ifndef LPA_DOWNLOAD_H
#define LPA_DOWNLOAD_H
#include "lpa-wire.h"
enum { LPA_DL_QUERY = 1, LPA_DL_ADD = 2, LPA_DL_ASK = 4,
       LPA_DL_CONSENT = 8, LPA_DL_DONE = 16, LPA_DL_FAILED = 32 };
enum { LPA_DL_BASELINE, LPA_DL_ACTIVE, LPA_DL_VERIFY, LPA_DL_FINISHED, LPA_DL_ERROR };
typedef struct {
    int phase, add_pending, add_accepted, installed, asking, consent_pending, declined;
    int32_t next_token, query_token, add_token, consent_token;
    uint32_t baseline, profiles, policy;
} LpaDownload;
unsigned lpa_download_start(LpaDownload *);
unsigned lpa_download_response(LpaDownload *, int32_t token, uint32_t event,
    uint32_t result, uint32_t profiles);
unsigned lpa_download_progress(LpaDownload *, const LpaProgress *);
unsigned lpa_download_answer(LpaDownload *, int yes);
unsigned lpa_download_verify(LpaDownload *, int http_idle);
/* Returns a private, printable ASCII code (1..255 bytes), or NULL. */
char *lpa_code_read(const char *path);
void lpa_code_free(char *);
#endif
