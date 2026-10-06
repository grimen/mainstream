/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvv4l2decoder — clean-room GstBin matching the DS 9.1 gst-nvvideo4linux2
 * decoder contract.
 *
 * Backends: vah264dec/vah265dec/vaav1dec/vajpegdec (hw-decode=true) with
 * VAMemory/DMABuf src (not a forced host video/x-raw capsfilter), else
 * avdec_h264 (and codec siblings), else dummy NV12 that still negotiates
 * raw caps. NVIDIA property names are accepted; unmapped ones are no-ops.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvv4l2dec.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_GST_ALLOCATORS
#include <gst/allocators/gstdmabuf.h>
#include "nvbuf_fdmap.h"
#endif

#define ENC_CAPS                                                                                   \
    "video/x-h264, stream-format=(string){ byte-stream, avc, avc3 }, "                             \
    "alignment=(string){ au, nal }; "                                                              \
    "video/x-h265, stream-format=(string){ byte-stream, hvc1, hev1 }, "                            \
    "alignment=(string){ au, nal }; "                                                              \
    "video/x-av1; image/jpeg; video/x-mjpeg"

#define RAW_CAPS                                                                                   \
    "video/x-raw(memory:NVMM), format=(string){ NV12, I420, Y444, P010_10LE, P012_LE, "           \
    "I420_12LE, Y444_10LE, Y444_12LE }, "                                                         \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:VAMemory), format=(string){ NV12, I420, Y444, P010_10LE, P012_LE, "       \
    "I420_12LE, Y444_10LE, Y444_12LE }, "                                                         \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, Y444, P010_10LE, P012_LE, "        \
    "I420_12LE, Y444_10LE, Y444_12LE, DMA_DRM }, "                                                \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]; "                                                           \
    "video/x-raw, format=(string){ NV12, I420, Y444, P010_10LE, P012_LE, I420_12LE, "           \
    "Y444_10LE, Y444_12LE }, "                                                                    \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "                                              \
    "framerate=(fraction)[ 0/1, MAX ]"

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(ENC_CAPS));

static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(RAW_CAPS));

/* The software decoder produces mappable raw frames.  DeepStream Python
 * decodebin probes require memory:NVMM caps before they link the pad, while
 * the portable mux also accepts those host-backed frames.  This internal
 * passthrough tags that supported representation without copying pixels. */
typedef struct {
    GstBaseTransform parent;
} GstNvV4l2NvmmTag;
typedef struct {
    GstBaseTransformClass parent_class;
} GstNvV4l2NvmmTagClass;
G_DEFINE_TYPE(GstNvV4l2NvmmTag, gst_nv_v4l2_nvmm_tag, GST_TYPE_BASE_TRANSFORM);

static GstStaticPadTemplate tag_sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ NV12, I420, Y444 }"));
static GstStaticPadTemplate tag_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw(memory:NVMM), "
                                            "format=(string){ NV12, I420, Y444 }; "
                                            "video/x-raw, format=(string){ NV12, I420, Y444 }"));

static GstCaps *tag_caps_with_features(GstCaps *caps, gboolean nvmm)
{
    GstCaps *out = gst_caps_new_empty();
    for (guint i = 0; i < gst_caps_get_size(caps); i++)
        gst_caps_append_structure_full(out, gst_structure_copy(gst_caps_get_structure(caps, i)),
                                       nvmm ? gst_caps_features_new_single("memory:NVMM")
                                            : gst_caps_features_new_empty());
    return out;
}

static GstCaps *gst_nv_v4l2_nvmm_tag_transform_caps(GstBaseTransform *base,
                                                    GstPadDirection direction, GstCaps *caps,
                                                    GstCaps *filter)
{
    GstCaps *out;
    (void)base;
    if (gst_caps_is_any(caps))
        out = gst_caps_new_any();
    else if (direction == GST_PAD_SINK) {
        out = tag_caps_with_features(caps, TRUE);
        gst_caps_append(out, tag_caps_with_features(caps, FALSE));
    }
    else
        out = tag_caps_with_features(caps, FALSE);
    if (filter) {
        GstCaps *intersection = gst_caps_intersect_full(filter, out, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = intersection;
    }
    return out;
}

static void gst_nv_v4l2_nvmm_tag_class_init(GstNvV4l2NvmmTagClass *klass)
{
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *transform = GST_BASE_TRANSFORM_CLASS(klass);
    gst_element_class_set_static_metadata(element, "NvV4l2NvmmTag", "Filter/Video",
                                          "Host-backed NVMM-compatible decoder caps",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element, &tag_sink_template);
    gst_element_class_add_static_pad_template(element, &tag_src_template);
    transform->transform_caps = GST_DEBUG_FUNCPTR(gst_nv_v4l2_nvmm_tag_transform_caps);
}

static void gst_nv_v4l2_nvmm_tag_init(GstNvV4l2NvmmTag *self)
{
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
}

/* VA decode keeps the surface. DeepStream apps (deepstream-test3 cb_newpad)
 * link a decodebin pad only when its caps contain memory:NVMM. This bridge
 * is the default VA src (!va-memory): the src feature is memory:NVMM while
 * the decoder is asked for memory:VAMemory or memory:DMABuf, and the same
 * buffer is passed through. A peer that names VAMemory or DMABuf still
 * receives that feature and that memory. A host download is not retagged
 * as NVMM. */
typedef struct {
    GstBaseTransform parent;
} GstNvV4l2SurfaceBridge;
typedef struct {
    GstBaseTransformClass parent_class;
} GstNvV4l2SurfaceBridgeClass;
G_DEFINE_TYPE(GstNvV4l2SurfaceBridge, gst_nv_v4l2_surface_bridge, GST_TYPE_BASE_TRANSFORM);

static GstStaticPadTemplate bridge_sink_template = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:VAMemory), format=(string){ NV12, I420, Y444, P010_10LE, "
                    "P012_LE, I420_12LE, Y444_10LE, Y444_12LE }; "
                    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, Y444, P010_10LE, "
                    "P012_LE, I420_12LE, Y444_10LE, Y444_12LE, DMA_DRM }; "
                    "video/x-raw, format=(string){ NV12, I420, Y444, P010_10LE, P012_LE, "
                    "I420_12LE, Y444_10LE, Y444_12LE }"));
static GstStaticPadTemplate bridge_src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ NV12, I420, Y444, P010_10LE, "
                    "P012_LE, I420_12LE, Y444_10LE, Y444_12LE }; "
                    "video/x-raw(memory:VAMemory), format=(string){ NV12, I420, Y444, P010_10LE, "
                    "P012_LE, I420_12LE, Y444_10LE, Y444_12LE }; "
                    "video/x-raw(memory:DMABuf), format=(string){ NV12, I420, Y444, P010_10LE, "
                    "P012_LE, I420_12LE, Y444_10LE, Y444_12LE, DMA_DRM }"));

static GstCaps *caps_retag(GstCaps *caps, const gchar *feature)
{
    GstCaps *out = gst_caps_new_empty();
    guint i;

    for (i = 0; i < gst_caps_get_size(caps); i++) {
        GstCapsFeatures *f =
            feature ? gst_caps_features_new_single(feature) : gst_caps_features_new_empty();
        gst_caps_append_structure_full(out, gst_structure_copy(gst_caps_get_structure(caps, i)), f);
    }
    return out;
}

static gboolean caps_requests(const GstCaps *caps, const gchar *feature)
{
    guint i;

    if (!caps || gst_caps_is_any(caps) || gst_caps_is_empty(caps))
        return FALSE;
    for (i = 0; i < gst_caps_get_size(caps); i++) {
        GstCapsFeatures *f = gst_caps_get_features(caps, i);
        if (f && gst_caps_features_contains(f, feature))
            return TRUE;
    }
    return FALSE;
}

static GstCaps *gst_nv_v4l2_surface_bridge_transform_caps(GstBaseTransform *base,
                                                          GstPadDirection direction, GstCaps *caps,
                                                          GstCaps *filter)
{
    GstCaps *out;

    (void)base;
    if (gst_caps_is_any(caps))
        out = gst_caps_new_any();
    else if (direction == GST_PAD_SINK) {
        /* NVMM first so an unfiltered decodebin fixates the feature DS apps require. */
        out = caps_retag(caps, "memory:NVMM");
        if (caps_requests(caps, "memory:VAMemory"))
            gst_caps_append(out, caps_retag(caps, "memory:VAMemory"));
        if (caps_requests(caps, "memory:DMABuf"))
            gst_caps_append(out, caps_retag(caps, "memory:DMABuf"));
    }
    else {
        /* Sink caps implied by the src side. memory:NVMM is only the feature
         * name on this pad. The decoder keeps a VA surface or a DMA-BUF.
         * A peer that names VAMemory or DMABuf gets that memory instead. */
        {
            gboolean nvmm = caps_requests(caps, "memory:NVMM");
            gboolean va = caps_requests(caps, "memory:VAMemory");
            gboolean dma = caps_requests(caps, "memory:DMABuf");
            gboolean unspecified = !nvmm && !va && !dma;

            out = gst_caps_new_empty();
            if (nvmm || unspecified || va)
                gst_caps_append(out, caps_retag(caps, "memory:VAMemory"));
            if (nvmm || unspecified || dma)
                gst_caps_append(out, caps_retag(caps, "memory:DMABuf"));
            /* Raw stays last. A CPU selection fixture whose decoder template
             * is only video/x-raw must still link. A decoder that can do
             * VAMemory fixates the first structure and does not download. */
            if (nvmm || unspecified)
                gst_caps_append(out, caps_retag(caps, NULL));
        }
    }
    if (filter) {
        GstCaps *intersection = gst_caps_intersect_full(filter, out, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = intersection;
    }
    return out;
}

static void gst_nv_v4l2_surface_bridge_class_init(GstNvV4l2SurfaceBridgeClass *klass)
{
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *transform = GST_BASE_TRANSFORM_CLASS(klass);

    gst_element_class_set_static_metadata(element, "NvV4l2SurfaceBridge", "Filter/Video",
                                          "Expose VA decode as NVMM unless the peer asks for VA",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element, &bridge_sink_template);
    gst_element_class_add_static_pad_template(element, &bridge_src_template);
    transform->transform_caps = GST_DEBUG_FUNCPTR(gst_nv_v4l2_surface_bridge_transform_caps);
}

static void gst_nv_v4l2_surface_bridge_init(GstNvV4l2SurfaceBridge *self)
{
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
}

/* ---- dummy NV12 decoder (internal; no factory) ---- */

typedef struct _GstNvV4l2DummyDec {
    GstElement parent;
    GstPad *sinkpad;
    GstPad *srcpad;
    GstVideoInfo info;
} GstNvV4l2DummyDec;

typedef struct _GstNvV4l2DummyDecClass {
    GstElementClass parent_class;
} GstNvV4l2DummyDecClass;

#define GST_TYPE_NV_V4L2_DUMMY_DEC (gst_nv_v4l2_dummy_dec_get_type())
#define GST_NV_V4L2_DUMMY_DEC(obj)                                                                 \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_V4L2_DUMMY_DEC, GstNvV4l2DummyDec))

G_DEFINE_TYPE(GstNvV4l2DummyDec, gst_nv_v4l2_dummy_dec, GST_TYPE_ELEMENT);

static GstCaps *dummy_raw_caps(GstNvV4l2DummyDec *self)
{
    gint w = GST_VIDEO_INFO_WIDTH(&self->info);
    gint h = GST_VIDEO_INFO_HEIGHT(&self->info);
    gint fps_n = GST_VIDEO_INFO_FPS_N(&self->info);
    gint fps_d = GST_VIDEO_INFO_FPS_D(&self->info);
    if (w <= 0)
        w = 64;
    if (h <= 0)
        h = 64;
    if (fps_n <= 0 || fps_d <= 0) {
        fps_n = 30;
        fps_d = 1;
    }
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, fps_n,
                               fps_d, NULL);
}

static void dummy_info_from_caps(GstNvV4l2DummyDec *self, GstCaps *caps)
{
    gint w = 64, h = 64, fps_n = 30, fps_d = 1;
    if (caps && gst_caps_get_size(caps) > 0) {
        GstStructure *s = gst_caps_get_structure(caps, 0);
        gst_structure_get_int(s, "width", &w);
        gst_structure_get_int(s, "height", &h);
        gst_structure_get_fraction(s, "framerate", &fps_n, &fps_d);
    }
    if (w <= 0)
        w = 64;
    if (h <= 0)
        h = 64;
    if (fps_n <= 0 || fps_d <= 0) {
        fps_n = 30;
        fps_d = 1;
    }
    gst_video_info_set_format(&self->info, GST_VIDEO_FORMAT_NV12, w, h);
    self->info.fps_n = fps_n;
    self->info.fps_d = fps_d;
}

static gboolean dummy_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvV4l2DummyDec *self = GST_NV_V4L2_DUMMY_DEC(parent);
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        GstCaps *caps = NULL;
        gst_event_parse_caps(event, &caps);
        dummy_info_from_caps(self, caps);
        GstCaps *out = dummy_raw_caps(self);
        gboolean ok = gst_pad_set_caps(self->srcpad, out);
        gst_caps_unref(out);
        gst_event_unref(event);
        return ok;
    }
    return gst_pad_event_default(pad, parent, event);
}

static GstFlowReturn dummy_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvV4l2DummyDec *self = GST_NV_V4L2_DUMMY_DEC(parent);
    (void)pad;
    if (GST_VIDEO_INFO_WIDTH(&self->info) <= 0)
        gst_video_info_set_format(&self->info, GST_VIDEO_FORMAT_NV12, 64, 64);
    if (!gst_pad_has_current_caps(self->srcpad)) {
        GstCaps *out = dummy_raw_caps(self);
        gst_pad_set_caps(self->srcpad, out);
        gst_caps_unref(out);
    }
    gsize size = GST_VIDEO_INFO_SIZE(&self->info);
    GstBuffer *out = gst_buffer_new_allocate(NULL, size, NULL);
    gst_buffer_memset(out, 0, 0x10, size);
    gst_buffer_add_video_meta(out, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12,
                              GST_VIDEO_INFO_WIDTH(&self->info),
                              GST_VIDEO_INFO_HEIGHT(&self->info));
    GST_BUFFER_PTS(out) = GST_BUFFER_PTS(buf);
    GST_BUFFER_DTS(out) = GST_BUFFER_DTS(buf);
    GST_BUFFER_DURATION(out) = GST_BUFFER_DURATION(buf);
    gst_buffer_unref(buf);
    return gst_pad_push(self->srcpad, out);
}

static void gst_nv_v4l2_dummy_dec_class_init(GstNvV4l2DummyDecClass *klass)
{
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(element_class, "nvv4l2 dummy decoder",
                                          "Codec/Decoder/Video", "Internal dummy NV12 decoder",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
}

static void gst_nv_v4l2_dummy_dec_init(GstNvV4l2DummyDec *self)
{
    gst_video_info_init(&self->info);
    self->sinkpad = gst_pad_new_from_static_template(&sink_template, "sink");
    gst_pad_set_chain_function(self->sinkpad, GST_DEBUG_FUNCPTR(dummy_chain));
    gst_pad_set_event_function(self->sinkpad, GST_DEBUG_FUNCPTR(dummy_sink_event));
    GST_PAD_SET_PROXY_ALLOCATION(self->sinkpad);
    gst_element_add_pad(GST_ELEMENT(self), self->sinkpad);
    self->srcpad = gst_pad_new_from_static_template(&src_template, "src");
    gst_element_add_pad(GST_ELEMENT(self), self->srcpad);
}

/* ---- public decoder bin ---- */

typedef struct _GstNvV4l2Dec GstNvV4l2Dec;
typedef struct _GstNvV4l2DecClass GstNvV4l2DecClass;

struct _GstNvV4l2DecClass {
    GstBinClass parent_class;
};

struct _GstNvV4l2Dec {
    GstBin parent;
    GstPad *ghost_sink;
    GstPad *ghost_src;
    GstElement *parser;
    GstElement *decoder;
    GstElement *vc;
    GstElement *outcaps;
    GstElement *nvmm_tag;
    gboolean built;
    gboolean dummy;
    guint frame_count;

    gint capture_io_mode;
    gint capture_buf_dyn;
    gint cudadec_memtype;
    gboolean disable_dpb;
    gint drop_frame_interval;
    gboolean extract_sei_type5_data;
    gboolean enable_error_check;
    gboolean enable_frame_type_reporting;
    gboolean enable_full_frame;
    gboolean enable_max_performance;
    gint gpu_id;
    gboolean low_latency_mode;
    gboolean mjpeg;
    gint num_extra_surfaces;
    gint output_io_mode;
    gchar *sei_uuid;
    gint skip_frames;
    gboolean hw_decode;
    gboolean va_memory;
    guint noop_logged;
};

#define GST_TYPE_NV_V4L2_DEC (gst_nv_v4l2_dec_get_type())
#define GST_NV_V4L2_DEC(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_V4L2_DEC, GstNvV4l2Dec))

G_DEFINE_TYPE(GstNvV4l2Dec, gst_nv_v4l2_dec, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_v4l2_dec_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_v4l2_dec_debug);

enum {
    PROP_0,
    PROP_CAPTURE_IO_MODE,
    PROP_CAPTURE_BUF_DYN,
    PROP_CUDADEC_MEMTYPE,
    PROP_DISABLE_DPB,
    PROP_DROP_FRAME_INTERVAL,
    PROP_EXTRACT_SEI_TYPE5,
    PROP_ENABLE_ERROR_CHECK,
    PROP_ENABLE_FRAME_TYPE_REPORTING,
    PROP_ENABLE_FULL_FRAME,
    PROP_ENABLE_MAX_PERFORMANCE,
    PROP_GPU_ID,
    PROP_LOW_LATENCY_MODE,
    PROP_MJPEG,
    PROP_NUM_EXTRA_SURFACES,
    PROP_OUTPUT_IO_MODE,
    PROP_SEI_UUID,
    PROP_SKIP_FRAMES,
    PROP_HW_DECODE,
    PROP_VA_MEMORY
};

static GType capture_io_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "auto", "auto"}, {2, "mmap", "mmap"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvV4l2DecCaptureIOMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType output_io_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "auto", "auto"},
                                        {2, "mmap", "mmap"},
                                        {5, "dmabuf-import", "dmabuf-import"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvV4l2DecOutputIOMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType cudadec_memtype_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "memtype_device", "memtype_device"},
                                        {1, "memtype_pinned", "memtype_pinned"},
                                        {2, "memtype_unified", "memtype_unified"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvV4l2CudaDecMemType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType skip_frames_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "decode_all", "decode_all"},
                                        {1, "decode_non_ref", "decode_non_ref"},
                                        {2, "decode_key", "decode_key"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvV4l2DecSkipFrame", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType capture_buf_dyn_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "cap_buf_dyn_alloc_disabled", "cap_buf_dyn_alloc_disabled"},
        {1, "fw_cap_buf_dyn_alloc_enabled", "fw_cap_buf_dyn_alloc_enabled"},
        {2, "rw_cap_buf_dyn_alloc_enabled", "rw_cap_buf_dyn_alloc_enabled"},
        {3, "fw_rw_cap_buf_dyn_alloc_enabled", "fw_rw_cap_buf_dyn_alloc_enabled"},
        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("CaptureBufferDynamicAllocationModes", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    guint rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
    gst_object_unref(f);
    return rank > GST_RANK_NONE;
}

static gboolean have_prop(GstElement *e, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(e), name) != NULL;
}

static void log_noop_once(GstNvV4l2Dec *self, guint bit, const char *name)
{
    if (self->noop_logged & (1u << bit))
        return;
    self->noop_logged |= (1u << bit);
    GST_INFO_OBJECT(self, "%s accepted (no-op on this decode backend)", name);
}

static gboolean factory_accepts_caps(const char *name, const GstCaps *caps)
{
    GstElementFactory *factory = gst_element_factory_find(name);
    /* GStreamer gives vajpegdec rank NONE even when the device advertises
     * JPEG VLD. An explicit nvv4l2decoder request may still select it. */
    gboolean explicit_va_jpeg = name && g_str_has_prefix(name, "va") &&
                                g_str_has_suffix(name, "jpegdec");
    gboolean accepts = factory && caps &&
                       (explicit_va_jpeg ||
                        gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory)) > GST_RANK_NONE) &&
                       gst_element_factory_can_sink_any_caps(factory, caps);
    if (factory)
        gst_object_unref(factory);
    return accepts;
}

static gboolean va_factory_accepts_parsed_caps(const char *name, const GstCaps *caps)
{
    const char *parser = NULL;
    const char *alignment = NULL;
    GstCaps *parsed;
    gboolean accepts;

    if (factory_accepts_caps(name, caps))
        return TRUE;
    if (!caps || !name)
        return FALSE;
    if (g_str_has_suffix(name, "h264dec")) {
        parser = "h264parse";
        alignment = "au";
    }
    else if (g_str_has_suffix(name, "h265dec")) {
        parser = "h265parse";
        alignment = "au";
    }
    else if (g_str_has_suffix(name, "av1dec")) {
        parser = "av1parse";
        alignment = "frame";
    }
    if (!parser || !have_factory(parser))
        return FALSE;
    parsed = gst_caps_copy(caps);
    for (guint i = 0; i < gst_caps_get_size(parsed); i++) {
        GstStructure *s = gst_caps_get_structure(parsed, i);
        gst_structure_set(s, "alignment", G_TYPE_STRING, alignment, NULL);
        if (g_strcmp0(parser, "av1parse") == 0)
            gst_structure_set(s, "stream-format", G_TYPE_STRING, "obu-stream", NULL);
    }
    accepts = factory_accepts_caps(name, parsed);
    gst_caps_unref(parsed);
    return accepts;
}

static gboolean va_factory_uses_device(const char *name, const char *device_path)
{
    GstElement *decoder = gst_element_factory_make(name, NULL);
    gchar *actual_path = NULL;
    gboolean matches = FALSE;
    if (!decoder)
        return FALSE;
    if (have_prop(decoder, "device-path")) {
        g_object_get(decoder, "device-path", &actual_path, NULL);
        matches = g_strcmp0(actual_path, device_path) == 0;
    }
    g_free(actual_path);
    gst_object_unref(decoder);
    return matches;
}

static gchar *pick_va_decoder_factory(const char *media, const GstCaps *caps)
{
    const char *suffix = NULL;
    const char *fallback = NULL;
    const char *device = g_getenv("MAINSTREAM_VA_RENDER_DEVICE");
    if (!media)
        return NULL;
    if (g_strcmp0(media, "video/x-h264") == 0) {
        suffix = "h264dec";
        fallback = "vah264dec";
    }
    else if (g_strcmp0(media, "video/x-h265") == 0) {
        suffix = "h265dec";
        fallback = "vah265dec";
    }
    else if (g_strcmp0(media, "video/x-av1") == 0) {
        suffix = "av1dec";
        fallback = "vaav1dec";
    }
    else if (g_strcmp0(media, "image/jpeg") == 0 || g_strcmp0(media, "video/x-mjpeg") == 0) {
        suffix = "jpegdec";
        fallback = "vajpegdec";
    }
    if (device && suffix) {
        gchar *end = NULL;
        guint64 node = g_ascii_strtoull(device, &end, 10);
        if (end && *end == '\0' && node >= 128 && node <= 255) {
            gchar *named = g_strdup_printf("varenderD%" G_GUINT64_FORMAT "%s", node, suffix);
            if (va_factory_accepts_parsed_caps(named, caps))
                return named;
            g_free(named);
            gchar *path = g_strdup_printf("/dev/dri/renderD%" G_GUINT64_FORMAT, node);
            gboolean fallback_matches = fallback && va_factory_accepts_parsed_caps(fallback, caps) &&
                                        va_factory_uses_device(fallback, path);
            g_free(path);
            return fallback_matches ? g_strdup(fallback) : NULL;
        }
    }
    return fallback && va_factory_accepts_parsed_caps(fallback, caps) ? g_strdup(fallback) : NULL;
}

static gboolean openh264_accepts_caps(const GstCaps *caps)
{
    GstCaps *parsed;
    gboolean accepts;

    if (factory_accepts_caps("openh264dec", caps))
        return TRUE;
    if (!caps || !have_factory("h264parse"))
        return FALSE;
    parsed = gst_caps_copy(caps);
    for (guint i = 0; i < gst_caps_get_size(parsed); i++) {
        GstStructure *structure = gst_caps_get_structure(parsed, i);
        gst_structure_set(structure, "stream-format", G_TYPE_STRING, "byte-stream", "alignment",
                          G_TYPE_STRING, "au", NULL);
    }
    accepts = factory_accepts_caps("openh264dec", parsed);
    gst_caps_unref(parsed);
    return accepts;
}

static const char *pick_sw_decoder_factory(const char *media, const GstCaps *caps,
                                           gint skip_frames)
{
    if (!media)
        return NULL;
    if (g_strcmp0(media, "video/x-h264") == 0) {
        const GstStructure *input =
            caps && gst_caps_get_size(caps) > 0 ? gst_caps_get_structure(caps, 0) : NULL;
        const char *stream_format = input ? gst_structure_get_string(input, "stream-format") : NULL;
        /* libav can skip non-reference pictures while decoding. OpenH264 is
         * preferred for ordinary byte streams when frame skipping is off. */
        if (skip_frames != 0 && have_factory("avdec_h264"))
            return "avdec_h264";
        if (g_strcmp0(stream_format, "byte-stream") == 0 &&
            factory_accepts_caps("openh264dec", caps))
            return "openh264dec";
        if (have_factory("avdec_h264"))
            return "avdec_h264";
        if (openh264_accepts_caps(caps))
            return "openh264dec";
        return NULL;
    }
    if (g_strcmp0(media, "video/x-h265") == 0) {
        if (have_factory("avdec_h265"))
            return "avdec_h265";
        return NULL;
    }
    if (g_strcmp0(media, "video/x-av1") == 0) {
        if (have_factory("avdec_av1"))
            return "avdec_av1";
        return NULL;
    }
    if (g_strcmp0(media, "image/jpeg") == 0 || g_strcmp0(media, "video/x-mjpeg") == 0) {
        if (have_factory("jpegdec"))
            return "jpegdec";
        if (have_factory("avdec_mjpeg"))
            return "avdec_mjpeg";
        return NULL;
    }
    return NULL;
}

static void apply_decoder_props(GstNvV4l2Dec *self)
{
    GstElement *dec = self->decoder;
    GstElementFactory *factory;
    const char *factory_name;
    if (!dec || self->dummy)
        return;
    factory = gst_element_get_factory(dec);
    factory_name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : NULL;
    if (have_prop(dec, "low-latency"))
        g_object_set(dec, "low-latency", self->low_latency_mode, NULL);
    else if (have_prop(dec, "low-latency-mode"))
        g_object_set(dec, "low-latency-mode", self->low_latency_mode, NULL);
    if (have_prop(dec, "discard-corrupted-frames"))
        g_object_set(dec, "discard-corrupted-frames", self->enable_error_check, NULL);
    if (have_prop(dec, "output-corrupt"))
        g_object_set(dec, "output-corrupt", !self->enable_error_check, NULL);
    /* Gst-libav's skip-frame enum uses 8 for non-reference pictures and 32
     * for every picture except keyframes; the DS enum uses 1 and 2. */
    if (factory_name && g_str_has_prefix(factory_name, "avdec_") &&
        have_prop(dec, "skip-frame")) {
        gint skip = self->skip_frames == 1 ? 8 : self->skip_frames == 2 ? 32 : 0;
        g_object_set(dec, "skip-frame", skip, NULL);
    }
    log_noop_once(self, 0, "unmapped-nvidia-props");
}

static GstPadProbeReturn skip_encoded_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Dec *self = user;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    (void)pad;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    /* Parser/encoder flags are portable across VA, libav and OpenH264. Drop
     * the selected encoded pictures before decoding so runtime changes take
     * effect even when the backend cannot change its skip policy live. */
    if ((self->skip_frames == 2 && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT)) ||
        (self->skip_frames == 1 && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DROPPABLE)))
        return GST_PAD_PROBE_DROP;
    return GST_PAD_PROBE_OK;
}

static void drop_child(GstNvV4l2Dec *self, GstElement **slot)
{
    GstElement *e = *slot;
    if (!e)
        return;
    gst_element_set_state(e, GST_STATE_NULL);
    if (GST_OBJECT_PARENT(e) == GST_OBJECT(self))
        gst_bin_remove(GST_BIN(self), e);
    else {
        gst_object_ref_sink(e);
        gst_object_unref(e);
    }
    *slot = NULL;
}

static void gst_nv_v4l2_dec_teardown_inner(GstNvV4l2Dec *self)
{
    if (self->ghost_sink)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    if (self->ghost_src)
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    drop_child(self, &self->parser);
    drop_child(self, &self->decoder);
    drop_child(self, &self->vc);
    drop_child(self, &self->outcaps);
    drop_child(self, &self->nvmm_tag);
    self->built = FALSE;
    self->dummy = FALSE;
}

static gboolean ghost_to(GstNvV4l2Dec *self, GstElement *first, GstElement *last)
{
    GstPad *s = gst_element_get_static_pad(first, "sink");
    GstPad *r = gst_element_get_static_pad(last, "src");
    gboolean ok = s && r && gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), s) &&
                  gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), r);
    if (s)
        gst_object_unref(s);
    if (r)
        gst_object_unref(r);
    return ok;
}

static gboolean add_and_link(GstNvV4l2Dec *self, GstElement **elems, guint n)
{
    for (guint i = 0; i < n; i++) {
        if (!gst_bin_add(GST_BIN(self), elems[i])) {
            GST_WARNING_OBJECT(self, "could not add backend element %s",
                               GST_ELEMENT_NAME(elems[i]));
            return FALSE;
        }
    }
    for (guint i = 0; i + 1 < n; i++) {
        if (!gst_element_link(elems[i], elems[i + 1])) {
            GST_WARNING_OBJECT(self, "could not link %s to %s", GST_ELEMENT_NAME(elems[i]),
                               GST_ELEMENT_NAME(elems[i + 1]));
            return FALSE;
        }
    }
    if (!ghost_to(self, elems[0], elems[n - 1])) {
        GST_WARNING_OBJECT(self, "could not target backend ghost pads");
        return FALSE;
    }
    for (guint i = 0; i < n; i++) {
        if (!gst_element_sync_state_with_parent(elems[i])) {
            GST_WARNING_OBJECT(self, "could not sync backend element %s",
                               GST_ELEMENT_NAME(elems[i]));
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean gst_nv_v4l2_dec_build_dummy(GstNvV4l2Dec *self)
{
    self->decoder = g_object_new(GST_TYPE_NV_V4L2_DUMMY_DEC, NULL);
    if (!self->decoder)
        return FALSE;
    self->nvmm_tag = g_object_new(gst_nv_v4l2_nvmm_tag_get_type(), NULL);
    GstElement *chain[2] = {self->decoder, self->nvmm_tag};
    if (!self->nvmm_tag || !add_and_link(self, chain, 2))
        return FALSE;
    self->dummy = TRUE;
    self->built = TRUE;
    return TRUE;
}

static gboolean gst_nv_v4l2_dec_try_backend(GstNvV4l2Dec *self, const char *factory,
                                            gboolean convert, const GstCaps *incaps)
{
    guint n = 0;
    GstElement *chain[5];
    gboolean va = g_str_has_prefix(factory, "va");
    const GstStructure *input =
        incaps && gst_caps_get_size(incaps) > 0 ? gst_caps_get_structure(incaps, 0) : NULL;
    gint width, height;
    /* Depayloaders can provide codec data before dimensions. VA decoders need
     * parsed caps; the matching OSS parser derives dimensions from the stream. */
    gboolean missing_dimensions = input &&
                                  (!gst_structure_get_int(input, "width", &width) ||
                                   !gst_structure_get_int(input, "height", &height));
    const char *input_alignment = input ? gst_structure_get_string(input, "alignment") : NULL;
    const char *input_stream_format =
        input ? gst_structure_get_string(input, "stream-format") : NULL;
    const char *parser_factory = NULL;
    if (va) {
        if (g_str_has_suffix(factory, "h264dec") &&
            (missing_dimensions || g_strcmp0(input_alignment, "au") != 0))
            parser_factory = "h264parse";
        else if (g_str_has_suffix(factory, "h265dec") &&
                 (missing_dimensions || g_strcmp0(input_alignment, "au") != 0))
            parser_factory = "h265parse";
        else if (g_str_has_suffix(factory, "av1dec") &&
                 (missing_dimensions || g_strcmp0(input_alignment, "frame") != 0 ||
                  g_strcmp0(input_stream_format, "obu-stream") != 0))
            parser_factory = "av1parse";
        else if (g_str_has_suffix(factory, "jpegdec") && missing_dimensions)
            parser_factory = "jpegparse";
    }

    self->decoder = gst_element_factory_make(factory, "dec");
    if (!self->decoder)
        return FALSE;
    {
        GstPad *decoder_sink = gst_element_get_static_pad(self->decoder, "sink");
        if (decoder_sink) {
            gst_pad_add_probe(decoder_sink, GST_PAD_PROBE_TYPE_BUFFER, skip_encoded_probe, self,
                              NULL);
            gst_object_unref(decoder_sink);
        }
    }
    if (parser_factory ||
        (g_strcmp0(factory, "openh264dec") == 0 && !factory_accepts_caps("openh264dec", incaps))) {
        self->parser = gst_element_factory_make(parser_factory ? parser_factory : "h264parse",
                                                "parser");
        if (!self->parser)
            return FALSE;
        chain[n++] = self->parser;
    }
    apply_decoder_props(self);
    chain[n++] = self->decoder;
    if (convert && !va && have_factory("videoconvert")) {
        self->vc = gst_element_factory_make("videoconvert", "vc");
        if (self->vc)
            chain[n++] = self->vc;
    }
    /* URI sources keep VA surfaces until nvvideoconvert, avoiding VA host copies. */
    if ((va && self->va_memory) || (convert && !va)) {
        self->outcaps = gst_element_factory_make("capsfilter", "outcaps");
        if (self->outcaps) {
            GstCaps *c = gst_caps_from_string(va ? "video/x-raw(memory:VAMemory)"
                                                 : "video/x-raw, format=(string)NV12");
            g_object_set(self->outcaps, "caps", c, NULL);
            gst_caps_unref(c);
            chain[n++] = self->outcaps;
        }
        else if (va && self->va_memory)
            return FALSE;
    }
    if (!va) {
        self->nvmm_tag = g_object_new(gst_nv_v4l2_nvmm_tag_get_type(), NULL);
        if (!self->nvmm_tag)
            return FALSE;
        chain[n++] = self->nvmm_tag;
    }
    else if (!self->va_memory) {
        self->nvmm_tag = g_object_new(gst_nv_v4l2_surface_bridge_get_type(), NULL);
        if (!self->nvmm_tag)
            return FALSE;
        chain[n++] = self->nvmm_tag;
    }
    if (!add_and_link(self, chain, n))
        return FALSE;
    self->dummy = FALSE;
    self->built = TRUE;
    return TRUE;
}

static gboolean gst_nv_v4l2_dec_try_factory(GstNvV4l2Dec *self, const char *factory,
                                            gboolean convert, const GstCaps *incaps)
{
    if (!factory)
        return FALSE;
    if (gst_nv_v4l2_dec_try_backend(self, factory, convert, incaps)) {
        GST_INFO_OBJECT(self, "selected decoder backend %s", factory);
        return TRUE;
    }
    gst_nv_v4l2_dec_teardown_inner(self);
    return FALSE;
}

static gboolean gst_nv_v4l2_dec_build_inner(GstNvV4l2Dec *self, GstCaps *caps)
{
    const char *media = NULL;
    const char *factory;
    gchar *va_factory;
    gboolean va_failed = FALSE;

    if (self->built)
        return TRUE;
    if (caps && gst_caps_get_size(caps) > 0)
        media = gst_structure_get_name(gst_caps_get_structure(caps, 0));
    if (self->hw_decode && g_strcmp0(g_getenv("MAINSTREAM_CPU_NVMM_ALIAS"), "1") != 0) {
        va_factory = pick_va_decoder_factory(media, caps);
        if (gst_nv_v4l2_dec_try_factory(self, va_factory, FALSE, caps)) {
            g_free(va_factory);
            return TRUE;
        }
        if (va_factory) {
            GST_WARNING_OBJECT(self, "VA decoder %s failed, trying software", va_factory);
            va_failed = TRUE;
        }
        g_free(va_factory);
    }
    factory = va_failed && g_strcmp0(media, "video/x-h264") == 0 && have_factory("avdec_h264")
                  ? "avdec_h264"
                  : pick_sw_decoder_factory(media, caps, self->skip_frames);
    if (factory) {
        if (gst_nv_v4l2_dec_try_factory(self, factory, TRUE, caps))
            return TRUE;
        GST_WARNING_OBJECT(self, "backend %s+convert failed, retry without filter", factory);
        if (gst_nv_v4l2_dec_try_factory(self, factory, FALSE, caps))
            return TRUE;
        GST_WARNING_OBJECT(self, "backend %s failed, falling back to dummy", factory);
    }
    return gst_nv_v4l2_dec_build_dummy(self);
}

static GstCaps *gst_nv_v4l2_dec_prefer_va_caps(GstCaps *caps)
{
    GstCaps *out = gst_caps_new_empty();
    guint pass, i, n;

    if (!caps)
        return out;
    n = gst_caps_get_size(caps);
    for (pass = 0; pass < 3; pass++) {
        for (i = 0; i < n; i++) {
            GstCapsFeatures *f = gst_caps_get_features(caps, i);
            gboolean va = f && gst_caps_features_contains(f, "memory:VAMemory");
            gboolean dma = f && gst_caps_features_contains(f, "memory:DMABuf");
            gboolean want =
                (pass == 0 && va) || (pass == 1 && dma && !va) || (pass == 2 && !va && !dma);
            if (!want)
                continue;
            gst_caps_append_structure_full(out, gst_structure_copy(gst_caps_get_structure(caps, i)),
                                           f ? gst_caps_features_copy(f) : NULL);
        }
    }
    return out;
}

static gboolean filter_wants_va_memory(const GstCaps *filter)
{
    guint i;

    if (!filter || gst_caps_is_any(filter) || gst_caps_is_empty(filter))
        return FALSE;
    for (i = 0; i < gst_caps_get_size(filter); i++) {
        GstCapsFeatures *f = gst_caps_get_features(filter, i);
        if (f && (gst_caps_features_contains(f, "memory:VAMemory") ||
                  gst_caps_features_contains(f, "memory:DMABuf")))
            return TRUE;
    }
    return FALSE;
}

static gboolean gst_nv_v4l2_dec_src_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    GstCaps *filter = NULL;
    gboolean ret;

    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS)
        gst_query_parse_caps(query, &filter);
    ret = gst_pad_query_default(pad, parent, query);
    if (!ret || GST_QUERY_TYPE(query) != GST_QUERY_CAPS)
        return ret;
    /* Prefer VA only when the peer asked for it. An unfiltered decodebin
     * otherwise fixates VAMemory and deepstream-preprocess-test refuses to link. */
    if (!filter_wants_va_memory(filter))
        return ret;
    {
        GstCaps *caps = NULL;
        gst_query_parse_caps_result(query, &caps);
        if (caps && !gst_caps_is_any(caps) && !gst_caps_is_empty(caps)) {
            GstCaps *ordered = gst_nv_v4l2_dec_prefer_va_caps(caps);
            gst_query_set_caps_result(query, ordered);
            gst_caps_unref(ordered);
        }
    }
    return ret;
}

static GstPadProbeReturn sink_event_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Dec *self = user;
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    (void)pad;
    if (!event)
        return GST_PAD_PROBE_OK;
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        self->frame_count = 0;
    if (GST_EVENT_TYPE(event) != GST_EVENT_CAPS)
        return GST_PAD_PROBE_OK;
    if (self->built)
        return GST_PAD_PROBE_OK;
    GstCaps *caps = NULL;
    gst_event_parse_caps(event, &caps);
    if (!gst_nv_v4l2_dec_build_inner(self, caps)) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("failed to build nvv4l2decoder backend"), (NULL));
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}

#ifdef MAINSTREAM_HAVE_GST_ALLOCATORS
static GQuark nvbuf_quark(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void nvbuf_qdata_free(gpointer p)
{
    if (p)
        nvbuf_fdmap_destroy((NvBufSurface *)p);
}

static void attach_nvbuf_from_dmabuf(GstPad *pad, GstBuffer *buf)
{
    int fd = -1;
    guint i, n;
    GstVideoMeta *vm;
    NvBufSurfaceMapParams hint;
    NvBufSurface *surf = NULL;

    if (!buf || gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark()))
        return;
    n = gst_buffer_n_memory(buf);
    for (i = 0; i < n; i++) {
        GstMemory *mem = gst_buffer_peek_memory(buf, i);
        if (mem && gst_is_dmabuf_memory(mem)) {
            fd = gst_dmabuf_memory_get_fd(mem);
            if (fd >= 0)
                break;
        }
    }
    if (fd < 0)
        return;
    memset(&hint, 0, sizeof(hint));
    hint.num_planes = 2;
    hint.fd = (uint64_t)fd;
    hint.memType = NVBUF_MEM_CUDA_DEVICE;
    hint.layout = NVBUF_LAYOUT_PITCH;
    hint.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    vm = gst_buffer_get_video_meta(buf);
    if (vm && vm->width > 0 && vm->height > 0) {
        hint.planes[0].width = (uint32_t)vm->width;
        hint.planes[0].height = (uint32_t)vm->height;
        hint.planes[0].pitch = (uint32_t)vm->stride[0];
        hint.planes[0].offset = (uint32_t)vm->offset[0];
        hint.planes[1].width = (uint32_t)(vm->width / 2);
        hint.planes[1].height = (uint32_t)(vm->height / 2);
        hint.planes[1].pitch = (uint32_t)vm->stride[1];
        hint.planes[1].offset = (uint32_t)vm->offset[1];
        if (vm->n_planes)
            hint.num_planes = vm->n_planes;
    }
    else {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        GstVideoInfo info;
        if (!caps || !gst_video_info_from_caps(&info, caps)) {
            if (caps)
                gst_caps_unref(caps);
            return;
        }
        hint.planes[0].width = (uint32_t)GST_VIDEO_INFO_WIDTH(&info);
        hint.planes[0].height = (uint32_t)GST_VIDEO_INFO_HEIGHT(&info);
        hint.planes[0].pitch = (uint32_t)GST_VIDEO_INFO_PLANE_STRIDE(&info, 0);
        hint.planes[1].width = hint.planes[0].width / 2;
        hint.planes[1].height = hint.planes[0].height / 2;
        hint.planes[1].pitch = (uint32_t)GST_VIDEO_INFO_PLANE_STRIDE(&info, 1);
        gst_caps_unref(caps);
    }
    if (hint.planes[0].width == 0)
        return;
    if (nvbuf_fdmap_import(fd, &hint, &surf) == 0 && surf)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvbuf_quark(), surf, nvbuf_qdata_free);
}
#endif

static GstPadProbeReturn drop_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvV4l2Dec *self = user;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
#ifdef MAINSTREAM_HAVE_GST_ALLOCATORS
    attach_nvbuf_from_dmabuf(pad, GST_PAD_PROBE_INFO_BUFFER(info));
#else
    (void)pad;
#endif
    if (self->drop_frame_interval <= 0)
        return GST_PAD_PROBE_OK;
    self->frame_count++;
    if ((self->frame_count % (guint)self->drop_frame_interval) != 0)
        return GST_PAD_PROBE_DROP;
    return GST_PAD_PROBE_OK;
}

static GstStateChangeReturn gst_nv_v4l2_dec_change_state(GstElement *element,
                                                         GstStateChange transition)
{
    GstNvV4l2Dec *self = GST_NV_V4L2_DEC(element);
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_v4l2_dec_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_v4l2_dec_teardown_inner(self);
    return ret;
}

static void gst_nv_v4l2_dec_set_property(GObject *obj, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvV4l2Dec *self = GST_NV_V4L2_DEC(obj);
    switch (prop_id) {
        case PROP_CAPTURE_IO_MODE:
            self->capture_io_mode = g_value_get_enum(value);
            break;
        case PROP_CAPTURE_BUF_DYN:
            self->capture_buf_dyn = g_value_get_enum(value);
            break;
        case PROP_CUDADEC_MEMTYPE:
            self->cudadec_memtype = g_value_get_enum(value);
            break;
        case PROP_DISABLE_DPB:
            self->disable_dpb = g_value_get_boolean(value);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            self->drop_frame_interval = g_value_get_int(value);
            break;
        case PROP_EXTRACT_SEI_TYPE5:
            self->extract_sei_type5_data = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_ERROR_CHECK:
            self->enable_error_check = g_value_get_boolean(value);
            if (self->built)
                apply_decoder_props(self);
            break;
        case PROP_ENABLE_FRAME_TYPE_REPORTING:
            self->enable_frame_type_reporting = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_FULL_FRAME:
            self->enable_full_frame = g_value_get_boolean(value);
            break;
        case PROP_ENABLE_MAX_PERFORMANCE:
            self->enable_max_performance = g_value_get_boolean(value);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_int(value);
            break;
        case PROP_LOW_LATENCY_MODE:
            self->low_latency_mode = g_value_get_boolean(value);
            if (self->built)
                apply_decoder_props(self);
            break;
        case PROP_MJPEG:
            self->mjpeg = g_value_get_boolean(value);
            break;
        case PROP_NUM_EXTRA_SURFACES:
            self->num_extra_surfaces = g_value_get_int(value);
            break;
        case PROP_OUTPUT_IO_MODE:
            self->output_io_mode = g_value_get_enum(value);
            break;
        case PROP_SEI_UUID:
            g_free(self->sei_uuid);
            self->sei_uuid = g_value_dup_string(value);
            break;
        case PROP_SKIP_FRAMES:
            self->skip_frames = g_value_get_enum(value);
            if (self->built)
                apply_decoder_props(self);
            break;
        case PROP_HW_DECODE:
            self->hw_decode = g_value_get_boolean(value);
            break;
        case PROP_VA_MEMORY:
            self->va_memory = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_v4l2_dec_get_property(GObject *obj, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvV4l2Dec *self = GST_NV_V4L2_DEC(obj);
    switch (prop_id) {
        case PROP_CAPTURE_IO_MODE:
            g_value_set_enum(value, self->capture_io_mode);
            break;
        case PROP_CAPTURE_BUF_DYN:
            g_value_set_enum(value, self->capture_buf_dyn);
            break;
        case PROP_CUDADEC_MEMTYPE:
            g_value_set_enum(value, self->cudadec_memtype);
            break;
        case PROP_DISABLE_DPB:
            g_value_set_boolean(value, self->disable_dpb);
            break;
        case PROP_DROP_FRAME_INTERVAL:
            g_value_set_int(value, self->drop_frame_interval);
            break;
        case PROP_EXTRACT_SEI_TYPE5:
            g_value_set_boolean(value, self->extract_sei_type5_data);
            break;
        case PROP_ENABLE_ERROR_CHECK:
            g_value_set_boolean(value, self->enable_error_check);
            break;
        case PROP_ENABLE_FRAME_TYPE_REPORTING:
            g_value_set_boolean(value, self->enable_frame_type_reporting);
            break;
        case PROP_ENABLE_FULL_FRAME:
            g_value_set_boolean(value, self->enable_full_frame);
            break;
        case PROP_ENABLE_MAX_PERFORMANCE:
            g_value_set_boolean(value, self->enable_max_performance);
            break;
        case PROP_GPU_ID:
            g_value_set_int(value, self->gpu_id);
            break;
        case PROP_LOW_LATENCY_MODE:
            g_value_set_boolean(value, self->low_latency_mode);
            break;
        case PROP_MJPEG:
            g_value_set_boolean(value, self->mjpeg);
            break;
        case PROP_NUM_EXTRA_SURFACES:
            g_value_set_int(value, self->num_extra_surfaces);
            break;
        case PROP_OUTPUT_IO_MODE:
            g_value_set_enum(value, self->output_io_mode);
            break;
        case PROP_SEI_UUID:
            g_value_set_string(value, self->sei_uuid);
            break;
        case PROP_SKIP_FRAMES:
            g_value_set_enum(value, self->skip_frames);
            break;
        case PROP_HW_DECODE:
            g_value_set_boolean(value, self->hw_decode);
            break;
        case PROP_VA_MEMORY:
            g_value_set_boolean(value, self->va_memory);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_v4l2_dec_finalize(GObject *obj)
{
    GstNvV4l2Dec *self = GST_NV_V4L2_DEC(obj);
    g_free(self->sei_uuid);
    G_OBJECT_CLASS(gst_nv_v4l2_dec_parent_class)->finalize(obj);
}

static void install_bool(GObjectClass *c, guint id, const char *name, const char *blurb,
                         gboolean def)
{
    g_object_class_install_property(
        c, id,
        g_param_spec_boolean(name, name, blurb, def, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_v4l2_dec_class_init(GstNvV4l2DecClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_v4l2_dec_debug, "nvv4l2decoder", 0, "nvv4l2 decoder");

    gobject_class->set_property = gst_nv_v4l2_dec_set_property;
    gobject_class->get_property = gst_nv_v4l2_dec_get_property;
    gobject_class->finalize = gst_nv_v4l2_dec_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_v4l2_dec_change_state);

    gst_element_class_set_static_metadata(
        element_class, "NvV4l2 Video Decoder", "Codec/Decoder/Video",
        "DeepStream-compatible decoder (VA/SW/dummy)", "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);

    g_object_class_install_property(gobject_class, PROP_CAPTURE_IO_MODE,
                                    g_param_spec_enum("capture-io-mode", "capture-io-mode",
                                                      "Capture I/O mode (src pad)",
                                                      capture_io_mode_get_type(), 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CAPTURE_BUF_DYN,
        g_param_spec_enum("capture-buffer-dynamic-allocation", "capture-buffer-dynamic-allocation",
                          "Capture buffer dynamic allocation", capture_buf_dyn_get_type(), 0,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_CUDADEC_MEMTYPE,
                                    g_param_spec_enum("cudadec-memtype", "cudadec-memtype",
                                                      "CUDA decoder memory type",
                                                      cudadec_memtype_get_type(), 2,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_bool(gobject_class, PROP_DISABLE_DPB, "disable-dpb", "Disable DPB for low latency",
                 FALSE);
    g_object_class_install_property(gobject_class, PROP_DROP_FRAME_INTERVAL,
                                    g_param_spec_int("drop-frame-interval", "drop-frame-interval",
                                                     "Output every Nth frame (0 = all)", 0, 30, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_bool(gobject_class, PROP_EXTRACT_SEI_TYPE5, "extract-sei-type5-data",
                 "Extract SEI type5 unregistered data", FALSE);
    install_bool(gobject_class, PROP_ENABLE_ERROR_CHECK, "enable-error-check", "Enable error check",
                 FALSE);
    install_bool(gobject_class, PROP_ENABLE_FRAME_TYPE_REPORTING, "enable-frame-type-reporting",
                 "Enable frame type reporting", FALSE);
    install_bool(gobject_class, PROP_ENABLE_FULL_FRAME, "enable-full-frame", "Data is full framed",
                 FALSE);
    install_bool(gobject_class, PROP_ENABLE_MAX_PERFORMANCE, "enable-max-performance",
                 "Max performance mode", FALSE);
    g_object_class_install_property(gobject_class, PROP_GPU_ID,
                                    g_param_spec_int("gpu-id", "gpu-id", "GPU device id", 0,
                                                     G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_bool(gobject_class, PROP_LOW_LATENCY_MODE, "low-latency-mode",
                 "Low latency for I/IPPP streams", FALSE);
    install_bool(gobject_class, PROP_MJPEG, "mjpeg", "Open MJPEG block", FALSE);
    g_object_class_install_property(gobject_class, PROP_NUM_EXTRA_SURFACES,
                                    g_param_spec_int("num-extra-surfaces", "num-extra-surfaces",
                                                     "Extra decode surfaces", 0, 24, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_OUTPUT_IO_MODE,
                                    g_param_spec_enum("output-io-mode", "output-io-mode",
                                                      "Output I/O mode (sink pad)",
                                                      output_io_mode_get_type(), 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SEI_UUID,
        g_param_spec_string("sei-uuid", "sei-uuid", "16-byte UUID for SEI parsing", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SKIP_FRAMES,
        g_param_spec_enum("skip-frames", "skip-frames", "Type of frames to skip",
                          skip_frames_get_type(), 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    install_bool(gobject_class, PROP_HW_DECODE, "hw-decode", "Prefer VA-API decode when available",
                 TRUE);
    install_bool(gobject_class, PROP_VA_MEMORY, "va-memory", "Keep VA decoder output in VAMemory",
                 FALSE);
}

static void gst_nv_v4l2_dec_init(GstNvV4l2Dec *self)
{
    GstPadTemplate *sink_tmpl = gst_static_pad_template_get(&sink_template);
    GstPadTemplate *src_tmpl = gst_static_pad_template_get(&src_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", sink_tmpl);
    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", src_tmpl);
    gst_object_unref(sink_tmpl);
    gst_object_unref(src_tmpl);
    gst_pad_set_query_function(self->ghost_src, gst_nv_v4l2_dec_src_query);
    gst_pad_add_probe(self->ghost_sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, sink_event_probe, self,
                      NULL);
    gst_pad_add_probe(self->ghost_src, GST_PAD_PROBE_TYPE_BUFFER, drop_src_probe, self, NULL);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    self->cudadec_memtype = 2;
    self->hw_decode = TRUE;
}

gboolean gst_nv_v4l2_dec_register(GstPlugin *plugin)
{
    (void)gst_nv_v4l2_dummy_dec_get_type();
    return gst_element_register(plugin, "nvv4l2decoder", GST_RANK_PRIMARY + 2,
                                gst_nv_v4l2_dec_get_type());
}
