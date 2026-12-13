/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd on NVMM buffers: the NvBufSurface carried by the buffer is the
 * frame. Gst-nvdsosd draws on that surface; when it cannot reach the surface
 * it posts GST_ELEMENT_ERROR (RESOURCE, FAILED) and returns GST_FLOW_ERROR
 * (src/gst-plugins/gst-nvdsosd/gstnvdsosd.c: "Unable to map info from
 * buffer", "Unable to draw rectangles").
 *
 * Failures are injected with -Wl,--wrap on NvBufSurfaceMap/UnMap and, where
 * HIP is built, osd_gpu_draw_rgba_device. Surfaces are attached to buffers as
 * nvstreammux attaches them (gst_nv_buffer_attach_surface_metadata). The host
 * cases use a real host-backed surface whose memType is set to
 * NVBUF_MEM_CUDA_UNIFIED, the host-accessible memory type, so nvdsosd treats
 * it as the frame and takes its host-map path with process-mode=CPU. The
 * device cases need a real NVBUF_MEM_CUDA_DEVICE surface and print SKIP
 * lines without one.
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
#define BOX 8
#define BOX_SIZE 32
#define MODE_CPU 0
#define MODE_GPU 1
#define NVMM_CAPS "video/x-raw(memory:NVMM),format=RGBA,width=64,height=64,framerate=30/1"
#define SYS_CAPS "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1"

/* ---- fault injection ---------------------------------------------------- */

static struct {
    int fail_map;
    int fail_unmap;
    int null_addr; /* the map reports success but leaves no host address */
    int maps;
    int unmaps;
    int fail_device_draw;
    int device_draws;
    int fail_frame_copy; /* fail the nth gst_video_frame_copy, counting from 1 */
    int frame_copies;
    int fail_frame_map; /* fail the nth gst_video_frame_map, counting from 1 */
    int frame_maps;
} g_inj;

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    g_inj.maps++;
    if (g_inj.fail_map)
        return -1;
    int rc = __real_NvBufSurfaceMap(surf, index, plane, type);
    if (rc == 0 && g_inj.null_addr)
        surf->surfaceList[0].mappedAddr.addr[0] = NULL;
    return rc;
}

int __real_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceUnMap(NvBufSurface *surf, int index, int plane)
{
    g_inj.unmaps++;
    int rc = __real_NvBufSurfaceUnMap(surf, index, plane);
    return g_inj.fail_unmap ? -1 : rc;
}

gboolean __real_gst_video_frame_copy(GstVideoFrame *dest, const GstVideoFrame *src);
gboolean __wrap_gst_video_frame_copy(GstVideoFrame *dest, const GstVideoFrame *src)
{
    if (++g_inj.frame_copies == g_inj.fail_frame_copy)
        return FALSE;
    return __real_gst_video_frame_copy(dest, src);
}

gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                    GstBuffer *buffer, GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                    GstBuffer *buffer, GstMapFlags flags)
{
    if (++g_inj.frame_maps == g_inj.fail_frame_map)
        return FALSE;
    return __real_gst_video_frame_map(frame, info, buffer, flags);
}

#ifdef HAVE_NVLL_OSD_HIP
int __real_osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                                    const OsdGpuRect *rects, int n, const OsdGpuText *texts,
                                    int nt);
int __wrap_osd_gpu_draw_rgba_device(unsigned char *dev_rgba, int w, int h, int pitch, int gpu_id,
                                    const OsdGpuRect *rects, int n, const OsdGpuText *texts, int nt)
{
    g_inj.device_draws++;
    if (g_inj.fail_device_draw)
        return -1;
    return __real_osd_gpu_draw_rgba_device(dev_rgba, w, h, pitch, gpu_id, rects, n, texts, nt);
}
#endif

static void reset_injection(void)
{
    memset(&g_inj, 0, sizeof(g_inj));
}

/* ---- surfaces and buffers ------------------------------------------------ */

typedef struct {
    guint8 r, g, b;
} Rgb;

static const Rgb GREEN = {0, 200, 0};
static const Rgb BLUE = {0, 0, 200};

static void fill_surface(NvBufSurface *s, Rgb c)
{
    reset_injection();
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0) {
        CHECK(0, "map surface to fill");
        return;
    }
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    for (guint y = 0; y < sp->height; y++) {
        guint8 *row = (guint8 *)sp->mappedAddr.addr[0] + (gsize)y * sp->pitch;
        for (guint x = 0; x < sp->width; x++) {
            row[x * 4] = c.r;
            row[x * 4 + 1] = c.g;
            row[x * 4 + 2] = c.b;
            row[x * 4 + 3] = 255;
        }
    }
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0, "unmap filled surface");
}

/* A one-frame RGBA surface filled with GREEN. NVBUF_MEM_CUDA_UNIFIED is a
 * host allocation labelled unified; anything else is allocated as asked. */
static NvBufSurface *make_surface(NvBufSurfaceMemType mem, guint w, guint h)
{
    NvBufSurfaceCreateParams p = {0};
    p.gpuId = 0;
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem == NVBUF_MEM_CUDA_UNIFIED ? NVBUF_MEM_SYSTEM : mem;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1;
    fill_surface(s, GREEN);
    s->memType = mem;
    return s;
}

static void surface_pixel(NvBufSurface *s, int x, int y, guint8 out[4])
{
    memset(out, 0, 4);
    reset_injection();
    if (NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ) != 0) {
        CHECK(0, "map surface to read");
        return;
    }
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    memcpy(out, (guint8 *)sp->mappedAddr.addr[0] + (gsize)y * sp->pitch + (gsize)x * 4, 4);
    (void)NvBufSurfaceUnMap(s, 0, -1);
}

static void buffer_pixel(GstBuffer *buf, int x, int y, guint8 out[4])
{
    memset(out, 0, 4);
    GstMapInfo m;
    if (!buf || !gst_buffer_map(buf, &m, GST_MAP_READ)) {
        CHECK(0, "map output buffer");
        return;
    }
    memcpy(out, m.data + ((gsize)y * W + x) * 4, 4);
    gst_buffer_unmap(buf, &m);
}

static gboolean is_red(const guint8 px[4])
{
    return px[0] > 200 && px[1] < 60 && px[2] < 60;
}

static gboolean is_color(const guint8 px[4], Rgb c)
{
    return px[0] == c.r && px[1] == c.g && px[2] == c.b;
}

/* What a frame draws besides the box. */
enum { OVERLAY_NONE, OVERLAY_CLOCK, OVERLAY_LINE, OVERLAY_MASK, OVERLAY_NULL_FRAME };

/* Host memory of a full BLUE RGBA frame (the host copy an NVMM buffer can
 * carry) with the surface attached, and one red box in the batch meta
 * unless no_meta. The buffer owns the surface. */
static GstBuffer *make_buffer(NvBufSurface *s, gboolean no_meta, int overlay)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)W * H * 4, NULL);
    GstMapInfo m;
    gst_buffer_map(buf, &m, GST_MAP_WRITE);
    for (gsize i = 0; i < m.size; i += 4) {
        m.data[i] = BLUE.r;
        m.data[i + 1] = BLUE.g;
        m.data[i + 2] = BLUE.b;
        m.data[i + 3] = 255;
    }
    gst_buffer_unmap(buf, &m);
    CHECK(gst_nv_buffer_attach_surface_metadata(buf, s, GST_VIDEO_FORMAT_RGBA), "attach surface");
    /* The host memory is the caps-sized frame, whatever the surface size. */
    GstVideoMeta *vm = gst_buffer_get_video_meta(buf);
    if (vm)
        gst_buffer_remove_meta(buf, (GstMeta *)vm);
    if (no_meta)
        return buf;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = BOX;
    obj->rect_params.top = BOX;
    obj->rect_params.width = BOX_SIZE;
    obj->rect_params.height = BOX_SIZE;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color = (NvOSD_ColorParams){1.0, 0.0, 0.0, 1.0};
    obj->unique_component_id = 1;
    if (overlay == OVERLAY_MASK) {
        static const float ones[4] = {1, 1, 1, 1};
        obj->mask_params.data = g_memdup2(ones, sizeof(ones));
        obj->mask_params.size = sizeof(ones);
        obj->mask_params.width = 2;
        obj->mask_params.height = 2;
        obj->mask_params.threshold = 0.5f;
    }
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    if (overlay == OVERLAY_LINE) {
        NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(batch);
        d->num_lines = 1;
        d->line_params[0] = (NvOSD_LineParams){0, H - 4, W - 1, H - 4, 2, {1.0, 1.0, 1.0, 1.0}};
        nvds_add_display_meta_to_frame(frame, d);
    }
    if (overlay == OVERLAY_NULL_FRAME) /* the element skips empty list entries */
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
    return buf;
}

/* ---- running one buffer through nvdsosd ---------------------------------- */

typedef struct {
    NvBufSurface *surf; /* owned by in */
    GstBuffer *in;      /* kept so the surface can be read afterwards */
    GstFlowReturn flow;
    gboolean error;
    GQuark domain;
    gint code;
    GstBuffer *out;
} Run;

typedef struct {
    NvBufSurfaceMemType mem;
    guint w, h;
    gboolean no_meta;
    const char *incaps, *outcaps;
    int process_mode;
    int fail_map, fail_unmap, null_addr, fail_device_draw;
    int fail_frame_copy;
    int overlay; /* OVERLAY_*: what else the frame draws besides the box */
    int fail_frame_map;
} Case;

static Run run(const Case *c)
{
    Run r = {0};
    r.flow = GST_FLOW_OK;
    r.surf = make_surface(c->mem, c->w, c->h);
    if (!r.surf) {
        CHECK(0, "create surface");
        return r;
    }
    r.in = make_buffer(r.surf, c->no_meta, c->overlay);
    GstHarness *h = gst_harness_new("nvdsosd");
    g_object_set(h->element, "process-mode", c->process_mode, "display-text", FALSE,
                 "display-clock", c->overlay == OVERLAY_CLOCK, "display-mask",
                 c->overlay == OVERLAY_MASK, NULL);
    GstBus *bus = gst_bus_new();
    gst_element_set_bus(h->element, bus);
    gst_harness_set_caps_str(h, c->incaps, c->outcaps);
    reset_injection();
    g_inj.fail_map = c->fail_map;
    g_inj.fail_unmap = c->fail_unmap;
    g_inj.null_addr = c->null_addr;
    g_inj.fail_device_draw = c->fail_device_draw;
    g_inj.fail_frame_copy = c->fail_frame_copy;
    g_inj.fail_frame_map = c->fail_frame_map;
    r.flow = gst_harness_push(h, gst_buffer_ref(r.in));
    g_inj.fail_map = g_inj.fail_unmap = g_inj.null_addr = 0;
    g_inj.fail_device_draw = g_inj.fail_frame_copy = g_inj.fail_frame_map = 0;
    r.out = gst_harness_try_pull(h);
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    if (msg) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        r.error = TRUE;
        r.domain = err->domain;
        r.code = err->code;
        g_error_free(err);
        gst_message_unref(msg);
    }
    gst_element_set_bus(h->element, NULL);
    gst_object_unref(bus);
    gst_harness_teardown(h);
    return r;
}

static void done(Run *r)
{
    NvDsBatchMeta *batch = r->in ? gst_buffer_get_nvds_batch_meta(r->in) : NULL;
    if (batch) /* the pool releases frames from this list */
        batch->frame_meta_list = g_list_remove_all(batch->frame_meta_list, NULL);
    if (r->out)
        gst_buffer_unref(r->out);
    if (r->surf && r->surf->memType == NVBUF_MEM_CUDA_UNIFIED)
        r->surf->memType = NVBUF_MEM_SYSTEM; /* destroy the host allocation as one */
    if (r->in)
        gst_buffer_unref(r->in);
    memset(r, 0, sizeof(*r));
}

static void expect_ok(const Run *r, const char *what)
{
    char msg[256];
    snprintf(msg, sizeof msg, "%s: flow ok, no element error, buffer pushed", what);
    CHECK(r->flow == GST_FLOW_OK && !r->error && r->out, msg);
}

static void expect_error(const Run *r, const char *what)
{
    char msg[256];
    snprintf(msg, sizeof msg, "%s: GST_FLOW_ERROR", what);
    CHECK(r->flow == GST_FLOW_ERROR, msg);
    snprintf(msg, sizeof msg, "%s: element error RESOURCE/FAILED", what);
    CHECK(r->error && r->domain == GST_RESOURCE_ERROR && r->code == GST_RESOURCE_ERROR_FAILED, msg);
    snprintf(msg, sizeof msg, "%s: nothing pushed downstream", what);
    CHECK(r->out == NULL, msg);
}

static void expect_surface(Run *r, int x, int y, gboolean red, const char *what)
{
    guint8 px[4];
    char msg[256];
    if (!r->surf)
        return;
    surface_pixel(r->surf, x, y, px);
    snprintf(msg, sizeof msg, "%s: surface pixel (%d,%d) %s", what, x, y,
             red ? "red" : "unchanged");
    CHECK(red ? is_red(px) : is_color(px, GREEN), msg);
}

static void expect_output(Run *r, int x, int y, gboolean red, Rgb otherwise, const char *what)
{
    guint8 px[4];
    char msg[256];
    buffer_pixel(r->out, x, y, px);
    snprintf(msg, sizeof msg, "%s: output pixel (%d,%d)", what, x, y);
    CHECK(red ? is_red(px) : is_color(px, otherwise), msg);
}

#define EDGE_X BOX
#define EDGE_Y (BOX + BOX_SIZE / 2)
#define MID (BOX + BOX_SIZE / 2)
#define HOST NVBUF_MEM_CUDA_UNIFIED

/* ---- NVMM in, NVMM out: draw on the surface in place --------------------- */

static void test_nvmm_in_place(void)
{
    Case c = {HOST, W, H, FALSE, NVMM_CAPS, NVMM_CAPS, MODE_CPU, 0, 0, 0, 0, 0, OVERLAY_NONE, 0};
    Run r = run(&c);
    expect_ok(&r, "nvmm->nvmm");
    CHECK(r.out == r.in, "nvmm->nvmm: the input buffer goes downstream");
    CHECK(g_inj.maps == 1 && g_inj.unmaps == 1, "nvmm->nvmm: one surface map and unmap");
    expect_surface(&r, EDGE_X, EDGE_Y, TRUE, "nvmm->nvmm");
    expect_surface(&r, MID, MID, FALSE, "nvmm->nvmm inside the box");
    done(&r);

    Case none = c;
    none.no_meta = TRUE;
    r = run(&none);
    expect_ok(&r, "nvmm->nvmm without batch meta");
    CHECK(g_inj.maps == 0, "nvmm->nvmm without batch meta: surface not mapped");
    done(&r);

    Case map_fail = c;
    map_fail.fail_map = 1;
    r = run(&map_fail);
    expect_error(&r, "nvmm->nvmm map failure");
    done(&r);

    Case no_addr = c;
    no_addr.null_addr = 1;
    r = run(&no_addr);
    expect_error(&r, "nvmm->nvmm map without address");
    CHECK(g_inj.unmaps == 1, "nvmm->nvmm map without address: surface unmapped");
    done(&r);

    Case unmap_fail = c;
    unmap_fail.fail_unmap = 1;
    r = run(&unmap_fail);
    expect_error(&r, "nvmm->nvmm unmap failure");
    done(&r);

    Case narrow = c;
    narrow.w = W / 2;
    r = run(&narrow);
    expect_error(&r, "nvmm->nvmm layout mismatch");
    CHECK(g_inj.maps == 1 && g_inj.unmaps == 1, "nvmm->nvmm layout mismatch: map balanced");
    expect_surface(&r, EDGE_X, EDGE_Y, FALSE, "nvmm->nvmm layout mismatch");
    done(&r);
}

/* ---- NVMM in, system memory out: copy the frame from the surface --------- */

static void test_nvmm_to_system(void)
{
    Case c = {HOST, W, H, FALSE, NVMM_CAPS, SYS_CAPS, MODE_CPU, 0, 0, 0, 0, 0, OVERLAY_NONE, 0};
    Run r = run(&c);
    expect_ok(&r, "nvmm->system");
    expect_output(&r, MID, MID, FALSE, GREEN, "nvmm->system copied from the surface");
    expect_output(&r, EDGE_X, EDGE_Y, TRUE, GREEN, "nvmm->system box");
    done(&r);

    Case map_fail = c;
    map_fail.fail_map = 1;
    r = run(&map_fail);
    expect_error(&r, "nvmm->system map failure");
    done(&r);

    Case unmap_fail = c;
    unmap_fail.fail_unmap = 1;
    r = run(&unmap_fail);
    expect_error(&r, "nvmm->system unmap failure");
    done(&r);

    /* The system-memory output frame cannot be mapped. */
    Case out_map_fail = c;
    out_map_fail.fail_frame_map = 1;
    r = run(&out_map_fail);
    expect_error(&r, "nvmm->system output map failure");
    CHECK(g_inj.maps == 0, "nvmm->system output map failure: surface not mapped");
    done(&r);

    Case short_surface = c;
    short_surface.h = H / 2;
    r = run(&short_surface);
    expect_error(&r, "nvmm->system layout mismatch");
    CHECK(g_inj.maps == 1 && g_inj.unmaps == 1, "nvmm->system layout mismatch: map balanced");
    done(&r);
}

/* ---- system memory with a device surface beside it: write the frame back -- */

static void test_system_write_back(void)
{
    Case c = {HOST, W, H, FALSE, SYS_CAPS, SYS_CAPS, MODE_CPU, 0, 0, 0, 0, 0, OVERLAY_NONE, 0};
    Run r = run(&c);
    expect_ok(&r, "system+surface");
    expect_output(&r, EDGE_X, EDGE_Y, TRUE, BLUE, "system+surface box");
    expect_surface(&r, EDGE_X, EDGE_Y, TRUE, "system+surface written back");
    guint8 px[4];
    surface_pixel(r.surf, MID, MID, px);
    CHECK(is_color(px, BLUE), "system+surface: surface holds the drawn host frame");
    done(&r);

    /* The host frame is the output: a surface that cannot be updated is not
     * an error and the buffer still flows with the box. */
    Case map_fail = c;
    map_fail.fail_map = 1;
    r = run(&map_fail);
    expect_ok(&r, "system+surface map failure");
    expect_output(&r, EDGE_X, EDGE_Y, TRUE, BLUE, "system+surface map failure box");
    expect_surface(&r, EDGE_X, EDGE_Y, FALSE, "system+surface map failure");
    done(&r);

    Case unmap_fail = c;
    unmap_fail.fail_unmap = 1;
    r = run(&unmap_fail);
    expect_ok(&r, "system+surface unmap failure");
    expect_output(&r, EDGE_X, EDGE_Y, TRUE, BLUE, "system+surface unmap failure box");
    done(&r);

    /* A surface of another layout (metadata copied from an earlier NVMM
     * buffer) is not this frame: it is left untouched. */
    /* The first copy fills the output buffer, the second writes it back. */
    Case copy_fail = c;
    copy_fail.fail_frame_copy = 2;
    r = run(&copy_fail);
    expect_ok(&r, "system+surface frame copy failure");
    expect_surface(&r, EDGE_X, EDGE_Y, FALSE, "system+surface frame copy failure");
    done(&r);

    Case other = c;
    other.w = W / 2;
    other.h = H / 2;
    r = run(&other);
    expect_ok(&r, "system+other surface");
    CHECK(g_inj.maps == 1 && g_inj.unmaps == 1, "system+other surface: map balanced");
    expect_surface(&r, EDGE_X, EDGE_Y, FALSE, "system+other surface");
    done(&r);
}

/* System memory without a surface: the host frame copy into the output
 * buffer fails. */
static void test_system_copy_failure(void)
{
    GstHarness *h = gst_harness_new("nvdsosd");
    gst_harness_set_caps_str(h, SYS_CAPS, SYS_CAPS);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)W * H * 4, NULL);
    gst_buffer_memset(buf, 0, 0, (gsize)W * H * 4);
    reset_injection();
    g_inj.fail_frame_copy = 1;
    GstFlowReturn flow = gst_harness_push(h, buf);
    g_inj.fail_frame_copy = 0;
    CHECK(flow == GST_FLOW_ERROR, "system frame copy failure: GST_FLOW_ERROR");
    gst_harness_teardown(h);
}

/* ---- device surface, process-mode=GPU ------------------------------------ */

static void test_device_draw(void)
{
#ifdef HAVE_NVLL_OSD_HIP
    if (!osd_gpu_available()) {
        printf("SKIP device draw: no HIP device\n");
        return;
    }
    NvBufSurface *probe = make_surface(NVBUF_MEM_CUDA_DEVICE, W, H);
    if (!probe) {
        printf("SKIP device draw: no device surface\n");
        return;
    }
    NvBufSurfaceDestroy(probe);

    /* Boxes only: drawn by the HIP kernel straight into device memory. */
    Case c = {NVBUF_MEM_CUDA_DEVICE, W, H, FALSE, NVMM_CAPS, NVMM_CAPS, MODE_GPU, 0, 0, 0, 0, 0,
              OVERLAY_NONE,          0};
    Run r = run(&c);
    expect_ok(&r, "device draw");
    CHECK(g_inj.device_draws == 1, "device draw: HIP device draw used");
    CHECK(g_inj.maps == 0, "device draw: no host map");
    expect_surface(&r, EDGE_X, EDGE_Y, TRUE, "device draw");
    done(&r);

    /* The HIP draw fails: the frame is drawn on a host map of the surface. */
    Case fail = c;
    fail.fail_device_draw = 1;
    r = run(&fail);
    expect_ok(&r, "device draw failure");
    CHECK(g_inj.device_draws == 1, "device draw failure: HIP draw tried");
    CHECK(g_inj.maps == 1 && g_inj.unmaps == 1, "device draw failure: host map fallback");
    expect_surface(&r, EDGE_X, EDGE_Y, TRUE, "device draw failure");
    done(&r);

    /* Lines, masks and the clock have no HIP kernel: the frame is drawn on a
     * host map of the surface without trying the device draw. */
    const struct {
        int overlay;
        const char *what;
    } host_only[] = {{OVERLAY_CLOCK, "device surface with clock"},
                     {OVERLAY_LINE, "device surface with a line"},
                     {OVERLAY_MASK, "device surface with a mask"}};
    for (gsize i = 0; i < G_N_ELEMENTS(host_only); i++) {
        Case o = c;
        o.overlay = host_only[i].overlay;
        r = run(&o);
        char msg[160];
        expect_ok(&r, host_only[i].what);
        snprintf(msg, sizeof msg, "%s: host map, no device draw", host_only[i].what);
        CHECK(g_inj.device_draws == 0 && g_inj.maps == 1, msg);
        expect_surface(&r, EDGE_X, EDGE_Y, TRUE, host_only[i].what);
        done(&r);
    }

    Case gap = c;
    gap.overlay = OVERLAY_NULL_FRAME;
    r = run(&gap);
    expect_ok(&r, "device draw with an empty frame entry");
    CHECK(g_inj.device_draws == 1, "device draw with an empty frame entry: HIP draw used");
    expect_surface(&r, EDGE_X, EDGE_Y, TRUE, "device draw with an empty frame entry");
    done(&r);
    printf("device draw: ran\n");
#else
    printf("SKIP device draw: built without HIP OSD\n");
#endif
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    test_nvmm_in_place();
    test_nvmm_to_system();
    test_system_write_back();
    test_system_copy_failure();
    test_device_draw();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_nvmm_faults: all checks passed\n");
    return 0;
}
