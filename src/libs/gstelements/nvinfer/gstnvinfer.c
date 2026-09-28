/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer — clean-room GstBaseTransform matching the DS 9.1 gst-nvinfer
 * element/property names so deepstream-test1 can instantiate it.
 *
 * Backend: A4 MIGraphX provider (HIP device tensors when preproc ran). Dummy in-place when
 * libmigraphx_c or the ONNX is absent (CPU CI). process-mode=2 crops
 * NvDsObjectMeta ROIs on CPU and attaches NvDsClassifierMeta. No TensorRT,
 * no libnvdsgst_inferbase, no invented config keys.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvinfer.h"

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"

#include "gst-nvdscustomevent.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "../mux/mux_surface_meta.h"

#include <gst/video/video.h>
#include <string.h>

#define PROCESS_MODEL_FULL_FRAME 1
#define PROCESS_MODEL_OBJECTS 2
#define DEFAULT_UNIQUE_ID 15
#define DEFAULT_PROCESS_MODE PROCESS_MODEL_FULL_FRAME
#define DEFAULT_BATCH_SIZE 1
#define DEFAULT_INTERVAL 0
#define DEFAULT_OPERATE_ON_GIE_ID -1
#define DEFAULT_GPU_DEVICE_ID 0
#define NVDSINFER_MAX_BATCH_SIZE 1024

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
    PROP_PROCESS_MODE,
    PROP_CONFIG_FILE_PATH,
    PROP_OPERATE_ON_GIE_ID,
    PROP_OPERATE_ON_CLASS_IDS,
    PROP_FILTER_OUT_CLASS_IDS,
    PROP_MODEL_ENGINEFILE,
    PROP_BATCH_SIZE,
    PROP_INTERVAL,
    PROP_GPU_DEVICE_ID,
    PROP_OUTPUT_WRITE_TO_FILE,
    PROP_OUTPUT_CALLBACK,
    PROP_OUTPUT_CALLBACK_USERDATA,
    PROP_OUTPUT_TENSOR_META,
    PROP_OUTPUT_INSTANCE_MASK,
    PROP_INPUT_TENSOR_META,
    PROP_CLIP_OBJECT_OUTSIDE_ROI,
    PROP_CROP_OBJECTS_TO_ROI_BOUNDARY,
    PROP_STRONGLY_TYPED,
    PROP_DYNAMIC_PROPERTIES
};

struct _GstNvInfer {
    GstBaseTransform parent;
    NvInferCfg cfg;
    NvInferEngine *engine;
    GstVideoInfo vinfo;
    gboolean have_vinfo;
    gchar *config_path;
    gchar *operate_on_class_ids;
    gchar *filter_out_class_ids;
    gchar *model_engine;
    gchar *dynamic_properties;
    gint operate_on_gie_id;
    gboolean raw_output_file_write;
    gpointer raw_cb;
    gpointer raw_cb_ud;
    gboolean input_tensor_meta;
    gboolean clip_outside_roi;
    gboolean crop_to_roi;
    gboolean strongly_typed;
    guint skip_left;
    guint64 buffer_index;
    gboolean dummy_warned;
};

G_DEFINE_TYPE(GstNvInfer, gst_nvinfer, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvinfer_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvinfer_debug);

static GType gst_nvinfer_process_mode_get_type(void)
{
    static gsize t = 0;
    static const GEnumValue vals[] = {
        {PROCESS_MODEL_FULL_FRAME, "Primary (Full Frame)", "primary"},
        {PROCESS_MODEL_OBJECTS, "Secondary (Objects)", "secondary"},
        {0, NULL, NULL},
    };
    if (g_once_init_enter(&t)) {
        GType tmp = g_enum_register_static("GstNvInferProcessModeType", vals);
        g_once_init_leave(&t, tmp);
    }
    return (GType)t;
}

static void reopen_engine(GstNvInfer *self)
{
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    if (GST_STATE(GST_ELEMENT(self)) < GST_STATE_READY)
        return;
    self->engine = nvinfer_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(
            self, "MIGraphX backend not ready (no libmigraphx_c / onnx); dummy passthrough");
        self->dummy_warned = TRUE;
    }
}

static void gst_nvinfer_set_property(GObject *obj, guint prop_id, const GValue *value,
                                     GParamSpec *pspec)
{
    GstNvInfer *self = GST_NVINFER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->cfg.unique_id = g_value_get_uint(value);
            break;
        case PROP_PROCESS_MODE:
            self->cfg.process_mode = (guint)g_value_get_enum(value);
            break;
        case PROP_CONFIG_FILE_PATH: {
            const gchar *p = g_value_get_string(value);
            if (p && p[0]) {
                GError *err = NULL;
                if (!nvinfer_cfg_parse_ini(&self->cfg, p, &err)) {
                    GST_WARNING_OBJECT(self, "config parse failed: %s",
                                       err ? err->message : "unknown");
                    g_clear_error(&err);
                    break;
                }
                GString *ids = g_string_new(NULL);
                self->operate_on_gie_id = self->cfg.operate_on_gie_id;
                for (guint i = 0; i < self->cfg.n_operate_on_class_ids; i++) {
                    if (i)
                        g_string_append_c(ids, ':');
                    g_string_append_printf(ids, "%d", self->cfg.operate_on_class_ids[i]);
                }
                g_free(self->operate_on_class_ids);
                self->operate_on_class_ids = g_string_free(ids, FALSE);
                GString *filtered = g_string_new(NULL);
                for (guint i = 0; i < self->cfg.n_filter_out_class_ids; i++) {
                    if (i)
                        g_string_append_c(filtered, ':');
                    g_string_append_printf(filtered, "%d", self->cfg.filter_out_class_ids[i]);
                }
                g_free(self->filter_out_class_ids);
                self->filter_out_class_ids = g_string_free(filtered, FALSE);
                g_free(self->config_path);
                self->config_path = g_strdup(p);
                self->raw_output_file_write = self->cfg.raw_output_file_write;
                self->buffer_index = 0;
                self->skip_left = 0;
                reopen_engine(self);
            }
            else {
                g_free(self->config_path);
                self->config_path = g_strdup("");
            }
            break;
        }
        case PROP_OPERATE_ON_GIE_ID:
            self->operate_on_gie_id = g_value_get_int(value);
            self->cfg.operate_on_gie_id = self->operate_on_gie_id;
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_free(self->operate_on_class_ids);
            self->operate_on_class_ids = g_value_dup_string(value);
            nvinfer_cfg_parse_class_ids(&self->cfg, self->operate_on_class_ids);
            break;
        case PROP_FILTER_OUT_CLASS_IDS:
            g_free(self->filter_out_class_ids);
            self->filter_out_class_ids = g_value_dup_string(value);
            nvinfer_cfg_parse_filter_ids(&self->cfg, self->filter_out_class_ids);
            reopen_engine(self);
            break;
        case PROP_MODEL_ENGINEFILE: {
            const gchar *p = g_value_get_string(value);
            g_free(self->model_engine);
            self->model_engine = g_strdup(p ? p : "");
            if (self->model_engine && self->model_engine[0] && !self->cfg.onnx_file[0]) {
                size_t n = strlen(self->model_engine);
                if ((n > 5 && strcmp(self->model_engine + n - 5, ".onnx") == 0) ||
                    (n > 4 && strcmp(self->model_engine + n - 4, ".mxr") == 0))
                    g_strlcpy(self->cfg.onnx_file, self->model_engine, sizeof self->cfg.onnx_file);
            }
            break;
        }
        case PROP_BATCH_SIZE:
            self->cfg.batch_size = g_value_get_uint(value);
            break;
        case PROP_INTERVAL:
            self->cfg.interval = g_value_get_uint(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->cfg.gpu_id = g_value_get_uint(value);
            break;
        case PROP_OUTPUT_WRITE_TO_FILE:
            self->raw_output_file_write = g_value_get_boolean(value);
            self->cfg.raw_output_file_write = self->raw_output_file_write;
            reopen_engine(self);
            break;
        case PROP_OUTPUT_CALLBACK:
            self->raw_cb = g_value_get_pointer(value);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            self->raw_cb_ud = g_value_get_pointer(value);
            break;
        case PROP_OUTPUT_TENSOR_META:
            self->cfg.output_tensor_meta = g_value_get_boolean(value);
            break;
        case PROP_OUTPUT_INSTANCE_MASK:
            self->cfg.output_instance_mask = g_value_get_boolean(value);
            break;
        case PROP_INPUT_TENSOR_META:
            self->input_tensor_meta = g_value_get_boolean(value);
            break;
        case PROP_CLIP_OBJECT_OUTSIDE_ROI:
            self->clip_outside_roi = g_value_get_boolean(value);
            break;
        case PROP_CROP_OBJECTS_TO_ROI_BOUNDARY:
            self->crop_to_roi = g_value_get_boolean(value);
            break;
        case PROP_STRONGLY_TYPED:
            self->strongly_typed = g_value_get_boolean(value);
            break;
        case PROP_DYNAMIC_PROPERTIES:
            g_free(self->dynamic_properties);
            self->dynamic_properties = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvinfer_get_property(GObject *obj, guint prop_id, GValue *value, GParamSpec *pspec)
{
    GstNvInfer *self = GST_NVINFER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->cfg.unique_id);
            break;
        case PROP_PROCESS_MODE:
            g_value_set_enum(value, (gint)self->cfg.process_mode);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, self->config_path ? self->config_path : "");
            break;
        case PROP_OPERATE_ON_GIE_ID:
            g_value_set_int(value, self->operate_on_gie_id);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_value_set_string(value, self->operate_on_class_ids ? self->operate_on_class_ids : "");
            break;
        case PROP_FILTER_OUT_CLASS_IDS:
            g_value_set_string(value, self->filter_out_class_ids ? self->filter_out_class_ids : "");
            break;
        case PROP_MODEL_ENGINEFILE:
            g_value_set_string(value, self->model_engine ? self->model_engine : "");
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->cfg.batch_size);
            break;
        case PROP_INTERVAL:
            g_value_set_uint(value, self->cfg.interval);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->cfg.gpu_id);
            break;
        case PROP_OUTPUT_WRITE_TO_FILE:
            g_value_set_boolean(value, self->raw_output_file_write);
            break;
        case PROP_OUTPUT_CALLBACK:
            g_value_set_pointer(value, self->raw_cb);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            g_value_set_pointer(value, self->raw_cb_ud);
            break;
        case PROP_OUTPUT_TENSOR_META:
            g_value_set_boolean(value, self->cfg.output_tensor_meta);
            break;
        case PROP_OUTPUT_INSTANCE_MASK:
            g_value_set_boolean(value, self->cfg.output_instance_mask);
            break;
        case PROP_INPUT_TENSOR_META:
            g_value_set_boolean(value, self->input_tensor_meta);
            break;
        case PROP_CLIP_OBJECT_OUTSIDE_ROI:
            g_value_set_boolean(value, self->clip_outside_roi);
            break;
        case PROP_CROP_OBJECTS_TO_ROI_BOUNDARY:
            g_value_set_boolean(value, self->crop_to_roi);
            break;
        case PROP_STRONGLY_TYPED:
            g_value_set_boolean(value, self->strongly_typed);
            break;
        case PROP_DYNAMIC_PROPERTIES:
            g_value_set_string(value, self->dynamic_properties ? self->dynamic_properties : "");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvinfer_start(GstBaseTransform *trans)
{
    GstNvInfer *self = GST_NVINFER(trans);
    if (!self->engine)
        self->engine = nvinfer_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(self, "dummy passthrough (no MIGraphX program)");
        self->dummy_warned = TRUE;
    }
    self->skip_left = 0;
    self->buffer_index = 0;
    return TRUE;
}

static gboolean gst_nvinfer_stop(GstBaseTransform *trans)
{
    GstNvInfer *self = GST_NVINFER(trans);
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    return TRUE;
}

static gboolean gst_nvinfer_set_caps(GstBaseTransform *trans, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvInfer *self = GST_NVINFER(trans);
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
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

static NvBufSurface *gst_nvinfer_peek_surface(GstBuffer *buf)
{
    NvBufSurface *surface;
    if (!buf)
        return NULL;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"));
    if (surface)
        return surface;
    surface = gst_nv_mux_surface_meta_peek(buf);
    /* The copied meta already owns the surface lease. Qdata is an alias for
     * downstream consumers on this same GstBuffer, not another owner. */
    if (surface && gst_buffer_is_writable(buf))
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), surface, NULL);
    return surface;
}

static GstFlowReturn gst_nvinfer_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvInfer *self = GST_NVINFER(trans);
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    NvBufSurface *surf;
    int w = 0, h = 0;
    gboolean mapped = FALSE;
    gboolean host_mapped = FALSE;
    GstFlowReturn flow = GST_FLOW_OK;

    if (self->have_vinfo) {
        w = GST_VIDEO_INFO_WIDTH(&self->vinfo);
        h = GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    }
    /* GstBuffer copies drop qdata. Restore the leased device surface before
     * any inference skip so downstream HIP elements still receive it. */
    surf = gst_nvinfer_peek_surface(buf);
    batch = ensure_batch(buf, w, h);
    if (!batch)
        return GST_FLOW_OK;

    if (!nvinfer_cfg_buffer_stabilized(&self->cfg, ++self->buffer_index))
        return GST_FLOW_OK;

    if (self->cfg.interval > 0) {
        if (self->skip_left > 0) {
            self->skip_left--;
            return GST_FLOW_OK;
        }
        self->skip_left = self->cfg.interval;
    }

    /* Same qdata quark as mux wrap / convert peek. Dummy still reads device. */
    if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        if (nvinfer_engine_note_device_surface(surf, 0))
            GST_WARNING_OBJECT(self, "nvinfer read CUDA_DEVICE NvBufSurface");
        nvinfer_engine_bind_surface(self->engine, surf, 0);
    }

    if (!nvinfer_engine_ready(self->engine)) {
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
        return GST_FLOW_OK;
    }

    if ((!surf || surf->memType != NVBUF_MEM_CUDA_DEVICE) && self->have_vinfo &&
        gst_video_frame_map(&vf, &self->vinfo, buf, GST_MAP_READ)) {
        mapped = TRUE;
        host_mapped = TRUE;
    }
    if (!mapped && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE)
        mapped = TRUE;
    if (!mapped) {
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
        return GST_FLOW_OK;
    }

    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        GstVideoFrame *vfptr = host_mapped ? &vf : NULL;
        if (!fm)
            continue;
        if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
            if (!surf->surfaceList || fm->batch_id >= surf->numFilled ||
                fm->batch_id >= surf->batchSize) {
                flow = GST_FLOW_ERROR;
                break;
            }
            nvinfer_engine_bind_surface(self->engine, surf, fm->batch_id);
        }
        if (self->cfg.process_mode == PROCESS_MODEL_OBJECTS) {
            for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
                NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
                if (!obj)
                    continue;
                if (!nvinfer_cfg_select_object(&self->cfg, obj->unique_component_id, obj->class_id,
                                               obj->rect_params.width, obj->rect_params.height))
                    continue;
                if (!nvinfer_engine_infer_object(self->engine, vfptr, fm, batch, obj))
                    flow = GST_FLOW_ERROR;
            }
        }
        else {
            if (!nvinfer_engine_infer_frame(self->engine, vfptr, fm, batch))
                flow = GST_FLOW_ERROR;
        }
    }
    if (host_mapped)
        gst_video_frame_unmap(&vf);
    nvinfer_engine_bind_surface(self->engine, NULL, 0);
    return flow;
}

/* REST /api/v1/infer/set-interval (#381): DS gst_nvinfer_sink_event sets the
 * element interval from GST_NVEVENT_INFER_INTERVAL_UPDATE, whatever stream
 * sent it. Serialized, so this runs between buffers on the streaming thread. */
static gboolean gst_nvinfer_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvInfer *self = GST_NVINFER(trans);

    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_INFER_INTERVAL_UPDATE) {
        gchar *stream_id = NULL;
        guint interval = self->cfg.interval;

        gst_nvevent_parse_infer_interval_update(event, &stream_id, &interval);
        GST_INFO_OBJECT(self, "infer-interval-update stream %s: interval %u -> %u",
                        stream_id ? stream_id : "?", self->cfg.interval, interval);
        self->cfg.interval = interval;
        if (self->skip_left > interval)
            self->skip_left = interval;
        g_free(stream_id);
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nvinfer_parent_class)->sink_event(trans, event);
}

static void gst_nvinfer_finalize(GObject *obj)
{
    GstNvInfer *self = GST_NVINFER(obj);
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    nvinfer_cfg_clear(&self->cfg);
    g_free(self->config_path);
    g_free(self->operate_on_class_ids);
    g_free(self->filter_out_class_ids);
    g_free(self->model_engine);
    g_free(self->dynamic_properties);
    G_OBJECT_CLASS(gst_nvinfer_parent_class)->finalize(obj);
}

static void gst_nvinfer_class_init(GstNvInferClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvinfer_debug, "nvinfer", 0, "nvinfer (MIGraphX)");

    gobject_class->set_property = gst_nvinfer_set_property;
    gobject_class->get_property = gst_nvinfer_get_property;
    gobject_class->finalize = gst_nvinfer_finalize;

    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID", "Unique ID for the element", 0, G_MAXUINT,
                          DEFAULT_UNIQUE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_MODE,
        g_param_spec_enum("process-mode", "Process Mode", "Infer processing mode",
                          gst_nvinfer_process_mode_get_type(), DEFAULT_PROCESS_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE_PATH,
        g_param_spec_string("config-file-path", "Config File Path",
                            "Path to the configuration file for this instance of nvinfer", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_BATCH_SIZE,
                                    g_param_spec_uint("batch-size", "Batch Size",
                                                      "Maximum batch size for inference", 1,
                                                      NVDSINFER_MAX_BATCH_SIZE, DEFAULT_BATCH_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("interval", "Interval",
                          "Specifies number of consecutive batches to be skipped for inference", 0,
                          G_MAXINT, DEFAULT_INTERVAL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_GIE_ID,
        g_param_spec_int("infer-on-gie-id", "Infer on Gie ID",
                         "Infer on metadata generated by GIE with this unique ID", -1, G_MAXINT,
                         DEFAULT_OPERATE_ON_GIE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_CLASS_IDS,
        g_param_spec_string("infer-on-class-ids", "Operate on Class ids",
                            "Operate on objects with specified class ids", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FILTER_OUT_CLASS_IDS,
        g_param_spec_string("filter-out-class-ids", "Ignore metadata for class ids",
                            "Ignore metadata for objects of specified class ids", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MODEL_ENGINEFILE,
        g_param_spec_string("model-engine-file", "Model Engine File",
                            "Absolute path to the serialized engine / ONNX / .mxr", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT,
                          DEFAULT_GPU_DEVICE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_WRITE_TO_FILE,
        g_param_spec_boolean("raw-output-file-write", "Raw Output File Write",
                             "Write raw inference output to file", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK,
        g_param_spec_pointer("raw-output-generated-callback", "Raw Output Generated Callback",
                             "Pointer to the raw output generated callback function",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK_USERDATA,
        g_param_spec_pointer("raw-output-generated-userdata", "Raw Output Generated UserData",
                             "Pointer to the userdata for the raw output callback",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_TENSOR_META,
        g_param_spec_boolean("output-tensor-meta", "Output Tensor Meta",
                             "Attach inference tensor outputs as buffer metadata", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_INSTANCE_MASK,
        g_param_spec_boolean("output-instance-mask", "Output Instance Mask",
                             "Instance mask expected in network output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INPUT_TENSOR_META,
        g_param_spec_boolean("input-tensor-meta", "Input Tensor Meta",
                             "Use preprocessed input tensors attached as metadata", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CLIP_OBJECT_OUTSIDE_ROI,
        g_param_spec_boolean("clip-object-outside-roi", "Clip Object Outside Roi",
                             "Clip the object bounding-box which lies outside the roi", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CROP_OBJECTS_TO_ROI_BOUNDARY,
        g_param_spec_boolean("crop-objects-to-roi-boundary", "Crop Object to Roi Boundary",
                             "Clip the object bounding-box which lies outside the roi boundary",
                             FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_STRONGLY_TYPED,
        g_param_spec_boolean("strongly-typed", "Strongly Typed",
                             "Accepted TensorRT flag; no-op on MIGraphX", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DYNAMIC_PROPERTIES,
        g_param_spec_string("dynamic-properties", "Dynamic Properties",
                            "Accepted TensorRT/trtexec key=value pairs; no-op on MIGraphX", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(gstelement_class, "NvInfer plugin", "Filter/Video",
                                          "DeepStream-compatible nvinfer (MIGraphX backend)",
                                          "mainstream contributors");

    bt->start = gst_nvinfer_start;
    bt->stop = gst_nvinfer_stop;
    bt->set_caps = gst_nvinfer_set_caps;
    bt->transform_ip = gst_nvinfer_transform_ip;
    bt->sink_event = gst_nvinfer_sink_event;
}

static void gst_nvinfer_init(GstNvInfer *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    nvinfer_cfg_init(&self->cfg);
    self->config_path = g_strdup("");
    self->operate_on_class_ids = g_strdup("");
    self->filter_out_class_ids = g_strdup("");
    self->model_engine = g_strdup("");
    self->dynamic_properties = g_strdup("");
    self->operate_on_gie_id = DEFAULT_OPERATE_ON_GIE_ID;
    self->clip_outside_roi = TRUE;
}

gboolean gst_nvinfer_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvinfer", GST_RANK_PRIMARY, GST_TYPE_NVINFER);
}
