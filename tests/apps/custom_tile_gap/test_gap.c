/* Drive the shipped nvmultistreamtiler. custom-tile-config leaves the
 * cleared background outside the rectangle. device mode requires a
 * CUDA_DEVICE surface and fails closed when the render node is present. */
#include "nvdstilerconfig.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "gstnvmultistreamtiler.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s\n", (msg));                                                   \
            g_fail++;                                                                              \
        }                                                                                         \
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

static int fill_nv12(NvBufSurface *s, guint8 yval)
{
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    if (!y || !uv) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    for (guint row = 0; row < sp->planeParams.height[0]; row++)
        memset(y + row * sp->planeParams.pitch[0], yval, sp->planeParams.width[0]);
    for (guint row = 0; row < sp->planeParams.height[1]; row++)
        memset(uv + row * sp->planeParams.pitch[1], 128,
               sp->planeParams.width[1] * sp->planeParams.bytesPerPix[1]);
    NvBufSurfaceUnMap(s, 0, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, 0, -1) == 0;
    return 1;
}

static NvBufSurface *create_nv12(guint w, guint h, NvBufSurfaceMemType mem)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0 || !s)
        return NULL;
    if (s->memType != mem) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    return s;
}

static GstBuffer *make_frame(guint w, guint h, guint8 yval, NvBufSurfaceMemType mem)
{
    NvBufSurface *s = create_nv12(w, h, mem == NVBUF_MEM_CUDA_DEVICE ? NVBUF_MEM_SYSTEM : mem);
    if (!s || !fill_nv12(s, yval)) {
        if (s)
            NvBufSurfaceDestroy(s);
        return NULL;
    }
    if (mem == NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurface *dev = create_nv12(w, h, NVBUF_MEM_CUDA_DEVICE);
        if (!dev || NvBufSurfaceCopy(s, dev) != 0) {
            NvBufSurfaceDestroy(s);
            if (dev)
                NvBufSurfaceDestroy(dev);
            return NULL;
        }
        NvBufSurfaceDestroy(s);
        s = dev;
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
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->pad_index = 0;
    fm->source_id = 0;
    fm->batch_id = 0;
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    fm->pipeline_width = w;
    fm->pipeline_height = h;
    nvds_add_frame_meta_to_batch(bm, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GAsyncQueue *q = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static GstStaticPadTemplate sys_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw"));

static guint8 y_at(GstBuffer *buf, gint w, gint h, gint x, gint y)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 255;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 255;
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (p && x >= 0 && y >= 0 && x < w && y < h)
        v = p[y * stride + x];
    gst_video_frame_unmap(&f);
    return v;
}

int main(int argc, char **argv)
{
    int device = argc > 1 && strcmp(argv[1], "device") == 0;
    const guint W = 64, H = 32;
    CustomTile tile = {.sourceId = 0, .x = 0.f, .y = 0.f, .width = 0.5f, .height = 0.5f};
    CustomTileConfig cfg = {.tiles = &tile, .length = 1};
    NvBufSurfaceMemType mem = device ? NVBUF_MEM_CUDA_DEVICE : NVBUF_MEM_SYSTEM;
    GstElement *tiler;
    GstPad *sink, *src, *push, *recv;
    GstCaps *caps;
    GstSegment seg;
    GAsyncQueue *q;
    GstBuffer *in, *out;
    gpointer prop = (void *)1;
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistreamtiler_register(NULL), "register");
    tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    CHECK(tiler != NULL, "factory");
    if (!tiler)
        return 1;
    g_object_get(tiler, "custom-tile-config", &prop, NULL);
    CHECK(prop == NULL, "custom-tile-config defaults to NULL");
    g_object_set(tiler, "rows", 1, "columns", 1, "width", W, "height", H, "custom-tile-config",
                 &cfg, NULL);
    q = g_async_queue_new();
    push = gst_pad_new("src", GST_PAD_SRC);
    /* A system-memory consumer: it reads the composed pixels from the buffer.
     * Without a template it would take the memory:NVMM descriptor the tiler
     * offers first. */
    recv = gst_pad_new_from_static_template(&sys_sink_tmpl, "sink");
    gst_pad_set_element_private(recv, q);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    sink = gst_element_get_static_pad(tiler, "sink");
    src = gst_element_get_static_pad(tiler, "src");
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               (gint)W, "height", G_TYPE_INT, (gint)H, "framerate",
                               GST_TYPE_FRACTION, 30, 1, NULL);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("gap"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_ref(caps)));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
    in = make_frame(W, H, 200, mem);
    if (!in && device && access("/dev/dri/renderD128", F_OK) != 0) {
        printf("SKIP: /dev/dri/renderD128 is absent\n");
        return 0;
    }
    CHECK(in != NULL, device ? "CUDA_DEVICE surface" : "SYSTEM surface");
    if (in) {
        NvBufSurface *s = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq());
        CHECK(s && s->memType == mem, "surface memType");
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push");
        gst_pad_push_event(push, gst_event_new_eos());
    }
    out = g_async_queue_timeout_pop(q, 3 * G_TIME_SPAN_SECOND);
    CHECK(out != NULL, "composited frame");
    if (out) {
        guint8 inside = y_at(out, (gint)W, (gint)H, 1, 1);
        guint8 edge = y_at(out, (gint)W, (gint)H, 31, 15);
        guint8 right = y_at(out, (gint)W, (gint)H, 40, 1);
        guint8 corner = y_at(out, (gint)W, (gint)H, 63, 31);
        CHECK(inside == 200, "inside tile is the source");
        CHECK(edge == 200, "tile edge is the source");
        CHECK(right == 0, "right of the tile is background");
        CHECK(corner == 0, "far corner is background");
        printf("inside=%u edge=%u right=%u corner=%u mem=%d\n", inside, edge, right, corner,
               (int)mem);
        gst_buffer_unref(out);
    }
    gst_element_set_state(tiler, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_caps_unref(caps);
    g_async_queue_unref(q);
    gst_object_unref(tiler);
    if (g_fail) {
        fprintf(stderr, "GAP_FAIL %d\n", g_fail);
        return 1;
    }
    printf("VERIFY_OK frames=1 background=0 inside=200 canvas=%ux%u\n", W, H);
    if (device)
        printf("AMD_OK device=HIP custom-tile-config gap\n");
    return 0;
}
