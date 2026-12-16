/* SPDX-License-Identifier: MIT */
/* The production source is included verbatim; only Binder/GLib I/O is faked. */
#ifndef CATSHARK_SOURCE
#define CATSHARK_SOURCE "../catshark.c"
#endif
#include CATSHARK_SOURCE
#include <assert.h>
#include <unistd.h>

static GBinderServiceManager fake_sm;
static GBinderRemoteObject fake_remote;
static GBinderClient fake_client;
static GBinderLocalObject fake_local;
static unsigned next_id = 10, timer_id, iterations, cancelled, ack_count, sends;
static gboolean (*timer_func)(gpointer);
static gpointer timer_data;
static guint last_code;
static GBinderLocalRequest last_request;
static gboolean auto_reply, response_first, transport_failure, submit_failure;
static gboolean select_transport_failure;
static int allocated_channel;
static unsigned io_status[8], io_status_count, io_status_index;
static const char *io_payload[8];
static unsigned io_payload_count, io_payload_index, io_radio_error, releases;
static struct { guint code; GBinderLocalRequest request; } history[64];
struct event {
    int kind;
    guint code;
    int serial, status;
    GBinderClientReplyFunc sent;
    GBinderServiceManagerGetServiceFunc discovered;
    void *data;
};
static struct event events[64];
static size_t event_count;
static void enqueue(struct event event) { assert(event_count < 64); events[event_count++] = event; }
static void deliver(int type, int serial, int error, guint code, int channel);

static void reset(int expected)
{
    free(state.hex);
    memset(&state, 0, sizeof(state));
    state.channel = -1; state.serial = 42; state.expected = expected;
    state.client = &fake_client; state.remote = &fake_remote; state.sm = &fake_sm;
    event_count = 0; timer_id = 0; timer_func = NULL;
    iterations = cancelled = ack_count = sends = 0;
    last_code = 0; memset(&last_request, 0, sizeof(last_request));
    auto_reply = response_first = transport_failure = submit_failure = FALSE;
    unsetenv("LPAC_CATSHARK_TERMINAL_CAPABILITY");
    unsetenv("LPAC_CATSHARK_SPLIT_SELECT");
    select_transport_failure = FALSE; allocated_channel = 7;
    io_status_count = io_status_index = 0;
    io_payload_count = io_payload_index = io_radio_error = releases = 0;
    memset(history, 0, sizeof(history));
}
static void deliver(int type, int serial, int error, guint code, int channel)
{
    struct response_info info = { type, serial, error };
    GBinderRemoteRequest request = { .iface = RESPONSE, .first = &info,
        .first_size = sizeof(info), .integer = channel, .integer_present = 1 };
    int status = 99;
    response(NULL, &request, code, 0, &status, NULL);
    assert(status == 0);
}
static void deliver_io(const char *hex, size_t wire_length, const void *child,
    size_t child_length, size_t io_size)
{
    struct response_info info = { 0, state.serial, 0 };
    struct io_result io = { .sw1 = 0x90, .sw2 = 0,
        .data = { .data.str = hex, .len = wire_length } };
    GBinderRemoteRequest request = { .iface = RESPONSE, .first = &info,
        .first_size = sizeof(info), .second = &io, .second_size = io_size,
        .child = child, .child_size = child_length };
    int status;
    response(NULL, &request, TRANSMIT - 1, 0, &status, NULL);
    assert(status == 0);
}

guint g_timeout_add(guint milliseconds, gboolean (*func)(gpointer), gpointer data)
{
    assert(milliseconds == DEADLINE_MS);
    timer_func = func; timer_data = data; return timer_id = ++next_id;
}
gboolean g_source_remove(guint id)
{
    if (id == timer_id) { timer_id = 0; timer_func = NULL; }
    return TRUE;
}
gboolean g_main_context_iteration(void *context, gboolean blocking)
{
    (void)context; (void)blocking;
    assert(++iterations < 100); /* A production wait must make progress. */
    if (event_count) {
        struct event event = events[0];
        memmove(events, events + 1, --event_count * sizeof(events[0]));
        if (event.kind == 1) {
            GBinderRemoteReply reply = {0};
            event.sent(&fake_client, &reply, transport_failure ? -1 : event.status, event.data);
        } else if (event.kind == 2) {
            if (event.code == TRANSMIT - 1 || event.code == BASIC - 1) {
                struct response_info info = { 0, event.serial, (int)io_radio_error };
                const char *hex = "aB09";
                if (io_payload_count) {
                    unsigned index = io_payload_index < io_payload_count ? io_payload_index++ : io_payload_count - 1;
                    hex = io_payload[index];
                }
                unsigned status_word = 0x9000;
                if (io_status_count) {
                    unsigned index = io_status_index < io_status_count ? io_status_index++ : io_status_count - 1;
                    status_word = io_status[index];
                }
                struct io_result io = { .sw1 = status_word >> 8, .sw2 = status_word & 255,
                    .data = { .data.str = hex, .len = strlen(hex) } };
                GBinderRemoteRequest request = { .iface = RESPONSE, .first = &info,
                    .first_size = sizeof(info), .second = &io, .second_size = sizeof(io),
                    .child = hex, .child_size = strlen(hex) + 1 };
                int status;
                response(NULL, &request, event.code, 0, &status, NULL);
                assert(!status);
            } else deliver(0, event.serial, 0, event.code, allocated_channel);
        } else if (event.kind == 3) event.discovered(&fake_sm, &fake_remote, 0, event.data);
    } else {
        gboolean (*func)(gpointer) = timer_func;
        assert(timer_id && func);
        timer_func = NULL; timer_id = 0; func(timer_data);
    }
    return TRUE;
}
guint g_unix_signal_add(int signal_number, gboolean (*func)(gpointer), gpointer data)
{ (void)signal_number; (void)func; (void)data; return ++next_id; }
GBinderLocalRequest *gbinder_client_new_request(GBinderClient *client)
{ (void)client; return calloc(1, sizeof(GBinderLocalRequest)); }
gulong gbinder_client_transact(GBinderClient *client, guint code, guint flags,
    GBinderLocalRequest *request, GBinderClientReplyFunc callback, void *destroy, void *data)
{
    (void)client; (void)destroy;
    assert(flags == (code == 1 ? 0 : GBINDER_TX_FLAG_ONEWAY));
    assert(sends < 64);
    history[sends].code = code; history[sends].request = *request;
    sends++; last_code = code; last_request = *request;
    if (submit_failure) return 0;
    struct event completion = { .kind = 1, .sent = callback, .data = data,
        .status = select_transport_failure && code == TRANSMIT ? -1 : 0 };
    struct event radio = { .kind = 2, .code = code - 1, .serial = request->integers[0] };
    if (code == ACK) { ack_count++; enqueue(completion); }
    else {
        if (auto_reply && response_first && code != 1 && !completion.status) enqueue(radio);
        enqueue(completion);
        if (auto_reply && !response_first && code != 1 && !completion.status) enqueue(radio);
    }
    return ++next_id;
}
void gbinder_client_cancel(GBinderClient *client, gulong id)
{ (void)client; assert(id); cancelled++; }
void gbinder_local_request_unref(GBinderLocalRequest *request) { free(request); }
void gbinder_remote_reply_init_reader(GBinderRemoteReply *reply, GBinderReader *reader)
{ memset(reader, 0, sizeof(*reader)); reader->reply = reply; }
gboolean gbinder_reader_read_int32(GBinderReader *reader, int32_t *value)
{
    if (reader->reply) { *value = reader->reply->exception; return TRUE; }
    if (!reader->request->integer_present) return FALSE;
    *value = reader->request->integer; return TRUE;
}
void gbinder_remote_request_init_reader(GBinderRemoteRequest *request, GBinderReader *reader)
{ memset(reader, 0, sizeof(*reader)); reader->request = request; }
const char *gbinder_remote_request_interface(GBinderRemoteRequest *request) { return request->iface; }
const void *fake_read_struct(GBinderReader *reader, size_t expected)
{
    GBinderRemoteRequest *request = reader->request;
    if (reader->index++ == 0) return request->first_size == expected ? request->first : NULL;
    return request->second_size == expected ? request->second : NULL;
}
GBinderBuffer *gbinder_reader_read_buffer(GBinderReader *reader)
{
    if (!reader->request->child) return NULL;
    GBinderBuffer *buffer = malloc(sizeof(*buffer));
    buffer->data = reader->request->child; buffer->size = reader->request->child_size;
    return buffer;
}
void gbinder_buffer_free(GBinderBuffer *buffer) { free(buffer); }
void gbinder_local_request_init_writer(GBinderLocalRequest *request, GBinderWriter *writer)
{ writer->request = request; }
void gbinder_writer_append_int32(GBinderWriter *writer, int32_t value)
{ assert(writer->request->count < 8); writer->request->integers[writer->request->count++] = value; }
void gbinder_writer_append_hidl_string_copy(GBinderWriter *writer, const char *text)
{ assert(strlen(text) < sizeof(writer->request->string)); strcpy(writer->request->string, text); }
void gbinder_writer_append_local_object(GBinderWriter *writer, GBinderLocalObject *object)
{ (void)writer; assert(object); }
void gbinder_writer_append_struct(GBinderWriter *writer, const void *object,
    const GBinderWriterType *type, void *unused)
{
    (void)unused;
    assert(type->size <= sizeof(writer->request->object));
    memcpy(writer->request->object, object, type->size); writer->request->object_size = type->size;
    const struct apdu *apdu = object;
    assert(apdu->data.len < sizeof(writer->request->string));
    memcpy(writer->request->string, apdu->data.data.str, apdu->data.len + 1);
    writer->request->hidl_length = apdu->data.len;
}
GBinderServiceManager *gbinder_servicemanager_new(const char *device)
{ assert(!strcmp(device, "/dev/hwbinder")); return &fake_sm; }
gulong gbinder_servicemanager_get_service(GBinderServiceManager *sm, const char *name,
    GBinderServiceManagerGetServiceFunc callback, void *data)
{
    (void)sm; assert(!strcmp(name, RADIO "/slot1"));
    enqueue((struct event){ .kind = 3, .discovered = callback, .data = data });
    return ++next_id;
}
void gbinder_servicemanager_cancel(GBinderServiceManager *sm, gulong id)
{ (void)sm; assert(id); cancelled++; }
GBinderRemoteObject *gbinder_remote_object_ref(GBinderRemoteObject *remote) { return remote; }
GBinderClient *gbinder_client_new(GBinderRemoteObject *remote, const char *iface)
{ assert(remote && !strcmp(iface, RADIO)); return &fake_client; }
gulong gbinder_remote_object_add_death_handler(GBinderRemoteObject *remote,
    void (*callback)(GBinderRemoteObject *,void *), void *data)
{ assert(remote && callback); (void)data; return ++next_id; }
void gbinder_remote_object_remove_handler(GBinderRemoteObject *remote, gulong id)
{ assert(remote && id); }
GBinderLocalObject *gbinder_servicemanager_new_local_object(GBinderServiceManager *sm,
    const char *iface, LocalHandler callback, void *data)
{ assert(sm && iface && callback); (void)data; return &fake_local; }
void gbinder_local_object_drop(GBinderLocalObject *object) { assert(object); }
void gbinder_client_unref(GBinderClient *client) { (void)client; }
void gbinder_remote_object_unref(GBinderRemoteObject *remote) { (void)remote; }
void gbinder_servicemanager_unref(GBinderServiceManager *sm) { if (sm) releases++; }

static void matching(void)
{
    reset(OPEN - 1);
    deliver(0, 43, 0, OPEN - 1, 7);
    assert(!state.done && state.channel == -1);
    deliver(0, 42, 0, CLOSE - 1, 7);
    assert(!state.done && state.channel == -1);
    struct response_info info = { 0, 42, 0 };
    GBinderRemoteRequest request = { .iface = "wrong-interface", .first = &info,
        .first_size = sizeof(info), .integer = 7, .integer_present = 1 };
    int status = 0;
    response(NULL, &request, OPEN - 1, 0, &status, NULL);
    assert(status == -ENOSYS && !state.done);
    deliver(0, 42, 0, OPEN - 1, 7);
    assert(state.done && state.result == 0 && state.channel == 7);
    deliver(0, 42, 0, OPEN - 1, 8);
    assert(state.channel == 7); /* Duplicate cannot replace the owned channel. */
}
static void acknowledgements(void)
{
    reset(OPEN - 1);
    deliver(1, 42, 0, OPEN - 1, 7);
    assert(!state.done && !ack_count);
    deliver(2, 42, 0, OPEN - 1, 7);
    assert(state.done && state.channel == 7 && ack_count == 1 && state.acknowledgement);
    assert(wait_reply() == 0 && !state.acknowledgement);
    reset(OPEN - 1);
    deliver(7, 42, 0, OPEN - 1, 7);
    assert(state.done && state.result == -EPROTO && state.channel == -1);
}
static void indication_and_burst_ack(void)
{
    reset(OPEN - 1);
    GBinderRemoteRequest request = { .iface = INDICATION, .integer = 1, .integer_present = 1 };
    int status;
    indication(NULL,&request,1,0,&status,NULL);
    assert(!status && !state.done && ack_count == 1);
    deliver(2,42,0,OPEN-1,7);
    assert(state.done && !state.broken && state.ack_queued == 1 && ack_count == 1);
    assert(wait_reply() == 0 && ack_count == 2 && !state.ack_queued && !state.acknowledgement);
    reset(OPEN - 1);
    request.integer_present = 0;
    indication(NULL,&request,1,0,&status,NULL);
    assert(state.done && state.result == -EPROTO);
    reset(OPEN - 1);
    acknowledge(); state.ack_queued = 4096; acknowledge();
    assert(state.broken && state.result == -EPROTO);
}
static void bad_structs(void)
{
    for (size_t size = 0; size < sizeof(struct response_info); size++) {
        reset(OPEN - 1);
        struct response_info info = { 0, 42, 0 };
        GBinderRemoteRequest request = { .iface = RESPONSE, .first = &info, .first_size = size };
        int status;
        response(NULL, &request, OPEN - 1, 0, &status, NULL);
        assert(state.done && state.result == -EPROTO);
    }
    reset(OPEN - 1);
    deliver(0, 42, 17, OPEN - 1, 7);
    assert(state.done && state.result == -EIO && state.channel == -1);
    reset(OPEN - 1); deliver(0, 42, 0, OPEN - 1, 0);
    assert(state.result == -EPROTO && state.channel == -1);
}
static void bad_strings(void)
{
    static const char hex[] = "aB09", alias[] = "aB09", odd[] = "abc", nonhex[] = "00zz";
    static const char unterminated[] = {'0','1','X'};
    static const char embedded[] = {'0',0,'0','0',0};
    struct bad { const char *wire; size_t length; const void *child; size_t size; } cases[] = {
        {hex,4,NULL,0}, {hex,4,alias,5}, {hex,4,hex,4}, {hex,4,hex,6},
        {odd,3,odd,4}, {nonhex,4,nonhex,5},
        {unterminated,2,unterminated,3}, {embedded,4,embedded,5},
        {hex,CATSHARK_HEX_LIMIT+1,hex,5}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); i++) {
        reset(TRANSMIT - 1);
        deliver_io(cases[i].wire,cases[i].length,cases[i].child,cases[i].size,sizeof(struct io_result));
        assert(state.done && state.result == -EPROTO && !state.hex);
    }
    reset(TRANSMIT - 1); deliver_io(hex,4,hex,5,sizeof(struct io_result)-1);
    assert(state.result == -EPROTO);
    reset(TRANSMIT - 1); deliver_io(hex,4,hex,5,sizeof(struct io_result));
    assert(state.done && state.result == 0 && !strcmp(state.hex,"aB09"));
}
static void deadlines_and_death(void)
{
    reset(OPEN - 1); begin(OPEN - 1);
    state.transaction = 9;
    assert(wait_reply() == -ETIMEDOUT && state.broken && cancelled == 1);
    deliver(0,42,0,OPEN-1,7);
    assert(state.channel == -1); /* Late reply after timeout is ignored. */
    reset(OPEN - 1); begin(OPEN - 1); state.transaction = 9;
    died(&fake_remote,NULL);
    assert(wait_reply() == -ENODEV && state.broken && cancelled == 1);
    reset(OPEN - 1); begin(OPEN - 1); state.transaction = 9;
    interrupted(NULL);
    assert(wait_reply() == -EINTR && state.interrupted && cancelled == 1);
}
static void cleanup_ownership(void)
{
    reset(OPEN - 1); auto_reply = TRUE; state.channel = 7;
    close_apdu(NULL,8);
    assert(!sends && state.channel == 7);
    close_apdu(NULL,7);
    assert(sends == 1 && last_code == CLOSE && last_request.integers[1] == 7 && state.channel == -1);
    close_channel(); assert(sends == 1);
    reset(OPEN - 1); close_channel(); assert(!sends);
    reset(OPEN - 1); state.channel = 7; state.broken = TRUE; close_channel();
    assert(!sends && state.channel == -1);
}
static void early_completion(void)
{
    reset(OPEN - 1); begin(OPEN - 1); deliver(0,42,0,OPEN-1,7);
    assert(wait_reply() == 0 && !iterations);
    reset(OPEN - 1); auto_reply = TRUE; response_first = TRUE;
    begin(OPEN - 1); GBinderLocalRequest *request = gbinder_client_new_request(&fake_client);
    request->integers[0] = 42;
    assert(send_request(OPEN,request) == 0 && state.channel == 7 && iterations == 2);
}
static void outgoing_and_decode(void)
{
    uint8_t bytes[] = {0x80,0xaa,0,0,5,0xa9,3,0x83,1,7};
    uint8_t large[262] = {0}; large[4] = 255;
    assert(!catshark_apdu_valid(NULL,5));
    for (size_t length = 0; length < 5; length++) assert(!catshark_apdu_valid(bytes,length));
    assert(catshark_apdu_valid(bytes,sizeof(bytes)));
    assert(!catshark_apdu_valid(bytes,sizeof(bytes)-1));
    assert(catshark_apdu_valid(large,260) && !catshark_apdu_valid(large,261));
    assert(!catshark_apdu_valid(large,262));
    reset(TRANSMIT - 1); state.channel = 7; auto_reply = TRUE;
    uint8_t *rx = NULL; uint32_t length = 0;
    assert(transmit(NULL,&rx,&length,bytes,sizeof(bytes)) == 0);
    assert(length == 4 && rx[0] == 0xab && rx[1] == 9 && rx[2] == 0x90 && rx[3] == 0);
    assert(last_request.hidl_length == 10 && !strcmp(last_request.string,"A903830107"));
    const struct apdu *apdu = (const struct apdu *)last_request.object;
    assert(apdu->channel == 7 && apdu->p3 == 5);
    free(rx);
    reset(TRANSMIT - 1); state.channel = 7;
    assert(transmit_raw(TRANSMIT,7,bytes,4) == -EINVAL && !sends);
}
static void p2_and_open(void)
{
    int32_t value = 99;
    const char *bad[] = {"", " ", " 0", "+0", "-2", "256", "0x00", "1x", "999999999999999999999999"};
    assert(catshark_p2(NULL,&value) && value == -1);
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) assert(!catshark_p2(bad[i],&value));
    assert(catshark_p2("-1",&value) && value == -1);
    assert(catshark_p2("0",&value) && value == 0);
    assert(catshark_p2("255",&value) && value == 255);
    uint8_t aid[] = {0xa0,0,0,5,0x59,0x10,0x10,0xff,0xff,0xff,0xff,0x89,0,0,1,0};
    reset(OPEN-1); state.p2 = -1; auto_reply = TRUE;
    assert(open_channel(NULL,aid,sizeof(aid)) == 7);
    assert(sends == 1 && last_code == OPEN && last_request.integers[1] == -1);
    assert(!strcmp(last_request.string,"A0000005591010FFFFFFFF8900000100"));
    reset(OPEN-1); aid[0] = 0;
    assert(open_channel(NULL,aid,sizeof(aid)) == -EINVAL && !sends);
    reset(OPEN-1); aid[0] = 0xa0;
    setenv("LPAC_CATSHARK_TERMINAL_CAPABILITY","invalid",1);
    assert(open_channel(NULL,aid,sizeof(aid)) == -EINVAL && !sends);
    reset(OPEN-1); auto_reply = TRUE; state.p2 = -1;
    setenv("LPAC_CATSHARK_TERMINAL_CAPABILITY","1",1);
    assert(open_channel(NULL,aid,sizeof(aid)) == 7 && sends == 2);
}
static void split_select(void)
{
    static const uint8_t aid[] = {0xa0,0,0,5,0x59,0x10,0x10,0xff,0xff,0xff,0xff,0x89,0,0,1,0};
    const int channels[] = {3, 7, 19};
    const int classes[] = {3, 0x43, 0x4f};
    for (size_t i = 0; i < sizeof(channels)/sizeof(channels[0]); i++) {
        reset(OPEN-1); state.p2 = -1; auto_reply = TRUE;
        allocated_channel = channels[i]; setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
        assert(open_channel(NULL,aid,sizeof(aid)) == channels[i] && sends == 2);
        assert(history[0].code == OPEN && history[0].request.string[0] == 0);
        assert(history[0].request.integers[1] == -1);
        assert(history[1].code == TRANSMIT);
        const struct apdu *select = (const struct apdu *)history[1].request.object;
        assert(select->channel == channels[i] && select->cla == classes[i]);
        assert(select->ins == 0xa4 && select->p1 == 4 && select->p2 == 0 && select->p3 == 16);
        assert(history[1].request.hidl_length == 32);
        assert(!strcmp(history[1].request.string,"A0000005591010FFFFFFFF8900000100"));
        close_apdu(NULL,(uint8_t)(channels[i] == 19 ? 18 : 19));
        assert(sends == 2 && state.channel == channels[i]);
        close_apdu(NULL,channels[i]);
        assert(sends == 3 && history[2].code == CLOSE && history[2].request.integers[1] == channels[i]);
    }
    reset(OPEN-1); auto_reply = TRUE;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    io_status[0] = 0x6999; io_status_count = 1;
    assert(open_channel(NULL,aid,sizeof(aid)) == -EIO && state.channel == -1 && sends == 3);
    assert(history[2].code == CLOSE && history[2].request.integers[1] == 7);

    reset(OPEN-1); auto_reply = TRUE;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    io_status[0] = 0x6110; io_status[1] = 0x9000; io_status_count = 2;
    assert(open_channel(NULL,aid,sizeof(aid)) == 7 && sends == 3);
    const struct apdu *get_response = (const struct apdu *)history[2].request.object;
    assert(history[2].code == TRANSMIT && get_response->channel == 7 && get_response->cla == 0x43);
    assert(get_response->ins == 0xc0 && get_response->p1 == 0 && get_response->p2 == 0 && get_response->p3 == 0x10);
    assert(history[2].request.hidl_length == 0);

    reset(OPEN-1); auto_reply = TRUE;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    io_status[0] = 0x6100; io_status_count = 1;
    assert(open_channel(NULL,aid,sizeof(aid)) == -EIO && state.channel == -1);
    assert(sends == 7 && history[6].code == CLOSE && history[6].request.integers[1] == 7);
    for (unsigned i = 2; i < 6; i++) {
        const struct apdu *get = (const struct apdu *)history[i].request.object;
        assert(history[i].code == TRANSMIT && get->ins == 0xc0 && get->p3 == 0);
    }
    reset(OPEN-1); auto_reply = TRUE; allocated_channel = 20;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    assert(open_channel(NULL,aid,sizeof(aid)) == -EIO && sends == 2 && state.channel == -1);
    assert(history[1].code == CLOSE && history[1].request.integers[1] == 20);

    reset(OPEN-1); auto_reply = TRUE; select_transport_failure = TRUE;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    assert(open_channel(NULL,aid,sizeof(aid)) == -EIO && sends == 3 && state.channel == -1);
    assert(history[2].code == CLOSE && history[2].request.integers[1] == 7);

    const char *invalid[] = {"", "2", "true", "-1", " 1"};
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++) {
        reset(OPEN-1); auto_reply = TRUE;
        setenv("LPAC_CATSHARK_SPLIT_SELECT",invalid[i],1);
        assert(open_channel(NULL,aid,sizeof(aid)) == -EINVAL && !sends);
    }
    reset(OPEN-1); auto_reply = TRUE;
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    setenv("LPAC_CATSHARK_TERMINAL_CAPABILITY","1",1);
    assert(open_channel(NULL,aid,sizeof(aid)) == -EINVAL && !sends);
}
static void connection_and_transport(void)
{
    reset(0); unsetenv("LPAC_CATSHARK_P2");
    assert(connect_card(NULL) == 0 && state.response && state.indication && state.p2 == -1);
    disconnect(NULL); assert(!state.client && !state.remote && !state.sm);
    reset(OPEN-1); begin(OPEN-1); submit_failure = TRUE;
    assert(send_request(OPEN,gbinder_client_new_request(&fake_client)) == -EIO);
    reset(OPEN-1); begin(OPEN-1); transport_failure = TRUE;
    assert(send_request(OPEN,gbinder_client_new_request(&fake_client)) == -EIO);
}
static int run_basic_eid(char *output, size_t capacity)
{
    char *argv[] = {"apdu", "basic-eid"};
    FILE *capture = tmpfile();
    assert(capture);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    assert(saved >= 0 && dup2(fileno(capture), STDOUT_FILENO) >= 0);
    int result = driver_if.main(NULL,2,argv);
    fflush(stdout);
    assert(dup2(saved, STDOUT_FILENO) >= 0); close(saved);
    rewind(capture); size_t length = fread(output,1,capacity-1,capture);
    output[length] = 0; fclose(capture);
    assert(state.channel == -1 && !state.client && !state.sm && !state.remote);
    assert(releases == 1);
    for (unsigned i = 1; i < sends; i++) {
        assert(history[i].code == BASIC);
        const struct apdu *apdu = (const struct apdu *)history[i].request.object;
        assert(apdu->channel == 0);
        assert(apdu->cla == 0x80);
        if (i == 1) {
            assert(apdu->ins == 0xe2 && apdu->p1 == 0x91 && apdu->p2 == 0 && apdu->p3 == 6);
            assert(!strcmp(history[i].request.string,"BF3E035C015A") && history[i].request.hidl_length == 12);
        } else {
            assert(apdu->ins == 0xc0 && apdu->p1 == 0 && apdu->p2 == 0);
            assert(!history[i].request.hidl_length);
        }
    }
    assert(history[0].code == 1); /* Callback registration is the only non-BASIC request. */
    return result;
}
static void basic_eid_tests(void)
{
    static const char valid[] = "BF3E125A1012345678901234567890123456789012";
    /* The sequence above has 16 BCD bytes following the five-byte header. */
    char output[128];
    reset(0); auto_reply = TRUE; io_payload[0] = valid; io_payload_count = 1;
    assert(run_basic_eid(output,sizeof(output)) == 0);
    assert(!strcmp(output,"{\"eid_bytes\":16}\n") && sends == 2);

    reset(0); auto_reply = TRUE; io_payload_count = io_status_count = 2;
    io_payload[0] = "BF3E125A10"; io_payload[1] = valid + 10;
    io_status[0] = 0x6110; io_status[1] = 0x9000;
    assert(run_basic_eid(output,sizeof(output)) == 0 && sends == 3);
    const struct apdu *get = (const struct apdu *)history[2].request.object;
    assert(get->p3 == 0x10 && !strcmp(output,"{\"eid_bytes\":16}\n"));

    reset(0); auto_reply = TRUE; io_payload[0] = ""; io_payload_count = 1;
    io_status[0] = 0x6100; io_status_count = 1;
    assert(run_basic_eid(output,sizeof(output)) != 0 && !*output && sends == 6);

    reset(0); auto_reply = TRUE; io_payload[0] = valid; io_payload_count = 1;
    io_radio_error = 17;
    assert(run_basic_eid(output,sizeof(output)) != 0 && !*output && sends == 2);
    reset(0); auto_reply = TRUE; io_payload[0] = valid; io_payload_count = 1;
    io_status[0] = 0x6d00; io_status_count = 1;
    assert(run_basic_eid(output,sizeof(output)) != 0 && !*output);

    const char *invalid[] = {"", "9000", "BF3E125A10", "BF3F125A1012345678901234567890123456789012",
        "BF3E135A1012345678901234567890123456789012",
        "BF3E125A1112345678901234567890123456789012",
        "BF3E125A101234567890123456789012345678901A", "BF3E125A101234567890123456789012345678901Z"};
    for (size_t i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++) {
        reset(0); auto_reply = TRUE; io_payload[0] = invalid[i]; io_payload_count = 1;
        assert(run_basic_eid(output,sizeof(output)) != 0 && !*output);
    }
    char oversized[1027]; memset(oversized,'0',sizeof(oversized)-1); oversized[sizeof(oversized)-1] = 0;
    reset(0); auto_reply = TRUE; io_payload[0] = oversized; io_payload_count = 1;
    assert(run_basic_eid(output,sizeof(output)) != 0 && !*output);
    char exact_cap[1025]; memset(exact_cap,'0',sizeof(exact_cap)-1); exact_cap[sizeof(exact_cap)-1] = 0;
    reset(0); auto_reply = TRUE; io_payload_count = io_status_count = 2;
    io_payload[0] = exact_cap; io_payload[1] = "00"; io_status[0] = 0x6101; io_status[1] = 0x9000;
    assert(run_basic_eid(output,sizeof(output)) != 0 && !*output && sends == 3);

    char *argv[] = {"apdu", "basic-eid"};
    reset(0); assert(driver_if.main(NULL,1,argv) != 0 && !sends);
    argv[1] = "other"; assert(driver_if.main(NULL,2,argv) != 0 && !sends); argv[1] = "basic-eid";
    setenv("LPAC_CATSHARK_SPLIT_SELECT","1",1);
    assert(driver_if.main(NULL,2,argv) != 0 && !sends);
    unsetenv("LPAC_CATSHARK_SPLIT_SELECT"); setenv("LPAC_CATSHARK_TERMINAL_CAPABILITY","1",1);
    assert(driver_if.main(NULL,2,argv) != 0 && !sends);
}
int main(void)
{
    matching(); acknowledgements(); indication_and_burst_ack(); bad_structs(); bad_strings(); deadlines_and_death();
    cleanup_ownership(); early_completion(); outgoing_and_decode(); p2_and_open(); split_select(); connection_and_transport(); basic_eid_tests();
    reset(0); puts("13 driver test groups passed");
    return 0;
}
