/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Comprehensive fault-injection and edge-case contract tests for nvdewarper:
 * plugin module registration, all 18 projection-type mappings, lowercase
 * rotation axes, src-fov / top-bottom angles / rot-matrix / >5 distortion /
 * bad surface groups / >MAX surfaces / calibration warnings / keyfile error,
 * all 8 unproject/project camera models (center r==0, Panini clamping,
 * control==0 perspective fallback, fisheye & Brown distortion, border zero),
 * remap/scale NULL guards, element properties, set_caps / get_unit_size /
 * transform_caps error paths, NVMM buffer-map & HIP remap+scale paths, and
 * host fallback surface-map / remap / scale / meta-attach fault paths.
 */
#include "dewarper_cfg.h"
#include "dewarper_hip.h"
#include "dewarper_proj.h"
#include "dewarper_remap.h"
#include "gstnvdewarper.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_dewarper_meta.h"

#include <dlfcn.h>
#include <gst/base/gstbasetransform.h>
#include <gst/check/gstharness.h>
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

static int g_fail_kf_keys = 0;
static gsize g_fail_gmalloc_sz = 0;
static int g_fail_buf_map = 0;
static int g_fail_vf_map_at = 0;
static int g_vf_map_null_data_at = 0;
static int g_fail_add_nvds_meta = 0;
static int g_surf_create_mode = 0; /* 1=fail, 2=bigger w/h, 3=smaller h/pitch, 4=force SYSTEM */
static int g_surf_create_at = 0;
static int g_surf_map_mode = 0; /* 1=fail at countdown, 2=succeed with NULL addr[0] at countdown */
static int g_surf_map_at = 0;
static int g_fail_fill_job_at = 0;
static int g_fail_remap_plane_at = 0;
static int g_fail_hip_remap_at = 0;

gchar **__real_g_key_file_get_keys(GKeyFile *kf, const gchar *group, gsize *length, GError **err);
gchar **__wrap_g_key_file_get_keys(GKeyFile *kf, const gchar *group, gsize *length, GError **err)
{
    if (g_fail_kf_keys && err && group && g_str_has_prefix(group, "surface")) {
        g_fail_kf_keys = 0;
        g_set_error_literal(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE, "injected");
        return NULL;
    }
    return __real_g_key_file_get_keys(kf, group, length, err);
}

gpointer __real_g_malloc(gsize n_bytes);
gpointer __wrap_g_malloc(gsize n_bytes)
{
    if (g_fail_gmalloc_sz > 0 && n_bytes == g_fail_gmalloc_sz) {
        g_fail_gmalloc_sz = 0;
        return NULL;
    }
    return __real_g_malloc(n_bytes);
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
    if (g_fail_vf_map_at > 0 && --g_fail_vf_map_at == 0)
        return FALSE;
    gboolean ok = __real_gst_video_frame_map(frame, info, buf, flags);
    if (ok && g_vf_map_null_data_at > 0 && --g_vf_map_null_data_at == 0)
        frame->data[0] = NULL;
    return ok;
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

int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_surf_create_mode == 1 && g_surf_create_at > 0 && --g_surf_create_at == 0)
        return -1;
    NvBufSurfaceCreateParams mod_params;
    NvBufSurfaceCreateParams *use_params = params;
    if (g_surf_create_mode == 2 && g_surf_create_at > 0 && --g_surf_create_at == 0 && params) {
        mod_params = *params;
        mod_params.width += 4;
        mod_params.height += 2;
        use_params = &mod_params;
        g_surf_create_mode = 0;
    }
    else if (g_surf_create_mode == 4 && g_surf_create_at > 0 && --g_surf_create_at == 0 && params) {
        mod_params = *params;
        mod_params.memType = NVBUF_MEM_SYSTEM;
        use_params = &mod_params;
        g_surf_create_mode = 0;
    }
    int rc = __real_NvBufSurfaceCreate(surf, batchSize, use_params);
    if (rc == 0 && surf && *surf && (*surf)->surfaceList) {
        if (g_surf_create_mode == 3 && g_surf_create_at > 0 && --g_surf_create_at == 0) {
            if ((*surf)->surfaceList[0].height > 2)
                (*surf)->surfaceList[0].height -= 2;
            if ((*surf)->surfaceList[0].planeParams.pitch[0] > 8)
                (*surf)->surfaceList[0].planeParams.pitch[0] -= 4;
            g_surf_create_mode = 0;
        }
    }
    return rc;
}

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_surf_map_at > 0 && --g_surf_map_at == 0) {
        int mode = g_surf_map_mode;
        g_surf_map_mode = 0;
        if (mode == 1)
            return -1;
        if (mode == 2) {
            int rc = __real_NvBufSurfaceMap(surf, index, plane, type);
            if (rc == 0 && surf && surf->surfaceList && index >= 0)
                surf->surfaceList[index].mappedAddr.addr[0] = NULL;
            return rc;
        }
    }
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

gboolean __real_gst_nv_dewarper_fill_job(const DewarpSurface *s, int sw, int sh, int dw, int dh,
                                         DewarpJob *j);
gboolean __wrap_gst_nv_dewarper_fill_job(const DewarpSurface *s, int sw, int sh, int dw, int dh,
                                         DewarpJob *j)
{
    if (g_fail_fill_job_at > 0 && --g_fail_fill_job_at == 0)
        return FALSE;
    return __real_gst_nv_dewarper_fill_job(s, sw, sh, dw, dh, j);
}

gboolean __real_gst_nv_dewarper_remap_plane(const guint8 *src, guint8 *dst, const DewarpJob *job);
gboolean __wrap_gst_nv_dewarper_remap_plane(const guint8 *src, guint8 *dst, const DewarpJob *job)
{
    if (g_fail_remap_plane_at > 0 && --g_fail_remap_plane_at == 0)
        return FALSE;
    return __real_gst_nv_dewarper_remap_plane(src, dst, job);
}

gboolean __real_gst_nv_dewarper_hip_remap(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                          guint dst_idx, const DewarpJob *job);
gboolean __wrap_gst_nv_dewarper_hip_remap(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                          guint dst_idx, const DewarpJob *job)
{
    if (g_fail_hip_remap_at > 0 && --g_fail_hip_remap_at == 0)
        return FALSE;
    return __real_gst_nv_dewarper_hip_remap(src, src_idx, dst, dst_idx, job);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void *(*desc)(void) = (void *(*)(void))dlsym(dl, "gst_plugin_nvdewarper_get_desc");
            if (desc)
                (void)desc();
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdewarper_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvdewarper_register succeeded in child");
}

static char *write_tmp_cfg(const char *body)
{
    char tmpl[] = "/tmp/dewarp_cfg_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return NULL;
    (void)write(fd, body, strlen(body));
    close(fd);
    return g_strdup(tmpl);
}

static void test_cfg_and_math_edges(void)
{
    /* NULL guards + all 18 projection types + out-of-range. */
    gst_nv_dewarper_cfg_init(NULL);
    DewarpConfig cfg;
    CHECK(!gst_nv_dewarper_cfg_parse(NULL, &cfg), "parse(NULL) fails");
    CHECK(!gst_nv_dewarper_cfg_parse("/tmp/x", NULL), "parse(_, NULL) fails");

    int sm = -1, dm = -1;
    CHECK(!gst_nv_dewarper_models_from_type(0, &sm, &dm), "type 0 invalid");
    for (guint t = NVDS_META_SURFACE_FISH_PUSHBROOM; t <= NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER;
         t++) {
        CHECK(gst_nv_dewarper_models_from_type(t, &sm, &dm), "valid projection type");
    }
    CHECK(!gst_nv_dewarper_models_from_type(999, &sm, &dm), "type 999 invalid");

    /* Lowercase rotation axes (174). */
    float R[9];
    gst_nv_dewarper_make_rotation("yxz", 10.f, 20.f, 30.f, R);

    /* fill_job edges: NULLs, bad proj, src_fov (fisheye & perspective), top/bottom angle,
     * non-positive dst_fx/dst_fy, rot_matrix_valid. */
    DewarpJob job;
    CHECK(!gst_nv_dewarper_fill_job(NULL, 16, 16, 16, 16, &job), "fill_job(NULL) fails");
    DewarpSurface s;
    memset(&s, 0, sizeof s);
    s.projection_type = 999;
    CHECK(!gst_nv_dewarper_fill_job(&s, 16, 16, 16, 16, &job), "fill_job bad proj fails");

    s.projection_type = NVDS_META_SURFACE_FISH_PERSPECTIVE;
    s.src_fov = 120.f;
    s.top_angle = 30.f;
    s.bottom_angle = -30.f;
    CHECK(gst_nv_dewarper_fill_job(&s, 16, 16, 16, 16, &job), "fill_job fisheye fov + angles");

    s.projection_type = NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE;
    s.has_dst_f = TRUE;
    s.dst_fx = -1.f;
    s.dst_fy = -1.f;
    s.rot_matrix_valid = TRUE;
    s.rot_matrix[0] = s.rot_matrix[4] = s.rot_matrix[8] = 1.f;
    CHECK(gst_nv_dewarper_fill_job(&s, 16, 16, 16, 16, &job), "fill_job persp fov + rot_matrix");

    /* Config file parsing edges: negative/excess num-batch-buffers, dewarper-dump-frames,
     * aisle/spot calibration warnings, [surface_bad], >DEWARP_MAX_SURFACES, top/bottom angles,
     * rot-axes, rot-matrix, src-fov, >5 distortion values, and g_key_file_get_keys error. */
    char *p1 = write_tmp_cfg("[property]\n"
                             "output-width=32\noutput-height=32\n"
                             "num-batch-buffers=-3\n"
                             "dewarper-dump-frames=1\n"
                             "aisle-calibration-file=/tmp/a.csv\n"
                             "spot-calibration-file=/tmp/s.csv\n"
                             "[surface_bad]\nprojection-type=3\n"
                             "[surface0]\nprojection-type=3\ntop-angle=20\nbottom-angle=-20\n"
                             "rot-axes=xyz\nrot-matrix=1;0;0;0;1;0;0;0;1\nsrc-fov=90\n"
                             "distortion=0.1;0.01;0.001;0.0001;0.0002;0.99\n"
                             "[surface1]\nprojection-type=3\n"
                             "[surface2]\nprojection-type=3\n"
                             "[surface3]\nprojection-type=3\n"
                             "[surface4]\nprojection-type=3\n");
    CHECK(gst_nv_dewarper_cfg_parse(p1, &cfg), "parse full edge config");
    g_fail_kf_keys = 1;
    CHECK(!gst_nv_dewarper_cfg_parse(p1, &cfg), "parse fails on get_keys GError");
    unlink(p1);
    g_free(p1);

    char *p2 = write_tmp_cfg("[property]\nnum-batch-buffers=99\n[surface0]\nprojection-type=3\n");
    CHECK(gst_nv_dewarper_cfg_parse(p2, &cfg) && cfg.num_batch_buffers == DEWARP_MAX_SURFACES,
          "num-batch-buffers clamped to max");
    unlink(p2);
    g_free(p2);

    /* dewarper_remap.c NULL guards + all 8 models in dewarper_proj.h (unproject & project,
     * r < 1e-8 center pixel, Panini arg clamp >1 & <-1, control==0 fallback, fisheye & Brown
     * distortion, and address_mode=1 out-of-bounds zero). */
    CHECK(!gst_nv_dewarper_remap_plane(NULL, NULL, NULL), "remap_plane(NULL) fails");
    CHECK(!gst_nv_dewarper_scale_plane(NULL, 0, 0, 0, NULL, 0, 0, 0, 0), "scale_plane(NULL) fails");

    guint8 src_px[17 * 17 * 4];
    guint8 dst_px[17 * 17 * 4];
    memset(src_px, 0x7f, sizeof src_px);
    for (int m = DEWARP_MODEL_PERSPECTIVE; m <= DEWARP_MODEL_STEREOGRAPHIC; m++) {
        memset(&job, 0, sizeof job);
        job.src_w = 17;
        job.src_h = 17;
        job.src_pitch = 17 * 4;
        job.dst_w = 17;
        job.dst_h = 17;
        job.dst_pitch = 17 * 4;
        job.src_model = m;
        job.dst_model = m;
        job.src_fx = job.src_fy = 2.f;
        job.dst_fx = job.dst_fy = 2.f;
        job.src_cx = job.src_cy = 8.f; /* exact integer center pixel (8,8) -> r == 0! */
        job.dst_cx = job.dst_cy = 8.f;
        job.R[0] = job.R[4] = job.R[8] = 1.f;
        job.control = 0.8f;
        job.address_mode = 1;
        job.dist[0] = 0.05f;
        job.dist[1] = 0.01f;
        job.dist[3] = 0.002f;
        job.dist[4] = 0.002f;
        CHECK(gst_nv_dewarper_remap_plane(src_px, dst_px, &job), "remap all 8 models");
        if (m == DEWARP_MODEL_PANINI) {
            /* Huge xn triggers arg > 1 and arg < -1 clamping (117, 119). */
            job.dst_fx = 0.05f;
            job.control = 2.5f;
            CHECK(gst_nv_dewarper_remap_plane(src_px, dst_px, &job), "remap Panini clamp");
            /* control == 0 falls back to perspective (58). */
            job.control = 0.f;
            CHECK(gst_nv_dewarper_remap_plane(src_px, dst_px, &job), "remap control==0 fallback");
        }
    }
}

static GstBuffer *make_rgba_buf(int w, int h)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * (gsize)h * 4, NULL);
    GstMapInfo m;
    if (__real_gst_buffer_map(buf, &m, GST_MAP_WRITE)) {
        memset(m.data, 0x40, m.size);
        gst_buffer_unmap(buf, &m);
    }
    return buf;
}

static void test_element_and_faults(void)
{
    GstElement *el = gst_element_factory_make("nvdewarper", "dw-edge");
    CHECK(el != NULL, "create nvdewarper");

    /* Properties: nvbuf-memory-type, interpolation-method, num-batch-buffers clamp, empty
     * config-file, invalid prop IDs on set/get. */
    g_object_set(el, "nvbuf-memory-type", 2, "interpolation-method", 1, "num-batch-buffers", 4u,
                 "config-file", "", NULL);
    /* Direct call to set_property for num-batch-buffers > MAX (430) + invalid prop (464-465,
     * 501-502). */
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 100, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_UINT);
    g_value_set_uint(&gv, 99u);
    oc->set_property(G_OBJECT(el), 5 /* PROP_NUM_BATCH_BUFFERS */, &gv, ps);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    /* Direct GstBaseTransformClass edge calls: set_caps bad in/out (518, 520), get_unit_size NULL
     * (531), transform_caps NULL (545) and output_width/height==0 fallback (547, 549). */
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);
    GstCaps *bad = gst_caps_from_string("audio/x-raw");
    GstCaps *good = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16");
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), bad, good) == FALSE, "set_caps bad incaps");
    CHECK(btc->set_caps(GST_BASE_TRANSFORM(el), good, bad) == FALSE, "set_caps bad outcaps");
    CHECK(btc->get_unit_size(GST_BASE_TRANSFORM(el), NULL, NULL) == FALSE, "get_unit_size NULL");
    CHECK(btc->transform_caps(GST_BASE_TRANSFORM(el), GST_PAD_SINK, NULL, NULL) == NULL,
          "transform_caps NULL");

    char *zero_cfg = write_tmp_cfg("[property]\noutput-width=0\noutput-height=0\n"
                                   "[surface0]\nprojection-type=3\n");
    g_object_set(el, "config-file", zero_cfg, NULL);
    unlink(zero_cfg);
    g_free(zero_cfg);
    GstCaps *tc = btc->transform_caps(GST_BASE_TRANSFORM(el), GST_PAD_SINK, good, NULL);
    CHECK(tc != NULL, "transform_caps with 0x0 output dims falls back to 960x752");
    if (tc)
        gst_caps_unref(tc);
    gst_caps_unref(bad);
    gst_caps_unref(good);
    gst_object_unref(el);

    /* Harness 1: NO config file -> default_identity_surface (323-332, 343-344), plus
     * meta NULL guards (168, 185, 194), peek_surface n_memory==0 (108), peek_surface sizeof
     * NvBufSurface map fail & success (115-120), attach_dewarp_meta add fail (236-237),
     * outbuf map fail (589), inbuf map fail (637-638). */
    {
        GstHarness *h = gst_harness_new("nvdewarper");
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=16,height=16,framerate=1/1",
                                 "video/x-raw,format=RGBA,width=960,height=752,framerate=1/1");
        GstBuffer *b = make_rgba_buf(16, 16);
        GstBuffer *out = gst_harness_push_and_pull(h, b);
        CHECK(out != NULL, "default identity surface push");
        if (out) {
            NvDsMeta *m = gst_buffer_get_nvds_meta(out);
            CHECK(m != NULL, "dewarp meta attached");
            if (m) {
                CHECK(m->copyfunc(NULL, NULL) == NULL, "dewarper_meta_copy_func(NULL)");
                CHECK(m->gst_to_nvds_meta_transform_func(NULL, NULL) == NULL,
                      "dewarper_gst_to_nvds_meta_transform_func(NULL)");
                m->gst_to_nvds_meta_release_func(NULL, NULL);
            }
            gst_buffer_unref(out);
        }

        /* 0-memory buffer hits peek_surface n_memory != 1 (108), then fails inbuf frame map. */
        GstBuffer *b0 = gst_buffer_new();
        CHECK(gst_harness_push(h, b0) == GST_FLOW_ERROR, "0-memory buffer hits 108 & 637-638");

        /* Direct transform() call with 1-memory buffer of exact sizeof(NvBufSurface) bypasses
         * BaseTransform unit-size check and hits peek_surface map fail (112-113) & ok (114-117). */
        GstBaseTransformClass *hbtc = GST_BASE_TRANSFORM_GET_CLASS(h->element);
        NvBufSurface dummy_s;
        memset(&dummy_s, 0, sizeof dummy_s);
        GstBuffer *bs = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface), NULL);
        GstBuffer *out_dummy = make_rgba_buf(960, 752);
        GstMapInfo smap;
        if (__real_gst_buffer_map(bs, &smap, GST_MAP_WRITE)) {
            memcpy(smap.data, &dummy_s, sizeof dummy_s);
            gst_buffer_unmap(bs, &smap);
        }
        g_fail_buf_map = 1;
        CHECK(hbtc->transform(GST_BASE_TRANSFORM(h->element), bs, out_dummy) == GST_FLOW_ERROR,
              "peek_surface map fail (112-113)");
        CHECK(hbtc->transform(GST_BASE_TRANSFORM(h->element), bs, out_dummy) == GST_FLOW_ERROR,
              "peek_surface sizeof map ok (114-117)");
        gst_buffer_unref(bs);
        gst_buffer_unref(out_dummy);

        /* Fail outbuf gst_video_frame_map (589), inbuf map fail (624-625), inbuf NULL data (637),
         * & attach_dewarp_meta (236-237). */
        g_fail_vf_map_at = 1;
        CHECK(gst_harness_push(h, make_rgba_buf(16, 16)) == GST_FLOW_ERROR, "outbuf map fail");

        g_fail_vf_map_at = 2;
        CHECK(gst_harness_push(h, make_rgba_buf(16, 16)) == GST_FLOW_ERROR,
              "inbuf map fail (624-625)");

        g_vf_map_null_data_at = 2;
        CHECK(gst_harness_push(h, make_rgba_buf(16, 16)) == GST_FLOW_ERROR,
              "inbuf NULL data unmaps in_f (637)");

        g_fail_add_nvds_meta = 1;
        out = gst_harness_push_and_pull(h, make_rgba_buf(16, 16));
        CHECK(out != NULL, "add_nvds_meta fail frees sm cleanly (236-237)");
        if (out)
            gst_buffer_unref(out);

        gst_harness_teardown(h);
    }

    /* Harness 2: 2-surface config with width/height != output_width/output_height (triggers
     * host tmp scale + HIP tmp scale!). */
    char *scale_cfg = write_tmp_cfg("[property]\noutput-width=16\noutput-height=16\n"
                                    "num-batch-buffers=2\n"
                                    "[surface0]\nprojection-type=3\nwidth=12\nheight=12\n"
                                    "[surface1]\nprojection-type=3\nwidth=12\nheight=12\n");
    {
        GstHarness *h = gst_harness_new("nvdewarper");
        g_object_set(h->element, "config-file", scale_cfg, NULL);
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=16,height=16,framerate=1/1",
                                 "video/x-raw,format=RGBA,width=16,height=16,framerate=1/1");

        /* Host scale g_malloc fail (371, 655-660). */
        g_fail_gmalloc_sz = 12 * 4 * 12;
        CHECK(gst_harness_push(h, make_rgba_buf(16, 16)) == GST_FLOW_ERROR,
              "host_remap_one g_malloc fail (371)");
        g_fail_gmalloc_sz = 0;

        /* Host fill_job fail (362). */
        g_fail_fill_job_at = 1;
        CHECK(gst_harness_push(h, make_rgba_buf(16, 16)) == GST_FLOW_ERROR,
              "host_remap_one fill_job fail (362)");

        /* Host slot 1 remap fail (681). */
        g_fail_remap_plane_at = 2;
        GstBuffer *out = gst_harness_push_and_pull(h, make_rgba_buf(16, 16));
        CHECK(out != NULL, "slot 1 remap fail breaks loop cleanly (681)");
        if (out)
            gst_buffer_unref(out);

        /* copy_frame_to_slot: map fail (299, 664-665), NULL addr (304-305), smaller height/pitch
         * clamp (311, 314). */
        g_surf_map_mode = 1;
        g_surf_map_at = 1;
        out = gst_harness_push_and_pull(h, make_rgba_buf(16, 16));
        CHECK(out != NULL, "copy_frame_to_slot map fail destroys out_s (299, 664-665)");
        if (out)
            gst_buffer_unref(out);

        g_surf_map_mode = 2;
        g_surf_map_at = 1;
        out = gst_harness_push_and_pull(h, make_rgba_buf(16, 16));
        CHECK(out != NULL, "copy_frame_to_slot NULL addr (304-305)");
        if (out)
            gst_buffer_unref(out);

        g_surf_create_mode = 3;
        g_surf_create_at = 1;
        out = gst_harness_push_and_pull(h, make_rgba_buf(16, 16));
        CHECK(out != NULL, "copy_frame_to_slot smaller height/pitch clamp (311, 314)");
        if (out)
            gst_buffer_unref(out);

        /* Host path with NVBUF_MEM_SYSTEM in_s attached via qdata: covers 626-633, 647-652,
         * 655-656, 688! */
        NvBufSurfaceCreateParams cp;
        memset(&cp, 0, sizeof cp);
        cp.width = 16;
        cp.height = 16;
        cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        cp.layout = NVBUF_LAYOUT_PITCH;
        cp.memType = NVBUF_MEM_SYSTEM;
        NvBufSurface *sys_in = NULL;
        CHECK(__real_NvBufSurfaceCreate(&sys_in, 1, &cp) == 0, "create sys in_s");
        sys_in->numFilled = 1;

        /* 1) in_s happy path (626, 630-633, 688). */
        GstBuffer *bsys = make_rgba_buf(16, 16);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bsys),
                                  g_quark_from_static_string("nvbufsurface"), sys_in, NULL);
        out = gst_harness_push_and_pull(h, bsys);
        CHECK(out != NULL, "host path with NVBUF_MEM_SYSTEM in_s");
        if (out)
            gst_buffer_unref(out);

        /* 2) in_s NvBufSurfaceMap fail (626-628). */
        bsys = make_rgba_buf(16, 16);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bsys),
                                  g_quark_from_static_string("nvbufsurface"), sys_in, NULL);
        g_surf_map_mode = 1;
        g_surf_map_at = 1;
        CHECK(gst_harness_push(h, bsys) == GST_FLOW_ERROR, "in_s map fail (626-628)");

        /* 3) in_s NULL mappedAddr (647-652). */
        bsys = make_rgba_buf(16, 16);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bsys),
                                  g_quark_from_static_string("nvbufsurface"), sys_in, NULL);
        g_surf_map_mode = 2;
        g_surf_map_at = 1;
        CHECK(gst_harness_push(h, bsys) == GST_FLOW_ERROR, "in_s NULL srcp (647-652)");

        /* 4) in_s host_remap_one fail -> hits in_s UnMap in error path (655-656). */
        bsys = make_rgba_buf(16, 16);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bsys),
                                  g_quark_from_static_string("nvbufsurface"), sys_in, NULL);
        g_fail_remap_plane_at = 1;
        CHECK(gst_harness_push(h, bsys) == GST_FLOW_ERROR, "in_s host_remap fail (655-656)");

        NvBufSurfaceDestroy(sys_in);

        /* HIP path with NVBUF_MEM_CUDA_DEVICE in_s (when HIP available): covers hip_remap_one
         * scale tmp surface (395-406), fill_job fail (391), tmp create fail (397-400),
         * hip_remap fail (605-606, 615-616), copy_slot_to_frame map fail (269), NULL addr
         * (274-275), and larger height/width clamp (281, 284). */
        if (gst_nv_dewarper_hip_available()) {
            cp.memType = NVBUF_MEM_CUDA_DEVICE;
            NvBufSurface *dev_in = NULL;
            if (__real_NvBufSurfaceCreate(&dev_in, 1, &cp) == 0 && dev_in &&
                dev_in->memType == NVBUF_MEM_CUDA_DEVICE) {
                dev_in->numFilled = 1;

                /* HIP scale happy path (395-406). */
                GstBuffer *bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                out = gst_harness_push_and_pull(h, bd);
                CHECK(out != NULL, "HIP remap+scale happy path (395-406)");
                if (out)
                    gst_buffer_unref(out);

                /* HIP fill_job fail (391, 605-606, 615-616). */
                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_fail_fill_job_at = 1;
                out = gst_harness_push_and_pull(h, bd);
                CHECK(out != NULL, "HIP fill_job fail falls back cleanly (391, 605-606, 615-616)");
                if (out)
                    gst_buffer_unref(out);

                /* HIP tmp surface create fail (397-400): 1st create is out_s, 2nd is tmp! */
                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_surf_create_mode = 1;
                g_surf_create_at = 2;
                out = gst_harness_push_and_pull(h, bd);
                g_surf_create_mode = 0;
                CHECK(out != NULL, "HIP tmp create fail falls back cleanly (397-400)");
                if (out)
                    gst_buffer_unref(out);

                /* HIP tmp surface wrong memType (386): 2nd create returns NVBUF_MEM_SYSTEM. */
                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_surf_create_mode = 4;
                g_surf_create_at = 2;
                out = gst_harness_push_and_pull(h, bd);
                g_surf_create_mode = 0;
                CHECK(out != NULL, "HIP tmp SYSTEM memType destroys tmp & falls back (386)");
                if (out)
                    gst_buffer_unref(out);

                /* copy_slot_to_frame map fail (269) & NULL addr (274-275) & larger w/h (281,
                 * 284). */
                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_surf_map_mode = 1;
                g_surf_map_at = 1;
                out = gst_harness_push_and_pull(h, bd);
                CHECK(out != NULL, "copy_slot_to_frame map fail falls back (269)");
                if (out)
                    gst_buffer_unref(out);

                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_surf_map_mode = 2;
                g_surf_map_at = 1;
                out = gst_harness_push_and_pull(h, bd);
                CHECK(out != NULL, "copy_slot_to_frame NULL addr falls back (274-275)");
                if (out)
                    gst_buffer_unref(out);

                bd = make_rgba_buf(16, 16);
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(bd),
                                          g_quark_from_static_string("nvbufsurface"), dev_in, NULL);
                g_surf_create_mode = 2;
                g_surf_create_at = 1;
                out = gst_harness_push_and_pull(h, bd);
                CHECK(out != NULL, "copy_slot_to_frame larger w/h clamp (281, 284)");
                if (out)
                    gst_buffer_unref(out);

                NvBufSurfaceDestroy(dev_in);
            }
            else if (dev_in) {
                NvBufSurfaceDestroy(dev_in);
            }
        }
        gst_harness_teardown(h);
    }
    unlink(scale_cfg);
    g_free(scale_cfg);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvdewarper_register(NULL), "register nvdewarper");

    test_cfg_and_math_edges();
    test_element_and_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdewarper faults ok\n");
    return 0;
}
