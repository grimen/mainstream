/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for dsexample_copy_rgba (dsexample_blur.h): "Tightly packed
 * RGBA (stride = width * 4) of one batch slot", FALSE when the slot has no
 * RGBA pixels. Sources, in order: the NvBufSurface on the buffer's
 * "nvbufsurface" qdata (the descriptor mainstream batches carry), else the
 * buffer's own video frame described by caps.
 *
 * NvBufSurfaceMap/SyncForCpu/UnMap are wrapped at link time
 * (-Wl,--wrap) so a test can make a call fail as the nvbufsurface.h contract
 * allows (non-zero return). dlopen is wrapped so the "no-hip-runtime" run
 * sees a host where libamdhip64 cannot be loaded.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "dsexample_blur.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 8
#define H 4

/* ---- link-boundary fault injection ---- */

enum { MAP_FAIL = 1, MAP_NOADDR = 2, SYNC_FAIL = 4, UNMAP_FAIL = 8 };
static int g_faults;
static int g_maps, g_unmaps;

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __real_NvBufSurfaceSyncForCpu(NvBufSurface *surf, int index, int plane);
int __real_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane);

int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_faults & MAP_FAIL)
        return -1;
    g_maps++;
    if (g_faults & MAP_NOADDR)
        return 0;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

int __wrap_NvBufSurfaceSyncForCpu(NvBufSurface *surf, int index, int plane)
{
    if (g_faults & SYNC_FAIL)
        return -1;
    return __real_NvBufSurfaceSyncForCpu(surf, index, plane);
}

int __wrap_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane)
{
    g_unmaps++;
    if (g_faults & UNMAP_FAIL) {
        __real_NvBufSurfaceUnMap(surf, index, plane);
        return -1;
    }
    if (g_faults & MAP_NOADDR)
        return 0;
    return __real_NvBufSurfaceUnMap(surf, index, plane);
}

/* "no-hip-runtime" / "hip-stub" modes at the dlopen/dlsym boundary. */
static gboolean g_no_hip;
static gboolean g_hip_stub;
static int g_fail_set_device, g_fail_d2h, g_fail_h2d;
#define FAKE_HIP_HANDLE ((void *)(uintptr_t)0x1)
extern void dsexample_test_set_cv_alloc_fail(int enable);

static int stub_hip_set_device(int dev)
{
    (void)dev;
    return g_fail_set_device ? -1 : 0;
}

static int stub_hip_memcpy(void *dst, const void *src, size_t n, int kind)
{
    if (kind == 1 && g_fail_h2d)
        return -1;
    if (kind == 2 && g_fail_d2h)
        return -1;
    memcpy(dst, src, n);
    return 0;
}

void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (g_no_hip && file && strstr(file, "amdhip64"))
        return NULL;
    if (g_hip_stub && file && strstr(file, "amdhip64"))
        return FAKE_HIP_HANDLE;
    return __real_dlopen(file, mode);
}

void *__real_dlsym(void *handle, const char *symbol);
void *__wrap_dlsym(void *handle, const char *symbol);
void *__wrap_dlsym(void *handle, const char *symbol)
{
    if (g_hip_stub && handle == FAKE_HIP_HANDLE && symbol) {
        if (strcmp(symbol, "hipMemcpy") == 0)
            return (void *)stub_hip_memcpy;
        if (strcmp(symbol, "hipSetDevice") == 0)
            return (void *)stub_hip_set_device;
    }
    return __real_dlsym(handle, symbol);
}

/* ---- inputs ---- */

static guint8 pix(int x, int y, int c)
{
    return (guint8)(x * 16 + y * 4 + c + 1);
}

static GstCaps *rgba_caps(int w, int h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, NULL);
}

/* W x H RGBA frame with row stride `stride` described by a GstVideoMeta, or the
 * default stride when stride == 0. Pixel bytes follow pix(). */
static GstBuffer *raw_frame(int stride)
{
    int s = stride ? stride : W * 4;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)s * H, NULL);
    GstMapInfo m;
    int x, y, c;

    gst_buffer_map(buf, &m, GST_MAP_WRITE);
    memset(m.data, 0xEE, m.size);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            for (c = 0; c < 4; c++)
                m.data[y * s + x * 4 + c] = pix(x, y, c);
    gst_buffer_unmap(buf, &m);
    if (stride) {
        gsize offset[GST_VIDEO_MAX_PLANES] = {0};
        gint strides[GST_VIDEO_MAX_PLANES] = {stride};
        gst_buffer_add_video_meta_full(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, W, H,
                                       1, offset, strides);
    }
    return buf;
}

static gboolean packed_equals_pattern(const guint8 *d, int w, int h)
{
    int x, y, c;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            for (c = 0; c < 4; c++)
                if (d[(y * w + x) * 4 + c] != pix(x, y, c))
                    return FALSE;
    return TRUE;
}

static NvBufSurface *system_surface(NvBufSurfaceColorFormat fmt, int w, int h)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = (uint32_t)w;
    p.height = (uint32_t)h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1;
    return s;
}

/* Fills slot 0 with 0xA0 + row so it differs from the raw frame pattern. */
static void fill_surface(NvBufSurface *s)
{
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    uint32_t y;
    __real_NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_WRITE);
    for (y = 0; y < sp->height; y++)
        memset((guint8 *)sp->mappedAddr.addr[0] + (size_t)y * sp->planeParams.pitch[0],
               (int)(0xA0 + y), (size_t)sp->width * 4);
    NvBufSurfaceSyncForDevice(s, 0, 0);
    __real_NvBufSurfaceUnMap(s, 0, 0);
}

static void attach_surface(GstBuffer *buf, NvBufSurface *s)
{
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, NULL);
}

/* ---- tests ---- */

static void test_argument_contract(void)
{
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = (guint8 *)0x1;
    int w = 0, h = 0;

    CHECK(!dsexample_copy_rgba(NULL, caps, 0, &d, &w, &h), "NULL buffer");
    CHECK(!dsexample_copy_rgba(buf, caps, 0, NULL, &w, &h), "NULL data");
    CHECK(!dsexample_copy_rgba(buf, caps, 0, &d, NULL, &h), "NULL width");
    CHECK(!dsexample_copy_rgba(buf, caps, 0, &d, &w, NULL), "NULL height");
    gst_caps_unref(caps);
    gst_buffer_unref(buf);
}

static void test_raw_rgba_is_packed(void)
{
    GstCaps *caps = rgba_caps(W, H);
    int strides[2] = {0, W * 4 + 12};
    int i;

    for (i = 0; i < 2; i++) {
        GstBuffer *buf = raw_frame(strides[i]);
        guint8 *d = NULL;
        int w = 0, h = 0;
        gboolean ok = dsexample_copy_rgba(buf, caps, 0, &d, &w, &h);
        CHECK(ok && w == W && h == H, "raw RGBA frame size");
        CHECK(ok && packed_equals_pattern(d, w, h), "raw RGBA rows packed without padding");
        g_free(d);
        gst_buffer_unref(buf);
    }
    gst_caps_unref(caps);
}

static void test_raw_rejects(void)
{
    GstBuffer *buf = raw_frame(0);
    GstCaps *nv12 = gst_caps_from_string("video/x-raw,format=NV12,width=8,height=4");
    GstCaps *audio = gst_caps_from_string("audio/x-raw");
    GstCaps *big = rgba_caps(W * 4, H * 4);
    GstCaps *caps = rgba_caps(W, H);
    GstBuffer *narrow = gst_buffer_new_allocate(NULL, (gsize)W * 4 * H, NULL);
    gsize offset[GST_VIDEO_MAX_PLANES] = {0};
    gint strides[GST_VIDEO_MAX_PLANES] = {W * 4 - 4};
    guint8 *d = NULL;
    int w = 0, h = 0;

    CHECK(!dsexample_copy_rgba(buf, NULL, 0, &d, &w, &h) && !d, "no caps, no pixels");
    CHECK(!dsexample_copy_rgba(buf, audio, 0, &d, &w, &h) && !d, "non-video caps");
    CHECK(!dsexample_copy_rgba(buf, nv12, 0, &d, &w, &h) && !d, "NV12 is not RGBA");
    CHECK(!dsexample_copy_rgba(buf, big, 0, &d, &w, &h) && !d, "buffer smaller than caps frame");
    gst_buffer_add_video_meta_full(narrow, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, W, H,
                                   1, offset, strides);
    CHECK(!dsexample_copy_rgba(narrow, caps, 0, &d, &w, &h) && !d,
          "row stride shorter than width*4");
    gst_buffer_unref(narrow);
    gst_caps_unref(caps);
    gst_caps_unref(big);
    gst_caps_unref(audio);
    gst_caps_unref(nv12);
    gst_buffer_unref(buf);
}

static void test_surface_slot_preferred(void)
{
    NvBufSurface *s = system_surface(NVBUF_COLOR_FORMAT_RGBA, 6, 3);
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = NULL;
    int w = 0, h = 0;
    gboolean ok;

    CHECK(s != NULL, "system RGBA surface");
    if (!s)
        return;
    fill_surface(s);
    attach_surface(buf, s);
    g_maps = g_unmaps = 0;
    ok = dsexample_copy_rgba(buf, caps, 0, &d, &w, &h);
    CHECK(ok && w == 6 && h == 3, "surface slot size wins over caps");
    CHECK(ok && d[0] == 0xA0 && d[6 * 4 * 2 + 5] == 0xA2 && d[6 * 4 * 3 - 1] == 0xA2,
          "surface slot pixels, packed");
    CHECK(g_maps == 1 && g_unmaps == 1, "slot mapped once and unmapped");
    g_free(d);

    /* Out-of-range slot: there is no such surface, so the buffer's own frame. */
    d = NULL;
    ok = dsexample_copy_rgba(buf, caps, 1, &d, &w, &h);
    CHECK(ok && w == W && packed_equals_pattern(d, w, h), "slot past batchSize uses raw frame");
    g_free(d);
    d = NULL;
    ok = dsexample_copy_rgba(buf, caps, -1, &d, &w, &h);
    CHECK(ok && w == W && packed_equals_pattern(d, w, h), "negative slot uses raw frame");
    g_free(d);

    gst_buffer_unref(buf);
    gst_caps_unref(caps);
    NvBufSurfaceDestroy(s);
}

/* A surface slot that cannot give RGBA pixels falls back to the buffer frame. */
static void expect_fallback(NvBufSurface *s, int faults, const char *what)
{
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = NULL;
    int w = 0, h = 0;
    gboolean ok;

    attach_surface(buf, s);
    g_faults = faults;
    g_maps = g_unmaps = 0;
    ok = dsexample_copy_rgba(buf, caps, 0, &d, &w, &h);
    g_faults = 0;
    CHECK(ok && w == W && h == H && packed_equals_pattern(d, w, h), what);
    CHECK(g_maps == g_unmaps, "every successful map is unmapped");
    g_free(d);
    gst_caps_unref(caps);
    gst_buffer_unref(buf);
}

static void test_surface_fallbacks(void)
{
    NvBufSurface *rgba = system_surface(NVBUF_COLOR_FORMAT_RGBA, 6, 3);
    NvBufSurface *nv12 = system_surface(NVBUF_COLOR_FORMAT_NV12, 6, 4);
    NvBufSurface hand;
    NvBufSurfaceParams hand_params;
    guint8 store[6 * 3 * 4];
    uint32_t width;

    CHECK(rgba && nv12, "system surfaces");
    if (!rgba || !nv12)
        return;
    fill_surface(rgba);
    expect_fallback(nv12, 0, "NV12 slot falls back to the RGBA frame");
    expect_fallback(rgba, MAP_FAIL, "NvBufSurfaceMap failure falls back");
    expect_fallback(rgba, SYNC_FAIL, "NvBufSurfaceSyncForCpu failure falls back");
    expect_fallback(rgba, MAP_NOADDR, "slot without a CPU address falls back");
    width = rgba->surfaceList[0].width;
    rgba->surfaceList[0].width = rgba->surfaceList[0].planeParams.pitch[0] / 4 + 1;
    expect_fallback(rgba, 0, "slot pitch shorter than width*4 falls back");
    rgba->surfaceList[0].width = width;

    /* A zero-sized RGBA descriptor never reaches NvBufSurfaceMap. */
    memset(&hand, 0, sizeof(hand));
    memset(&hand_params, 0, sizeof(hand_params));
    hand.batchSize = 1;
    hand.numFilled = 1;
    hand.memType = NVBUF_MEM_SYSTEM;
    hand.surfaceList = &hand_params;
    hand_params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    hand_params.dataPtr = store;
    expect_fallback(&hand, 0, "empty RGBA slot falls back");

    NvBufSurfaceDestroy(nv12);
    NvBufSurfaceDestroy(rgba);
}

static void test_unmap_failure_fails_copy(void)
{
    NvBufSurface *s = system_surface(NVBUF_COLOR_FORMAT_RGBA, 6, 3);
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = (guint8 *)0x1;
    int w = 0, h = 0;

    if (!s) {
        CHECK(FALSE, "system surface");
        return;
    }
    attach_surface(buf, s);
    g_faults = UNMAP_FAIL;
    CHECK(!dsexample_copy_rgba(buf, caps, 0, &d, &w, &h), "NvBufSurfaceUnMap failure fails");
    g_faults = 0;
    CHECK(d == NULL, "no pixels returned when unmap fails");
    gst_caps_unref(caps);
    gst_buffer_unref(buf);
    NvBufSurfaceDestroy(s);
}

/* NVBUF_MEM_CUDA_DEVICE slots are staged through HIP. Descriptors that are
 * not one tightly bounded RGBA plane are refused before any device call. */
static void test_device_slot_validation(void)
{
    static guint8 store[64 * 4 * 4];
    NvBufSurface s;
    NvBufSurfaceParams p;
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    int i;

    for (i = 0; i < 9; i++) {
        guint8 *d = NULL;
        int w = 0, h = 0;
        gboolean ok;
        memset(&s, 0, sizeof(s));
        memset(&p, 0, sizeof(p));
        s.batchSize = 1;
        s.numFilled = 1;
        s.memType = NVBUF_MEM_CUDA_DEVICE;
        s.surfaceList = &p;
        p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        p.width = 4;
        p.height = 4;
        p.pitch = 64;
        p.dataPtr = store;
        p.dataSize = sizeof(store);
        switch (i) {
            case 0:
                p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
                break;
            case 1:
                p.planeParams.num_planes = 2;
                break;
            case 2:
                p.width = 0;
                break;
            case 3:
                p.height = 0;
                break;
            case 4:
                p.width = 8193;
                break;
            case 5:
                p.height = 8193;
                break;
            case 6:
                p.pitch = 12;
                break;
            case 7:
                p.dataPtr = NULL;
                break;
            case 8:
                p.dataSize = 64;
                break;
        }
        attach_surface(buf, &s);
        ok = dsexample_copy_rgba(buf, caps, 0, &d, &w, &h);
        CHECK(!ok && d == NULL, "invalid device slot is refused, no raw fallback");
    }
    gst_caps_unref(caps);
    gst_buffer_unref(buf);
}

/* A well-formed device slot: HIP copies it, or the copy fails cleanly (no HIP
 * runtime or no device on this host). Never a partial result. Without a HIP
 * runtime it is always refused. */
static void test_device_slot_copy(void)
{
    static guint8 store[4 * 16 * 4];
    NvBufSurface s;
    NvBufSurfaceParams p;
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = NULL;
    int w = 0, h = 0;
    gboolean ok;

    memset(store, 0x5A, sizeof(store));
    memset(&s, 0, sizeof(s));
    memset(&p, 0, sizeof(p));
    s.batchSize = 1;
    s.numFilled = 1;
    s.memType = NVBUF_MEM_CUDA_DEVICE;
    s.surfaceList = &p;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.width = 4;
    p.height = 4;
    p.planeParams.num_planes = 1;
    p.planeParams.pitch[0] = 64;
    p.dataPtr = store;
    attach_surface(buf, &s);
    ok = dsexample_copy_rgba(buf, caps, 0, &d, &w, &h);
    CHECK(ok ? (w == 4 && h == 4 && d && d[0] == 0x5A && d[63] == 0x5A) : d == NULL,
          "device slot copied whole or refused");
    CHECK(!(g_no_hip && ok), "no HIP runtime: device slot refused");
    g_free(d);
    gst_caps_unref(caps);
    gst_buffer_unref(buf);
}

static void test_hip_stub_and_blur(void)
{
    static guint8 store0[4 * 16 * 4];
    static guint8 store1[4 * 16 * 4];
    NvBufSurface s;
    NvBufSurfaceParams p[2];
    GstBuffer *buf = raw_frame(0);
    GstCaps *caps = rgba_caps(W, H);
    guint8 *d = NULL;
    int w = 0, h = 0;

    memset(store0, 0x5A, sizeof store0);
    memset(store1, 0x6B, sizeof store1);
    memset(&s, 0, sizeof s);
    memset(p, 0, sizeof p);
    s.batchSize = 2;
    s.numFilled = 2;
    s.memType = NVBUF_MEM_CUDA_DEVICE;
    s.surfaceList = p;
    for (int i = 0; i < 2; i++) {
        p[i].colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        p[i].width = 4;
        p[i].height = 4;
        p[i].planeParams.num_planes = 1;
        p[i].planeParams.pitch[0] = 16;
        p[i].dataPtr = i == 0 ? store0 : store1;
        p[i].dataSize = sizeof store0;
    }
    attach_surface(buf, &s);

    g_fail_set_device = 1;
    CHECK(!dsexample_copy_rgba(buf, caps, 0, &d, &w, &h) && d == NULL,
          "hipSetDevice failure refuses device copy");
    g_fail_set_device = 0;

    g_fail_d2h = 1;
    CHECK(!dsexample_copy_rgba(buf, caps, 0, &d, &w, &h) && d == NULL,
          "hipMemcpy D2H failure refuses device copy");
    g_fail_d2h = 0;

    CHECK(dsexample_copy_rgba(buf, caps, 0, &d, &w, &h) && w == 4 && h == 4 && d && d[0] == 0x5A,
          "stubbed HIP D2H copies device slot");
    g_free(d);

    if (dsexample_opencv_enabled()) {
        /* No batch meta: no-op success. */
        GstBuffer *raw = raw_frame(0);
        CHECK(dsexample_blur_buffer(raw, caps), "blur without batch meta is a no-op");

        /* Batch with NULL frame entry and a frame with zero objects -> !any && opened. */
        NvDsBatchMeta *batch = nvds_create_batch_meta(2);
        NvDsFrameMeta *fm0 = nvds_acquire_frame_meta_from_pool(batch);
        fm0->batch_id = 0;
        nvds_add_frame_meta_to_batch(batch, fm0);
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
        gst_buffer_add_nvds_meta(raw, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
        CHECK(dsexample_blur_buffer(raw, caps), "frame with no objects closes cleanly");
        CHECK(!dsexample_blur_buffer(raw, NULL), "blur fails when view cannot open");
        batch->frame_meta_list = g_list_remove(batch->frame_meta_list, NULL);

        /* Object edge cases: NULL entry, invalid rect, clipped rect, 1x1 tiny ROI. */
        NvDsObjectMeta *o_bad = nvds_acquire_obj_meta_from_pool(batch);
        o_bad->rect_params.left = 0.f;
        o_bad->rect_params.top = 0.f;
        o_bad->rect_params.width = 0.f;
        o_bad->rect_params.height = 4.f;
        nvds_add_obj_meta_to_frame(fm0, o_bad, NULL);

        NvDsObjectMeta *o_tiny = nvds_acquire_obj_meta_from_pool(batch);
        o_tiny->rect_params.left = 1.f;
        o_tiny->rect_params.top = 1.f;
        o_tiny->rect_params.width = 1.f;
        o_tiny->rect_params.height = 1.f;
        nvds_add_obj_meta_to_frame(fm0, o_tiny, NULL);

        NvDsObjectMeta *o_clip = nvds_acquire_obj_meta_from_pool(batch);
        o_clip->rect_params.left = -2.f;
        o_clip->rect_params.top = -2.f;
        o_clip->rect_params.width = 20.f;
        o_clip->rect_params.height = 20.f;
        nvds_add_obj_meta_to_frame(fm0, o_clip, NULL);

        fm0->obj_meta_list = g_list_prepend(fm0->obj_meta_list, NULL);
        CHECK(dsexample_blur_buffer(raw, caps), "edge-case objects blur cleanly");

        /* OpenCV allocation failure throws cv::Exception and fails cleanly. */
        dsexample_test_set_cv_alloc_fail(1);
        CHECK(!dsexample_blur_buffer(raw, caps), "OpenCV cv::Exception fails blur cleanly");
        dsexample_test_set_cv_alloc_fail(0);

        fm0->obj_meta_list = g_list_remove(fm0->obj_meta_list, NULL);
        gst_buffer_unref(raw);

        /* Multi-slot device batch where H2D writeback fails on slot switch. */
        NvDsBatchMeta *dev_batch = nvds_create_batch_meta(2);
        NvDsFrameMeta *df0 = nvds_acquire_frame_meta_from_pool(dev_batch);
        NvDsFrameMeta *df1 = nvds_acquire_frame_meta_from_pool(dev_batch);
        NvDsObjectMeta *do0 = nvds_acquire_obj_meta_from_pool(dev_batch);
        df0->batch_id = 0;
        df1->batch_id = 1;
        do0->rect_params.left = 0.f;
        do0->rect_params.top = 0.f;
        do0->rect_params.width = 4.f;
        do0->rect_params.height = 4.f;
        nvds_add_obj_meta_to_frame(df0, do0, NULL);
        nvds_add_frame_meta_to_batch(dev_batch, df0);
        nvds_add_frame_meta_to_batch(dev_batch, df1);
        gst_buffer_add_nvds_meta(buf, dev_batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
        g_fail_h2d = 1;
        CHECK(!dsexample_blur_buffer(buf, caps),
              "device H2D writeback failure fails blur on batch slot switch");
        g_fail_h2d = 0;
    }

    gst_caps_unref(caps);
    gst_buffer_unref(buf);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_no_hip = argc > 1 && strcmp(argv[1], "no-hip-runtime") == 0;
    g_hip_stub = argc > 1 && strcmp(argv[1], "hip-stub") == 0;
    if (g_hip_stub) {
        g_unsetenv("HIP_LIB");
        test_hip_stub_and_blur();
        if (g_fail) {
            fprintf(stderr, "%d checks failed\n", g_fail);
            return 1;
        }
        printf("dsexample_rgba hip-stub: all checks passed\n");
        return 0;
    }
    /* HIP_LIB names the runtime to load first; a missing file falls back to
     * the default library names. Set before the first device slot. */
    g_setenv("HIP_LIB", "/nonexistent/libamdhip64.so", TRUE);
    test_argument_contract();
    test_raw_rgba_is_packed();
    test_raw_rejects();
    test_surface_slot_preferred();
    test_surface_fallbacks();
    test_unmap_failure_fails_copy();
    test_device_slot_validation();
    test_device_slot_copy();
    test_device_slot_copy();
    CHECK(!dsexample_blur_buffer(NULL, NULL), "blur of no buffer fails");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("dsexample_rgba: all checks passed\n");
    return 0;
}
