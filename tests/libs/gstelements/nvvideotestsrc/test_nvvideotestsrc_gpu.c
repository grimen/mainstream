/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvvideotestsrc (#259). When HIP is present the source
 * must emit CUDA_DEVICE NvBufSurface on qdata "nvbufsurface" so convert
 * can D2D. Dummy host GstBuffer pixels are zeros so a host-only fill
 * cannot satisfy the device-pixel checks.
 *
 * SKIP without HIP / without CUDA_DEVICE Create unless MAINSTREAM_REQUIRE_AMD
 * is set for the on-box gate. MAINSTREAM_GPU_ID selects the device.
 * CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvvideotestsrc.h"
#include "nvbufsurface.h"
#include "patterns_hip.h"

static int g_fail;
static guint g_gpu_id;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static GstPadProbeReturn keep_buf(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer **kept = user;

    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    if (*kept == NULL)
        *kept = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    return GST_PAD_PROBE_OK;
}

static GstBuffer *play_nvmm(const char *pattern, const char *format)
{
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *sinkpad = NULL;
    GstBuffer *kept = NULL;
    GstBus *bus;
    GstMessage *msg;
    GstStateChangeReturn sr;

    desc = g_strdup_printf("nvvideotestsrc name=src gpu-id=%u num-buffers=3 pattern=%s ! "
                           "video/x-raw(memory:NVMM),format=%s,width=70,height=40,framerate=30/1 ! "
                           "fakesink name=sink sync=false",
                           g_gpu_id, pattern, format);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse NVMM pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return NULL;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, keep_buf, &kept, NULL);
    bus = gst_element_get_bus(pipe);
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "NVMM PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "NVMM EOS or error");
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "NVMM error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "NVMM EOS");
        }
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    return kept;
}

static NvBufSurface *surf_of(GstBuffer *buf)
{
    if (!buf)
        return NULL;
    return gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvq());
}

static int map_rgba_px(NvBufSurface *s, gint x, gint y, guint8 *r, guint8 *g, guint8 *b)
{
    NvBufSurfaceParams *sp;
    guint8 *p;

    if (!s || NvBufSurfaceSyncForCpu(s, 0, -1) != 0)
        return 0;
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) != 0)
        return 0;
    sp = &s->surfaceList[0];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p || x < 0 || y < 0 || (guint)x >= sp->planeParams.width[0] ||
        (guint)y >= sp->planeParams.height[0]) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    p += (guint)y * sp->planeParams.pitch[0] + (guint)x * 4;
    *r = p[0];
    *g = p[1];
    *b = p[2];
    NvBufSurfaceUnMap(s, 0, -1);
    return 1;
}

static void test_nvmm_smpte(void)
{
    GstBuffer *buf;
    NvBufSurface *s;
    guint8 r = 0, g = 0, b = 0;
    guint64 hits0 = gst_nv_videotestsrc_hip_hits();

    buf = play_nvmm("smpte", "RGBA");
    CHECK(buf != NULL, "≥1 NVMM smpte buffer");
    s = surf_of(buf);
    CHECK(s != NULL, "qdata nvbufsurface");
    CHECK(s && s->memType == NVBUF_MEM_CUDA_DEVICE, "CUDA_DEVICE");
    CHECK(s && s->gpuId == g_gpu_id, "selected GPU");
    CHECK(s && s->surfaceList && s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_RGBA,
          "RGBA surface");
    CHECK(map_rgba_px(s, 2, 8, &r, &g, &b), "map smpte device");
    CHECK(r > 140 && g > 140 && b > 140, "device smpte left bar white-ish");
    CHECK(map_rgba_px(s, 65, 8, &r, &g, &b), "map smpte right");
    CHECK(b > 140 && r < 80, "device smpte right bar blue-ish");
    CHECK(gst_nv_videotestsrc_hip_hits() > hits0, "HIP fill used");
    if (buf)
        gst_buffer_unref(buf);
}

static void test_nvmm_black(void)
{
    GstBuffer *buf;
    NvBufSurface *s;
    guint8 r = 255, g = 255, b = 255;
    guint64 hits0 = gst_nv_videotestsrc_hip_hits();

    buf = play_nvmm("black", "RGBA");
    CHECK(buf != NULL, "≥1 NVMM black buffer");
    s = surf_of(buf);
    CHECK(s != NULL && s->memType == NVBUF_MEM_CUDA_DEVICE, "black CUDA_DEVICE qdata");
    CHECK(map_rgba_px(s, 4, 4, &r, &g, &b), "map black device");
    CHECK(r == 0 && g == 0 && b == 0, "device black is zero RGB");
    CHECK(gst_nv_videotestsrc_hip_hits() > hits0, "black HIP fill used");
    if (buf)
        gst_buffer_unref(buf);
}

static void test_nvmm_snow(void)
{
    GstBuffer *buf;
    NvBufSurface *s;
    guint8 r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0;
    guint64 hits0 = gst_nv_videotestsrc_hip_hits();

    buf = play_nvmm("snow", "NV12");
    CHECK(buf != NULL, "≥1 NVMM snow NV12 buffer");
    s = surf_of(buf);
    CHECK(s != NULL && s->memType == NVBUF_MEM_CUDA_DEVICE, "snow CUDA_DEVICE qdata");
    CHECK(s && s->surfaceList && s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12,
          "NV12 surface");
    if (s && NvBufSurfaceSyncForCpu(s, 0, -1) == 0 &&
        NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) == 0) {
        NvBufSurfaceParams *sp = &s->surfaceList[0];
        guint8 *yp = (guint8 *)sp->mappedAddr.addr[0];
        guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
        CHECK(yp != NULL, "snow Y plane");
        CHECK(uv != NULL, "snow UV plane");
        if (yp) {
            r0 = yp[0];
            r1 = yp[sp->planeParams.pitch[0] + 8];
            CHECK(r0 != r1 || yp[3] != yp[17], "device snow Y variance");
        }
        if (uv)
            CHECK(uv[0] == 128 && uv[1] == 128, "grayscale snow has neutral device chroma");
        NvBufSurfaceUnMap(s, 0, -1);
        (void)g0;
        (void)b0;
        (void)g1;
        (void)b1;
    }
    else {
        CHECK(0, "map snow NV12 device");
    }
    if (buf)
        gst_buffer_unref(buf);
    CHECK(gst_nv_videotestsrc_hip_hits() > hits0, "snow HIP fill used");
}

int main(int argc, char **argv)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *probe = NULL;
    const gchar *gpu_id = g_getenv("MAINSTREAM_GPU_ID");
    const gboolean require_amd = g_getenv("MAINSTREAM_REQUIRE_AMD") != NULL;
    gchar *end = NULL;

    gst_init(&argc, &argv);
    if (gpu_id) {
        guint64 parsed = g_ascii_strtoull(gpu_id, &end, 10);
        if (!*gpu_id || !end || *end || parsed > G_MAXUINT) {
            fprintf(stderr, "invalid MAINSTREAM_GPU_ID: %s\n", gpu_id);
            return 1;
        }
        g_gpu_id = (guint)parsed;
    }
    if (!gst_nv_videotestsrc_hip_available()) {
        if (require_amd) {
            fprintf(stderr, "FAIL AMD gate requires a HIP device\n");
            return 1;
        }
        printf("SKIP no HIP device\n");
        return 0;
    }
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.gpuId = g_gpu_id;
    if (NvBufSurfaceCreate(&probe, 1, &p) != 0 || !probe ||
        probe->memType != NVBUF_MEM_CUDA_DEVICE) {
        if (probe)
            NvBufSurfaceDestroy(probe);
        if (require_amd) {
            fprintf(stderr, "FAIL AMD gate requires CUDA_DEVICE NvBufSurfaceCreate on GPU %u\n",
                    g_gpu_id);
            return 1;
        }
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    NvBufSurfaceDestroy(probe);

    CHECK(gst_nv_video_test_src_register(NULL), "register");
    test_nvmm_smpte();
    test_nvmm_black();
    test_nvmm_snow();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideotestsrc_gpu: all checks passed\n");
    return 0;
}
