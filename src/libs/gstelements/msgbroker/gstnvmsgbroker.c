/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvmsgbroker.h"
#include "nvds_msgapi.h"

#include <gst/base/gstbasesink.h>
#include <stddef.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

typedef struct {
    GstBaseSink parent;
    gchar *conn_str;
    gchar *topic;
    gchar *proto_lib;
    gchar *config;
    gboolean dummy;
    NvDsMsgApiHandle h;
} GstNvMsgBroker;

typedef struct {
    GstBaseSinkClass parent_class;
} GstNvMsgBrokerClass;

enum { PROP_0, PROP_CONN_STR, PROP_TOPIC, PROP_DUMMY, PROP_PROTO_LIB, PROP_CONFIG };

G_DEFINE_TYPE(GstNvMsgBroker, gst_nvmsgbroker, GST_TYPE_BASE_SINK)

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("ANY"));

static void gst_nvmsgbroker_set_property(GObject *object, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)object;
    switch (prop_id) {
        case PROP_CONN_STR:
            g_free(self->conn_str);
            self->conn_str = g_value_dup_string(value);
            break;
        case PROP_TOPIC:
            g_free(self->topic);
            self->topic = g_value_dup_string(value);
            break;
        case PROP_DUMMY:
            self->dummy = g_value_get_boolean(value);
            break;
        case PROP_PROTO_LIB:
            g_free(self->proto_lib);
            self->proto_lib = g_value_dup_string(value);
            break;
        case PROP_CONFIG:
            g_free(self->config);
            self->config = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static void gst_nvmsgbroker_get_property(GObject *object, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)object;
    switch (prop_id) {
        case PROP_CONN_STR:
            g_value_set_string(value, self->conn_str);
            break;
        case PROP_TOPIC:
            g_value_set_string(value, self->topic);
            break;
        case PROP_DUMMY:
            g_value_set_boolean(value, self->dummy);
            break;
        case PROP_PROTO_LIB:
            g_value_set_string(value, self->proto_lib);
            break;
        case PROP_CONFIG:
            g_value_set_string(value, self->config);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static gboolean gst_nvmsgbroker_start(GstBaseSink *sink)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)sink;
    gchar *conn;
    /* The in-tree nvds_msgapi dispatches by conn-str scheme.  Keep the
     * DeepStream adapter path as a round-trippable compatibility property;
     * an external adapter is not loaded by this built-in transport.
     * mainstream change (#468): libnvds_kafka_proto uses host;port;topic.
     * That form has no URI scheme, so prefix kafka: when the proto-lib name
     * is the Kafka adapter. MQTT keeps its own host;port strings. */
    conn = g_strdup(self->conn_str ? self->conn_str : "");
    if (self->proto_lib && strstr(self->proto_lib, "kafka") && conn[0] && !strchr(conn, ':')) {
        gchar *prefixed = g_strdup_printf("kafka:%s", conn);
        g_free(conn);
        conn = prefixed;
    }
    self->h = nvds_msgapi_connect(conn, NULL, self->config);
    g_free(conn);
    return self->h != NULL;
}

static gboolean gst_nvmsgbroker_stop(GstBaseSink *sink)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)sink;
    if (self->h)
        nvds_msgapi_disconnect(self->h);
    self->h = NULL;
    return TRUE;
}

static GstFlowReturn gst_nvmsgbroker_send_payload(GstNvMsgBroker *self, NvDsPayload *p)
{
    if (!p || !p->payload || p->payloadSize == 0)
        return GST_FLOW_OK;
    NvDsMsgApiErrorType err =
        nvds_msgapi_send(self->h, self->topic, (const uint8_t *)p->payload, p->payloadSize);
    nvds_msgapi_do_work(self->h);
    return err == NVDS_MSGAPI_OK ? GST_FLOW_OK : GST_FLOW_ERROR;
}

static GstFlowReturn gst_nvmsgbroker_send_user_list(GstNvMsgBroker *self, NvDsMetaList *list)
{
    for (NvDsMetaList *l = list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PAYLOAD_META)
            continue;
        if (gst_nvmsgbroker_send_payload(self, (NvDsPayload *)um->user_meta_data) != GST_FLOW_OK)
            return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvmsgbroker_render(GstBaseSink *sink, GstBuffer *buf)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)sink;
    if (!self->h)
        return GST_FLOW_ERROR;
    if (self->dummy) {
        const char *msg = "dummy";
        nvds_msgapi_send(self->h, self->topic, (const uint8_t *)msg, 6);
        nvds_msgapi_do_work(self->h);
        return GST_FLOW_OK;
    }

    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta(buf, &state))) {
        if (gm->info != nvds_meta_get_info())
            continue;
        NvDsMeta *m = (NvDsMeta *)gm;
        if (m->meta_type != NVDS_PAYLOAD_META)
            continue;
        if (gst_nvmsgbroker_send_payload(self, (NvDsPayload *)m->meta_data) != GST_FLOW_OK)
            return GST_FLOW_ERROR;
    }

    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch) {
        if (gst_nvmsgbroker_send_user_list(self, batch->batch_user_meta_list) != GST_FLOW_OK)
            return GST_FLOW_ERROR;
        for (NvDsMetaList *f = batch->frame_meta_list; f; f = f->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
            if (!fm)
                continue;
            if (gst_nvmsgbroker_send_user_list(self, fm->frame_user_meta_list) != GST_FLOW_OK)
                return GST_FLOW_ERROR;
        }
    }
    return GST_FLOW_OK;
}

static void gst_nvmsgbroker_finalize(GObject *object)
{
    GstNvMsgBroker *self = (GstNvMsgBroker *)object;
    g_free(self->conn_str);
    g_free(self->topic);
    g_free(self->proto_lib);
    g_free(self->config);
    G_OBJECT_CLASS(gst_nvmsgbroker_parent_class)->finalize(object);
}

static void gst_nvmsgbroker_class_init(GstNvMsgBrokerClass *klass)
{
    GObjectClass *go = G_OBJECT_CLASS(klass);
    GstElementClass *el = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *sink = GST_BASE_SINK_CLASS(klass);
    go->set_property = gst_nvmsgbroker_set_property;
    go->get_property = gst_nvmsgbroker_get_property;
    go->finalize = gst_nvmsgbroker_finalize;
    g_object_class_install_property(
        go, PROP_CONN_STR,
        g_param_spec_string("conn-str", "Connection string", "file:/path or mem:", "mem:",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, PROP_TOPIC,
        g_param_spec_string("topic", "Topic", "Publish topic", "test",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, PROP_DUMMY,
        g_param_spec_boolean("dummy", "Dummy", "Send a dummy payload per buffer", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, PROP_PROTO_LIB,
        g_param_spec_string("proto-lib", "Protocol library",
                            "DeepStream adapter path (built-in transport selected by conn-str)",
                            NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        go, PROP_CONFIG,
        g_param_spec_string("config", "Adapter config", "Transport configuration path", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_set_static_metadata(el, "NvMsgBroker", "Sink/Network",
                                          "In-process/file message broker sink", "mainstream");
    gst_element_class_add_static_pad_template(el, &sink_tmpl);
    sink->start = GST_DEBUG_FUNCPTR(gst_nvmsgbroker_start);
    sink->stop = GST_DEBUG_FUNCPTR(gst_nvmsgbroker_stop);
    sink->render = GST_DEBUG_FUNCPTR(gst_nvmsgbroker_render);
}

static void gst_nvmsgbroker_init(GstNvMsgBroker *self)
{
    self->conn_str = g_strdup("mem:");
    self->topic = g_strdup("test");
    self->dummy = FALSE;
    self->h = NULL;
}

gboolean gst_nvmsgbroker_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvmsgbroker", GST_RANK_PRIMARY,
                                gst_nvmsgbroker_get_type());
}
