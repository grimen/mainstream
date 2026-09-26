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
        printf("SKIP no DRM render node (/dev/dri/renderD128)\n");
        return 0;
    }

    surf = make_cuda_device();
    if (!surf) {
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
