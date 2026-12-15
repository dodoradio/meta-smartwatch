/* SPDX-License-Identifier: MIT */
#ifndef TEST_GBINDER_H
#define TEST_GBINDER_H
#include <stdint.h>
#include <stddef.h>
typedef unsigned guint;
typedef unsigned long gulong;
typedef int gboolean;
typedef void *gpointer;
#define TRUE 1
#define FALSE 0
#define G_SOURCE_REMOVE 0
#define G_SOURCE_CONTINUE 1
#define GBINDER_TX_FLAG_ONEWAY 1

typedef struct { int unused; } GBinderServiceManager;
typedef struct { int unused; } GBinderRemoteObject;
typedef struct { int unused; } GBinderClient;
typedef struct { int unused; } GBinderLocalObject;
typedef struct { int unused; } GBinderLocalReply;
typedef struct { const char *iface; const void *first; size_t first_size; const void *second; size_t second_size; int32_t integer; int integer_present; const void *child; size_t child_size; } GBinderRemoteRequest;
typedef struct { int32_t exception; } GBinderRemoteReply;
typedef struct { int integers[8]; size_t count; char string[1024]; unsigned char object[128]; size_t object_size; size_t hidl_length; } GBinderLocalRequest;
typedef struct { GBinderLocalRequest *request; } GBinderWriter;
typedef struct { GBinderRemoteRequest *request; GBinderRemoteReply *reply; int index; } GBinderReader;
typedef struct { const void *data; size_t size; } GBinderBuffer;
typedef struct { union { const char *str; const void *ptr; uint64_t padding; } data; uint32_t len; uint8_t owns_buffer; uint8_t padding[3]; } GBinderHidlString;
typedef int GBinderWriterField;
typedef struct { const char *name; size_t size; const GBinderWriterField *fields; } GBinderWriterType;
#define GBINDER_WRITER_FIELD_HIDL_STRING(type, field) 1
#define GBINDER_WRITER_FIELD_END() 0
#define GBINDER_WRITER_STRUCT_NAME_AND_SIZE(type) #type, sizeof(type)
typedef void (*GBinderClientReplyFunc)(GBinderClient *,GBinderRemoteReply *,int,void *);
typedef void (*GBinderServiceManagerGetServiceFunc)(GBinderServiceManager *,GBinderRemoteObject *,int,void *);
typedef GBinderLocalReply *(*LocalHandler)(GBinderLocalObject *,GBinderRemoteRequest *,guint,guint,int *,void *);

guint g_timeout_add(guint, gboolean (*)(gpointer), gpointer);
gboolean g_source_remove(guint);
gboolean g_main_context_iteration(void *, gboolean);
guint g_unix_signal_add(int, gboolean (*)(gpointer), gpointer);
GBinderLocalRequest *gbinder_client_new_request(GBinderClient *);
gulong gbinder_client_transact(GBinderClient *,guint,guint,GBinderLocalRequest *,GBinderClientReplyFunc,void *,void *);
void gbinder_client_cancel(GBinderClient *,gulong);
void gbinder_local_request_unref(GBinderLocalRequest *);
void gbinder_remote_reply_init_reader(GBinderRemoteReply *,GBinderReader *);
gboolean gbinder_reader_read_int32(GBinderReader *,int32_t *);
void gbinder_remote_request_init_reader(GBinderRemoteRequest *,GBinderReader *);
const char *gbinder_remote_request_interface(GBinderRemoteRequest *);
const void *fake_read_struct(GBinderReader *,size_t);
#define gbinder_reader_read_hidl_struct(reader,type) ((const type *)fake_read_struct(reader,sizeof(type)))
GBinderBuffer *gbinder_reader_read_buffer(GBinderReader *);
void gbinder_buffer_free(GBinderBuffer *);
void gbinder_local_request_init_writer(GBinderLocalRequest *,GBinderWriter *);
void gbinder_writer_append_int32(GBinderWriter *,int32_t);
void gbinder_writer_append_hidl_string_copy(GBinderWriter *,const char *);
void gbinder_writer_append_local_object(GBinderWriter *,GBinderLocalObject *);
void gbinder_writer_append_struct(GBinderWriter *,const void *,const GBinderWriterType *,void *);
GBinderServiceManager *gbinder_servicemanager_new(const char *);
gulong gbinder_servicemanager_get_service(GBinderServiceManager *,const char *,GBinderServiceManagerGetServiceFunc,void *);
void gbinder_servicemanager_cancel(GBinderServiceManager *,gulong);
GBinderRemoteObject *gbinder_remote_object_ref(GBinderRemoteObject *);
GBinderClient *gbinder_client_new(GBinderRemoteObject *,const char *);
gulong gbinder_remote_object_add_death_handler(GBinderRemoteObject *,void (*)(GBinderRemoteObject *,void *),void *);
void gbinder_remote_object_remove_handler(GBinderRemoteObject *,gulong);
GBinderLocalObject *gbinder_servicemanager_new_local_object(GBinderServiceManager *,const char *,LocalHandler,void *);
void gbinder_local_object_drop(GBinderLocalObject *);
void gbinder_client_unref(GBinderClient *);
void gbinder_remote_object_unref(GBinderRemoteObject *);
void gbinder_servicemanager_unref(GBinderServiceManager *);
#endif
