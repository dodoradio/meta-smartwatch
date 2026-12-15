/* SPDX-License-Identifier: MIT */
/* Development CLI. Real downloads require an explicit command and interactive consent. */
#include "lpa-wire.h"
#include "lpa-download.h"
#include <gbinder.h>
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define IFACE "vendor.qti.hardware.radio.lpa@1.0::IUimLpa"
typedef struct { GBinderHidlString name, value; } WireHeader;
static const GBinderWriterField header_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_STRING(WireHeader, name),
    GBINDER_WRITER_FIELD_HIDL_STRING(WireHeader, value),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType header_type = {
    GBINDER_WRITER_STRUCT_NAME_AND_SIZE(WireHeader), header_fields
};
static const GBinderWriterField user_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserRequest, activation),
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserRequest, confirmation),
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserRequest, nickname),
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(LpaUserRequest, iccid),
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserRequest, server.address),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType user_type = {
    GBINDER_WRITER_STRUCT_NAME_AND_SIZE(LpaUserRequest), user_fields
};
typedef struct {
    GMainLoop *loop;
    GBinderClient *client;
    const char *host, *ca;
    LpaHttpRequest request;
    LpaHttpResult result;
    GThread *worker;
    gboolean busy, awaiting_ack, stopping;
    int32_t seen[64];
    unsigned count;
    guint ack_timer;
    int exit_code;
    gboolean downloading, mock;
    LpaDownload download;
    char *activation, *confirmation;
    const char *mock_consent;
    int tty;
    guint tty_source, operation_timer, response_timer;
} Bridge;

static void download_action(Bridge *, unsigned);
static int send_user(Bridge *, uint32_t);

static void stop(Bridge *bridge)
{
    bridge->stopping = TRUE;
    if (!bridge->worker) g_main_loop_quit(bridge->loop);
}

static gboolean signal_cb(gpointer data)
{
    Bridge *bridge = data;
    if (bridge->downloading) {
        if (bridge->download.asking) {
            lpa_download_answer(&bridge->download, 0);
            send_user(bridge, 9);
        }
        bridge->exit_code = 130;
        fprintf(stderr, "Interrupted; modem operation may continue. Inspect profiles before retrying.\n");
    }
    stop(bridge);
    return G_SOURCE_CONTINUE;
}

static gboolean operation_timeout(gpointer data)
{
    Bridge *bridge = data;
    bridge->operation_timer = 0;
    bridge->exit_code = 1;
    fprintf(stderr, "Download deadline reached; outcome unknown. Inspect profiles before retrying.\n");
    stop(bridge);
    return G_SOURCE_REMOVE;
}

static gboolean response_timeout(gpointer data)
{
    Bridge *bridge = data;
    bridge->response_timer = 0;
    bridge->exit_code = 1;
    fprintf(stderr, "Profile query or consent response timeout; no automatic retry\n");
    stop(bridge);
    return G_SOURCE_REMOVE;
}

static int send_user(Bridge *bridge, uint32_t event)
{
    LpaUserRequest args = {0};
    GBinderLocalRequest *request;
    GBinderWriter writer;
    int32_t token;
    int status;
    args.event = event;
    args.activation.data.ptr = "";
    args.confirmation.data.ptr = "";
    args.nickname.data.ptr = "";
    args.server.address.data.ptr = "";
    if (event == 1) {
        token = bridge->download.add_token;
        args.activation.data.ptr = bridge->activation;
        args.activation.count = strlen(bridge->activation);
        args.confirmation.data.ptr = bridge->confirmation ? bridge->confirmation : "";
        args.confirmation.count = strlen(args.confirmation.data.ptr);
    } else if (event == 6) token = bridge->download.query_token;
    else if (event == 9) {
        token = bridge->download.consent_token;
        args.user_ok = !bridge->download.declined;
    } else return -EINVAL;
    request = gbinder_client_new_request(bridge->client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, token);
    gbinder_writer_append_struct(&writer, &args, &user_type, NULL);
    status = gbinder_client_transact_sync_oneway(bridge->client,
        GBINDER_FIRST_CALL_TRANSACTION + 1, request);
    gbinder_local_request_unref(request);
    if (!status && event != 1) {
        if (bridge->response_timer) g_source_remove(bridge->response_timer);
        bridge->response_timer = g_timeout_add_seconds(15, response_timeout, bridge);
    }
    return status;
}

static gboolean consent_input(gint fd, GIOCondition condition, gpointer data)
{
    Bridge *bridge = data;
    char answer[16] = {0};
    ssize_t size = read(fd, answer, sizeof(answer)-1);
    if (size < 0 && (errno == EAGAIN || errno == EINTR) && !(condition & G_IO_HUP))
        return G_SOURCE_CONTINUE;
    bridge->tty_source = 0;
    download_action(bridge, lpa_download_answer(&bridge->download,
        size > 0 && (!strcmp(answer, "yes\n") || !strcmp(answer, "yes\r\n"))));
    return G_SOURCE_REMOVE;
}

static void download_action(Bridge *bridge, unsigned action)
{
    int status = 0;
    if (!bridge->downloading || bridge->stopping) return;
    if (action & LPA_DL_FAILED) {
        bridge->exit_code = bridge->download.declined ? 3 : 1;
        fprintf(stderr, "Download failed or consent declined; inspect profiles before retrying\n");
        stop(bridge);
        return;
    }
    if (action & LPA_DL_DONE) {
        printf("Profile installation verified: profiles=%u baseline=%u; no enable request sent\n",
            bridge->download.profiles, bridge->download.baseline);
        stop(bridge);
        return;
    }
    if (action & LPA_DL_QUERY) status = send_user(bridge, 6);
    if (action & LPA_DL_ADD) {
        status = send_user(bridge, 1);
        lpa_code_free(bridge->activation); bridge->activation = NULL;
        lpa_code_free(bridge->confirmation); bridge->confirmation = NULL;
    }
    if (action & LPA_DL_CONSENT) {
        printf("Consent decision: %s\n", bridge->download.declined ? "deny" : "approve");
        status = send_user(bridge, 9);
    }
    if (action & LPA_DL_ASK) {
        if (bridge->mock && bridge->mock_consent) {
            download_action(bridge, lpa_download_answer(&bridge->download,
                !strcmp(bridge->mock_consent, "yes")));
        } else {
            uint32_t policy = bridge->download.policy;
            if (tcflush(bridge->tty, TCIFLUSH)) {
                fprintf(stderr, "Cannot prepare consent terminal; declining\n");
                download_action(bridge, lpa_download_answer(&bridge->download, 0));
                return;
            }
            dprintf(bridge->tty, "\nThe eUICC requests permission to install this profile.\n");
            if (policy & 1) dprintf(bridge->tty, "Policy: disabling this profile is prohibited.\n");
            if (policy & 2) dprintf(bridge->tty, "Policy: deleting this profile is prohibited.\n");
            if (policy & 4) dprintf(bridge->tty, "Policy: disabling this profile deletes it.\n");
            dprintf(bridge->tty, "Type yes to approve; any other answer declines: ");
            bridge->tty_source = g_unix_fd_add(bridge->tty, G_IO_IN | G_IO_HUP | G_IO_ERR,
                consent_input, bridge);
        }
    }
    if (status) {
        bridge->exit_code = 1;
        fprintf(stderr, "User request send failed: %d\n", status);
        stop(bridge);
        return;
    }
    action = lpa_download_verify(&bridge->download, !bridge->busy);
    if (action) download_action(bridge, action);
}

static void died(GBinderRemoteObject *remote, void *data)
{
    Bridge *bridge = data;
    (void)remote;
    fprintf(stderr, "LPA service died\n");
    bridge->exit_code = 1;
    stop(bridge);
}

static gboolean ack_timeout(gpointer data)
{
    Bridge *bridge = data;
    bridge->ack_timer = 0;
    fprintf(stderr, "HTTP completion acknowledgement timeout\n");
    bridge->exit_code = 1;
    stop(bridge);
    return G_SOURCE_REMOVE;
}

static gboolean finish_http(gpointer data)
{
    Bridge *bridge = data;
    LpaHttpResult *result = &bridge->result;
    GBinderLocalRequest *request = gbinder_client_new_request(bridge->client);
    GBinderWriter writer;
    WireHeader headers[LPA_HEADER_LIMIT] = {0};
    size_t i;
    int status;
    g_thread_join(bridge->worker);
    bridge->worker = NULL;
    if (bridge->stopping && bridge->downloading) {
        /* Do not continue provisioning with a successful HTTP completion after
         * decline, interruption or a terminal download error. */
        lpa_http_result_clear(result);
        result->token = bridge->request.token;
    }
    for (i = 0; i < result->header_count; i++) {
        headers[i].name.data.str = result->headers[i].name;
        headers[i].name.len = strlen(result->headers[i].name);
        headers[i].value.data.str = result->headers[i].value;
        headers[i].value.len = strlen(result->headers[i].value);
    }
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, result->token);
    gbinder_writer_append_int32(&writer, result->success ? 0 : 1);
    gbinder_writer_append_hidl_vec(&writer, result->body, result->size, 1);
    gbinder_writer_append_struct_vec(&writer, headers, result->header_count, &header_type);
    bridge->awaiting_ack = TRUE;
    status = gbinder_client_transact_sync_oneway(bridge->client,
        GBINDER_FIRST_CALL_TRANSACTION + 2, request);
    printf("http token=%d success=%d status=%ld bytes=%zu\n",
        result->token, result->success, result->status, result->size);
    gbinder_local_request_unref(request);
    lpa_http_result_clear(result);
    if (status) {
        fprintf(stderr, "HTTP completion send failed: %d\n", status);
        bridge->exit_code = 1;
        stop(bridge);
    } else if (bridge->stopping) {
        g_main_loop_quit(bridge->loop);
    } else {
        bridge->ack_timer = g_timeout_add_seconds(15, ack_timeout, bridge);
    }
    return G_SOURCE_REMOVE;
}

static gpointer http_worker(gpointer data)
{
    Bridge *bridge = data;
    lpa_http_run(&bridge->request, bridge->host, bridge->ca, 20, &bridge->result);
    g_idle_add(finish_http, bridge);
    return NULL;
}

static int read_buffer(void *data, const void **bytes, size_t *size)
{
    GBinderBuffer *buffer = gbinder_reader_read_buffer(data);
    if (!buffer) return 0;
    *bytes = buffer->data;
    *size = buffer->size;
    gbinder_buffer_free(buffer);
    /* The remote request still owns the underlying mapped buffer. */
    return 1;
}

static GBinderLocalReply *indication_cb(GBinderLocalObject *object,
    GBinderRemoteRequest *request, guint code, guint flags, int *status, void *data)
{
    Bridge *bridge = data;
    GBinderReader reader;
    unsigned i;
    (void)object; (void)flags;
    *status = 0;
    if (g_strcmp0(gbinder_remote_request_interface(request), IFACE "Indication")) {
        *status = -ENOSYS;
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    if (code == GBINDER_FIRST_CALL_TRANSACTION) {
        if ((bridge->downloading && bridge->download.phase != LPA_DL_ACTIVE) ||
            bridge->busy || bridge->stopping || bridge->count == G_N_ELEMENTS(bridge->seen) ||
            !lpa_http_decode(read_buffer, &reader, &bridge->request)) goto invalid;
        for (i = 0; i < bridge->count; i++)
            if (bridge->seen[i] == bridge->request.token) goto invalid;
        bridge->seen[bridge->count++] = bridge->request.token;
        bridge->busy = TRUE;
        bridge->worker = g_thread_new("lpa-http", http_worker, bridge);
    } else if (code == GBINDER_FIRST_CALL_TRANSACTION + 1) {
        const LpaProgress *progress = gbinder_reader_read_hidl_struct(&reader, LpaProgress);
        if (!progress || progress->consent > 1 || progress->progress < 0 || progress->progress > 100)
            goto invalid;
        printf("progress status=%u cause=%u percent=%d consent_required=%u\n",
            progress->status, progress->cause, progress->progress, progress->consent);
        if (bridge->downloading)
            download_action(bridge, lpa_download_progress(&bridge->download, progress));
    }
    return NULL;
invalid:
    fprintf(stderr, "Invalid, duplicate, overlapping or excess callback; stopping bridge\n");
    bridge->exit_code = 1;
    stop(bridge);
    return NULL;
}

static GBinderLocalReply *response_cb(GBinderLocalObject *object,
    GBinderRemoteRequest *request, guint code, guint flags, int *status, void *data)
{
    Bridge *bridge = data;
    GBinderReader reader;
    gint32 token = -1, result = -1;
    const char *reason = "unexpected_callback";
    guint32 user_event = G_MAXUINT32, user_result = G_MAXUINT32;
    (void)object; (void)flags;
    *status = 0;
    if (g_strcmp0(gbinder_remote_request_interface(request), IFACE "Response")) {
        *status = -ENOSYS;
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    if (code == GBINDER_FIRST_CALL_TRANSACTION && bridge->downloading) {
        const LpaUserResponse *response;
        if (!gbinder_reader_read_int32(&reader, &token)) {
            reason = "missing_user_token";
            goto invalid;
        }
        response = gbinder_reader_read_hidl_struct(&reader, LpaUserResponse);
        if (!response) { reason = "bad_user_layout"; goto invalid; }
        user_event = response->event;
        user_result = response->result;
        fprintf(stderr, "user_response wire_token=%d event=%u result=%u profiles=%u phase=%d query=%d add=%d consent=%d\n",
            token, user_event, user_result, response->profiles.count, bridge->download.phase,
            bridge->download.query_token, bridge->download.add_token, bridge->download.consent_token);
        if (response->profiles.count > 64 || response->result > 2) {
            reason = "invalid_user_fields";
            goto invalid;
        }
        if ((response->event == 6 && token == bridge->download.query_token) ||
            (response->event == 9 && token == bridge->download.consent_token)) {
            if (bridge->response_timer) g_source_remove(bridge->response_timer);
            bridge->response_timer = 0;
        }
        if (response->result == 2)
            fprintf(stderr, "Vendor requires a confirmation code; no automatic retry\n");
        download_action(bridge, lpa_download_response(&bridge->download, token,
            response->event, response->result, response->profiles.count));
        return NULL;
    }
    if (code != GBINDER_FIRST_CALL_TRANSACTION + 1) goto invalid;
    if (!bridge->awaiting_ack) { reason = "http_ack_without_request"; goto invalid; }
    if (!gbinder_reader_read_int32(&reader, &token)) { reason = "missing_http_token"; goto invalid; }
    if (!gbinder_reader_read_int32(&reader, &result)) { reason = "missing_http_result"; goto invalid; }
    if (!lpa_ack_matches(bridge->request.token, token, result)) {
        reason = result ? "http_ack_failure" : "http_ack_token_mismatch";
        goto invalid;
    }
    if (bridge->ack_timer) g_source_remove(bridge->ack_timer);
    bridge->ack_timer = 0;
    bridge->awaiting_ack = FALSE;
    bridge->busy = FALSE;
    lpa_http_request_clear(&bridge->request);
    printf("ack token=%d\n", token);
    download_action(bridge, 0);
    return NULL;
invalid:
    fprintf(stderr, "Unexpected or failed completion acknowledgement or user response\n");
    /* Protocol integers only: never dump activation codes, headers or bodies. */
    fprintf(stderr, "callback_failure reason=%s code=%u wire_token=%d expected_http=%d result=%d pending_http=%d user_event=%u user_result=%u\n",
        reason, code, token, bridge->request.token, result, bridge->awaiting_ack, user_event, user_result);
    bridge->exit_code = 1;
    stop(bridge);
    return NULL;
}

int main(int argc, char **argv)
{
    Bridge bridge = {0};
    GBinderServiceManager *sm;
    GBinderRemoteObject *remote;
    GBinderLocalObject *response, *indication;
    GBinderLocalRequest *request;
    GBinderRemoteReply *reply;
    GBinderWriter writer;
    int status;
    gboolean listen = argc == 4 && (!strcmp(argv[1], "listen") || !strcmp(argv[1], "mock-listen"));
    gboolean download = (argc == 5 || argc == 6) &&
        (!strcmp(argv[1], "download") || !strcmp(argv[1], "mock-download"));
    setvbuf(stdout, NULL, _IOLBF, 0);
    bridge.tty = -1;
    if (!listen && !download) {
        fprintf(stderr, "Usage: %s listen|mock-listen allowed-host ca-file\n"
            "       %s download|mock-download allowed-host ca-file activation-file [confirmation-file]\n", argv[0], argv[0]);
        return 2;
    }
    bridge.downloading = download;
    bridge.mock = !strncmp(argv[1], "mock-", 5);
    if (download) {
        bridge.mock_consent = bridge.mock ? getenv("CATSHARK_LPA_MOCK_CONSENT") : NULL;
        if (bridge.mock_consent && strcmp(bridge.mock_consent, "yes") && strcmp(bridge.mock_consent, "no")) {
            fprintf(stderr, "Mock consent must be yes or no\n"); return 2;
        }
        if (!bridge.mock_consent) {
            bridge.tty = open("/dev/tty", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
            if (bridge.tty < 0 || !isatty(bridge.tty)) {
                fprintf(stderr, "Download requires an interactive terminal for consent\n"); return 2;
            }
        }
        bridge.activation = lpa_code_read(argv[4]);
        bridge.confirmation = argc == 6 ? lpa_code_read(argv[5]) : NULL;
        if (!bridge.activation || (argc == 6 && !bridge.confirmation)) {
            fprintf(stderr, "Code files must be private regular files owned by this user, containing 1..255 printable bytes\n");
            lpa_code_free(bridge.activation); lpa_code_free(bridge.confirmation);
            return 2;
        }
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT)) return 1;
    bridge.host = argv[2]; bridge.ca = argv[3];
    bridge.loop = g_main_loop_new(NULL, FALSE);
    sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!sm) return 1;
    remote = gbinder_remote_object_ref(gbinder_servicemanager_get_service_sync(sm,
        bridge.mock ? IFACE "/CatsharkLpaMock" : IFACE "/UimLpa0", &status));
    if (!remote || status) { fprintf(stderr, "LPA service unavailable\n"); return 1; }
    bridge.client = gbinder_client_new(remote, IFACE);
    response = gbinder_servicemanager_new_local_object(sm, IFACE "Response", response_cb, &bridge);
    indication = gbinder_servicemanager_new_local_object(sm, IFACE "Indication", indication_cb, &bridge);
    if (!bridge.client || !response || !indication) return 1;
    gbinder_remote_object_add_death_handler(remote, died, &bridge);
    request = gbinder_client_new_request(bridge.client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_local_object(&writer, response);
    gbinder_writer_append_local_object(&writer, indication);
    reply = gbinder_client_transact_sync_reply(bridge.client, GBINDER_FIRST_CALL_TRANSACTION, request, &status);
    gbinder_local_request_unref(request);
    gbinder_remote_reply_unref(reply);
    if (status) { fprintf(stderr, "setCallback failed: %d\n", status); return 1; }
    g_unix_signal_add(SIGINT, signal_cb, &bridge);
    g_unix_signal_add(SIGTERM, signal_cb, &bridge);
    if (download) {
        puts("Download session starting; checking profile inventory before requesting download");
        bridge.operation_timer = g_timeout_add_seconds(600, operation_timeout, &bridge);
        download_action(&bridge, lpa_download_start(&bridge.download));
    } else puts("LPA bridge listening; no download or consent request will be initiated");
    if (!bridge.stopping) g_main_loop_run(bridge.loop);
    if (bridge.ack_timer) g_source_remove(bridge.ack_timer);
    if (bridge.response_timer) g_source_remove(bridge.response_timer);
    if (bridge.operation_timer) g_source_remove(bridge.operation_timer);
    if (bridge.tty_source) g_source_remove(bridge.tty_source);
    if (bridge.tty >= 0) close(bridge.tty);
    lpa_code_free(bridge.activation); lpa_code_free(bridge.confirmation);
    lpa_http_request_clear(&bridge.request);
    gbinder_local_object_drop(response); gbinder_local_object_drop(indication);
    gbinder_client_unref(bridge.client); gbinder_remote_object_unref(remote);
    gbinder_servicemanager_unref(sm); g_main_loop_unref(bridge.loop);
    curl_global_cleanup();
    return bridge.exit_code;
}
