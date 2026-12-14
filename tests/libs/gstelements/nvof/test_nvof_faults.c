/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvof / nvofvisual:
 * plugin module registration, of_cpu (block-match FAST/MEDIUM, Farneback SLOW
 * including OOM fallback, grid_px fallback, NULL guards, out-of-frame tail),
 * of_visual (NULL/non-divisible block/clamp), of_meta (NULL guards, pool
 * exhaustion, add/remove meta failure), gstnvof (peek_surface, dump_of +
 * fopen fail, NV12 host & surface paths, map/malloc/mismatch failures, small
 * frames, multi-frame without surface, NULL frame node), and gstnvofvisual
 * (invalid props, set_caps / get_unit_size / transform_caps / map failures).
 */
#include "gstnvdsmeta.h"
#include "gstnvof.h"
#include "gstnvofvisual.h"
#include "nvbufsurface.h"
#include "of_cpu.h"
#include "of_hip.h"
#include "of_meta.h"
#include "of_visual.h"

#include <dlfcn.h>
#include <errno.h>
#include <gst/base/gstbasetransform.h>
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
static size_t g_fail_malloc_sz = 0;
static gsize g_fail_gmalloc_sz = 0;
static int g_fail_fopen = 0;
static int g_fail_buf_map = 0;
static int g_fail_vf_map = 0;
static int g_surf_map_mode = 0; /* 1=fail, 2=succeed with NULL addr[0] */
static int g_fail_remove_meta = 0;
static int g_fail_acq_um = 0;
static int g_fail_add_nvds_meta = 0;

gboolean __real_gst_nv_of_hip_available(void);
gboolean __wrap_gst_nv_of_hip_available(void)
{
    if (g_hide_hip)
        return FALSE;
    return __real_gst_nv_of_hip_available();
}

void *__real_malloc(size_t sz);
void *__wrap_malloc(size_t sz)
{
    if (g_fail_malloc_sz > 0 && sz == g_fail_malloc_sz) {
        g_fail_malloc_sz = 0;
        return NULL;
    }
    return __real_malloc(sz);
}

gpointer __real_g_malloc(gsize n);
gpointer __wrap_g_malloc(gsize n)
{
    if (g_fail_gmalloc_sz > 0 && n == g_fail_gmalloc_sz) {
        g_fail_gmalloc_sz = 0;
        return NULL;
    }
    return __real_g_malloc(n);
}

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (g_fail_fopen && path && strstr(path, "nvof_")) {
        g_fail_fopen = 0;
        errno = EACCES;
        return NULL;
    }
    return __real_fopen(path, mode);
}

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
    if (g_surf_map_mode == 1) {
        g_surf_map_mode = 0;
        return -1;
    }
    int rc = __real_NvBufSurfaceMap(surf, index, plane, type);
    if (rc == 0 && g_surf_map_mode == 2 && surf && surf->surfaceList) {
        g_surf_map_mode = 0;
        surf->surfaceList[index].mappedAddr.addr[0] = NULL;
    }
    return rc;
}

gboolean __real_gst_buffer_remove_meta(GstBuffer *buf, GstMeta *meta);
gboolean __wrap_gst_buffer_remove_meta(GstBuffer *buf, GstMeta *meta)
{
    if (g_fail_remove_meta) {
        g_fail_remove_meta = 0;
        return FALSE;
    }
    return __real_gst_buffer_remove_meta(buf, meta);
}

NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_um) {
        g_fail_acq_um = 0;
        return NULL;
    }
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

NvDsMeta *__real_gst_buffer_add_nvds_meta(GstBuffer *buf, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func);
NvDsMeta *__wrap_gst_buffer_add_nvds_meta(GstBuffer *buf, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func)
{
    if (g_fail_add_nvds_meta) {
        g_fail_add_nvds_meta = 0;
        return NULL;
    }
    return __real_gst_buffer_add_nvds_meta(buf, meta_data, user_data, copy_func, release_func);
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
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvof_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvof_register");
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

static void test_of_cpu_visual_meta_edges(void)
{
    /* of_cpu.c NULL guards, gray_nv12, preset=1 MEDIUM, preset=2 Farneback (textured + flat +
     * tail x>=w/y>=h + OOM fallback), and grid_px<1 fallback. */
    of_gray_rgba(NULL, 0, 0, 0, NULL, 0);
    of_gray_nv12(NULL, 0, 0, 0, NULL, 0);
    of_flow_cpu(NULL, NULL, 0, 0, 0, 0, NULL, NULL, 0, 0, 0);

    uint8_t prev[10 * 10], curr[10 * 10], gray[10 * 10];
    /* Left half textured gradient (non-singular det), right half flat (fabs(det) < 1e-4 -> cnt==0
     * branch!). */
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 10; x++) {
            prev[y * 10 + x] = (x < 5) ? (uint8_t)((x * 37 + y * 53) & 255) : 128;
            curr[y * 10 + x] = (x < 5) ? (uint8_t)(((x + 1) * 37 + (y + 1) * 53) & 255) : 128;
        }
    }
    of_gray_nv12(prev, 10, 10, 10, gray, 10);
    CHECK(memcmp(prev, gray, sizeof prev) == 0, "of_gray_nv12 copies Y");

    NvOFFlowVector mv[9];
    unsigned int cost[9];
    /* preset=1 MEDIUM + grid_px=0 fallback (79, 329). */
    of_flow_cpu(prev, curr, 10, 10, 10, 1, mv, cost, 2, 2, 0);
    /* preset=2 Farneback with rows=3, cols=3, grid_px=4 on 10x10 -> hits x>=w, y>=h (265-266),
     * both cnt>0 and cnt==0 (307-314), and all Farneback expansion/grid lines! */
    of_flow_cpu(prev, curr, 10, 10, 10, 2, mv, cost, 3, 3, 4);
    /* Farneback OOM fallback -> block_match (243-246). */
    g_fail_malloc_sz = (size_t)10 * 10 * 6 * sizeof(float);
    of_flow_cpu(prev, curr, 10, 10, 10, 2, mv, cost, 2, 2, 4);

    /* of_visual.c: NULL guard, non-divisible block fallback, gx/gy clamping, all 6 HSV hue
     * sectors (30/90/150/210/270/330 deg), and vv>1 magnitude clamp (mag > 16px -> >512 S10.5). */
    of_visual_rgba(NULL, NULL, 0, 0, 0);
    NvDsOpticalFlowMeta *of = of_meta_new(2, 3, 0);
    NvOFFlowVector *mv6 = (NvOFFlowVector *)of->data;
    const short dirs[6][2] = {
        {640, -320},  /* ~26 deg -> sector 0 */
        {100, -640},  /* ~81 deg -> sector 1 */
        {-640, -320}, /* ~153 deg -> sector 2 */
        {-640, 320},  /* ~206 deg -> sector 3 */
        {-100, 640},  /* ~261 deg -> sector 4 */
        {640, 320},   /* ~333 deg -> sector 5 (default) */
    };
    for (int k = 0; k < 6; k++) {
        mv6[k].flowx = dirs[k][0];
        mv6[k].flowy = dirs[k][1];
    }
    uint8_t vis[16 * 16 * 4];
    of_visual_rgba(of, vis, 16, 16, 16 * 4); /* 16 % 3 != 0 -> block=4 -> gy>=2, gx>=3 */
    of_meta_free(of);

    /* of_meta.c: NULL guards (29, 40, 69, 78, 89, 138-139, 172-173), NULL frame node (96),
     * remove_meta fail (128), pool fail (162), add_nvds_meta fail (181-182). */
    of_meta_free(NULL);
    CHECK(of_meta_dup(NULL) == NULL, "of_meta_dup(NULL)");
    CHECK(of_user_copy(NULL, NULL) == NULL, "of_user_copy(NULL)");
    of_user_release(NULL, NULL);
    CHECK(of_meta_from_buffer(NULL) == NULL, "of_meta_from_buffer(NULL)");
    of_meta_attach_frame(NULL, NULL, of_meta_new(1, 1, 0));
    of_meta_attach(NULL, of_meta_new(1, 1, 0));

    GstBuffer *b = gst_buffer_new_allocate(NULL, 64, NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    nvds_add_frame_meta_to_batch(bm, fm);
    bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, NULL);
    gst_buffer_add_nvds_meta(b, bm, NULL, NULL, NULL);
    CHECK(of_meta_from_buffer(b) == NULL, "of_meta_from_buffer skips NULL frame node (96)");
    bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, NULL);

    g_fail_acq_um = 1;
    of_meta_attach_frame(bm, fm, of_meta_new(1, 1, 0)); /* pool fail frees of (162) */
    nvds_destroy_batch_meta(bm);
    gst_buffer_unref(b);

    b = gst_buffer_new_allocate(NULL, 64, NULL);
    of_meta_attach(b, of_meta_new(1, 1, 0));
    g_fail_remove_meta = 1;
    of_meta_attach(b, of_meta_new(1, 1, 1)); /* remove_old_gst_flow_meta break (128) */
    g_fail_add_nvds_meta = 1;
    of_meta_attach(b, of_meta_new(1, 1, 2)); /* add_nvds_meta fail frees of (181-182) */
    gst_buffer_unref(b);
}

static void poke_invalid_prop(GstElement *el)
{
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);
}

static void test_nvof_and_visual_elements(void)
{
    /* Run in /tmp so dump-of-meta writes nvof_*.bin into /tmp and we clean up. */
    char cwd[512];
    int has_cwd = (getcwd(cwd, sizeof cwd) != NULL);
    (void)chdir("/tmp");

    GstElement *el = gst_element_factory_make("nvof", "of-edge");
    CHECK(el != NULL, "create nvof");
    poke_invalid_prop(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    GstCaps *bad = gst_caps_from_string("audio/x-raw");
    GstCaps *c_nv12 = gst_caps_from_string("video/x-raw,format=NV12,width=8,height=8");
    GstCaps *c_tiny = gst_caps_from_string("video/x-raw,format=RGBA,width=2,height=2");
    gsize usz = 0;
    CHECK(!btc->set_caps(GST_BASE_TRANSFORM(el), bad, bad), "nvof set_caps bad (213)");
    CHECK(!btc->get_unit_size(GST_BASE_TRANSFORM(el), NULL, NULL), "nvof get_unit_size NULL (224)");
    CHECK(btc->get_unit_size(GST_BASE_TRANSFORM(el), c_nv12, &usz) && usz > 0,
          "nvof get_unit_size ok (226-227)");

    /* Tiny frame w < grid_px -> returns OK early (339). */
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), c_tiny, c_tiny), "nvof set_caps 2x2");
    GstBuffer *b0 = gst_buffer_new(); /* 0 memory -> peek_surface n_memory!=1 (101) */
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), b0) == GST_FLOW_OK,
          "nvof 2x2 returns OK early (101, 339)");
    gst_buffer_unref(b0);

    /* NV12 8x8 with g_hide_hip=1: covers peek_surface sizeof(NvBufSurface) map fail/ok (108-113),
     * dump_of + fopen fail (116-130, 359, 379), gray g_malloc fail (274), NV12 host path (300) +
     * map fail (293-294), NV12 system surface path (285) + map fail (277-278) + NULL addr
     * (307-308), size mismatch (251, 355-356, 375-376), multi-frame without surface (342), and
     * NULL frame node (349)! */
    g_hide_hip = 1;
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), c_nv12, c_nv12), "nvof set_caps NV12 8x8");
    g_object_set(el, "dump-of-meta", TRUE, NULL);

    /* sizeof(NvBufSurface) buffer -> peek_surface map fail (108-109) and map ok (110-113). */
    NvBufSurface dummy_s;
    memset(&dummy_s, 0, sizeof dummy_s);
    GstBuffer *bs = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
    GstMapInfo sm;
    if (__real_gst_buffer_map(bs, &sm, GST_MAP_WRITE)) {
        memcpy(sm.data, &dummy_s, sizeof dummy_s);
        gst_buffer_unmap(bs, &sm);
    }
    g_fail_buf_map = 1;
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bs) == GST_FLOW_ERROR,
          "peek_surface map fail -> vf map fail (108-109, 293-294, 375-376)");
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bs) == GST_FLOW_ERROR,
          "peek_surface sizeof ok -> invalid surf (110-113, 251)");
    gst_buffer_unref(bs);

    /* Host NV12 non-batch: 1st call fopen fails (125-126), 2nd call writes nvof_1.bin (127-130,
     * 300, 379)! */
    GstBuffer *bnv = gst_buffer_new_allocate(NULL, 8 * 8 * 3 / 2, NULL);
    gst_buffer_memset(bnv, 0, 0x40, 8 * 8 * 3 / 2);
    g_fail_fopen = 1;
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_OK,
          "host NV12 dump fopen fail (125-126, 300, 379)");
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_OK,
          "host NV12 dump ok (127-130)");
    unlink("/tmp/nvof_1.bin");

    /* g_malloc fail for gray (274). */
    g_fail_gmalloc_sz = 8 * 8;
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_ERROR,
          "gray g_malloc fail (274)");
    g_fail_gmalloc_sz = 0;

    /* Multi-frame batch without surface -> returns GST_FLOW_ERROR (342). */
    NvDsBatchMeta *bm = nvds_create_batch_meta(2);
    NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm);
    NvDsFrameMeta *f1 = nvds_acquire_frame_meta_from_pool(bm);
    f0->batch_id = 0;
    f0->source_id = 0;
    f0->frame_num = 5;
    f1->batch_id = 1;
    f1->source_id = 1;
    f1->frame_num = 6;
    nvds_add_frame_meta_to_batch(bm, f0);
    nvds_add_frame_meta_to_batch(bm, f1);
    gst_buffer_add_nvds_meta(bnv, bm, NULL, NULL, NULL);
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_ERROR,
          "multi-frame batch without surface fails (342)");

    /* Attach NV12 system surface -> covers 285 (of_gray_nv12 on surf), 349 (NULL frame node),
     * 359 (dump_of in batch), 277-278 (surf map fail), 307-308 (NULL addr), 355-356 (batch
     * compute_flow fail)! */
    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof cp);
    cp.width = 8;
    cp.height = 8;
    cp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *sys_nv = NULL;
    CHECK(NvBufSurfaceCreate(&sys_nv, 2, &cp) == 0 && sys_nv, "create sys NV12 batch");
    sys_nv->numFilled = 2;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bnv), g_quark_from_static_string("nvbufsurface"),
                              sys_nv, NULL);

    bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, NULL);
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_OK,
          "batch NV12 surf + NULL frame + dump (285, 349, 359)");
    unlink("/tmp/nvof_5.bin");
    unlink("/tmp/nvof_6.bin");
    bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, NULL);

    g_surf_map_mode = 1;
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_ERROR,
          "batch surf map fail (277-278, 355-356)");
    g_surf_map_mode = 2;
    CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), bnv) == GST_FLOW_ERROR,
          "batch surf NULL mapped addr (307-308)");

    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bnv), g_quark_from_static_string("nvbufsurface"),
                              NULL, NULL);
    NvBufSurfaceDestroy(sys_nv);
    nvds_destroy_batch_meta(bm);
    gst_buffer_unref(bnv);
    g_hide_hip = 0;

    /* nvofvisual edges: invalid props (97-98, 110-111), set_caps bad in/out (120, 122),
     * get_unit_size NULL (140), transform_caps NULL (152), non-NVMM transform map fail (397). */
    GstElement *vis = gst_element_factory_make("nvofvisual", "ofv-edge");
    CHECK(vis != NULL, "create nvofvisual");
    poke_invalid_prop(vis);
    GstBaseTransformClass *vbtc = GST_BASE_TRANSFORM_GET_CLASS(vis);
    GstCaps *c_rgba = gst_caps_from_string("video/x-raw,format=RGBA,width=8,height=8");
    CHECK(!vbtc->set_caps(GST_BASE_TRANSFORM(vis), bad, c_rgba), "vis set_caps bad in (120)");
    CHECK(!vbtc->set_caps(GST_BASE_TRANSFORM(vis), c_nv12, bad), "vis set_caps bad out (122)");
    CHECK(!vbtc->get_unit_size(GST_BASE_TRANSFORM(vis), NULL, NULL), "vis get_unit_size NULL");
    CHECK(vbtc->transform_caps(GST_BASE_TRANSFORM(vis), GST_PAD_SINK, NULL, NULL) == NULL,
          "vis transform_caps NULL (152)");
    CHECK(vbtc->set_caps(GST_BASE_TRANSFORM(vis), c_nv12, c_rgba), "vis set_caps NV12->RGBA");
    GstBuffer *vin = gst_buffer_new_allocate(NULL, 8 * 8 * 3 / 2, NULL);
    GstBuffer *vout = gst_buffer_new_allocate(NULL, 8 * 8 * 4, NULL);
    g_fail_vf_map = 1;
    CHECK(vbtc->transform(GST_BASE_TRANSFORM(vis), vin, vout) == GST_FLOW_ERROR,
          "vis transform outbuf map fail (397)");
    gst_buffer_unref(vin);
    gst_buffer_unref(vout);
    gst_caps_unref(c_rgba);
    gst_caps_unref(c_nv12);
    gst_caps_unref(c_tiny);
    gst_caps_unref(bad);
    gst_object_unref(vis);
    gst_object_unref(el);

    if (has_cwd)
        (void)chdir(cwd);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvof_register(NULL) && gst_nvofvisual_register(NULL), "register nvof/nvofvisual");

    test_of_cpu_visual_meta_edges();
    test_nvof_and_visual_elements();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvof faults ok\n");
    return 0;
}
