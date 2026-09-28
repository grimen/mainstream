// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Native C++ fixtures for the public analytics/preprocess metadata contracts.
#include "nvds_analytics_meta.h"
#include "nvdspreprocess_meta.h"
#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_opticalflow_meta.h"

#include <cstring>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

extern "C" void *pyds_suite_ssd_tensor();

extern "C" void *pyds_suite_analytics_obj()
{
    static NvDsAnalyticsObjInfo meta;
    meta.roiStatus = {"roi-a"};
    meta.lcStatus = {"line-a"};
    meta.dirStatus = "north";
    return &meta;
}

static NvDsInferTensorMeta *copy_ssd_tensor()
{
    const auto *source = static_cast<NvDsInferTensorMeta *>(pyds_suite_ssd_tensor());
    auto *copy = g_new0(NvDsInferTensorMeta, 1);
    *copy = *source;
    copy->output_layers_info = g_new0(NvDsInferLayerInfo, source->num_output_layers);
    copy->out_buf_ptrs_host = g_new0(void *, source->num_output_layers);
    for (unsigned i = 0; i < source->num_output_layers; ++i) {
        copy->output_layers_info[i] = source->output_layers_info[i];
        copy->output_layers_info[i].layerName = g_strdup(source->output_layers_info[i].layerName);
        const size_t bytes = (i == 3 ? 4 : 1) * sizeof(float);
        copy->out_buf_ptrs_host[i] = g_malloc(bytes);
        memcpy(copy->out_buf_ptrs_host[i], source->out_buf_ptrs_host[i], bytes);
        copy->output_layers_info[i].buffer = copy->out_buf_ptrs_host[i];
    }
    return copy;
}

static gpointer ssd_tensor_copy(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    return user && user->user_meta_data ? copy_ssd_tensor() : nullptr;
}

static void ssd_tensor_release(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    if (!user || !user->user_meta_data)
        return;
    auto *tensor = static_cast<NvDsInferTensorMeta *>(user->user_meta_data);
    for (unsigned i = 0; i < tensor->num_output_layers; ++i) {
        g_free(const_cast<char *>(tensor->output_layers_info[i].layerName));
        g_free(tensor->out_buf_ptrs_host[i]);
    }
    g_free(tensor->output_layers_info);
    g_free(tensor->out_buf_ptrs_host);
    g_free(tensor);
    user->user_meta_data = nullptr;
}

static NvDsInferSegmentationMeta *copy_segmentation()
{
    auto *meta = g_new0(NvDsInferSegmentationMeta, 1);
    meta->classes = 2;
    meta->width = 16;
    meta->height = 16;
    meta->unique_id = 1;
    meta->class_map = g_new0(gint, 256);
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
            meta->class_map[y * 16 + x] = x < 8 ? 0 : 1;
    return meta;
}

static gpointer segmentation_copy(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    return user && user->user_meta_data ? copy_segmentation() : nullptr;
}

static void segmentation_release(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    if (!user || !user->user_meta_data)
        return;
    auto *seg = static_cast<NvDsInferSegmentationMeta *>(user->user_meta_data);
    g_free(seg->class_map);
    g_free(seg);
    user->user_meta_data = nullptr;
}

extern "C" unsigned pyds_suite_attach_fixed_meta(GstBuffer *buffer, int kind)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch || (kind != 1 && kind != 2))
        return 0;
    unsigned count = 0;
    for (GList *item = batch->frame_meta_list; item; item = item->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(item->data);
        if (kind == 1) {
            // The pinned SSD callback loops forever on non-tensor user meta.
            for (GList *node = frame->frame_user_meta_list; node;) {
                GList *next = node->next;
                auto *existing = static_cast<NvDsUserMeta *>(node->data);
                if (existing && existing->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META)
                    nvds_remove_user_meta_from_frame(frame, existing);
                node = next;
            }
        }
        NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
        if (!user)
            continue;
        user->user_meta_data = kind == 1 ? static_cast<void *>(copy_ssd_tensor())
                                         : static_cast<void *>(copy_segmentation());
        user->base_meta.meta_type =
            kind == 1 ? NVDSINFER_TENSOR_OUTPUT_META : NVDSINFER_SEGMENTATION_META;
        user->base_meta.copy_func = kind == 1 ? ssd_tensor_copy : segmentation_copy;
        user->base_meta.release_func = kind == 1 ? ssd_tensor_release : segmentation_release;
        nvds_add_user_meta_to_frame(frame, user);
        ++count;
    }
    return count;
}

extern "C" unsigned pyds_suite_keep_flow_meta(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return 0;
    unsigned count = 0;
    for (GList *frame_node = batch->frame_meta_list; frame_node; frame_node = frame_node->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(frame_node->data);
        for (GList *node = frame->frame_user_meta_list; node;) {
            GList *next = node->next;
            auto *user = static_cast<NvDsUserMeta *>(node->data);
            if (user && user->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
                ++count;
            else if (user)
                nvds_remove_user_meta_from_frame(frame, user);
            node = next;
        }
    }
    return count;
}

struct CapturedFlow {
    unsigned rows;
    unsigned cols;
    unsigned long frame_num;
    std::vector<unsigned char> vectors;
};

static std::mutex flow_mutex;
static std::map<std::pair<unsigned, unsigned long>, CapturedFlow> flow_by_frame;

static NvDsOpticalFlowMeta *copy_captured_flow(const CapturedFlow &captured)
{
    auto *copy = g_new0(NvDsOpticalFlowMeta, 1);
    copy->rows = captured.rows;
    copy->cols = captured.cols;
    copy->mv_size = sizeof(NvOFFlowVector);
    copy->frame_num = captured.frame_num;
    copy->data = g_memdup2(captured.vectors.data(), captured.vectors.size());
    return copy;
}

static gpointer flow_user_copy(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    auto *flow = user ? static_cast<NvDsOpticalFlowMeta *>(user->user_meta_data) : nullptr;
    if (!flow || !flow->data)
        return nullptr;
    const size_t bytes = size_t(flow->rows) * flow->cols * sizeof(NvOFFlowVector);
    CapturedFlow captured{flow->rows, flow->cols, flow->frame_num, {}};
    const auto *begin = static_cast<const unsigned char *>(flow->data);
    captured.vectors.assign(begin, begin + bytes);
    return copy_captured_flow(captured);
}

static void flow_user_release(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    auto *flow = user ? static_cast<NvDsOpticalFlowMeta *>(user->user_meta_data) : nullptr;
    if (!flow)
        return;
    g_free(flow->data);
    g_free(flow);
    user->user_meta_data = nullptr;
}

static NvDsOpticalFlowMeta *find_buffer_flow(GstBuffer *buffer)
{
    gpointer state = nullptr;
    GstMeta *meta = nullptr;
    while ((meta = gst_buffer_iterate_meta(buffer, &state))) {
        if (!meta->info || meta->info->api != NVDS_META_API_TYPE)
            continue;
        auto *nvds = reinterpret_cast<NvDsMeta *>(meta);
        if (nvds->meta_type == NVDS_OPTICAL_FLOW_META)
            return static_cast<NvDsOpticalFlowMeta *>(nvds->meta_data);
    }
    return nullptr;
}

extern "C" unsigned pyds_suite_capture_flow_meta(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return 0;
    unsigned count = 0;
    for (GList *node = batch->frame_meta_list; node; node = node->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(node->data);
        NvDsOpticalFlowMeta *flow = nullptr;
        for (GList *user_node = frame->frame_user_meta_list; user_node;
             user_node = user_node->next) {
            auto *user = static_cast<NvDsUserMeta *>(user_node->data);
            if (user && user->base_meta.meta_type == NVDS_OPTICAL_FLOW_META) {
                flow = static_cast<NvDsOpticalFlowMeta *>(user->user_meta_data);
                break;
            }
        }
        if (!flow)
            flow = find_buffer_flow(buffer);
        if (!flow || !flow->data || flow->mv_size != sizeof(NvOFFlowVector) || !flow->rows ||
            !flow->cols || size_t(flow->rows) * flow->cols > 1000000)
            continue;
        const size_t bytes = size_t(flow->rows) * flow->cols * sizeof(NvOFFlowVector);
        const auto *begin = static_cast<const unsigned char *>(flow->data);
        CapturedFlow captured{flow->rows, flow->cols, flow->frame_num, {}};
        captured.vectors.assign(begin, begin + bytes);
        std::lock_guard<std::mutex> lock(flow_mutex);
        flow_by_frame[{frame->source_id, static_cast<unsigned long>(frame->frame_num)}] =
            std::move(captured);
        ++count;
    }
    return count;
}

extern "C" unsigned pyds_suite_restore_flow_meta(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return 0;
    unsigned count = pyds_suite_keep_flow_meta(buffer);
    if (count)
        return count;
    for (GList *node = batch->frame_meta_list; node; node = node->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(node->data);
        CapturedFlow captured;
        {
            std::lock_guard<std::mutex> lock(flow_mutex);
            auto it = flow_by_frame.find(
                {frame->source_id, static_cast<unsigned long>(frame->frame_num)});
            if (it == flow_by_frame.end())
                continue;
            captured = it->second;
        }
        NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
        if (!user)
            continue;
        user->user_meta_data = copy_captured_flow(captured);
        user->base_meta.meta_type = NVDS_OPTICAL_FLOW_META;
        user->base_meta.copy_func = flow_user_copy;
        user->base_meta.release_func = flow_user_release;
        nvds_add_user_meta_to_frame(frame, user);
        ++count;
    }
    return count;
}

extern "C" unsigned pyds_suite_link_preprocess_frames(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch || !batch->frame_meta_list)
        return 0;
    // The pinned preprocess sample has one input URI and reads each ROI's frame.
    auto *frame = static_cast<NvDsFrameMeta *>(batch->frame_meta_list->data);
    unsigned count = 0;
    for (GList *node = batch->batch_user_meta_list; node; node = node->next) {
        auto *user = static_cast<NvDsUserMeta *>(node->data);
        if (!user || user->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META ||
            !user->user_meta_data)
            continue;
        auto *preprocess = static_cast<GstNvDsPreProcessBatchMeta *>(user->user_meta_data);
        for (auto &roi : preprocess->roi_vector) {
            if (!roi.frame_meta) {
                roi.frame_meta = frame;
                ++count;
            }
        }
    }
    return count;
}

extern "C" unsigned pyds_suite_attach_unlinked_preprocess_meta(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return 0;
    static GstNvDsPreProcessBatchMeta preprocess{};
    preprocess.roi_vector.clear();
    NvDsRoiMeta roi{};
    roi.roi.left = 2.5f;
    roi.roi.top = 4.0f;
    roi.roi.width = 20.0f;
    roi.roi.height = 10.0f;
    preprocess.roi_vector.push_back(roi);
    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    if (!user)
        return 0;
    user->base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
    user->user_meta_data = &preprocess;
    nvds_add_user_meta_to_batch(batch, user);
    return 1;
}

extern "C" unsigned pyds_suite_attach_image_object(GstBuffer *buffer)
{
    NvDsBatchMeta *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return 0;
    unsigned count = 0;
    for (GList *node = batch->frame_meta_list; node; node = node->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(node->data);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        if (!obj)
            continue;
        obj->class_id = 2;
        obj->confidence = 0.35f;
        obj->rect_params.left = 16.0f;
        obj->rect_params.top = 16.0f;
        obj->rect_params.width = 64.0f;
        obj->rect_params.height = 64.0f;
        nvds_add_obj_meta_to_frame(frame, obj, nullptr);
        ++count;
    }
    return count;
}

extern "C" unsigned pyds_suite_copy_nv12_frame(GstBuffer *buffer, unsigned index,
                                               unsigned char *pixels, size_t capacity,
                                               unsigned *width, unsigned *height)
{
    auto *surface =
        buffer ? static_cast<NvBufSurface *>(gst_mini_object_get_qdata(
                     GST_MINI_OBJECT_CAST(buffer), g_quark_from_static_string("nvbufsurface")))
               : nullptr;
    if (!surface || !surface->surfaceList || index >= surface->numFilled ||
        index >= surface->batchSize || !width || !height)
        return 0;
    const auto &frame = surface->surfaceList[index];
    if (frame.colorFormat != NVBUF_COLOR_FORMAT_NV12 || !frame.width || !frame.height ||
        frame.width % 2 || frame.height % 2 || frame.planeParams.num_planes < 2 ||
        frame.planeParams.pitch[0] < frame.width || frame.planeParams.pitch[1] < frame.width ||
        frame.planeParams.height[0] < frame.height ||
        frame.planeParams.height[1] < frame.height / 2)
        return 0;
    *width = frame.width;
    *height = frame.height;
    const size_t needed = size_t(frame.width) * frame.height * 3 / 2;
    if (!pixels)
        return 1;
    if (capacity < needed)
        return 0;
    if (surface->memType == NVBUF_MEM_CUDA_DEVICE &&
        NvBufSurfaceSyncForCpu(surface, static_cast<int>(index), -1) != 0)
        return 0;
    if (NvBufSurfaceMap(surface, static_cast<int>(index), -1, NVBUF_MAP_READ) != 0)
        return 0;
    auto *y = static_cast<const unsigned char *>(frame.mappedAddr.addr[0]);
    auto *uv = static_cast<const unsigned char *>(frame.mappedAddr.addr[1]);
    if (!y || !uv) {
        NvBufSurfaceUnMap(surface, static_cast<int>(index), -1);
        return 0;
    }
    for (unsigned row = 0; row < frame.height; ++row)
        memcpy(pixels + size_t(row) * frame.width, y + size_t(row) * frame.planeParams.pitch[0],
               frame.width);
    for (unsigned row = 0; row < frame.height / 2; ++row)
        memcpy(pixels + size_t(frame.height + row) * frame.width,
               uv + size_t(row) * frame.planeParams.pitch[1], frame.width);
    NvBufSurfaceUnMap(surface, static_cast<int>(index), -1);
    return 1;
}

static void destroy_test_surface(gpointer data)
{
    NvBufSurfaceDestroy(static_cast<NvBufSurface *>(data));
}

extern "C" unsigned pyds_suite_test_attach_nv12_batch(GstBuffer *buffer)
{
    if (!buffer)
        return 0;
    NvBufSurfaceCreateParams params = {};
    params.width = 4;
    params.height = 2;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = nullptr;
    if (NvBufSurfaceCreate(&surface, 2, &params) != 0)
        return 0;
    surface->numFilled = 2;
    for (unsigned index = 0; index < 2; ++index) {
        if (NvBufSurfaceMap(surface, static_cast<int>(index), -1, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceDestroy(surface);
            return 0;
        }
        auto &frame = surface->surfaceList[index];
        auto *y = static_cast<unsigned char *>(frame.mappedAddr.addr[0]);
        auto *uv = static_cast<unsigned char *>(frame.mappedAddr.addr[1]);
        for (unsigned row = 0; row < 2; ++row)
            memset(y + size_t(row) * frame.planeParams.pitch[0], index ? 192 : 32, 4);
        memset(uv, 128, 4);
        NvBufSurfaceUnMap(surface, static_cast<int>(index), -1);
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buffer),
                              g_quark_from_static_string("nvbufsurface"), surface,
                              destroy_test_surface);
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    if (!batch)
        return 0;
    for (unsigned index = 0; index < 2; ++index) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_id = index;
        frame->batch_id = index;
        frame->frame_num = 0;
        frame->pipeline_width = 4;
        frame->pipeline_height = 2;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (!meta) {
        nvds_destroy_batch_meta(batch);
        return 0;
    }
    meta->meta_type = NVDS_BATCH_GST_META;
    return 2;
}

extern "C" void *pyds_suite_analytics_frame()
{
    static NvDsAnalyticsFrameMeta meta;
    meta.objInROIcnt = {{"roi-a", 3}};
    meta.objLCCurrCnt = {{"line-a", 2}};
    meta.ocStatus = {{"roi-a", true}};
    meta.objCnt = {{2, 4}};
    return &meta;
}

extern "C" void *pyds_suite_preprocess_batch()
{
    static GstNvDsPreProcessBatchMeta meta;
    static NvDsFrameMeta frame{};
    frame.frame_num = 37;
    frame.source_id = 4;
    NvDsRoiMeta roi{};
    roi.roi.left = 2.5f;
    roi.roi.top = 4.0f;
    roi.roi.width = 20.0f;
    roi.roi.height = 10.0f;
    roi.frame_meta = &frame;
    meta.roi_vector = {roi};
    return &meta;
}

extern "C" void *pyds_suite_ssd_tensor()
{
    static float count[] = {1.0f};
    static float scores[] = {0.95f};
    static float classes[] = {2.0f};
    static float boxes[] = {0.1f, 0.2f, 0.6f, 0.7f};
    static float *buffers[] = {count, scores, classes, boxes};
    static const char *names[] = {"num_detections", "detection_scores", "detection_classes",
                                  "detection_boxes"};
    static NvDsInferLayerInfo layers[4]{};
    static NvDsInferTensorMeta meta{};
    for (unsigned i = 0; i < 4; i++) {
        layers[i].dataType = FLOAT;
        layers[i].layerName = names[i];
        layers[i].inferDims.numDims = 1;
        layers[i].inferDims.d[0] = i == 3 ? 4 : 1;
        layers[i].buffer = nullptr;  // host pointers come from out_buf_ptrs_host
    }
    meta.num_output_layers = 4;
    meta.output_layers_info = layers;
    meta.out_buf_ptrs_host = reinterpret_cast<void **>(buffers);
    return &meta;
}
