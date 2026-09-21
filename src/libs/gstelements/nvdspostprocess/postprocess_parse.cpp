/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * v1 CPU detector parse. Documented dummy layout: each detection is 6 floats
 * [left, top, width, height, confidence, class_id] packed as [N,6], [1,N,6]
 * or [1,6,N].
 */
#include "postprocess_parse.h"

#include <string.h>

#include <vector>

static const float *layer_floats(NvDsInferTensorMeta *tensor, guint i, NvDsInferLayerInfo **info)
{
    if (!tensor || i >= tensor->num_output_layers)
        return NULL;
    NvDsInferLayerInfo *li = &tensor->output_layers_info[i];
    if (info)
        *info = li;
    const float *p = (const float *)li->buffer;
    if (!p && tensor->out_buf_ptrs_host)
        p = (const float *)tensor->out_buf_ptrs_host[i];
    return p;
}

static int layer_match(const NvDsInferLayerInfo *li, const char *want)
{
    if (!want || !want[0])
        return 1;
    if (!li->layerName)
        return 1;
    return strcmp(li->layerName, want) == 0;
}

static void attach_obj(NvDsBatchMeta *batch, NvDsFrameMeta *frame, const NvDsPostprocessCfg *cfg,
                       int cls, float conf, float left, float top, float width, float height)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = (gint)cfg->unique_id;
    obj->class_id = cls;
    obj->confidence = conf;
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = width;
    obj->rect_params.height = height;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.red = 0;
    obj->rect_params.border_color.green = 1;
    obj->rect_params.border_color.blue = 0;
    obj->rect_params.border_color.alpha = 1;
    gchar buf[32];
    if ((guint)cls < cfg->labels.size() && !cfg->labels[cls].empty())
        g_strlcpy(obj->obj_label, cfg->labels[cls].c_str(), MAX_LABEL_SIZE);
    else {
        g_snprintf(buf, sizeof buf, "%d", cls);
        g_strlcpy(obj->obj_label, buf, MAX_LABEL_SIZE);
    }
    obj->text_params.display_text = g_strdup(obj->obj_label);
    obj->text_params.x_offset = (guint)left;
    obj->text_params.y_offset = (guint)(top > 12 ? top - 12 : 0);
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 10;
    obj->text_params.font_params.font_color.red = 1;
    obj->text_params.font_params.font_color.green = 1;
    obj->text_params.font_params.font_color.blue = 1;
    obj->text_params.font_params.font_color.alpha = 1;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
}

int nvdspostprocess_parse_tensor(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                 NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg)
{
    if (!batch || !frame || !tensor || !cfg)
        return 0;
    if (cfg->network_type != 0)
        return 0;
    int attached = 0;
    float thr = cfg->pre_cluster_threshold;
    for (guint i = 0; i < tensor->num_output_layers; i++) {
        NvDsInferLayerInfo *li = NULL;
        const float *p = layer_floats(tensor, i, &li);
        if (!p || !li)
            continue;
        if (!layer_match(li, cfg->output_blob.c_str()))
            continue;
        unsigned nd = li->inferDims.numDims;
        unsigned d0 = nd > 0 ? li->inferDims.d[0] : 1;
        unsigned d1 = nd > 1 ? li->inferDims.d[1] : 1;
        unsigned d2 = nd > 2 ? li->inferDims.d[2] : 1;
        /* [1,6] or [N,6] */
        if (nd <= 2 && (d1 == 6 || (nd == 1 && d0 == 6))) {
            unsigned n = (nd <= 1) ? 1 : d0;
            unsigned stride = 6;
            if (nd == 1 && d0 == 6)
                n = 1;
            for (unsigned k = 0; k < n; k++) {
                const float *det = p + k * stride;
                float conf = det[4];
                if (conf < thr)
                    continue;
                int cls = (int)det[5];
                attach_obj(batch, frame, cfg, cls, conf, det[0], det[1], det[2], det[3]);
                attached++;
            }
            break;
        }
        /* [1,N,6] */
        if (nd >= 3 && d2 == 6) {
            unsigned n = d1;
            for (unsigned k = 0; k < n; k++) {
                const float *det = p + k * 6;
                float conf = det[4];
                if (conf < thr)
                    continue;
                int cls = (int)det[5];
                attach_obj(batch, frame, cfg, cls, conf, det[0], det[1], det[2], det[3]);
                attached++;
            }
            break;
        }
        /* [1,6,N] */
        if (nd >= 3 && d1 == 6) {
            unsigned n = d2;
            for (unsigned k = 0; k < n; k++) {
                float det[6];
                for (int c = 0; c < 6; c++)
                    det[c] = p[c * n + k];
                if (det[4] < thr)
                    continue;
                attach_obj(batch, frame, cfg, (int)det[5], det[4], det[0], det[1], det[2], det[3]);
                attached++;
            }
            break;
        }
    }
    if (attached > 0)
        frame->bInferDone = TRUE;
    return attached;
}
