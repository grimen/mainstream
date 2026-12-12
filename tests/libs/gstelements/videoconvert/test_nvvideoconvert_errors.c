/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvvideoconvert failure reporting. GstFlowReturn (GStreamer core docs): an
 * element returning GST_FLOW_ERROR posts the details with GST_ELEMENT_ERROR.
 * A failed conversion is a STREAM/FAILED error; a device output surface that
 * cannot be allocated (no hardware) is a RESOURCE error. Both return
 * GST_FLOW_ERROR.
 *
 * Failures are injected with -Wl,--wrap on the conversion and allocation
 * entry points; HIP is never reported present when it is not.
 */
#include <stdio.h>
#include <stdlib.h>
#include <gst/gst.h>
#include <gst/check/gstharness.h>
#include <gst/video/video.h>
#include "gstnvvideoconvert.h"
#include "convert.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean g_fail_convert;
static gboolean g_fail_device_alloc;

#define FRAME_ARGS                                                                                 \
    const GstVideoFrame *in, GstVideoFrame *out, const GstNvCrop *src_crop,                        \
        const GstNvCrop *dst_crop, gint interpolation, gint flip, gboolean allow_odd
#define FRAME_PASS in, out, src_crop, dst_crop, interpolation, flip, allow_odd

gboolean __real_gst_nv_convert_frame(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame(FRAME_ARGS)
{
    return g_fail_convert ? FALSE : __real_gst_nv_convert_frame(FRAME_PASS);
}

gboolean __real_gst_nv_convert_frame_vpp(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame_vpp(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame_vpp(FRAME_ARGS)
{
    return g_fail_convert ? FALSE : __real_gst_nv_convert_frame_vpp(FRAME_PASS);
}

gboolean __real_gst_nv_convert_frame_hip(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame_hip(FRAME_ARGS);
gboolean __wrap_gst_nv_convert_frame_hip(FRAME_ARGS)
{
    return g_fail_convert ? FALSE : __real_gst_nv_convert_frame_hip(FRAME_PASS);
}

gboolean __real_gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, FRAME_ARGS,
                                                 gboolean in_nvmm, gboolean out_nvmm);
gboolean __wrap_gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, FRAME_ARGS,
                                                 gboolean in_nvmm, gboolean out_nvmm);
gboolean __wrap_gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, FRAME_ARGS,
                                                 gboolean in_nvmm, gboolean out_nvmm)
{
    return g_fail_convert ? FALSE
                          : __real_gst_nv_convert_frame_hip_scratch(scratch, FRAME_PASS, in_nvmm,
                                                                    out_nvmm);
}

gboolean __real_gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                             GstBuffer *outbuf, const GstVideoInfo *out_info,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd);
gboolean __wrap_gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                             GstBuffer *outbuf, const GstVideoInfo *out_info,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd);
gboolean __wrap_gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                             GstBuffer *outbuf, const GstVideoInfo *out_info,
                                             const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                             gint interpolation, gint flip, gboolean allow_odd)
{
    if (g_fail_convert)
        return FALSE;
    return __real_gst_nv_convert_va_buffer_vpp(inbuf, in_info, outbuf, out_info, src_crop, dst_crop,
                                               interpolation, flip, allow_odd);
}

int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_device_alloc && params && params->memType == NVBUF_MEM_CUDA_DEVICE)
        return -1;
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

static GstBuffer *nv12_16x16(void)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 16, 16);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 0x60, info.size);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* Push one frame through nvvideoconvert and return the flow; *msg receives
 * the first error message the element posted, if any. */
static GstFlowReturn run_one(const gchar *out_caps, GstMessage **msg, GstElement **elem_out)
{
    GstElement *conv = gst_element_factory_make("nvvideoconvert", NULL);
    CHECK(conv != NULL, "factory nvvideoconvert");
    if (!conv)
        return GST_FLOW_OK;
    GstBus *bus = gst_bus_new();
    gst_element_set_bus(conv, bus);
    GstHarness *h = gst_harness_new_with_element(conv, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=NV12,width=16,height=16,framerate=30/1",
                             out_caps);
    GstFlowReturn flow = gst_harness_push(h, nv12_16x16());
    *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    CHECK(gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR) == NULL, "at most one error per failure");
    *elem_out = conv;
    gst_harness_teardown(h);
    gst_element_set_bus(conv, NULL);
    gst_object_unref(bus);
    return flow;
}

static void check_error(GstMessage *msg, GstElement *conv, GQuark domain, gint code,
                        const char *what)
{
    CHECK(msg != NULL, what);
    if (!msg)
        return;
    GError *err = NULL;
    gst_message_parse_error(msg, &err, NULL);
    CHECK(GST_MESSAGE_SRC(msg) == GST_OBJECT(conv), "error comes from nvvideoconvert");
    CHECK(err && err->domain == domain, "error domain");
    CHECK(err && err->code == code, "error code");
    g_clear_error(&err);
    gst_message_unref(msg);
}

static void test_conversion_failure(void)
{
    GstMessage *msg = NULL;
    GstElement *conv = NULL;
    g_fail_convert = TRUE;
    GstFlowReturn flow =
        run_one("video/x-raw,format=RGBA,width=16,height=16,framerate=30/1", &msg, &conv);
    g_fail_convert = FALSE;
    CHECK(flow == GST_FLOW_ERROR, "failed conversion returns GST_FLOW_ERROR");
    check_error(msg, conv, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED,
                "failed conversion posts STREAM/FAILED");
}

static void test_device_output_unavailable(void)
{
    GstMessage *msg = NULL;
    GstElement *conv = NULL;
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    g_fail_device_alloc = TRUE;
    GstFlowReturn flow = run_one(
        "video/x-raw(memory:NVMM),format=RGBA,width=16,height=16,framerate=30/1", &msg, &conv);
    g_fail_device_alloc = FALSE;
    CHECK(flow == GST_FLOW_ERROR, "missing device output returns GST_FLOW_ERROR");
    check_error(msg, conv, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED,
                "missing device output posts a RESOURCE error");
}

/* The host fallback alias still converts without an error. */
static void test_host_alias_no_error(void)
{
    GstMessage *msg = NULL;
    GstElement *conv = NULL;
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    g_fail_device_alloc = TRUE;
    GstFlowReturn flow = run_one(
        "video/x-raw(memory:NVMM),format=RGBA,width=16,height=16,framerate=30/1", &msg, &conv);
    g_fail_device_alloc = FALSE;
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    CHECK(flow == GST_FLOW_OK, "host alias fallback converts");
    CHECK(msg == NULL, "host alias fallback posts no error");
    if (msg)
        gst_message_unref(msg);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvvideoconvert_register(NULL), "register nvvideoconvert");
    test_conversion_failure();
    test_device_output_unavailable();
    test_host_alias_no_error();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert_errors: all checks passed\n");
    return 0;
}
