/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Config-driven DeepStream-compatible app (packet #208).
 *
 * test5-shaped graph using OUR gst factories (not NVIDIA CUDA deepstream-app):
 *   source → nvstreammux → nvinfer → nvtracker → nvmultistreamtiler →
 *   nvdsosd → fakesink
 *
 * YAML via frozen NvDsYamlParser. Source is file:// (nvurisrcbin) or a
 * generated videotestsrc clip when uri/location is omitted.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "mainstream_app.h"

#include "gstnvdsmeta.h"
#include "nvds_yml_parser.h"

#include <gst/gst.h>

#include <stdio.h>
#include <string.h>

#define DEFAULT_NUM_BUFFERS 8
#define DEFAULT_WAIT_NS (60 * GST_SECOND)

typedef struct {
    GstElement *pipeline;
    GstElement *src;
    GstElement *caps;
    GstElement *mux;
    GstElement *pgie;
    GstElement *tracker;
    GstElement *tiler;
    GstElement *osd;
    GstElement *sink;
    MainstreamAppStats *stats;
    guint mux_index;
    gboolean uri_src;
} AppPipe;

static GstElement *make_el(const char *factory, const char *name)
{
    GstElement *e = gst_element_factory_make(factory, name);
    if (!e)
        fprintf(stderr, "factory_make failed: %s\n", factory);
    return e;
}

static gchar *first_source_uri(gchar *cfg)
{
    GList *list = NULL;
    gchar *uri = NULL;
    GstElement *tmp;

    if (nvds_parse_source_list(&list, cfg, "source-list") == NVDS_YAML_PARSER_SUCCESS && list &&
        list->data) {
        uri = g_strdup((const char *)list->data);
        g_list_free_full(list, g_free);
        return uri;
    }
    if (list)
        g_list_free_full(list, g_free);

    tmp = gst_element_factory_make("nvurisrcbin", NULL);
    if (tmp) {
        if (nvds_parse_uridecodebin(tmp, cfg, "source") == NVDS_YAML_PARSER_SUCCESS)
            g_object_get(tmp, "uri", &uri, NULL);
        gst_object_unref(tmp);
        if (uri && uri[0])
            return uri;
        g_free(uri);
        uri = NULL;
    }

    tmp = gst_element_factory_make("filesrc", NULL);
    if (tmp) {
        gchar *loc = NULL;
        if (nvds_parse_file_source(tmp, cfg, "source") == NVDS_YAML_PARSER_SUCCESS)
            g_object_get(tmp, "location", &loc, NULL);
        gst_object_unref(tmp);
        if (loc && loc[0]) {
            if (g_str_has_prefix(loc, "file:") || strstr(loc, "://"))
                uri = loc;
            else {
                uri = g_strdup_printf("file://%s", loc);
                g_free(loc);
            }
            return uri;
        }
        g_free(loc);
    }
    return NULL;
}

static gboolean is_generated_uri(const char *uri)
{
    return !uri || !uri[0] || strcmp(uri, "videotest") == 0 || strcmp(uri, "generated") == 0;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean want_group(gchar *cfg, const char *group)
{
    /* Missing group → keep the test5-shaped element. enable: 0 → omit. */
    GstElement *id = gst_element_factory_make("identity", NULL);
    NvDsYamlParserStatus st;
    if (!id)
        return TRUE;
    st = nvds_parse_streammux(id, cfg, group);
    gst_object_unref(id);
    return st != NVDS_YAML_PARSER_DISABLED;
}

static gboolean link_to_mux(GstPad *srcpad, GstElement *mux, guint index)
{
    gchar *name;
    GstPad *sink;
    GstPadLinkReturn lr;

    if (!srcpad || !mux)
        return FALSE;
    name = g_strdup_printf("sink_%u", index);
    sink = gst_element_request_pad_simple(mux, name);
    g_free(name);
    if (!sink)
        return FALSE;
    lr = gst_pad_link(srcpad, sink);
    gst_object_unref(sink);
    return GST_PAD_LINK_SUCCESSFUL(lr);
}

static void on_pad_added(GstElement *src, GstPad *pad, gpointer user)
{
    AppPipe *ap = user;
    gchar *name;
    (void)src;
    if (!GST_PAD_IS_SRC(pad))
        return;
    name = gst_pad_get_name(pad);
    if (name && !(g_str_has_prefix(name, "vsrc") || g_str_has_prefix(name, "src"))) {
        g_free(name);
        return;
    }
    g_free(name);
    if (GST_PAD_IS_LINKED(pad))
        return;
    if (!link_to_mux(pad, ap->mux, ap->mux_index))
        fprintf(stderr, "nvurisrcbin pad link to mux failed\n");
    else
        ap->mux_index++;
}

static GstPadProbeReturn on_sink_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MainstreamAppStats *st = user;
    GstBuffer *buf;
    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf || !st)
        return GST_PAD_PROBE_OK;
    st->buffers++;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn on_meta_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MainstreamAppStats *st = user;
    GstBuffer *buf;
    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buf && st && gst_buffer_get_nvds_batch_meta(buf))
        st->batch_meta++;
    return GST_PAD_PROBE_OK;
}

static gboolean add_probe(GstElement *el, const char *pad_name, GstPadProbeCallback cb,
                          gpointer user)
{
    GstPad *pad;
    if (!el)
        return FALSE;
    pad = gst_element_get_static_pad(el, pad_name);
    if (!pad)
        return FALSE;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, cb, user, NULL);
    gst_object_unref(pad);
    return TRUE;
}

static gboolean chain_link(GstElement *a, GstElement *b)
{
    if (!a)
        return TRUE;
    if (!b)
        return FALSE;
    if (!gst_element_link(a, b)) {
        fprintf(stderr, "link %s → %s failed\n", GST_OBJECT_NAME(a), GST_OBJECT_NAME(b));
        return FALSE;
    }
    return TRUE;
}

static int run_bus(GstElement *pipe, MainstreamAppStats *st)
{
    GstBus *bus;
    GstMessage *msg;
    int rc = 1;

    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, DEFAULT_WAIT_NS, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (!msg) {
        fprintf(stderr, "timeout waiting for EOS\n");
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &err, &dbg);
        fprintf(stderr, "ERROR from %s: %s %s\n", GST_OBJECT_NAME(msg->src),
                err ? err->message : "?", dbg ? dbg : "");
        g_clear_error(&err);
        g_free(dbg);
    }
    else {
        if (st)
            st->eos = TRUE;
        printf("mainstream-app: EOS\n");
        rc = 0;
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    return rc;
}

static void apply_or_warn(NvDsYamlParserStatus st, const char *what)
{
    if (st == NVDS_YAML_PARSER_ERROR)
        fprintf(stderr, "yaml parse %s: no group or error (defaults)\n", what);
}

int mainstream_app_run(const char *cfg_file_path, MainstreamAppStats *stats)
{
    AppPipe ap;
    MainstreamAppStats local;
    gchar *cfg;
    gchar *uri;
    GstStateChangeReturn sr;
    int rc = 1;
    guint w = 0, h = 0, bs = 0;
    GstElement *head;
    GstElement *tail;

    memset(&ap, 0, sizeof ap);
    memset(&local, 0, sizeof local);
    if (!stats)
        stats = &local;
    else
        memset(stats, 0, sizeof *stats);
    ap.stats = stats;

    if (!cfg_file_path || !cfg_file_path[0]) {
        fprintf(stderr, "usage: deepstream-app -c <config.yml>\n");
        return 1;
    }
    if (!gst_is_initialized())
        gst_init(NULL, NULL);

    cfg = g_strdup(cfg_file_path);
    uri = first_source_uri(cfg);

    ap.pipeline = gst_pipeline_new("deepstream-app");
    ap.mux = make_el("nvstreammux", "mux");
    ap.pgie = make_el("nvinfer", "pgie");
    ap.sink = make_el("fakesink", "sink");
    if (!ap.pipeline || !ap.mux || !ap.pgie || !ap.sink)
        goto done;

    apply_or_warn(nvds_parse_streammux(ap.mux, cfg, "streammux"), "streammux");
    apply_or_warn(nvds_parse_gie(ap.pgie, cfg, "primary-gie"), "primary-gie");

    g_object_get(ap.mux, "width", &w, "height", &h, "batch-size", &bs, NULL);
    if (bs == 0)
        g_object_set(ap.mux, "batch-size", 1, NULL);
    if (w == 0)
        w = 320;
    if (h == 0)
        h = 240;

    if (want_group(cfg, "tracker") && have_factory("nvtracker")) {
        ap.tracker = make_el("nvtracker", "tracker");
        if (ap.tracker)
            apply_or_warn(nvds_parse_tracker(ap.tracker, cfg, "tracker"), "tracker");
    }
    if (want_group(cfg, "tiled-display") && have_factory("nvmultistreamtiler")) {
        ap.tiler = make_el("nvmultistreamtiler", "tiler");
        if (ap.tiler) {
            NvDsYamlParserStatus st = nvds_parse_tiler(ap.tiler, cfg, "tiled-display");
            if (st == NVDS_YAML_PARSER_ERROR)
                st = nvds_parse_tiler(ap.tiler, cfg, "tiler");
            apply_or_warn(st, "tiler");
        }
    }
    if (want_group(cfg, "osd") && have_factory("nvdsosd")) {
        ap.osd = make_el("nvdsosd", "osd");
        if (ap.osd)
            apply_or_warn(nvds_parse_osd(ap.osd, cfg, "osd"), "osd");
    }

    if (nvds_parse_fake_sink(ap.sink, cfg, "sink0") == NVDS_YAML_PARSER_ERROR)
        nvds_parse_fake_sink(ap.sink, cfg, "sink");
    g_object_set(ap.sink, "async", FALSE, NULL);

    if (is_generated_uri(uri)) {
        gchar *caps_s;
        GstCaps *caps;
        ap.src = make_el("videotestsrc", "src");
        ap.caps = make_el("capsfilter", "src_caps");
        if (!ap.src || !ap.caps)
            goto done;
        g_object_set(ap.src, "num-buffers", DEFAULT_NUM_BUFFERS, "pattern", 18, "is-live", FALSE,
                     NULL);
        caps_s = g_strdup_printf("video/x-raw,format=NV12,width=%u,height=%u,framerate=30/1", w, h);
        caps = gst_caps_from_string(caps_s);
        g_object_set(ap.caps, "caps", caps, NULL);
        gst_caps_unref(caps);
        g_free(caps_s);
        ap.uri_src = FALSE;
    }
    else {
        ap.src = make_el("nvurisrcbin", "src");
        if (!ap.src)
            goto done;
        g_object_set(ap.src, "uri", uri, "disable-audio", TRUE, NULL);
        nvds_parse_uridecodebin(ap.src, cfg, "source");
        g_object_set(ap.src, "uri", uri, NULL);
        ap.uri_src = TRUE;
    }

    gst_bin_add_many(GST_BIN(ap.pipeline), ap.src, ap.mux, ap.pgie, ap.sink, NULL);
    if (ap.caps)
        gst_bin_add(GST_BIN(ap.pipeline), ap.caps);
    if (ap.tracker)
        gst_bin_add(GST_BIN(ap.pipeline), ap.tracker);
    if (ap.tiler)
        gst_bin_add(GST_BIN(ap.pipeline), ap.tiler);
    if (ap.osd)
        gst_bin_add(GST_BIN(ap.pipeline), ap.osd);

    if (ap.uri_src) {
        g_signal_connect(ap.src, "pad-added", G_CALLBACK(on_pad_added), &ap);
    }
    else {
        GstPad *srcpad;
        if (!gst_element_link(ap.src, ap.caps)) {
            fprintf(stderr, "link videotestsrc → caps failed\n");
            goto done;
        }
        srcpad = gst_element_get_static_pad(ap.caps, "src");
        if (!link_to_mux(srcpad, ap.mux, 0)) {
            fprintf(stderr, "link caps → mux.sink_0 failed\n");
            if (srcpad)
                gst_object_unref(srcpad);
            goto done;
        }
        if (srcpad)
            gst_object_unref(srcpad);
        ap.mux_index = 1;
    }

    head = ap.mux;
    if (!chain_link(head, ap.pgie))
        goto done;
    tail = ap.pgie;
    if (ap.tracker) {
        if (!chain_link(tail, ap.tracker))
            goto done;
        tail = ap.tracker;
    }
    if (ap.tiler) {
        if (!chain_link(tail, ap.tiler))
            goto done;
        tail = ap.tiler;
    }
    if (ap.osd) {
        if (!chain_link(tail, ap.osd))
            goto done;
        tail = ap.osd;
    }
    if (!chain_link(tail, ap.sink))
        goto done;

    add_probe(ap.pgie, "src", on_meta_buffer, stats);
    add_probe(ap.sink, "sink", on_sink_buffer, stats);

    printf("mainstream-app: PLAYING (%s)\n", ap.uri_src ? uri : "videotestsrc");
    sr = gst_element_set_state(ap.pipeline, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "PLAYING failed\n");
        goto done;
    }
    rc = run_bus(ap.pipeline, stats);
    gst_element_set_state(ap.pipeline, GST_STATE_NULL);

    if (rc == 0 && (stats->buffers < 1 || stats->batch_meta < 1)) {
        fprintf(stderr, "graph finished without buffers=%u batch-meta=%u\n", stats->buffers,
                stats->batch_meta);
        rc = 1;
    }
    else if (rc == 0) {
        printf("mainstream-app: buffers=%u batch-meta=%u\n", stats->buffers, stats->batch_meta);
    }

done:
    g_free(uri);
    g_free(cfg);
    if (ap.pipeline)
        gst_object_unref(ap.pipeline);
    return rc;
}
