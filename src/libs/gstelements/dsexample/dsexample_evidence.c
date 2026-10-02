/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Same-frame sink/source RGBA capture for the unmodified OpenCV sample.
 * Installed only when MAINSTREAM_644_EVIDENCE is a file path. The probes are
 * the element's own pads: the sink probe copies pixels before transform_ip,
 * the source probe copies the same GstBuffer after it.
 */
#include "dsexample_blur.h"

#include "gstnvdsmeta.h"

#include <gst/gst.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    GstElement *element;
    gchar *path;
    GstPad *sink;
    GstPad *src;
    gulong sink_id;
    gulong src_id;
    guint64 cookie;
    GstClockTime pts;
    guint64 frame_num;
    guint source_id;
    int batch_index;
    int width;
    int height;
    guint8 *pre;
    guint8 *post;
    gchar *boxes_json;
    int frame_boxes;
    int detected_boxes;
    int frames;
    gboolean have_pre;
    gboolean have_post;
    gboolean same_buffer;
    gboolean eos;
    gboolean wrote;
} Ev;

static void append_json_str(GString *o, const char *s)
{
    g_string_append_c(o, '"');
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            g_string_append_c(o, '\\');
            g_string_append_c(o, (gchar)c);
        }
        else if (c < 0x20)
            g_string_append_printf(o, "\\u%04x", c);
        else
            g_string_append_c(o, (gchar)c);
    }
    g_string_append_c(o, '"');
}

static gchar *sha256_bytes(const guint8 *p, gsize n)
{
    if (!p)
        return g_strdup("");
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, p, n);
}

static gchar *sha256_file(const char *path)
{
    gchar *buf = NULL;
    gsize n = 0;
    gchar *sum;
    if (!path || !g_file_get_contents(path, &buf, &n, NULL))
        return g_strdup("");
    sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)buf, n);
    g_free(buf);
    return sum;
}

static const char *env_hex(const char *name)
{
    const char *v = g_getenv(name);
    return v ? v : "";
}

static gchar *memory_type_from_caps(const GstCaps *caps)
{
    GstCapsFeatures *f;
    if (!caps || gst_caps_is_empty(caps))
        return g_strdup("unknown");
    f = gst_caps_get_features(caps, 0);
    if (f && gst_caps_features_contains(f, "memory:NVMM"))
        return g_strdup("NVMM");
    if (f && gst_caps_features_contains(f, "memory:VAMemory"))
        return g_strdup("VAMemory");
    if (f && gst_caps_features_contains(f, "memory:DMABuf"))
        return g_strdup("DMABuf");
    return g_strdup("system");
}

static gchar *plugin_path(GstElement *element)
{
    GstElementFactory *factory;
    GstPlugin *plugin;
    const gchar *path;
    factory = gst_element_get_factory(element);
    if (!factory)
        return g_strdup("");
    plugin = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory));
    if (!plugin)
        return g_strdup("");
    path = gst_plugin_get_filename(plugin);
    gst_object_unref(plugin);
    return g_strdup(path ? path : "");
}

static void collect_boxes(Ev *ev, GstBuffer *buf)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *fl;
    GString *js = g_string_new("[");
    int n = 0;
    int batch_index = 0;
    guint64 frame_num = 0;
    guint source_id = 0;
    gboolean have = FALSE;
    if (!batch) {
        g_string_append_c(js, ']');
        ev->boxes_json = g_string_free(js, FALSE);
        return;
    }
    for (fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        NvDsMetaList *ol;
        if (!frame)
            continue;
        for (ol = frame->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            if (!obj)
                continue;
            if (!have) {
                have = TRUE;
                batch_index = frame->batch_id > 0 ? (int)frame->batch_id : 0;
                frame_num = frame->frame_num;
                source_id = frame->source_id;
            }
            if (n)
                g_string_append_c(js, ',');
            g_string_append_printf(js,
                                   "{\"class_id\":%d,\"confidence\":%.6f,\"left\":%.4f,"
                                   "\"top\":%.4f,\"width\":%.4f,\"height\":%.4f}",
                                   obj->class_id, obj->confidence, obj->rect_params.left,
                                   obj->rect_params.top, obj->rect_params.width,
                                   obj->rect_params.height);
            n++;
        }
    }
    g_string_append_c(js, ']');
    ev->frame_boxes = n;
    ev->batch_index = batch_index;
    ev->frame_num = frame_num;
    ev->source_id = source_id;
    g_free(ev->boxes_json);
    ev->boxes_json = g_string_free(js, FALSE);
}

static int count_boxes(GstBuffer *buf)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *fl;
    int n = 0;
    if (!batch)
        return 0;
    for (fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)fl->data;
        NvDsMetaList *ol;
        if (!frame)
            continue;
        for (ol = frame->obj_meta_list; ol; ol = ol->next) {
            if (ol->data)
                n++;
        }
    }
    return n;
}

static void write_evidence(Ev *ev)
{
    GString *js;
    gchar *plugin, *plugin_sha, *caps, *memory, *pre_sha, *post_sha;
    gboolean blur = FALSE, full = TRUE;
    gchar *pre_path, *post_path;
    gsize nbytes;
    if (!ev || ev->wrote || !ev->path)
        return;
    g_object_get(ev->element, "blur-objects", &blur, "full-frame", &full, NULL);
    plugin = plugin_path(ev->element);
    plugin_sha = sha256_file(plugin);
    {
        GstCaps *c = ev->sink ? gst_pad_get_current_caps(ev->sink) : NULL;
        caps = c ? gst_caps_to_string(c) : g_strdup("");
        memory = memory_type_from_caps(c);
        if (c)
            gst_caps_unref(c);
    }
    nbytes = (ev->width > 0 && ev->height > 0) ? (gsize)ev->width * (gsize)ev->height * 4 : 0;
    pre_sha = sha256_bytes(ev->pre, nbytes);
    post_sha = sha256_bytes(ev->post, nbytes);
    pre_path = g_strdup_printf("%s.pre", ev->path);
    post_path = g_strdup_printf("%s.post", ev->path);
    if (ev->pre && nbytes)
        g_file_set_contents(pre_path, (const gchar *)ev->pre, nbytes, NULL);
    if (ev->post && nbytes)
        g_file_set_contents(post_path, (const gchar *)ev->post, nbytes, NULL);
    js = g_string_new("{");
    g_string_append(js, "\"pixel_probe\":\"pre-and-post-dsexample-rgba\"");
    g_string_append_printf(js, ",\"same_buffer\":%s", ev->same_buffer ? "true" : "false");
    g_string_append_printf(js, ",\"pts\":%" G_GUINT64_FORMAT, (guint64)ev->pts);
    g_string_append_printf(js, ",\"buffer_cookie\":\"%p\"", (void *)(uintptr_t)ev->cookie);
    g_string_append_printf(js, ",\"frame_num\":%" G_GUINT64_FORMAT, ev->frame_num);
    g_string_append_printf(js, ",\"source_id\":%u", ev->source_id);
    g_string_append_printf(js, ",\"width\":%d,\"height\":%d", ev->width, ev->height);
    g_string_append(js, ",\"pixel_channel_scale\":255");
    g_string_append(js, ",\"caps\":");
    append_json_str(js, caps);
    g_string_append(js, ",\"memory_type\":");
    append_json_str(js, memory);
    g_string_append_printf(js, ",\"opencv_enabled\":%s",
                           dsexample_opencv_enabled() ? "true" : "false");
    g_string_append_printf(js, ",\"blur_objects\":%s", blur ? "true" : "false");
    g_string_append_printf(js, ",\"full_frame\":%s", full ? "true" : "false");
    g_string_append(js, ",\"plugin\":");
    append_json_str(js, plugin);
    g_string_append(js, ",\"plugin_sha256\":");
    append_json_str(js, plugin_sha);
    g_string_append_printf(js, ",\"frames\":%d,\"detected_boxes\":%d", ev->frames, ev->detected_boxes);
    g_string_append_printf(js, ",\"eos\":%s", ev->eos ? "true" : "false");
    g_string_append(js, ",\"boxes\":");
    g_string_append(js, ev->boxes_json ? ev->boxes_json : "[]");
    g_string_append(js, ",\"pre_sha256\":");
    append_json_str(js, pre_sha);
    g_string_append(js, ",\"post_sha256\":");
    append_json_str(js, post_sha);
    g_string_append(js, ",\"model_sha256\":");
    append_json_str(js, env_hex("MAINSTREAM_644_MODEL_SHA256"));
    g_string_append(js, ",\"media_sha256\":");
    append_json_str(js, env_hex("MAINSTREAM_644_MEDIA_SHA256"));
    g_string_append(js, ",\"app_sha256\":");
    append_json_str(js, env_hex("MAINSTREAM_644_APP_SHA256"));
    g_string_append(js, ",\"config_sha256\":");
    append_json_str(js, env_hex("MAINSTREAM_644_CONFIG_SHA256"));
    g_string_append(js, "}\n");
    g_file_set_contents(ev->path, js->str, js->len, NULL);
    g_string_free(js, TRUE);
    g_free(pre_path);
    g_free(post_path);
    g_free(pre_sha);
    g_free(post_sha);
    g_free(plugin);
    g_free(plugin_sha);
    g_free(caps);
    g_free(memory);
    ev->wrote = TRUE;
}

static GstPadProbeReturn sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Ev *ev = user;
    GstBuffer *buf;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS && !ev->have_pre)
            ev->eos = TRUE;
        return GST_PAD_PROBE_OK;
    }
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) || ev->have_pre)
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    collect_boxes(ev, buf);
    if (ev->frame_boxes <= 0) {
        g_free(ev->boxes_json);
        ev->boxes_json = NULL;
        return GST_PAD_PROBE_OK;
    }
    {
        GstCaps *caps = gst_pad_get_current_caps(ev->sink);
        guint8 *data = NULL;
        int w = 0, h = 0;
        gboolean ok = dsexample_copy_rgba(buf, caps, ev->batch_index, &data, &w, &h);
        if (caps)
            gst_caps_unref(caps);
        if (!ok) {
            g_free(data);
            return GST_PAD_PROBE_OK;
        }
        ev->pre = data;
        ev->width = w;
        ev->height = h;
        ev->cookie = (guint64)(uintptr_t)buf;
        ev->pts = GST_BUFFER_PTS(buf);
        ev->have_pre = TRUE;
        ev->same_buffer = TRUE;
    }
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Ev *ev = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
            ev->eos = TRUE;
            write_evidence(ev);
        }
        return GST_PAD_PROBE_OK;
    }
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        if (!buf)
            return GST_PAD_PROBE_OK;
        ev->frames++;
        ev->detected_boxes += count_boxes(buf);
        if (!ev->have_pre || ev->have_post)
            return GST_PAD_PROBE_OK;
        if ((guint64)(uintptr_t)buf != ev->cookie || GST_BUFFER_PTS(buf) != ev->pts) {
            ev->same_buffer = FALSE;
            return GST_PAD_PROBE_OK;
        }
        {
            GstCaps *caps = gst_pad_get_current_caps(ev->src);
            guint8 *data = NULL;
            int w = 0, h = 0;
            gboolean ok = dsexample_copy_rgba(buf, caps, ev->batch_index, &data, &w, &h);
            if (caps)
                gst_caps_unref(caps);
            if (!ok || w != ev->width || h != ev->height) {
                g_free(data);
                ev->same_buffer = FALSE;
                return GST_PAD_PROBE_OK;
            }
            ev->post = data;
            ev->have_post = TRUE;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void ev_free(gpointer p)
{
    Ev *ev = p;
    if (!ev)
        return;
    if (!ev->wrote && ev->have_post)
        write_evidence(ev);
    if (ev->sink && ev->sink_id)
        gst_pad_remove_probe(ev->sink, ev->sink_id);
    if (ev->src && ev->src_id)
        gst_pad_remove_probe(ev->src, ev->src_id);
    gst_clear_object(&ev->sink);
    gst_clear_object(&ev->src);
    g_free(ev->path);
    g_free(ev->pre);
    g_free(ev->post);
    g_free(ev->boxes_json);
    g_free(ev);
}

void dsexample_evidence_attach(GstElement *element)
{
    const char *path = g_getenv("MAINSTREAM_644_EVIDENCE");
    Ev *ev;
    if (!element || !path || !path[0])
        return;
    dsexample_evidence_detach(element);
    ev = g_new0(Ev, 1);
    ev->element = element;
    ev->path = g_strdup(path);
    ev->pts = GST_CLOCK_TIME_NONE;
    ev->sink = gst_element_get_static_pad(element, "sink");
    ev->src = gst_element_get_static_pad(element, "src");
    if (!ev->sink || !ev->src) {
        ev_free(ev);
        return;
    }
    ev->sink_id = gst_pad_add_probe(ev->sink,
                                    GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                    sink_probe, ev, NULL);
    ev->src_id = gst_pad_add_probe(ev->src,
                                   GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                   src_probe, ev, NULL);
    g_object_set_data_full(G_OBJECT(element), "dsexample-644", ev, ev_free);
}

void dsexample_evidence_detach(GstElement *element)
{
    if (!element)
        return;
    g_object_set_data(G_OBJECT(element), "dsexample-644", NULL);
}
