/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvmsgconv.h"
#include "nvmsgconv.h"

#include <gst/base/gstbasetransform.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

typedef struct {
    GstBaseTransform parent;
    guint unique_id;
    gboolean dummy_payload;
    NvDsMsg2pCtx *ctx;
} GstNvMsgConv;

typedef struct {
    GstBaseTransformClass parent_class;
} GstNvMsgConvClass;

enum { PROP_0, PROP_UNIQUE_ID, PROP_DUMMY_PAYLOAD };

G_DEFINE_TYPE(GstNvMsgConv, gst_nvmsgconv, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));
static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));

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
        if (p)
            nvds_msg2p_release(self->ctx, p);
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
            if (p)
                nvds_msg2p_release(self->ctx, p);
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
    gst_element_class_set_static_metadata(element_class, "NvMsgConv", "Filter/Metadata",
                                          "Minimal JSON message converter", "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    bt->transform_ip = GST_DEBUG_FUNCPTR(gst_nvmsgconv_transform_ip);
    bt->passthrough_on_same_caps = TRUE;
}

static void gst_nvmsgconv_init(GstNvMsgConv *self)
{
    self->unique_id = 0;
    self->dummy_payload = FALSE;
    self->ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
}

gboolean gst_nvmsgconv_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmsgconv", GST_RANK_PRIMARY, gst_nvmsgconv_get_type());
}
