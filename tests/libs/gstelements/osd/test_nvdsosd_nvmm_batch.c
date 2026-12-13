/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd on batched NVMM buffers. NvDsFrameMeta.batch_id is "the location
 * of the frame in the batch. The frame's NvBufSurfaceParams are at index
 * batch_id in the surfaceList array of NvBufSurface" (includes/nvdsmeta.h),
 * so each frame's boxes and labels go to its own surface and to no other.
 * A single-surface buffer (nvmultistreamtiler output) carries every frame of
 * the batch on that one surface. A batch_id past numFilled has no surface:
 * that frame is skipped.
 *
 * Host cases use real host-backed surfaces whose memType is set to
 * NVBUF_MEM_CUDA_UNIFIED (host accessible), so nvdsosd takes its host-map
 * path with process-mode=CPU. Device cases need NVBUF_MEM_CUDA_DEVICE
 * surfaces and a HIP device and print SKIP lines without them.
 * osd_gpu_draw_rgba_device / osd_gpu_draw_rgba are wrapped (-Wl,--wrap) to
 * count HIP draw calls.
 */
#include <stdio.h>
#include <string.h>

#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "gstnvdsosd.h"
#include "mux_blit.h"
#include "nvbufsurface.h"
#ifdef HAVE_NVLL_OSD_HIP
#include "osd_gpu.h"
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 64
#define H 64
#define MAX_BATCH 4
#define MODE_CPU 0
#define MODE_GPU 1
#define NVMM_CAPS "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1"
#define SYS_CAPS "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1"

static struct {
    int device_draws;
    int host_gpu_draws;
} g_count;

#ifdef HAVE_NVLL_OSD_HIP
int __real_osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                                    const OsdGpuRect *rects, int n, const OsdGpuText *texts,
                                    int nt);
int __wrap_osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                                    const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    g_count.device_draws++;
    return __real_osd_gpu_draw_rgba_device(dev_rgba, w, h, pitch, gpu_id, rects, n, texts, nt);
}

int __real_osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt);
int __wrap_osd_gpu_draw_rgba(unsigned char *rgba, int w, int h, int stride, int gpu_id,
                             const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    g_count.host_gpu_draws++;
    return __real_osd_gpu_draw_rgba(rgba, w, h, stride, gpu_id, rects, n, texts, nt);
}
#endif

/* ---- surfaces ------------------------------------------------------------ */

static const guint8 GREEN[3] = {0, 200, 0};

/* n RGBA frames, all filled GREEN. */
static NvBufSurface *make_batch(NvBufSurfaceMemType mem, guint n)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = W;
    p.height = H;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem == NVBUF_MEM_CUDA_UNIFIED ? NVBUF_MEM_SYSTEM : mem;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, n, &p) != 0)
        return NULL;
    s->numFilled = n;
    if (NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_WRITE) != 0) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    for (guint i = 0; i < n; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        for (guint y = 0; y < H; y++) {
            guint8 *row = (guint8 *)sp->mappedAddr.addr[0] + (gsize)y * sp->pitch;
            for (guint x = 0; x < W; x++) {
                memcpy(row + x * 4, GREEN, 3);
                row[x * 4 + 3] = 255;
            }
        }
    }
    (void)NvBufSurfaceUnMap(s, -1, -1);
    s->memType = mem;
    return s;
}

static void surface_pixel(NvBufSurface *s, guint index, int x, int y, guint8 out[4])
{
    memset(out, 0, 4);
    if (NvBufSurfaceMap(s, (int)index, -1, NVBUF_MAP_READ) != 0) {
        CHECK(0, "map surface to read");
        return;
    }
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    memcpy(out, (guint8 *)sp->mappedAddr.addr[0] + (gsize)y * sp->pitch + (gsize)x * 4, 4);
    (void)NvBufSurfaceUnMap(s, (int)index, -1);
}

static gboolean is_red(const guint8 px[4])
{
    return px[0] > 200 && px[1] < 60 && px[2] < 60;
}

static gboolean is_green(const guint8 px[4])
{
    return memcmp(px, GREEN, 3) == 0;
}

/* ---- buffers ------------------------------------------------------------- */

/* The box of the frame whose batch_id is k: a 2-pixel red border around a
 * 12x12 square in column k, so every frame's box has its own place. */
#define BOX_LEFT(k) (4 + 14 * (int)(k))
#define BOX_TOP 8
#define BOX_SIZE 12
#define EDGE_X(k) BOX_LEFT(k)
#define EDGE_Y (BOX_TOP + BOX_SIZE / 2)

/* A buffer for surface s whose frame list holds one frame per entry of
 * batch_ids, in that order. */
static GstBuffer *make_buffer(NvBufSurface *s, const guint *batch_ids, guint nframes)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)W * H * 4, NULL);
    gst_buffer_memset(buf, 0, 0, (gsize)W * H * 4);
    CHECK(gst_nv_buffer_attach_surface_metadata(buf, s, GST_VIDEO_FORMAT_RGBA), "attach surface");
    GstVideoMeta *vm = gst_buffer_get_video_meta(buf);
    if (vm)
        gst_buffer_remove_meta(buf, (GstMeta *)vm);
    NvDsBatchMeta *batch = nvds_create_batch_meta(MAX_BATCH + 1);
    gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    for (guint f = 0; f < nframes; f++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = batch_ids[f];
        frame->pad_index = batch_ids[f];
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->rect_params.left = BOX_LEFT(batch_ids[f]);
        obj->rect_params.top = BOX_TOP;
        obj->rect_params.width = BOX_SIZE;
        obj->rect_params.height = BOX_SIZE;
        obj->rect_params.border_width = 2;
        obj->rect_params.border_color = (NvOSD_ColorParams){1.0, 0.0, 0.0, 1.0};
        obj->unique_component_id = 1;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    return buf;
}

typedef struct {
    GstFlowReturn flow;
    gboolean error;
    GstBuffer *out;
} Result;

static Result push(GstBuffer *in, const char *incaps, const char *outcaps, int mode)
{
    Result r = {GST_FLOW_OK, FALSE, NULL};
    GstHarness *h = gst_harness_new("nvdsosd");
    g_object_set(h->element, "process-mode", mode, "display-text", FALSE, NULL);
    GstBus *bus = gst_bus_new();
    gst_element_set_bus(h->element, bus);
    gst_harness_set_caps_str(h, incaps, outcaps);
    memset(&g_count, 0, sizeof(g_count));
    r.flow = gst_harness_push(h, gst_buffer_ref(in));
    r.out = gst_harness_try_pull(h);
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    r.error = msg != NULL;
    if (msg)
        gst_message_unref(msg);
    gst_element_set_bus(h->element, NULL);
    gst_object_unref(bus);
    gst_harness_teardown(h);
    return r;
}

static void release(GstBuffer *in, NvBufSurface *s, Result *r)
{
    if (r->out)
        gst_buffer_unref(r->out);
    if (s->memType == NVBUF_MEM_CUDA_UNIFIED)
        s->memType = NVBUF_MEM_SYSTEM; /* destroy the host allocation as one */
    gst_buffer_unref(in);              /* owns s */
}

/* Surface i carries exactly the boxes listed in want[i] (a bitmask over
 * the box columns 0..MAX_BATCH). */
static void expect_boxes(NvBufSurface *s, guint nsurf, const guint *want, const char *what)
{
    for (guint i = 0; i < nsurf; i++) {
        for (guint k = 0; k <= MAX_BATCH; k++) {
            guint8 px[4];
            char msg[200];
            gboolean expect = (want[i] >> k) & 1;
            surface_pixel(s, i, EDGE_X(k), EDGE_Y, px);
            snprintf(msg, sizeof msg, "%s: surface %u %s the box of batch_id %u", what, i,
                     expect ? "has" : "does not have", k);
            CHECK(expect ? is_red(px) : is_green(px), msg);
        }
    }
}

/* ---- NVMM in, NVMM out ---------------------------------------------------- */

static void check_batch(NvBufSurfaceMemType mem, int mode, guint nsurf, const guint *ids,
                        guint nframes, const guint *want, const char *what)
{
    NvBufSurface *s = make_batch(mem, nsurf);
    if (!s) {
        CHECK(0, "create batch surface");
        return;
    }
    GstBuffer *in = make_buffer(s, ids, nframes);
    Result r = push(in, NVMM_CAPS, NVMM_CAPS, mode);
    char msg[200];
    snprintf(msg, sizeof msg, "%s: flow ok, no element error", what);
    CHECK(r.flow == GST_FLOW_OK && !r.error && r.out == in, msg);
    expect_boxes(s, nsurf, want, what);
#ifdef HAVE_NVLL_OSD_HIP
    if (mem == NVBUF_MEM_CUDA_DEVICE) {
        guint drawn = 0;
        for (guint i = 0; i < nsurf; i++)
            drawn += want[i] != 0;
        snprintf(msg, sizeof msg, "%s: one HIP device draw per surface with boxes", what);
        CHECK(g_count.device_draws == (int)drawn, msg);
    }
#endif
    release(in, s, &r);
}

static void test_nvmm_batches(NvBufSurfaceMemType mem, int mode, const char *tag)
{
    char what[120];
    {
        const guint ids[] = {0, 1};
        const guint want[] = {1u << 0, 1u << 1};
        snprintf(what, sizeof what, "%s batch 2", tag);
        check_batch(mem, mode, 2, ids, 2, want, what);
    }
    {
        const guint ids[] = {2, 0, 1};
        const guint want[] = {1u << 0, 1u << 1, 1u << 2};
        snprintf(what, sizeof what, "%s batch 3, frame list out of order", tag);
        check_batch(mem, mode, 3, ids, 3, want, what);
    }
    {
        /* batch_id 3 has no surface in a batch of 2: skipped. */
        const guint ids[] = {1, 3, 0};
        const guint want[] = {1u << 0, 1u << 1};
        snprintf(what, sizeof what, "%s batch 2, batch_id past numFilled", tag);
        check_batch(mem, mode, 2, ids, 3, want, what);
    }
    {
        /* nvmultistreamtiler output: one surface holds every frame. */
        const guint ids[] = {0, 1, 2};
        const guint want[] = {(1u << 0) | (1u << 1) | (1u << 2)};
        snprintf(what, sizeof what, "%s single surface, three frame metas", tag);
        check_batch(mem, mode, 1, ids, 3, want, what);
    }
}

/* An empty entry in the frame list is skipped (the element tolerates them
 * everywhere it walks the list). */
static void test_null_entry(void)
{
    NvBufSurface *s = make_batch(NVBUF_MEM_CUDA_UNIFIED, 2);
    if (!s) {
        CHECK(0, "create batch surface");
        return;
    }
    const guint ids[] = {1, 0};
    GstBuffer *in = make_buffer(s, ids, 2);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(in);
    batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
    Result r = push(in, NVMM_CAPS, NVMM_CAPS, MODE_CPU);
    CHECK(r.flow == GST_FLOW_OK && !r.error, "batch 2 with an empty entry: flow ok");
    const guint want[] = {1u << 0, 1u << 1};
    expect_boxes(s, 2, want, "batch 2 with an empty entry");
    /* the pool releases frames from this list */
    batch->frame_meta_list = g_list_remove_all(batch->frame_meta_list, NULL);
    release(in, s, &r);
}

/* ---- NVMM in, system memory out: the output is frame 0 ------------------- */

static void test_nvmm_batch_to_system(void)
{
    NvBufSurface *s = make_batch(NVBUF_MEM_CUDA_UNIFIED, 2);
    if (!s) {
        CHECK(0, "create batch surface");
        return;
    }
    const guint ids[] = {1, 0};
    GstBuffer *in = make_buffer(s, ids, 2);
    Result r = push(in, NVMM_CAPS, SYS_CAPS, MODE_CPU);
    CHECK(r.flow == GST_FLOW_OK && !r.error && r.out, "batch 2 -> system: flow ok");
    GstMapInfo m;
    if (r.out && gst_buffer_map(r.out, &m, GST_MAP_READ)) {
        const guint8 *own = m.data + ((gsize)EDGE_Y * W + EDGE_X(0)) * 4;
        const guint8 *other = m.data + ((gsize)EDGE_Y * W + EDGE_X(1)) * 4;
        CHECK(is_red(own), "batch 2 -> system: output has the box of batch_id 0");
        CHECK(is_green(other), "batch 2 -> system: output lacks the box of batch_id 1");
        gst_buffer_unmap(r.out, &m);
    }
    /* The input surfaces are not drawn on: the output is a copy. */
    const guint want[] = {0, 0};
    expect_boxes(s, 2, want, "batch 2 -> system input");
    release(in, s, &r);
}

/* nvmultistreamtiler's memory:NVMM output: the buffer's only memory is the
 * NvBufSurface descriptor (as mapping a DS NVMM buffer yields
 * NvBufSurface *), with no host frame of the video size beside it. Going to
 * system memory, the frame comes from the surface and gets the boxes; the
 * buffer is never mapped as a video frame. */
static void check_descriptor_to_system(NvBufSurfaceMemType mem, int mode, const char *what)
{
    NvBufSurface *s = make_batch(mem, 1);
    if (!s) {
        CHECK(0, "create descriptor surface");
        return;
    }
    GstBuffer *in = gst_buffer_new();
    gst_buffer_append_memory(in, gst_memory_new_wrapped(GST_MEMORY_FLAG_READONLY, s, sizeof(*s), 0,
                                                        sizeof(*s), NULL, NULL));
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(in), g_quark_from_static_string("nvbufsurface"),
                              s, NULL);
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    gst_buffer_add_nvds_meta(in, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    for (guint k = 0; k < 2; k++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = k;
        frame->pad_index = k;
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->rect_params.left = BOX_LEFT(k);
        obj->rect_params.top = BOX_TOP;
        obj->rect_params.width = BOX_SIZE;
        obj->rect_params.height = BOX_SIZE;
        obj->rect_params.border_width = 2;
        obj->rect_params.border_color = (NvOSD_ColorParams){1.0, 0.0, 0.0, 1.0};
        obj->unique_component_id = 1;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    Result r = push(in, NVMM_CAPS, SYS_CAPS, mode);
    char msg[200];
    snprintf(msg, sizeof msg, "%s: flow ok, no element error, an output", what);
    CHECK(r.flow == GST_FLOW_OK && !r.error && r.out && r.out != in, msg);
    GstMapInfo m;
    if (r.out && gst_buffer_map(r.out, &m, GST_MAP_READ)) {
        snprintf(msg, sizeof msg, "%s: output is a whole frame", what);
        CHECK(m.size >= (gsize)W * H * 4, msg);
        if (m.size >= (gsize)W * H * 4) {
            for (guint k = 0; k < 2; k++) {
                snprintf(msg, sizeof msg, "%s: output has the box of frame %u", what, k);
                CHECK(is_red(m.data + ((gsize)EDGE_Y * W + EDGE_X(k)) * 4), msg);
            }
            snprintf(msg, sizeof msg, "%s: output keeps the surface pixels off the boxes", what);
            CHECK(is_green(m.data + ((gsize)(H - 2) * W + (W - 2)) * 4), msg);
        }
        gst_buffer_unmap(r.out, &m);
    }
    if (r.out)
        gst_buffer_unref(r.out);
    gst_buffer_unref(in);
    if (s->memType == NVBUF_MEM_CUDA_UNIFIED)
        s->memType = NVBUF_MEM_SYSTEM;
    NvBufSurfaceDestroy(s);
}

/* ---- more labels than one HIP text batch holds ---------------------------- */

#ifdef HAVE_NVLL_OSD_HIP
#define MANY_TEXTS 300

/* MANY_TEXTS labelled objects in one frame; the last label has a red
 * background at (TEXT_X, TEXT_Y). */
#define TEXT_X 40
#define TEXT_Y 40
static GstBuffer *make_text_buffer(NvBufSurface *s)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)W * H * 4, NULL);
    gst_buffer_memset(buf, 0, 0, (gsize)W * H * 4);
    if (s) {
        CHECK(gst_nv_buffer_attach_surface_metadata(buf, s, GST_VIDEO_FORMAT_RGBA),
              "attach surface");
        GstVideoMeta *vm = gst_buffer_get_video_meta(buf);
        if (vm)
            gst_buffer_remove_meta(buf, (GstMeta *)vm);
    }
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    for (int i = 0; i < MANY_TEXTS; i++) {
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        gboolean last = i == MANY_TEXTS - 1;
        obj->text_params.display_text = g_strdup("M");
        obj->text_params.x_offset = last ? TEXT_X : 0;
        obj->text_params.y_offset = last ? TEXT_Y : 0;
        obj->text_params.font_params.font_name = g_strdup("Serif");
        obj->text_params.font_params.font_size = 10;
        obj->text_params.font_params.font_color = (NvOSD_ColorParams){1, 1, 1, 0.0};
        obj->text_params.set_bg_clr = last;
        obj->text_params.text_bg_clr = (NvOSD_ColorParams){1.0, 0.0, 0.0, 1.0};
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    return buf;
}

static void test_many_texts(void)
{
    /* Device surface: past the HIP text batch the frame goes to a host map. */
    NvBufSurface *s = make_batch(NVBUF_MEM_CUDA_DEVICE, 1);
    if (!s) {
        printf("SKIP many texts: no device surface\n");
        return;
    }
    GstBuffer *in = make_text_buffer(s);
    GstHarness *h = gst_harness_new("nvdsosd");
    g_object_set(h->element, "process-mode", MODE_GPU, "display-text", TRUE, NULL);
    gst_harness_set_caps_str(h, NVMM_CAPS, NVMM_CAPS);
    memset(&g_count, 0, sizeof(g_count));
    CHECK(gst_harness_push(h, gst_buffer_ref(in)) == GST_FLOW_OK, "many texts device: flow ok");
    CHECK(g_count.device_draws == 0, "many texts device: not cut to the HIP text batch");
    guint8 px[4];
    surface_pixel(s, 0, TEXT_X + 2, TEXT_Y + 2, px);
    CHECK(is_red(px), "many texts device: the last label is drawn");
    gst_harness_teardown(h);
    gst_buffer_unref(in);

    /* System memory: same for the host-frame HIP draw. */
    in = make_text_buffer(NULL);
    h = gst_harness_new("nvdsosd");
    g_object_set(h->element, "process-mode", MODE_GPU, "display-text", TRUE, NULL);
    gst_harness_set_caps_str(h, SYS_CAPS, SYS_CAPS);
    memset(&g_count, 0, sizeof(g_count));
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "many texts system: flow ok");
    CHECK(g_count.host_gpu_draws == 0, "many texts system: not cut to the HIP text batch");
    GstBuffer *out = gst_harness_try_pull(h);
    GstMapInfo m;
    if (out && gst_buffer_map(out, &m, GST_MAP_READ)) {
        CHECK(is_red(m.data + ((gsize)(TEXT_Y + 2) * W + TEXT_X + 2) * 4),
              "many texts system: the last label is drawn");
        gst_buffer_unmap(out, &m);
    }
    else
        CHECK(0, "many texts system: output buffer");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
}
#endif

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    test_nvmm_batches(NVBUF_MEM_CUDA_UNIFIED, MODE_CPU, "host map");
    test_null_entry();
    test_nvmm_batch_to_system();
    check_descriptor_to_system(NVBUF_MEM_CUDA_UNIFIED, MODE_CPU, "descriptor -> system, host map");
#ifdef HAVE_NVLL_OSD_HIP
    NvBufSurface *probe = osd_gpu_available() ? make_batch(NVBUF_MEM_CUDA_DEVICE, 1) : NULL;
    if (probe) {
        NvBufSurfaceDestroy(probe);
        test_nvmm_batches(NVBUF_MEM_CUDA_DEVICE, MODE_GPU, "device draw");
        test_many_texts();
        check_descriptor_to_system(NVBUF_MEM_CUDA_DEVICE, MODE_GPU, "descriptor -> system, device");
        printf("device cases: ran\n");
    }
    else
        printf("SKIP device cases: no HIP device\n");
#else
    printf("SKIP device cases: built without HIP OSD\n");
#endif
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_nvmm_batch: all checks passed\n");
    return 0;
}
