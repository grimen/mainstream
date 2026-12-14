/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Perspective keeps a landmark; fisheye, pushbroom, vertical cylinder,
 * equirectangular, and horizontal cylindrical move it. Invalid projection
 * ids and malformed configs fail the shipped element instead of emitting a
 * perspective image. Expected samples come from dewarper_oracle.h.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "dewarper_cfg.h"
#include "dewarper_oracle.h"
#include "dewarper_remap.h"
#include "gstnvdewarper.h"
#include "nvbufsurface.h"

#ifndef DEWARPER_FIXTURE_DIR
#define DEWARPER_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static void paint_coords(guint8 *p, gint stride, gint w, gint h)
{
    gint x, y;
    for (y = 0; y < h; y++) {
        guint8 *row = p + y * stride;
        memset(row, 0, (size_t)stride);
        for (x = 0; x < w; x++) {
            guint8 *px = row + x * 4;
            px[0] = (guint8)x;
            px[1] = (guint8)y;
            px[2] = 17;
            px[3] = 255;
        }
    }
}

static GstBuffer *make_coords(void)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    paint_coords(map.data, (gint)info.stride[0], GEO_W, GEO_H);
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static int read_px(GstBuffer *buf, gint x, gint y, guint8 out[4])
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 *p;
    gint stride;
    memset(out, 0, 4);
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (!p || x < 0 || y < 0 || x >= GEO_W || y >= GEO_H) {
        gst_video_frame_unmap(&f);
        return 0;
    }
    memcpy(out, p + y * stride + x * 4, 4);
    gst_video_frame_unmap(&f);
    return 1;
}

static GstBuffer *run_path(const char *path, GstBuffer *in, GstFlowReturn *flow)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *out = NULL;
    GstSegment seg;
    *flow = GST_FLOW_ERROR;
    e = gst_element_factory_make("nvdewarper", NULL);
    CHECK(e != NULL, "factory nvdewarper");
    if (!e) {
        if (in)
            gst_buffer_unref(in);
        return NULL;
    }
    g_object_set(e, "config-file", path, "gpu-id", 0, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = gst_pad_new("src", GST_PAD_SRC);
    recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(recv, &ctx);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               GEO_W, "height", G_TYPE_INT, GEO_H, "framerate", GST_TYPE_FRACTION,
                               30, 1, NULL);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("nvdewarper-geo"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_ref(caps)));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
    if (in)
        *flow = gst_pad_push(push, in);
    if (*flow == GST_FLOW_OK)
        out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    else
        out = g_async_queue_try_pop(ctx.q);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(e);
    return out;
}

static void test_geometry(void)
{
    int i;
    CHECK(DEWARP_GEO_NCASE >= 4, "at least 4 projections");
    for (i = 0; i < DEWARP_GEO_NCASE; i++) {
        const DewarpGeoCase *c = &DEWARP_GEO_CASES[i];
        char path[512];
        char err[160];
        guint8 px[4];
        GstFlowReturn flow = GST_FLOW_ERROR;
        GstBuffer *out;
        snprintf(path, sizeof path, "%s/%s", DEWARPER_FIXTURE_DIR, c->fixture);
        out = run_path(path, make_coords(), &flow);
        CHECK(flow == GST_FLOW_OK && out != NULL, c->name);
        if (!out)
            continue;
        err[0] = '\0';
        if (!read_px(out, c->x, c->y, px) || !geo_pixel_ok(c, px, err, sizeof err))
            CHECK(0, err[0] ? err : c->name);
        else
            geo_report(c, px[0], px[1]);
        gst_buffer_unref(out);
    }
}

static void test_reject(const char *body, const char *tag)
{
    gchar *dir = g_dir_make_tmp("nvdewarper-353-XXXXXX", NULL);
    gchar *path;
    DewarpConfig cfg;
    GstFlowReturn flow = GST_FLOW_OK;
    GstBuffer *out;
    CHECK(dir != NULL, "tmpdir");
    if (!dir)
        return;
    path = g_build_filename(dir, "bad.txt", NULL);
    CHECK(g_file_set_contents(path, body, -1, NULL), tag);
    gst_nv_dewarper_cfg_init(&cfg);
    cfg.output_width = 7;
    CHECK(!gst_nv_dewarper_cfg_parse(path, &cfg), tag);
    CHECK(cfg.output_width == 7 && cfg.n_surfaces == 0,
          "failed parse does not install perspective");
    out = run_path(path, make_coords(), &flow);
    CHECK(flow == GST_FLOW_ERROR, tag);
    CHECK(out == NULL, "invalid config must not emit an image");
    if (out)
        gst_buffer_unref(out);
    unlink(path);
    g_free(path);
    rmdir(dir);
    g_free(dir);
}

static void test_all_projection_models_and_cfg_keys(void)
{
    int sm = -1, dm = -1;
    CHECK(!gst_nv_dewarper_models_from_type(0, &sm, &dm), "type 0 invalid");
    CHECK(!gst_nv_dewarper_models_from_type(NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER + 1, &sm, &dm),
          "type > max invalid");
    for (guint t = NVDS_META_SURFACE_FISH_PUSHBROOM; t <= NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER;
         t++) {
        CHECK(gst_nv_dewarper_models_from_type(t, &sm, &dm), "all 18 projection types map");
    }

    /* Exercise every model pair in dewarper_proj.h including Panini, Stereographic,
     * Fisheye unproject/project, Equirect/Cylinder/VertCyl/Pushbroom project,
     * control=0 perspective fallback, fisheye & Brown distortion, and border address_mode=1. */
    guint8 src_img[16 * 16 * 4];
    guint8 dst_img[16 * 16 * 4];
    paint_coords(src_img, 16 * 4, 16, 16);
    const guint extra_types[] = {
        NVDS_META_SURFACE_FISH_FISH,
        NVDS_META_SURFACE_FISH_EQUIRECT,
        NVDS_META_SURFACE_FISH_PANINI,
        NVDS_META_SURFACE_PERSPECTIVE_PANINI,
        NVDS_META_SURFACE_EQUIRECT_CYLINDER,
        NVDS_META_SURFACE_EQUIRECT_EQUIRECT,
        NVDS_META_SURFACE_EQUIRECT_FISHEYE,
        NVDS_META_SURFACE_EQUIRECT_PANINI,
        NVDS_META_SURFACE_EQUIRECT_PERSPECTIVE,
        NVDS_META_SURFACE_EQUIRECT_PUSHBROOM,
        NVDS_META_SURFACE_EQUIRECT_STEREOGRAPHIC,
        NVDS_META_SURFACE_EQUIRECT_VERTCYLINDER,
        NVDS_META_SURFACE_FISH_PUSHBROOM,
        NVDS_META_SURFACE_FISH_VERTCYL,
        NVDS_META_SURFACE_FISH_CYL,
    };
    for (size_t i = 0; i < sizeof(extra_types) / sizeof(extra_types[0]); i++) {
        DewarpSurface surf;
        DewarpJob job;
        memset(&surf, 0, sizeof surf);
        surf.projection_type = extra_types[i];
        surf.control = 0.6f;
        surf.address_mode = (i & 1) ? 1 : 0;
        surf.src_fov = 120.f;
        surf.top_angle = 30.f;
        surf.bottom_angle = -30.f;
        surf.dist[0] = 0.05f;
        surf.dist[1] = -0.01f;
        surf.dist[2] = 0.002f;
        surf.dist[3] = 0.001f;
        surf.dist[4] = -0.001f;
        g_strlcpy(surf.rot_axes, "xyz", sizeof surf.rot_axes);
        surf.pitch = 5.f;
        surf.yaw = -5.f;
        surf.roll = 2.f;
        CHECK(gst_nv_dewarper_fill_job(&surf, 16, 16, 16, 16, &job), "fill_job all types");
        job.src_pitch = 16 * 4;
        job.dst_pitch = 16 * 4;
        CHECK(gst_nv_dewarper_remap_plane(src_img, dst_img, &job), "remap_plane all types");
    }

    /* control=0 fallback on Panini/Stereographic + direct center ray (r<1e-8) + project models. */
    {
        DewarpJob j;
        memset(&j, 0, sizeof j);
        j.src_w = j.src_h = j.dst_w = j.dst_h = 16;
        j.src_pitch = j.dst_pitch = 16 * 4;
        j.src_fx = j.src_fy = j.dst_fx = j.dst_fy = 8.f;
        j.src_cx = j.src_cy = j.dst_cx = j.dst_cy = 8.f;
        j.R[0] = j.R[4] = j.R[8] = 1.f;
        const int models[] = {DEWARP_MODEL_PERSPECTIVE, DEWARP_MODEL_FISHEYE,
                              DEWARP_MODEL_EQUIRECT,    DEWARP_MODEL_CYLINDER,
                              DEWARP_MODEL_VERTCYL,     DEWARP_MODEL_PANINI,
                              DEWARP_MODEL_PUSHBROOM,   DEWARP_MODEL_STEREOGRAPHIC};
        for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
            j.src_model = models[i];
            j.dst_model = models[i];
            j.control = 0.5f;
            j.address_mode = 1;
            CHECK(gst_nv_dewarper_remap_plane(src_img, dst_img, &j), "model self-map");
            j.control = 0.f;
            CHECK(gst_nv_dewarper_remap_plane(src_img, dst_img, &j), "model control=0 fallback");
        }
        /* Null/invalid guards on remap_plane & scale_plane & cfg helpers. */
        CHECK(!gst_nv_dewarper_remap_plane(NULL, dst_img, &j), "remap null src");
        CHECK(!gst_nv_dewarper_scale_plane(NULL, 16, 16, 64, dst_img, 8, 8, 32, 0),
              "scale null src");
        gst_nv_dewarper_cfg_init(NULL);
        CHECK(!gst_nv_dewarper_cfg_parse(NULL, NULL), "cfg_parse null");
        CHECK(!gst_nv_dewarper_fill_job(NULL, 16, 16, 16, 16, &j), "fill_job null");
    }

    /* Full config file parsing: all optional keys, clamping, extra surfaces, unknown groups. */
    {
        gchar *dir = g_dir_make_tmp("nvdewarper-cfg-XXXXXX", NULL);
        CHECK(dir != NULL, "cfg tmpdir");
        if (dir) {
            gchar *path = g_build_filename(dir, "full.txt", NULL);
            const char *body = "[property]\n"
                               "output-width=64\n"
                               "output-height=48\n"
                               "cuda-memory-type=0\n"
                               "num-batch-buffers=99\n"
                               "dewarp-dump-frames=1\n"
                               "aisle-calibration-file=/tmp/none.csv\n"
                               "spot-calibration-file=/tmp/none2.csv\n"
                               "unknown-prop-key=1\n\n"
                               "[surface0]\n"
                               "projection-type=8\n"
                               "surface-index=0\n"
                               "width=64\n"
                               "height=48\n"
                               "top-angle=25.0\n"
                               "bottom-angle=-25.0\n"
                               "pitch=1.0\n"
                               "yaw=2.0\n"
                               "roll=3.0\n"
                               "rot-axes=xyz\n"
                               "control=0.5\n"
                               "rot-matrix=1;0;0;0;1;0;0;0;1\n"
                               "src-fov=140.0\n"
                               "distortion=0.1;0.01;0.001;0.0001;0.00001;0.000001\n"
                               "cuda-address-mode=1\n"
                               "unknown-surf-key=7\n\n"
                               "[surface1]\nprojection-type=3\nwidth=32\nheight=24\n"
                               "[surface2]\nprojection-type=3\nwidth=32\nheight=24\n"
                               "[surface3]\nprojection-type=3\nwidth=32\nheight=24\n"
                               "[surface4]\nprojection-type=3\nwidth=32\nheight=24\n"
                               "[surfaceBad]\nprojection-type=3\n"
                               "[otherGroup]\nfoo=bar\n";
            CHECK(g_file_set_contents(path, body, -1, NULL), "write full cfg");
            DewarpConfig cfg;
            CHECK(gst_nv_dewarper_cfg_parse(path, &cfg), "parse full cfg");
            CHECK(cfg.num_batch_buffers == DEWARP_MAX_SURFACES, "clamped batch buffers");
            CHECK(cfg.n_surfaces == DEWARP_MAX_SURFACES, "extra surface4 ignored");
            CHECK(cfg.surfaces[0].rot_matrix_valid, "rot-matrix parsed");
            CHECK(cfg.dump_frames == 1, "dump-frames parsed");

            /* Also verify negative num-batch-buffers clamps to 0. */
            g_file_set_contents(path, "[property]\nnum-batch-buffers=-5\n", -1, NULL);
            CHECK(gst_nv_dewarper_cfg_parse(path, &cfg), "parse negative batch");
            CHECK(cfg.num_batch_buffers == 0, "negative clamped to 0");

            /* Verify element properties (nvbuf-memory-type, interpolation-method, empty
             * config-file, num-batch-buffers clamping) and default identity surface transform. */
            GstElement *e = gst_element_factory_make("nvdewarper", NULL);
            CHECK(e != NULL, "make nvdewarper for props");
            if (e) {
                gint mt = -1, im = -1;
                guint nb = 0;
                g_object_set(e, "nvbuf-memory-type", 1, "interpolation-method", 2,
                             "num-batch-buffers", 3, "config-file", "", NULL);
                g_object_get(e, "nvbuf-memory-type", &mt, "interpolation-method", &im,
                             "num-batch-buffers", &nb, NULL);
                CHECK(mt == 1 && im == 2 && nb == 3, "props round-trip");
                gst_object_unref(e);
            }

            /* Run pipeline with empty config (default_identity_surface) and NVBUF_MEM_SYSTEM
             * surface. */
            GstFlowReturn flow = GST_FLOW_ERROR;
            GstBuffer *out = run_path("", make_coords(), &flow);
            CHECK(flow == GST_FLOW_OK && out != NULL, "empty config identity transform");
            if (out)
                gst_buffer_unref(out);

            /* System NvBufSurface-backed input buffer exercises the in_s host mapping path. */
            {
                NvBufSurfaceCreateParams sp;
                NvBufSurface *surf = NULL;
                memset(&sp, 0, sizeof sp);
                sp.width = GEO_W;
                sp.height = GEO_H;
                sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
                sp.layout = NVBUF_LAYOUT_PITCH;
                sp.memType = NVBUF_MEM_SYSTEM;
                if (NvBufSurfaceCreate(&surf, 1, &sp) == 0 && surf) {
                    surf->numFilled = 1;
                    if (NvBufSurfaceMap(surf, 0, -1, NVBUF_MAP_WRITE) == 0) {
                        paint_coords((guint8 *)surf->surfaceList[0].mappedAddr.addr[0],
                                     (gint)surf->surfaceList[0].planeParams.pitch[0], GEO_W, GEO_H);
                        NvBufSurfaceUnMap(surf, 0, -1);
                    }
                    GstBuffer *in = make_coords();
                    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(in),
                                              g_quark_from_static_string("nvbufsurface"), surf,
                                              NULL);
                    flow = GST_FLOW_ERROR;
                    out = run_path("", in, &flow);
                    CHECK(flow == GST_FLOW_OK && out != NULL, "system NvBufSurface input");
                    if (out)
                        gst_buffer_unref(out);
                    NvBufSurfaceDestroy(surf);
                }
            }

            unlink(path);
            g_free(path);
            rmdir(dir);
            g_free(dir);
        }
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdewarper_register(NULL), "register");
    test_geometry();
    test_all_projection_models_and_cfg_keys();
    test_reject("[surface0]\nprojection-type=3\n", "missing [property]");
    test_reject("this is not a key file {{\n", "malformed config");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=99\nwidth=64\nheight=48\n",
                "projection-type 99");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=0\nwidth=64\nheight=48\n",
                "projection-type 0");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=nope\nwidth=64\nheight=48\n",
                "projection-type token");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nwidth=64\nheight=48\n",
                "missing projection-type");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdewarper_geometry: all checks passed\n");
    return 0;
}
