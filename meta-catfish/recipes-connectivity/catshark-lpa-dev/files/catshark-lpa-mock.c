/* SPDX-License-Identifier: MIT */
/* Fake LPA peer. Registers a separate instance and never contacts the modem. */
#include <gbinder.h>
#include "lpa-wire.h"
#include <errno.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#define IFACE "vendor.qti.hardware.radio.lpa@1.0::IUimLpa"
#define TOKEN 31337
typedef struct { GBinderHidlString name, value; } Header;
typedef struct {
    gint32 token;
    GBinderHidlVec payload;
    GBinderHidlString content_type;
    GBinderHidlVec headers;
    GBinderHidlString url;
} Http;
static const GBinderWriterField header_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_STRING(Header, name),
    GBINDER_WRITER_FIELD_HIDL_STRING(Header, value),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType header_type = { GBINDER_WRITER_STRUCT_NAME_AND_SIZE(Header), header_fields };
static const GBinderWriterField http_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(Http, payload),
    GBINDER_WRITER_FIELD_HIDL_STRING(Http, content_type),
    GBINDER_WRITER_FIELD_HIDL_VEC(Http, headers, &header_type),
    GBINDER_WRITER_FIELD_HIDL_STRING(Http, url),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType http_type = { GBINDER_WRITER_STRUCT_NAME_AND_SIZE(Http), http_fields };
static GMainLoop *loop;
static GBinderClient *response, *indication;
static const char *url, *mode;
static int exit_code = 1;
static gboolean sent;
static gboolean download_mode, installed;
static int stage;
static gint32 add_token;

typedef struct {
    guint32 state;
    GBinderHidlVec iccid;
    GBinderHidlString name, nickname, provider;
    guint32 icon_type;
    GBinderHidlVec icon;
    guint32 profile_class, policy;
} Profile;
static const GBinderWriterField profile_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(Profile, iccid),
    GBINDER_WRITER_FIELD_HIDL_STRING(Profile, name),
    GBINDER_WRITER_FIELD_HIDL_STRING(Profile, nickname),
    GBINDER_WRITER_FIELD_HIDL_STRING(Profile, provider),
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(Profile, icon),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType profile_type = { GBINDER_WRITER_STRUCT_NAME_AND_SIZE(Profile), profile_fields };
static const GBinderWriterField response_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_VEC_BYTE(LpaUserResponse, eid),
    GBINDER_WRITER_FIELD_HIDL_VEC(LpaUserResponse, profiles, &profile_type),
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserResponse, smdp),
    GBINDER_WRITER_FIELD_HIDL_STRING(LpaUserResponse, smds),
    GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType response_type = { GBINDER_WRITER_STRUCT_NAME_AND_SIZE(LpaUserResponse), response_fields };
static const GBinderWriterType progress_type = { GBINDER_WRITER_STRUCT_NAME_AND_SIZE(LpaProgress), NULL };
G_STATIC_ASSERT(sizeof(Profile) == 104);

static int user_response(gint32 token, guint32 event, guint32 result, gboolean have_profile)
{
    LpaUserResponse args = {0};
    Profile profile = {0};
    GBinderLocalRequest *request = gbinder_client_new_request(response);
    GBinderWriter writer;
    int status;
    profile.state = 2; /* Installed but inactive; no automatic enable. */
    profile.name.data.str = "synthetic"; profile.name.len = 9;
    profile.nickname.data.str = ""; profile.provider.data.str = "";
    args.event = event; args.result = result;
    args.smdp.data.ptr = ""; args.smds.data.ptr = "";
    if (have_profile) { args.profiles.data.ptr = &profile; args.profiles.count = 1; }
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, token);
    gbinder_writer_append_struct(&writer, &args, &response_type, NULL);
    status = gbinder_client_transact_sync_oneway(response, GBINDER_FIRST_CALL_TRANSACTION, request);
    gbinder_local_request_unref(request);
    return status;
}

static int progress(guint32 status, gint32 percent)
{
    LpaProgress args = {0};
    GBinderLocalRequest *request = gbinder_client_new_request(indication);
    GBinderWriter writer;
    int result;
    args.status = status; args.progress = percent;
    if (status == 5) { args.policy = 3; args.consent = 1; }
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_struct(&writer, &args, &progress_type, NULL);
    result = gbinder_client_transact_sync_oneway(indication, GBINDER_FIRST_CALL_TRANSACTION + 1, request);
    gbinder_local_request_unref(request);
    return result;
}

static int read_buffer(void *data, const void **bytes, size_t *size)
{
    GBinderBuffer *buffer = gbinder_reader_read_buffer(data);
    if (!buffer) return 0;
    *bytes = buffer->data;
    *size = buffer->size;
    gbinder_buffer_free(buffer);
    return 1;
}

static char *embedded_string(GBinderReader *reader, const GBinderHidlString *str)
{
    LpaString wire = {0};
    wire.data.ptr = str->data.str;
    wire.count = str->len;
    /* The string descriptor is inside the header vector, already consumed. */
    return lpa_string_decode(read_buffer, reader, &wire);
}

static gboolean stop_cb(gpointer data)
{
    (void)data;
    g_main_loop_quit(loop);
    return G_SOURCE_CONTINUE;
}

static gboolean send_http(gpointer data)
{
    static const char body[] = "request\0bytes";
    Header header = {0};
    Http http = {0};
    GBinderLocalRequest *request;
    GBinderWriter writer;
    int status;
    (void)data;
    header.name.data.str = "X-Test"; header.name.len = 6;
    header.value.data.str = "valid"; header.value.len = 5;
    http.token = TOKEN;
    http.payload.data.ptr = body; http.payload.count = sizeof(body) - 1;
    http.content_type.data.str = "application/octet-stream";
    http.content_type.len = strlen(http.content_type.data.str);
    http.headers.data.ptr = &header; http.headers.count = 1;
    http.url.data.str = url; http.url.len = strlen(url);
    request = gbinder_client_new_request(indication);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_struct(&writer, &http, &http_type, NULL);
    sent = TRUE;
    status = gbinder_client_transact_sync_oneway(indication, GBINDER_FIRST_CALL_TRANSACTION, request);
    gbinder_local_request_unref(request);
    if (status) { fprintf(stderr, "Mock indication failed: %d\n", status); g_main_loop_quit(loop); }
    return G_SOURCE_REMOVE;
}

static int user_request(GBinderReader *reader)
{
    const LpaUserRequest *args;
    gint32 token;
    char *activation = NULL, *confirmation = NULL, *nickname = NULL, *address = NULL;
    int result = -1;
    if (!gbinder_reader_read_int32(reader, &token)) return -1;
    args = gbinder_reader_read_hidl_struct(reader, LpaUserRequest);
    if (!args) return -1;
    activation = lpa_string_decode(read_buffer, reader, &args->activation);
    confirmation = lpa_string_decode(read_buffer, reader, &args->confirmation);
    nickname = lpa_string_decode(read_buffer, reader, &args->nickname);
    /* The writer emits an empty child buffer for the unused ICCID vector. */
    if (!gbinder_reader_skip_buffer(reader)) goto out;
    address = lpa_string_decode(read_buffer, reader, &args->server.address);
    if (!activation || !confirmation || !nickname || !address || *nickname || *address ||
        args->iccid.count || args->reset_mask || args->server.operation) goto out;
    if (args->event == 6 && !*activation && !*confirmation && !args->user_ok) {
        if (!stage) {
            stage = 1;
            result = user_response(token, 6, 0, FALSE);
        } else if (stage == 4 && installed) {
            stage = 5;
            result = user_response(token, 6, 0, strcmp(mode, "download-inventory-unchanged"));
            if (!result) { puts("mock download inventory verified; no enable request received"); exit_code = 0; }
        }
    } else if (args->event == 1 && stage == 1 && !strcmp(activation, "mock-activation") &&
        (!*confirmation || !strcmp(confirmation, "mock-confirmation")) && !args->user_ok) {
        stage = 2; add_token = token;
        if (!strcmp(mode, "download-fail")) {
            result = user_response(token, 1, 1, FALSE);
            if (!result) { puts("mock add-profile failure sent"); exit_code = 0; }
        } else if (!strcmp(mode, "download-confirmation-required")) {
            result = user_response(token, 1, 2, FALSE);
            if (!result) { puts("mock confirmation-required response sent"); exit_code = 0; }
        } else {
            result = !strcmp(mode, "download-progress-first") ? 0 : user_response(token, 1, 0, FALSE);
            if (!result) {
                if (!strcmp(mode, "download-no-consent")) g_idle_add(send_http, NULL);
                else result = progress(5, 0);
            }
        }
    } else if (args->event == 9 && stage == 2 && !*activation && !*confirmation) {
        gboolean expect_yes = strcmp(mode, "download-deny") != 0;
        if (args->user_ok != expect_yes || !strcmp(mode, "download-no-consent")) goto out;
        stage = 3;
        result = user_response(token, 9, 0, FALSE);
        if (!result) {
            if (expect_yes) { puts("mock explicit consent approved"); g_idle_add(send_http, NULL); }
            else { puts("mock consent denied; no HTTP or installation sent"); exit_code = 0; }
        }
    }
out:
    g_free(activation); g_free(confirmation); g_free(nickname); g_free(address);
    return result;
}

static GBinderLocalReply *service_cb(GBinderLocalObject *object,
    GBinderRemoteRequest *request, guint code, guint flags, int *status, void *data)
{
    GBinderReader reader;
    (void)flags; (void)data;
    *status = 0;
    /* Optional IBase debug methods are not LPA protocol transactions. */
    if (g_strcmp0(gbinder_remote_request_interface(request), IFACE)) {
        *status = -ENOSYS;
        return NULL;
    }
    gbinder_remote_request_init_reader(request, &reader);
    if (code == GBINDER_FIRST_CALL_TRANSACTION && !response) {
        GBinderRemoteObject *resp = gbinder_reader_read_object(&reader);
        GBinderRemoteObject *ind = gbinder_reader_read_object(&reader);
        GBinderLocalReply *reply;
        GBinderWriter writer;
        if (!resp || !ind) goto invalid;
        response = gbinder_client_new(resp, IFACE "Response");
        indication = gbinder_client_new(ind, IFACE "Indication");
        gbinder_remote_object_unref(resp); gbinder_remote_object_unref(ind);
        if (!response || !indication) goto invalid;
        reply = gbinder_local_object_new_reply(object);
        gbinder_local_reply_init_writer(reply, &writer);
        gbinder_writer_append_int32(&writer, 0);
        if (!download_mode) g_idle_add(send_http, NULL);
        return reply;
    } else if (code == GBINDER_FIRST_CALL_TRANSACTION + 1 && download_mode) {
        if (user_request(&reader)) goto invalid;
        return NULL;
    } else if (code == GBINDER_FIRST_CALL_TRANSACTION + 2 && sent) {
        static const char expected[] = "reply\0bytes";
        gint32 token, result;
        gsize length, count, i;
        const void *body;
        const Header *headers;
        gboolean found = FALSE;
        GBinderLocalRequest *ack;
        GBinderWriter writer;
        if (!gbinder_reader_read_int32(&reader, &token) || token != TOKEN ||
            !gbinder_reader_read_int32(&reader, &result)) goto invalid;
        body = gbinder_reader_read_hidl_byte_vec(&reader, &length);
        if (!body) goto invalid;
        headers = gbinder_reader_read_hidl_type_vec(&reader, Header, &count);
        if (!headers || count > 64) goto invalid;
        for (i = 0; i < count; i++) {
            char *name = embedded_string(&reader, &headers[i].name);
            char *value = embedded_string(&reader, &headers[i].value);
            if (!name || !value) { g_free(name); g_free(value); goto invalid; }
            if (!strcmp(name, "X-Reply") && !strcmp(value, "retained")) found = TRUE;
            g_free(name); g_free(value);
        }
        if (!strcmp(mode, "failure")) {
            if (result != 1 || length || count) goto invalid;
        } else if (result || length != sizeof(expected)-1 || memcmp(body, expected, length) || !found) goto invalid;
        sent = FALSE;
        puts("mock completion verified: token, result, body and headers");
        exit_code = 0;
        if (!strcmp(mode, "no-ack")) return NULL;
        ack = gbinder_client_new_request(response);
        gbinder_local_request_init_writer(ack, &writer);
        gbinder_writer_append_int32(&writer, !strcmp(mode, "wrong-ack") ? TOKEN + 1 : TOKEN);
        gbinder_writer_append_int32(&writer, 0);
        if (gbinder_client_transact_sync_oneway(response, GBINDER_FIRST_CALL_TRANSACTION + 1, ack)) goto invalid;
        gbinder_local_request_unref(ack);
        if (download_mode) {
            stage = 4; installed = TRUE;
            if (progress(2, 25) || progress(3, 75) || progress(4, 100)) goto invalid;
            if (!strcmp(mode, "download-progress-first") && user_response(add_token, 1, 0, FALSE)) goto invalid;
        }
        return NULL;
    }
invalid:
    fprintf(stderr, "Mock received unexpected or invalid transaction\n");
    exit_code = 1;
    g_main_loop_quit(loop);
    *status = -1;
    return NULL;
}

int main(int argc, char **argv)
{
    GBinderServiceManager *sm;
    GBinderLocalObject *service;
    int status;
    static const char *modes[] = { "success", "failure", "wrong-ack", "no-ack",
        "download-success", "download-deny", "download-fail", "download-no-consent",
        "download-progress-first", "download-confirmation-required", "download-inventory-unchanged", NULL };
    unsigned i;
    for (i = 0; argc == 3 && modes[i] && strcmp(argv[2], modes[i]); i++) {}
    if (argc != 3 || !modes[i]) {
        fprintf(stderr, "Usage: %s https-url mode (see README for mock modes)\n", argv[0]);
        return 2;
    }
    url = argv[1]; mode = argv[2];
    download_mode = g_str_has_prefix(mode, "download-");
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop = g_main_loop_new(NULL, FALSE);
    sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!sm) return 1;
    service = gbinder_servicemanager_new_local_object(sm, IFACE, service_cb, NULL);
    /* HIDL addService takes only the instance; the object supplies its iface. */
    status = gbinder_servicemanager_add_service_sync(sm, "CatsharkLpaMock", service);
    if (status) { fprintf(stderr, "Cannot register isolated mock instance: %d\n", status); return 1; }
    g_unix_signal_add(SIGINT, stop_cb, NULL);
    g_unix_signal_add(SIGTERM, stop_cb, NULL);
    puts("Mock ready at IUimLpa/CatsharkLpaMock; start dev CLI in mock-listen mode");
    g_main_loop_run(loop);
    gbinder_client_unref(response); gbinder_client_unref(indication);
    gbinder_local_object_drop(service); gbinder_servicemanager_unref(sm);
    g_main_loop_unref(loop);
    return exit_code;
}
