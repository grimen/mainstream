/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable postprocessing of NvDsInferTensorMeta. All decisions use the
 * documented host/device tensor pointers and public DeepStream metadata.
 */
#include "postprocess_parse.h"

#include "nvinfer_cluster.h"

#include <dlfcn.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

static constexpr size_t kMaxTensorElements = 16u * 1024u * 1024u;

static size_t layer_elements(const NvDsInferLayerInfo *layer)
{
    if (!layer || layer->inferDims.numDims == 0 || layer->inferDims.numDims > NVDSINFER_MAX_DIMS)
        return 0;
    size_t count = 1;
    for (guint i = 0; i < layer->inferDims.numDims; i++) {
        guint dim = layer->inferDims.d[i];
        if (!dim || count > kMaxTensorElements / dim)
            return 0;
        count *= dim;
    }
    if (layer->inferDims.numElements && layer->inferDims.numElements != count)
        return 0;
    return count;
}

static gboolean hip_copy_to_host(void *host, const void *device, size_t bytes, int device_id)
{
    static void *library = nullptr;
    static int (*copy)(void *, const void *, size_t, int) = nullptr;
    static int (*get_device)(int *) = nullptr;
    static int (*set_device)(int) = nullptr;
    static gsize initialized = 0;
    if (g_once_init_enter(&initialized)) {
        library = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!library)
            library = dlopen("/opt/rocm/lib/libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (library) {
            copy = reinterpret_cast<int (*)(void *, const void *, size_t, int)>(
                dlsym(library, "hipMemcpy"));
            get_device = reinterpret_cast<int (*)(int *)>(dlsym(library, "hipGetDevice"));
            set_device = reinterpret_cast<int (*)(int)>(dlsym(library, "hipSetDevice"));
        }
        g_once_init_leave(&initialized, 1);
    }
    if (!copy)
        return FALSE;
    int previous = -1;
    if (device_id >= 0 && get_device && set_device && get_device(&previous) == 0 &&
        previous != device_id && set_device(device_id) != 0)
        return FALSE;
    /* HIP memcpy kind 2 is DeviceToHost. */
    gboolean ok = copy(host, device, bytes, 2) == 0;
    if (previous >= 0 && previous != device_id && set_device)
        set_device(previous);
    return ok;
}

static size_t element_size(NvDsInferDataType type)
{
    switch (type) {
        case FLOAT:
        case INT32:
            return 4;
        case HALF:
            return 2;
        case INT8:
        case UINT8:
            return 1;
        case INT64:
            return 8;
        default:
            return 0;
    }
}

static float half_to_float(uint16_t bits)
{
    float sign = bits & 0x8000u ? -1.f : 1.f;
    guint exponent = (bits >> 10) & 31u;
    guint mantissa = bits & 1023u;
    if (exponent == 0)
        return sign * std::ldexp((float)mantissa, -24);
    if (exponent == 31)
        return mantissa ? std::numeric_limits<float>::quiet_NaN()
                        : sign * std::numeric_limits<float>::infinity();
    return sign * std::ldexp(1.f + (float)mantissa / 1024.f, (int)exponent - 15);
}

static const float *layer_floats(NvDsInferTensorMeta *tensor, guint index,
                                 std::vector<unsigned char> *device_copy,
                                 std::vector<float> *converted, size_t *count)
{
    if (!tensor || index >= tensor->num_output_layers || !tensor->output_layers_info)
        return nullptr;
    NvDsInferLayerInfo *layer = &tensor->output_layers_info[index];
    size_t element_bytes = element_size(layer->dataType);
    if (!element_bytes)
        return nullptr;
    *count = layer_elements(layer);
    if (!*count)
        return nullptr;
    const void *source = nullptr;
    if (tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[index])
        source = tensor->out_buf_ptrs_host[index];
    else if (tensor->out_buf_ptrs_dev && tensor->out_buf_ptrs_dev[index]) {
        device_copy->resize(*count * element_bytes);
        if (!hip_copy_to_host(device_copy->data(), tensor->out_buf_ptrs_dev[index],
                              device_copy->size(), tensor->gpu_id))
            return nullptr;
        source = device_copy->data();
    }
    else
        source = layer->buffer; /* source-created host metadata fallback */
    if (!source)
        return nullptr;
    if (layer->dataType == FLOAT)
        return static_cast<const float *>(source);
    converted->resize(*count);
    const unsigned char *bytes = static_cast<const unsigned char *>(source);
    for (size_t i = 0; i < *count; i++) {
        const unsigned char *item = bytes + i * element_bytes;
        switch (layer->dataType) {
            case HALF: {
                uint16_t value;
                memcpy(&value, item, sizeof value);
                (*converted)[i] = half_to_float(value);
                break;
            }
            case INT8:
                (*converted)[i] = (float)*(const int8_t *)item;
                break;
            case UINT8:
                (*converted)[i] = (float)*item;
                break;
            case INT32: {
                int32_t value;
                memcpy(&value, item, sizeof value);
                (*converted)[i] = (float)value;
                break;
            }
            case INT64: {
                int64_t value;
                memcpy(&value, item, sizeof value);
                (*converted)[i] = (float)value;
                break;
            }
            default:
                return nullptr;
        }
    }
    return converted->data();
}

static gboolean layer_matches(const NvDsInferLayerInfo *layer, const std::string &name)
{
    return name.empty() || (layer->layerName && name == layer->layerName);
}

static const float *selected_layer(NvDsInferTensorMeta *tensor, const std::string &name,
                                   NvDsInferLayerInfo **layer,
                                   std::vector<unsigned char> *device_copy,
                                   std::vector<float> *converted, size_t *count)
{
    if (!tensor || !tensor->output_layers_info)
        return nullptr;
    for (guint i = 0; i < tensor->num_output_layers; i++) {
        NvDsInferLayerInfo *candidate = &tensor->output_layers_info[i];
        if (!layer_matches(candidate, name))
            continue;
        const float *data = layer_floats(tensor, i, device_copy, converted, count);
        if (data) {
            *layer = candidate;
            return data;
        }
    }
    return nullptr;
}

static void attach_object(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *parent,
                          const NvDsPostprocessCfg *cfg, const NvDsInferObjectDetectionInfo &det)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return;
    obj->unique_component_id = (gint)cfg->unique_id;
    obj->class_id = (gint)det.classId;
    obj->confidence = det.detectionConfidence;
    obj->rect_params.left = det.left;
    obj->rect_params.top = det.top;
    obj->rect_params.width = det.width;
    obj->rect_params.height = det.height;
    obj->detector_bbox_info.org_bbox_coords.left = det.left;
    obj->detector_bbox_info.org_bbox_coords.top = det.top;
    obj->detector_bbox_info.org_bbox_coords.width = det.width;
    obj->detector_bbox_info.org_bbox_coords.height = det.height;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.green = 1;
    obj->rect_params.border_color.alpha = 1;
    if (det.classId < cfg->labels.size() && !cfg->labels[det.classId].empty())
        g_strlcpy(obj->obj_label, cfg->labels[det.classId].c_str(), MAX_LABEL_SIZE);
    else
        g_snprintf(obj->obj_label, MAX_LABEL_SIZE, "%u", det.classId);
    obj->text_params.display_text = g_strdup(obj->obj_label);
    obj->text_params.x_offset = (guint)det.left;
    obj->text_params.y_offset = (guint)(det.top > 12 ? det.top - 12 : 0);
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 10;
    obj->text_params.font_params.font_color.red = 1;
    obj->text_params.font_params.font_color.green = 1;
    obj->text_params.font_params.font_color.blue = 1;
    obj->text_params.font_params.font_color.alpha = 1;
    nvds_add_obj_meta_to_frame(frame, obj, parent);
}

static float threshold_for(const NvDsPostprocessCfg *cfg, int cls)
{
    auto found = cfg->class_attrs.find(cls);
    if (found != cfg->class_attrs.end() && found->second.has_threshold)
        return found->second.threshold;
    return cfg->pre_cluster_threshold;
}

static gboolean valid_detection(const NvDsPostprocessCfg *cfg, const float *d)
{
    for (int i = 0; i < 6; i++)
        if (!std::isfinite(d[i]))
            return FALSE;
    int cls = (int)d[5];
    if (d[5] != (float)cls || cls < 0 || (cfg->num_classes > 0 && cls >= cfg->num_classes) ||
        d[2] <= 0.f || d[3] <= 0.f || d[4] < threshold_for(cfg, cls))
        return FALSE;
    return TRUE;
}

static int parse_detector(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *parent,
                          NvDsInferLayerInfo *layer, const float *data, size_t count,
                          const NvDsPostprocessCfg *cfg)
{
    const NvDsInferDims &dims = layer->inferDims;
    guint n = 0;
    gboolean transposed = FALSE;
    if (dims.numDims == 1 && dims.d[0] == 6)
        n = 1;
    else if (dims.numDims == 2 && dims.d[1] == 6)
        n = dims.d[0];
    else if (dims.numDims == 3 && dims.d[0] == 1 && dims.d[2] == 6)
        n = dims.d[1];
    else if (dims.numDims == 3 && dims.d[0] == 1 && dims.d[1] == 6) {
        n = dims.d[2];
        transposed = TRUE;
    }
    if (!n || count != (size_t)n * 6)
        return 0;
    std::vector<NvDsInferObjectDetectionInfo> detections;
    detections.reserve(n);
    for (guint i = 0; i < n; i++) {
        float d[6];
        for (int c = 0; c < 6; c++)
            d[c] = transposed ? data[(size_t)c * n + i] : data[(size_t)i * 6 + c];
        if (!valid_detection(cfg, d))
            continue;
        NvDsInferObjectDetectionInfo det = {};
        det.classId = (guint)d[5];
        det.left = d[0];
        det.top = d[1];
        det.width = d[2];
        det.height = d[3];
        det.detectionConfidence = d[4];
        detections.push_back(det);
    }
    if (detections.empty())
        return 0;
    NvInferCfg clustering = {};
    clustering.cluster_mode = (guint)cfg->cluster_mode;
    clustering.nms_iou = cfg->nms_iou_threshold;
    clustering.topk = cfg->topk;
    clustering.eps = cfg->eps;
    clustering.group_threshold = cfg->min_boxes;
    clustering.dbscan_min_score = cfg->dbscan_min_score;
    for (const auto &entry : cfg->class_attrs) {
        if (entry.first >= NVINFER_CFG_MAX_CLASS_IDS)
            continue;
        NvInferClassAttrs &attrs = clustering.class_attrs[entry.first];
        if (entry.second.has_nms_iou) {
            attrs.mask |= NVINFER_CLASS_NMS_IOU;
            attrs.nms_iou = entry.second.nms_iou;
        }
        if (entry.second.has_topk) {
            attrs.mask |= NVINFER_CLASS_TOPK;
            attrs.topk = entry.second.topk;
        }
        if (entry.second.has_eps) {
            attrs.mask |= NVINFER_CLASS_EPS;
            attrs.eps = entry.second.eps;
        }
        if (entry.second.has_min_boxes) {
            attrs.mask |= NVINFER_CLASS_GROUP_THRESHOLD;
            attrs.group_threshold = entry.second.min_boxes;
        }
        if (entry.second.has_dbscan_score) {
            attrs.mask |= NVINFER_CLASS_DBSCAN_SCORE;
            attrs.dbscan_min_score = entry.second.dbscan_score;
        }
    }
    int kept = nvinfer_cluster_objects(&clustering, detections.data(), (int)detections.size());
    for (int i = 0; i < kept; i++)
        attach_object(batch, frame, parent, cfg, detections[i]);
    if (kept)
        frame->bInferDone = TRUE;
    return kept;
}

/* The public config_detector.yml pairs coverage and bounding-box grids from
 * the sample ResNet detector. Decode them into the same packed detector
 * contract, then use the shared cluster and metadata path above. */
static int parse_resnet_pair(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *parent,
                             const NvDsRoiMeta *roi, NvDsInferTensorMeta *tensor,
                             const NvDsPostprocessCfg *cfg)
{
    NvDsInferLayerInfo *cov_layer = nullptr, *box_layer = nullptr;
    std::vector<unsigned char> cov_device, box_device;
    std::vector<float> cov_converted, box_converted;
    size_t cov_count = 0, box_count = 0;
    const float *cov = selected_layer(tensor, cfg->output_blobs[0], &cov_layer, &cov_device,
                                      &cov_converted, &cov_count);
    const float *box = selected_layer(tensor, cfg->output_blobs[1], &box_layer, &box_device,
                                      &box_converted, &box_count);
    if (!cov || !box || !cov_layer || !box_layer || !tensor->network_info.width ||
        !tensor->network_info.height)
        return 0;
    const NvDsInferDims &cd = cov_layer->inferDims;
    const NvDsInferDims &bd = box_layer->inferDims;
    guint co = cd.numDims == 4 && cd.d[0] == 1 ? 1 : 0;
    guint bo = bd.numDims == 4 && bd.d[0] == 1 ? 1 : 0;
    if ((cd.numDims != 3 && !(cd.numDims == 4 && co == 1)) ||
        (bd.numDims != 3 && !(bd.numDims == 4 && bo == 1)))
        return 0;
    guint classes = cd.d[co], height = cd.d[co + 1], width = cd.d[co + 2];
    if (!classes || !height || !width || bd.d[bo] < classes * 4 || bd.d[bo + 1] != height ||
        bd.d[bo + 2] != width || cov_count != (size_t)classes * height * width ||
        box_count != (size_t)bd.d[bo] * height * width)
        return 0;
    guint used_classes =
        cfg->num_classes > 0 ? std::min(classes, (guint)cfg->num_classes) : classes;
    size_t grid_size = (size_t)width * height;
    guint stride_x = (tensor->network_info.width + width - 1) / width;
    guint stride_y = (tensor->network_info.height + height - 1) / height;
    float roi_width = roi      ? roi->roi.width
                      : parent ? parent->rect_params.width
                               : (float)frame->source_frame_width;
    float roi_height = roi      ? roi->roi.height
                       : parent ? parent->rect_params.height
                                : (float)frame->source_frame_height;
    float offset_x = roi ? roi->roi.left : parent ? parent->rect_params.left : 0.f;
    float offset_y = roi ? roi->roi.top : parent ? parent->rect_params.top : 0.f;
    if (roi_width <= 0.f || roi_height <= 0.f)
        return 0;
    float ratio_x = (float)tensor->network_info.width / roi_width;
    float ratio_y = (float)tensor->network_info.height / roi_height;
    float padding_x = 0.f, padding_y = 0.f;
    if (tensor->maintain_aspect_ratio) {
        ratio_x = ratio_y = std::min(ratio_x, ratio_y);
        if (tensor->symmetric_padding) {
            padding_x = ((float)tensor->network_info.width - ratio_x * roi_width) * .5f;
            padding_y = ((float)tensor->network_info.height - ratio_y * roi_height) * .5f;
        }
    }
    if (roi && roi->scale_ratio_x > 0.0 && roi->scale_ratio_y > 0.0) {
        ratio_x = (float)roi->scale_ratio_x;
        ratio_y = (float)roi->scale_ratio_y;
        padding_x = (float)roi->offset_left;
        padding_y = (float)roi->offset_top;
    }
    float roi_right = offset_x + roi_width;
    float roi_bottom = offset_y + roi_height;
    if (frame->source_frame_width)
        roi_right = std::min(roi_right, (float)frame->source_frame_width);
    if (frame->source_frame_height)
        roi_bottom = std::min(roi_bottom, (float)frame->source_frame_height);
    float roi_left = std::max(0.f, offset_x);
    float roi_top = std::max(0.f, offset_y);
    std::vector<float> packed;
    for (guint cls = 0; cls < used_classes; cls++) {
        const float *corners = box + (size_t)cls * 4 * grid_size;
        for (guint y = 0; y < height; y++) {
            for (guint x = 0; x < width; x++) {
                size_t index = (size_t)y * width + x;
                float confidence = cov[(size_t)cls * grid_size + index];
                if (!std::isfinite(confidence) || confidence < threshold_for(cfg, (int)cls))
                    continue;
                float center_x = ((float)x * stride_x + .5f) / 35.f;
                float center_y = ((float)y * stride_y + .5f) / 35.f;
                float x1 = (corners[index] - center_x) * -35.f;
                float y1 = (corners[grid_size + index] - center_y) * -35.f;
                float x2 = (corners[2 * grid_size + index] + center_x) * 35.f;
                float y2 = (corners[3 * grid_size + index] + center_y) * 35.f;
                if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) ||
                    !std::isfinite(y2))
                    continue;
                x1 = std::max(0.f, std::min(x1, (float)tensor->network_info.width - 1));
                y1 = std::max(0.f, std::min(y1, (float)tensor->network_info.height - 1));
                x2 = std::max(0.f, std::min(x2, (float)tensor->network_info.width - 1));
                y2 = std::max(0.f, std::min(y2, (float)tensor->network_info.height - 1));
                if (x2 < x1 || y2 < y1)
                    continue;
                float left = std::max(roi_left, offset_x + (x1 - padding_x) / ratio_x);
                float top = std::max(roi_top, offset_y + (y1 - padding_y) / ratio_y);
                float right = std::min(roi_right, offset_x + (x2 + 1.f - padding_x) / ratio_x);
                float bottom = std::min(roi_bottom, offset_y + (y2 + 1.f - padding_y) / ratio_y);
                if (right <= left || bottom <= top)
                    continue;
                packed.insert(packed.end(),
                              {left, top, right - left, bottom - top, confidence, (float)cls});
            }
        }
    }
    if (packed.empty())
        return 0;
    NvDsInferLayerInfo decoded = {};
    decoded.inferDims.numDims = 2;
    decoded.inferDims.d[0] = (guint)(packed.size() / 6);
    decoded.inferDims.d[1] = 6;
    decoded.inferDims.numElements = (guint)packed.size();
    return parse_detector(batch, frame, parent, &decoded, packed.data(), packed.size(), cfg);
}

struct ClassificationAttribute {
    guint output_index;
    guint class_id;
    guint num_classes;
    float confidence;
    std::string label;
};

static int parse_classifier(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *target,
                            NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg)
{
    if ((!target && cfg->process_mode != 1) || !tensor->output_layers_info)
        return 0;
    if (target && !cfg->operate_on_class_ids.empty() &&
        std::find(cfg->operate_on_class_ids.begin(), cfg->operate_on_class_ids.end(),
                  target->class_id) == cfg->operate_on_class_ids.end())
        return 0;

    std::vector<ClassificationAttribute> attributes;
    size_t outputs =
        cfg->output_blobs.empty() ? tensor->num_output_layers : cfg->output_blobs.size();
    for (size_t output = 0; output < outputs; output++) {
        NvDsInferLayerInfo *layer = nullptr;
        std::vector<unsigned char> device_copy;
        std::vector<float> converted;
        size_t count = 0;
        const float *data = nullptr;
        if (cfg->output_blobs.empty()) {
            layer = &tensor->output_layers_info[output];
            data = layer_floats(tensor, (guint)output, &device_copy, &converted, &count);
        }
        else {
            data = selected_layer(tensor, cfg->output_blobs[output], &layer, &device_copy,
                                  &converted, &count);
        }
        if (!data || !layer || !count || count > G_MAXUINT)
            continue;
        guint best = 0;
        float score = -std::numeric_limits<float>::infinity();
        gboolean valid = TRUE;
        for (size_t i = 0; i < count; i++) {
            if (!std::isfinite(data[i])) {
                valid = FALSE;
                break;
            }
            if (data[i] > score) {
                score = data[i];
                best = (guint)i;
            }
        }
        if (!valid || score <= cfg->classifier_threshold)
            continue;
        ClassificationAttribute attr = {(guint)output, best, (guint)count, score, ""};
        if (output < cfg->label_rows.size() && best < cfg->label_rows[output].size())
            attr.label = cfg->label_rows[output][best];
        if (attr.label.empty())
            attr.label = std::to_string(best);
        attributes.push_back(std::move(attr));
    }
    if (attributes.empty())
        return 0;
    gboolean created_fullframe = FALSE;
    if (!target) {
        target = nvds_acquire_obj_meta_from_pool(batch);
        if (!target)
            return 0;
        created_fullframe = TRUE;
        target->class_id = -1;
        target->object_id = UNTRACKED_OBJECT_ID;
        target->rect_params.width = frame->source_frame_width;
        target->rect_params.height = frame->source_frame_height;
        target->rect_params.border_width = 6;
        target->rect_params.border_color.red = 1.f;
        target->rect_params.border_color.alpha = 1.f;
        target->text_params.x_offset = 10;
        target->text_params.y_offset = 12;
        target->text_params.font_params.font_name = (char *)"Serif";
        target->text_params.font_params.font_size = 12;
        target->text_params.font_params.font_color.red = 1.f;
        target->text_params.font_params.font_color.green = 1.f;
        target->text_params.font_params.font_color.blue = 1.f;
        target->text_params.font_params.font_color.alpha = 1.f;
        nvds_add_obj_meta_to_frame(frame, target, nullptr);
    }
    NvDsClassifierMeta *classifier = nvds_acquire_classifier_meta_from_pool(batch);
    if (!classifier) {
        if (created_fullframe)
            nvds_remove_obj_meta_from_frame(frame, target);
        return 0;
    }
    classifier->unique_component_id = (gint)cfg->unique_id;
    if (!cfg->classifier_type.empty())
        classifier->classifier_type = g_intern_string(cfg->classifier_type.c_str());
    nvds_add_classifier_meta_to_object(target, classifier);

    std::string display;
    for (const ClassificationAttribute &attr : attributes) {
        NvDsLabelInfo *label = nvds_acquire_label_info_meta_from_pool(batch);
        if (!label)
            continue;
        label->label_id = attr.output_index;
        label->num_classes = attr.num_classes;
        label->result_class_id = attr.class_id;
        label->result_prob = attr.confidence;
        g_strlcpy(label->result_label, attr.label.c_str(), MAX_LABEL_SIZE);
        nvds_add_label_info_meta_to_classifier(classifier, label);
        if (!display.empty())
            display += " ";
        display += attr.label;
    }
    if (!classifier->num_labels) {
        nvds_remove_classifier_meta_from_obj(target, classifier);
        if (created_fullframe)
            nvds_remove_obj_meta_from_frame(frame, target);
        return 0;
    }
    gchar *existing = target->text_params.display_text;
    target->text_params.display_text =
        existing ? g_strconcat(existing, " ", display.c_str(), NULL) : g_strdup(display.c_str());
    g_free(existing);
    frame->bInferDone = TRUE;
    return (int)classifier->num_labels;
}

static void segmentation_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = static_cast<NvDsUserMeta *>(data);
    if (!user || !user->user_meta_data)
        return;
    NvDsInferSegmentationMeta *seg = static_cast<NvDsInferSegmentationMeta *>(user->user_meta_data);
    g_free(seg->class_map);
    g_free(seg->class_probabilities_map);
    g_free(seg);
    user->user_meta_data = nullptr;
}

static gpointer segmentation_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = static_cast<NvDsUserMeta *>(data);
    if (!user || !user->user_meta_data)
        return nullptr;
    NvDsInferSegmentationMeta *src = static_cast<NvDsInferSegmentationMeta *>(user->user_meta_data);
    size_t pixels = (size_t)src->width * src->height;
    NvDsInferSegmentationMeta *dst = g_new0(NvDsInferSegmentationMeta, 1);
    *dst = *src;
    dst->class_map = static_cast<gint *>(g_memdup2(src->class_map, pixels * sizeof(gint)));
    dst->class_probabilities_map = static_cast<gfloat *>(
        g_memdup2(src->class_probabilities_map, pixels * src->classes * sizeof(gfloat)));
    dst->priv_data = nullptr;
    return dst;
}

static int parse_segmentation(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *target,
                              NvDsInferLayerInfo *layer, const float *data, size_t count,
                              const NvDsPostprocessCfg *cfg)
{
    const NvDsInferDims &dims = layer->inferDims;
    guint offset = 0;
    if (dims.numDims == 4 && dims.d[0] == 1)
        offset = 1;
    else if (dims.numDims != 3)
        return 0;
    if (!dims.d[offset] || !dims.d[offset + 1] || !dims.d[offset + 2] ||
        count != (size_t)dims.d[offset] * dims.d[offset + 1] * dims.d[offset + 2])
        return 0;
    gboolean nhwc = cfg->segmentation_output_order == 1;
    guint classes = dims.d[offset + (nhwc ? 2 : 0)];
    guint height = dims.d[offset + (nhwc ? 0 : 1)];
    guint width = dims.d[offset + (nhwc ? 1 : 2)];
    size_t pixels = (size_t)height * width;
    NvDsInferSegmentationMeta *seg = g_new0(NvDsInferSegmentationMeta, 1);
    seg->classes = classes;
    seg->height = height;
    seg->width = width;
    seg->unique_id = (gint)cfg->unique_id;
    seg->class_map = g_new(gint, pixels);
    seg->class_probabilities_map = g_new(gfloat, count);
    for (size_t p = 0; p < pixels; p++) {
        gint best = -1;
        float best_score = cfg->segmentation_threshold;
        for (guint c = 0; c < classes; c++) {
            float probability = data[nhwc ? p * classes + c : (size_t)c * pixels + p];
            seg->class_probabilities_map[(size_t)c * pixels + p] = probability;
            if (std::isfinite(probability) && probability > best_score) {
                best = (gint)c;
                best_score = probability;
            }
        }
        seg->class_map[p] = best;
    }
    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    if (!user) {
        g_free(seg->class_map);
        g_free(seg->class_probabilities_map);
        g_free(seg);
        return 0;
    }
    user->user_meta_data = seg;
    user->base_meta.meta_type = (NvDsMetaType)NVDSINFER_SEGMENTATION_META;
    user->base_meta.copy_func = segmentation_copy;
    user->base_meta.release_func = segmentation_release;
    if (target)
        nvds_add_user_meta_to_obj(target, user);
    else
        nvds_add_user_meta_to_frame(frame, user);
    frame->bInferDone = TRUE;
    return 1;
}

static int parse_tensor(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsObjectMeta *target,
                        const NvDsRoiMeta *roi, NvDsInferTensorMeta *tensor,
                        const NvDsPostprocessCfg *cfg)
{
    if (!batch || !frame || !tensor || !cfg || tensor->unique_id != cfg->unique_id)
        return 0;
    if (cfg->network_type == 1)
        return parse_classifier(batch, frame, target, tensor, cfg);
    if (cfg->network_type == 0 && cfg->output_blobs.size() >= 2 &&
        cfg->output_blobs[0] == "output_cov/Sigmoid" &&
        cfg->output_blobs[1] == "output_bbox/BiasAdd")
        return parse_resnet_pair(batch, frame, target, roi, tensor, cfg);
    NvDsInferLayerInfo *layer = nullptr;
    std::vector<unsigned char> device_copy;
    std::vector<float> converted;
    size_t count = 0;
    const float *data =
        selected_layer(tensor, cfg->output_blob, &layer, &device_copy, &converted, &count);
    if (!data || !layer)
        return 0;
    switch (cfg->network_type) {
        case 0:
            return parse_detector(batch, frame, target, layer, data, count, cfg);
        case 2:
            return parse_segmentation(batch, frame, target, layer, data, count, cfg);
        default:
            return 0;
    }
}

int nvdspostprocess_parse_tensor(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                 NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg)
{
    return parse_tensor(batch, frame, nullptr, nullptr, tensor, cfg);
}

int nvdspostprocess_parse_tensor_for_object(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                            NvDsObjectMeta *target, NvDsInferTensorMeta *tensor,
                                            const NvDsPostprocessCfg *cfg)
{
    return parse_tensor(batch, frame, target, nullptr, tensor, cfg);
}

int nvdspostprocess_parse_tensor_for_roi(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                         NvDsObjectMeta *target, NvDsRoiMeta *roi,
                                         NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg)
{
    return parse_tensor(batch, frame, target, roi, tensor, cfg);
}
