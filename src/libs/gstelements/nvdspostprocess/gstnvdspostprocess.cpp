/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdspostprocess — DS 9.1 names. Portable parse of NvDsInferTensorMeta into
 * object, classifier and segmentation metadata (no CUDA custom-lib).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdspostprocess.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "postprocess_cfg.h"
#include "postprocess_parse.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_GPU_ID 0
#define DEFAULT_PROP_PREPROCESSOR_SUPPORT FALSE
#define FORMATS "NV12, RGBA"

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

enum {
    PROP_0,
    PROP_GPU_DEVICE_ID,
    PROP_POSTPROCESSLIB_NAME,
    PROP_POSTPROCESSLIB_CONFIG_FILE,
    PROP_PREPROCESSOR_SUPPORT
};

typedef struct _GstNvDsPostProcess GstNvDsPostProcess;
typedef struct _GstNvDsPostProcessClass {
    GstBaseTransformClass parent_class;
} GstNvDsPostProcessClass;

struct _GstNvDsPostProcess {
    GstBaseTransform parent;
    guint gpu_id;
    gchar *lib_name;
    gchar *config_file;
    gboolean config_valid;
    gboolean preprocessor_support;
    NvDsPostprocessCfg cfg;
    GstVideoInfo vinfo;
    gboolean have_vinfo;
};

G_DEFINE_TYPE(GstNvDsPostProcess, gst_nvdspostprocess, GST_TYPE_BASE_TRANSFORM)

#define GST_NVDSPOSTPROCESS(obj)                                                                   \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), gst_nvdspostprocess_get_type(), GstNvDsPostProcess))

static void gst_nvdspostprocess_set_property(GObject *obj, guint prop_id, const GValue *value,
                                             GParamSpec *pspec)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            self->cfg.gpu_id = self->gpu_id;
            break;
        case PROP_POSTPROCESSLIB_NAME: {
            const gchar *p = g_value_get_string(value);
            g_free(self->lib_name);
            self->lib_name = g_strdup(p ? p : "");
            if (self->lib_name && self->lib_name[0])
                GST_WARNING_OBJECT(self, "postprocesslib-name set (%s); v1 uses built-in CPU parse",
                                   self->lib_name);
            break;
        }
        case PROP_POSTPROCESSLIB_CONFIG_FILE: {
            const gchar *p = g_value_get_string(value);
            g_free(self->config_file);
            self->config_file = g_strdup(p ? p : "");
            self->config_valid =
                !self->config_file[0] || nvdspostprocess_cfg_parse(&self->cfg, self->config_file);
            self->cfg.preprocessor_support = self->preprocessor_support;
            self->cfg.gpu_id = self->gpu_id;
            break;
        }
        case PROP_PREPROCESSOR_SUPPORT:
            self->preprocessor_support = g_value_get_boolean(value);
            self->cfg.preprocessor_support = self->preprocessor_support;
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvdspostprocess_get_property(GObject *obj, guint prop_id, GValue *value,
                                             GParamSpec *pspec)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(obj);
    switch (prop_id) {
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_POSTPROCESSLIB_NAME:
            g_value_set_string(value, self->lib_name ? self->lib_name : "");
            break;
        case PROP_POSTPROCESSLIB_CONFIG_FILE:
            g_value_set_string(value, self->config_file ? self->config_file : "");
            break;
        case PROP_PREPROCESSOR_SUPPORT:
            g_value_set_boolean(value, self->preprocessor_support);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvdspostprocess_finalize(GObject *obj)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(obj);
    g_free(self->lib_name);
    g_free(self->config_file);
    self->cfg.~NvDsPostprocessCfg();
    G_OBJECT_CLASS(gst_nvdspostprocess_parent_class)->finalize(obj);
}

static gboolean gst_nvdspostprocess_set_caps(GstBaseTransform *trans, GstCaps *incaps,
                                             GstCaps *outcaps)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(trans);
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
    return TRUE;
}

static gboolean gst_nvdspostprocess_start(GstBaseTransform *trans)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(trans);
    if (!self->config_valid) {
        GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS,
                          ("Invalid postprocess configuration: %s", self->config_file), (NULL));
        return FALSE;
    }
    return TRUE;
}

static NvDsBatchMeta *ensure_batch(GstBuffer *buf, gint w, gint h)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        return batch;
    batch = nvds_create_batch_meta(1);
    if (!batch)
        return NULL;
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    fm->pipeline_width = (guint)w;
    fm->pipeline_height = (guint)h;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    return batch;
}

static void parse_user_list(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *target,
                            NvDsUserMetaList *list, const NvDsPostprocessCfg *cfg)
{
    for (GList *l = list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META)
            continue;
        auto *tm = (NvDsInferTensorMeta *)um->user_meta_data;
        if (tm) {
            if (target)
                nvdspostprocess_parse_tensor_for_object(batch, frame, target, tm, cfg);
            else
                nvdspostprocess_parse_tensor(batch, frame, tm, cfg);
        }
    }
}

static NvDsObjectMeta *resolve_roi_object(NvDsFrameMeta *frame, const NvDsRoiMeta *roi,
                                          NvDsObjectMeta *owner)
{
    if (owner || !roi->object_meta)
        return owner;
    for (GList *l = frame->obj_meta_list; l; l = l->next) {
        if (l->data == roi->object_meta)
            return (NvDsObjectMeta *)l->data;
    }
    /* Embedded pointers are not remapped by batch metadata copying. Match a
     * copied object using the public crop rectangle, only when unambiguous. */
    NvDsObjectMeta *match = NULL;
    for (GList *l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
        if (!obj || obj->rect_params.left != roi->roi.left ||
            obj->rect_params.top != roi->roi.top || obj->rect_params.width != roi->roi.width ||
            obj->rect_params.height != roi->roi.height)
            continue;
        if (match)
            return NULL;
        match = obj;
    }
    return match;
}

static void parse_preprocessor_roi_list(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                        NvDsObjectMeta *owner, NvDsUserMetaList *list,
                                        const NvDsPostprocessCfg *cfg)
{
    for (GList *l = list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_ROI_META || !um->user_meta_data)
            continue;
        NvDsRoiMeta *roi = (NvDsRoiMeta *)um->user_meta_data;
        NvDsObjectMeta *target = resolve_roi_object(frame, roi, owner);
        if (roi->object_meta && !target)
            continue;
        for (GList *r = roi->roi_user_meta_list; r; r = r->next) {
            NvDsUserMeta *tensor_um = (NvDsUserMeta *)r->data;
            if (!tensor_um || tensor_um->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META ||
                !tensor_um->user_meta_data)
                continue;
            nvdspostprocess_parse_tensor_for_roi(
                batch, frame, target, roi, (NvDsInferTensorMeta *)tensor_um->user_meta_data, cfg);
        }
    }
}

static GstFlowReturn gst_nvdspostprocess_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsPostProcess *self = GST_NVDSPOSTPROCESS(trans);
    int w = 0, h = 0;
    if (self->have_vinfo) {
        w = GST_VIDEO_INFO_WIDTH(&self->vinfo);
        h = GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    }
    NvDsBatchMeta *batch = ensure_batch(buf, w, h);
    if (!batch)
        return GST_FLOW_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
        if (!fm)
            continue;
        if (self->preprocessor_support) {
            parse_preprocessor_roi_list(batch, fm, NULL, fm->frame_user_meta_list, &self->cfg);
            for (GList *o = fm->obj_meta_list; o; o = o->next) {
                NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
                if (obj)
                    parse_preprocessor_roi_list(batch, fm, obj, obj->obj_user_meta_list,
                                                &self->cfg);
            }
        }
        else {
            parse_user_list(batch, fm, NULL, fm->frame_user_meta_list, &self->cfg);
            for (GList *o = fm->obj_meta_list; o; o = o->next) {
                NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
                if (obj)
                    parse_user_list(batch, fm, obj, obj->obj_user_meta_list, &self->cfg);
            }
        }
    }
    /* Batch-level tensor: attach onto first frame. */
    if (!self->preprocessor_support && batch->frame_meta_list) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)batch->frame_meta_list->data;
        parse_user_list(batch, fm, NULL, batch->batch_user_meta_list, &self->cfg);
    }
    return GST_FLOW_OK;
}

static void gst_nvdspostprocess_class_init(GstNvDsPostProcessClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdspostprocess_set_property;
    gobject_class->get_property = gst_nvdspostprocess_get_property;
    gobject_class->finalize = gst_nvdspostprocess_finalize;

    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint(
            "gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_POSTPROCESSLIB_NAME,
        g_param_spec_string("postprocesslib-name", "Post Process library",
                            "Set postprocess library to be used", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_POSTPROCESSLIB_CONFIG_FILE,
        g_param_spec_string("postprocesslib-config-file", "Post Process library config file",
                            "Set postprocess library config file to be used", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_PREPROCESSOR_SUPPORT,
        g_param_spec_boolean(
            "preprocessor-support", "Preprocessor Support",
            "Postprocessor parsing support for custom preprocessor tensors",
            DEFAULT_PROP_PREPROCESSOR_SUPPORT,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(
        gstelement_class, "NvDsPostProcess plugin", "Filter/Video",
        "DeepStream-compatible nvdspostprocess (portable parse)", "mainstream contributors");
    bt->set_caps = gst_nvdspostprocess_set_caps;
    bt->start = gst_nvdspostprocess_start;
    bt->transform_ip = gst_nvdspostprocess_transform_ip;
}

static void gst_nvdspostprocess_init(GstNvDsPostProcess *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
    new (&self->cfg) NvDsPostprocessCfg();
    nvdspostprocess_cfg_init(&self->cfg);
    self->gpu_id = DEFAULT_GPU_ID;
    self->lib_name = g_strdup("");
    self->config_file = g_strdup("");
    self->preprocessor_support = DEFAULT_PROP_PREPROCESSOR_SUPPORT;
    self->config_valid = TRUE;
}

gboolean gst_nvdspostprocess_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdspostprocess", GST_RANK_PRIMARY,
                                gst_nvdspostprocess_get_type());
}
