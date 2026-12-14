/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Stand-in CustomSequenceTensorPreparation library for the nvdspreprocess
 * sequence-path GPU test. It follows the open custom-lib contract
 * (src/gst-plugins/gst-nvdspreprocess/include/nvdspreprocess_interface.h) the
 * way the DS 3D action-recognition library uses it
 * (src/apps/sample_apps/deepstream-3d-action-recognition/
 * custom_sequence_preprocess/sequence_image_process.cpp): converted RGB
 * frames arrive in device memory, the library acquires its output buffer
 * from the plugin's acquirer, answers NVDSPREPROCESS_TENSOR_NOT_READY until
 * a sequence of S frames is complete, then returns the tensor with
 * network_input_shape[0] set to the ROI count and the ROI vector it covers.
 *
 * Everything it sees is recorded for the test (standin_record()). The
 * [user-configs] key standin-status=<n> makes each completed sequence
 * return status n instead; standin-fail-init=1 makes initLib fail;
 * standin-shape-rank=<n> returns a shape of rank n; standin-batch=<n>
 * returns n as the shape's batch dimension; standin-null-buffer=1 returns
 * success without a buffer.
 */
/* GLib and libstdc++ before HIP: hip's host_defines.h redefines
 * __noinline__, which breaks glib's __has_attribute. */
#include <gst/gst.h>

#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

#include "nvdspreprocess_interface.h"
#include "sequence_standin_record.h"

#include <hip/hip_runtime_api.h>

namespace {

StandinRecord g_record;

struct Ctx {
    CustomInitParams init;
    int S = 1;
    int status = NVDSPREPROCESS_SUCCESS;
    int rank = 5;
    int batch = 0;
    int null_buffer = 0;
    unsigned frames = 0;
};

int user_int(const CustomInitParams &p, const char *key, int fallback)
{
    auto it = p.user_configs.find(key);
    return it == p.user_configs.end() ? fallback : std::atoi(it->second.c_str());
}

}  // namespace

extern "C" StandinRecord *standin_record(void)
{
    return &g_record;
}

extern "C" CustomCtx *initLib(CustomInitParams params)
{
    g_record.init_calls++;
    g_record.init_shape = params.tensor_params.network_input_shape;
    g_record.init_tensor_name = params.tensor_params.tensor_name;
    g_record.init_memory_type = (int)params.tensor_params.memory_type;
    g_record.init_buffer_size = params.tensor_params.buffer_size;
    g_record.init_unique_id = params.unique_id;
    g_record.init_config_path = params.config_file_path ? params.config_file_path : "";
    if (user_int(params, "standin-fail-init", 0))
        return nullptr;
    auto *ctx = new Ctx();
    ctx->init = params;
    if (params.tensor_params.network_input_shape.size() == 5)
        ctx->S = params.tensor_params.network_input_shape[2];
    ctx->status = user_int(params, "standin-status", NVDSPREPROCESS_SUCCESS);
    ctx->rank = user_int(params, "standin-shape-rank", 5);
    ctx->batch = user_int(params, "standin-batch", 0);
    ctx->null_buffer = user_int(params, "standin-null-buffer", 0);
    return reinterpret_cast<CustomCtx *>(ctx);
}

extern "C" void deInitLib(CustomCtx *cctx)
{
    g_record.deinit_calls++;
    delete reinterpret_cast<Ctx *>(cctx);
}

extern "C" NvDsPreProcessStatus CustomSequenceTensorPreparation(CustomCtx *cctx,
                                                                NvDsPreProcessBatch *batch,
                                                                NvDsPreProcessCustomBuf *&buf,
                                                                CustomTensorParams &tensor,
                                                                NvDsPreProcessAcquirer *acquirer)
{
    auto *ctx = reinterpret_cast<Ctx *>(cctx);
    StandinCall call;
    call.scaling_pool_format = (int)batch->scaling_pool_format;
    call.pitch = batch->pitch;
    call.has_batch_meta = batch->batch_meta != nullptr;
    call.has_inbuf = batch->inbuf != nullptr;
    call.entry_shape = tensor.params.network_input_shape;
    call.entry_tensor_name = tensor.params.tensor_name;
    call.entry_rois = tensor.seq_params.roi_vector.size();
    const int H = ctx->init.tensor_params.network_input_shape[3];
    for (const NvDsPreProcessUnit &u : batch->units) {
        StandinUnit su;
        su.source_id = u.frame_meta ? (int)u.frame_meta->source_id : -1;
        su.frame_num = (long)u.frame_num;
        su.left = u.roi_meta.roi.left;
        su.top = u.roi_meta.roi.top;
        su.width = u.roi_meta.roi.width;
        su.height = u.roi_meta.roi.height;
        su.scale_x = u.roi_meta.scale_ratio_x;
        su.scale_y = u.roi_meta.scale_ratio_y;
        su.roi_frame_meta = u.roi_meta.frame_meta == u.frame_meta;
        if (u.roi_meta.converted_buffer) {
            su.conv_w = u.roi_meta.converted_buffer->width;
            su.conv_h = u.roi_meta.converted_buffer->height;
            su.conv_pitch = u.roi_meta.converted_buffer->pitch;
            su.conv_same_ptr = u.roi_meta.converted_buffer->dataPtr == u.converted_frame_ptr;
        }
        hipPointerAttribute_t attr{};
        su.on_device = u.converted_frame_ptr &&
                       hipPointerGetAttributes(&attr, u.converted_frame_ptr) == hipSuccess &&
                       attr.type == hipMemoryTypeDevice;
        if (su.on_device) {
            su.rgb.resize((size_t)H * (size_t)batch->pitch);
            if (hipMemcpy(su.rgb.data(), u.converted_frame_ptr, su.rgb.size(),
                          hipMemcpyDeviceToHost) != hipSuccess)
                su.rgb.clear();
        }
        call.units.push_back(su);
    }
    ctx->frames++;
    const bool ready = ctx->frames % (unsigned)ctx->S == 0;
    call.returned_ready = ready;
    g_record.calls.push_back(call);
    if (!ready)
        return NVDSPREPROCESS_TENSOR_NOT_READY;
    if (ctx->status != NVDSPREPROCESS_SUCCESS)
        return (NvDsPreProcessStatus)ctx->status;
    if (ctx->null_buffer) {
        buf = nullptr;
        return NVDSPREPROCESS_SUCCESS;
    }

    if (user_int(ctx->init, "standin-release-null", 0))
        acquirer->release(nullptr);
    buf = acquirer->acquire();
    if (!buf)
        return NVDSPREPROCESS_RESOURCE_ERROR;
    /* Every tensor value is the red byte of the first unit's top-left pixel. */
    const size_t n = ctx->init.tensor_params.buffer_size / sizeof(float);
    float value =
        call.units.empty() || call.units[0].rgb.empty() ? -1.f : (float)call.units[0].rgb[0];
    std::vector<float> host(n, value);
    if (hipMemcpy(buf->memory_ptr, host.data(), n * sizeof(float), hipMemcpyHostToDevice) !=
        hipSuccess) {
        acquirer->release(buf);
        buf = nullptr;
        return NVDSPREPROCESS_CUDA_ERROR;
    }
    g_record.tensor_value = value;
    g_record.tensor_ptr = buf->memory_ptr;
    tensor.params = ctx->init.tensor_params;
    tensor.params.network_input_shape[0] = ctx->batch > 0 ? ctx->batch : (int)batch->units.size();
    tensor.params.network_input_shape.resize((size_t)ctx->rank, 1);
    tensor.seq_params.roi_vector.clear();
    for (const NvDsPreProcessUnit &u : batch->units)
        tensor.seq_params.roi_vector.push_back(u.roi_meta);
    return NVDSPREPROCESS_SUCCESS;
}
