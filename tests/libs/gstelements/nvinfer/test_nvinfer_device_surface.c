/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (#156): when a CUDA_DEVICE NvBufSurface is attached on the GstBuffer
 * (qdata "nvbufsurface"), nvinfer must read device memory even if the engine is
 * dummy (no ONNX / no MIGraphX). SKIP without a VA/HIP CUDA_DEVICE alloc.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/base/gstbasetransform.h>

#include "gstnvinfer.h"
#include "nvinfer_engine.h"
#include "nvbufsurface.h"
#include "mux_blit.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_cuda_device(void)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = 64;
    p.height = 64;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1;
    return s;
}

int main(int argc, char **argv)
{
    NvBufSurface *surf;
    GstElement *inf;
    GstBaseTransformClass *klass;
    GstCaps *caps;
    GstVideoInfo info;
    GstBuffer *buf;
    int reads0;
    GstFlowReturn fr;

    gst_init(&argc, &argv);

    if (access("/dev/dri/renderD128", F_OK) != 0 && access("/dev/dri/renderD129", F_OK) != 0) {
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
            return 1;
        printf("SKIP no DRM render node (/dev/dri/renderD128)\n");
        return 0;
    }

    surf = make_cuda_device();
    if (!surf) {
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
            return 1;
        printf("SKIP NvBufSurfaceCreate CUDA_DEVICE (no VA/HIP)\n");
        return 0;
    }
    CHECK(surf->memType == NVBUF_MEM_CUDA_DEVICE, "alloc CUDA_DEVICE");
    CHECK(surf->surfaceList && surf->surfaceList[0].dataPtr != NULL,
          "CUDA_DEVICE exposes device pointer");
    CHECK(NvBufSurfaceMapCudaBuffer(surf, 0) == 0, "HIP import");
    CHECK(surf->surfaceList[0].mappedAddr.cudaPtr == surf->surfaceList[0].dataPtr,
          "HIP import matches device pointer");
    CHECK(NvBufSurfaceUnMapCudaBuffer(surf, 0) == 0, "HIP import release");

    CHECK(gst_nvinfer_register(NULL) == TRUE, "register nvinfer");
    inf = gst_element_factory_make("nvinfer", NULL);
    CHECK(inf != NULL, "factory nvinfer");
    if (!inf) {
        NvBufSurfaceDestroy(surf);
        return 1;
    }

    caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, 64,
                            "height", G_TYPE_INT, 64, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    klass = GST_BASE_TRANSFORM_GET_CLASS(inf);
    CHECK(klass && klass->set_caps && klass->start && klass->transform_ip, "basetransform vfuncs");
    CHECK(klass->set_caps(GST_BASE_TRANSFORM(inf), caps, caps) == TRUE, "set_caps");
    CHECK(klass->start(GST_BASE_TRANSFORM(inf)) == TRUE, "start dummy");

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 64, 64);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "host buffer");
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, NULL);

    reads0 = nvinfer_engine_device_surface_reads();
    fr = klass->transform_ip(GST_BASE_TRANSFORM(inf), buf);
    CHECK(fr == GST_FLOW_OK, "dummy transform_ip");
    CHECK(nvinfer_engine_device_surface_reads() > reads0, "dummy nvinfer read CUDA_DEVICE");

    /* GStreamer may copy a mux buffer before an in-place transform. Qdata is
     * not copied, but the surface and its owner must remain available through
     * the copied buffer's meta, including after the original is released. */
    NvBufSurface *owned_surf = make_cuda_device();
    CHECK(owned_surf != NULL, "allocate copied-buffer surface");
    if (owned_surf) {
        GstBuffer *original =
            gst_nv_wrap_surface_as_video_copy(owned_surf, GST_VIDEO_FORMAT_NV12, FALSE);
        CHECK(original != NULL, "wrap device surface for mux-style buffer");
        if (original) {
            CHECK(gst_nv_buffer_surface_matches(original, 1, 64, 64, NVBUF_COLOR_FORMAT_NV12,
                                                NVBUF_MEM_CUDA_DEVICE, 0),
                  "unshared surface can be reused by mux pool");
            GstBuffer *lease = gst_buffer_copy(original);
            CHECK(lease != NULL, "copy holds a surface lease");
            if (lease) {
                CHECK(!gst_nv_buffer_surface_matches(original, 1, 64, 64, NVBUF_COLOR_FORMAT_NV12,
                                                     NVBUF_MEM_CUDA_DEVICE, 0),
                      "mux pool cannot overwrite a leased surface");
                gst_buffer_unref(lease);
                CHECK(gst_nv_buffer_surface_matches(original, 1, 64, 64, NVBUF_COLOR_FORMAT_NV12,
                                                    NVBUF_MEM_CUDA_DEVICE, 0),
                      "mux pool can reuse after the copy releases its lease");
            }
            GstBuffer *copied = gst_buffer_copy(original);
            CHECK(copied != NULL, "GStreamer buffer copy");
            if (copied) {
                int before_copy = nvinfer_engine_device_surface_reads();
                CHECK(klass->transform_ip(GST_BASE_TRANSFORM(inf), copied) == GST_FLOW_OK,
                      "nvinfer accepts copied mux buffer");
                int after_copy = nvinfer_engine_device_surface_reads();
                CHECK(after_copy > before_copy, "nvinfer reads copied device surface");
                CHECK(gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(copied),
                                                g_quark_from_static_string("nvbufsurface")) ==
                          owned_surf,
                      "nvinfer restores downstream surface handoff on copied buffer");
                g_object_set(inf, "interval", 1u, NULL);
                CHECK(klass->transform_ip(GST_BASE_TRANSFORM(inf), copied) == GST_FLOW_OK,
                      "prime inference interval");
                GstBuffer *skipped = gst_buffer_copy(original);
                CHECK(skipped != NULL, "copy for interval-skipped device frame");
                if (skipped) {
                    CHECK(klass->transform_ip(GST_BASE_TRANSFORM(inf), skipped) == GST_FLOW_OK,
                          "skip inference on copied device frame");
                    CHECK(gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(skipped),
                                                    g_quark_from_static_string("nvbufsurface")) ==
                              owned_surf,
                          "interval-skipped device frame retains downstream surface handoff");
                    gst_buffer_unref(skipped);
                }
                g_object_set(inf, "interval", 0u, NULL);
                gst_buffer_unref(original);
                original = NULL;
                if (after_copy > before_copy) {
                    CHECK(klass->transform_ip(GST_BASE_TRANSFORM(inf), copied) == GST_FLOW_OK,
                          "nvinfer accepts copy after original release");
                    CHECK(nvinfer_engine_device_surface_reads() > after_copy,
                          "copied surface stays alive after original release");
                }
                gst_buffer_unref(copied);
            }
            if (original)
                gst_buffer_unref(original);
        }
        else
            NvBufSurfaceDestroy(owned_surf);
    }

    gst_buffer_unref(buf);
    if (klass->stop)
        klass->stop(GST_BASE_TRANSFORM(inf));
    gst_object_unref(inf);
    gst_caps_unref(caps);
    NvBufSurfaceDestroy(surf);

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer device surface: dummy read CUDA_DEVICE ok\n");
    return 0;
}
