/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvmsgconv.h"
#include "nvmsgconv.h"

#include <gst/base/gstbasetransform.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

typedef struct {
    GstBaseTransform parent;
    guint unique_id;
    gboolean dummy_payload;
    NvDsPayloadType payload_type;
    NvDsMsg2pCtx *ctx;
} GstNvMsgConv;

typedef struct {
    GstBaseTransformClass parent_class;
} GstNvMsgConvClass;

enum { PROP_0, PROP_UNIQUE_ID, PROP_DUMMY_PAYLOAD, PROP_PAYLOAD_TYPE };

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

static void gst_nvmsgconv_recreate_ctx(GstNvMsgConv *self)
{
    if (self->ctx)
        nvds_msg2p_ctx_destroy(self->ctx);
    self->ctx = nvds_msg2p_ctx_create(NULL, self->payload_type);
}

G_DEFINE_TYPE(GstNvMsgConv, gst_nvmsgconv, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));
static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));

static gpointer gst_nvmsgconv_copy_payload(gpointer data, gpointer user_data)
{
    NvDsPayload *src = (NvDsPayload *)data;
    (void)user_data;
    if (!src)
        return NULL;
    NvDsPayload *dst = g_new0(NvDsPayload, 1);
    dst->payloadSize = src->payloadSize;
    dst->componentId = src->componentId;
    if (src->payload && src->payloadSize) {
        dst->payload = g_malloc(src->payloadSize);
        memcpy(dst->payload, src->payload, src->payloadSize);
    }
    return dst;
}

static void gst_nvmsgconv_free_payload(gpointer data, gpointer user_data)
{
    GstNvMsgConv *self = (GstNvMsgConv *)user_data;
    NvDsPayload *p = (NvDsPayload *)data;
    if (!p)
        return;
    if (self && self->ctx)
        nvds_msg2p_release(self->ctx, p);
    else {
        g_free(p->payload);
        g_free(p);
    }
}

/* NvDsUserMeta copy/release: data is NvDsUserMeta * (A1 / Apache plugins). */
static gpointer gst_nvmsgconv_copy_user_payload(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    return gst_nvmsgconv_copy_payload(um ? um->user_meta_data : NULL, NULL);
}

static void gst_nvmsgconv_free_user_payload(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    GstNvMsgConv *self = NULL;
    NvDsPayload *p = NULL;
    if (um) {
        self = (GstNvMsgConv *)um->base_meta.uContext;
        p = (NvDsPayload *)um->user_meta_data;
        um->user_meta_data = NULL;
    }
    if (!self)
        self = (GstNvMsgConv *)user_data;
    gst_nvmsgconv_free_payload(p, self);
}

static void gst_nvmsgconv_attach_payload(GstNvMsgConv *self, GstBuffer *buf, NvDsBatchMeta *batch,
                                         NvDsFrameMeta *frame, NvDsPayload *p)
{
    if (!p)
        return;
    p->componentId = self->unique_id;
    if (batch) {
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        um->user_meta_data = p;
        um->base_meta.meta_type = NVDS_PAYLOAD_META;
        um->base_meta.copy_func = gst_nvmsgconv_copy_user_payload;
        um->base_meta.release_func = gst_nvmsgconv_free_user_payload;
        um->base_meta.uContext = self;
        if (frame)
            nvds_add_user_meta_to_frame(frame, um);
        else
            nvds_add_user_meta_to_batch(batch, um);
        return;
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, p, self, gst_nvmsgconv_copy_payload,
                                           gst_nvmsgconv_free_payload);
    if (m)
        m->meta_type = NVDS_PAYLOAD_META;
    else
        gst_nvmsgconv_free_payload(p, self);
}

static void gst_nvmsgconv_finalize(GObject *object)
{
    GstNvMsgConv *self = (GstNvMsgConv *)object;
    if (self->ctx)
        nvds_msg2p_ctx_destroy(self->ctx);
    self->ctx = NULL;
    G_OBJECT_CLASS(gst_nvmsgconv_parent_class)->finalize(object);
}

static void gst_nvmsgconv_set_property(GObject *object, guint prop_id, const GValue *value,
                                       GParamSpec *pspec)
{
    GstNvMsgConv *self = (GstNvMsgConv *)object;
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            break;
        case PROP_DUMMY_PAYLOAD:
            self->dummy_payload = g_value_get_boolean(value);
            break;
        case PROP_PAYLOAD_TYPE:
            self->payload_type = g_value_get_enum(value);
            gst_nvmsgconv_recreate_ctx(self);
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
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_DUMMY_PAYLOAD:
            g_value_set_boolean(value, self->dummy_payload);
            break;
        case PROP_PAYLOAD_TYPE:
            g_value_set_enum(value, (gint)self->payload_type);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static GstFlowReturn gst_nvmsgconv_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvMsgConv *self = (GstNvMsgConv *)trans;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!self->ctx)
        return GST_FLOW_OK;
    if (self->dummy_payload) {
        NvDsEventMsgMeta m;
        memset(&m, 0, sizeof m);
        m.objectId = (gchar *)"dummy";
        NvDsEvent ev = {.eventType = 0, .metadata = &m};
        NvDsPayload *p = nvds_msg2p_generate(self->ctx, &ev, 1);
        NvDsFrameMeta *frame = NULL;
        if (batch && batch->frame_meta_list && batch->frame_meta_list->data)
            frame = (NvDsFrameMeta *)batch->frame_meta_list->data;
        gst_nvmsgconv_attach_payload(self, buf, batch, frame, p);
        return GST_FLOW_OK;
    }
    if (!batch)
        return GST_FLOW_OK;
    for (NvDsMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        if (!fm)
            continue;
        for (NvDsMetaList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
            NvDsMsg2pMetaInfo info = {
                .objMeta = obj, .frameMeta = fm, .mediaType = (gchar *)"video"};
            NvDsPayload *p = nvds_msg2p_generate_new(self->ctx, &info);
            gst_nvmsgconv_attach_payload(self, buf, batch, fm, p);
        }
    }
    return GST_FLOW_OK;
}

static void gst_nvmsgconv_class_init(GstNvMsgConvClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);
    gobject_class->set_property = gst_nvmsgconv_set_property;
    gobject_class->get_property = gst_nvmsgconv_get_property;
    gobject_class->finalize = gst_nvmsgconv_finalize;
    g_object_class_install_property(gobject_class, PROP_UNIQUE_ID,
                                    g_param_spec_uint("unique-id", "Unique ID", "component id", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DUMMY_PAYLOAD,
        g_param_spec_boolean("dummy-payload", "Dummy payload", "Generate a dummy JSON payload",
                             FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PAYLOAD_TYPE,
        g_param_spec_enum("payload-type", "Payload type", "NvDsPayloadType schema for msg2p",
                          gst_nvmsgconv_payload_get_type(), NVDS_PAYLOAD_DEEPSTREAM_MINIMAL,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_set_static_metadata(element_class, "NvMsgConv", "Filter/Metadata",
                                          "JSON / protobuf message converter", "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    bt->transform_ip = GST_DEBUG_FUNCPTR(gst_nvmsgconv_transform_ip);
    /* Writable buffer required to attach NVDS_PAYLOAD_META GstMeta when there
     * is no NvDsBatchMeta (videotestsrc → nvmsgconv dummy-payload). */
    bt->passthrough_on_same_caps = FALSE;
}

static void gst_nvmsgconv_init(GstNvMsgConv *self)
{
    self->unique_id = 0;
    self->dummy_payload = FALSE;
    self->payload_type = NVDS_PAYLOAD_DEEPSTREAM_MINIMAL;
    self->ctx = nvds_msg2p_ctx_create(NULL, self->payload_type);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvmsgconv_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmsgconv", GST_RANK_PRIMARY, gst_nvmsgconv_get_type());
}
