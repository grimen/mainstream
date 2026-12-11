/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU contract tests for nvdsxfer, beyond test_nvdsxfer.c.
 *
 * Sources: the public DS 9.1 Gst-nvdsxfer page (factory nvdsxfer, NV12/I420/RGBA
 * video/x-raw caps, properties batch-size and nvbuf-memory-type with values
 * nvbuf-mem-default / cuda-pinned / cuda-device / cuda-unified, batched
 * NvBufSurface in and out, metadata passes through) and includes/nvbufsurface.h
 * (NvBufSurfaceCopy: source and destination must have the same buffer and batch
 * size; numFilled counts the valid buffers of a batch of batchSize slots; the
 * pitch-linear plane layout). Every transferred byte is compared with the
 * source. The HIP paths live in test_nvdsxfer_gpu.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsxfer.h"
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

/* ---------------------------------------------------------------- helpers */

static guint8 pattern(guint slot, guint plane, guint row, guint col)
{
    return (guint8)(slot * 53u + plane * 37u + row * 7u + col * 3u + 1u);
}

static NvBufSurface *make_surface(NvBufSurfaceColorFormat fmt, guint w, guint h, guint slots)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&s, slots, &p) != 0)
        return NULL;
    /* Created surfaces start with numFilled 0 (nvbufsurface.h); these
     * fixtures are full batches, as a producer would mark them. */
    s->numFilled = slots;
    return s;
}

/* Fill every plane of every slot with pattern(); 1 on success. */
static int fill_surface(NvBufSurface *s)
{
    guint i, p, r, c;
    for (i = 0; i < s->batchSize; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0)
            return 0;
        for (p = 0; p < sp->planeParams.num_planes; p++) {
            guint8 *base = sp->mappedAddr.addr[p];
            guint bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            if (!base) {
                NvBufSurfaceUnMap(s, (int)i, -1);
                return 0;
            }
            for (r = 0; r < sp->planeParams.height[p]; r++)
                for (c = 0; c < bytes; c++)
                    base[r * sp->planeParams.pitch[p] + c] = pattern(i, p, r, c);
        }
        NvBufSurfaceUnMap(s, (int)i, -1);
        NvBufSurfaceSyncForDevice(s, (int)i, -1);
    }
    return 1;
}

/* 1 when slots [0, n) of s hold pattern() in every visible byte. */
static int surface_matches(NvBufSurface *s, guint n)
{
    guint i, p, r, c;
    int ok = 1;
    for (i = 0; i < n && ok; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_READ) != 0)
            return 0;
        NvBufSurfaceSyncForCpu(s, (int)i, -1);
        for (p = 0; p < sp->planeParams.num_planes && ok; p++) {
            const guint8 *base = sp->mappedAddr.addr[p];
            guint bytes = sp->planeParams.width[p] * sp->planeParams.bytesPerPix[p];
            if (!base) {
                ok = 0;
                break;
            }
            for (r = 0; r < sp->planeParams.height[p] && ok; r++)
                for (c = 0; c < bytes; c++)
                    if (base[r * sp->planeParams.pitch[p] + c] != pattern(i, p, r, c)) {
                        ok = 0;
                        break;
                    }
        }
        NvBufSurfaceUnMap(s, (int)i, -1);
    }
    return ok;
}

static int same_layout(const NvBufSurface *a, const NvBufSurface *b, guint n)
{
    guint i, p;
    for (i = 0; i < n; i++) {
        const NvBufSurfaceParams *x = &a->surfaceList[i];
        const NvBufSurfaceParams *y = &b->surfaceList[i];
        if (x->width != y->width || x->height != y->height || x->colorFormat != y->colorFormat ||
            y->layout != NVBUF_LAYOUT_PITCH ||
            x->planeParams.num_planes != y->planeParams.num_planes)
            return 0;
        for (p = 0; p < x->planeParams.num_planes; p++)
            if (x->planeParams.width[p] != y->planeParams.width[p] ||
                x->planeParams.height[p] != y->planeParams.height[p] ||
                x->planeParams.bytesPerPix[p] != y->planeParams.bytesPerPix[p])
                return 0;
    }
    return 1;
}

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstCaps *raw_caps(const char *fmt, gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmt, "width", G_TYPE_INT, w,
                               "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

/* Buffer that carries surface s (qdata, the in-process DS convention) plus
 * a two-frame NvDsBatchMeta. Takes ownership of s. */
static GstBuffer *wrap_surface(NvBufSurface *s, const GstVideoInfo *info)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(info), NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(s->batchSize);
    guint i;
    gst_buffer_memset(buf, 0, 0, GST_VIDEO_INFO_SIZE(info));
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    for (i = 0; i < s->numFilled; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->source_id = 40 + i;
        fm->batch_id = i;
        fm->frame_num = 100 + i;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

typedef struct {
    GstElement *xfer;
    GstPad *push;
    GstPad *recv;
    GAsyncQueue *q;
} Harness;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    Harness *h = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(h->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static gboolean recv_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    return gst_pad_query_default(pad, parent, query);
}

/* Element linked between a source pad we push on and a sink pad that queues
 * output buffers. Properties are applied before the caps are sent. */
static int harness_start(Harness *h, GstCaps *caps, const char *first_prop, ...)
{
    GstPad *sink, *src;
    GstSegment seg;
    va_list ap;
    memset(h, 0, sizeof(*h));
    h->xfer = gst_element_factory_make("nvdsxfer", NULL);
    if (!h->xfer)
        return 0;
    if (first_prop) {
        va_start(ap, first_prop);
        g_object_set_valist(G_OBJECT(h->xfer), first_prop, ap);
        va_end(ap);
    }
    h->q = g_async_queue_new();
    h->push = gst_pad_new("src", GST_PAD_SRC);
    h->recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(h->recv, h);
    gst_pad_set_chain_function(h->recv, recv_chain);
    gst_pad_set_event_function(h->recv, recv_event);
    gst_pad_set_query_function(h->recv, recv_query);
    gst_pad_set_active(h->push, TRUE);
    gst_pad_set_active(h->recv, TRUE);
    sink = gst_element_get_static_pad(h->xfer, "sink");
    src = gst_element_get_static_pad(h->xfer, "src");
    gst_pad_link(h->push, sink);
    gst_pad_link(src, h->recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    if (gst_element_set_state(h->xfer, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        return 0;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(h->push, gst_event_new_stream_start("nvdsxfer-contract")))
        return 0;
    if (!gst_pad_push_event(h->push, gst_event_new_caps(gst_caps_ref(caps))))
        return 0;
    return gst_pad_push_event(h->push, gst_event_new_segment(&seg));
}

/* Pushes are synchronous: anything the element emits is queued before
 * gst_pad_push returns, so error cases check the queue without waiting. */
static GstBuffer *harness_pop(Harness *h)
{
    return g_async_queue_timeout_pop(h->q, (guint64)2000 * 1000);
}

static void harness_stop(Harness *h)
{
    GstBuffer *b;
    if (h->xfer) {
        gst_element_set_state(h->xfer, GST_STATE_NULL);
        gst_object_unref(h->xfer);
    }
    if (h->push) {
        gst_pad_set_active(h->push, FALSE);
        gst_object_unref(h->push);
    }
    if (h->recv) {
        gst_pad_set_active(h->recv, FALSE);
        gst_object_unref(h->recv);
    }
    if (h->q) {
        while ((b = g_async_queue_try_pop(h->q)))
            gst_buffer_unref(b);
        g_async_queue_unref(h->q);
    }
}

/* Memory type nvbuf-memory-type asks for (DS: default means device memory on
 * a discrete GPU), and whether this host can allocate it at all. */
static NvBufSurfaceMemType requested_mem(gint prop)
{
    switch (prop) {
        case 1:
            return NVBUF_MEM_CUDA_PINNED;
        case 3:
            return NVBUF_MEM_CUDA_UNIFIED;
        default:
            return NVBUF_MEM_CUDA_DEVICE;
    }
}

static int host_can_allocate(NvBufSurfaceMemType mt)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mt;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0 || !s)
        return 0;
    NvBufSurfaceDestroy(s);
    return 1;
}

/* ------------------------------------------------------------------ tests */

/* Every DS format and every nvbuf-memory-type: a two-slot batch comes out
 * with the same layout and byte-identical planes, frame metadata intact, and
 * in the requested memory type when the host can allocate it. */
static void test_formats_and_memory_types(void)
{
    static const struct {
        const char *caps;
        GstVideoFormat gst;
        NvBufSurfaceColorFormat nv;
    } fmts[] = {{"NV12", GST_VIDEO_FORMAT_NV12, NVBUF_COLOR_FORMAT_NV12},
                {"I420", GST_VIDEO_FORMAT_I420, NVBUF_COLOR_FORMAT_YUV420},
                {"RGBA", GST_VIDEO_FORMAT_RGBA, NVBUF_COLOR_FORMAT_RGBA}};
    guint f;
    gint mem;
    printf("test formats x nvbuf-memory-type\n");
    for (f = 0; f < G_N_ELEMENTS(fmts); f++) {
        for (mem = 0; mem <= 3; mem++) {
            Harness h;
            GstVideoInfo info;
            GstCaps *caps = raw_caps(fmts[f].caps, 30, 18);
            NvBufSurface *src = make_surface(fmts[f].nv, 30, 18, 2);
            NvBufSurface *ds;
            GstBuffer *in, *out;
            char msg[96];
            g_snprintf(msg, sizeof(msg), "%s mem=%d", fmts[f].caps, mem);
            CHECK(src && fill_surface(src), msg);
            if (!src) {
                gst_caps_unref(caps);
                continue;
            }
            gst_video_info_set_format(&info, fmts[f].gst, 30, 18);
            CHECK(harness_start(&h, caps, "batch-size", 2u, "nvbuf-memory-type", mem, NULL), msg);
            in = wrap_surface(src, &info);
            gst_buffer_ref(in); /* keep src alive for the comparison */
            CHECK(gst_pad_push(h.push, in) == GST_FLOW_OK, msg);
            out = harness_pop(&h);
            CHECK(out != NULL, msg);
            ds = out ? gst_nv_xfer_peek_surface(out) : NULL;
            CHECK(ds != NULL, msg);
            if (ds) {
                NvBufSurfaceMemType want = requested_mem(mem);
                NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
                CHECK(ds->numFilled == 2, msg);
                CHECK(same_layout(src, ds, 2), msg);
                CHECK(surface_matches(ds, 2), msg);
                CHECK(ds->memType == want ||
                          (!host_can_allocate(want) && ds->memType == NVBUF_MEM_SYSTEM),
                      msg);
                CHECK(bm && bm->num_frames_in_batch == 2 && bm->frame_meta_list &&
                          ((NvDsFrameMeta *)bm->frame_meta_list->data)->source_id == 40,
                      msg);
            }
            if (out)
                gst_buffer_unref(out);
            gst_buffer_unref(in);
            harness_stop(&h);
            gst_caps_unref(caps);
        }
    }
}

/* Plain video/x-raw input (no NvBufSurface): the frame is copied into the
 * output buffer and the output carries an NvBufSurface with the same pixels. */
static void test_raw_video_input(void)
{
    static const char *fmts[] = {"NV12", "I420", "RGBA"};
    static const NvBufSurfaceColorFormat nv[] = {NVBUF_COLOR_FORMAT_NV12, NVBUF_COLOR_FORMAT_YUV420,
                                                 NVBUF_COLOR_FORMAT_RGBA};
    guint f, mem;
    printf("test raw video/x-raw input\n");
    /* Every nvbuf-memory-type: default, cuda-pinned, cuda-device, cuda-unified.
     * The attached surface holds the frame whatever memory it was allocated
     * in (pinned and unified are host-visible; device is copied to). */
    for (mem = 0; mem < 4; mem++)
        for (f = 0; f < G_N_ELEMENTS(fmts); f++) {
            Harness h;
            GstVideoInfo info;
            GstVideoFrame in_f, out_f;
            GstCaps *caps = raw_caps(fmts[f], 30, 18);
            GstBuffer *in, *out;
            NvBufSurface *ds;
            guint p, r, c;
            gst_video_info_from_caps(&info, caps);
            in = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&info), NULL);
            gst_video_frame_map(&in_f, &info, in, GST_MAP_WRITE);
            for (p = 0; p < GST_VIDEO_FRAME_N_PLANES(&in_f); p++) {
                guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&in_f, p);
                guint bytes =
                    GST_VIDEO_FRAME_COMP_WIDTH(&in_f, p) * GST_VIDEO_FRAME_COMP_PSTRIDE(&in_f, p);
                for (r = 0; r < (guint)GST_VIDEO_FRAME_COMP_HEIGHT(&in_f, p); r++)
                    for (c = 0; c < bytes; c++)
                        d[r * GST_VIDEO_FRAME_PLANE_STRIDE(&in_f, p) + c] = pattern(0, p, r, c);
            }
            gst_video_frame_unmap(&in_f);
            CHECK(harness_start(&h, caps, "nvbuf-memory-type", mem, NULL), fmts[f]);
            CHECK(gst_pad_push(h.push, in) == GST_FLOW_OK, fmts[f]);
            out = harness_pop(&h);
            CHECK(out != NULL, fmts[f]);
            if (out) {
                int ok = gst_video_frame_map(&out_f, &info, out, GST_MAP_READ);
                CHECK(ok, fmts[f]);
                for (p = 0; ok && p < GST_VIDEO_FRAME_N_PLANES(&out_f); p++) {
                    const guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&out_f, p);
                    guint bytes = GST_VIDEO_FRAME_COMP_WIDTH(&out_f, p) *
                                  GST_VIDEO_FRAME_COMP_PSTRIDE(&out_f, p);
                    for (r = 0; r < (guint)GST_VIDEO_FRAME_COMP_HEIGHT(&out_f, p); r++)
                        for (c = 0; c < bytes; c++)
                            if (d[r * GST_VIDEO_FRAME_PLANE_STRIDE(&out_f, p) + c] !=
                                pattern(0, p, r, c))
                                ok = 0;
                }
                if (ok)
                    gst_video_frame_unmap(&out_f);
                CHECK(ok, "raw output frame equals input frame");
                ds = gst_nv_xfer_peek_surface(out);
                CHECK(ds && ds->numFilled >= 1 && ds->surfaceList[0].colorFormat == nv[f] &&
                          ds->surfaceList[0].width == 30 && ds->surfaceList[0].height == 18,
                      "raw output carries an NvBufSurface of the caps format");
                CHECK(ds && surface_matches(ds, 1), "raw output NvBufSurface holds the frame");
                gst_buffer_unref(out);
            }
            harness_stop(&h);
            gst_caps_unref(caps);
        }
}

/* A raw buffer shorter than its caps describe cannot be transferred. */
static void test_short_raw_buffer_errors(void)
{
    Harness h;
    GstCaps *caps = raw_caps("NV12", 32, 32);
    GstBuffer *in = gst_buffer_new_allocate(NULL, 16, NULL);
    printf("test short raw buffer\n");
    gst_buffer_memset(in, 0, 0, 16);
    CHECK(harness_start(&h, caps, NULL), "short: start");
    CHECK(gst_pad_push(h.push, in) == GST_FLOW_ERROR, "short raw buffer is a flow error");
    CHECK(g_async_queue_try_pop(h.q) == NULL, "short raw buffer produces no output");
    harness_stop(&h);
    gst_caps_unref(caps);
}

/* DS producers also hand the batch over as the buffer's memory itself: one
 * GstMemory whose bytes are the NvBufSurface. */
static void test_surface_in_buffer_memory(void)
{
    Harness h;
    GstCaps *caps = raw_caps("RGBA", 30, 18);
    NvBufSurface *src = make_surface(NVBUF_COLOR_FORMAT_RGBA, 30, 18, 1);
    GstBuffer *in, *out;
    NvBufSurface *ds;
    printf("test NvBufSurface as buffer memory\n");
    CHECK(src && fill_surface(src), "mem: source");
    if (!src) {
        gst_caps_unref(caps);
        return;
    }
    in = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, src, sizeof(NvBufSurface), 0,
                                     sizeof(NvBufSurface), src, surf_free);
    CHECK(gst_nv_xfer_peek_surface(in) == src, "peek finds the surface in buffer memory");
    CHECK(harness_start(&h, caps, NULL), "mem: start");
    gst_buffer_ref(in); /* keep src alive for the comparison */
    CHECK(gst_pad_push(h.push, in) == GST_FLOW_OK, "mem: push");
    out = harness_pop(&h);
    ds = out ? gst_nv_xfer_peek_surface(out) : NULL;
    CHECK(ds && ds != src, "mem: output has its own surface");
    CHECK(ds && ds->numFilled == 1 && same_layout(src, ds, 1) && surface_matches(ds, 1),
          "mem: pixels survive");
    if (out)
        gst_buffer_unref(out);
    gst_buffer_unref(in);
    harness_stop(&h);
    gst_caps_unref(caps);
}

/* A batch larger than batch-size is refused; batch-size 0 still moves a
 * single-frame batch; numFilled beyond batchSize never reads past capacity. */
static void test_batch_limits(void)
{
    GstVideoInfo info;
    printf("test batch limits\n");
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 32, 32);
    {
        Harness h;
        GstCaps *caps = raw_caps("NV12", 32, 32);
        NvBufSurface *src = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
        CHECK(src && fill_surface(src), "over: source");
        GstBus *bus = gst_bus_new();
        GstMessage *msg;
        CHECK(harness_start(&h, caps, "batch-size", 1u, NULL), "over: start");
        gst_element_set_bus(h.xfer, bus);
        if (src)
            CHECK(gst_pad_push(h.push, wrap_surface(src, &info)) == GST_FLOW_ERROR,
                  "two-frame batch through batch-size=1 is a flow error");
        CHECK(g_async_queue_try_pop(h.q) == NULL, "over: no output");
        /* batch-size is the "Maximum number of buffers in a batch" (Gst-nvdsxfer
         * property table): a larger batch is reported, not silently cut. */
        msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        CHECK(msg != NULL, "over: an error message is posted");
        if (msg) {
            GError *err = NULL;
            gst_message_parse_error(msg, &err, NULL);
            CHECK(err && strstr(err->message, "batch-size"), "over: the error names batch-size");
            g_clear_error(&err);
            gst_message_unref(msg);
        }
        gst_element_set_bus(h.xfer, NULL);
        gst_object_unref(bus);
        harness_stop(&h);
        gst_caps_unref(caps);
    }
    {
        Harness h;
        GstCaps *caps = raw_caps("NV12", 32, 32);
        NvBufSurface *src = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 1);
        GstBuffer *out;
        NvBufSurface *ds;
        CHECK(src && fill_surface(src), "zero: source");
        CHECK(harness_start(&h, caps, "batch-size", 0u, NULL), "zero: start");
        if (src)
            CHECK(gst_pad_push(h.push, wrap_surface(src, &info)) == GST_FLOW_OK,
                  "batch-size=0 transfers a single frame");
        out = harness_pop(&h);
        ds = out ? gst_nv_xfer_peek_surface(out) : NULL;
        CHECK(ds && ds->numFilled == 1 && surface_matches(ds, 1), "zero: pixels survive");
        if (out)
            gst_buffer_unref(out);
        harness_stop(&h);
        gst_caps_unref(caps);
    }
    {
        Harness h;
        GstCaps *caps = raw_caps("NV12", 32, 32);
        NvBufSurface *src = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
        GstBuffer *out;
        NvBufSurface *ds;
        CHECK(src && fill_surface(src), "overfilled: source");
        CHECK(harness_start(&h, caps, "batch-size", 4u, NULL), "overfilled: start");
        if (src) {
            src->numFilled = 5; /* malformed producer: more than batchSize */
            CHECK(gst_pad_push(h.push, wrap_surface(src, &info)) == GST_FLOW_OK,
                  "overfilled batch transfers its batchSize slots");
        }
        out = harness_pop(&h);
        ds = out ? gst_nv_xfer_peek_surface(out) : NULL;
        CHECK(ds && ds->numFilled == 2 && surface_matches(ds, 2), "overfilled: two slots");
        if (out)
            gst_buffer_unref(out);
        harness_stop(&h);
        gst_caps_unref(caps);
    }
}

/* numFilled is the number of valid buffers (nvbufsurface.h). A batch with
 * nothing filled transfers nothing: the output batch is empty too. */
static void test_empty_batch(void)
{
    GstVideoInfo info;
    Harness h;
    GstCaps *caps = raw_caps("NV12", 32, 32);
    NvBufSurface *src = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
    NvBufSurface *a = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
    NvBufSurface *b = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
    GstBuffer *out;
    NvBufSurface *ds;
    printf("test empty batch\n");
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 32, 32);
    CHECK(src && a && b, "empty: surfaces");
    if (a && b) {
        a->numFilled = 0;
        b->numFilled = 2;
        CHECK(gst_nv_xfer_copy_surface(a, b, -1), "empty: copy succeeds");
        CHECK(b->numFilled == 0, "empty: destination has nothing filled");
    }
    CHECK(harness_start(&h, caps, "batch-size", 2u, NULL), "empty: start");
    if (src) {
        src->numFilled = 0;
        CHECK(gst_pad_push(h.push, wrap_surface(src, &info)) == GST_FLOW_OK, "empty: push");
    }
    out = g_async_queue_try_pop(h.q);
    ds = out ? gst_nv_xfer_peek_surface(out) : NULL;
    CHECK(ds && ds->numFilled == 0, "empty: output batch is empty");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
    gst_caps_unref(caps);
    if (a)
        NvBufSurfaceDestroy(a);
    if (b)
        NvBufSurfaceDestroy(b);
}

/* A batch that cannot be transferred is refused: a colour format the output
 * cannot be allocated in, or an empty batch (batchSize 0, nothing filled). */
static void test_untransferable_batch_errors(void)
{
    static const struct {
        NvBufSurfaceColorFormat fmt;
        uint32_t slots;
    } bad[] = {{NVBUF_COLOR_FORMAT_INVALID, 1},
               {NVBUF_COLOR_FORMAT_YUV444, 1},
               {NVBUF_COLOR_FORMAT_RGBA, 0}};
    guint i;
    printf("test untransferable batches\n");
    for (i = 0; i < G_N_ELEMENTS(bad); i++) {
        Harness h;
        GstCaps *caps = raw_caps("RGBA", 16, 16);
        NvBufSurfaceParams params;
        NvBufSurface surf;
        GstBuffer *in;
        memset(&params, 0, sizeof(params));
        memset(&surf, 0, sizeof(surf));
        params.width = 16;
        params.height = 16;
        params.pitch = 64;
        params.colorFormat = bad[i].fmt;
        params.layout = NVBUF_LAYOUT_PITCH;
        surf.batchSize = bad[i].slots;
        surf.numFilled = bad[i].slots;
        surf.memType = NVBUF_MEM_SYSTEM;
        surf.surfaceList = &params;
        in = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &surf, sizeof(surf), 0,
                                         sizeof(surf), NULL, NULL);
        CHECK(harness_start(&h, caps, NULL), "bad batch: start");
        CHECK(gst_pad_push(h.push, in) == GST_FLOW_ERROR, "untransferable batch is a flow error");
        CHECK(g_async_queue_try_pop(h.q) == NULL, "bad batch: no output");
        harness_stop(&h);
        gst_caps_unref(caps);
    }
}

/* nvdsxfer moves memory; it never converts. Downstream sees exactly the
 * upstream caps, narrowed by any filter, and only DS formats are accepted. */
static void test_caps_passthrough(void)
{
    GstElement *e = gst_element_factory_make("nvdsxfer", NULL);
    GstPad *sink, *src;
    GstCaps *filter, *got, *bgrx;
    printf("test caps\n");
    if (!e) {
        CHECK(0, "caps: factory");
        return;
    }
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    filter = raw_caps("I420", 64, 48);
    got = gst_pad_query_caps(src, filter);
    CHECK(got && !gst_caps_is_empty(got) && gst_caps_is_equal(got, filter),
          "src caps for a filter equal that filter");
    if (got)
        gst_caps_unref(got);
    got = gst_pad_query_caps(sink, NULL);
    CHECK(got && !gst_caps_is_empty(got), "sink caps without a filter");
    if (got)
        gst_caps_unref(got);
    bgrx = raw_caps("BGRx", 64, 48);
    CHECK(!gst_pad_query_accept_caps(sink, bgrx), "BGRx is not a DS nvdsxfer format");
    CHECK(gst_pad_query_accept_caps(sink, filter), "I420 is accepted");
    gst_caps_unref(bgrx);
    gst_caps_unref(filter);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
}

/* NvBufSurfaceCopy contract on the exported copy: same buffer layout and a
 * destination batch large enough, both sides real surfaces. */
static void test_copy_surface_contract(void)
{
    NvBufSurface *a = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
    NvBufSurface *one = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 1);
    NvBufSurface *wide = make_surface(NVBUF_COLOR_FORMAT_NV12, 48, 32, 2);
    NvBufSurface *rgba = make_surface(NVBUF_COLOR_FORMAT_RGBA, 32, 32, 2);
    NvBufSurface *b = make_surface(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2);
    NvBufSurfaceParams fake_params[2];
    NvBufSurface fake;
    uint32_t saved;
    printf("test gst_nv_xfer_copy_surface contract\n");
    CHECK(a && one && wide && rgba && b && fill_surface(a), "copy: surfaces");
    if (!(a && one && wide && rgba && b))
        goto out;
    CHECK(!gst_nv_xfer_copy_surface(NULL, b, -1), "NULL source refused");
    CHECK(!gst_nv_xfer_copy_surface(a, NULL, -1), "NULL destination refused");
    CHECK(!gst_nv_xfer_copy_surface(a, one, -1), "destination batch too small refused");
    CHECK(!gst_nv_xfer_copy_surface(a, wide, -1), "width mismatch refused");
    CHECK(!gst_nv_xfer_copy_surface(a, rgba, -1), "colour format mismatch refused");

    saved = b->surfaceList[0].planeParams.pitch[0];
    b->surfaceList[0].planeParams.pitch[0] = 16; /* narrower than a 32-byte row */
    CHECK(!gst_nv_xfer_copy_surface(a, b, -1), "pitch below row bytes refused");
    b->surfaceList[0].planeParams.pitch[0] = saved;

    b->surfaceList[1].layout = NVBUF_LAYOUT_BLOCK_LINEAR;
    CHECK(!gst_nv_xfer_copy_surface(a, b, -1), "block-linear destination refused");
    b->surfaceList[1].layout = NVBUF_LAYOUT_PITCH;

    /* A struct that did not come from NvBufSurfaceCreate cannot be mapped. */
    memcpy(fake_params, b->surfaceList, sizeof(fake_params));
    memset(&fake, 0, sizeof(fake));
    fake.batchSize = 2;
    fake.numFilled = 2;
    fake.memType = NVBUF_MEM_SYSTEM;
    fake.surfaceList = fake_params;
    CHECK(!gst_nv_xfer_copy_surface(&fake, b, -1), "unmappable source refused");
    CHECK(!gst_nv_xfer_copy_surface(a, &fake, -1), "unmappable destination refused");
    fake.surfaceList = NULL;
    CHECK(!gst_nv_xfer_copy_surface(&fake, b, -1), "source without surfaceList refused");
    fake.surfaceList = fake_params;
    fake.batchSize = 0;
    fake.numFilled = 0;
    CHECK(!gst_nv_xfer_copy_surface(&fake, b, -1), "empty source batch refused");

    CHECK(gst_nv_xfer_copy_surface(a, b, -1), "matching copy succeeds");
    CHECK(b->numFilled == 2 && surface_matches(b, 2), "matching copy is byte exact");
out:
    if (a)
        NvBufSurfaceDestroy(a);
    if (one)
        NvBufSurfaceDestroy(one);
    if (wide)
        NvBufSurfaceDestroy(wide);
    if (rgba)
        NvBufSurfaceDestroy(rgba);
    if (b)
        NvBufSurfaceDestroy(b);
}

/* Buffer <-> surface helpers. */
static void test_peek_attach(void)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 8, NULL);
    GstBuffer *two = gst_buffer_new();
    GstBuffer *odd = gst_buffer_new_allocate(NULL, sizeof(NvBufSurface) + 1, NULL);
    NvBufSurface *s = make_surface(NVBUF_COLOR_FORMAT_RGBA, 8, 8, 1);
    printf("test peek / attach\n");
    CHECK(gst_nv_xfer_peek_surface(NULL) == NULL, "peek NULL buffer");
    CHECK(gst_nv_xfer_peek_surface(buf) == NULL, "plain buffer has no surface");
    gst_buffer_append_memory(two, gst_allocator_alloc(NULL, sizeof(NvBufSurface), NULL));
    gst_buffer_append_memory(two, gst_allocator_alloc(NULL, sizeof(NvBufSurface), NULL));
    CHECK(gst_nv_xfer_peek_surface(two) == NULL, "two memories are not a surface");
    CHECK(gst_nv_xfer_peek_surface(odd) == NULL, "wrong-size memory is not a surface");
    gst_nv_xfer_attach_surface(NULL, NULL); /* must not crash */
    gst_nv_xfer_attach_surface(buf, s);
    CHECK(gst_nv_xfer_peek_surface(buf) == s, "attached surface is found");
    gst_nv_xfer_attach_surface(buf, NULL);
    CHECK(gst_nv_xfer_peek_surface(buf) == NULL, "detach clears the surface");
    gst_buffer_unref(buf);
    gst_buffer_unref(two);
    gst_buffer_unref(odd);
}

/* HIP probe agrees with itself; host-only copies are not HIP transfers. */
static void test_hip_probe_and_counters(void)
{
    guint64 d2d = gst_nv_xfer_d2d_count(), peer = gst_nv_xfer_peer_count();
    guint64 h2d = gst_nv_xfer_h2d_count(), d2h = gst_nv_xfer_d2h_count();
    NvBufSurface *a = make_surface(NVBUF_COLOR_FORMAT_RGBA, 8, 8, 1);
    NvBufSurface *b = make_surface(NVBUF_COLOR_FORMAT_RGBA, 8, 8, 1);
    printf("test HIP probe and counters\n");
    CHECK(gst_nv_xfer_hip_available() == (gst_nv_xfer_hip_device_count() > 0),
          "hip_available iff device count > 0");
    if (a && b && fill_surface(a)) {
        CHECK(gst_nv_xfer_copy_surface(a, b, -1), "host copy");
        if (!gst_nv_xfer_hip_available())
            CHECK(gst_nv_xfer_d2d_count() == d2d && gst_nv_xfer_peer_count() == peer &&
                      gst_nv_xfer_h2d_count() == h2d && gst_nv_xfer_d2h_count() == d2h,
                  "host-only copy leaves HIP counters alone");
    }
    if (a)
        NvBufSurfaceDestroy(a);
    if (b)
        NvBufSurfaceDestroy(b);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsxfer_register(NULL), "register nvdsxfer");
    test_formats_and_memory_types();
    test_raw_video_input();
    test_short_raw_buffer_errors();
    test_surface_in_buffer_memory();
    test_batch_limits();
    test_empty_batch();
    test_untransferable_batch_errors();
    test_caps_passthrough();
    test_copy_surface_contract();
    test_peek_attach();
    test_hip_probe_and_counters();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsxfer_contract: all checks passed\n");
    return 0;
}
