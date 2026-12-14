/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvvideotestsrc:
 * plugin module registration, patterns.c negative horizontal-speed, default
 * pattern, and NULL frame guard, video_to_nvbuf invalid format, anim_frame
 * wall-time / running-time modes, copy_host_to_surf (PINNED + CUDA_DEVICE with
 * SyncForDevice, map failures, NULL plane data, pitch clamps), unnegotiated
 * create(), gst_buffer_new_allocate failure, host/NVMM fill failures, bad
 * set_caps, and invalid property IDs.
 */
#include "gstnvvideotestsrc.h"
#include "nvbufsurface.h"
#include "patterns.h"
#include "patterns_hip.h"

#include <dlfcn.h>
#include <gst/base/gstpushsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_hide_hip = 0;
static int g_fail_buf_alloc = 0;
static int g_fail_vf_map_at = 0;
static int g_vf_null_data_at = 0;
static int g_vf_small_stride_at = 0;
static int g_fail_surf_create = 0;
static int g_surf_small_pitch = 0;
static int g_fail_surf_map = 0;

gboolean __real_gst_nv_videotestsrc_hip_available(void);
gboolean __wrap_gst_nv_videotestsrc_hip_available(void)
{
    if (g_hide_hip)
        return FALSE;
    return __real_gst_nv_videotestsrc_hip_available();
}

GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                          GstAllocationParams *params);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                          GstAllocationParams *params)
{
    if (g_fail_buf_alloc) {
        g_fail_buf_alloc = 0;
        return NULL;
    }
    return __real_gst_buffer_new_allocate(allocator, size, params);
}

gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags)
{
    if (g_fail_vf_map_at > 0 && --g_fail_vf_map_at == 0)
        return FALSE;
    gboolean ok = __real_gst_video_frame_map(frame, info, buf, flags);
    if (ok && g_vf_null_data_at > 0 && --g_vf_null_data_at == 0)
        frame->data[0] = NULL;
    if (ok && g_vf_small_stride_at > 0 && --g_vf_small_stride_at == 0)
        frame->info.stride[0] = 8;
    return ok;
}

int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_surf_create) {
        g_fail_surf_create = 0;
        return -1;
    }
    int rc = __real_NvBufSurfaceCreate(surf, batchSize, params);
    if (rc != 0 && params && params->memType != NVBUF_MEM_SYSTEM &&
        !__real_gst_nv_videotestsrc_hip_available()) {
        NvBufSurfaceCreateParams sp = *params;
        sp.memType = NVBUF_MEM_SYSTEM;
        rc = __real_NvBufSurfaceCreate(surf, batchSize, &sp);
    }
    if (rc == 0 && g_surf_small_pitch && surf && *surf && (*surf)->surfaceList) {
        g_surf_small_pitch = 0;
        (*surf)->surfaceList[0].planeParams.pitch[0] = 4;
    }
    return rc;
}

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map) {
        g_fail_surf_map = 0;
        return -1;
    }
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!dl)
            exit(2);
        const void *(*get_desc)(void) =
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvvideotestsrc_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvvideotestsrc_register");
        int rc = (get_desc && get_desc() && reg) ? 0 : 3;
        if (rc == 0)
            reg();
        dlclose(dl);
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "plugin .so register child ok");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nv_video_test_src_register(NULL), "register nvvideotestsrc");

    /* 1. patterns.c edges: NULL frame (116), negative horizontal speed (49), unknown pattern
     *    default case (104-106). */
    gst_nv_videotestsrc_host_fill(NULL, 0, 0, 0);
    {
        GstVideoInfo vi;
        GstVideoFrame vf;
        gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_RGBA, 16, 16);
        GstBuffer *b = __real_gst_buffer_new_allocate(NULL, vi.size, NULL);
        CHECK(__real_gst_video_frame_map(&vf, &vi, b, GST_MAP_WRITE), "map pattern buf");
        gst_nv_videotestsrc_host_fill(&vf, GST_NV_VIDEO_TEST_SRC_SMPTE, 1, -5);
        gst_nv_videotestsrc_host_fill(&vf, 99, 0, 0);
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(b);
    }

    /* 2. Element edges via direct BaseSrc / PushSrc vmethods! */
    GstElement *el = gst_element_factory_make("nvvideotestsrc", "vts-edge");
    CHECK(el != NULL, "create nvvideotestsrc");
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GstBaseSrcClass *bsc = GST_BASE_SRC_GET_CLASS(el);
    GstPushSrcClass *psc = GST_PUSH_SRC_GET_CLASS(el);

    /* Invalid property IDs (378-380, 420-422). */
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    /* create() before set_caps -> GST_FLOW_NOT_NEGOTIATED (234). */
    GstBuffer *out = NULL;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_NOT_NEGOTIATED,
          "create before set_caps returns NOT_NEGOTIATED (234)");

    /* Bad caps -> set_caps returns FALSE (293). */
    GstCaps *bad = gst_caps_from_string("audio/x-raw,rate=44100");
    CHECK(!bsc->set_caps(GST_BASE_SRC(el), bad), "set_caps bad audio caps (293)");
    gst_caps_unref(bad);

    /* Host RGBA caps: alloc fail (241), host map fail (185, 272-274), wall-time & running-time
     * animation modes (174, 176). */
    GstCaps *host_caps =
        gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16,framerate=30/1");
    CHECK(bsc->set_caps(GST_BASE_SRC(el), host_caps), "set_caps host RGBA");
    bsc->start(GST_BASE_SRC(el));

    g_fail_buf_alloc = 1;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR, "alloc fail (241)");

    g_fail_vf_map_at = 1;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR, "host map fail (185, 272-274)");

    g_object_set(el, "animation-mode", 1, NULL);
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_OK && out != NULL,
          "wall-time mode (174)");
    gst_buffer_unref(out);

    g_object_set(el, "animation-mode", 2, NULL);
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_OK && out != NULL,
          "running-time mode (176)");
    gst_buffer_unref(out);
    gst_caps_unref(host_caps);

    /* NVMM RGB (unsupported by video_to_nvbuf -> 142-143, 155, 258-266). */
    GstCaps *nvmm_rgb = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGB,width=16,height=16,framerate=30/1");
    CHECK(bsc->set_caps(GST_BASE_SRC(el), nvmm_rgb), "set_caps NVMM RGB");
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR,
          "NVMM RGB fails video_to_nvbuf (142-143, 155)");
    gst_caps_unref(nvmm_rgb);

    /* NVMM RGBA with g_hide_hip=1 -> exercises ALL of copy_host_to_surf (191, 197-223, 256)
     * plus alloc_surface failure (166, 258-266)! */
    GstCaps *nvmm_rgba = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=16,height=16,framerate=30/1");
    CHECK(bsc->set_caps(GST_BASE_SRC(el), nvmm_rgba), "set_caps NVMM RGBA");
    g_hide_hip = 1;

    /* 1) NvBufSurfaceCreate fail (166). */
    g_fail_surf_create = 1;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR, "NvBufSurfaceCreate fail (166)");

    /* 2) PINNED memtype -> copy_host_to_surf happy path returns TRUE (223). */
    g_object_set(el, "memtype", NVBUF_MEM_CUDA_PINNED, NULL);
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_OK && out != NULL,
          "NVMM PINNED copy_host_to_surf ok (223)");
    gst_buffer_unref(out);

    /* 3) CUDA_DEVICE memtype with g_hide_hip=1 -> SyncForDevice (221-222) + pitch clamps
     *    (212-215)! */
    g_object_set(el, "memtype", NVBUF_MEM_CUDA_DEVICE, NULL);
    g_vf_small_stride_at = 2; /* 1=fill_host_buffer, 2=copy_host_to_surf -> bytes > src_pitch */
    g_surf_small_pitch = 1;   /* bytes > planeParams.pitch[0] */
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_OK && out != NULL,
          "NVMM DEVICE copy_host_to_surf + clamps + SyncForDevice (212-215, 221-222)");
    gst_buffer_unref(out);

    /* 4) copy_host_to_surf video_frame_map fail (197-198, 258-266). */
    g_fail_vf_map_at = 2;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR,
          "copy_host_to_surf map fail (197-198, 258-266)");

    /* 5) copy_host_to_surf NvBufSurfaceMap fail (199-201). */
    g_fail_surf_map = 1;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_ERROR,
          "copy_host_to_surf NvBufSurfaceMap fail (199-201)");

    /* 6) copy_host_to_surf NULL plane data skip (208-209). */
    g_vf_null_data_at = 2;
    CHECK(psc->create(GST_PUSH_SRC(el), &out) == GST_FLOW_OK && out != NULL,
          "copy_host_to_surf NULL src skip (208-209)");
    gst_buffer_unref(out);

    g_hide_hip = 0;
    gst_caps_unref(nvmm_rgba);
    bsc->stop(GST_BASE_SRC(el));
    gst_object_unref(el);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvvideotestsrc faults ok\n");
    return 0;
}
