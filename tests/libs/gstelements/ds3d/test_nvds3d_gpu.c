/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvds3dfilter (#189). YAML mem_type=gpu must take the HIP
 * scale kernel (hits > 0). SKIP without HIP. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "ds3d_hip.h"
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

static void test_hip_scale(void)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    GstCaps *caps;
    GstSegment seg;
    RecvCtx ctx;
    GstBuffer *in, *out;
    char path[512];
    guint64 hits0, hits1;

    snprintf(path, sizeof path, "%s/config_hip.yml", DS3D_FIXTURE_DIR);
    e = gst_element_factory_make("nvds3dfilter", NULL);
    CHECK(e != NULL, "factory nvds3dfilter");
    if (!e)
        return;
    g_object_set(e, "config-file", path, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(recv, &ctx);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(recv, TRUE);
    push = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(push, TRUE);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    caps = gst_caps_new_empty_simple("ds3d/datamap");
    gst_segment_init(&seg, GST_FORMAT_TIME);
    CHECK(gst_pad_push_event(push, gst_event_new_stream_start("ds3d-hip")), "stream-start");
    CHECK(gst_pad_push_event(push, gst_event_new_caps(gst_caps_ref(caps))), "caps");
    CHECK(gst_pad_push_event(push, gst_event_new_segment(&seg)), "segment");
    in = gst_buffer_new_allocate(NULL, (gsize)NPOINTS * 3u * sizeof(float), NULL);
    CHECK(in != NULL, "alloc");
    if (in) {
        GstMapInfo map;
        if (gst_buffer_map(in, &map, GST_MAP_WRITE)) {
            memcpy(map.data, k_in, (gsize)NPOINTS * 3u * sizeof(float));
            gst_buffer_unmap(in, &map);
        }
    }
    hits0 = gst_nvds3d_hip_hits();
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "got output");
    hits1 = gst_nvds3d_hip_hits();
    if (out) {
        CHECK(xyz_close(out, k_scaled), "HIP scaled xyz");
        gst_buffer_unref(out);
    }
    CHECK(hits1 > hits0, "HIP kernel ran");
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nvds3d_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvds3d_register(NULL), "register");
    test_hip_scale();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds3d_gpu: all checks passed\n");
    return 0;
}
