/* SPDX-License-Identifier: MIT */
/* Development-only bridge. There are deliberately no profile mutation requests. */
#include "lpa-wire.h"
#include <gbinder.h>
#include <errno.h>
#include <glib-unix.h>
#include <curl/curl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
} Bridge;

static void stop(Bridge *bridge)
{
    bridge->stopping = TRUE;
    if (!bridge->worker) g_main_loop_quit(bridge->loop);
}

static gboolean signal_cb(gpointer data)
{
    stop(data);
    return G_SOURCE_CONTINUE;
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
        if (bridge->busy || bridge->stopping || bridge->count == G_N_ELEMENTS(bridge->seen) ||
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
        /* A future provisioning client must ask before sending any consent. */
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
    gint32 token, result;
    (void)object; (void)flags;
    *status = 0;
    if (g_strcmp0(gbinder_remote_request_interface(request), IFACE "Response")) {
        *status = -ENOSYS;
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    if (code != GBINDER_FIRST_CALL_TRANSACTION + 1 || !bridge->awaiting_ack ||
        !gbinder_reader_read_int32(&reader, &token) ||
        !gbinder_reader_read_int32(&reader, &result) ||
        !lpa_ack_matches(bridge->request.token, token, result)) {
        fprintf(stderr, "Unexpected or failed completion acknowledgement\n");
        bridge->exit_code = 1;
        stop(bridge);
    } else {
        if (bridge->ack_timer) g_source_remove(bridge->ack_timer);
        bridge->ack_timer = 0;
        bridge->awaiting_ack = FALSE;
        bridge->busy = FALSE;
        lpa_http_request_clear(&bridge->request);
        printf("ack token=%d\n", token);
    }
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
    if (argc != 4 || (strcmp(argv[1], "listen") && strcmp(argv[1], "mock-listen"))) {
        fprintf(stderr, "Usage: %s listen|mock-listen allowed-host ca-file\nNo profile-changing commands are implemented.\n", argv[0]);
        return 2;
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT)) return 1;
    bridge.host = argv[2]; bridge.ca = argv[3];
    bridge.loop = g_main_loop_new(NULL, FALSE);
    sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!sm) return 1;
    remote = gbinder_remote_object_ref(gbinder_servicemanager_get_service_sync(sm,
        !strcmp(argv[1], "mock-listen") ? IFACE "/CatsharkLpaMock" : IFACE "/UimLpa0", &status));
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
    puts("LPA bridge listening; no download or consent request will be initiated");
    g_main_loop_run(bridge.loop);
    if (bridge.ack_timer) g_source_remove(bridge.ack_timer);
    lpa_http_request_clear(&bridge.request);
    gbinder_local_object_drop(response); gbinder_local_object_drop(indication);
    gbinder_client_unref(bridge.client); gbinder_remote_object_unref(remote);
    gbinder_servicemanager_unref(sm); g_main_loop_unref(bridge.loop);
    curl_global_cleanup();
    return bridge.exit_code;
}
