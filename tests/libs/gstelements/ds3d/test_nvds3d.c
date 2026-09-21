/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvds3dfilter / nvds3dbridge / nvds3dmixer (#189).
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
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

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
        p = gst_element_get_static_pad(e, "sink");
        CHECK(p != NULL, "sink pad");
        if (p)
            gst_object_unref(p);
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
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    CHECK(sink && src, "pads");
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
    run_filter("nvds3dmixer", NULL, NULL, k_in, "ds3d-mixer");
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
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds3d: all checks passed\n");
    return 0;
}
