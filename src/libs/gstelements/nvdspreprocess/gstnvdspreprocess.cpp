/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdspreprocess — DS 9.1 names. HIP ROI crop/scale to CxHxW float tensor
 * attached as GstNvDsPreProcessBatchMeta / NvDsPreProcessTensorMeta.
 * Host fallback when HIP is absent. CustomSequenceTensorPreparation is dlopen'd.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdspreprocess.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "preprocess_cfg.h"
#include "preprocess_sequence.h"
#include "preprocess_tensor.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_UNIQUE_ID 15
#define DEFAULT_PROCESS_ON_FRAME TRUE
#define DEFAULT_GPU_ID 0
#define DEFAULT_OPERATE_ON_GIE_ID -1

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
    PROP_UNIQUE_ID,
    PROP_ENABLE,
    PROP_GPU_DEVICE_ID,
    PROP_PROCESS_ON_FRAME,
    PROP_OPERATE_ON_GIE_ID,
    PROP_TARGET_UNIQUE_IDS,
    PROP_CONFIG_FILE
};

typedef struct _GstNvDsPreProcess GstNvDsPreProcess;
typedef struct _GstNvDsPreProcessClass {
    GstBaseTransformClass parent_class;
} GstNvDsPreProcessClass;

struct _GstNvDsPreProcess {
    GstBaseTransform parent;
    guint unique_id;
    gboolean enable;
    guint gpu_id;
    gboolean process_on_frame;
    gint operate_on_gie_id;
    gchar *target_unique_ids;
    gchar *config_file;
    NvDsPreprocessCfg cfg;
    GstVideoInfo vinfo;
    gboolean have_vinfo;
    guint meta_id;
    guint frame_num;
    gboolean invalid_config;
    gchar *config_error;
    void *sequence;
};

G_DEFINE_TYPE(GstNvDsPreProcess, gst_nvdspreprocess, GST_TYPE_BASE_TRANSFORM)

#define GST_NVDSPREPROCESS(obj)                                                                    \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), gst_nvdspreprocess_get_type(), GstNvDsPreProcess))

static void apply_cfg_to_object(GstNvDsPreProcess *self)
{
    self->unique_id = self->cfg.unique_id;
    self->enable = self->cfg.enable;
    self->gpu_id = self->cfg.gpu_id;
    self->process_on_frame = self->cfg.process_on_frame;
    self->operate_on_gie_id = self->cfg.operate_on_gie_id;
    g_free(self->target_unique_ids);
    self->target_unique_ids = g_strdup(self->cfg.target_unique_ids_str.c_str());
}

static void gst_nvdspreprocess_set_property(GObject *obj, guint prop_id, const GValue *value,
                                            GParamSpec *pspec)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            self->cfg.unique_id = self->unique_id;
            break;
        case PROP_ENABLE:
            self->enable = g_value_get_boolean(value);
            self->cfg.enable = self->enable;
            break;
        case PROP_GPU_DEVICE_ID:
            self->gpu_id = g_value_get_uint(value);
            self->cfg.gpu_id = self->gpu_id;
            break;
        case PROP_PROCESS_ON_FRAME:
            self->process_on_frame = g_value_get_boolean(value);
            self->cfg.process_on_frame = self->process_on_frame;
            break;
        case PROP_OPERATE_ON_GIE_ID:
            self->operate_on_gie_id = g_value_get_int(value);
            self->cfg.operate_on_gie_id = self->operate_on_gie_id;
            break;
        case PROP_TARGET_UNIQUE_IDS: {
            const gchar *p = g_value_get_string(value);
            g_free(self->target_unique_ids);
            self->target_unique_ids = g_strdup(p ? p : "");
            self->cfg.target_unique_ids_str = self->target_unique_ids;
            self->cfg.target_unique_ids.clear();
            if (self->target_unique_ids && self->target_unique_ids[0]) {
                gchar **tok = g_strsplit(self->target_unique_ids, ";", -1);
                for (gchar **t = tok; t && *t; t++) {
                    if ((*t)[0])
                        self->cfg.target_unique_ids.push_back(
                            (guint64)g_ascii_strtoull(*t, NULL, 10));
                }
                g_strfreev(tok);
            }
            break;
        }
        case PROP_CONFIG_FILE: {
            const gchar *p = g_value_get_string(value);
            g_free(self->config_file);
            self->config_file = g_strdup(p ? p : "");
            g_free(self->config_error);
            self->config_error = NULL;
            self->invalid_config = FALSE;
            if (self->config_file && self->config_file[0]) {
                self->invalid_config = !nvdspreprocess_cfg_parse(&self->cfg, self->config_file);
                if (self->invalid_config)
                    self->config_error = g_strdup(self->cfg.error_reason.empty()
                                                      ? "configuration file could not be parsed"
                                                      : self->cfg.error_reason.c_str());
                if (!self->invalid_config)
                    apply_cfg_to_object(self);
            }
            break;
        }
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvdspreprocess_get_property(GObject *obj, guint prop_id, GValue *value,
                                            GParamSpec *pspec)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_ENABLE:
            g_value_set_boolean(value, self->enable);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_PROCESS_ON_FRAME:
            g_value_set_boolean(value, self->process_on_frame);
            break;
        case PROP_OPERATE_ON_GIE_ID:
            g_value_set_int(value, self->operate_on_gie_id);
            break;
        case PROP_TARGET_UNIQUE_IDS:
            g_value_set_string(value, self->target_unique_ids ? self->target_unique_ids : "");
            break;
        case PROP_CONFIG_FILE:
            g_value_set_string(value, self->config_file ? self->config_file : "");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvdspreprocess_finalize(GObject *obj)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(obj);
    nvdspreprocess_sequence_close(self->sequence);
    self->sequence = NULL;
    g_free(self->target_unique_ids);
    g_free(self->config_file);
    g_free(self->config_error);
    self->cfg.~NvDsPreprocessCfg();
    G_OBJECT_CLASS(gst_nvdspreprocess_parent_class)->finalize(obj);
}

/* DS gstnvdspreprocess.cpp loads the custom library and calls initLib in
 * start() and deInitLib in stop(), so each start gets a fresh library
 * context and frames held for a sequence do not outlive a stop. */
static gboolean gst_nvdspreprocess_start(GstBaseTransform *trans)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(trans);
    if (self->invalid_config || !self->cfg.sequence_custom)
        return TRUE;
    self->sequence = nvdspreprocess_sequence_open(&self->cfg, self->config_file, self->gpu_id);
    if (self->sequence)
        return TRUE;
    GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS,
                      ("nvdspreprocess config invalid: %s", self->cfg.error_reason.c_str()),
                      ("config-file=%s", self->config_file));
    return FALSE;
}

static gboolean gst_nvdspreprocess_stop(GstBaseTransform *trans)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(trans);
    nvdspreprocess_sequence_close(self->sequence);
    self->sequence = NULL;
    return TRUE;
}

static gboolean gst_nvdspreprocess_set_caps(GstBaseTransform *trans, GstCaps *incaps,
                                            GstCaps *outcaps)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(trans);
    if (self->invalid_config) {
        GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS,
                          ("nvdspreprocess config invalid: %s",
                           self->config_error ? self->config_error : "unknown error"),
                          ("config-file=%s", self->config_file ? self->config_file : ""));
        return FALSE;
    }
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
    return TRUE;
}

static NvDsBatchMeta *ensure_batch(GstBuffer *buf, gint w, gint h, guint frame_num)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        return batch;
    /* nvds_create_batch_meta allocates with g_new0 and cannot return NULL. */
    batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    fm->pipeline_width = (guint)w;
    fm->pipeline_height = (guint)h;
    fm->frame_num = frame_num;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    return batch;
}

static GstFlowReturn gst_nvdspreprocess_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsPreProcess *self = GST_NVDSPREPROCESS(trans);
    if (self->invalid_config) {
        GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS,
                          ("nvdspreprocess config invalid: %s",
                           self->config_error ? self->config_error : "unknown error"),
                          ("config-file=%s", self->config_file ? self->config_file : ""));
        return GST_FLOW_ERROR;
    }
    if (!self->enable)
        return GST_FLOW_OK;
    int w = 0, h = 0;
    if (self->have_vinfo) {
        w = GST_VIDEO_INFO_WIDTH(&self->vinfo);
        h = GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    }
    NvDsBatchMeta *batch = ensure_batch(buf, w, h, self->frame_num);
    self->frame_num++;
    GstVideoFrame vf;
    if (!self->have_vinfo)
        return GST_FLOW_OK;
    /* Packet: GST_MAP_READWRITE for in-place preprocess. */
    gboolean mapped = gst_video_frame_map(&vf, &self->vinfo, buf, GST_MAP_READWRITE);
    gboolean ok;
    if (self->cfg.sequence_custom)
        ok = nvdspreprocess_sequence_push(self->sequence, buf, batch, mapped ? &vf : NULL,
                                          &self->cfg, self->gpu_id, &self->meta_id);
    else
        ok = nvdspreprocess_attach_tensor(buf, batch, mapped ? &vf : NULL, &self->cfg, self->gpu_id,
                                          &self->meta_id);
    if (mapped)
        gst_video_frame_unmap(&vf);
    if (!ok)
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("nvdspreprocess tensor preparation failed"),
                          ("buffer cannot be mapped or preprocessing failed"));
    return ok ? GST_FLOW_OK : GST_FLOW_ERROR;
}

static void gst_nvdspreprocess_class_init(GstNvDsPreProcessClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdspreprocess_set_property;
    gobject_class->get_property = gst_nvdspreprocess_get_property;
    gobject_class->finalize = gst_nvdspreprocess_finalize;

    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID", "Unique ID for the element", 0, G_MAXUINT,
                          DEFAULT_UNIQUE_ID,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_ENABLE,
        g_param_spec_boolean(
            "enable", "Enable", "Enable gst-nvdspreprocess plugin, or set in passthrough mode",
            TRUE,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint(
            "gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_ON_FRAME,
        g_param_spec_boolean(
            "process-on-frame", "Process On Frame", "Process On Frame or Objects",
            DEFAULT_PROCESS_ON_FRAME,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_GIE_ID,
        g_param_spec_int(
            "operate-on-gie-id", "Preprocess on Gie ID",
            "Preprocess on metadata generated by GIE with this unique ID", -1, G_MAXINT,
            DEFAULT_OPERATE_ON_GIE_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_TARGET_UNIQUE_IDS,
        g_param_spec_string(
            "target-unique-ids", "Target Unique Ids",
            "list of component gie-id for which tensor is prepared", "",
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string("config-file", "Preprocess Config File", "Preprocess Config File", "",
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(gstelement_class, "NvDsPreProcess plugin", "Filter/Video",
                                          "DeepStream-compatible nvdspreprocess (HIP ROI tensor)",
                                          "mainstream contributors");
    bt->start = gst_nvdspreprocess_start;
    bt->stop = gst_nvdspreprocess_stop;
    bt->set_caps = gst_nvdspreprocess_set_caps;
    bt->transform_ip = gst_nvdspreprocess_transform_ip;
}

static void gst_nvdspreprocess_init(GstNvDsPreProcess *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
    new (&self->cfg) NvDsPreprocessCfg();
    nvdspreprocess_cfg_init(&self->cfg);
    self->unique_id = DEFAULT_UNIQUE_ID;
    self->enable = TRUE;
    self->gpu_id = DEFAULT_GPU_ID;
    self->process_on_frame = DEFAULT_PROCESS_ON_FRAME;
    self->operate_on_gie_id = DEFAULT_OPERATE_ON_GIE_ID;
    self->target_unique_ids = g_strdup("");
    self->config_file = g_strdup("");
    self->meta_id = 0;
    self->sequence = NULL;
}

gboolean gst_nvdspreprocess_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdspreprocess", GST_RANK_PRIMARY,
                                gst_nvdspreprocess_get_type());
}
