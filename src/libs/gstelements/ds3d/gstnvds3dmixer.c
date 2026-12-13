/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds3dmixer — N request sinks (sink_%u) into one src, caps ds3d/datamap.
 * force_sync waits for one buffer on every requested sink, then concatenates
 * XYZ floats in sink-index order; DS3D buffers are mixed into one datamap
 * holding every input's keys instead. Otherwise each sink pushes on arrival.
 * timeout_ms is stored with the YAML config and does not start a clock.
 * custom_lib_path is not loaded.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "ds3d_cfg.h"
#include "ds3d_buf.h"
#include "ds3d_pc.h"
#include "gstnvds3dmixer.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    GstPad *pad;
    guint index;
    GQueue *queued;
} MixerSink;

struct _GstNvDs3dMixer {
    GstElement parent;
    gchar *config_file;
    gchar *config_content;
    GstNvDs3dCfg cfg;
    GstPad *srcpad;
    GList *sinks;
    GMutex lock;
    gboolean sent_stream_start;
    gboolean sent_caps;
    gboolean sent_segment;
};

G_DEFINE_TYPE(GstNvDs3dMixer, gst_nvds3dmixer, GST_TYPE_ELEMENT);

#define GST_CAT_DEFAULT gst_nvds3dmixer_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvds3dmixer_debug);

enum { PROP_0, PROP_CONFIG_FILE, PROP_CONFIG_CONTENT };

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS("ds3d/datamap"));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("ds3d/datamap"));

static void sink_free(MixerSink *sink)
{
    GstBuffer *buf;
    if (!sink)
        return;
    if (sink->queued) {
        while ((buf = g_queue_pop_head(sink->queued)) != NULL)
            gst_buffer_unref(buf);
        g_queue_free(sink->queued);
    }
    g_free(sink);
}

static void clear_pending(GstNvDs3dMixer *self)
{
    GList *l;
    for (l = self->sinks; l; l = l->next) {
        MixerSink *sink = l->data;
        GstBuffer *buf;
        while ((buf = g_queue_pop_head(sink->queued)) != NULL)
            gst_buffer_unref(buf);
    }
    self->sent_stream_start = FALSE;
    self->sent_caps = FALSE;
    self->sent_segment = FALSE;
}

static void apply_yaml(GstNvDs3dMixer *self)
{
    GstNvDs3dCfg cfg;
    gst_nvds3d_cfg_init(&cfg);
    if (self->config_file && self->config_file[0]) {
        if (!gst_nvds3d_cfg_parse_file(self->config_file, &cfg))
            GST_WARNING_OBJECT(self, "config-file %s parse failed", self->config_file);
    }
    if (self->config_content && self->config_content[0]) {
        GstNvDs3dCfg from_content;
        gst_nvds3d_cfg_init(&from_content);
        if (gst_nvds3d_cfg_parse(self->config_content, &from_content))
            cfg = from_content;
        else
            GST_WARNING_OBJECT(self, "config-content parse failed");
    }
    g_mutex_lock(&self->lock);
    self->cfg = cfg;
    g_mutex_unlock(&self->lock);
}

static gint sink_cmp(gconstpointer a, gconstpointer b)
{
    const MixerSink *sa = a;
    const MixerSink *sb = b;
    if (sa->index < sb->index)
        return -1;
    if (sa->index > sb->index)
        return 1;
    return 0;
}

static gboolean all_ready(GstNvDs3dMixer *self)
{
    GList *l;
    if (!self->sinks)
        return FALSE;
    for (l = self->sinks; l; l = l->next) {
        MixerSink *sink = l->data;
        if (g_queue_is_empty(sink->queued))
            return FALSE;
    }
    return TRUE;
}

/* Pops one buffer from each sink. Caller holds self->lock. */
static GstBuffer *mix_locked(GstNvDs3dMixer *self)
{
    guint n, i, n_ds3d = 0;
    GList *ordered, *l;
    MixerSink **sinks;
    GstBuffer **bufs;
    GstBuffer *out = NULL;
    GstMapInfo wmap;
    gsize total = 0, off = 0;
    gboolean mapped = FALSE;
    GstClockTime pts = GST_CLOCK_TIME_NONE;
    GstClockTime dur = GST_CLOCK_TIME_NONE;

    memset(&wmap, 0, sizeof wmap);
    n = g_list_length(self->sinks);
    if (n == 0)
        return NULL;
    ordered = g_list_sort(g_list_copy(self->sinks), sink_cmp);
    sinks = g_new(MixerSink *, n);
    bufs = g_new0(GstBuffer *, n);
    i = 0;
    for (l = ordered; l; l = l->next)
        sinks[i++] = l->data;
    g_list_free(ordered);

    for (i = 0; i < n; i++) {
        bufs[i] = g_queue_pop_head(sinks[i]->queued);
        if (!bufs[i])
            goto fail;
        total += gst_buffer_get_size(bufs[i]);
        if (gst_nvds3d_buf_is_ds3d(bufs[i]))
            n_ds3d++;
    }

    /* NvDs3DBuffer bodies are headers: concatenating them would copy datamap
     * pointers whose references go away with the inputs. */
    if (n_ds3d == n) {
        out = gst_nvds3d_buf_merge(bufs, n);
        if (!out)
            goto fail;
        pts = GST_BUFFER_PTS(bufs[0]);
        dur = GST_BUFFER_DURATION(bufs[0]);
        goto done;
    }
    if (n_ds3d) {
        GST_ELEMENT_ERROR(self, STREAM, FORMAT, ("cannot mix DS3D datamap and XYZ buffers"),
                          ("%u of %u inputs are DS3D buffers", n_ds3d, n));
        goto fail;
    }

    out = gst_buffer_new_allocate(NULL, total, NULL);
    if (!out)
        goto fail;
    if (total > 0) {
        if (!gst_buffer_map(out, &wmap, GST_MAP_WRITE))
            goto fail;
        mapped = TRUE;
        for (i = 0; i < n; i++) {
            GstMapInfo rmap;
            if (!gst_buffer_map(bufs[i], &rmap, GST_MAP_READ))
                goto fail;
            if (off > wmap.size || rmap.size > wmap.size - off) {
                gst_buffer_unmap(bufs[i], &rmap);
                goto fail;
            }
            memcpy((guint8 *)wmap.data + off, rmap.data, rmap.size);
            off += rmap.size;
            gst_buffer_unmap(bufs[i], &rmap);
            if (i == 0) {
                pts = GST_BUFFER_PTS(bufs[i]);
                dur = GST_BUFFER_DURATION(bufs[i]);
            }
        }
        gst_buffer_unmap(out, &wmap);
        mapped = FALSE;
    }
done:
    GST_BUFFER_PTS(out) = pts;
    GST_BUFFER_DURATION(out) = dur;
    for (i = 0; i < n; i++)
        gst_buffer_unref(bufs[i]);
    g_free(bufs);
    g_free(sinks);
    return out;

fail:
    if (mapped)
        gst_buffer_unmap(out, &wmap);
    if (out)
        gst_buffer_unref(out);
    for (i = 0; i < n; i++) {
        if (bufs[i])
            gst_buffer_unref(bufs[i]);
    }
    g_free(bufs);
    g_free(sinks);
    return NULL;
}

static GstFlowReturn gst_nvds3dmixer_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(parent);
    MixerSink *sink = gst_pad_get_element_private(pad);
    GstNvDs3dCfg cfg;
    GstBuffer *out = NULL;
    gboolean ready = FALSE;

    if (!sink) {
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }

    g_mutex_lock(&self->lock);
    cfg = self->cfg;
    if (!cfg.force_sync) {
        g_mutex_unlock(&self->lock);
        buf = gst_buffer_make_writable(buf);
        if (!gst_nvds3d_scale_buffer(&cfg, buf)) {
            gst_buffer_unref(buf);
            return GST_FLOW_ERROR;
        }
        return gst_pad_push(self->srcpad, buf);
    }
    g_queue_push_tail(sink->queued, buf);
    ready = all_ready(self);
    if (ready)
        out = mix_locked(self);
    g_mutex_unlock(&self->lock);
    if (!ready)
        return GST_FLOW_OK;
    if (!out)
        return GST_FLOW_ERROR;
    if (!gst_nvds3d_scale_buffer(&cfg, out)) {
        gst_buffer_unref(out);
        return GST_FLOW_ERROR;
    }
    return gst_pad_push(self->srcpad, out);
}

static gboolean gst_nvds3dmixer_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(parent);
    GstEventType type = GST_EVENT_TYPE(event);
    gboolean forward = FALSE;

    switch (type) {
        case GST_EVENT_STREAM_START:
        case GST_EVENT_CAPS:
        case GST_EVENT_SEGMENT:
            g_mutex_lock(&self->lock);
            if (type == GST_EVENT_STREAM_START && !self->sent_stream_start) {
                self->sent_stream_start = TRUE;
                forward = TRUE;
            }
            else if (type == GST_EVENT_CAPS && !self->sent_caps) {
                self->sent_caps = TRUE;
                forward = TRUE;
            }
            else if (type == GST_EVENT_SEGMENT && !self->sent_segment) {
                self->sent_segment = TRUE;
                forward = TRUE;
            }
            g_mutex_unlock(&self->lock);
            if (forward) {
                GstEvent *ev = gst_event_ref(event);
                gst_event_unref(event);
                return gst_pad_push_event(self->srcpad, ev);
            }
            gst_event_unref(event);
            return TRUE;
        default:
            return gst_pad_event_default(pad, parent, event);
    }
}

static gboolean gst_nvds3dmixer_pad_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    switch (GST_QUERY_TYPE(query)) {
        case GST_QUERY_CAPS: {
            GstCaps *filter = NULL, *caps, *result;
            gst_query_parse_caps(query, &filter);
            caps = gst_pad_get_pad_template_caps(pad);
            if (filter) {
                result = gst_caps_intersect_full(filter, caps, GST_CAPS_INTERSECT_FIRST);
                gst_caps_unref(caps);
                caps = result;
            }
            gst_query_set_caps_result(query, caps);
            gst_caps_unref(caps);
            return TRUE;
        }
        case GST_QUERY_ACCEPT_CAPS: {
            GstCaps *caps = NULL, *allowed;
            gboolean ok;
            gst_query_parse_accept_caps(query, &caps);
            allowed = gst_pad_get_pad_template_caps(pad);
            ok = caps && gst_caps_can_intersect(caps, allowed);
            gst_caps_unref(allowed);
            gst_query_set_accept_caps_result(query, ok);
            return TRUE;
        }
        default:
            return gst_pad_query_default(pad, parent, query);
    }
}

static gboolean index_used(GstNvDs3dMixer *self, guint index)
{
    GList *l;
    for (l = self->sinks; l; l = l->next) {
        if (((MixerSink *)l->data)->index == index)
            return TRUE;
    }
    return FALSE;
}

static guint alloc_index(GstNvDs3dMixer *self)
{
    guint index = 0;
    while (index_used(self, index)) {
        if (index == G_MAXUINT)
            break;
        index++;
    }
    return index;
}

static gboolean parse_sink_name(const gchar *name, guint *index, gboolean *explicit_index)
{
    unsigned int value = 0;
    gchar buf[32];
    if (!name || strchr(name, '%') != NULL) {
        *explicit_index = FALSE;
        return TRUE;
    }
    if (sscanf(name, "sink_%u", &value) != 1)
        return FALSE;
    g_snprintf(buf, sizeof buf, "sink_%u", value);
    if (strcmp(buf, name) != 0)
        return FALSE;
    *index = (guint)value;
    *explicit_index = TRUE;
    return TRUE;
}

static GstPad *gst_nvds3dmixer_request_new_pad(GstElement *element, GstPadTemplate *templ,
                                               const gchar *name, const GstCaps *caps)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(element);
    guint index = 0;
    gboolean explicit_index = FALSE;
    gchar *pname;
    GstPad *pad;
    MixerSink *sink;

    if (!templ || GST_PAD_TEMPLATE_DIRECTION(templ) != GST_PAD_SINK)
        return NULL;
    if (caps && !gst_caps_is_any(caps) && !gst_caps_is_empty(caps)) {
        GstCaps *allowed = gst_pad_template_get_caps(templ);
        gboolean ok = gst_caps_can_intersect(caps, allowed);
        gst_caps_unref(allowed);
        if (!ok)
            return NULL;
    }
    if (!parse_sink_name(name, &index, &explicit_index))
        return NULL;

    g_mutex_lock(&self->lock);
    if (!explicit_index)
        index = alloc_index(self);
    if (index_used(self, index)) {
        g_mutex_unlock(&self->lock);
        return NULL;
    }
    pname = g_strdup_printf("sink_%u", index);
    pad = gst_pad_new_from_template(templ, pname);
    g_free(pname);
    if (!pad) {
        g_mutex_unlock(&self->lock);
        return NULL;
    }
    sink = g_new0(MixerSink, 1);
    sink->pad = pad;
    sink->index = index;
    sink->queued = g_queue_new();
    gst_pad_set_element_private(pad, sink);
    gst_pad_set_chain_function(pad, GST_DEBUG_FUNCPTR(gst_nvds3dmixer_chain));
    gst_pad_set_event_function(pad, GST_DEBUG_FUNCPTR(gst_nvds3dmixer_sink_event));
    gst_pad_set_query_function(pad, GST_DEBUG_FUNCPTR(gst_nvds3dmixer_pad_query));
    self->sinks = g_list_append(self->sinks, sink);
    g_mutex_unlock(&self->lock);

    gst_pad_set_active(pad, TRUE);
    if (!gst_element_add_pad(element, pad)) {
        g_mutex_lock(&self->lock);
        self->sinks = g_list_remove(self->sinks, sink);
        g_mutex_unlock(&self->lock);
        sink_free(sink);
        return NULL;
    }
    return pad;
}

static void gst_nvds3dmixer_release_pad(GstElement *element, GstPad *pad)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(element);
    MixerSink *sink = gst_pad_get_element_private(pad);

    g_mutex_lock(&self->lock);
    if (sink)
        self->sinks = g_list_remove(self->sinks, sink);
    gst_pad_set_element_private(pad, NULL);
    g_mutex_unlock(&self->lock);
    sink_free(sink);
    gst_pad_set_active(pad, FALSE);
    gst_element_remove_pad(element, pad);
}

static GstStateChangeReturn gst_nvds3dmixer_change_state(GstElement *element, GstStateChange trans)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(element);
    if (trans == GST_STATE_CHANGE_PAUSED_TO_READY) {
        g_mutex_lock(&self->lock);
        clear_pending(self);
        g_mutex_unlock(&self->lock);
    }
    return GST_ELEMENT_CLASS(gst_nvds3dmixer_parent_class)->change_state(element, trans);
}

static void gst_nvds3dmixer_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(obj);
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            g_free(self->config_file);
            self->config_file = g_value_dup_string(value);
            apply_yaml(self);
            break;
        case PROP_CONFIG_CONTENT:
            g_free(self->config_content);
            self->config_content = g_value_dup_string(value);
            apply_yaml(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds3dmixer_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(obj);
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            g_value_set_string(value, self->config_file);
            break;
        case PROP_CONFIG_CONTENT:
            g_value_set_string(value, self->config_content);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds3dmixer_dispose(GObject *obj)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(obj);
    GList *l;
    g_mutex_lock(&self->lock);
    for (l = self->sinks; l; l = l->next) {
        MixerSink *sink = l->data;
        if (sink->pad)
            gst_pad_set_element_private(sink->pad, NULL);
        sink_free(sink);
    }
    g_list_free(self->sinks);
    self->sinks = NULL;
    g_mutex_unlock(&self->lock);
    G_OBJECT_CLASS(gst_nvds3dmixer_parent_class)->dispose(obj);
}

static void gst_nvds3dmixer_finalize(GObject *obj)
{
    GstNvDs3dMixer *self = GST_NVDS3DMIXER(obj);
    g_free(self->config_file);
    g_free(self->config_content);
    self->config_file = NULL;
    self->config_content = NULL;
    g_mutex_clear(&self->lock);
    G_OBJECT_CLASS(gst_nvds3dmixer_parent_class)->finalize(obj);
}

static void gst_nvds3dmixer_class_init(GstNvDs3dMixerClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvds3dmixer_debug, "nvds3dmixer", 0, "nvds3dmixer");

    gobject_class->set_property = gst_nvds3dmixer_set_property;
    gobject_class->get_property = gst_nvds3dmixer_get_property;
    gobject_class->dispose = gst_nvds3dmixer_dispose;
    gobject_class->finalize = gst_nvds3dmixer_finalize;

    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string("config-file", "config-file", "YAML config file path", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_CONTENT,
        g_param_spec_string("config-content", "config-content", "YAML config content", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "NvDs3DMixer", "Filter/Converter",
                                          "Mix N ds3d/datamap XYZ clouds on request pads",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    element_class->request_new_pad = GST_DEBUG_FUNCPTR(gst_nvds3dmixer_request_new_pad);
    element_class->release_pad = GST_DEBUG_FUNCPTR(gst_nvds3dmixer_release_pad);
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nvds3dmixer_change_state);
}

static void gst_nvds3dmixer_init(GstNvDs3dMixer *self)
{
    gst_nvds3d_cfg_init(&self->cfg);
    g_mutex_init(&self->lock);
    self->srcpad = gst_pad_new_from_static_template(&src_tmpl, "src");
    gst_pad_set_query_function(self->srcpad, GST_DEBUG_FUNCPTR(gst_nvds3dmixer_pad_query));
    gst_pad_set_active(self->srcpad, TRUE);
    gst_element_add_pad(GST_ELEMENT(self), self->srcpad);
}
