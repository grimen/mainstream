/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU identity remap for nvdewarper.
 * HIP D2D when the input NvBufSurface is CUDA_DEVICE. Dummy host pixels are
 * zeros, so a GstVideoFrame-only remap cannot match the device fill. SKIP
 * without HIP / without CUDA_DEVICE Create. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 *
 * Documented sample: same identity contract as the host test — dst(8,4) on
 * 32x16 perspective-to-perspective equals the device marker at src(8,4).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dewarper_oracle.h"

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdewarper.h"
#include "dewarper_hip.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_dewarper_meta.h"

#ifndef DEWARPER_FIXTURE_DIR
#define DEWARPER_FIXTURE_DIR "."
#endif

#ifdef __HIP_PLATFORM_AMD__
#include <hip/hip_runtime_api.h>
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define MARK_R 200
#define MARK_G 10
#define MARK_B 20
#define MARK_A 255

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static int fill_marker_rgba(NvBufSurface *s, guint idx)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint x, y;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (y = 0; y < sp->planeParams.height[0]; y++)
        memset(p + y * sp->planeParams.pitch[0], 0, sp->planeParams.width[0] * 4);
    for (y = 2; y <= 5 && y < sp->planeParams.height[0]; y++) {
        for (x = 6; x <= 9 && x < sp->planeParams.width[0]; x++) {
            guint8 *px = p + y * sp->planeParams.pitch[0] + x * 4;
            px[0] = MARK_R;
            px[1] = MARK_G;
            px[2] = MARK_B;
            px[3] = MARK_A;
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

static GstBuffer *make_device_rgba(guint w, guint h)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    if (!fill_marker_rgba(s, 0)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, (gint)w, (gint)h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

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

static GstCaps *rgba_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("nvdewarper-hip")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static int rgba_at(GstBuffer *buf, gint w, gint h, gint x, gint y, guint8 out[4])
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 *p;
    gint stride;
    memset(out, 0, 4);
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (!p || x < 0 || y < 0 || x >= w || y >= h) {
        gst_video_frame_unmap(&f);
        return 0;
    }
    memcpy(out, p + y * stride + x * 4, 4);
    gst_video_frame_unmap(&f);
    return 1;
}

static void test_device_identity(void)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    char path[512];
    guint8 px[4];
    guint64 hits0;
    guint8 host0[4] = {0, 0, 0, 0};
    gpointer state = NULL;
    GstMeta *gm;
    NvDewarperSurfaceMeta *sm = NULL;
    NvBufSurface *out_surface;
    guint meta_count = 0;

    printf("test CUDA_DEVICE HIP identity remap\n");
    e = gst_element_factory_make("nvdewarper", NULL);
    CHECK(e != NULL, "factory nvdewarper");
    if (!e)
        return;
    snprintf(path, sizeof path, "%s/config_dewarper_identity.txt", DEWARPER_FIXTURE_DIR);
    g_object_set(e, "config-file", path, "source-id", 17, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(32, 16);
    CHECK(push_preamble(push, caps), "preamble");

    in = make_device_rgba(32, 16);
    CHECK(in != NULL, "CUDA_DEVICE RGBA");
    CHECK(rgba_at(in, 32, 16, 8, 4, host0), "host dummy");
    CHECK(host0[0] == 0 && host0[1] == 0 && host0[2] == 0, "input GstVideoFrame is dummy zeros");
    hits0 = gst_nv_dewarper_hip_hits();
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push device");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "dewarper emitted");
    if (out) {
        CHECK(rgba_at(out, 32, 16, 8, 4, px), "read dst(8,4)");
        CHECK(abs((int)px[0] - MARK_R) <= 8 && abs((int)px[1] - MARK_G) <= 8 &&
                  abs((int)px[2] - MARK_B) <= 8,
              "HIP identity: dst(8,4) from device marker (not host zeros)");
        CHECK(gst_nv_dewarper_hip_hits() > hits0, "HIP remap path used");
        while ((gm = gst_buffer_iterate_meta(out, &state))) {
            NvDsMeta *m;
            if (gm->info->api != NVDS_META_API_TYPE)
                continue;
            m = (NvDsMeta *)gm;
            if (m->meta_type == NVDS_DEWARPER_GST_META) {
                meta_count++;
                sm = m->meta_data;
            }
        }
        out_surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq());
        CHECK(meta_count == 1 && sm != NULL, "HIP output carries one Dewarper record");
        CHECK(out_surface && out_surface->memType == NVBUF_MEM_CUDA_DEVICE &&
                  out_surface->numFilled == 1,
              "HIP output has one filled device surface");
        if (sm)
            CHECK(sm->source_id == 17 && sm->num_filled_surfaces == 1 &&
                      sm->type[0] == NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE && sm->index[0] == 0,
                  "HIP Dewarper metadata describes the emitted device view");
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

static int fill_coords_rgba(NvBufSurface *s, guint idx)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint x, y;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (y = 0; y < sp->planeParams.height[0]; y++) {
        guint8 *row = p + y * sp->planeParams.pitch[0];
        memset(row, 0, sp->planeParams.pitch[0]);
        for (x = 0; x < sp->planeParams.width[0] && x < 256; x++) {
            guint8 *px = row + x * 4;
            px[0] = (guint8)x;
            px[1] = (guint8)y;
            px[2] = 17;
            px[3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

static GstBuffer *make_device_coords(void)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = GEO_W;
    p.height = GEO_H;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    if (!fill_coords_rgba(s, 0)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstBuffer *make_host_coords(void)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    {
        gint x, y, stride = (gint)info.stride[0];
        guint8 *base = map.data;
        for (y = 0; y < GEO_H; y++) {
            guint8 *row = base + y * stride;
            memset(row, 0, (size_t)stride);
            for (x = 0; x < GEO_W; x++) {
                guint8 *px = row + x * 4;
                px[0] = (guint8)x;
                px[1] = (guint8)y;
                px[2] = 17;
                px[3] = 255;
            }
        }
    }
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstBuffer *run_geo(const char *path, GstBuffer *in, GstFlowReturn *flow)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *out = NULL;
    *flow = GST_FLOW_ERROR;
    e = gst_element_factory_make("nvdewarper", NULL);
    CHECK(e != NULL, "factory nvdewarper");
    if (!e) {
        if (in)
            gst_buffer_unref(in);
        return NULL;
    }
    g_object_set(e, "config-file", path, "gpu-id", 0, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(GEO_W, GEO_H);
    CHECK(push_preamble(push, caps), "preamble");
    if (in)
        *flow = gst_pad_push(push, in);
    if (*flow == GST_FLOW_OK)
        out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    else
        out = g_async_queue_try_pop(ctx.q);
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
    return out;
}

static int channel_span(GstBuffer *a, GstBuffer *b)
{
    GstVideoInfo info;
    GstVideoFrame fa, fb;
    gint x, y, c, span = 0;
    gboolean ma = FALSE, mb = FALSE;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    ma = gst_video_frame_map(&fa, &info, a, GST_MAP_READ);
    mb = ma && gst_video_frame_map(&fb, &info, b, GST_MAP_READ);
    if (!ma || !mb) {
        if (ma)
            gst_video_frame_unmap(&fa);
        return 999;
    }
    for (y = 0; y < GEO_H; y++) {
        const guint8 *ra = (const guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&fa, 0) +
                           y * GST_VIDEO_FRAME_PLANE_STRIDE(&fa, 0);
        const guint8 *rb = (const guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&fb, 0) +
                           y * GST_VIDEO_FRAME_PLANE_STRIDE(&fb, 0);
        for (x = 0; x < GEO_W; x++) {
            for (c = 0; c < 4; c++) {
                int d = abs((int)ra[x * 4 + c] - (int)rb[x * 4 + c]);
                if (d > span)
                    span = d;
            }
        }
    }
    gst_video_frame_unmap(&fa);
    gst_video_frame_unmap(&fb);
    return span;
}

static void test_projection_geometry(void)
{
    hipDeviceProp_t prop;
    int i;
    printf("test HIP projection geometry on device 0\n");
    CHECK(hipSetDevice(0) == hipSuccess, "hipSetDevice(0)");
    CHECK(hipGetDeviceProperties(&prop, 0) == hipSuccess, "hipGetDeviceProperties(0)");
    printf("HIP device 0: %s arch %s\n", prop.name, prop.gcnArchName);
    CHECK(strstr(prop.name, "7900") != NULL, "HIP device 0 is RX 7900 XT");
    CHECK(strstr(prop.gcnArchName, "gfx1100") != NULL, "HIP device 0 arch gfx1100");
    CHECK(DEWARP_GEO_NCASE >= 4, "at least 4 projections");
    for (i = 0; i < DEWARP_GEO_NCASE; i++) {
        const DewarpGeoCase *c = &DEWARP_GEO_CASES[i];
        char path[512];
        char err[160];
        guint8 cpu_px[4], hip_px[4];
        GstFlowReturn cpu_flow = GST_FLOW_ERROR, hip_flow = GST_FLOW_ERROR;
        GstBuffer *cpu, *hip;
        guint64 hits0;
        int span;
        snprintf(path, sizeof path, "%s/%s", DEWARPER_FIXTURE_DIR, c->fixture);
        cpu = run_geo(path, make_host_coords(), &cpu_flow);
        CHECK(cpu_flow == GST_FLOW_OK && cpu != NULL, c->name);
        hits0 = gst_nv_dewarper_hip_hits();
        hip = run_geo(path, make_device_coords(), &hip_flow);
        CHECK(hip_flow == GST_FLOW_OK && hip != NULL, c->name);
        CHECK(gst_nv_dewarper_hip_hits() > hits0, "HIP remap path used for non-copy geometry");
        if (!cpu || !hip) {
            if (cpu)
                gst_buffer_unref(cpu);
            if (hip)
                gst_buffer_unref(hip);
            continue;
        }
        span = channel_span(cpu, hip);
        printf("CPU/HIP agree proj=%s max_channel_delta=%d tolerance=%d\n", c->name, span,
               GEO_CPU_HIP_TOL);
        CHECK(span <= GEO_CPU_HIP_TOL, "CPU and HIP within 3 code values");
        err[0] = '\0';
        if (!rgba_at(hip, GEO_W, GEO_H, c->x, c->y, hip_px) ||
            !geo_pixel_ok(c, hip_px, err, sizeof err))
            CHECK(0, err[0] ? err : c->name);
        else
            geo_report(c, hip_px[0], hip_px[1]);
        err[0] = '\0';
        if (!rgba_at(cpu, GEO_W, GEO_H, c->x, c->y, cpu_px) ||
            !geo_pixel_ok(c, cpu_px, err, sizeof err))
            CHECK(0, err[0] ? err : "CPU oracle");
        gst_buffer_unref(cpu);
        gst_buffer_unref(hip);
    }

    /* Scaled GPU surface (surface width/height != output width/height) exercises HIP scale path. */
    {
        gchar *dir = g_dir_make_tmp("nvdewarper-gpu-scale-XXXXXX", NULL);
        CHECK(dir != NULL, "gpu scale tmpdir");
        if (dir) {
            gchar *path = g_build_filename(dir, "scaled.txt", NULL);
            const char *body =
                "[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=3\nwidth=32\nheight=24\n";
            CHECK(g_file_set_contents(path, body, -1, NULL), "write scaled cfg");
            GstFlowReturn cpu_flow = GST_FLOW_ERROR, hip_flow = GST_FLOW_ERROR;
            GstBuffer *cpu = run_geo(path, make_host_coords(), &cpu_flow);
            guint64 hits0 = gst_nv_dewarper_hip_hits();
            GstBuffer *hip = run_geo(path, make_device_coords(), &hip_flow);
            CHECK(cpu_flow == GST_FLOW_OK && cpu != NULL, "cpu scaled surface");
            CHECK(hip_flow == GST_FLOW_OK && hip != NULL, "hip scaled surface");
            CHECK(gst_nv_dewarper_hip_hits() > hits0, "hip scaled surface used HIP path");
            if (cpu && hip)
                CHECK(channel_span(cpu, hip) <= GEO_CPU_HIP_TOL, "cpu/hip scaled surface agree");
            if (cpu)
                gst_buffer_unref(cpu);
            if (hip)
                gst_buffer_unref(hip);
            unlink(path);
            g_free(path);
            rmdir(dir);
            g_free(dir);
        }
    }
}

int main(int argc, char **argv)
{
    GstBuffer *probe;
    gst_init(&argc, &argv);
    if (!gst_nv_dewarper_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvdewarper_register(NULL), "register");
    probe = make_device_rgba(32, 16);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_identity();
    test_projection_geometry();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdewarper_gpu: all checks passed\n");
    return 0;
}
