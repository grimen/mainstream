/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds3dfilter / nvds3dbridge / nvds3dmixer.
 *
 * Derived BEFORE implementation from:
 *   includes/ds3d/gst/nvds3d_pipeline_context.h
 *     kDs3dFilterPluginName = "nvds3dfilter"
 *     kDs3dBridgePluginName = "nvds3dbridge"
 *     kDs3dMixerPluginName  = "nvds3dmixer"
 *   DS 9.1 Gst-nvds3dfilter/bridge/mixer docs: GObject keys are only
 *     config-file and config-content; sink/src caps ds3d/datamap
 *   includes/ds3d/common/idatatype.h FrameType::kPointXYZ (XYZ float)
 *   Packet gate: dummy XYZ cloud, CPU identity/passthrough + scale;
 *     no RealSense/lidar hardware; custom_lib_path is not required.
 *   Nvds3dmixer is not the filter. Request sinks are
 *     sink_%u (caps ds3d/datamap, not NVMM). force_sync waits until
 *     every requested sink has a buffer, then the src buffer is the
 *     XYZ floats in sink-index order, scaled when YAML says so.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

#include "ds3d_cfg.h"
#include "gstnvds3dfilter.h"

#ifndef DS3D_FIXTURE_DIR
#define DS3D_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define NPOINTS 4

static const float k_in[NPOINTS * 3] = {1.f, 0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 0.f, 3.f, 4.f, 5.f, 6.f};
static const float k_scaled[NPOINTS * 3] = {2.f, 0.f, 0.f, 0.f, 4.f,  0.f,
                                            0.f, 0.f, 6.f, 8.f, 10.f, 12.f};

typedef struct {
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *pc_caps(void)
{
    return gst_caps_new_empty_simple("ds3d/datamap");
}

static gboolean push_preamble(GstPad *src, GstCaps *caps, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start(sid)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *make_xyz(const float *src)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)NPOINTS * 3u * sizeof(float), NULL);
    GstMapInfo map;
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    memcpy(map.data, src, (gsize)NPOINTS * 3u * sizeof(float));
    gst_buffer_unmap(buf, &map);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static int xyz_close(GstBuffer *buf, const float *expect)
{
    GstMapInfo map;
    const float *p;
    size_t i;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ))
        return 0;
    if (map.size != (gsize)NPOINTS * 3u * sizeof(float)) {
        gst_buffer_unmap(buf, &map);
        return 0;
    }
    p = (const float *)map.data;
    for (i = 0; i < (size_t)NPOINTS * 3u; i++) {
        float d = p[i] - expect[i];
        if (d < 0.f)
            d = -d;
        if (d > 1e-5f) {
            gst_buffer_unmap(buf, &map);
            return 0;
        }
    }
    gst_buffer_unmap(buf, &map);
    return 1;
}

static GstElement *make_named(const char *factory)
{
    GstElement *e = gst_element_factory_make(factory, NULL);
    CHECK(e != NULL, factory);
    return e;
}

static void test_factories(void)
{
    static const char *names[] = {"nvds3dfilter", "nvds3dbridge", "nvds3dmixer"};
    int i;
    for (i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GstElement *e = make_named(names[i]);
        GstElementFactory *f = gst_element_factory_find(names[i]);
        GstPad *p;
        CHECK(f != NULL, "factory_find");
        if (f) {
            CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
                  "rank PRIMARY");
            gst_object_unref(f);
        }
        if (!e)
            continue;
        /* Mixer sinks are requested (sink_%u), not a static "sink". */
        if (strcmp(names[i], "nvds3dmixer") != 0) {
            p = gst_element_get_static_pad(e, "sink");
            CHECK(p != NULL, "sink pad");
            if (p)
                gst_object_unref(p);
        }
        p = gst_element_get_static_pad(e, "src");
        CHECK(p != NULL, "src pad");
        if (p)
            gst_object_unref(p);
        gst_object_unref(e);
    }
}

static void test_properties(void)
{
    GstElement *e = make_named("nvds3dfilter");
    gchar *file = (gchar *)"x", *content = (gchar *)"x";
    if (!e)
        return;
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "config-file") != NULL,
          "config-file");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "config-content") != NULL,
          "config-content");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "scale") == NULL,
          "no invented GObject key scale");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "custom-lib-path") == NULL,
          "no invented GObject key custom-lib-path");
    g_object_get(e, "config-file", &file, "config-content", &content, NULL);
    CHECK(file == NULL || file[0] == 0, "config-file default empty");
    CHECK(content == NULL || content[0] == 0, "config-content default empty");
    g_free(file);
    g_free(content);
    gst_object_unref(e);
}

static void test_caps_datamap(void)
{
    GstElement *e = make_named("nvds3dfilter");
    GstPad *sink;
    GstCaps *sc;
    gchar *s;
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    CHECK(sink != NULL, "sink");
    sc = gst_pad_query_caps(sink, NULL);
    s = gst_caps_to_string(sc);
    CHECK(s && strstr(s, "ds3d/datamap"), "sink ds3d/datamap");
    g_free(s);
    gst_caps_unref(sc);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static GstPad *request_sink(GstElement *e, const char *name)
{
    GstPadTemplate *templ;

    templ = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), "sink_%u");
    if (!templ)
        return NULL;
    return gst_element_request_pad(e, templ, name, NULL);
}

static void run_filter(const char *factory, const char *cfg_file, const char *cfg_content,
                       const float *expect, const char *sid)
{
    GstElement *e = make_named(factory);
    GstPad *sink, *src, *push, *recv;
    GstCaps *caps;
    RecvCtx ctx;
    GstBuffer *in, *out;
    if (!e)
        return;
    if (cfg_file)
        g_object_set(e, "config-file", cfg_file, NULL);
    if (cfg_content)
        g_object_set(e, "config-content", cfg_content, NULL);
    if (strcmp(factory, "nvds3dmixer") == 0)
        sink = request_sink(e, "sink_0");
    else
        sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    CHECK(sink && src, "pads");
    if (!sink || !src) {
        if (sink)
            gst_object_unref(sink);
        if (src)
            gst_object_unref(src);
        gst_object_unref(e);
        return;
    }
    ctx.q = g_async_queue_new();
    recv = make_recv_pad(&ctx);
    push = make_push_pad();
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    caps = pc_caps();
    CHECK(push_preamble(push, caps, sid), "preamble");
    in = make_xyz(k_in);
    CHECK(in != NULL, "alloc xyz");
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push xyz");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "got output");
    if (out) {
        CHECK(gst_buffer_get_size(out) == (gsize)NPOINTS * 3u * sizeof(float), "N points out");
        CHECK(xyz_close(out, expect), "xyz values");
        gst_buffer_unref(out);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(e);
}

static void test_default_identity(void)
{
    run_filter("nvds3dfilter", NULL, NULL, k_in, "ds3d-id");
}

static void test_yaml_identity_file(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_identity.yml", DS3D_FIXTURE_DIR);
    run_filter("nvds3dfilter", path, NULL, k_in, "ds3d-id-file");
}

static void test_yaml_scale_file(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_scale.yml", DS3D_FIXTURE_DIR);
    run_filter("nvds3dfilter", path, NULL, k_scaled, "ds3d-scale-file");
}

static void test_yaml_scale_content(void)
{
    static const char *yml = "name: dummy_pc_scale\n"
                             "type: ds3d::datafilter\n"
                             "in_caps: ds3d/datamap\n"
                             "out_caps: ds3d/datamap\n"
                             "config_body:\n"
                             "  transform: scale\n"
                             "  scale: 2.0\n";
    run_filter("nvds3dfilter", NULL, yml, k_scaled, "ds3d-scale-content");
}

static void test_unknown_keys_still_scale(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_unknown.yml", DS3D_FIXTURE_DIR);
    run_filter("nvds3dfilter", path, NULL, k_scaled, "ds3d-unknown");
}

static void test_bridge_passthrough(void)
{
    run_filter("nvds3dbridge", NULL, NULL, k_in, "ds3d-bridge");
}

static void test_mixer_passthrough(void)
{
    /* force_sync defaults false: one requested sink is pushed as-is. */
    run_filter("nvds3dmixer", NULL, NULL, k_in, "ds3d-mixer");
}

static GstBuffer *make_xyz_n(const float *src, guint npoints)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)npoints * 3u * sizeof(float), NULL);
    GstMapInfo map;
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    memcpy(map.data, src, (gsize)npoints * 3u * sizeof(float));
    gst_buffer_unmap(buf, &map);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static int xyz_close_n(GstBuffer *buf, const float *expect, guint npoints)
{
    GstMapInfo map;
    const float *p;
    size_t i, n;
    if (!buf || !gst_buffer_map(buf, &map, GST_MAP_READ))
        return 0;
    if (map.size != (gsize)npoints * 3u * sizeof(float)) {
        gst_buffer_unmap(buf, &map);
        return 0;
    }
    p = (const float *)map.data;
    n = (size_t)npoints * 3u;
    for (i = 0; i < n; i++) {
        float d = p[i] - expect[i];
        if (d < 0.f)
            d = -d;
        if (d > 1e-5f) {
            gst_buffer_unmap(buf, &map);
            return 0;
        }
    }
    gst_buffer_unmap(buf, &map);
    return 1;
}

/* Two request pads, force_sync. Push sink_1 before sink_0 so a mix that
 * follows arrival order cannot match the sink-index expectation. */
static void run_mixer_force_sync(const char *yml, const float *expect, const char *sid)
{
    static const float in0[4 * 3] = {1.f, 0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 0.f, 3.f, 4.f, 5.f, 6.f};
    static const float in1[2 * 3] = {7.f, 8.f, 9.f, 1.f, 1.f, 1.f};
    GstElement *e = make_named("nvds3dmixer");
    GstPad *s0 = NULL, *s1 = NULL, *src = NULL, *push0 = NULL, *push1 = NULL, *recv = NULL;
    GstPad *static_sink;
    GstCaps *caps = NULL, *pc = NULL;
    gchar *pad_name = NULL, *capstr = NULL;
    RecvCtx ctx = {NULL};
    GstBuffer *b0 = NULL, *b1 = NULL, *out = NULL, *extra = NULL;
    if (!e)
        return;
    CHECK(G_OBJECT_TYPE(e) != GST_TYPE_NVDS3DFILTER, "mixer is not the filter type");
    static_sink = gst_element_get_static_pad(e, "sink");
    CHECK(static_sink == NULL, "mixer has no static sink");
    if (static_sink)
        gst_object_unref(static_sink);
    g_object_set(e, "config-content", yml, NULL);
    s0 = request_sink(e, "sink_0");
    s1 = request_sink(e, "sink_1");
    CHECK(s0 != NULL, "gst_element_request_pad sink_0");
    CHECK(s1 != NULL, "gst_element_request_pad sink_1");
    src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "mixer src");
    if (!s0 || !s1 || !src)
        goto out;
    pad_name = gst_pad_get_name(s0);
    CHECK(pad_name && strcmp(pad_name, "sink_0") == 0, "pad name sink_0");
    g_free(pad_name);
    pad_name = gst_pad_get_name(s1);
    CHECK(pad_name && strcmp(pad_name, "sink_1") == 0, "pad name sink_1");
    g_free(pad_name);
    pad_name = NULL;
    pc = gst_pad_query_caps(s0, NULL);
    capstr = pc ? gst_caps_to_string(pc) : NULL;
    CHECK(capstr && strstr(capstr, "ds3d/datamap"), "request sink caps ds3d/datamap");
    CHECK(capstr && !strstr(capstr, "NVMM"), "request sink does not accept NVMM");
    ctx.q = g_async_queue_new();
    recv = make_recv_pad(&ctx);
    push0 = make_push_pad();
    push1 = make_push_pad();
    CHECK(gst_pad_link(push0, s0) == GST_PAD_LINK_OK, "link sink_0");
    CHECK(gst_pad_link(push1, s1) == GST_PAD_LINK_OK, "link sink_1");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    caps = pc_caps();
    CHECK(push_preamble(push1, caps, sid), "preamble sink_1");
    CHECK(push_preamble(push0, caps, sid), "preamble sink_0");
    b1 = make_xyz_n(in1, 2);
    CHECK(b1 != NULL, "alloc sink_1");
    if (b1)
        CHECK(gst_pad_push(push1, b1) == GST_FLOW_OK, "push sink_1");
    extra = g_async_queue_try_pop(ctx.q);
    CHECK(extra == NULL, "force_sync does not push before every sink");
    if (extra)
        gst_buffer_unref(extra);
    b0 = make_xyz_n(in0, 4);
    CHECK(b0 != NULL, "alloc sink_0");
    if (b0)
        CHECK(gst_pad_push(push0, b0) == GST_FLOW_OK, "push sink_0");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "mixed src buffer");
    if (out) {
        CHECK(gst_buffer_get_size(out) == 6u * 3u * sizeof(float), "6 points");
        CHECK(xyz_close_n(out, expect, 6), "concatenated xyz");
        gst_buffer_unref(out);
    }
    extra = g_async_queue_try_pop(ctx.q);
    CHECK(extra == NULL, "one mixed buffer");
    if (extra)
        gst_buffer_unref(extra);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push0, FALSE);
    gst_pad_set_active(push1, FALSE);
    gst_pad_set_active(recv, FALSE);
    g_async_queue_unref(ctx.q);
out:
    g_free(pad_name);
    g_free(capstr);
    if (pc)
        gst_caps_unref(pc);
    if (caps)
        gst_caps_unref(caps);
    if (push0)
        gst_object_unref(push0);
    if (push1)
        gst_object_unref(push1);
    if (recv)
        gst_object_unref(recv);
    if (s0)
        gst_object_unref(s0);
    if (s1)
        gst_object_unref(s1);
    if (src)
        gst_object_unref(src);
    gst_object_unref(e);
}

static void test_filter_bridge_single_sink(void)
{
    GstElement *filter = make_named("nvds3dfilter");
    GstElement *bridge = make_named("nvds3dbridge");
    GstPad *p;
    if (filter) {
        p = request_sink(filter, "sink_0");
        CHECK(p == NULL, "filter stays single-sink");
        if (p)
            gst_object_unref(p);
        gst_object_unref(filter);
    }
    if (bridge) {
        CHECK(G_OBJECT_TYPE(bridge) == GST_TYPE_NVDS3DFILTER, "bridge remains the filter");
        p = request_sink(bridge, "sink_0");
        CHECK(p == NULL, "bridge stays single-sink");
        if (p)
            gst_object_unref(p);
        gst_object_unref(bridge);
    }
}

static void test_mixer_force_sync_concat(void)
{
    static const char *yml = "name: mixer\n"
                             "type: ds3d::datamixer\n"
                             "in_caps: ds3d/datamap\n"
                             "out_caps: ds3d/datamap\n"
                             "config_body:\n"
                             "  force_sync: true\n";
    static const char *yml_scale = "name: mixer_scale\n"
                                   "type: ds3d::datamixer\n"
                                   "in_caps: ds3d/datamap\n"
                                   "out_caps: ds3d/datamap\n"
                                   "config_body:\n"
                                   "  force_sync: true\n"
                                   "  transform: scale\n"
                                   "  scale: 2.0\n";
    /* sink_0 (4 points) then sink_1 (2 points). Not built by concatenating. */
    static const float expect[6 * 3] = {1.f, 0.f, 0.f, 0.f, 2.f, 0.f, 0.f, 0.f, 3.f,
                                        4.f, 5.f, 6.f, 7.f, 8.f, 9.f, 1.f, 1.f, 1.f};
    static const float expect_scaled[6 * 3] = {2.f, 0.f,  0.f,  0.f,  4.f,  0.f,  0.f, 0.f, 6.f,
                                               8.f, 10.f, 12.f, 14.f, 16.f, 18.f, 2.f, 2.f, 2.f};
    run_mixer_force_sync(yml, expect, "ds3d-mix");
    run_mixer_force_sync(yml_scale, expect_scaled, "ds3d-mix-scale");
}

static void test_cfg_and_filter_edge_cases(void)
{
    GstNvDs3dCfg cfg;
    gst_nvds3d_cfg_init(NULL);
    CHECK(!gst_nvds3d_cfg_parse("scale: 2.0\n", NULL), "parse NULL out fails");
    CHECK(gst_nvds3d_cfg_parse(NULL, &cfg) && cfg.scale == 1.0f, "parse NULL yaml -> defaults");
    CHECK(gst_nvds3d_cfg_parse("", &cfg) && cfg.scale == 1.0f, "parse empty yaml -> defaults");
    CHECK(!gst_nvds3d_cfg_parse_file(NULL, &cfg), "parse_file NULL path fails");
    CHECK(!gst_nvds3d_cfg_parse_file("/no/such/ds3d-cfg.yml", &cfg), "parse_file missing fails");

    /* String booleans, quoted scalars, invalid numeric types, mem_type cpu. */
    static const char *y_yes = "name: custom\n"
                               "config_body:\n"
                               "  transform: [bad]\n"
                               "  scale: [bad]\n"
                               "  gpu_id: not-uint\n"
                               "  mem_type: cpu\n"
                               "  force_sync: \"yes\"\n"
                               "  onnx_file: 'model.onnx'  \n"
                               "  postprocess_score_thresh: bad_float\n";
    CHECK(gst_nvds3d_cfg_parse(y_yes, &cfg), "parse edge yaml with yes");
    CHECK(cfg.force_sync == TRUE, "string bool yes -> TRUE");
    CHECK(cfg.mem == GST_NVDS3D_MEM_CPU, "mem_type cpu -> CPU");
    CHECK(strcmp(cfg.onnx_file, "model.onnx") == 0, "quoted onnx_file stripped");

    static const char *y_no = "---\n"
                              "---\n"
                              "name: doc2\n"
                              "force_sync: \"no\"\n";
    CHECK(gst_nvds3d_cfg_parse(y_no, &cfg) && cfg.force_sync == FALSE,
          "multi-doc null + fallback doc with string bool no");

    static const char *y_maybe = "force_sync: \"maybe\"\n";
    CHECK(gst_nvds3d_cfg_parse(y_maybe, &cfg) && cfg.force_sync == FALSE,
          "invalid string bool keeps default");

    /* Malformed YAML: fails without onnx_file, succeeds when onnx_file scalar is present. */
    CHECK(!gst_nvds3d_cfg_parse("foo: [unclosed\n", &cfg), "malformed yaml without onnx fails");
    CHECK(gst_nvds3d_cfg_parse("foo: [unclosed\nonnx_file: fallback.onnx\n", &cfg) &&
              strcmp(cfg.onnx_file, "fallback.onnx") == 0,
          "malformed yaml with onnx_file recovers scalar");

    /* nvds3dfilter warns cleanly on missing config-file and invalid config-content. */
    GstElement *f = make_named("nvds3dfilter");
    CHECK(f != NULL, "make nvds3dfilter for bad cfg");
    if (f) {
        g_object_set(f, "config-file", "/no/such/ds3d-cfg.yml", "config-content",
                     "bad: [unclosed\n", NULL);
        gst_object_unref(f);
    }

    /* gst_nvds3d_lidar_infer NULL guard returns FALSE. */
    CHECK(!gst_nvds3d_lidar_infer(NULL, NULL), "lidar_infer NULL guard");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds3d_register(NULL), "register nvds3d");
    test_factories();
    test_properties();
    test_caps_datamap();
    test_default_identity();
    test_yaml_identity_file();
    test_yaml_scale_file();
    test_yaml_scale_content();
    test_unknown_keys_still_scale();
    test_bridge_passthrough();
    test_mixer_passthrough();
    test_filter_bridge_single_sink();
    test_mixer_force_sync_concat();
    test_cfg_and_filter_edge_cases();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds3d: all checks passed\n");
    return 0;
}
