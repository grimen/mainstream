/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * dsexample — GstBaseTransform example element. DS 9.1 property names.
 * Default path is CPU identity (blur-objects off; no OpenCV/CUDA).
 * Optional customlib-name loads the same ProcessBuffer hook as nvdsvideotemplate.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstdsexample.h"

#include "customlib.h"
#include "dsexample_blur.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC(gst_dsexample_debug);
#define GST_CAT_DEFAULT gst_dsexample_debug

#define DEFAULT_UNIQUE_ID 15
#define DEFAULT_PROCESSING_WIDTH 640
#define DEFAULT_PROCESSING_HEIGHT 480
#define DEFAULT_PROCESS_FULL_FRAME TRUE
#define DEFAULT_BLUR_OBJECTS FALSE
#define DEFAULT_GPU_ID 0
#define DEFAULT_BATCH_SIZE 1
#define NVDSEXAMPLE_MAX_BATCH_SIZE 1024

#define VIDEO_CAPS                                                                                 \
    "video/x-raw, format=(string){ RGBA, NV12, I420 }; "                                           \
    "video/x-raw(memory:NVMM), format=(string){ NV12, RGBA, I420 }"

enum {
    PROP_0,
    PROP_UNIQUE_ID,
    PROP_PROCESSING_WIDTH,
    PROP_PROCESSING_HEIGHT,
    PROP_PROCESS_FULL_FRAME,
    PROP_BATCH_SIZE,
    PROP_BLUR_OBJECTS,
    PROP_GPU_DEVICE_ID,
    PROP_CUSTOMLIB_NAME
};

typedef struct _GstDsExample {
    GstBaseTransform parent;
    guint unique_id;
    gint processing_width;
    gint processing_height;
    gboolean process_full_frame;
    gboolean blur_objects;
    guint gpu_id;
    guint max_batch_size;
    gchar *custom_lib_name;
    NvDsCustomLib algo;
    gboolean algo_open;
} GstDsExample;

typedef struct _GstDsExampleClass {
    GstBaseTransformClass parent_class;
} GstDsExampleClass;

#define GST_TYPE_DSEXAMPLE (gst_dsexample_get_type())
#define GST_DSEXAMPLE(obj) (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_DSEXAMPLE, GstDsExample))

G_DEFINE_TYPE(GstDsExample, gst_dsexample, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));

static void gst_dsexample_set_property(GObject *object, guint prop_id, const GValue *value,
                                       GParamSpec *pspec)
{
    GstDsExample *self = GST_DSEXAMPLE(object);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            break;
        case PROP_PROCESSING_WIDTH:
            self->processing_width = g_value_get_int(value);
            break;
        case PROP_PROCESSING_HEIGHT:
            self->processing_height = g_value_get_int(value);
            break;
        case PROP_PROCESS_FULL_FRAME:
            self->process_full_frame = g_value_get_boolean(value);
            break;
        case PROP_BLUR_OBJECTS:
            self->blur_objects = g_value_get_boolean(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_BATCH_SIZE:
            self->max_batch_size = g_value_get_uint(value);
            break;
        case PROP_CUSTOMLIB_NAME:
            g_free(self->custom_lib_name);
            self->custom_lib_name = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_dsexample_get_property(GObject *object, guint prop_id, GValue *value,
                                       GParamSpec *pspec)
{
    GstDsExample *self = GST_DSEXAMPLE(object);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_PROCESSING_WIDTH:
            g_value_set_int(value, self->processing_width);
            break;
        case PROP_PROCESSING_HEIGHT:
            g_value_set_int(value, self->processing_height);
            break;
        case PROP_PROCESS_FULL_FRAME:
            g_value_set_boolean(value, self->process_full_frame);
            break;
        case PROP_BLUR_OBJECTS:
            g_value_set_boolean(value, self->blur_objects);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->max_batch_size);
            break;
        case PROP_CUSTOMLIB_NAME:
            g_value_set_string(value, self->custom_lib_name);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static gboolean gst_dsexample_start(GstBaseTransform *trans)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);
    NvDsCustomLibCreateParams params;
    GError *err = NULL;

    /* gst-dsexample start(): object blurring is refused with full-frame
     * processing, and without OpenCV, before anything is set up. */
    if (self->process_full_frame && self->blur_objects) {
        GST_ERROR_OBJECT(self, "Error: does not support blurring while processing full frame");
        return FALSE;
    }
    if (self->blur_objects && !dsexample_opencv_enabled()) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED,
                          ("OpenCV has been deprecated, hence object blurring will not work."),
                          ("blur-objects needs a build with OpenCV"));
        return FALSE;
    }
    memset(&params, 0, sizeof(params));
    params.element = trans;
    params.gpu_id = self->gpu_id;
    if (self->algo_open) {
        nvds_customlib_close(&self->algo);
        self->algo_open = FALSE;
    }
    if (!nvds_customlib_open(&self->algo, self->custom_lib_name, &params, &err)) {
        GST_ERROR_OBJECT(self, "customlib-name %s: %s", self->custom_lib_name,
                         err ? err->message : "open failed");
        g_clear_error(&err);
        return FALSE;
    }
    self->algo_open = TRUE;
    dsexample_evidence_attach(GST_ELEMENT(self));
    return TRUE;
}

static gboolean gst_dsexample_stop(GstBaseTransform *trans)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);
    dsexample_evidence_detach(GST_ELEMENT(self));
    if (self->algo_open) {
        nvds_customlib_close(&self->algo);
        self->algo_open = FALSE;
    }
    return TRUE;
}

static gboolean gst_dsexample_set_caps(GstBaseTransform *trans, GstCaps *in_caps, GstCaps *out_caps)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);
    NvDsCustomLibCreateParams params = {0};

#if defined(DSEXAMPLE_HAVE_OPENCV)
    /* gst-dsexample set_caps(): object blurring works on RGBA only. start()
     * refuses blur-objects in a build without OpenCV, so this check is
     * compiled only where it can run. */
    if (self->blur_objects && !self->process_full_frame) {
        GstVideoInfo info;
        if (!gst_video_info_from_caps(&info, in_caps) ||
            GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_RGBA) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED,
                              ("input format should be RGBA when using blur-objects property"),
                              (NULL));
            return FALSE;
        }
    }
#endif
    params.element = trans;
    params.in_caps = in_caps;
    params.out_caps = out_caps;
    params.gpu_id = self->gpu_id;
    return nvds_customlib_set_init_params(&self->algo, &params) != 0;
}

static GstCaps *gst_dsexample_transform_caps(GstBaseTransform *trans, GstPadDirection direction,
                                             GstCaps *in_caps, GstCaps *filter)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);
    GstBaseTransformClass *parent = GST_BASE_TRANSFORM_CLASS(gst_dsexample_parent_class);
    GstCaps *base = parent->transform_caps ? parent->transform_caps(trans, direction, in_caps, NULL)
                                           : gst_caps_ref(in_caps);
    GstCaps *result = base;

    if (self->algo.get_compatible_caps) {
        GstCaps *compatible =
            nvds_customlib_get_compatible_caps(&self->algo, direction, in_caps,
                                               gst_caps_ref(base));
        result = compatible ? gst_caps_intersect_full(base, compatible, GST_CAPS_INTERSECT_FIRST)
                            : gst_caps_new_empty();
        if (compatible)
            gst_caps_unref(compatible);
        gst_caps_unref(base);
    }
    if (filter) {
        GstCaps *filtered = gst_caps_intersect_full(result, filter, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = filtered;
    }
    return result;
}

static gboolean gst_dsexample_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);

    if (!nvds_customlib_handle_event(&self->algo, event)) {
        gst_event_unref(event);
        return FALSE;
    }
    return GST_BASE_TRANSFORM_CLASS(gst_dsexample_parent_class)->sink_event(trans, event);
}

static GstFlowReturn gst_dsexample_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstDsExample *self = GST_DSEXAMPLE(trans);
    int rc = nvds_customlib_process(&self->algo, buf);
    GstCaps *caps;
    gboolean ok;
    if (rc == NVDS_CUSTOM_BUFFER_DROP || rc == NVDS_CUSTOM_BUFFER_ASYNC)
        return GST_BASE_TRANSFORM_FLOW_DROPPED;
    if (rc != NVDS_CUSTOM_BUFFER_OK)
        return GST_FLOW_ERROR;
    /* blur-objects applies only in object mode (full-frame=0), which is what
     * deepstream-opencv-test sets. start() refuses the other combinations;
     * the properties can still change while running. */
    if (!self->blur_objects || self->process_full_frame)
        return GST_FLOW_OK;
    caps = gst_pad_get_current_caps(GST_BASE_TRANSFORM_SINK_PAD(trans));
    ok = dsexample_blur_buffer(buf, caps);
    if (caps)
        gst_caps_unref(caps);
    if (!ok) {
        GST_ERROR_OBJECT(self, "%s",
                         dsexample_opencv_enabled()
                             ? "blur-objects could not update RGBA object pixels"
                             : "blur-objects requires OpenCV");
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

static void gst_dsexample_finalize(GObject *object)
{
    GstDsExample *self = GST_DSEXAMPLE(object);
    if (self->algo_open)
        nvds_customlib_close(&self->algo);
    g_free(self->custom_lib_name);
    G_OBJECT_CLASS(gst_dsexample_parent_class)->finalize(object);
}

static void gst_dsexample_class_init(GstDsExampleClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_dsexample_set_property;
    gobject_class->get_property = gst_dsexample_get_property;
    gobject_class->finalize = gst_dsexample_finalize;

    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID",
                          "Unique ID for the element. Can be used to identify output of the "
                          "element",
                          0, G_MAXUINT, DEFAULT_UNIQUE_ID,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_PROCESSING_WIDTH,
        g_param_spec_int("processing-width", "Processing Width",
                         "Width of the input buffer to algorithm", 1, G_MAXINT,
                         DEFAULT_PROCESSING_WIDTH,
                         (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_PROCESSING_HEIGHT,
        g_param_spec_int("processing-height", "Processing Height",
                         "Height of the input buffer to algorithm", 1, G_MAXINT,
                         DEFAULT_PROCESSING_HEIGHT,
                         (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_FULL_FRAME,
        g_param_spec_boolean("full-frame", "Full frame",
                             "Enable to process full frame or disable to process objects detected "
                             "by primary detector",
                             DEFAULT_PROCESS_FULL_FRAME,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_BLUR_OBJECTS,
        g_param_spec_boolean("blur-objects", "Blur Objects",
                             "Enable to blur the objects detected in full-frame=0 mode "
                             "by primary detector",
                             DEFAULT_BLUR_OBJECTS,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint(
            "gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_BATCH_SIZE,
        g_param_spec_uint(
            "batch-size", "Batch Size", "Maximum batch size for processing", 1,
            NVDSEXAMPLE_MAX_BATCH_SIZE, DEFAULT_BATCH_SIZE,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOMLIB_NAME,
        g_param_spec_string("customlib-name", "Custom library name",
                            "Optional custom-lib ProcessBuffer (identity if unset)", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "dsexample", "Filter/Video",
                                          "Example custom processing (CPU identity; custom-lib)",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);

    trans_class->start = GST_DEBUG_FUNCPTR(gst_dsexample_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_dsexample_stop);
    trans_class->set_caps = GST_DEBUG_FUNCPTR(gst_dsexample_set_caps);
    trans_class->transform_caps = GST_DEBUG_FUNCPTR(gst_dsexample_transform_caps);
    trans_class->sink_event = GST_DEBUG_FUNCPTR(gst_dsexample_sink_event);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_dsexample_transform_ip);
    trans_class->passthrough_on_same_caps = FALSE;
}

static void gst_dsexample_init(GstDsExample *self)
{
    self->unique_id = DEFAULT_UNIQUE_ID;
    self->processing_width = DEFAULT_PROCESSING_WIDTH;
    self->processing_height = DEFAULT_PROCESSING_HEIGHT;
    self->process_full_frame = DEFAULT_PROCESS_FULL_FRAME;
    self->blur_objects = DEFAULT_BLUR_OBJECTS;
    self->gpu_id = DEFAULT_GPU_ID;
    self->max_batch_size = DEFAULT_BATCH_SIZE;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_dsexample_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_dsexample_debug, "dsexample", 0, "dsexample");
    return gst_element_register(plugin, "dsexample", GST_RANK_PRIMARY, GST_TYPE_DSEXAMPLE);
}
