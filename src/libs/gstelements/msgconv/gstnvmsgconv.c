/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmsgconv: DeepStream 9.1 Gst-nvmsgconv element (video input).
 *
 * Converts the NvDsEventMsgMeta an app attaches as NVDS_EVENT_MSG_META frame
 * user meta (old API) or the frame / object metadata itself (msg2p-newapi)
 * into NvDsPayload, attached as NVDS_PAYLOAD_META frame user meta for
 * nvmsgbroker. The converter is the built-in nvds_msg2p_* library or a custom
 * one loaded from msg2p-lib with dlopen; it is created in start() from
 * config + payload-type and stays alive (refcounted) until the last payload
 * it produced is released, even after the element is gone.
 *
 * Extension: with dummy-payload and no NvDsBatchMeta on the buffer (e.g.
 * videotestsrc ! nvmsgconv) the payload is attached as an NvDsMeta GstMeta.
 * Not implemented: audio / ds3d / sparse4d inputs (embedding-filter is
 * accepted and stored for the deepstream-app call site).
 */
#include "gstnvmsgconv.h"
#include "nvmsgconv.h"

#include <dlfcn.h>
#include <glib/gstdio.h>
#include <gst/base/gstbasetransform.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

GST_DEBUG_CATEGORY_STATIC(gst_nvmsgconv_debug);
#define GST_CAT_DEFAULT gst_nvmsgconv_debug

#define DEFAULT_PAYLOAD_TYPE NVDS_PAYLOAD_DEEPSTREAM_MINIMAL
#define DEFAULT_FRAME_INTERVAL 30
#define MAX_TIME_STAMP_LEN 64

/* ---- converter (built-in or dlopen'ed), refcounted ---------------------- */

typedef struct {
    gint refcount;
    gpointer lib; /* dlopen handle; NULL for the built-in converter */
    NvDsMsg2pCtx *ctx;
    NvDsMsg2pCtx *(*ctx_create)(const gchar *file, NvDsPayloadType type);
    void (*ctx_destroy)(NvDsMsg2pCtx *ctx);
    NvDsPayload *(*generate)(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size);
    NvDsPayload **(*generate_multiple)(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size,
                                       guint *payloadCount);
    NvDsPayload *(*generate_new)(NvDsMsg2pCtx *ctx, void *metadataInfo);
    NvDsPayload **(*generate_multiple_new)(NvDsMsg2pCtx *ctx, void *metadataInfo,
                                           guint *payloadCount);
    void (*release)(NvDsMsg2pCtx *ctx, NvDsPayload *payload);
} MsgConv;

static MsgConv *msgconv_ref(MsgConv *c)
{
    g_atomic_int_inc(&c->refcount);
    return c;
}

static void msgconv_unref(MsgConv *c)
{
    if (!c || !g_atomic_int_dec_and_test(&c->refcount))
        return;
    if (c->ctx)
        c->ctx_destroy(c->ctx);
    if (c->lib)
        dlclose(c->lib);
    g_free(c);
}

/* Returns NULL with *err set on failure. */
static MsgConv *msgconv_new(const gchar *lib_path, const gchar *config, NvDsPayloadType type,
                            gchar **err)
{
    MsgConv *c = g_new0(MsgConv, 1);
    c->refcount = 1;
    if (lib_path) {
        c->lib = dlopen(lib_path, RTLD_LAZY | RTLD_LOCAL);
        if (!c->lib) {
            *err = g_strdup_printf("unable to open converter library %s: %s", lib_path, dlerror());
            g_free(c);
            return NULL;
        }
        static const char *const names[] = {
            "nvds_msg2p_ctx_create",   "nvds_msg2p_ctx_destroy",
            "nvds_msg2p_generate",     "nvds_msg2p_generate_multiple",
            "nvds_msg2p_generate_new", "nvds_msg2p_generate_multiple_new",
            "nvds_msg2p_release"};
        void *sym[G_N_ELEMENTS(names)];
        for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
            sym[i] = dlsym(c->lib, names[i]);
            if (!sym[i]) {
                *err = g_strdup_printf("converter library %s lacks %s", lib_path, names[i]);
                dlclose(c->lib);
                g_free(c);
                return NULL;
            }
        }
        /* POSIX guarantees object <-> function pointer conversion for dlsym. */
        memcpy(&c->ctx_create, &sym[0], sizeof sym[0]);
        memcpy(&c->ctx_destroy, &sym[1], sizeof sym[1]);
        memcpy(&c->generate, &sym[2], sizeof sym[2]);
        memcpy(&c->generate_multiple, &sym[3], sizeof sym[3]);
        memcpy(&c->generate_new, &sym[4], sizeof sym[4]);
        memcpy(&c->generate_multiple_new, &sym[5], sizeof sym[5]);
        memcpy(&c->release, &sym[6], sizeof sym[6]);
    }
    else {
        c->ctx_create = nvds_msg2p_ctx_create;
        c->ctx_destroy = nvds_msg2p_ctx_destroy;
        c->generate = nvds_msg2p_generate;
        c->generate_multiple = nvds_msg2p_generate_multiple;
        c->generate_new = nvds_msg2p_generate_new;
        c->generate_multiple_new = nvds_msg2p_generate_multiple_new;
        c->release = nvds_msg2p_release;
    }
    c->ctx = c->ctx_create(config, type);
    if (!c->ctx) {
        *err = g_strdup_printf("unable to create converter instance (config %s)",
                               config ? config : "(none)");
        if (c->lib)
            dlclose(c->lib);
        g_free(c);
        return NULL;
    }
    return c;
}

static void msgconv_release_payload(MsgConv *c, NvDsPayload *p)
{
    if (!p)
        return;
    if (c)
        c->release(c->ctx, p);
    else {
        g_free(p->payload);
        g_free(p);
    }
}

/* ---- element ------------------------------------------------------------ */

typedef struct {
    GstBaseTransform parent;
    gchar *config;
    gchar *msg2p_lib;
    NvDsPayloadType payload_type;
    guint comp_id;
    gchar *debug_payload_dir;
    gboolean multiple_payloads;
    gboolean msg2p_newapi;
    guint frame_interval;
    gboolean dummy_payload;
    gchar *embedding_filter;
    MsgConv *conv; /* set between start() and stop() */
} GstNvMsgConv;

typedef struct {
    GstBaseTransformClass parent_class;
} GstNvMsgConvClass;

enum {
    PROP_0,
    PROP_CONFIG_FILE,
    PROP_MSG2P_LIB_NAME,
    PROP_PAYLOAD_TYPE,
    PROP_COMPONENT_ID,
    PROP_DEBUG_PAYLOAD_DIR,
    PROP_MULTIPLE_PAYLOADS,
    PROP_MSG2P_NEW_API,
    PROP_FRAME_INTERVAL,
    PROP_DUMMY_PAYLOAD,
    PROP_EMBEDDING_FILTER,
    PROP_UNIQUE_ID,
};

static GType gst_nvmsgconv_payload_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {NVDS_PAYLOAD_DEEPSTREAM, "Deepstream schema payload", "PAYLOAD_DEEPSTREAM"},
        {NVDS_PAYLOAD_DEEPSTREAM_MINIMAL, "Deepstream schema payload minimal",
         "PAYLOAD_DEEPSTREAM_MINIMAL"},
        {NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF, "Deepstream schema payload in protobuf",
         "PAYLOAD_DEEPSTREAM_PROTOBUF"},
        {NVDS_PAYLOAD_CUSTOM, "Custom schema payload", "PAYLOAD_CUSTOM"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvMsgConvPayloadType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

G_DEFINE_TYPE(GstNvMsgConv, gst_nvmsgconv, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));
static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));

/* ---- payload meta copy / release ---------------------------------------- */

/* A copy shares the converter (reference taken) so that the converter's
 * nvds_msg2p_release can free it later, as for the original. */
static NvDsPayload *payload_dup(const NvDsPayload *src)
{
    if (!src)
        return NULL;
    NvDsPayload *dst = g_new0(NvDsPayload, 1);
    dst->payloadSize = src->payloadSize;
    dst->componentId = src->componentId;
    if (src->payload && src->payloadSize)
        dst->payload = g_memdup2(src->payload, src->payloadSize);
    return dst;
}

/* NvDsMeta (GstMeta) pair: data is NvDsPayload *, user_data is MsgConv *. */
static gpointer gst_nvmsgconv_copy_payload(gpointer data, gpointer user_data)
{
    if (user_data)
        msgconv_ref((MsgConv *)user_data);
    return payload_dup((NvDsPayload *)data);
}

static void gst_nvmsgconv_free_payload(gpointer data, gpointer user_data)
{
    MsgConv *c = (MsgConv *)user_data;
    msgconv_release_payload(c, (NvDsPayload *)data);
    msgconv_unref(c);
}

/* NvDsUserMeta pair: data is NvDsUserMeta *, uContext is MsgConv *. */
static gpointer gst_nvmsgconv_copy_user_payload(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    MsgConv *c = um ? (MsgConv *)um->base_meta.uContext : (MsgConv *)user_data;
    if (c)
        msgconv_ref(c);
    return payload_dup(um ? (NvDsPayload *)um->user_meta_data : NULL);
}

static void gst_nvmsgconv_free_user_payload(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    MsgConv *c = (MsgConv *)user_data;
    NvDsPayload *p = NULL;
    if (um) {
        c = (MsgConv *)um->base_meta.uContext;
        p = (NvDsPayload *)um->user_meta_data;
        um->user_meta_data = NULL;
    }
    msgconv_release_payload(c, p);
    msgconv_unref(c);
}

/* ---- helpers ------------------------------------------------------------ */

/* RFC 3339 UTC with milliseconds; from an NTP-epoch-in-ns frame timestamp
 * when known, else the wall clock. */
static void ts_rfc3339(gchar *buf, gsize len, guint64 ntp_ns)
{
    struct timespec ts;
    if (ntp_ns) {
        ts.tv_sec = (time_t)(ntp_ns / GST_SECOND);
        ts.tv_nsec = (long)(ntp_ns % GST_SECOND);
    }
    else {
        clock_gettime(CLOCK_REALTIME, &ts);
    }
    struct tm tm_utc;
    gmtime_r(&ts.tv_sec, &tm_utc);
    gchar date[40];
    strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &tm_utc);
    g_snprintf(buf, len, "%s.%03ldZ", date, ts.tv_nsec / 1000000);
}

typedef struct {
    GstNvMsgConv *self;
    NvDsBatchMeta *batch;
    FILE *dump; /* debug-payload-dir file for this buffer, opened lazily */
    gboolean failed;
} AttachCtx;

static void dump_payload(AttachCtx *a, const NvDsPayload *p)
{
    GstNvMsgConv *self = a->self;
    if (!self->debug_payload_dir)
        return;
    if (!a->dump) {
        gchar ts[MAX_TIME_STAMP_LEN + 1];
        ts_rfc3339(ts, sizeof ts, 0);
        gchar *name = g_strconcat(self->debug_payload_dir, "/", ts, ".txt", NULL);
        a->dump = fopen(name, "a");
        if (!a->dump)
            GST_WARNING_OBJECT(self, "cannot open %s for payload dump", name);
        g_free(name);
        if (!a->dump)
            return;
    }
    fprintf(a->dump, "%.*s \n", (int)p->payloadSize, (const char *)p->payload);
}

/* Takes ownership of payloads[0..count) (not of the array itself). */
static void attach_payloads(AttachCtx *a, NvDsFrameMeta *frame, NvDsPayload **payloads, guint count)
{
    GstNvMsgConv *self = a->self;
    MsgConv *c = self->conv;
    for (guint i = 0; i < count; i++) {
        NvDsPayload *p = payloads ? payloads[i] : NULL;
        if (!p || !p->payloadSize) {
            GST_WARNING_OBJECT(self, "converter payload %u is invalid", i);
            msgconv_release_payload(c, p);
            continue;
        }
        if (a->failed) {
            msgconv_release_payload(c, p);
            continue;
        }
        p->componentId = self->comp_id;
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(a->batch);
        if (!um) {
            GST_ELEMENT_ERROR(self, RESOURCE, FAILED, (NULL), ("Couldn't get user meta from pool"));
            msgconv_release_payload(c, p);
            a->failed = TRUE;
            continue;
        }
        um->user_meta_data = p;
        um->base_meta.meta_type = NVDS_PAYLOAD_META;
        um->base_meta.copy_func = gst_nvmsgconv_copy_user_payload;
        um->base_meta.release_func = gst_nvmsgconv_free_user_payload;
        um->base_meta.uContext = msgconv_ref(c);
        nvds_add_user_meta_to_frame(frame, um);
        dump_payload(a, p);
    }
}

static void attach_generated(AttachCtx *a, NvDsFrameMeta *frame, NvDsEvent *events, guint n)
{
    MsgConv *c = a->self->conv;
    if (a->self->multiple_payloads) {
        guint count = 0;
        NvDsPayload **arr = c->generate_multiple(c->ctx, events, n, &count);
        attach_payloads(a, frame, arr, arr ? count : 0);
        g_free(arr);
    }
    else {
        NvDsPayload *p = c->generate(c->ctx, events, n);
        attach_payloads(a, frame, &p, 1);
    }
}

static void attach_generated_new(AttachCtx *a, NvDsFrameMeta *frame, NvDsMsg2pMetaInfo *info)
{
    MsgConv *c = a->self->conv;
    if (a->self->multiple_payloads) {
        guint count = 0;
        NvDsPayload **arr = c->generate_multiple_new(c->ctx, info, &count);
        attach_payloads(a, frame, arr, arr ? count : 0);
        g_free(arr);
    }
    else {
        NvDsPayload *p = c->generate_new(c->ctx, info);
        attach_payloads(a, frame, &p, 1);
    }
}

/* MINIMAL / PROTOBUF put a whole frame in one message; DEEPSTREAM / CUSTOM
 * make one message per event (old API) or per object (new API). */
static gboolean batched_schema(NvDsPayloadType t)
{
    return t == NVDS_PAYLOAD_DEEPSTREAM_MINIMAL || t == NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF;
}

/* msg2p-newapi: payloads from frame / object metadata every frame-interval. */
static void convert_frame_newapi(AttachCtx *a, NvDsFrameMeta *fm)
{
    GstNvMsgConv *self = a->self;
    if (self->frame_interval && ((guint)fm->frame_num % self->frame_interval))
        return;
    NvDsMsg2pMetaInfo info;
    memset(&info, 0, sizeof info);
    info.frameMeta = fm;
    info.mediaType = (gchar *)"video";
    if (batched_schema(self->payload_type)) {
        attach_generated_new(a, fm, &info);
        return;
    }
    for (NvDsMetaList *o = fm->obj_meta_list; o && !a->failed; o = o->next) {
        if (!o->data)
            continue;
        info.objMeta = o->data;
        attach_generated_new(a, fm, &info);
    }
}

/* Old API: payloads from the app's NVDS_EVENT_MSG_META frame user meta. */
static void convert_frame_events(AttachCtx *a, NvDsFrameMeta *fm)
{
    GstNvMsgConv *self = a->self;
    guint n = 0;
    NvDsEvent *events = g_new0(NvDsEvent, g_list_length(fm->frame_user_meta_list) + 1);
    for (NvDsMetaList *l = fm->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_EVENT_MSG_META || !um->user_meta_data)
            continue;
        NvDsEventMsgMeta *m = (NvDsEventMsgMeta *)um->user_meta_data;
        if (self->comp_id && (guint)m->componentId != self->comp_id)
            continue;
        events[n].eventType = m->type;
        events[n].metadata = m;
        n++;
    }

    /* dummy-payload: one event describing the frame when the app sent none. */
    NvDsEventMsgMeta dummy;
    gchar ts[MAX_TIME_STAMP_LEN + 1];
    if (!n && self->dummy_payload) {
        memset(&dummy, 0, sizeof dummy);
        dummy.frameId = fm->frame_num;
        dummy.sensorId = (gint)fm->source_id;
        ts_rfc3339(ts, sizeof ts, fm->ntp_timestamp);
        dummy.ts = ts;
        events[0].eventType = dummy.type;
        events[0].metadata = &dummy;
        n = 1;
    }

    if (batched_schema(self->payload_type)) {
        if (n)
            attach_generated(a, fm, events, n);
    }
    else {
        for (guint i = 0; i < n && !a->failed; i++)
            attach_generated(a, fm, &events[i], 1);
    }
    g_free(events);
}

/* dummy-payload on a buffer without NvDsBatchMeta (mainstream extension). */
static void attach_dummy_without_batch(GstNvMsgConv *self, GstBuffer *buf)
{
    MsgConv *c = self->conv;
    NvDsEventMsgMeta m;
    gchar ts[MAX_TIME_STAMP_LEN + 1];
    memset(&m, 0, sizeof m);
    m.objectId = (gchar *)"dummy";
    ts_rfc3339(ts, sizeof ts, 0);
    m.ts = ts;
    NvDsEvent ev = {.eventType = m.type, .metadata = &m};
    NvDsPayload *p = c->generate(c->ctx, &ev, 1);
    if (!p)
        return;
    if (!p->payloadSize) {
        msgconv_release_payload(c, p);
        return;
    }
    p->componentId = self->comp_id;
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, p, msgconv_ref(c), gst_nvmsgconv_copy_payload,
                                              gst_nvmsgconv_free_payload);
    if (meta)
        meta->meta_type = NVDS_PAYLOAD_META;
    else
        gst_nvmsgconv_free_payload(p, c);
}

static GstFlowReturn gst_nvmsgconv_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvMsgConv *self = (GstNvMsgConv *)trans;
    if (!self->conv)
        return GST_FLOW_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch) {
        if (self->dummy_payload)
            attach_dummy_without_batch(self, buf);
        return GST_FLOW_OK;
    }
    AttachCtx a = {.self = self, .batch = batch, .dump = NULL, .failed = FALSE};
    for (NvDsMetaList *l = batch->frame_meta_list; l && !a.failed; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        if (!fm)
            continue;
        if (self->msg2p_newapi)
            convert_frame_newapi(&a, fm);
        else
            convert_frame_events(&a, fm);
    }
    if (a.dump)
        fclose(a.dump);
    return a.failed ? GST_FLOW_ERROR : GST_FLOW_OK;
}

/* ---- lifecycle ---------------------------------------------------------- */

static gboolean gst_nvmsgconv_start(GstBaseTransform *trans)
{
    GstNvMsgConv *self = (GstNvMsgConv *)trans;
    if (self->debug_payload_dir) {
        if (g_access(self->debug_payload_dir, F_OK)) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND,
                              ("Error: dir %s not found", self->debug_payload_dir), (NULL));
            return FALSE;
        }
        if (g_access(self->debug_payload_dir, W_OK)) {
            GST_ELEMENT_ERROR(
                self, RESOURCE, WRITE,
                ("Error: User doesn't have write permission in %s", self->debug_payload_dir),
                (NULL));
            return FALSE;
        }
    }
    gchar *err = NULL;
    MsgConv *c = msgconv_new(self->msg2p_lib, self->config, self->payload_type, &err);
    if (!c) {
        GST_ELEMENT_ERROR(self, LIBRARY, INIT, (NULL), ("%s", err));
        g_free(err);
        return FALSE;
    }
    msgconv_unref(self->conv);
    self->conv = c;
    return TRUE;
}

static gboolean gst_nvmsgconv_stop(GstBaseTransform *trans)
{
    GstNvMsgConv *self = (GstNvMsgConv *)trans;
    /* Payloads still in flight hold their own converter reference. */
    msgconv_unref(self->conv);
    self->conv = NULL;
    return TRUE;
}

static void gst_nvmsgconv_finalize(GObject *object)
{
    GstNvMsgConv *self = (GstNvMsgConv *)object;
    msgconv_unref(self->conv);
    self->conv = NULL;
    g_free(self->config);
    g_free(self->msg2p_lib);
    g_free(self->debug_payload_dir);
    g_free(self->embedding_filter);
    G_OBJECT_CLASS(gst_nvmsgconv_parent_class)->finalize(object);
}

static void set_string(gchar **dst, const GValue *value)
{
    g_free(*dst);
    *dst = g_value_dup_string(value);
}

static void gst_nvmsgconv_set_property(GObject *object, guint prop_id, const GValue *value,
                                       GParamSpec *pspec)
{
    GstNvMsgConv *self = (GstNvMsgConv *)object;
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            set_string(&self->config, value);
            break;
        case PROP_MSG2P_LIB_NAME:
            set_string(&self->msg2p_lib, value);
            break;
        case PROP_PAYLOAD_TYPE:
            self->payload_type = (NvDsPayloadType)g_value_get_enum(value);
            break;
        case PROP_COMPONENT_ID:
        case PROP_UNIQUE_ID:
            self->comp_id = g_value_get_uint(value);
            break;
        case PROP_DEBUG_PAYLOAD_DIR:
            set_string(&self->debug_payload_dir, value);
            break;
        case PROP_MULTIPLE_PAYLOADS:
            self->multiple_payloads = g_value_get_boolean(value);
            break;
        case PROP_MSG2P_NEW_API:
            self->msg2p_newapi = g_value_get_boolean(value);
            break;
        case PROP_FRAME_INTERVAL:
            self->frame_interval = g_value_get_uint(value);
            break;
        case PROP_DUMMY_PAYLOAD:
            self->dummy_payload = g_value_get_boolean(value);
            break;
        case PROP_EMBEDDING_FILTER:
            set_string(&self->embedding_filter, value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static void gst_nvmsgconv_get_property(GObject *object, guint prop_id, GValue *value,
                                       GParamSpec *pspec)
{
    GstNvMsgConv *self = (GstNvMsgConv *)object;
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            g_value_set_string(value, self->config);
            break;
        case PROP_MSG2P_LIB_NAME:
            g_value_set_string(value, self->msg2p_lib);
            break;
        case PROP_PAYLOAD_TYPE:
            g_value_set_enum(value, (gint)self->payload_type);
            break;
        case PROP_COMPONENT_ID:
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->comp_id);
            break;
        case PROP_DEBUG_PAYLOAD_DIR:
            g_value_set_string(value, self->debug_payload_dir);
            break;
        case PROP_MULTIPLE_PAYLOADS:
            g_value_set_boolean(value, self->multiple_payloads);
            break;
        case PROP_MSG2P_NEW_API:
            g_value_set_boolean(value, self->msg2p_newapi);
            break;
        case PROP_FRAME_INTERVAL:
            g_value_set_uint(value, self->frame_interval);
            break;
        case PROP_DUMMY_PAYLOAD:
            g_value_set_boolean(value, self->dummy_payload);
            break;
        case PROP_EMBEDDING_FILTER:
            g_value_set_string(value, self->embedding_filter);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static void gst_nvmsgconv_class_init(GstNvMsgConvClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);
    const GParamFlags rw = (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
    const GParamFlags rw_ready = (GParamFlags)(rw | GST_PARAM_MUTABLE_READY);

    GST_DEBUG_CATEGORY_INIT(gst_nvmsgconv_debug, "nvmsgconv", 0, "nvmsgconv element");
    gobject_class->set_property = gst_nvmsgconv_set_property;
    gobject_class->get_property = gst_nvmsgconv_get_property;
    gobject_class->finalize = gst_nvmsgconv_finalize;

    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string("config", "configuration file name",
                            "Name of configuration file with absolute path.", NULL, rw_ready));
    g_object_class_install_property(
        gobject_class, PROP_MSG2P_LIB_NAME,
        g_param_spec_string("msg2p-lib", "payload generation library",
                            "Name of payload generation library with absolute path.", NULL,
                            rw_ready));
    g_object_class_install_property(
        gobject_class, PROP_PAYLOAD_TYPE,
        g_param_spec_enum("payload-type", "Payload type", "Type of payload to be generated",
                          gst_nvmsgconv_payload_get_type(), DEFAULT_PAYLOAD_TYPE, rw_ready));
    g_object_class_install_property(
        gobject_class, PROP_COMPONENT_ID,
        g_param_spec_uint("comp-id", "Component Id",
                          "By default this element operates on all NvDsEventMsgMeta; a non-zero "
                          "value restricts it to NvDsEventMsgMeta with this componentId",
                          0, G_MAXUINT, 0, rw));
    g_object_class_install_property(
        gobject_class, PROP_DEBUG_PAYLOAD_DIR,
        g_param_spec_string("debug-payload-dir", "directory to dump payload",
                            "Absolute path of the directory to dump payloads for debugging.", NULL,
                            rw_ready));
    g_object_class_install_property(
        gobject_class, PROP_MULTIPLE_PAYLOADS,
        g_param_spec_boolean("multiple-payloads", "Use multiple payloads API",
                             "Use API which supports receiving multiple payloads from converter "
                             "lib.",
                             FALSE, rw));
    g_object_class_install_property(
        gobject_class, PROP_MSG2P_NEW_API,
        g_param_spec_boolean("msg2p-newapi", "Use new msg2p API",
                             "Use new API which supports publishing multiple payloads using "
                             "NvDsFrameMeta",
                             FALSE, rw));
    g_object_class_install_property(
        gobject_class, PROP_FRAME_INTERVAL,
        g_param_spec_uint("frame-interval", "Payload generation interval",
                          "Frame interval at which payload is generated (msg2p-newapi)", 1,
                          G_MAXUINT, DEFAULT_FRAME_INTERVAL, rw));
    g_object_class_install_property(
        gobject_class, PROP_DUMMY_PAYLOAD,
        g_param_spec_boolean("dummy-payload", "Dummy payload",
                             "By default, payload is generated if NVDS_EVENT_MSG_META is attached "
                             "to buffer. With this, dummy payload can be generated if there is no "
                             "NVDS_EVENT_MSG_META attached to buffer",
                             FALSE, rw));
    g_object_class_install_property(
        gobject_class, PROP_EMBEDDING_FILTER,
        g_param_spec_string("embedding-filter", "post embeddings for only mentioned datatypes",
                            "Comma separated list of strings to post embeddings (ds3d input; "
                            "stored only)",
                            NULL, rw));
    g_object_class_install_property(gobject_class, PROP_UNIQUE_ID,
                                    g_param_spec_uint("unique-id", "Unique ID",
                                                      "Deprecated alias of comp-id", 0, G_MAXUINT,
                                                      0, rw));

    gst_element_class_set_static_metadata(element_class, "Message Converter", "Filter/Metadata",
                                          "Transforms buffer meta to schema / payload meta",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    bt->start = GST_DEBUG_FUNCPTR(gst_nvmsgconv_start);
    bt->stop = GST_DEBUG_FUNCPTR(gst_nvmsgconv_stop);
    bt->transform_ip = GST_DEBUG_FUNCPTR(gst_nvmsgconv_transform_ip);
    /* Writable buffer required to attach NVDS_PAYLOAD_META GstMeta when there
     * is no NvDsBatchMeta (videotestsrc → nvmsgconv dummy-payload). */
    bt->passthrough_on_same_caps = FALSE;
}

static void gst_nvmsgconv_init(GstNvMsgConv *self)
{
    self->payload_type = DEFAULT_PAYLOAD_TYPE;
    self->frame_interval = DEFAULT_FRAME_INTERVAL;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvmsgconv_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmsgconv", GST_RANK_PRIMARY, gst_nvmsgconv_get_type());
}
