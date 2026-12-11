/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinferserver — clean-room GstBaseTransform matching DS 9.1
 * gst-nvinferserver element/property names.
 *
 * Config: YAML/pbtxt subset (infer_config, onnx, batch). Backend: ORT if
 * pkg-config finds it, else InferenceProvider MIGraphX (dlopen). Dummy
 * in-place attaches NvDsObjectMeta when no model. Not TensorRT.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvinferserver.h"

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"
#include "nvinferserver_engine.h"
#include "nvinferserver_ensemble.h"
#include "nvinferserver_yolo.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_UNIQUE_ID 0
#define DEFAULT_PROCESS_MODE 0
#define DEFAULT_BATCH_SIZE 0
#define DEFAULT_INTERVAL 0
#define DEFAULT_OPERATE_ON_GIE_ID -1
#define DEFAULT_INPUT_TENSOR_META FALSE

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
    PROP_BATCH_SIZE,
    PROP_INFER_ON_GIE_ID,
    PROP_OPERATE_ON_CLASS_IDS,
    PROP_INTERVAL,
    PROP_OUTPUT_CALLBACK,
    PROP_OUTPUT_CALLBACK_USERDATA,
    PROP_INPUT_TENSOR_META
};

struct _GstNvInferServer {
    GstBaseTransform parent;
    NvInferServerCfg cfg;
    NvInferServerEngine *engine;
    GstVideoInfo vinfo;
    gboolean have_vinfo;
    gchar *config_path;
    gchar *operate_on_class_ids;
    gpointer raw_cb;
    gpointer raw_cb_ud;
    gboolean input_tensor_meta;
    guint skip_left;
    gboolean dummy_warned;
};

G_DEFINE_TYPE(GstNvInferServer, gst_nvinferserver, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvinferserver_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvinferserver_debug);

static void class_ids_from_cfg(GstNvInferServer *self)
{
    GString *ids = g_string_new(NULL);
    for (guint i = 0; i < self->cfg.n_operate_on_class_ids; i++) {
        if (i)
            g_string_append_c(ids, ':');
        g_string_append_printf(ids, "%d", self->cfg.operate_on_class_ids[i]);
    }
    g_free(self->operate_on_class_ids);
    self->operate_on_class_ids = g_string_free(ids, FALSE);
}

static void reopen_engine(GstNvInferServer *self)
{
    nvinferserver_engine_close(self->engine);
    self->engine = NULL;
    if (GST_STATE(GST_ELEMENT(self)) < GST_STATE_READY)
        return;
    self->engine = nvinferserver_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(self,
                           "ORT/MIGraphX backend not ready; dummy NvDsObjectMeta passthrough");
        self->dummy_warned = TRUE;
    }
}

static void gst_nvinferserver_set_property(GObject *obj, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
    GstNvInferServer *self = GST_NVINFERSERVER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->cfg.unique_id = g_value_get_uint(value);
            break;
        case PROP_PROCESS_MODE:
            self->cfg.process_mode = g_value_get_uint(value);
            break;
        case PROP_CONFIG_FILE_PATH: {
            const gchar *p = g_value_get_string(value);
            g_free(self->config_path);
            self->config_path = g_strdup(p ? p : "");
            if (self->config_path && self->config_path[0]) {
                GError *err = NULL;
                if (!nvinferserver_cfg_parse(&self->cfg, self->config_path, &err)) {
                    GST_WARNING_OBJECT(self, "config parse failed: %s",
                                       err ? err->message : "unknown");
                    g_clear_error(&err);
                }
                else {
                    class_ids_from_cfg(self);
                    reopen_engine(self);
                }
            }
            break;
        }
        case PROP_BATCH_SIZE:
            self->cfg.batch_size = g_value_get_uint(value);
            break;
        case PROP_INFER_ON_GIE_ID:
            self->cfg.operate_on_gie_id = g_value_get_int(value);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_free(self->operate_on_class_ids);
            self->operate_on_class_ids = g_value_dup_string(value);
            nvinferserver_cfg_parse_class_ids(&self->cfg, self->operate_on_class_ids);
            break;
        case PROP_INTERVAL:
            self->cfg.interval = g_value_get_uint(value);
            break;
        case PROP_OUTPUT_CALLBACK:
            self->raw_cb = g_value_get_pointer(value);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            self->raw_cb_ud = g_value_get_pointer(value);
            break;
        case PROP_INPUT_TENSOR_META:
            self->input_tensor_meta = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvinferserver_get_property(GObject *obj, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
    GstNvInferServer *self = GST_NVINFERSERVER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->cfg.unique_id);
            break;
        case PROP_PROCESS_MODE:
            g_value_set_uint(value, self->cfg.process_mode);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, self->config_path ? self->config_path : "");
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->cfg.batch_size);
            break;
        case PROP_INFER_ON_GIE_ID:
            g_value_set_int(value, self->cfg.operate_on_gie_id);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_value_set_string(value, self->operate_on_class_ids ? self->operate_on_class_ids : "");
            break;
        case PROP_INTERVAL:
            g_value_set_uint(value, self->cfg.interval);
            break;
        case PROP_OUTPUT_CALLBACK:
            g_value_set_pointer(value, self->raw_cb);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            g_value_set_pointer(value, self->raw_cb_ud);
            break;
        case PROP_INPUT_TENSOR_META:
            g_value_set_boolean(value, self->input_tensor_meta);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvinferserver_start(GstBaseTransform *trans)
{
    GstNvInferServer *self = GST_NVINFERSERVER(trans);
    if (!self->engine)
        self->engine = nvinferserver_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(self, "dummy passthrough (no ORT/MIGraphX program)");
        self->dummy_warned = TRUE;
    }
    self->skip_left = 0;
    return TRUE;
}

static gboolean gst_nvinferserver_stop(GstBaseTransform *trans)
{
    GstNvInferServer *self = GST_NVINFERSERVER(trans);
    nvinferserver_engine_close(self->engine);
    self->engine = NULL;
    return TRUE;
}

static gboolean gst_nvinferserver_set_caps(GstBaseTransform *trans, GstCaps *incaps,
                                           GstCaps *outcaps)
{
    GstNvInferServer *self = GST_NVINFERSERVER(trans);
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
    return TRUE;
}

static NvDsBatchMeta *ensure_batch(GstBuffer *buf, gint w, gint h)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        return batch;
    batch = nvds_create_batch_meta(1); /* g_new0 */
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    if (!fm) {
        /* includes/nvdsmeta.h does not promise a frame meta: no batch meta. */
        nvds_destroy_batch_meta(batch);
        return NULL;
    }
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

static void attach_dummy_object(GstNvInferServer *self, NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                                int w, int h)
{
    NvDsObjectMeta *obj;
    float bw, bh; /* the caller skipped NULL frames; batch came from ensure_batch */
    if (self->cfg.process_mode == NVINFERSERVER_PROCESS_OBJECTS)
        return;
    obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return;
    obj->unique_component_id = (gint)self->cfg.unique_id;
    obj->class_id = 0;
    obj->confidence = 1.f;
    bw = w > 20 ? 32.f : (w > 0 ? (float)w * 0.5f : 16.f);
    bh = h > 20 ? 32.f : (h > 0 ? (float)h * 0.5f : 16.f);
    obj->rect_params.left = 10.f;
    obj->rect_params.top = 10.f;
    obj->rect_params.width = bw;
    obj->rect_params.height = bh;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.red = 0;
    obj->rect_params.border_color.green = 1;
    obj->rect_params.border_color.blue = 0;
    obj->rect_params.border_color.alpha = 1;
    g_strlcpy(obj->obj_label, "0", MAX_LABEL_SIZE);
    obj->text_params.display_text = g_strdup("0");
    obj->text_params.x_offset = 10;
    obj->text_params.y_offset = 0;
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 10;
    obj->text_params.font_params.font_color.red = 1;
    obj->text_params.font_params.font_color.green = 1;
    obj->text_params.font_params.font_color.blue = 1;
    obj->text_params.font_params.font_color.alpha = 1;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
}

static GstFlowReturn gst_nvinferserver_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvInferServer *self = GST_NVINFERSERVER(trans);
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    int w = 0, h = 0;
    gboolean mapped = FALSE;

    if (self->have_vinfo) {
        w = GST_VIDEO_INFO_WIDTH(&self->vinfo);
        h = GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    }
    batch = ensure_batch(buf, w, h);
    if (!batch)
        return GST_FLOW_OK; /* the frame passes without metadata */

    if (self->cfg.interval > 0) {
        if (self->skip_left > 0) {
            self->skip_left--;
            return GST_FLOW_OK;
        }
        self->skip_left = self->cfg.interval;
    }

    /* mainstream change: Primary_Detector and the Triton ensemble are
     * not the single-output engine and not the 32x32 dummy box. */
    if (nvinferserver_ensemble_handles(&self->cfg)) {
        if (!nvinferserver_ensemble_transform(&self->cfg, self->config_path, buf, batch, w, h)) {
            GST_ELEMENT_ERROR(trans, LIBRARY, FAILED, ("ensemble inference failed"), (NULL));
            return GST_FLOW_ERROR;
        }
        return GST_FLOW_OK;
    }

    /* mainstream change: yolov3-10_onnx uses the unmodified custom
     * processor. A single-output engine or the 32x32 dummy box is not it. */
    if (nvinferserver_yolo_handles(&self->cfg)) {
        if (!nvinferserver_yolo_transform(&self->cfg, self->config_path, buf, batch, w, h)) {
            GST_ELEMENT_ERROR(trans, LIBRARY, FAILED, ("yolo inference failed"), (NULL));
            return GST_FLOW_ERROR;
        }
        return GST_FLOW_OK;
    }

    if (self->have_vinfo && gst_video_frame_map(&vf, &self->vinfo, buf, GST_MAP_READ))
        mapped = TRUE;

    GstFlowReturn ret = GST_FLOW_OK;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        if (!fm)
            continue;
        if (nvinferserver_engine_ready(self->engine) && mapped) {
            if (!nvinferserver_engine_infer_frame(self->engine, &vf, fm, batch)) {
                /* DeepStream: LIBRARY FAILED, "inference failed with
                 * unique-id:%d", and the stream stops. */
                GST_ELEMENT_ERROR(trans, LIBRARY, FAILED,
                                  ("inference failed with unique-id:%u", self->cfg.unique_id),
                                  ("%s", nvinferserver_engine_error(self->engine)));
                ret = GST_FLOW_ERROR;
                break;
            }
        }
        else
            attach_dummy_object(self, fm, batch, w, h);
    }
    if (mapped)
        gst_video_frame_unmap(&vf);
    return ret;
}

static void gst_nvinferserver_finalize(GObject *obj)
{
    GstNvInferServer *self = GST_NVINFERSERVER(obj);
    nvinferserver_engine_close(self->engine);
    self->engine = NULL;
    nvinferserver_cfg_clear(&self->cfg);
    g_free(self->config_path);
    g_free(self->operate_on_class_ids);
    G_OBJECT_CLASS(gst_nvinferserver_parent_class)->finalize(obj);
}

static void gst_nvinferserver_class_init(GstNvInferServerClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvinferserver_debug, "nvinferserver", 0,
                            "nvinferserver (ORT/MIGraphX)");

    gobject_class->set_property = gst_nvinferserver_set_property;
    gobject_class->get_property = gst_nvinferserver_get_property;
    gobject_class->finalize = gst_nvinferserver_finalize;

    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID",
                          "Unique ID for the element. Can be used to identify output of the "
                          "element",
                          0, G_MAXUINT, DEFAULT_UNIQUE_ID,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_MODE,
        g_param_spec_uint("process-mode", "Process Mode",
                          "Inferserver processing mode, (0):None, (1)FullFrame, (2)ClipObject", 0,
                          2, DEFAULT_PROCESS_MODE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE_PATH,
        g_param_spec_string("config-file-path", "Config File Path",
                            "Path to the configuration file for this instance of nvinferserver", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_BATCH_SIZE,
        g_param_spec_uint("batch-size", "Batch Size", "Maximum batch size for inference", 0,
                          NVINFERSERVER_MAX_BATCH_SIZE, DEFAULT_BATCH_SIZE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INFER_ON_GIE_ID,
        g_param_spec_int("infer-on-gie-id", "Infer on Gie ID",
                         "Infer on metadata generated by GIE with this unique ID.\n"
                         "\t\t\tSet to -1 to infer on all metadata.",
                         -1, G_MAXINT, DEFAULT_OPERATE_ON_GIE_ID,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INPUT_TENSOR_META,
        g_param_spec_boolean("input-tensor-meta", "Input Tensor Meta",
                             "Use preprocessed input tensors attached as metadata instead of "
                             "preprocessing inside the plugin",
                             DEFAULT_INPUT_TENSOR_META,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_CLASS_IDS,
        g_param_spec_string("infer-on-class-ids", "Infer on Class ids",
                            "Operate on objects with specified class ids\n"
                            "\t\t\tUse string with values of class ids in ClassID (int) to set "
                            "the property.\n"
                            "\t\t\t e.g. 0:2:3",
                            "", G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("interval", "Interval",
                          "Specifies number of consecutive batches to be skipped for inference", 0,
                          G_MAXINT, DEFAULT_INTERVAL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK,
        g_param_spec_pointer("raw-output-generated-callback", "Raw Output Generated Callback",
                             "Pointer to the raw output generated callback function",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK_USERDATA,
        g_param_spec_pointer("raw-output-generated-userdata", "Raw Output Generated UserData",
                             "Pointer to the userdata to be supplied with raw output generated "
                             "callback",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(
        gstelement_class, "NvInferServer plugin", "Filter/Video",
        "DeepStream-compatible nvinferserver (ORT / MIGraphX, not TensorRT)",
        "mainstream contributors");

    bt->start = gst_nvinferserver_start;
    bt->stop = gst_nvinferserver_stop;
    bt->set_caps = gst_nvinferserver_set_caps;
    bt->transform_ip = gst_nvinferserver_transform_ip;
}

static void gst_nvinferserver_init(GstNvInferServer *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
    nvinferserver_cfg_init(&self->cfg);
    self->config_path = g_strdup("");
    self->operate_on_class_ids = g_strdup("");
}

gboolean gst_nvinferserver_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvinferserver", GST_RANK_PRIMARY, GST_TYPE_NVINFERSERVER);
}
