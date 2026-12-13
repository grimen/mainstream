/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultistreamtiler compose-path selection and output-surface reuse.
 * The selection follows the element's documented properties: compute-hw
 * (0 auto, 1 GPU without host fallback, 2 VIC = host here) and
 * nvbuf-memory-type (auto composes on the device for default and
 * cuda-device). Only a CUDA_DEVICE input batch can be composed on the device.
 * The pool is exercised with system-memory surfaces: its reuse rules do not
 * depend on where the pixels live. nvbuf_surface_ref_internal and
 * gst_memory_new_wrapped are wrapped to inject failures.
 */
#include <stdio.h>
#include <string.h>

#include "tiler_blit.h"
#include "tiler_output.h"
#include "nvbufsurface_priv.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_ref_fail;
int __real_nvbuf_surface_ref_internal(NvBufSurface *s);
int __wrap_nvbuf_surface_ref_internal(NvBufSurface *s)
{
    if (g_ref_fail) {
        g_ref_fail--;
        return -1;
    }
    return __real_nvbuf_surface_ref_internal(s);
}

static int g_wrap_fail;
GstMemory *__real_gst_memory_new_wrapped(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                         gsize offset, gsize size, gpointer user_data,
                                         GDestroyNotify notify);
GstMemory *__wrap_gst_memory_new_wrapped(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                         gsize offset, gsize size, gpointer user_data,
                                         GDestroyNotify notify)
{
    if (g_wrap_fail) {
        g_wrap_fail--;
        return NULL;
    }
    return __real_gst_memory_new_wrapped(flags, data, maxsize, offset, size, user_data, notify);
}

static unsigned refs_of(NvBufSurface *s)
{
    NvBufBatch *b = nvbuf_batch_from_pub(s);
    return b ? __atomic_load_n(&b->refs, __ATOMIC_ACQUIRE) : 0;
}

static void test_select_path(void)
{
    NvBufSurface dev;
    NvBufSurface sys;
    memset(&dev, 0, sizeof(dev));
    memset(&sys, 0, sizeof(sys));
    dev.memType = NVBUF_MEM_CUDA_DEVICE;
    sys.memType = NVBUF_MEM_SYSTEM;

    CHECK(gst_nv_tiler_select_path(0, 0, NULL) == GST_NV_TILER_PATH_HOST,
          "no input surface: host blit");
    CHECK(gst_nv_tiler_select_path(1, 0, &sys) == GST_NV_TILER_PATH_HOST,
          "system-memory batch: host blit even with compute-hw=1");
    CHECK(gst_nv_tiler_select_path(0, 0, &dev) == GST_NV_TILER_PATH_DEVICE,
          "auto + default memory: device compose with host fallback");
    CHECK(gst_nv_tiler_select_path(0, 2, &dev) == GST_NV_TILER_PATH_DEVICE,
          "auto + cuda-device: device compose with host fallback");
    for (gint mem = 1; mem <= 4; mem++) {
        if (mem == 2)
            continue;
        CHECK(gst_nv_tiler_select_path(0, mem, &dev) == GST_NV_TILER_PATH_HOST,
              "auto + pinned/unified/surface-array: host blit");
    }
    CHECK(gst_nv_tiler_select_path(1, 1, &dev) == GST_NV_TILER_PATH_DEVICE_ONLY,
          "compute-hw=1 ignores nvbuf-memory-type and never host-blits");
    CHECK(gst_nv_tiler_select_path(2, 2, &dev) == GST_NV_TILER_PATH_HOST,
          "compute-hw=2 (VIC) is the host blit");
}

static void test_output_params(void)
{
    NvBufSurfaceCreateParams p;
    CHECK(gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_RGBA, 1920, 1080, 3, &p),
          "RGBA output params");
    CHECK(p.memType == NVBUF_MEM_CUDA_DEVICE && p.width == 1920 && p.height == 1080 &&
              p.gpuId == 3 && p.colorFormat == NVBUF_COLOR_FORMAT_RGBA &&
              p.layout == NVBUF_LAYOUT_PITCH,
          "device surface of the output size, format and gpu-id");
    CHECK(p.isContiguous, "linear device storage, not a VA image");
    CHECK(gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_NV12, 64, 32, 0, &p) &&
              p.colorFormat == NVBUF_COLOR_FORMAT_NV12,
          "NV12 output params");
    CHECK(!gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_GRAY8, 64, 32, 0, &p),
          "format outside the pad templates is refused");
    CHECK(!gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_RGBA, 0, 32, 0, &p), "zero width");
    CHECK(!gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_RGBA, 64, 0, 0, &p), "zero height");
    CHECK(!gst_nv_tiler_output_params(NVBUF_COLOR_FORMAT_RGBA, 64, 32, 0, NULL), "no output");
}

static NvBufSurfaceCreateParams sys_params(NvBufSurfaceColorFormat fmt, guint w, guint h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    p.isContiguous = true;
    return p;
}

static void test_pool_reuses_released_surface(void)
{
    GstNvTilerSurfacePool pool;
    memset(&pool, 0, sizeof(pool));
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 64, 32);
    uint32_t live = nvbuf_surface_live_count();

    NvBufSurface *a = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(a != NULL, "first acquire creates a surface");
    CHECK(a && a->batchSize == 1 && a->surfaceList[0].width == 64 &&
              a->surfaceList[0].height == 32 &&
              a->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_RGBA,
          "one slot of the requested size and format");
    CHECK(a && refs_of(a) == 2, "pool and caller each hold a reference");
    /* A downstream holder still uses a: the next frame needs another surface. */
    NvBufSurface *b = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(b != NULL && b != a, "a surface still held downstream is not reused");
    NvBufSurfaceDestroy(a);
    CHECK(a && refs_of(a) == 1, "released surface keeps the pool reference");
    NvBufSurface *c = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(c == a, "released surface is reused for the next frame");
    CHECK(nvbuf_surface_live_count() == live + 2, "no surface allocated on reuse");
    NvBufSurfaceDestroy(b);
    NvBufSurfaceDestroy(c);
    gst_nv_tiler_pool_clear(&pool);
    CHECK(pool.n == 0, "clear drops every pooled surface");
    CHECK(nvbuf_surface_live_count() == live, "clear frees the free surfaces");
}

static void test_pool_drops_stale_surface(void)
{
    GstNvTilerSurfacePool pool;
    memset(&pool, 0, sizeof(pool));
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 64, 32);
    NvBufSurface *a = gst_nv_tiler_pool_acquire(&pool, &p);
    NvBufSurfaceDestroy(a);
    /* The output caps changed size: the free old-size surface is dropped. */
    NvBufSurfaceCreateParams q = sys_params(NVBUF_COLOR_FORMAT_RGBA, 32, 32);
    NvBufSurface *b = gst_nv_tiler_pool_acquire(&pool, &q);
    CHECK(b && b->surfaceList[0].width == 32, "new size after a resize");
    CHECK(pool.n == 1 && pool.slot[0] == b, "stale surface left the pool");
    NvBufSurfaceDestroy(b);
    /* Format change. */
    NvBufSurfaceCreateParams r = sys_params(NVBUF_COLOR_FORMAT_NV12, 32, 32);
    NvBufSurface *c = gst_nv_tiler_pool_acquire(&pool, &r);
    CHECK(c && c->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12, "new format");
    CHECK(pool.n == 1, "old-format surface left the pool");
    NvBufSurfaceDestroy(c);
    /* A held surface of an old size is kept until it is free. */
    NvBufSurface *held = gst_nv_tiler_pool_acquire(&pool, &r);
    NvBufSurface *d = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(d && d != held && pool.n == 2, "held stale surface is not dropped while in use");
    NvBufSurfaceDestroy(held);
    NvBufSurfaceDestroy(d);
    gst_nv_tiler_pool_clear(&pool);
    CHECK(nvbuf_surface_live_count() == live, "every surface freed");
}

static void test_pool_full(void)
{
    GstNvTilerSurfacePool pool;
    memset(&pool, 0, sizeof(pool));
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 16, 16);
    NvBufSurface *held[GST_NV_TILER_POOL_MAX];
    for (guint i = 0; i < GST_NV_TILER_POOL_MAX; i++)
        held[i] = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(pool.n == GST_NV_TILER_POOL_MAX, "pool fills up");
    NvBufSurface *extra = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(extra != NULL, "a frame still gets a surface when every pooled one is held");
    CHECK(extra && refs_of(extra) == 1, "the overflow surface belongs to the caller alone");
    NvBufSurfaceDestroy(extra);
    CHECK(nvbuf_surface_live_count() == live + GST_NV_TILER_POOL_MAX,
          "overflow surface freed by its holder");
    for (guint i = 0; i < GST_NV_TILER_POOL_MAX; i++)
        NvBufSurfaceDestroy(held[i]);
    gst_nv_tiler_pool_clear(&pool);
    CHECK(nvbuf_surface_live_count() == live, "every surface freed");
}

static void test_pool_clear_while_held(void)
{
    GstNvTilerSurfacePool pool;
    memset(&pool, 0, sizeof(pool));
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 16, 16);
    NvBufSurface *a = gst_nv_tiler_pool_acquire(&pool, &p);
    gst_nv_tiler_pool_clear(&pool);
    CHECK(a && refs_of(a) == 1, "a surface held downstream survives the pool");
    CHECK(a && a->surfaceList[0].width == 16, "and stays usable");
    NvBufSurfaceDestroy(a);
    CHECK(nvbuf_surface_live_count() == live, "freed by its last holder");
    gst_nv_tiler_pool_clear(NULL);
}

static void test_pool_faults(void)
{
    GstNvTilerSurfacePool pool;
    memset(&pool, 0, sizeof(pool));
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 16, 16);
    NvBufSurfaceCreateParams bad = sys_params(NVBUF_COLOR_FORMAT_INVALID, 16, 16);

    CHECK(gst_nv_tiler_pool_acquire(NULL, &p) == NULL, "no pool");
    CHECK(gst_nv_tiler_pool_acquire(&pool, NULL) == NULL, "no params");
    CHECK(gst_nv_tiler_pool_acquire(&pool, &bad) == NULL, "allocation failure is reported");
    CHECK(pool.n == 0, "nothing pooled after an allocation failure");

    /* The pool cannot take its own reference: the surface still serves this
     * frame, owned by the caller only. */
    g_ref_fail = 1;
    NvBufSurface *a = gst_nv_tiler_pool_acquire(&pool, &p);
    CHECK(a != NULL && pool.n == 0, "unpooled surface when the pool reference fails");
    CHECK(a && refs_of(a) == 1, "caller owns the only reference");
    NvBufSurfaceDestroy(a);

    /* Reusing a pooled surface cannot take the caller's reference. */
    NvBufSurface *b = gst_nv_tiler_pool_acquire(&pool, &p);
    NvBufSurfaceDestroy(b);
    g_ref_fail = 1;
    CHECK(gst_nv_tiler_pool_acquire(&pool, &p) == NULL, "reuse reference failure is reported");
    CHECK(pool.n == 1 && refs_of(pool.slot[0]) == 1, "pooled surface left untouched");
    gst_nv_tiler_pool_clear(&pool);
    CHECK(nvbuf_surface_live_count() == live, "every surface freed");
}

/* DeepStream NVMM buffers carry the NvBufSurface descriptor as their memory
 * (gst-nvimage/gstnvimagedec.cpp maps such a buffer as an NvBufSurface). */
static void test_attach_descriptor(void)
{
    uint32_t live = nvbuf_surface_live_count();
    NvBufSurfaceCreateParams p = sys_params(NVBUF_COLOR_FORMAT_RGBA, 16, 16);
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "surface");
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    CHECK(gst_nv_tiler_attach_descriptor(buf, s), "attach descriptor");
    CHECK(gst_buffer_n_memory(buf) == 1 && gst_buffer_get_size(buf) == sizeof(NvBufSurface),
          "the only memory is the descriptor");
    GstMapInfo map;
    CHECK(gst_buffer_map(buf, &map, GST_MAP_READ), "map descriptor");
    CHECK(map.data == (guint8 *)s, "memory maps to the surface descriptor");
    gst_buffer_unmap(buf, &map);
    CHECK(gst_nv_tiler_peek_surface(buf) == s, "qdata names the surface");
    /* A shallow copy shares the memory (and its reference), not the qdata. */
    GstBuffer *copy = gst_buffer_copy(buf);
    gst_buffer_unref(buf);
    CHECK(nvbuf_surface_live_count() == live + 1, "the copy keeps the surface alive");
    CHECK(gst_nv_tiler_peek_surface(copy) == s, "the copy still describes the surface");
    gst_buffer_unref(copy);
    CHECK(nvbuf_surface_live_count() == live, "the last holder frees the surface");

    s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "surface");
    CHECK(!gst_nv_tiler_attach_descriptor(NULL, s), "no buffer");
    CHECK(nvbuf_surface_live_count() == live, "reference released without a buffer");
    CHECK(!gst_nv_tiler_attach_descriptor(NULL, NULL), "nothing to attach");

    s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "surface");
    buf = gst_buffer_new_allocate(NULL, 64, NULL);
    g_wrap_fail = 1;
    CHECK(!gst_nv_tiler_attach_descriptor(buf, s), "memory allocation failure is reported");
    CHECK(gst_buffer_get_size(buf) == 64 && gst_nv_tiler_peek_surface(buf) == NULL,
          "buffer unchanged after a failure");
    CHECK(nvbuf_surface_live_count() == live, "reference released after a failure");
    gst_buffer_unref(buf);
}

int main(void)
{
    gst_init(NULL, NULL);
    test_select_path();
    test_output_params();
    test_pool_reuses_released_surface();
    test_pool_drops_stale_surface();
    test_pool_full();
    test_pool_clear_while_held();
    test_pool_faults();
    test_attach_descriptor();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler_output: all checks passed\n");
    return 0;
}
