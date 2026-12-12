/* SPDX-License-Identifier: MIT */
/* Read-only probe for the Catshark Qualcomm LPA 1.0 service.
 * Interface layout reference:
 * https://github.com/iscle/vendor_qcom_proprietary/tree/master/commonsys-intf/telephony/interfaces/hal/lpa/1.0
 * Live IUimLpa hash matched hal/current.txt on 2026-12-12:
 * 4ce1496dcb6daad3b615965d95b3fb2c4de218db37c94dacb9c37a5b2629182c
 * This client never prints EIDs, ICCIDs or profile names.
 */
#include <gbinder.h>
#include <stdio.h>
#include <string.h>

#define IFACE "vendor.qti.hardware.radio.lpa@1.0::IUimLpa"
#define RESPONSE "vendor.qti.hardware.radio.lpa@1.0::IUimLpaResponse"
#define INDICATION "vendor.qti.hardware.radio.lpa@1.0::IUimLpaIndication"

typedef struct {
    guint32 operation;
    GBinderHidlString address;
} ServerRequest;

typedef struct {
    guint32 event;
    GBinderHidlString activation, confirmation, nickname;
    GBinderHidlVec iccid;
    gint32 reset_mask;
    guint8 user_ok;
    ServerRequest server;
} Request;

typedef struct {
    guint32 event, result;
    GBinderHidlVec eid, profiles;
    GBinderHidlString smdp, smds;
} Response;

G_STATIC_ASSERT(sizeof(Request) == 104);
G_STATIC_ASSERT(sizeof(Response) == 72);

static const GBinderWriterField fields[] = {
    GBINDER_WRITER_FIELD_HIDL_STRING(Request, activation),
    GBINDER_WRITER_FIELD_HIDL_STRING(Request, confirmation),
    GBINDER_WRITER_FIELD_HIDL_STRING(Request, nickname),
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(Request, iccid),
    GBINDER_WRITER_FIELD_HIDL_STRING(Request, server.address),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType request_type = {
    GBINDER_WRITER_STRUCT_NAME_AND_SIZE(Request), fields
};
static GMainLoop *loop;
static guint32 event;
static int result = 1;

static GBinderLocalReply *indication_cb(GBinderLocalObject *object,
    GBinderRemoteRequest *request, guint code, guint flags,
    int *status, void *data)
{
    (void)object; (void)request; (void)code; (void)flags; (void)data;
    *status = 0;
    /* Read-only requests require no indication handling or HTTP activity. */
    return NULL;
}

static gboolean timeout_cb(gpointer unused)
{
    (void)unused;
    fprintf(stderr, "LPA response timeout\n");
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

static GBinderLocalReply *response_cb(GBinderLocalObject *object,
    GBinderRemoteRequest *request, guint code, guint flags,
    int *status, void *data)
{
    GBinderReader reader;
    gint32 token;
    const Response *response;
    (void)object; (void)flags; (void)data;
    *status = 0;
    if (code != GBINDER_FIRST_CALL_TRANSACTION) return NULL;
    gbinder_remote_request_init_reader(request, &reader);
    if (!gbinder_reader_read_int32(&reader, &token) || token != (gint32)event) {
        fprintf(stderr, "Invalid response token\n");
        g_main_loop_quit(loop);
        return NULL;
    }
    response = gbinder_reader_read_hidl_struct(&reader, Response);
    if (!response || response->event != event) {
        fprintf(stderr, "Invalid LPA response\n");
    } else {
        printf("event=%u result=%u", event, response->result);
        if (!response->result) {
            if (event == 8) printf(" eid_bytes=%u", response->eid.count);
            if (event == 6) printf(" profiles=%u", response->profiles.count);
            result = 0;
        }
        putchar('\n');
    }
    g_main_loop_quit(loop);
    return NULL;
}

int main(int argc, char **argv)
{
    GBinderServiceManager *sm;
    GBinderRemoteObject *remote;
    GBinderLocalObject *callback;
    GBinderLocalObject *indication;
    GBinderClient *client;
    GBinderLocalRequest *request;
    GBinderRemoteReply *reply;
    GBinderWriter writer;
    Request args = {0};
    int status = -1;
    guint timer;

    if (argc != 2 || (strcmp(argv[1], "eid") && strcmp(argv[1], "profiles"))) {
        fprintf(stderr, "Usage: %s eid|profiles\n", argv[0]);
        return 2;
    }
    event = !strcmp(argv[1], "eid") ? 8 : 6;
    loop = g_main_loop_new(NULL, FALSE);
    sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!sm) return 1;
    remote = gbinder_remote_object_ref(gbinder_servicemanager_get_service_sync(
        sm, IFACE "/UimLpa0", &status));
    if (!remote || status) {
        fprintf(stderr, "LPA service unavailable: %d\n", status);
        return 1;
    }
    client = gbinder_client_new(remote, IFACE);
    callback = gbinder_servicemanager_new_local_object(sm, RESPONSE, response_cb, NULL);
    indication = gbinder_servicemanager_new_local_object(sm, INDICATION, indication_cb, NULL);
    if (!client || !callback || !indication) return 1;
    request = gbinder_client_new_request(client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_local_object(&writer, callback);
    gbinder_writer_append_local_object(&writer, indication);
    reply = gbinder_client_transact_sync_reply(client,
        GBINDER_FIRST_CALL_TRANSACTION, request, &status);
    gbinder_local_request_unref(request);
    gbinder_remote_reply_unref(reply);
    if (status) {
        fprintf(stderr, "LPA setCallback failed: %d\n", status);
        return 1;
    }
    args.event = event;
    args.activation.data.str = "";
    args.confirmation.data.str = "";
    args.nickname.data.str = "";
    args.server.address.data.str = "";
    request = gbinder_client_new_request(client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, event);
    gbinder_writer_append_struct(&writer, &args, &request_type, NULL);
    timer = g_timeout_add_seconds(15, timeout_cb, NULL);
    status = gbinder_client_transact_sync_oneway(client,
        GBINDER_FIRST_CALL_TRANSACTION + 1, request);
    gbinder_local_request_unref(request);
    if (!status) g_main_loop_run(loop);
    else fprintf(stderr, "LPA request failed: %d\n", status);
    if (g_main_context_find_source_by_id(NULL, timer)) g_source_remove(timer);
    gbinder_local_object_drop(callback);
    gbinder_local_object_drop(indication);
    gbinder_client_unref(client);
    gbinder_remote_object_unref(remote);
    gbinder_servicemanager_unref(sm);
    g_main_loop_unref(loop);
    return result;
}
