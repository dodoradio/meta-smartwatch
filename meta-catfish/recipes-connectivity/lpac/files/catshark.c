/* SPDX-License-Identifier: MIT */
#include <driver.h>
#include <euicc/interface.h>
#include <gbinder.h>
#include <glib-unix.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include "catshark-codec.h"

#define RADIO "android.hardware.radio@1.0::IRadio"
#define RESPONSE "android.hardware.radio@1.0::IRadioResponse"
#define INDICATION "android.hardware.radio@1.0::IRadioIndication"
#define BASIC 105
#define OPEN 106
#define CLOSE 107
#define TRANSMIT 108
#define ACK 130
#define DEADLINE_MS 15000

struct response_info { int32_t type, serial, error; };
struct io_result { int32_t sw1, sw2; GBinderHidlString data; };
struct apdu { int32_t channel, cla, ins, p1, p2, p3; GBinderHidlString data; };
static const GBinderWriterField apdu_fields[] = {
    GBINDER_WRITER_FIELD_HIDL_STRING(struct apdu, data), GBINDER_WRITER_FIELD_END()
};
static const GBinderWriterType apdu_type = {
    GBINDER_WRITER_STRUCT_NAME_AND_SIZE(struct apdu), apdu_fields
};
_Static_assert(sizeof(struct response_info) == 12, "radio response layout");
_Static_assert(sizeof(struct io_result) == 24, "IccIoResult layout");
_Static_assert(sizeof(struct apdu) == 40, "SimApdu layout");

static struct {
    GBinderServiceManager *sm;
    GBinderRemoteObject *remote;
    GBinderClient *client;
    GBinderLocalObject *response, *indication;
    gulong discovery, transaction, acknowledgement, death;
    guint deadline, sigint, sigterm, ack_queued;
    int serial, expected, channel, result, p2;
    gboolean done, broken, interrupted;
    int sw1, sw2;
    char *hex;
} state;

static void fail(int error)
{
    state.result = error;
    state.done = TRUE;
}
static gboolean expired(gpointer unused)
{
    (void)unused;
    state.deadline = 0;
    state.broken = TRUE;
    fprintf(stderr, "catshark: operation timeout\n");
    fail(-ETIMEDOUT);
    return G_SOURCE_REMOVE;
}
static gboolean interrupted(gpointer unused)
{
    (void)unused;
    state.interrupted = TRUE;
    fail(-EINTR);
    return G_SOURCE_CONTINUE;
}
static void died(GBinderRemoteObject *remote, void *unused)
{
    (void)remote; (void)unused;
    state.broken = TRUE;
    fail(-ENODEV);
}
static void begin(int expected)
{
    state.expected = expected;
    state.done = FALSE;
    state.result = 0;
    state.deadline = g_timeout_add(DEADLINE_MS, expired, NULL);
}
static int wait_reply(void)
{
    while (!state.broken && !state.interrupted &&
           (!state.done || state.transaction || state.acknowledgement))
        g_main_context_iteration(NULL, TRUE);
    if (state.deadline) { g_source_remove(state.deadline); state.deadline = 0; }
    if (state.transaction) {
        gbinder_client_cancel(state.client, state.transaction);
        state.transaction = 0;
    }
    if (state.acknowledgement) {
        gbinder_client_cancel(state.client, state.acknowledgement);
        state.acknowledgement = 0;
    }
    state.ack_queued = 0;
    if (state.discovery) {
        gbinder_servicemanager_cancel(state.sm, state.discovery);
        state.discovery = 0;
    }
    return state.result;
}
static void sent(GBinderClient *client, GBinderRemoteReply *reply, int status, void *unused)
{
    GBinderReader reader;
    int32_t exception;
    (void)client; (void)unused;
    state.transaction = 0;
    if (status) { fail(-EIO); return; }
    if (state.expected == 0) {
        if (!reply) { fail(-EPROTO); return; }
        gbinder_remote_reply_init_reader(reply, &reader);
        if (!gbinder_reader_read_int32(&reader, &exception) || exception) fail(-EPROTO);
        else state.done = TRUE;
    }
}
static void acknowledge(void);
static void ack_sent(GBinderClient *client, GBinderRemoteReply *reply, int status, void *unused)
{
    (void)client; (void)reply; (void)unused;
    state.acknowledgement = 0;
    if (status) { state.broken = TRUE; fail(-EIO); }
    else if (state.ack_queued) { state.ack_queued--; acknowledge(); }
}
static void acknowledge(void)
{
    GBinderLocalRequest *request;
    if (state.acknowledgement) {
        if (state.ack_queued == 4096) { state.broken = TRUE; fail(-EPROTO); }
        else state.ack_queued++;
        return;
    }
    request = gbinder_client_new_request(state.client);
    {
        state.acknowledgement = gbinder_client_transact(state.client, ACK,
            GBINDER_TX_FLAG_ONEWAY, request, ack_sent, NULL, NULL);
        if (!state.acknowledgement) { state.broken = TRUE; fail(-EIO); }
    }
    gbinder_local_request_unref(request);
}
static char *read_hex(GBinderReader *reader, const GBinderHidlString *string)
{
    GBinderBuffer *buffer;
    char *copy = NULL;
    if (string->len > CATSHARK_HEX_LIMIT) return NULL;
    buffer = gbinder_reader_read_buffer(reader);
    if (!buffer) return NULL;
    if (buffer->data == string->data.str && buffer->size == string->len + 1 &&
        buffer->data && !((char *)buffer->data)[string->len] &&
        !memchr(buffer->data, 0, string->len) &&
        catshark_hex(buffer->data, string->len, NULL))
        copy = strndup(buffer->data, string->len);
    gbinder_buffer_free(buffer);
    return copy;
}
static GBinderLocalReply *response(GBinderLocalObject *object, GBinderRemoteRequest *request,
    guint code, guint flags, int *status, void *unused)
{
    GBinderReader reader;
    const struct response_info *info;
    const char *iface = gbinder_remote_request_interface(request);
    (void)object; (void)flags; (void)unused;
    *status = 0;
    if (!iface || strcmp(iface, RESPONSE)) { *status = -ENOSYS; return NULL; }
    if (code != OPEN - 1 && code != CLOSE - 1 && code != TRANSMIT - 1 &&
        code != BASIC - 1) return NULL; /* Includes acknowledgeRequest(serial). */
    gbinder_remote_request_init_reader(request, &reader);
    info = gbinder_reader_read_hidl_struct(&reader, struct response_info);
    if (!info) { fail(-EPROTO); return NULL; }
    if (info->type == 2) acknowledge();
    if (state.done || code != (guint)state.expected || info->serial != state.serial)
        return NULL;
    if (info->type == 1) return NULL; /* ACK alone is not the final reply. */
    if (info->type != 0 && info->type != 2) { fail(-EPROTO); return NULL; }
    if (info->error) {
        fprintf(stderr, "catshark: response=%u radio_error=%d\n", code, info->error);
        fail(-EIO);
        return NULL;
    }
    if (code == OPEN - 1) {
        int32_t channel;
        if (!gbinder_reader_read_int32(&reader, &channel) || channel < 1 || channel > 255)
            fail(-EPROTO);
        else { state.channel = channel; state.done = TRUE; }
    } else if (code == BASIC - 1 || code == TRANSMIT - 1) {
        const struct io_result *io = gbinder_reader_read_hidl_struct(&reader, struct io_result);
        if (!io || io->sw1 < 0 || io->sw1 > 255 || io->sw2 < 0 || io->sw2 > 255)
            fail(-EPROTO);
        else {
            free(state.hex);
            state.hex = read_hex(&reader, &io->data);
            if (!state.hex) fail(-EPROTO);
            else { state.sw1 = io->sw1; state.sw2 = io->sw2; state.done = TRUE; }
        }
    } else state.done = TRUE;
    return NULL;
}
static GBinderLocalReply *indication(GBinderLocalObject *object, GBinderRemoteRequest *request,
    guint code, guint flags, int *status, void *unused)
{
    GBinderReader reader;
    int32_t type;
    const char *iface = gbinder_remote_request_interface(request);
    (void)object; (void)code; (void)flags; (void)unused;
    *status = 0;
    if (!iface || strcmp(iface, INDICATION)) { *status = -ENOSYS; return NULL; }
    gbinder_remote_request_init_reader(request, &reader);
    if (!gbinder_reader_read_int32(&reader, &type) || (type != 0 && type != 1)) {
        fail(-EPROTO); return NULL;
    }
    if (type == 1) acknowledge();
    return NULL;
}
static int send_request(guint code, GBinderLocalRequest *request)
{
    state.transaction = gbinder_client_transact(state.client, code,
        code == 1 ? 0 : GBINDER_TX_FLAG_ONEWAY, request, sent, NULL, NULL);
    gbinder_local_request_unref(request);
    if (!state.transaction) fail(-EIO);
    return wait_reply();
}
static void discovered(GBinderServiceManager *sm, GBinderRemoteObject *remote,
    int status, void *unused)
{
    (void)sm; (void)unused;
    state.discovery = 0;
    if (status || !remote) fail(-ENODEV);
    else { state.remote = gbinder_remote_object_ref(remote); state.done = TRUE; }
}
static void close_channel(void)
{
    GBinderLocalRequest *request;
    GBinderWriter writer;
    int owned = state.channel;
    if (owned < 1) return;
    state.channel = -1;
    if (state.broken) {
        fprintf(stderr, "catshark: channel cleanup unavailable after transport failure\n");
        return;
    }
    state.interrupted = FALSE; /* One bounded close before releasing callbacks. */
    begin(CLOSE - 1);
    request = gbinder_client_new_request(state.client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, ++state.serial);
    gbinder_writer_append_int32(&writer, owned);
    if (send_request(CLOSE, request)) fprintf(stderr, "catshark: channel close failed\n");
}
static void disconnect(struct euicc_ctx *ctx)
{
    (void)ctx;
    close_channel();
    if (state.death) gbinder_remote_object_remove_handler(state.remote, state.death);
    if (state.response) gbinder_local_object_drop(state.response);
    if (state.indication) gbinder_local_object_drop(state.indication);
    gbinder_client_unref(state.client);
    gbinder_remote_object_unref(state.remote);
    gbinder_servicemanager_unref(state.sm);
    if (state.sigint) g_source_remove(state.sigint);
    if (state.sigterm) g_source_remove(state.sigterm);
    free(state.hex);
    memset(&state, 0, sizeof(state));
    state.channel = -1;
}
static int connect_card(struct euicc_ctx *ctx)
{
    GBinderLocalRequest *request;
    GBinderWriter writer;
    (void)ctx;
    memset(&state, 0, sizeof(state));
    state.channel = -1;
    if (!catshark_p2(getenv("LPAC_CATSHARK_P2"), &state.p2)) return -EINVAL;
    state.sigint = g_unix_signal_add(SIGINT, interrupted, NULL);
    state.sigterm = g_unix_signal_add(SIGTERM, interrupted, NULL);
    state.sm = gbinder_servicemanager_new("/dev/hwbinder");
    if (!state.sm) return -ENODEV;
    begin(0);
    state.discovery = gbinder_servicemanager_get_service(state.sm, RADIO "/slot1", discovered, NULL);
    if (!state.discovery) fail(-ENODEV);
    if (wait_reply()) goto failed;
    state.client = gbinder_client_new(state.remote, RADIO);
    if (!state.client) goto failed;
    state.death = gbinder_remote_object_add_death_handler(state.remote, died, NULL);
    state.response = gbinder_servicemanager_new_local_object(state.sm, RESPONSE, response, NULL);
    state.indication = gbinder_servicemanager_new_local_object(state.sm, INDICATION, indication, NULL);
    if (!state.response || !state.indication) goto failed;
    begin(0);
    request = gbinder_client_new_request(state.client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_local_object(&writer, state.response);
    gbinder_writer_append_local_object(&writer, state.indication);
    if (send_request(1, request)) goto failed;
    return 0;
failed:
    disconnect(ctx);
    return -EIO;
}
static int transmit_raw(guint code, int channel, const uint8_t *tx, size_t length)
{
    GBinderLocalRequest *request;
    GBinderWriter writer;
    char hex[513];
    static const char digits[] = "0123456789ABCDEF";
    struct apdu apdu = {0};
    size_t i, data_length;
    if (state.broken || state.interrupted || !catshark_apdu_valid(tx, length)) return -EINVAL;
    data_length = length - 5;
    if (data_length > 256 || state.serial == INT32_MAX) return -EINVAL;
    for (i = 0; i < data_length; i++) {
        hex[i * 2] = digits[tx[i + 5] >> 4];
        hex[i * 2 + 1] = digits[tx[i + 5] & 15];
    }
    hex[data_length * 2] = 0;
    apdu.channel = channel; apdu.cla = tx[0]; apdu.ins = tx[1];
    apdu.p1 = tx[2]; apdu.p2 = tx[3]; apdu.p3 = tx[4];
    apdu.data.data.str = hex; apdu.data.len = data_length * 2;
    begin(code - 1);
    request = gbinder_client_new_request(state.client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, ++state.serial);
    gbinder_writer_append_struct(&writer, &apdu, &apdu_type, NULL);
    return send_request(code, request);
}
static int open_channel(struct euicc_ctx *ctx, const uint8_t *aid, uint8_t length)
{
    GBinderLocalRequest *request;
    GBinderWriter writer;
    char hex[33];
    static const char expected[] = "A0000005591010FFFFFFFF8900000100";
    static const uint8_t terminal[] = {0x80,0xaa,0,0,5,0xa9,3,0x83,1,7};
    static const char digits[] = "0123456789ABCDEF";
    const char *capability = getenv("LPAC_CATSHARK_TERMINAL_CAPABILITY");
    const char *split_env = getenv("LPAC_CATSHARK_SPLIT_SELECT");
    gboolean split = split_env && !strcmp(split_env, "1");
    int i;
    (void)ctx;
    if (split_env && strcmp(split_env, "0") && strcmp(split_env, "1")) return -EINVAL;
    if (split && capability && strcmp(capability, "0")) return -EINVAL;
    if (!aid || length != 16 || state.channel > 0 || !state.client || state.broken)
        return -EINVAL;
    for (i = 0; i < length; i++) { hex[i*2] = digits[aid[i]>>4]; hex[i*2+1] = digits[aid[i]&15]; }
    hex[32] = 0;
    if (strcmp(hex, expected)) return -EINVAL;
    if (capability && strcmp(capability, "0")) {
        if (strcmp(capability, "1")) return -EINVAL;
        if (transmit_raw(BASIC, 0, terminal, sizeof(terminal))) return -EIO;
        fprintf(stderr, "catshark: terminal capability sw=%02x%02x\n", state.sw1, state.sw2);
        if (state.sw1 != 0x90 || state.sw2 != 0) return -EIO;
    }
    begin(OPEN - 1);
    request = gbinder_client_new_request(state.client);
    gbinder_local_request_init_writer(request, &writer);
    gbinder_writer_append_int32(&writer, ++state.serial);
    gbinder_writer_append_hidl_string_copy(&writer, split ? "" : hex);
    gbinder_writer_append_int32(&writer, state.p2);
    fprintf(stderr, "catshark: open slot=1 p2=%d\n", state.p2);
    if (send_request(OPEN, request)) return -EIO;
    if (split) {
        uint8_t select[21] = {0, 0xa4, 4, 0, 16};
        unsigned rounds = 0;
        fprintf(stderr, "catshark: split allocation channel=%d\n", state.channel);
        if (state.channel > 19) goto select_failed;
        select[0] = state.channel < 4 ? state.channel : 0x40 | (state.channel - 4);
        memcpy(select + 5, aid, length);
        if (transmit_raw(TRANSMIT, state.channel, select, sizeof(select))) goto select_failed;
        fprintf(stderr, "catshark: split select sw=%02x%02x\n", state.sw1, state.sw2);
        while (state.sw1 == 0x61 && rounds++ < 4) {
            uint8_t get_response[] = {select[0], 0xc0, 0, 0, state.sw2};
            if (transmit_raw(TRANSMIT, state.channel, get_response, sizeof(get_response))) goto select_failed;
            fprintf(stderr, "catshark: split select sw=%02x%02x\n", state.sw1, state.sw2);
        }
        if (state.sw1 != 0x90 || state.sw2 != 0) goto select_failed;
    }
    return state.channel;
select_failed:
    fprintf(stderr, "catshark: split select failed\n");
    close_channel();
    return -EIO;
}
static void close_apdu(struct euicc_ctx *ctx, uint8_t channel)
{
    (void)ctx;
    if (channel == state.channel) close_channel();
}
static int transmit(struct euicc_ctx *ctx, uint8_t **rx, uint32_t *rx_length,
    const uint8_t *tx, uint32_t length)
{
    size_t hex_length;
    (void)ctx;
    if (!rx || !rx_length || state.channel < 1) return -EINVAL;
    *rx = NULL; *rx_length = 0;
    if (transmit_raw(TRANSMIT, state.channel, tx, length)) return -EIO;
    hex_length = strlen(state.hex);
    *rx_length = hex_length / 2 + 2;
    *rx = malloc(*rx_length);
    if (!*rx) { *rx_length = 0; return -ENOMEM; }
    catshark_hex(state.hex, hex_length, *rx);
    (*rx)[*rx_length-2] = state.sw1; (*rx)[*rx_length-1] = state.sw2;
    return 0;
}
static int init(struct euicc_apdu_interface *interface)
{
    interface->connect = connect_card; interface->disconnect = disconnect;
    interface->logic_channel_open = open_channel; interface->logic_channel_close = close_apdu;
    interface->transmit = transmit;
    return 0;
}
/* Fixed GetEuiccDataRequest(tagList=EID), matching es10c_get_eid and
 * es10x_command_buildrequest_last. No SELECT or logical-channel allocation. */
static int basic_eid(void *interface, int argc, char **argv)
{
    static const uint8_t request[] = {0x80,0xe2,0x91,0,6,0xbf,0x3e,3,0x5c,1,0x5a};
    uint8_t payload[512];
    size_t used = 0;
    unsigned round = 0;
    int result = 1;
    (void)interface;
    if (argc != 2 || strcmp(argv[1], "basic-eid")) return 1;
    if (getenv("LPAC_CATSHARK_TERMINAL_CAPABILITY") &&
        strcmp(getenv("LPAC_CATSHARK_TERMINAL_CAPABILITY"), "0")) return 1;
    if (getenv("LPAC_CATSHARK_SPLIT_SELECT") &&
        strcmp(getenv("LPAC_CATSHARK_SPLIT_SELECT"), "0")) return 1;
    if (connect_card(NULL)) return 1;
    if (transmit_raw(BASIC, 0, request, sizeof(request))) goto done;
    for (;;) {
        size_t length = strlen(state.hex) / 2;
        fprintf(stderr, "catshark: basic eid sw=%02x%02x\n", state.sw1, state.sw2);
        if (length > sizeof(payload) - used) goto done;
        if (!catshark_hex(state.hex, length * 2, payload + used)) goto done;
        used += length;
        if (state.sw1 != 0x61) break;
        if (round++ == 4) goto done;
        uint8_t next[] = {0x80,0xc0,0,0,state.sw2};
        if (transmit_raw(BASIC, 0, next, sizeof(next))) goto done;
    }
    /* The expected response is BF3E {5A <16-byte decimal EID>}. No other
     * structure or successful status alone counts as an EID response. */
    if (state.sw1 != 0x90 || state.sw2 || used != 21 ||
        memcmp(payload, (uint8_t[]){0xbf,0x3e,0x12,0x5a,0x10}, 5)) goto done;
    for (size_t i = 5; i < used; i++)
        if ((payload[i] >> 4) > 9 || (payload[i] & 15) > 9) goto done;
    result = 0;
done:
    memset(payload, 0, sizeof(payload));
    disconnect(NULL); /* channel remains -1; no close is sent for basic mode. */
    if (result) fprintf(stderr, "catshark: basic eid failed\n");
    else puts("{\"eid_bytes\":16}");
    return result;
}
DRIVER_INTERFACE = { .type = DRIVER_APDU, .name = "catshark",
    .init = (int (*)(void *))init, .main = basic_eid, .fini = NULL };
