/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* VA JPEG selection in libnvds_batch_jpegenc (README: the encoder selects
 * GStreamer's VA-API JPEG encoder, vajpegenc, when the driver exposes it and
 * falls back to libjpeg-turbo). Hosts whose VA driver has no JPEG encode
 * entrypoint (Mesa radeonsi on navi31) never run that path, so this test
 * registers a stand-in element factory under the name "vajpegenc" in the
 * process registry, as the v4l2enc backend test does for its encoders. The
 * stand-in is an ordinary GStreamer element: it receives the NV12 frame the
 * encoder's pipeline converts and answers in a chosen way. Every expectation
 * comes from the public nvds_obj_encode.h contract: the attached
 * NVDS_CROP_IMAGE_META holds one complete JPEG (SOI ... EOI), and the call
 * succeeds whichever encoder produced it.
 *
 * The test links a private build of nvds_obj_encode.c (obj_encode_va_build.c)
 * with -Wl,--wrap on the GStreamer and surface calls whose failure the VA path
 * handles; each stand-in below forwards to the real call unless armed. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                           \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define FRAME_W 16
#define FRAME_H 8

/* ---- stand-in VA JPEG encoder factory ---- */

typedef enum {
    MODE_JPEG,     /* answers with a small, complete JPEG marker stream */
    MODE_NOT_JPEG, /* answers with bytes that do not start with SOI */
    MODE_NO_EOI,   /* answers with SOI but no EOI */
    MODE_SHORT,    /* answers with only four bytes */
    MODE_EMPTY,    /* consumes the frame and answers nothing before EOS */
    MODE_NO_START, /* refuses READY -> PAUSED */
} StandinMode;

static StandinMode g_mode;
static guint g_frames;
static gsize g_frame_bytes;
static gint g_quality;

/* What MODE_JPEG returns: SOI, a COM segment naming the stand-in, EOI. libjpeg
 * output always carries quantisation tables, so it never equals this. */
static const guint8 standin_jpeg[] = {0xff, 0xd8, 0xff, 0xfe, 0x00, 0x09, 'S', 'T',
                                      'A',  'N',  'D',  'I',  'N',  0xff, 0xd9};

typedef struct {
    GstElement parent;
    GstPad *sinkpad;
    GstPad *srcpad;
} Standin;

typedef struct {
    GstElementClass parent_class;
} StandinClass;

/* The plain stand-in has no quality property: not every VA encoder exposes
 * one. QualityStandin adds gst-plugin-va vajpegenc's "quality" (0..100). */
GType standin_get_type(void);
G_DEFINE_TYPE(Standin, standin, GST_TYPE_ELEMENT)

typedef Standin QualityStandin;
typedef StandinClass QualityStandinClass;
GType quality_standin_get_type(void);
G_DEFINE_TYPE(QualityStandin, quality_standin, standin_get_type())

enum { SP_0, SP_QUALITY };

static void quality_standin_set_property(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    if (id == SP_QUALITY)
        g_quality = (gint)g_value_get_uint(v);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

static void quality_standin_get_property(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    if (id == SP_QUALITY)
        g_value_set_uint(v, (guint)g_quality);
    else
        G_OBJECT_WARN_INVALID_PROPERTY_ID(o, id, p);
}

static GstStateChangeReturn standin_change_state(GstElement *e, GstStateChange t)
{
    if (t == GST_STATE_CHANGE_READY_TO_PAUSED && g_mode == MODE_NO_START)
        return GST_STATE_CHANGE_FAILURE;
    return GST_ELEMENT_CLASS(standin_parent_class)->change_state(e, t);
}

static GstFlowReturn standin_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    static const guint8 not_jpeg[] = {'n', 'o', 't', ' ', 'a', ' ', 'j', 'p', 'e', 'g'};
    static const guint8 no_eoi[] = {0xff, 0xd8, 0xff, 0xfe, 0x00, 0x02, 0x00, 0x00};
    static const guint8 short_jpeg[] = {0xff, 0xd8, 0xff, 0xd9};
    const guint8 *bytes = NULL;
    gsize n = 0;
    (void)pad;
    g_frames++;
    g_frame_bytes = gst_buffer_get_size(buf);
    gst_buffer_unref(buf);
    switch (g_mode) {
        case MODE_JPEG:
            bytes = standin_jpeg;
            n = sizeof standin_jpeg;
            break;
        case MODE_NOT_JPEG:
            bytes = not_jpeg;
            n = sizeof not_jpeg;
            break;
        case MODE_NO_EOI:
            bytes = no_eoi;
            n = sizeof no_eoi;
            break;
        case MODE_SHORT:
            bytes = short_jpeg;
            n = sizeof short_jpeg;
            break;
        default:
            return GST_FLOW_OK;
    }
    GstBuffer *out = gst_buffer_new_memdup(bytes, n);
    return gst_pad_push(((Standin *)parent)->srcpad, out);
}

/* Upstream sends raw NV12 caps; downstream receives JPEG caps. */
static gboolean standin_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        gst_event_unref(event);
        GstCaps *caps = gst_caps_new_empty_simple("image/jpeg");
        gboolean ok = gst_pad_push_event(((Standin *)parent)->srcpad, gst_event_new_caps(caps));
        gst_caps_unref(caps);
        return ok;
    }
    return gst_pad_event_default(pad, parent, event);
}

static GstStaticPadTemplate standin_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw, format=(string)NV12"));
static GstStaticPadTemplate standin_src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("image/jpeg"));

static void standin_class_init(StandinClass *k)
{
    GstElementClass *e = GST_ELEMENT_CLASS(k);
    e->change_state = standin_change_state;
    gst_element_class_add_static_pad_template(e, &standin_sink_tmpl);
    gst_element_class_add_static_pad_template(e, &standin_src_tmpl);
    gst_element_class_set_static_metadata(e, "stand-in", "Codec/Encoder/Image", "stand-in",
                                          "mainstream contributors");
}

static void standin_init(Standin *s)
{
    s->sinkpad = gst_pad_new_from_static_template(&standin_sink_tmpl, "sink");
    s->srcpad = gst_pad_new_from_static_template(&standin_src_tmpl, "src");
    gst_pad_set_chain_function(s->sinkpad, standin_chain);
    gst_pad_set_event_function(s->sinkpad, standin_sink_event);
    gst_element_add_pad(GST_ELEMENT(s), s->sinkpad);
    gst_element_add_pad(GST_ELEMENT(s), s->srcpad);
}

static void quality_standin_class_init(QualityStandinClass *k)
{
    GObjectClass *g = G_OBJECT_CLASS(k);
    g->set_property = quality_standin_set_property;
    g->get_property = quality_standin_get_property;
    g_object_class_install_property(
        g, SP_QUALITY,
        g_param_spec_uint("quality", "quality", "JPEG quality", 0, 100, 50, G_PARAM_READWRITE));
}

static void quality_standin_init(QualityStandin *s)
{
    (void)s;
}

/* Installing a GType under a factory name replaces whatever the registry had. */
static void install_vajpegenc(GType type)
{
    GstPluginFeature *old = gst_registry_lookup_feature(gst_registry_get(), "vajpegenc");
    if (old) {
        gst_registry_remove_feature(gst_registry_get(), old);
        gst_object_unref(old);
    }
    CHECK(gst_element_register(NULL, "vajpegenc", GST_RANK_NONE, type));
}

/* The encoder parses an appsrc ! ... ! appsink pipeline. Without the app
 * element factories no complete pipeline exists. */
static GstPluginFeature *g_hidden[2];

static void hide_app_elements(void)
{
    static const char *names[] = {"appsrc", "appsink"};
    for (int i = 0; i < 2; i++) {
        g_hidden[i] = gst_registry_lookup_feature(gst_registry_get(), names[i]);
        if (g_hidden[i])
            gst_registry_remove_feature(gst_registry_get(), g_hidden[i]);
    }
}

static void restore_app_elements(void)
{
    for (int i = 0; i < 2; i++) {
        if (g_hidden[i]) {
            gst_registry_add_feature(gst_registry_get(), g_hidden[i]);
            g_hidden[i] = NULL;
        }
    }
}

/* ---- fault injection (-Wl,--wrap) ---- */

#include <gst/app/gstappsrc.h>

static int g_fail_parse;
static int g_fail_alloc;
static int g_fail_map;
static int g_fail_push;

GstElement *__real_gst_parse_launch(const gchar *description, GError **error);
GstElement *__wrap_gst_parse_launch(const gchar *description, GError **error);
GstElement *__wrap_gst_parse_launch(const gchar *description, GError **error)
{
    if (g_fail_parse) {
        g_fail_parse = 0;
        g_set_error_literal(error, GST_PARSE_ERROR, GST_PARSE_ERROR_SYNTAX, "injected");
        return NULL;
    }
    return __real_gst_parse_launch(description, error);
}

GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p)
{
    if (g_fail_alloc) {
        g_fail_alloc = 0;
        return NULL;
    }
    return __real_gst_buffer_new_allocate(a, size, p);
}

gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_map) {
        g_fail_map = 0;
        return FALSE;
    }
    return __real_gst_buffer_map(buffer, info, flags);
}

/* A refused push takes the buffer, as gst_app_src_push_buffer documents. */
GstFlowReturn __real_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *buffer);
GstFlowReturn __wrap_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *buffer);
GstFlowReturn __wrap_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *buffer)
{
    if (g_fail_push) {
        g_fail_push = 0;
        gst_buffer_unref(buffer);
        return GST_FLOW_FLUSHING;
    }
    return __real_gst_app_src_push_buffer(src, buffer);
}

/* The worker maps the staged RGB crop (plane 0, read) before the VA path.
 * An armed map reports the crop as unusable for VA staging (no CPU address,
 * a pitch shorter than a row, or a width a GstCaps int cannot carry). The
 * encoder's cleanup sets the pipeline to NULL; that call puts the real
 * values back, so the libjpeg fallback reads the true crop. */
typedef enum { CROP_OK, CROP_NO_ADDR, CROP_SHORT_PITCH, CROP_TOO_WIDE } CropFault;
static CropFault g_crop_fault;
static NvBufSurfaceParams *g_crop;
static NvBufSurfaceParams g_crop_saved;

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    int rc = __real_NvBufSurfaceMap(surf, index, plane, type);
    if (rc != 0 || g_crop_fault == CROP_OK || plane != 0 || type != NVBUF_MAP_READ)
        return rc;
    g_crop = &surf->surfaceList[index];
    g_crop_saved = *g_crop;
    if (g_crop_fault == CROP_NO_ADDR)
        g_crop->mappedAddr.addr[0] = NULL;
    else if (g_crop_fault == CROP_SHORT_PITCH)
        g_crop->planeParams.pitch[0] = g_crop->width * 3 - 1;
    else
        g_crop->width = (uint32_t)INT32_MAX;
    g_crop_fault = CROP_OK;
    return rc;
}

GstStateChangeReturn __real_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state)
{
    if (g_crop) {
        *g_crop = g_crop_saved;
        g_crop = NULL;
    }
    return __real_gst_element_set_state(element, state);
}

/* ---- encoder fixture ---- */

static NvBufSurface *surface;
static NvDsBatchMeta *batch;
static NvDsFrameMeta *frame;

static void clear_frame_meta(void)
{
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
}

static bool is_jpeg(const NvDsObjEncOutParams *out)
{
    return out && out->outBuffer && out->outLen > 4 && out->outBuffer[0] == 0xff &&
           out->outBuffer[1] == 0xd8 && out->outBuffer[out->outLen - 2] == 0xff &&
           out->outBuffer[out->outLen - 1] == 0xd9;
}

static bool is_standin(const NvDsObjEncOutParams *out)
{
    return out && out->outLen == sizeof standin_jpeg &&
           memcmp(out->outBuffer, standin_jpeg, sizeof standin_jpeg) == 0;
}

/* Encodes the whole frame at quality 37 and returns the attached JPEG. */
static const NvDsObjEncOutParams *encode(NvDsObjEncCtxHandle ctx)
{
    NvDsObjEncUsrArgs args = {0};
    args.isFrame = true;
    args.attachUsrMeta = true;
    args.quality = 37;
    clear_frame_meta();
    g_frames = 0;
    g_frame_bytes = 0;
    g_quality = -1;
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(frame->frame_user_meta_list && !frame->frame_user_meta_list->next);
    NvDsUserMeta *m = frame->frame_user_meta_list->data;
    CHECK(m->base_meta.meta_type == NVDS_CROP_IMAGE_META);
    return m->user_meta_data;
}

/* The stand-in saw one NV12 frame of the crop's size. */
static void check_nv12_frame(void)
{
    CHECK(g_frames == 1);
    CHECK(g_frame_bytes == (gsize)FRAME_W * FRAME_H * 3 / 2);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    NvBufSurfaceCreateParams cp = {0};
    cp.width = FRAME_W;
    cp.height = FRAME_H;
    cp.memType = NVBUF_MEM_SYSTEM;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    CHECK(NvBufSurfaceCreate(&surface, 1, &cp) == 0);
    surface->numFilled = 1;
    CHECK(NvBufSurfaceMap(surface, 0, 0, NVBUF_MAP_READ_WRITE) == 0);
    for (unsigned y = 0; y < FRAME_H; y++)
        memset((uint8_t *)surface->surfaceList[0].mappedAddr.addr[0] +
                   y * surface->surfaceList[0].planeParams.pitch[0],
               100, FRAME_W * 3);
    CHECK(NvBufSurfaceUnMap(surface, 0, 0) == 0);
    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);

    NvDsObjEncCtxHandle ctx = nvds_obj_enc_create_context(0);
    CHECK(ctx);

    /* A working VA encoder is selected: its bytes are the metadata, it got
     * the NV12 frame, and the caller's quality reached it. */
    install_vajpegenc(quality_standin_get_type());
    g_mode = MODE_JPEG;
    const NvDsObjEncOutParams *out = encode(ctx);
    CHECK(is_standin(out));
    check_nv12_frame();
    CHECK(g_quality == 37);

    /* Output that is not one complete JPEG, no output, and an encoder that
     * will not start all leave libjpeg in charge: still a JPEG, not the
     * stand-in's bytes. */
    const StandinMode fallbacks[] = {MODE_NOT_JPEG, MODE_NO_EOI, MODE_SHORT, MODE_EMPTY};
    for (unsigned i = 0; i < sizeof fallbacks / sizeof fallbacks[0]; i++) {
        g_mode = fallbacks[i];
        out = encode(ctx);
        CHECK(is_jpeg(out) && !is_standin(out));
        check_nv12_frame();
    }
    g_mode = MODE_NO_START;
    out = encode(ctx);
    CHECK(is_jpeg(out) && !is_standin(out));
    CHECK(g_frames == 0);

    /* Without the app elements the encoder pipeline is incomplete. */
    g_mode = MODE_JPEG;
    hide_app_elements();
    out = encode(ctx);
    restore_app_elements();
    CHECK(is_jpeg(out) && !is_standin(out));
    CHECK(g_frames == 0);

    /* A pipeline GStreamer cannot parse at all. */
    g_fail_parse = 1;
    out = encode(ctx);
    CHECK(g_fail_parse == 0);
    CHECK(is_jpeg(out) && !is_standin(out));
    CHECK(g_frames == 0);

    /* Staging failures on the VA path: the crop cannot be described as caps,
     * the GstBuffer cannot be allocated or mapped, appsrc refuses it. */
    const CropFault crops[] = {CROP_TOO_WIDE, CROP_NO_ADDR, CROP_SHORT_PITCH};
    for (unsigned i = 0; i < sizeof crops / sizeof crops[0]; i++) {
        g_crop_fault = crops[i];
        out = encode(ctx);
        CHECK(g_crop_fault == CROP_OK && g_crop == NULL);
        CHECK(is_jpeg(out) && !is_standin(out));
        CHECK(g_frames == 0);
    }
    int *gst_faults[] = {&g_fail_alloc, &g_fail_map, &g_fail_push};
    for (unsigned i = 0; i < sizeof gst_faults / sizeof gst_faults[0]; i++) {
        *gst_faults[i] = 1;
        out = encode(ctx);
        CHECK(*gst_faults[i] == 0);
        CHECK(is_jpeg(out) && !is_standin(out));
        CHECK(g_frames == 0);
    }

    /* An encoder without a quality property is still used. */
    install_vajpegenc(standin_get_type());
    g_mode = MODE_JPEG;
    out = encode(ctx);
    CHECK(is_standin(out));
    check_nv12_frame();

    clear_frame_meta();
    nvds_obj_enc_destroy_context(ctx);
    CHECK(nvds_destroy_batch_meta(batch));
    CHECK(NvBufSurfaceDestroy(surface) == 0);
    puts("obj_encode VA JPEG stand-in PASS");
    return 0;
}
