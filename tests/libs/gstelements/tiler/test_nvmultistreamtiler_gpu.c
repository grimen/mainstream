/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU compose contract for nvmultistreamtiler.
 * A CUDA_DEVICE input batch is composed on the device into a device output
 * surface: the tile layout, show-source, custom tiles, the black background
 * of unused tiles and the per-tile object metadata are the host blit's
 * (compute-hw=2), pixel for pixel within a tolerance. A memory:NVMM peer
 * receives the device surface itself with no host download; a system-memory
 * peer receives the frame downloaded once. Output surfaces are reused across
 * frames. SKIP without HIP / without CUDA_DEVICE Create (CTest
 * SKIP_REGULAR_EXPRESSION ^SKIP).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvmultistreamtiler.h"
#include "tiler_blit.h"
#include "tiler_hip.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#ifdef __HIP_PLATFORM_AMD__
#include <hip/hip_runtime_api.h>
#endif

/* Nearest-neighbour sampling is integer arithmetic on both paths. */
#define PIXEL_TOLERANCE 1

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static guint8 pattern(guint slot, guint plane, guint x, guint y, guint c)
{
    return (guint8)(x * (3 + c) + y * (5 + 2 * c) + slot * 41 + plane * 97 + c * 13);
}

/* Every slot gets a distinct gradient, so a wrong source pixel, slot or
 * scale shows up as a pixel difference. */
static int fill_slot(NvBufSurface *s, guint idx)
{
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    int ok = 1;
    for (guint p = 0; p < sp->planeParams.num_planes; p++) {
        guint8 *base = (guint8 *)sp->mappedAddr.addr[p];
        guint bpp = sp->planeParams.bytesPerPix[p];
        if (!base) {
            ok = 0;
            break;
        }
        for (guint y = 0; y < sp->planeParams.height[p]; y++)
            for (guint x = 0; x < sp->planeParams.width[p]; x++)
                for (guint c = 0; c < bpp; c++)
                    base[y * sp->planeParams.pitch[p] + x * bpp + c] = pattern(idx, p, x, y, c);
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return ok && NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
}

/* A CUDA_DEVICE batch of n slots, as the streammux sends it: linear HIP
 * memory when contiguous, VA images otherwise (when VA is present). Slot i
 * carries source ids[i] (i when ids is NULL). */
static GstBuffer *make_device_batch_fmt(NvBufSurfaceColorFormat cfmt, guint w, guint h, guint n,
                                        gboolean contiguous, const guint *ids)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = cfmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = contiguous;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, n, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = n;
    for (guint i = 0; i < n; i++) {
        if (!fill_slot(s, i)) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    }
    GstVideoFormat vf =
        cfmt == NVBUF_COLOR_FORMAT_RGBA ? GST_VIDEO_FORMAT_RGBA : GST_VIDEO_FORMAT_NV12;
    GstVideoInfo info;
    gst_video_info_set_format(&info, vf, (gint)w, (gint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    /* Dummy host pixels: a host blit of the GstBuffer bytes cannot match. */
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    NvDsBatchMeta *bm = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = ids ? ids[i] : i;
        fm->source_id = ids ? ids[i] : i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstBuffer *make_device_batch(guint w, guint h, guint8 y0, guint8 y1)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 2, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 2;
    guint8 yv[2] = {y0, y1};
    for (guint i = 0; i < 2; i++) {
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
        guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
        for (guint row = 0; y && row < sp->planeParams.height[0]; row++)
            memset(y + row * sp->planeParams.pitch[0], yv[i], sp->planeParams.width[0]);
        for (guint row = 0; uv && row < sp->planeParams.height[1]; row++)
            memset(uv + row * sp->planeParams.pitch[1], 128,
                   sp->planeParams.width[1] * sp->planeParams.bytesPerPix[1]);
        NvBufSurfaceUnMap(s, (int)i, -1);
        if (!y || !uv || NvBufSurfaceSyncForDevice(s, (int)i, -1) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    }
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, (gint)w, (gint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    NvDsBatchMeta *bm = nvds_create_batch_meta(2);
    for (guint i = 0; i < 2; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = i;
        fm->source_id = i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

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

static GstStaticPadTemplate nvmm_only_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ NV12, RGBA }"));

/* A system-memory consumer: the tiler offers memory:NVMM first, so a pad
 * without a template would receive the device surface. */
static GstStaticPadTemplate sys_only_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw"));

static GstPad *make_recv_pad_full(RecvCtx *ctx, gboolean nvmm_only)
{
    GstPad *pad = gst_pad_new_from_static_template(
        nvmm_only ? &nvmm_only_sink_tmpl : &sys_only_sink_tmpl, "sink");
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    return make_recv_pad_full(ctx, FALSE);
}

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *raw_caps(const char *fmt, gint w, gint h)
{
    GstCaps *c =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmt, "width", G_TYPE_INT, w,
                            "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    gst_caps_set_features(c, 0, gst_caps_features_from_string("memory:NVMM"));
    return c;
}

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("tiler-hip")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static guint8 y_at(GstBuffer *buf, gint w, gint h, gint x, gint y)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (p && x >= 0 && y >= 0 && x < w && y < h)
        v = p[y * stride + x];
    gst_video_frame_unmap(&f);
    return v;
}

/* ---- Harness: one tiler between a push pad and a collecting pad --------------------------- */

typedef struct {
    GstElement *tiler;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
} Harness;

typedef struct {
    guint rows, cols, width, height;
    gint show_source;
    gboolean square;
    gpointer custom;
} Layout;

static gboolean harness_start(Harness *h, const Layout *l, guint compute_hw, gboolean nvmm_out,
                              GstCaps *caps)
{
    memset(h, 0, sizeof(*h));
    h->caps = caps;
    h->ctx.q = g_async_queue_new();
    h->tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    if (!h->tiler)
        return FALSE;
    g_object_set(h->tiler, "rows", l->rows, "columns", l->cols, "width", l->width, "height",
                 l->height, "show-source", l->show_source, "square-seq-grid", l->square,
                 "compute-hw", compute_hw, NULL);
    if (l->custom)
        g_object_set(h->tiler, "custom-tile-config", l->custom, NULL);
    h->sink = gst_element_get_static_pad(h->tiler, "sink");
    h->src = gst_element_get_static_pad(h->tiler, "src");
    h->push = make_push_pad();
    h->recv = make_recv_pad_full(&h->ctx, nvmm_out);
    if (gst_pad_link(h->push, h->sink) != GST_PAD_LINK_OK ||
        gst_pad_link(h->src, h->recv) != GST_PAD_LINK_OK)
        return FALSE;
    if (gst_element_set_state(h->tiler, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    return push_preamble(h->push, caps);
}

static GstBuffer *harness_push(Harness *h, GstBuffer *in, GstFlowReturn *ret)
{
    GstFlowReturn r = in ? gst_pad_push(h->push, in) : GST_FLOW_ERROR;
    if (ret)
        *ret = r;
    return r == GST_FLOW_OK ? g_async_queue_timeout_pop(h->ctx.q, (guint64)5000 * 1000) : NULL;
}

static void harness_stop(Harness *h)
{
    if (h->tiler)
        gst_element_set_state(h->tiler, GST_STATE_NULL);
    if (h->push) {
        gst_pad_set_active(h->push, FALSE);
        gst_object_unref(h->push);
    }
    if (h->recv) {
        gst_pad_set_active(h->recv, FALSE);
        gst_object_unref(h->recv);
    }
    if (h->sink)
        gst_object_unref(h->sink);
    if (h->src)
        gst_object_unref(h->src);
    if (h->caps)
        gst_caps_unref(h->caps);
    if (h->ctx.q)
        g_async_queue_unref(h->ctx.q);
    if (h->tiler)
        gst_object_unref(h->tiler);
}

/* Tight-packed planes of one output frame. A memory:NVMM output is read
 * back from its device surface; a system-memory one from its bytes. */
static guint8 *frame_bytes(GstBuffer *buf, GstVideoFormat fmt, gint w, gint h, gboolean nvmm,
                           gsize *size)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    guint nplanes = GST_VIDEO_INFO_N_PLANES(&info);
    gsize row[2], rows[2];
    gsize total = 0;
    for (guint p = 0; p < nplanes; p++) {
        row[p] = (gsize)GST_VIDEO_INFO_COMP_WIDTH(&info, p) *
                 (gsize)GST_VIDEO_INFO_COMP_PSTRIDE(&info, p);
        if (fmt == GST_VIDEO_FORMAT_NV12 && p == 1)
            row[p] = (gsize)(w / 2) * 2;
        rows[p] = (gsize)GST_VIDEO_INFO_COMP_HEIGHT(&info, p);
        if (fmt == GST_VIDEO_FORMAT_NV12 && p == 1)
            rows[p] = (gsize)(h / 2);
        total += row[p] * rows[p];
    }
    guint8 *out = g_malloc0(total);
    guint8 *d = out;
    *size = total;
    if (nvmm) {
        NvBufSurface *s = gst_nv_tiler_peek_surface(buf);
        if (!s || NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) != 0) {
            g_free(out);
            return NULL;
        }
        for (guint p = 0; p < nplanes; p++) {
            const guint8 *src = s->surfaceList[0].mappedAddr.addr[p];
            for (gsize y = 0; src && y < rows[p]; y++, d += row[p])
                memcpy(d, src + y * s->surfaceList[0].planeParams.pitch[p], row[p]);
        }
        NvBufSurfaceUnMap(s, 0, -1);
        return out;
    }
    GstVideoFrame f;
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ)) {
        g_free(out);
        return NULL;
    }
    for (guint p = 0; p < nplanes; p++) {
        const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&f, p);
        gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&f, p);
        for (gsize y = 0; y < rows[p]; y++, d += row[p])
            memcpy(d, src + y * (gsize)stride, row[p]);
    }
    gst_video_frame_unmap(&f);
    return out;
}

static guint count_mismatches(const guint8 *a, const guint8 *b, gsize n, guint *max_diff)
{
    guint bad = 0;
    *max_diff = 0;
    for (gsize i = 0; i < n; i++) {
        guint d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
        if (d > *max_diff)
            *max_diff = d;
        if (d > PIXEL_TOLERANCE)
            bad++;
    }
    return bad;
}

/* Runs one input through the device path (compute-hw=1: no host fallback)
 * and the host reference (compute-hw=2), and compares the frames. */
static void compare_device_to_host(const char *label, const Layout *l, NvBufSurfaceColorFormat cfmt,
                                   guint in_w, guint in_h, guint n, gboolean contiguous,
                                   gboolean nvmm_out, const guint *ids, guint launches)
{
    char msg[256];
    const char *fmt_name = cfmt == NVBUF_COLOR_FORMAT_RGBA ? "RGBA" : "NV12";
    GstVideoFormat vf =
        cfmt == NVBUF_COLOR_FORMAT_RGBA ? GST_VIDEO_FORMAT_RGBA : GST_VIDEO_FORMAT_NV12;
    printf("test %s %s %s %s\n", label, fmt_name, contiguous ? "linear" : "va",
           nvmm_out ? "nvmm" : "system");
    GstBuffer *in = make_device_batch_fmt(cfmt, in_w, in_h, n, contiguous, ids);
    snprintf(msg, sizeof msg, "%s %s: device batch", label, fmt_name);
    CHECK(in != NULL, msg);
    if (!in)
        return;
    Harness dev, host;
    CHECK(harness_start(&dev, l, 1, nvmm_out, raw_caps(fmt_name, (gint)in_w, (gint)in_h)),
          "device harness");
    CHECK(harness_start(&host, l, 2, FALSE, raw_caps(fmt_name, (gint)in_w, (gint)in_h)),
          "host harness");
    guint64 d2h0 = gst_nv_tiler_hip_d2h_count();
    guint64 h2d0 = gst_nv_tiler_hip_h2d_count();
    guint64 launch0 = gst_nv_tiler_hip_launch_count();
    GstFlowReturn r1 = GST_FLOW_ERROR, r2 = GST_FLOW_ERROR;
    GstBuffer *a = harness_push(&dev, gst_buffer_ref(in), &r1);
    guint64 d2h1 = gst_nv_tiler_hip_d2h_count();
    guint64 launch1 = gst_nv_tiler_hip_launch_count();
    GstBuffer *b = harness_push(&host, in, &r2);
    snprintf(msg, sizeof msg, "%s %s: device compose succeeds without host fallback", label,
             fmt_name);
    CHECK(r1 == GST_FLOW_OK && a, msg);
    snprintf(msg, sizeof msg, "%s %s: host reference", label, fmt_name);
    CHECK(r2 == GST_FLOW_OK && b, msg);
    /* One launch per 32 tiles, unless the caller expects more: tiles that
     * overlap are composed in their own ordered launch, so the later tile
     * wins as it does in the host blit. */
    if (!launches)
        launches = (n + 31) / 32;
    snprintf(msg, sizeof msg, "%s %s: %u compose launch(es) for the batch (got %u)", label,
             fmt_name, launches, (guint)(launch1 - launch0));
    CHECK(launch1 - launch0 == launches, msg);
    snprintf(msg, sizeof msg, "%s %s: no pixel upload", label, fmt_name);
    CHECK(gst_nv_tiler_hip_h2d_count() == h2d0, msg);
    snprintf(msg, sizeof msg, "%s %s: %s", label, fmt_name,
             nvmm_out ? "memory:NVMM output is not downloaded" : "one download per frame");
    CHECK(d2h1 - d2h0 == (nvmm_out ? 0u : 1u), msg);
    if (a && b) {
        NvBufSurface *os = gst_nv_tiler_peek_surface(a);
        snprintf(msg, sizeof msg, "%s %s: output carries a CUDA_DEVICE surface", label, fmt_name);
        CHECK(os && os->memType == NVBUF_MEM_CUDA_DEVICE && os->numFilled == 1, msg);
        if (nvmm_out) {
            snprintf(msg, sizeof msg, "%s %s: NVMM buffer is the surface descriptor", label,
                     fmt_name);
            CHECK(gst_buffer_get_size(a) == sizeof(NvBufSurface), msg);
        }
        gsize na = 0, nb = 0;
        guint8 *pa = frame_bytes(a, vf, (gint)l->width, (gint)l->height, nvmm_out, &na);
        guint8 *pb = frame_bytes(b, vf, (gint)l->width, (gint)l->height, FALSE, &nb);
        snprintf(msg, sizeof msg, "%s %s: read both frames", label, fmt_name);
        CHECK(pa && pb && na == nb, msg);
        if (pa && pb && na == nb) {
            guint max_diff = 0;
            guint bad = count_mismatches(pa, pb, na, &max_diff);
            snprintf(msg, sizeof msg,
                     "%s %s %s: device frame equals host reference (%u of %zu bytes off, "
                     "max diff %u)",
                     label, fmt_name, contiguous ? "linear" : "va", bad, (size_t)na, max_diff);
            CHECK(bad == 0, msg);
        }
        g_free(pa);
        g_free(pb);
    }
    if (a)
        gst_buffer_unref(a);
    if (b)
        gst_buffer_unref(b);
    harness_stop(&dev);
    harness_stop(&host);
}

typedef struct {
    uint32_t sourceId;
    float x, y, width, height;
} TestCustomTile;

typedef struct {
    TestCustomTile *tiles;
    uint32_t length;
} TestCustomTileConfig;

static void test_device_matches_host(void)
{
    static TestCustomTile custom_tiles[] = {{2, 0.05f, 0.1f, 0.5f, 0.45f},
                                            {0, 0.53f, 0.31f, 0.4f, 0.6f}};
    static TestCustomTileConfig custom = {custom_tiles, 2};
    /* 2x2 grid whose size does not divide: remainder strips and the fourth
     * tile stay black. */
    const Layout grid = {2, 2, 203, 117, -1, FALSE, NULL};
    const Layout show = {1, 3, 160, 90, 1, FALSE, NULL};
    const Layout square = {1, 1, 250, 150, -1, TRUE, NULL};
    const Layout custom_layout = {1, 1, 301, 171, -1, FALSE, &custom};
    /* The host blit draws custom tiles in list order, so where two tiles
     * cover the same output pixels the later one shows; the device compose
     * must agree. Source 1 sits exactly on top of source 0. */
    static TestCustomTile stacked_tiles[] = {{0, 0.1f, 0.1f, 0.8f, 0.8f},
                                             {1, 0.1f, 0.1f, 0.8f, 0.8f}};
    static TestCustomTileConfig stacked = {stacked_tiles, 2};
    const Layout stacked_layout = {1, 1, 301, 171, -1, FALSE, &stacked};
    const NvBufSurfaceColorFormat fmts[] = {NVBUF_COLOR_FORMAT_RGBA, NVBUF_COLOR_FORMAT_NV12};
    for (guint f = 0; f < G_N_ELEMENTS(fmts); f++) {
        for (int contiguous = 1; contiguous >= 0; contiguous--) {
            compare_device_to_host("grid 2x2, 3 of 4 tiles", &grid, fmts[f], 70, 46, 3, contiguous,
                                   FALSE, NULL, 0);
            compare_device_to_host("show-source=1", &show, fmts[f], 64, 36, 3, contiguous, FALSE,
                                   NULL, 0);
            compare_device_to_host("square-seq-grid, 5 sources", &square, fmts[f], 48, 30, 5,
                                   contiguous, FALSE, NULL, 0);
            /* The two custom tiles overlap: two ordered launches. */
            compare_device_to_host("custom tiles", &custom_layout, fmts[f], 66, 40, 3, contiguous,
                                   FALSE, NULL, 2);
            compare_device_to_host("one custom tile over another", &stacked_layout, fmts[f], 66, 40,
                                   3, contiguous, FALSE, NULL, 2);
            compare_device_to_host("grid 2x2 to memory:NVMM", &grid, fmts[f], 70, 46, 3, contiguous,
                                   TRUE, NULL, 0);
        }
    }
    /* Tiles follow source_id, not the batch slot. */
    const guint ids[3] = {2, 0, 1};
    compare_device_to_host("source ids out of slot order", &grid, NVBUF_COLOR_FORMAT_RGBA, 70, 46,
                           3, TRUE, FALSE, ids, 0);
    /* More placements than one launch carries. */
    const Layout big = {6, 7, 420, 240, -1, FALSE, NULL};
    compare_device_to_host("40 sources", &big, NVBUF_COLOR_FORMAT_RGBA, 32, 18, 40, TRUE, TRUE,
                           NULL, 0);
    compare_device_to_host("40 sources", &big, NVBUF_COLOR_FORMAT_NV12, 32, 18, 40, TRUE, FALSE,
                           NULL, 0);
}

static void test_black_background(void)
{
    printf("test unused tiles are black\n");
    const Layout grid = {2, 2, 64, 64, -1, FALSE, NULL};
    Harness h;
    CHECK(harness_start(&h, &grid, 1, FALSE, raw_caps("NV12", 32, 32)), "harness");
    /* The first frame fills all four tiles; the next has one source, so
     * the reused output surface must be cleared again. */
    GstBuffer *out = harness_push(
        &h, make_device_batch_fmt(NVBUF_COLOR_FORMAT_NV12, 32, 32, 4, TRUE, NULL), NULL);
    if (out)
        gst_buffer_unref(out);
    out = harness_push(&h, make_device_batch_fmt(NVBUF_COLOR_FORMAT_NV12, 32, 32, 1, TRUE, NULL),
                       NULL);
    CHECK(out != NULL, "second frame");
    if (out) {
        CHECK(y_at(out, 64, 64, 40, 40) == 0 && y_at(out, 64, 64, 40, 5) == 0,
              "tiles of absent sources are black on a reused surface");
        CHECK(y_at(out, 64, 64, 5, 5) == pattern(0, 0, 5, 5, 0), "the present source is drawn");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

static void test_object_meta_on_device_path(void)
{
    printf("test object meta rescaled on the device path\n");
    const Layout grid = {1, 2, 200, 100, -1, FALSE, NULL};
    Harness h;
    CHECK(harness_start(&h, &grid, 1, FALSE, raw_caps("RGBA", 50, 50)), "harness");
    GstBuffer *in = make_device_batch_fmt(NVBUF_COLOR_FORMAT_RGBA, 50, 50, 2, TRUE, NULL);
    if (in) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(in);
        NvDsFrameMeta *fm = bm->frame_meta_list->next->data;
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
        obj->rect_params.left = 10;
        obj->rect_params.top = 20;
        obj->rect_params.width = 5;
        obj->rect_params.height = 10;
        nvds_add_obj_meta_to_frame(fm, obj, NULL);
    }
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "output");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *fm = NULL;
        for (NvDsFrameMetaList *fl = bm ? bm->frame_meta_list : NULL; fl; fl = fl->next)
            if (((NvDsFrameMeta *)fl->data)->source_id == 1)
                fm = fl->data;
        NvDsObjectMeta *o = fm && fm->obj_meta_list ? fm->obj_meta_list->data : NULL;
        /* Tile 1 is 100x100 at x=100: scale 2, offset 100. */
        CHECK(o && o->rect_params.left == 120 && o->rect_params.top == 40 &&
                  o->rect_params.width == 10 && o->rect_params.height == 20,
              "box of source 1 rescaled into its tile");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

static void test_output_surface_reused(void)
{
    printf("test output surfaces are reused across frames\n");
    const Layout grid = {1, 2, 64, 32, -1, FALSE, NULL};
    const gboolean nvmm_modes[2] = {FALSE, TRUE};
    for (guint m = 0; m < 2; m++) {
        Harness h;
        CHECK(harness_start(&h, &grid, 1, nvmm_modes[m], raw_caps("RGBA", 32, 32)), "harness");
        GstBuffer *in = make_device_batch_fmt(NVBUF_COLOR_FORMAT_RGBA, 32, 32, 2, TRUE, NULL);
        CHECK(in != NULL, "input");
        if (!in) {
            harness_stop(&h);
            continue;
        }
        GstBuffer *a = harness_push(&h, gst_buffer_ref(in), NULL);
        GstBuffer *b = harness_push(&h, gst_buffer_ref(in), NULL);
        NvBufSurface *sa = a ? gst_nv_tiler_peek_surface(a) : NULL;
        NvBufSurface *sb = b ? gst_nv_tiler_peek_surface(b) : NULL;
        CHECK(sa && sb && sa != sb, "a held output surface is not reused");
        void *data_a = sa ? sa->surfaceList[0].dataPtr : NULL;
        if (a)
            gst_buffer_unref(a);
        if (b)
            gst_buffer_unref(b);
        GstBuffer *c = harness_push(&h, gst_buffer_ref(in), NULL);
        NvBufSurface *sc = c ? gst_nv_tiler_peek_surface(c) : NULL;
        CHECK(sc && (sc == sa || sc == sb), "a released output surface serves the next frame");
        CHECK(sc && (sc->surfaceList[0].dataPtr == data_a || sc == sb),
              "the reused surface keeps its device memory");
        if (c)
            gst_buffer_unref(c);
        for (guint i = 0; i < 50; i++) {
            GstBuffer *o = harness_push(&h, gst_buffer_ref(in), NULL);
            NvBufSurface *so = o ? gst_nv_tiler_peek_surface(o) : NULL;
            CHECK(so == sa || so == sb, "steady state reuses the same surfaces");
            if (o)
                gst_buffer_unref(o);
        }
        gst_buffer_unref(in);
        harness_stop(&h);
    }
}

/* A shallow copy of a memory:NVMM output keeps its surface alive. */
static void test_nvmm_copy_outlives_buffer(void)
{
    printf("test memory:NVMM output copy keeps the surface\n");
    const Layout grid = {1, 1, 32, 32, -1, FALSE, NULL};
    Harness h;
    CHECK(harness_start(&h, &grid, 1, TRUE, raw_caps("RGBA", 32, 32)), "harness");
    GstBuffer *out = harness_push(
        &h, make_device_batch_fmt(NVBUF_COLOR_FORMAT_RGBA, 32, 32, 1, TRUE, NULL), NULL);
    CHECK(out != NULL, "output");
    if (out) {
        GstBuffer *copy = gst_buffer_copy(out);
        NvBufSurface *s = gst_nv_tiler_peek_surface(out);
        gst_buffer_unref(out);
        /* The next frame must not reuse the surface the copy still points at. */
        GstBuffer *next = harness_push(
            &h, make_device_batch_fmt(NVBUF_COLOR_FORMAT_RGBA, 32, 32, 1, TRUE, NULL), NULL);
        NvBufSurface *cs = gst_nv_tiler_peek_surface(copy);
        CHECK(cs == s, "the copy still describes the same surface");
        CHECK(next && gst_nv_tiler_peek_surface(next) != s, "a surface in use is not reused");
        if (next)
            gst_buffer_unref(next);
        gst_buffer_unref(copy);
    }
    harness_stop(&h);
}

static void test_format_mismatch_is_error(void)
{
    printf("test compute-hw=1 format mismatch\n");
    const Layout grid = {1, 1, 32, 32, -1, FALSE, NULL};
    Harness h;
    CHECK(harness_start(&h, &grid, 1, FALSE, raw_caps("NV12", 32, 32)), "harness");
    GstFlowReturn r = GST_FLOW_OK;
    GstBuffer *out =
        harness_push(&h, make_device_batch_fmt(NVBUF_COLOR_FORMAT_RGBA, 32, 32, 1, TRUE, NULL), &r);
    CHECK(r != GST_FLOW_OK && out == NULL, "RGBA surface under NV12 caps fails on the device");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

static void test_device_batch_d2d(void)
{
    printf("test CUDA_DEVICE HIP D2D tiles\n");
    GstElement *tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    CHECK(tiler != NULL, "factory nvmultistreamtiler");
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    CHECK(push_preamble(push, caps), "preamble");

    GstBuffer *in = make_device_batch(32, 32, 99, 44);
    CHECK(in != NULL, "CUDA_DEVICE 2-slot batch");
    guint64 h2d0 = gst_nv_tiler_hip_h2d_count();
    guint64 d2d0 = gst_nv_tiler_hip_d2d_count();
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push device batch");
    GstBuffer *out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "tiler emitted");
    if (out) {
        guint8 t0 = y_at(out, 64, 32, 1, 1);
        guint8 t1 = y_at(out, 64, 32, 33, 1);
        CHECK(t0 == 99, "HIP: slot 0 fill in tile 0");
        CHECK(t1 == 44, "HIP: slot 1 fill in tile 1");
        CHECK(gst_nv_tiler_hip_d2d_count() > d2d0, "HIP D2D tile path used");
        CHECK(gst_nv_tiler_hip_h2d_count() == h2d0, "device input does not H2D");
        gst_buffer_unref(out);
    }
    gst_element_set_state(tiler, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(tiler);
}

/* expect_d2d: 1 if the HIP D2D counter must rise, 0 if it must stay put.
 * expect_cuda_out: 1 CUDA_DEVICE output surface, 0 must not carry one, -1 skip.
 */
static void push_device_grid(const char *label, guint compute_hw, gint mem_type, int expect_d2d,
                             int expect_cuda_out)
{
    char msg[192];
    printf("test %s\n", label);
    GstElement *tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    snprintf(msg, sizeof msg, "%s: factory", label);
    CHECK(tiler != NULL, msg);
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, "compute-hw",
                 compute_hw, "nvbuf-memory-type", mem_type, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    snprintf(msg, sizeof msg, "%s: link sink", label);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, msg);
    snprintf(msg, sizeof msg, "%s: link src", label);
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, msg);
    snprintf(msg, sizeof msg, "%s: playing", label);
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, msg);
    GstCaps *caps = nv12_caps(32, 32);
    snprintf(msg, sizeof msg, "%s: preamble", label);
    CHECK(push_preamble(push, caps), msg);

    GstBuffer *in = make_device_batch(32, 32, 99, 44);
    snprintf(msg, sizeof msg, "%s: CUDA_DEVICE 2-slot batch", label);
    CHECK(in != NULL, msg);
    guint64 d2d0 = gst_nv_tiler_hip_d2d_count();
    if (in) {
        snprintf(msg, sizeof msg, "%s: push device batch", label);
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, msg);
    }
    GstBuffer *out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    snprintf(msg, sizeof msg, "%s: tiler emitted", label);
    CHECK(out != NULL, msg);
    if (out) {
        guint8 t0 = y_at(out, 64, 32, 1, 1);
        guint8 t1 = y_at(out, 64, 32, 33, 1);
        snprintf(msg, sizeof msg, "%s: slot 0 fill in tile 0", label);
        CHECK(t0 == 99, msg);
        snprintf(msg, sizeof msg, "%s: slot 1 fill in tile 1", label);
        CHECK(t1 == 44, msg);
        if (expect_d2d) {
            snprintf(msg, sizeof msg, "%s: HIP D2D tile path used", label);
            CHECK(gst_nv_tiler_hip_d2d_count() > d2d0, msg);
        }
        else {
            snprintf(msg, sizeof msg, "%s: HIP D2D count unchanged", label);
            CHECK(gst_nv_tiler_hip_d2d_count() == d2d0, msg);
        }
        if (expect_cuda_out >= 0) {
            NvBufSurface *os = gst_nv_tiler_peek_surface(out);
            if (expect_cuda_out) {
                snprintf(msg, sizeof msg, "%s: output carries CUDA_DEVICE NvBufSurface", label);
                CHECK(os && os->memType == NVBUF_MEM_CUDA_DEVICE, msg);
            }
            else {
                snprintf(msg, sizeof msg, "%s: output is not a CUDA_DEVICE NvBufSurface", label);
                CHECK(!os || os->memType != NVBUF_MEM_CUDA_DEVICE, msg);
            }
        }
        gst_buffer_unref(out);
    }
    gst_element_set_state(tiler, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(tiler);
}

static void test_compute_hw_and_memory_type(void)
{
    /* VIC: no hardware path on this box. Host grid, D2D counter stays put. */
    push_device_grid("compute-hw=2 host blit", 2, 0, 0, 0);
    /* auto + pinned: host blit, no CUDA_DEVICE output surface. */
    push_device_grid("nvbuf-memory-type=1 compute-hw=0", 0, 1, 0, 0);
    /* auto + cuda-device: device compose, device output surface. */
    push_device_grid("nvbuf-memory-type=2 compute-hw=0", 0, 2, 1, 1);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nv_tiler_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvmultistreamtiler_register(NULL), "register");
    GstBuffer *probe = make_device_batch(32, 32, 1, 2);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_batch_d2d();
    test_compute_hw_and_memory_type();
    test_device_matches_host();
    test_black_background();
    test_object_meta_on_device_path();
    test_output_surface_reused();
    test_nvmm_copy_outlives_buffer();
    test_format_mismatch_is_error();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler_gpu: all checks passed\n");
    return 0;
}
