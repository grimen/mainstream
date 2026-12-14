/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvmultistreamtiler:
 * plugin module registration, tiler_blit NULL/unsupported/clamp/map-fail paths,
 * tile_geom sub-1 clamping, custom_pixels overflow and sub-1 rounding, NULL
 * obj_meta node skipping, device_compose failure cascade (invalid custom tile,
 * unsupported output format, pool acquire NULL), zero property clamps, invalid
 * property IDs, set_caps / transform_size / transform_caps error paths, and
 * outbuf map failure.
 */
#include "gstnvdsmeta.h"
#include "gstnvmultistreamtiler.h"
#include "nvbufsurface.h"
#include "tiler_blit.h"
#include "tiler_hip.h"
#include "tiler_output.h"

#include <dlfcn.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdint.h>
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

typedef struct {
    uint32_t sourceId;
    float x, y, width, height;
} CustomTile;

typedef struct {
    CustomTile *tiles;
    uint32_t length;
} CustomTileCfg;

static int g_fail_buf_map = 0;
static int g_fail_vf_map = 0;
static int g_fail_surf_map = 0;
static int g_fail_pool_acquire = 0;

gboolean __real_gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map) {
        g_fail_buf_map = 0;
        return FALSE;
    }
    return __real_gst_buffer_map(buf, info, flags);
}

gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info, GstBuffer *buf,
                                    GstMapFlags flags)
{
    if (g_fail_vf_map) {
        g_fail_vf_map = 0;
        return FALSE;
    }
    return __real_gst_video_frame_map(frame, info, buf, flags);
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

NvBufSurface *__real_gst_nv_tiler_pool_acquire(GstNvTilerSurfacePool *pool,
                                               const NvBufSurfaceCreateParams *params);
NvBufSurface *__wrap_gst_nv_tiler_pool_acquire(GstNvTilerSurfacePool *pool,
                                               const NvBufSurfaceCreateParams *params)
{
    if (g_fail_pool_acquire) {
        g_fail_pool_acquire = 0;
        return NULL;
    }
    return __real_gst_nv_tiler_pool_acquire(pool, params);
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
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvmultistreamtiler_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvmultistreamtiler_register");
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

static void test_tiler_blit_edges(void)
{
    NvBufSurfaceColorFormat cfmt;
    CHECK(!gst_nv_tiler_format_to_nvbuf(GST_VIDEO_FORMAT_RGBA, NULL), "fmt_to_nvbuf NULL out");
    CHECK(!gst_nv_tiler_format_to_nvbuf(GST_VIDEO_FORMAT_RGB, &cfmt), "fmt_to_nvbuf RGB invalid");

    /* peek_surface NULL (57) & sizeof(NvBufSurface) map fail (70). */
    CHECK(gst_nv_tiler_peek_surface(NULL) == NULL, "peek_surface(NULL)");
    GstBuffer *sb = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
    g_fail_buf_map = 1;
    CHECK(gst_nv_tiler_peek_surface(sb) == NULL, "peek_surface map fail (70)");
    gst_buffer_unref(sb);

    /* attach_surface NULL (80). */
    gst_nv_tiler_attach_surface(NULL, NULL);

    /* clear_frame NULL (109) & NULL plane data (117). */
    CHECK(!gst_nv_tiler_clear_frame(NULL), "clear_frame(NULL)");
    GstVideoInfo vi_rgba, vi_nv12, vi_rgb;
    gst_video_info_set_format(&vi_rgba, GST_VIDEO_FORMAT_RGBA, 8, 8);
    gst_video_info_set_format(&vi_nv12, GST_VIDEO_FORMAT_NV12, 8, 8);
    gst_video_info_set_format(&vi_rgb, GST_VIDEO_FORMAT_RGB, 8, 8);
    GstBuffer *b_rgba = gst_buffer_new_allocate(NULL, vi_rgba.size, NULL);
    GstBuffer *b_nv12 = gst_buffer_new_allocate(NULL, vi_nv12.size, NULL);
    GstBuffer *b_rgb = gst_buffer_new_allocate(NULL, vi_rgb.size, NULL);
    GstVideoFrame f_rgba, f_nv12, f_rgb;
    CHECK(__real_gst_video_frame_map(&f_rgba, &vi_rgba, b_rgba, GST_MAP_READWRITE), "map rgba");
    CHECK(__real_gst_video_frame_map(&f_nv12, &vi_nv12, b_nv12, GST_MAP_READWRITE), "map nv12");
    CHECK(__real_gst_video_frame_map(&f_rgb, &vi_rgb, b_rgb, GST_MAP_READWRITE), "map rgb");

    void *saved = f_rgba.data[0];
    f_rgba.data[0] = NULL;
    CHECK(!gst_nv_tiler_clear_frame(&f_rgba), "clear_frame NULL data (117)");
    CHECK(!gst_nv_tiler_blit_frame_tile(&f_rgba, &f_rgba, 0, 0, 4, 4),
          "blit_frame RGBA NULL data (178)");
    f_rgba.data[0] = saved;

    /* blit_frame_tile error & clamp branches (150, 156, 160, 162, 164, 166, 168, 170, 200, 218). */
    CHECK(!gst_nv_tiler_blit_frame_tile(NULL, &f_rgba, 0, 0, 4, 4), "blit_frame NULL (150)");
    GstVideoFrame zero_f = f_rgba;
    zero_f.info.width = 0;
    CHECK(!gst_nv_tiler_blit_frame_tile(&zero_f, &f_rgba, 0, 0, 4, 4), "blit_frame sw==0 (156)");
    CHECK(!gst_nv_tiler_blit_frame_tile(&f_nv12, &f_rgba, 0, 0, 4, 4), "blit_frame fmt mismatch");
    CHECK(gst_nv_tiler_blit_frame_tile(&f_rgba, &f_rgba, -2, -2, 20, 20),
          "blit_frame clamps ox/oy/tw/th (162,164,166,168)");
    CHECK(!gst_nv_tiler_blit_frame_tile(&f_rgba, &f_rgba, 10, 0, 4, 4),
          "blit_frame ox>=dw fails (170)");
    void *saved_uv = f_nv12.data[1];
    f_nv12.data[1] = NULL;
    CHECK(!gst_nv_tiler_blit_frame_tile(&f_nv12, &f_nv12, 0, 0, 4, 4),
          "blit_frame NV12 NULL uv (200)");
    f_nv12.data[1] = saved_uv;
    CHECK(!gst_nv_tiler_blit_frame_tile(&f_rgb, &f_rgb, 0, 0, 4, 4),
          "blit_frame unsupported RGB (218)");

    /* blit_surface_tile error & clamp branches (235, 264, 283, 291-299, 303, 309). */
    CHECK(!gst_nv_tiler_blit_surface_tile(NULL, 0, &f_rgba, 0, 0, 4, 4), "blit_surf NULL (283)");

    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof cp);
    cp.width = 8;
    cp.height = 8;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *s_rgba = NULL, *s_nv12 = NULL;
    CHECK(NvBufSurfaceCreate(&s_rgba, 1, &cp) == 0 && s_rgba, "create sys rgba");
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    CHECK(NvBufSurfaceCreate(&s_nv12, 1, &cp) == 0 && s_nv12, "create sys nv12");

    CHECK(gst_nv_tiler_blit_surface_tile(s_rgba, 0, &f_rgba, -2, -2, 20, 20),
          "blit_surf clamps ox/oy/tw/th (291,293,295,297)");
    CHECK(!gst_nv_tiler_blit_surface_tile(s_rgba, 0, &f_rgba, 10, 0, 4, 4),
          "blit_surf ox>=dw fails (299)");
    g_fail_surf_map = 1;
    CHECK(!gst_nv_tiler_blit_surface_tile(s_rgba, 0, &f_rgba, 0, 0, 4, 4),
          "blit_surf map fail (303)");

    f_rgba.data[0] = NULL;
    CHECK(!gst_nv_tiler_blit_surface_tile(s_rgba, 0, &f_rgba, 0, 0, 4, 4),
          "blit_mapped_rgba NULL dst (264)");
    f_rgba.data[0] = saved;

    f_nv12.data[0] = NULL;
    CHECK(!gst_nv_tiler_blit_surface_tile(s_nv12, 0, &f_nv12, 0, 0, 4, 4),
          "blit_mapped_nv12 NULL dst (235)");
    f_nv12.data[0] = saved_uv; /* restore non-null before unmap? Actually restore saved y below */

    /* Both surface colorFormat=INVALID and dst format=UNKNOWN -> hits line 309 else ok=FALSE! */
    NvBufSurfaceColorFormat saved_cf = s_rgba->surfaceList[0].colorFormat;
    GstVideoFrame unk_f = f_rgba;
    unk_f.info.finfo = gst_video_format_get_info(GST_VIDEO_FORMAT_UNKNOWN);
    s_rgba->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_INVALID;
    CHECK(!gst_nv_tiler_blit_surface_tile(s_rgba, 0, &unk_f, 0, 0, 4, 4),
          "blit_surf UNKNOWN format hits else FALSE (309)");
    s_rgba->surfaceList[0].colorFormat = saved_cf;

    NvBufSurfaceDestroy(s_rgba);
    NvBufSurfaceDestroy(s_nv12);
    gst_video_frame_unmap(&f_rgb);
    gst_video_frame_unmap(&f_nv12);
    gst_video_frame_unmap(&f_rgba);
    gst_buffer_unref(b_rgb);
    gst_buffer_unref(b_nv12);
    gst_buffer_unref(b_rgba);
}

static void test_element_faults(void)
{
    GstElement *el = gst_element_factory_make("nvmultistreamtiler", "tl-edge");
    CHECK(el != NULL, "create nvmultistreamtiler");
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    /* Direct set_property with 0 for rows(1)/columns(2)/width(3)/height(4) clamps to 1
     * (405, 410, 415, 420), plus invalid prop ID 9999 on set/get (440-441, 482-483). */
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 100, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    g_value_set_uint(&gv, 0u);
    oc->set_property(G_OBJECT(el), 1, &gv, ps);
    oc->set_property(G_OBJECT(el), 2, &gv, ps);
    oc->set_property(G_OBJECT(el), 3, &gv, ps);
    oc->set_property(G_OBJECT(el), 4, &gv, ps);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);

    /* set_caps bad in/out (492, 494), transform_size bad (519), transform_caps NULL (532). */
    GstCaps *bad = gst_caps_from_string("audio/x-raw");
    GstCaps *good = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16");
    gsize outsz = 0;
    CHECK(!btc->set_caps(GST_BASE_TRANSFORM(el), bad, good), "set_caps bad in (492)");
    CHECK(!btc->set_caps(GST_BASE_TRANSFORM(el), good, bad), "set_caps bad out (494)");
    CHECK(!btc->transform_size(GST_BASE_TRANSFORM(el), GST_PAD_SINK, good, 16, bad, &outsz),
          "transform_size bad othercaps (519)");
    CHECK(btc->transform_caps(GST_BASE_TRANSFORM(el), GST_PAD_SINK, NULL, NULL) == NULL,
          "transform_caps NULL (532)");
    gst_caps_unref(bad);

    /* tile_geom tw<1, th<1 clamping (158, 160): width=1, height=1, rows=4, columns=4. */
    g_object_set(el, "rows", 4u, "columns", 4u, "width", 1u, "height", 1u, NULL);
    GstCaps *c1 = gst_caps_from_string("video/x-raw,format=RGBA,width=1,height=1");
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), good, c1), "set_caps 1x1");
    GstBuffer *in16 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    GstBuffer *out1 = gst_buffer_new_allocate(NULL, 4, NULL);
    CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out1) == GST_FLOW_OK,
          "tile_geom sub-1 clamp (158, 160)");
    gst_buffer_unref(out1);
    gst_caps_unref(c1);

    /* Host transform outbuf map fail (599) + transform_batch_meta NULL obj node (284). */
    g_object_set(el, "rows", 1u, "columns", 1u, "width", 16u, "height", 16u, NULL);
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), good, good), "set_caps 16x16");
    GstBuffer *out16 = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    g_fail_vf_map = 1;
    CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
          "outbuf map fail (599)");

    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->source_id = 0;
    fm->pipeline_width = 16;
    fm->pipeline_height = 16;
    fm->obj_meta_list = g_list_prepend(fm->obj_meta_list, NULL);
    nvds_add_frame_meta_to_batch(bm, fm);
    gst_buffer_add_nvds_meta(out16, bm, NULL, NULL, NULL);
    CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_OK,
          "transform_batch_meta skips NULL obj node (284)");
    fm->obj_meta_list = g_list_remove_all(fm->obj_meta_list, NULL);
    nvds_destroy_batch_meta(bm);

    /* custom_pixels edges:
     * 1) sub-1 rounding (tw < 1 -> line 201): width=10, height=10, tile 0.01x0.01
     * 2) > INT_MAX overflow (line 195): width=0x90000000, tile x=0.9, w=0.05 */
    CustomTile t_small = {0, 0.0f, 0.0f, 0.01f, 0.01f};
    CustomTileCfg cfg_small = {&t_small, 1};
    g_object_set(el, "width", 10u, "height", 10u, "custom-tile-config", &cfg_small, NULL);
    CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
          "custom_pixels tw<1 fails (201)");

    CustomTile t_big = {0, 0.9f, 0.0f, 0.05f, 0.5f};
    CustomTileCfg cfg_big = {&t_big, 1};
    g_value_set_uint(&gv, 0x90000000u);
    oc->set_property(G_OBJECT(el), 3 /* PROP_WIDTH */, &gv, ps);
    g_object_set(el, "custom-tile-config", &cfg_big, NULL);
    CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
          "custom_pixels >INT_MAX fails (195)");
    g_object_set(el, "width", 16u, "height", 16u, "custom-tile-config", NULL, NULL);

    /* Device compose failure paths (335, 338, 341) when HIP is available! */
    if (gst_nv_tiler_hip_available()) {
        NvBufSurfaceCreateParams dp;
        memset(&dp, 0, sizeof dp);
        dp.width = 16;
        dp.height = 16;
        dp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        dp.layout = NVBUF_LAYOUT_PITCH;
        dp.memType = NVBUF_MEM_CUDA_DEVICE;
        NvBufSurface *ds = NULL;
        if (NvBufSurfaceCreate(&ds, 1, &dp) == 0 && ds && ds->memType == NVBUF_MEM_CUDA_DEVICE) {
            ds->numFilled = 1;
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(in16),
                                      g_quark_from_static_string("nvbufsurface"), ds, NULL);
            g_object_set(el, "compute-hw", 1u, NULL); /* DEVICE_ONLY */

            /* 1) build_plan < 0 (invalid custom tile -> line 335). */
            g_object_set(el, "custom-tile-config", &cfg_small, NULL);
            CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
                  "device_compose build_plan<0 fails (335)");
            g_object_set(el, "custom-tile-config", NULL, NULL);

            /* 2) unsupported output format RGB -> line 338. */
            GstCaps *c_rgb = gst_caps_from_string("video/x-raw,format=RGB,width=16,height=16");
            CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), good, c_rgb), "set_caps RGB out");
            CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
                  "device_compose RGB out fails (338)");
            gst_caps_unref(c_rgb);
            CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), good, good), "restore RGBA out");

            /* 3) pool_acquire returns NULL -> line 341. */
            g_fail_pool_acquire = 1;
            CHECK(btc->transform(GST_BASE_TRANSFORM(el), in16, out16) == GST_FLOW_ERROR,
                  "device_compose pool_acquire NULL fails (341)");

            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(in16),
                                      g_quark_from_static_string("nvbufsurface"), NULL, NULL);
            NvBufSurfaceDestroy(ds);
        }
        else if (ds) {
            NvBufSurfaceDestroy(ds);
        }
    }

    g_value_unset(&gv);
    g_param_spec_unref(ps);
    gst_caps_unref(good);
    gst_buffer_unref(in16);
    gst_buffer_unref(out16);
    gst_object_unref(el);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvmultistreamtiler_register(NULL), "register nvmultistreamtiler");

    test_tiler_blit_edges();
    test_element_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler faults ok\n");
    return 0;
}
