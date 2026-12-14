// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract-derived fault-injection and edge-path coverage for nvinfer_engine.c.
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_mock_mgx.h"
#include "nvinfer_preproc_hip.h"
#include "nvinfer_yolo_gpu.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "provider.h"

#ifdef MAINSTREAM_HAVE_VA
#include "nvbufsurface_va.h"
#endif

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <glib.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime.h>
#endif

extern "C" {
int nvinfer_preproc_hip_subtract_mean(float *dst, const float *mean_host, int C, int H, int W,
                                      int nhwc);
int nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job);
int nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *job);
int nvinfer_preproc_hip_synchronize(void);
int nvinfer_preproc_hip_available(void);
void nvinfer_evidence_arm_boxes(gboolean on);
}

namespace {

int g_fails = 0;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fails++;                                                                             \
        }                                                                                          \
    } while (0)

std::string write_temp_bytes(const char *suffix, const void *data, size_t len)
{
    char tmpl[] = "/tmp/nvinfer_eng_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return {};
    close(fd);
    std::string path = std::string(tmpl) + suffix;
    unlink(tmpl);
    FILE *f = std::fopen(path.c_str(), "wb");
    if (f) {
        if (len > 0)
            std::fwrite(data, 1, len, f);
        std::fclose(f);
    }
    return path;
}

std::string write_temp_str(const char *suffix, const char *s)
{
    return write_temp_bytes(suffix, s, std::strlen(s));
}

/* Protobuf encoding helpers for crafting tiny synthetic ONNX models */
void pb_add_varint(std::vector<uint8_t> &buf, uint64_t v)
{
    while (v >= 0x80) {
        buf.push_back(static_cast<uint8_t>((v & 0x7fu) | 0x80u));
        v >>= 7;
    }
    buf.push_back(static_cast<uint8_t>(v));
}

void pb_add_tag(std::vector<uint8_t> &buf, uint32_t field, uint32_t wire)
{
    pb_add_varint(buf, (static_cast<uint64_t>(field) << 3) | wire);
}

void pb_add_msg(std::vector<uint8_t> &buf, uint32_t field, const std::vector<uint8_t> &sub)
{
    pb_add_tag(buf, field, 2);
    pb_add_varint(buf, sub.size());
    buf.insert(buf.end(), sub.begin(), sub.end());
}

std::vector<uint8_t> make_onnx_with_dims(const std::vector<int64_t> &dims, bool extra_wires = false)
{
    std::vector<uint8_t> shape;
    for (int64_t d : dims) {
        std::vector<uint8_t> dim;
        if (d > 0) {
            pb_add_tag(dim, 1, 0);
            pb_add_varint(dim, static_cast<uint64_t>(d));
        }
        pb_add_msg(shape, 1, dim);
    }
    std::vector<uint8_t> tensor;
    pb_add_msg(tensor, 2, shape);
    std::vector<uint8_t> type;
    pb_add_msg(type, 1, tensor);
    std::vector<uint8_t> input;
    pb_add_msg(input, 2, type);
    std::vector<uint8_t> graph;
    if (extra_wires) {
        /* Field 99 wire=1 (8-byte fixed64) and field 98 wire=5 (4-byte fixed32) */
        pb_add_tag(graph, 99, 1);
        for (int i = 0; i < 8; i++)
            graph.push_back(0);
        pb_add_tag(graph, 98, 5);
        for (int i = 0; i < 4; i++)
            graph.push_back(0);
    }
    pb_add_msg(graph, 11, input);
    std::vector<uint8_t> model;
    if (extra_wires) {
        /* Put a dummy field 7 AFTER real graph or two field 7s? pb_message wants index 0;
         * use field 1 (varint) before field 7. */
        pb_add_tag(model, 1, 0);
        pb_add_varint(model, 7);
    }
    pb_add_msg(model, 7, graph);
    return model;
}

/* Fault-injection hooks */
int g_fail_try_malloc_at = 0;
int g_fail_try_malloc0_at = 0;
int g_fail_acq_user_meta = 0;
int g_fail_acq_lbl_meta = 0;
int g_fail_surf_create_at = 0;
int g_fail_surf_map_at = 0;
int g_fail_surf_map_cuda = 0;
int g_fake_surf_map_cuda = 0;
int g_fake_surf_map_cuda_null = 0;
int g_fail_roi_gather = 0;
int g_fail_provider_create = 0;
int g_hook_provider_run_mode = 0; /* 1=require 2 inputs A+B, 2=mark out[0] device=1, 3=mark out[0]
                                     device=1 & out[1] host, 4=fail 2nd input A+B */
int g_fail_int8_calib = 0;
int g_fake_compile_target = 0;
int g_mock_ort_dl = 0; /* 1=v1 sym, 2=v2 sym */
int g_fake_preproc_hip_avail = 0;
int g_fake_preproc_hip_rc = 0;
int g_fake_preproc_hip_async_rc = 0;
int g_fake_preproc_hip_sync_rc = 0;
int g_fake_preproc_hip_mean_rc = 0;
int g_hook_yolo_prepare = 0;
int g_hook_yolo_decode = 0;
int g_hook_yolo_destroy_fail = 0;
#ifdef MAINSTREAM_HAVE_VA
int g_fail_va_hip_acquire = 0;
#endif
#ifdef MAINSTREAM_HAVE_HIP
int g_sim_hip = 0;
int g_hip_fail_meminfo = 0;
int g_hip_fail_malloc_at = 0;
int g_hip_fail_memset = 0;
int g_hip_fail_memcpy_at = 0;
int g_hip_fail_memcpy_async = 0;
int g_hip_fail_host_malloc = 0;
int g_hip_fail_host_free = 0;
int g_hip_fail_stream_create = 0;
int g_hip_fail_stream_sync = 0;
#endif

int g_ort_sentinel = 0;
int g_ort_sym_sentinel = 0;

void reset_hooks()
{
    g_fail_try_malloc_at = 0;
    g_fail_try_malloc0_at = 0;
    g_fail_acq_user_meta = 0;
    g_fail_acq_lbl_meta = 0;
    g_fail_surf_create_at = 0;
    g_fail_surf_map_at = 0;
    g_fail_surf_map_cuda = 0;
    g_fake_surf_map_cuda = 0;
    g_fake_surf_map_cuda_null = 0;
    g_fail_roi_gather = 0;
    g_fail_provider_create = 0;
    g_hook_provider_run_mode = 0;
    g_fail_int8_calib = 0;
    g_fake_compile_target = 0;
    g_mock_ort_dl = 0;
    g_fake_preproc_hip_avail = 0;
    g_fake_preproc_hip_rc = 0;
    g_fake_preproc_hip_async_rc = 0;
    g_fake_preproc_hip_sync_rc = 0;
    g_fake_preproc_hip_mean_rc = 0;
    g_hook_yolo_prepare = 0;
    g_hook_yolo_decode = 0;
    g_hook_yolo_destroy_fail = 0;
#ifdef MAINSTREAM_HAVE_VA
    g_fail_va_hip_acquire = 0;
#endif
#ifdef MAINSTREAM_HAVE_HIP
    g_sim_hip = 0;
    g_hip_fail_meminfo = 0;
    g_hip_fail_malloc_at = 0;
    g_hip_fail_memset = 0;
    g_hip_fail_memcpy_at = 0;
    g_hip_fail_memcpy_async = 0;
    g_hip_fail_host_malloc = 0;
    g_hip_fail_host_free = 0;
    g_hip_fail_stream_create = 0;
    g_hip_fail_stream_sync = 0;
#endif
}

}  // namespace

extern "C" {

gpointer __real_g_try_malloc(gsize n);
gpointer __wrap_g_try_malloc(gsize n)
{
    if (g_fail_try_malloc_at > 0) {
        g_fail_try_malloc_at--;
        if (g_fail_try_malloc_at == 0)
            return nullptr;
    }
    return __real_g_try_malloc(n);
}

gpointer __real_g_try_malloc0(gsize n);
gpointer __wrap_g_try_malloc0(gsize n)
{
    if (g_fail_try_malloc0_at > 0) {
        g_fail_try_malloc0_at--;
        if (g_fail_try_malloc0_at == 0)
            return nullptr;
    }
    return __real_g_try_malloc0(n);
}

gpointer __real_g_try_malloc0_n(gsize n_blocks, gsize n_block_bytes);
gpointer __wrap_g_try_malloc0_n(gsize n_blocks, gsize n_block_bytes)
{
    if (g_fail_try_malloc0_at > 0) {
        g_fail_try_malloc0_at--;
        if (g_fail_try_malloc0_at == 0)
            return nullptr;
    }
    return __real_g_try_malloc0_n(n_blocks, n_block_bytes);
}

NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *b);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *b)
{
    if (g_fail_acq_user_meta > 0) {
        g_fail_acq_user_meta--;
        return nullptr;
    }
    return __real_nvds_acquire_user_meta_from_pool(b);
}

NvDsLabelInfo *__real_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b)
{
    if (g_fail_acq_lbl_meta > 0) {
        g_fail_acq_lbl_meta--;
        return nullptr;
    }
    return __real_nvds_acquire_label_info_meta_from_pool(b);
}

int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_surf_create_at > 0) {
        g_fail_surf_create_at--;
        if (g_fail_surf_create_at == 0)
            return -1;
    }
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_at > 0) {
        g_fail_surf_map_at--;
        if (g_fail_surf_map_at == 0)
            return -1;
    }
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

int __real_NvBufSurfaceMapCudaBuffer(NvBufSurface *surf, int index);
int __wrap_NvBufSurfaceMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (g_fail_surf_map_cuda)
        return -1;
    if (g_fake_surf_map_cuda) {
        if (surf && surf->surfaceList && index >= 0 &&
            static_cast<uint32_t>(index) < surf->batchSize) {
            surf->surfaceList[index].mappedAddr.cudaPtr =
                g_fake_surf_map_cuda_null ? nullptr : surf->surfaceList[index].dataPtr;
        }
        return 0;
    }
    return __real_NvBufSurfaceMapCudaBuffer(surf, index);
}

int __real_NvBufSurfaceUnMapCudaBuffer(NvBufSurface *surf, int index);
int __wrap_NvBufSurfaceUnMapCudaBuffer(NvBufSurface *surf, int index)
{
    if (g_fake_surf_map_cuda)
        return 0;
    return __real_NvBufSurfaceUnMapCudaBuffer(surf, index);
}

int __real_nvds_roi_gather(NvBufSurface *src, uint32_t src_idx, const void *boxes, uint32_t n_boxes,
                           NvBufSurface *dst, int bilinear);
int __wrap_nvds_roi_gather(NvBufSurface *src, uint32_t src_idx, const void *boxes, uint32_t n_boxes,
                           NvBufSurface *dst, int bilinear)
{
    if (g_fail_roi_gather)
        return -1;
    return __real_nvds_roi_gather(src, src_idx, boxes, n_boxes, dst, bilinear);
}

ProviderStatus __real_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                      ProviderCtx **out);
ProviderStatus __wrap_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                      ProviderCtx **out)
{
    if (g_fail_provider_create) {
        if (out)
            *out = nullptr;
        return NV_PROV_ERR_RUN;
    }
    return __real_provider_create(cfg, kind, out);
}

ProviderStatus __real_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *inputs, int32_t n_inputs,
                                   ProviderTensor **outputs, int32_t *n_outputs);
ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *inputs, int32_t n_inputs,
                                   ProviderTensor **outputs, int32_t *n_outputs)
{
    if (g_hook_provider_run_mode == 1 && n_inputs != 2)
        return NV_PROV_ERR_BAD_ARG;
    if (g_hook_provider_run_mode == 4)
        return NV_PROV_ERR_BAD_ARG;
    ProviderStatus st = __real_provider_run(ctx, prog, inputs, n_inputs, outputs, n_outputs);
    if (st == NV_PROV_OK && outputs && *outputs && n_outputs && *n_outputs > 0) {
        if (g_hook_provider_run_mode == 2) {
            for (int32_t i = 0; i < *n_outputs; i++)
                (*outputs)[i].device = 1;
        }
        else if (g_hook_provider_run_mode == 3) {
            (*outputs)[0].device = 1;
            if (*n_outputs > 1)
                (*outputs)[1].device = 0;
        }
    }
    return st;
}

ProviderStatus __real_provider_set_int8_calibration(ProviderCtx *ctx, const char *path);
ProviderStatus __wrap_provider_set_int8_calibration(ProviderCtx *ctx, const char *path)
{
    if (g_fail_int8_calib)
        return NV_PROV_ERR_BAD_ARG;
    return __real_provider_set_int8_calibration(ctx, path);
}

const char *__real_provider_compile_target(void);
const char *__wrap_provider_compile_target(void)
{
    if (g_fake_compile_target)
        return "gpu";
    return __real_provider_compile_target();
}

void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (g_mock_ort_dl && file && std::strstr(file, "libonnxruntime"))
        return &g_ort_sentinel;
    return __real_dlopen(file, mode);
}

int __real_dlclose(void *handle);
int __wrap_dlclose(void *handle)
{
    if (handle == &g_ort_sentinel)
        return 0;
    return __real_dlclose(handle);
}

void *__real_dlsym(void *handle, const char *sym);
void *__wrap_dlsym(void *handle, const char *sym)
{
    if (handle == &g_ort_sentinel && sym) {
        if (g_mock_ort_dl == 1 &&
            std::strcmp(sym, "OrtSessionOptionsAppendExecutionProvider_MIGraphX") == 0)
            return &g_ort_sym_sentinel;
        if (g_mock_ort_dl == 2 &&
            std::strcmp(sym, "OrtSessionOptionsAppendExecutionProvider_MIGraphXV2") == 0)
            return &g_ort_sym_sentinel;
        return nullptr;
    }
    return __real_dlsym(handle, sym);
}

int __real_nvinfer_preproc_hip_available(void);
int __wrap_nvinfer_preproc_hip_available(void)
{
    if (g_fake_preproc_hip_avail > 0)
        return 1;
    if (g_fake_preproc_hip_avail < 0)
        return 0;
    return __real_nvinfer_preproc_hip_available();
}

int __real_nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job);
int __wrap_nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job)
{
    if (g_fake_preproc_hip_rc > 0)
        return 0;
    if (g_fake_preproc_hip_rc < 0)
        return -1;
    return __real_nvinfer_preproc_nv12_hip(job);
}

#ifdef MAINSTREAM_HAVE_HIP
int __real_nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *job);
int __wrap_nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *job)
{
    if (g_fake_preproc_hip_async_rc > 0)
        return 0;
    if (g_fake_preproc_hip_async_rc < 0)
        return -1;
    return __real_nvinfer_preproc_nv12_hip_async(job);
}

int __real_nvinfer_preproc_hip_synchronize(void);
int __wrap_nvinfer_preproc_hip_synchronize(void)
{
    if (g_fake_preproc_hip_sync_rc > 0)
        return 0;
    if (g_fake_preproc_hip_sync_rc < 0)
        return -1;
    return __real_nvinfer_preproc_hip_synchronize();
}

int __real_nvinfer_preproc_hip_subtract_mean(float *dst, const float *mean_host, int C, int H,
                                             int W, int nhwc);
int __wrap_nvinfer_preproc_hip_subtract_mean(float *dst, const float *mean_host, int C, int H,
                                             int W, int nhwc)
{
    if (g_fake_preproc_hip_mean_rc > 0)
        return 0;
    if (g_fake_preproc_hip_mean_rc < 0)
        return -1;
    return __real_nvinfer_preproc_hip_subtract_mean(dst, mean_host, C, H, W, nhwc);
}

int __real_nvinfer_yolo_gpu_prepare(NvInferYoloGpu **state, const NvInferYoloGpuSpec *spec,
                                    const float *thresholds);
int __wrap_nvinfer_yolo_gpu_prepare(NvInferYoloGpu **state, const NvInferYoloGpuSpec *spec,
                                    const float *thresholds)
{
    if (g_hook_yolo_prepare != 0)
        return g_hook_yolo_prepare;
    return __real_nvinfer_yolo_gpu_prepare(state, spec, thresholds);
}

int __real_nvinfer_yolo_gpu_decode(NvInferYoloGpu *state, const float *output_dev,
                                   const NvInferYoloGpuSpec *spec,
                                   const NvInferYoloGpuBox **boxes_out,
                                   const uint32_t **counts_out);
int __wrap_nvinfer_yolo_gpu_decode(NvInferYoloGpu *state, const float *output_dev,
                                   const NvInferYoloGpuSpec *spec,
                                   const NvInferYoloGpuBox **boxes_out, const uint32_t **counts_out)
{
    if (g_hook_yolo_decode < 0)
        return -1;
    if (g_hook_yolo_decode == 1) {
        static NvInferYoloGpuBox b = {0u, 0u, 0.9f, 1.f, 1.f, 4.f, 4.f};
        static uint32_t c = 1u;
        *boxes_out = &b;
        *counts_out = &c;
        return 1;
    }
    return __real_nvinfer_yolo_gpu_decode(state, output_dev, spec, boxes_out, counts_out);
}

int __real_nvinfer_yolo_gpu_destroy(NvInferYoloGpu *state);
int __wrap_nvinfer_yolo_gpu_destroy(NvInferYoloGpu *state)
{
    if (g_hook_yolo_destroy_fail) {
        g_hook_yolo_destroy_fail = 0;
        return -1;
    }
    return __real_nvinfer_yolo_gpu_destroy(state);
}

hipError_t __real_hipMemGetInfo(size_t *free_b, size_t *total);
hipError_t __wrap_hipMemGetInfo(size_t *free_b, size_t *total)
{
    if (g_hip_fail_meminfo)
        return hipErrorUnknown;
    if (g_sim_hip) {
        if (free_b)
            *free_b = 1024ULL * 1024ULL * 1024ULL;
        if (total)
            *total = 1024ULL * 1024ULL * 1024ULL;
        return hipSuccess;
    }
    return __real_hipMemGetInfo(free_b, total);
}

hipError_t __real_hipMalloc(void **ptr, size_t sz);
hipError_t __wrap_hipMalloc(void **ptr, size_t sz)
{
    if (g_hip_fail_malloc_at > 0) {
        g_hip_fail_malloc_at--;
        if (g_hip_fail_malloc_at == 0) {
            if (ptr)
                *ptr = nullptr;
            return hipErrorOutOfMemory;
        }
    }
    if (g_sim_hip) {
        *ptr = std::malloc(sz ? sz : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipMalloc(ptr, sz);
}

hipError_t __real_hipFree(void *ptr);
hipError_t __wrap_hipFree(void *ptr)
{
    if (g_sim_hip) {
        std::free(ptr);
        return hipSuccess;
    }
    return __real_hipFree(ptr);
}

hipError_t __real_hipMemset(void *dst, int val, size_t sz);
hipError_t __wrap_hipMemset(void *dst, int val, size_t sz)
{
    if (g_hip_fail_memset)
        return hipErrorUnknown;
    if (g_sim_hip) {
        if (dst && sz)
            std::memset(dst, val, sz);
        return hipSuccess;
    }
    return __real_hipMemset(dst, val, sz);
}

hipError_t __real_hipMemcpy(void *dst, const void *src, size_t sz, hipMemcpyKind kind);
hipError_t __wrap_hipMemcpy(void *dst, const void *src, size_t sz, hipMemcpyKind kind)
{
    if (g_hip_fail_memcpy_at > 0) {
        g_hip_fail_memcpy_at--;
        if (g_hip_fail_memcpy_at == 0)
            return hipErrorUnknown;
    }
    if (g_sim_hip) {
        if (dst && src && sz)
            std::memcpy(dst, src, sz);
        return hipSuccess;
    }
    return __real_hipMemcpy(dst, src, sz, kind);
}

hipError_t __real_hipMemcpyAsync(void *dst, const void *src, size_t sz, hipMemcpyKind kind,
                                 hipStream_t stream);
hipError_t __wrap_hipMemcpyAsync(void *dst, const void *src, size_t sz, hipMemcpyKind kind,
                                 hipStream_t stream)
{
    if (g_hip_fail_memcpy_async)
        return hipErrorUnknown;
    if (g_sim_hip) {
        if (dst && src && sz)
            std::memcpy(dst, src, sz);
        return hipSuccess;
    }
    return __real_hipMemcpyAsync(dst, src, sz, kind, stream);
}

hipError_t __real_hipHostMalloc(void **ptr, size_t sz, unsigned int flags);
hipError_t __wrap_hipHostMalloc(void **ptr, size_t sz, unsigned int flags)
{
    if (g_hip_fail_host_malloc)
        return hipErrorOutOfMemory;
    if (g_sim_hip) {
        *ptr = std::malloc(sz ? sz : 1);
        return *ptr ? hipSuccess : hipErrorOutOfMemory;
    }
    return __real_hipHostMalloc(ptr, sz, flags);
}

hipError_t __real_hipHostFree(void *ptr);
hipError_t __wrap_hipHostFree(void *ptr)
{
    if (g_hip_fail_host_free)
        return hipErrorUnknown;
    if (g_sim_hip) {
        std::free(ptr);
        return hipSuccess;
    }
    return __real_hipHostFree(ptr);
}

hipError_t __real_hipStreamCreateWithFlags(hipStream_t *stream, unsigned int flags);
hipError_t __wrap_hipStreamCreateWithFlags(hipStream_t *stream, unsigned int flags)
{
    if (g_hip_fail_stream_create)
        return hipErrorUnknown;
    if (g_sim_hip) {
        static int dummy_stream = 1;
        *stream = reinterpret_cast<hipStream_t>(&dummy_stream);
        return hipSuccess;
    }
    return __real_hipStreamCreateWithFlags(stream, flags);
}

hipError_t __real_hipStreamDestroy(hipStream_t stream);
hipError_t __wrap_hipStreamDestroy(hipStream_t stream)
{
    if (g_sim_hip)
        return hipSuccess;
    return __real_hipStreamDestroy(stream);
}

hipError_t __real_hipStreamSynchronize(hipStream_t stream);
hipError_t __wrap_hipStreamSynchronize(hipStream_t stream)
{
    if (g_hip_fail_stream_sync)
        return hipErrorUnknown;
    if (g_sim_hip)
        return hipSuccess;
    return __real_hipStreamSynchronize(stream);
}
#endif

#ifdef MAINSTREAM_HAVE_VA
NvVaStatus __real_nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane);
NvVaStatus __wrap_nv_va_surface_hip_acquire(NvVaSurface *s, void **dev_ptr, uint32_t plane)
{
    if (g_fail_va_hip_acquire == 1)
        return NV_VA_ERR_BAD_ARG;
    if (g_fail_va_hip_acquire == 2) {
        if (dev_ptr)
            *dev_ptr = nullptr;
        return NV_VA_OK;
    }
    return __real_nv_va_surface_hip_acquire(s, dev_ptr, plane);
}
#endif

}  // extern "C"

namespace {

GstVideoFrame make_video_frame(GstVideoFormat fmt, int w, int h, GstBuffer **out_buf)
{
    GstVideoInfo info;
    gst_video_info_init(&info);
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(nullptr, info.size, nullptr);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        std::memset(map.data, 0x80, map.size);
        gst_buffer_unmap(buf, &map);
    }
    GstVideoFrame vf;
    std::memset(&vf, 0, sizeof vf);
    gst_video_frame_map(&vf, &info, buf, GST_MAP_READ);
    *out_buf = buf;
    return vf;
}

NvDsBatchMeta *make_batch_with_frame(NvDsFrameMeta **out_fm, guint w = 16, guint h = 16)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(4);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(b);
    fm->batch_id = 0;
    fm->source_id = 0;
    fm->frame_num = 1;
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    nvds_add_frame_meta_to_batch(b, fm);
    if (out_fm)
        *out_fm = fm;
    return b;
}

/* Group 1: file IO, tensor pool, tensor meta, mean file, null APIs, evidence */
void test_group1_core_and_meta()
{
    reset_hooks();

    /* nvinfer_engine_tensor_file_io null/zero (138) + device read/write (141-152) */
    CHECK(!nvinfer_engine_tensor_file_io(nullptr, 4, FALSE, stdout, FALSE), "file_io null tensor");
    float v = 1.f;
    CHECK(!nvinfer_engine_tensor_file_io(&v, 4, FALSE, nullptr, FALSE), "file_io null file");
    CHECK(!nvinfer_engine_tensor_file_io(&v, 0, FALSE, stdout, FALSE), "file_io zero bytes");
#ifdef MAINSTREAM_HAVE_HIP
    {
        g_sim_hip = 1;
        std::string tf = write_temp_bytes(".bin", &v, sizeof v);
        FILE *fw = std::fopen(tf.c_str(), "wb");
        CHECK(nvinfer_engine_tensor_file_io(&v, sizeof v, TRUE, fw, FALSE),
              "file_io dev write (148-152)");
        std::fclose(fw);
        float v2 = 0.f;
        FILE *fr = std::fopen(tf.c_str(), "rb");
        CHECK(nvinfer_engine_tensor_file_io(&v2, sizeof v2, TRUE, fr, TRUE),
              "file_io dev read (143-145)");
        std::fclose(fr);
        unlink(tf.c_str());
        g_sim_hip = 0;
    }
#endif

    /* Call all diagnostic/counter getters (783-842) */
    (void)nvinfer_engine_provider_call_count();
    (void)nvinfer_engine_last_provider_batch();
    (void)nvinfer_engine_preproc_hip_hits();
    (void)nvinfer_engine_device_surface_reads();
    (void)nvinfer_engine_last_input_device();
    (void)nvinfer_engine_preprocess_provider_runs();
    (void)nvinfer_engine_input_tensor_d2h_count();

    /* Null engine setters/getters (831, 859, 861, 884, 905, 920, 928, 2962) */
    nvinfer_engine_set_fail_reason(nullptr, "x");
    CHECK(std::strcmp(nvinfer_engine_fail_reason(nullptr), "") == 0, "fail_reason null");
    nvinfer_engine_bind_surface(nullptr, nullptr, 0);
    nvinfer_engine_bind_tensor(nullptr, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
    nvinfer_engine_bind_sequence(nullptr, 1);
    nvinfer_engine_set_raw_output_callback(nullptr, nullptr, nullptr);
    nvinfer_engine_bind_classifier_roi(nullptr, nullptr);
    nvinfer_engine_bind_tensor_transform(nullptr, 1.f, 1.f, 0.f, 0.f);
    CHECK(nvinfer_engine_note_device_surface(nullptr, 0) == 0, "note_dev_surf null");
    NvBufSurface bad_s = {};
    bad_s.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurfaceParams sp0 = {};
    sp0.dataPtr = &v;
    bad_s.surfaceList = &sp0;
    bad_s.batchSize = 1;
    CHECK(nvinfer_engine_note_device_surface(&bad_s, 2) == 0, "note_dev_surf idx>=batch");
    g_fake_surf_map_cuda = 1;
    CHECK(nvinfer_engine_note_device_surface(&bad_s, 0) == 1, "note_dev_surf ok (858-862)");
    g_fake_surf_map_cuda = 0;
    CHECK(nvinfer_engine_open(nullptr) == nullptr, "engine_open null");
    CHECK(!nvinfer_engine_ready(nullptr), "engine_ready null");
    CHECK(!nvinfer_engine_primary_batch_supported(nullptr, &bad_s), "primary_supported null");

    /* Tensor pool edge cases (252, 300, 302-303, 307) */
    CHECK(nvinfer_tensor_pool_new(0, FALSE) == nullptr, "pool size 0");
    NvInferTensorPool *pool = nvinfer_tensor_pool_new(1, FALSE);
    CHECK(pool != nullptr, "pool size 1");
    nvinfer_tensor_pool_release(pool, nullptr);
    NvDsInferTensorMeta *m1 = nvinfer_tensor_pool_acquire(pool);
    CHECK(m1 != nullptr, "pool acquire 1");
    CHECK(nvinfer_tensor_pool_acquire(pool) == nullptr, "pool exhausted");
    nvinfer_tensor_pool_release(pool, m1);
    nvinfer_tensor_pool_release(pool, m1); /* double release -> line 307 */
    NvDsInferTensorMeta *unpooled = nvinfer_tensor_pool_acquire(nullptr);
    nvinfer_tensor_pool_release(pool, unpooled); /* wrong pool -> 302-303 */
    nvinfer_tensor_pool_free(pool);

    /* nvinfer_preproc_subtract_mean_file (365, 370-373, 378-380) */
    float mf_buf[4] = {1.f, 2.f, 3.f, 4.f};
    CHECK(!nvinfer_preproc_subtract_mean_file(nullptr, 0, 1, 2, 2, 0, "/x"), "mean null dst");
    CHECK(!nvinfer_preproc_subtract_mean_file(mf_buf, 0, 1, 2, 2, 0, "/nonexistent_mean_xyz.bin"),
          "mean missing file");
    std::string short_mean = write_temp_bytes(".bin", mf_buf, sizeof(float));
    CHECK(!nvinfer_preproc_subtract_mean_file(mf_buf, 0, 1, 2, 2, 0, short_mean.c_str()),
          "mean short file");
    unlink(short_mean.c_str());
    std::string full_mean = write_temp_bytes(".bin", mf_buf, sizeof(mf_buf));
#ifdef MAINSTREAM_HAVE_HIP
    g_fake_preproc_hip_mean_rc = 1;
    CHECK(nvinfer_preproc_subtract_mean_file(mf_buf, 1, 1, 2, 2, 0, full_mean.c_str()),
          "mean device ok");
    g_fake_preproc_hip_mean_rc = -1;
    CHECK(!nvinfer_preproc_subtract_mean_file(mf_buf, 1, 1, 2, 2, 0, full_mean.c_str()),
          "mean device fail");
    g_fake_preproc_hip_mean_rc = 0;
#endif
    unlink(full_mean.c_str());

    /* nvinfer_tensor_meta_fill faults (182-183, 194, 353, 477, 486, 489, 516-588) */
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 1;
    cfg.max_gpu_mem_per = 50.f;
    NvDsInferTensorMeta *tm = nullptr;
    CHECK(!nvinfer_tensor_meta_fill(nullptr, nullptr, nullptr, 0, &tm), "fill null");

    float tvals[4] = {1.f, 2.f, 3.f, 4.f};
    int64_t sh_bad_dtype[2] = {1, 4};
    ProviderTensor pt = {};
    pt.name = "o";
    pt.ptr = tvals;
    pt.shape = sh_bad_dtype;
    pt.shape_len = 2;
    pt.data_type = static_cast<ProviderDataType>(99); /* unknown dtype -> 182-183 */
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill bad dtype");

    int64_t sh_zero[2] = {1, 0};
    pt.data_type = NV_PROV_FLOAT;
    pt.shape = sh_zero;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill zero dim (194)");

    /* shape_len > NVDSINFER_MAX_DIMS + 1 (477) */
    int64_t sh_too_many[NVDSINFER_MAX_DIMS + 2];
    for (int i = 0; i < NVDSINFER_MAX_DIMS + 2; i++)
        sh_too_many[i] = 1;
    pt.shape = sh_too_many;
    pt.shape_len = NVDSINFER_MAX_DIMS + 2;
    NvInferTensorPool *pool2 = nvinfer_tensor_pool_new(2, FALSE);
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm),
          "fill >MAX_DIMS+1 pooled (477,537-538)");
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm),
          "fill >MAX_DIMS+1 unpooled (540-541)");

    /* num_dims > NVDSINFER_MAX_DIMS when leading_batch == 0 (486) */
    int64_t sh_nolead[NVDSINFER_MAX_DIMS + 1];
    sh_nolead[0] = 2;
    for (int i = 1; i < NVDSINFER_MAX_DIMS + 1; i++)
        sh_nolead[i] = 1;
    pt.shape = sh_nolead;
    pt.shape_len = NVDSINFER_MAX_DIMS + 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill num_dims>MAX_DIMS (486)");

    /* leading_batch && shape_len == 1 (489) */
    int64_t sh_1d[1] = {1};
    pt.shape = sh_1d;
    pt.shape_len = 1;
    CHECK(nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm) && tm != nullptr,
          "fill 1D batch (489)");
    nvinfer_tensor_pool_release(pool2, tm);

    /* Pool exhausted (519-520) */
    NvDsInferTensorMeta *hold1 = nvinfer_tensor_pool_acquire(pool2);
    NvDsInferTensorMeta *hold2 = nvinfer_tensor_pool_acquire(pool2);
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm), "fill pool exhausted (519-520)");
    nvinfer_tensor_pool_release(pool2, hold1);
    nvinfer_tensor_pool_release(pool2, hold2);

    /* g_try_malloc fail (571-575) */
    g_fail_try_malloc_at = 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm), "fill host malloc fail pooled");
    g_fail_try_malloc_at = 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill host malloc fail unpooled");

#ifdef MAINSTREAM_HAVE_HIP
    g_sim_hip = 1;
    pt.device = 1;
    /* hipMemGetInfo fail -> gpu_bytes_allowed FALSE (353, 551-557) */
    g_hip_fail_meminfo = 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm), "fill meminfo fail pooled");
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill meminfo fail unpooled");
    g_hip_fail_meminfo = 0;

    /* hipMemcpy D2D fail freeing dev (551-552) */
    g_hip_fail_memcpy_at = 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm), "fill d2d fail pooled");
    g_hip_fail_memcpy_at = 1;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill d2d fail unpooled");

    /* hipMemcpy D2H fail (584-588) */
    g_hip_fail_memcpy_at = 2; /* 1st is D2D, 2nd is D2H */
    CHECK(!nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm), "fill d2h fail pooled");
    g_hip_fail_memcpy_at = 2;
    CHECK(!nvinfer_tensor_meta_fill(&cfg, nullptr, &pt, 1, &tm), "fill d2h fail unpooled");

    /* device success + tensor_meta_copy with D2D fail (462-463) + tensor_meta_release pooled (427)
     */
    CHECK(nvinfer_tensor_meta_fill(&cfg, pool2, &pt, 1, &tm) && tm != nullptr, "fill dev ok");
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(bm);
    um->user_meta_data = tm;
    /* Trigger attach_tensor_meta via a real engine to get copy_func / release_func pointers */
    nvinfer_tensor_pool_release(pool2, tm);
    nvds_destroy_batch_meta(bm);
    g_sim_hip = 0;
#endif
    nvinfer_tensor_pool_free(pool2);

    /* nvinfer_host_output_floats edge cases (2348, 2350, 2363, 2366, 2433-2435) */
    size_t nelem = 0;
    void *hold = nullptr;
    CHECK(nvinfer_host_output_floats(nullptr, &nelem, &hold) == nullptr, "host_floats null");
    pt.ptr = nullptr;
    CHECK(nvinfer_host_output_floats(&pt, &nelem, &hold) == nullptr, "host_floats bad tensor");
    /* HALF subnormal (0x0001), Inf (0x7c00), NaN (0x7e00), normal (0x3c00) */
    uint16_t halfs[4] = {0x0001u, 0x7c00u, 0x7e00u, 0x3c00u};
    int64_t sh4[1] = {4};
    pt.ptr = halfs;
    pt.shape = sh4;
    pt.shape_len = 1;
    pt.device = 0;
    pt.data_type = NV_PROV_HALF;
    const float *hf = nvinfer_host_output_floats(&pt, &nelem, &hold);
    CHECK(hf != nullptr && nelem == 4 && std::isinf(hf[1]) && std::isnan(hf[2]),
          "half sub/inf/nan");
    g_free(hold);
#ifdef MAINSTREAM_HAVE_HIP
    g_sim_hip = 1;
    g_hip_fail_memcpy_at = 1;
    pt.device = 1;
    CHECK(nvinfer_host_output_floats(&pt, &nelem, &hold) == nullptr, "host_out_raw hipMemcpy fail");
    const float *dev_hf = nvinfer_host_output_floats(&pt, &nelem, &hold);
    CHECK(dev_hf != nullptr && nelem == 4, "host_out_raw device ok (2399)");
    g_free(hold);
    g_sim_hip = 0;
#endif

    /* Evidence paths (949, 959, 962, 988, 993-1001) */
    unsetenv("MAINSTREAM_643_EVIDENCE");
    nvinfer_evidence_arm_boxes(TRUE);
    nvinfer_evidence_arm_boxes(TRUE); /* truncates existing ev_boxes -> line 949 */
    int shape4[4] = {1, 3, 2, 2};
    nvinfer_engine_note_preprocess_consumption(mf_buf, 0, 1, 2, 2, "in", shape4, 4, 0, 1, 0, 0, 0,
                                               2, 2, 1, TRUE); /* unset env -> 988 */
    setenv("MAINSTREAM_643_EVIDENCE", "", 1);
    nvinfer_engine_note_preprocess_consumption(mf_buf, 0, 1, 2, 2, "in", shape4, 4, 0, 1, 0, 0, 0,
                                               2, 2, 1, TRUE); /* empty path -> 959 */
    setenv("MAINSTREAM_643_EVIDENCE", "/nonexistent_dir_xyz/ev.jsonl", 1);
#ifdef MAINSTREAM_HAVE_HIP
    g_sim_hip = 1;
    nvinfer_engine_note_preprocess_consumption(mf_buf, 1, 1, 2, 2, "in", shape4, 4, 0, 1, 0, 0, 0,
                                               2, 2, 1,
                                               TRUE); /* device ok (1001) + fopen fail (962) */
    g_hip_fail_memcpy_at = 1;
    nvinfer_engine_note_preprocess_consumption(mf_buf, 1, 1, 2, 2, "in", shape4, 4, 0, 1, 0, 0, 0,
                                               2, 2, 1, TRUE); /* device memcpy fail (993-998) */
    g_sim_hip = 0;
#endif
    nvinfer_evidence_arm_boxes(FALSE);
    unsetenv("MAINSTREAM_643_EVIDENCE");
    nvinfer_cfg_clear(&cfg);
}

/* Group 2: protobuf parser, engine_open/close, ORT probe, warmup, timing */
void test_group2_open_close_pb()
{
    reset_hooks();
    mock_reset();

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 1;
    cfg.infer_c = 3;
    cfg.infer_h = 4;
    cfg.infer_w = 4;

    /* parse-bbox-func-name / parse-classifier-func-name without custom-lib-path (3019, 3029) */
    g_strlcpy(cfg.parse_bbox_func_name, "Foo", sizeof cfg.parse_bbox_func_name);
    g_strlcpy(cfg.parse_classifier_func_name, "Bar", sizeof cfg.parse_classifier_func_name);
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "missing custom-lib-path");
    cfg.parse_bbox_func_name[0] = 0;
    cfg.parse_classifier_func_name[0] = 0;

    /* Missing classifier / seg / mask symbols with custom-lib-path (3025, 3034, 3039) */
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 1;
    g_strlcpy(cfg.parse_classifier_func_name, "NoSuchSym", sizeof cfg.parse_classifier_func_name);
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    nvinfer_engine_close(e); /* plugin loaded makes it dummy ready */
    cfg.parse_classifier_func_name[0] = 0;
    cfg.network_type = 2;
    g_strlcpy(cfg.parse_segmentation_func_name, "NoSuchSym",
              sizeof cfg.parse_segmentation_func_name);
    e = nvinfer_engine_open(&cfg);
    nvinfer_engine_close(e);
    cfg.parse_segmentation_func_name[0] = 0;
    cfg.network_type = 3;
    g_strlcpy(cfg.parse_bbox_instance_mask_func_name, "NoSuchSym",
              sizeof cfg.parse_bbox_instance_mask_func_name);
    e = nvinfer_engine_open(&cfg);
    nvinfer_engine_close(e);
    cfg.parse_bbox_instance_mask_func_name[0] = 0;
    cfg.custom_lib_path[0] = 0;
    cfg.network_type = 0;

    /* Warmup with dummy engine -> fails (2773-2775) */
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);
    cfg.warmup_engine = TRUE;
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "warmup on dummy fails");
    cfg.custom_lib_path[0] = 0;

    /* Warmup when provider_run fails (2783-2785) */
    std::string onnx = write_temp_str(".onnx", "fake");
    g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);
    g_mock.accept_input = "no_match_name";
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "warmup infer fail");
    g_mock.accept_input = nullptr;
    cfg.warmup_engine = FALSE;

    /* NvDsInferParseCustomYoloOriginal forces FP32 (3148) + int8-calib ignored in FP32 (3165)
     * + tensor_meta_pool_size > 0 (2760) */
    cfg.network_mode = 2;
    cfg.tensor_meta_pool_size = 2;
    g_fake_compile_target = 1;
    g_strlcpy(cfg.int8_calib_file, "/tmp/ignored.calib", sizeof cfg.int8_calib_file);
    g_strlcpy(cfg.parse_bbox_func_name, "NvDsInferParseCustomYoloOriginal",
              sizeof cfg.parse_bbox_func_name);
    e = nvinfer_engine_open(&cfg);
    CHECK(e != nullptr, "YoloOriginal FP32 + pool + ignored calib + compile_target (2726)");
    g_fake_compile_target = 0;
    nvinfer_engine_close(e);
    cfg.parse_bbox_func_name[0] = 0;
    cfg.tensor_meta_pool_size = 0;

    /* INT8 calibration rejected (3156-3160) */
    cfg.network_mode = 1;
    g_fail_int8_calib = 1;
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "int8 calib rejected");
    g_fail_int8_calib = 0;
    cfg.int8_calib_file[0] = 0;
    cfg.network_mode = 0;

    /* provider_create fail (3238-3239) */
    g_fail_provider_create = 1;
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "provider_create fail");
    g_fail_provider_create = 0;

    /* try_ort_migraphx v1 and v2 (2732-2737, 3230) */
    g_mock.fail_precision = NV_PROV_FP32;
    g_mock_ort_dl = 1;
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "ORT EP v1 probe");
    g_mock_ort_dl = 2;
    CHECK(nvinfer_engine_open(&cfg) == nullptr, "ORT EP v2 probe");
    g_mock_ort_dl = 0;
    g_mock.fail_precision = -1;

    /* nvinfer_write_engine_file unreadable onnx? Covered if onnx deleted between parse & write,
     * or empty onnx? Actually write_engine_file checks g_file_get_contents(onnx_file);
     * engine_file pointing to unwritable dir hits migraphx_opened fail, and for line 2751
     * we test via a nonexistent onnx with compile ok? Wait: mock parse checks fopen(onnx).
     * Instead make onnx a directory? No, fopen on dir succeeds on Linux, g_file_get_contents fails!
     */
    {
        NvInferCfg dcfg;
        nvinfer_cfg_init(&dcfg);
        dcfg.batch_size = 1;
        dcfg.infer_c = 3;
        dcfg.infer_h = 4;
        dcfg.infer_w = 4;
        g_strlcpy(dcfg.onnx_file, "/tmp", sizeof dcfg.onnx_file);
        g_strlcpy(dcfg.engine_file, "/tmp/nvinfer_eng_dir_test.mxr", sizeof dcfg.engine_file);
        CHECK(nvinfer_engine_open(&dcfg) == nullptr,
              "write_engine_file unreadable dir onnx (2751)");
        unlink("/tmp/nvinfer_eng_dir_test.mxr");
        nvinfer_cfg_clear(&dcfg);
    }

    /* Synthetic ONNX protobuf coverage:
     * 1. Rank-5 sequence ONNX with input_tensor_meta=1 and infer_h/w=0 (3061-3072) + extra wire 1/5
     * (2822-2831)
     * 2. Rank-4 static ONNX with infer_h/w=0 and network_input_order=1 (3090-3093)
     * 3. Malformed protobufs: truncated varint (2805, 2813), truncated wire 1 (2823),
     *    truncated wire 5 (2829), missing field (2863), malformed dim (2878),
     *    malformed shape (2912), nonexistent file (2894) */
    {
        auto pb5 = make_onnx_with_dims({1, 3, 4, 8, 8}, true);
        std::string p5 = write_temp_bytes(".onnx", pb5.data(), pb5.size());
        NvInferCfg c5;
        nvinfer_cfg_init(&c5);
        c5.batch_size = 1;
        c5.input_tensor_meta = TRUE;
        g_strlcpy(c5.onnx_file, p5.c_str(), sizeof c5.onnx_file);
        NvInferEngine *e5 = nvinfer_engine_open(&c5);
        CHECK(e5 != nullptr, "rank-5 sequence ONNX open (3061-3072)");
        nvinfer_engine_close(e5);
        unlink(p5.c_str());
        nvinfer_cfg_clear(&c5);

        auto pb4 = make_onnx_with_dims({2, 3, 8, 8}, false);
        std::string p4 = write_temp_bytes(".onnx", pb4.data(), pb4.size());
        NvInferCfg c4;
        nvinfer_cfg_init(&c4);
        c4.batch_size = 1;
        c4.network_input_order = 1;
        g_strlcpy(c4.onnx_file, p4.c_str(), sizeof c4.onnx_file);
        NvInferEngine *e4 = nvinfer_engine_open(&c4);
        CHECK(e4 != nullptr, "rank-4 static ONNX NHWC (3090-3093)");
        nvinfer_engine_close(e4);
        unlink(p4.c_str());
        nvinfer_cfg_clear(&c4);

        /* Malformed protobufs (all with infer_h/w=0 so onnx_first_input_dims runs) */
        const std::vector<std::vector<uint8_t>> bad_pbs = {
            /* 0: truncated varint (2805, 2813) */
            {0x80u, 0x80u},
            /* 1: wire=1 truncated (<8 bytes, 2822-2823) */
            {(1u << 3) | 1u, 0, 1, 2},
            /* 2: wire=5 truncated (<4 bytes, 2828-2829) */
            {(1u << 3) | 5u, 0, 1},
            /* 3: valid message without field 7 (2863) */
            {(1u << 3) | 0u, 1u},
            /* 4: field 7 -> graph -> input -> type -> tensor -> shape with malformed dim (2878) +
               truncated shape (2912) */
            []() {
                /* dim with truncated varint */
                std::vector<uint8_t> bad_dim = {0x80u};
                std::vector<uint8_t> shape;
                pb_add_msg(shape, 1, bad_dim);
                /* plus truncated wire=5 at end of shape -> hits 2912 */
                shape.push_back((2u << 3) | 5u);
                shape.push_back(0);
                std::vector<uint8_t> tensor, type, input, graph, model;
                pb_add_msg(tensor, 2, shape);
                pb_add_msg(type, 1, tensor);
                pb_add_msg(input, 2, type);
                pb_add_msg(graph, 11, input);
                pb_add_msg(model, 7, graph);
                return model;
            }(),
        };
        for (const auto &pb : bad_pbs) {
            std::string bp = write_temp_bytes(".onnx", pb.data(), pb.size());
            NvInferCfg bc;
            nvinfer_cfg_init(&bc);
            bc.batch_size = 1;
            g_strlcpy(bc.onnx_file, bp.c_str(), sizeof bc.onnx_file);
            NvInferEngine *be = nvinfer_engine_open(&bc);
            nvinfer_engine_close(be);
            unlink(bp.c_str());
            nvinfer_cfg_clear(&bc);
        }
        /* Nonexistent ONNX with infer_h/w=0 (hits 2894) */
        NvInferCfg nc;
        nvinfer_cfg_init(&nc);
        nc.batch_size = 1;
        g_strlcpy(nc.onnx_file, "/nonexistent_onnx_xyz.onnx", sizeof nc.onnx_file);
        CHECK(nvinfer_engine_open(&nc) == nullptr, "nonexistent onnx (2894)");
        nvinfer_cfg_clear(&nc);
    }

    unlink(onnx.c_str());
    nvinfer_cfg_clear(&cfg);
}

/* Group 3: Preprocessing, ROI gather, HIP preproc, device frame view, sampling, mean file */
void test_group3_preproc_and_sampling()
{
    reset_hooks();
    mock_reset();
    float cls_out[2] = {0.2f, 0.9f};
    int64_t sh2[2] = {1, 2};
    mock_output("prob", sh2, 2, cls_out, sizeof cls_out, NV_PROV_FLOAT);

    std::string onnx = write_temp_str(".onnx", "fake");
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 1;
    cfg.network_type = 1;
    cfg.infer_c = 3;
    cfg.infer_h = 4;
    cfg.infer_w = 4;
    g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

    /* 1. Extreme NV12 values (clampu8 <0 and >255, clampi lo/hi), bilinear RGB + BGR (1610-1612) */
    cfg.scaling_compute_hw = 2; /* CPU */
    cfg.scaling_filter = 1;     /* bilinear */
    cfg.color_format = 1;       /* BGR */
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    CHECK(e != nullptr, "open CPU BGR bilinear");

    GstBuffer *nv12_buf = nullptr;
    GstVideoFrame nv12_vf = make_video_frame(GST_VIDEO_FORMAT_NV12, 8, 8, &nv12_buf);
    /* Fill Y=0, U=255, V=255 in half and Y=255, U=255, V=255 in other half -> hits clampu8 <0 and
     * >255 */
    {
        auto *y = static_cast<uint8_t *>(GST_VIDEO_FRAME_PLANE_DATA(&nv12_vf, 0));
        auto *uv = static_cast<uint8_t *>(GST_VIDEO_FRAME_PLANE_DATA(&nv12_vf, 1));
        int yp = GST_VIDEO_FRAME_PLANE_STRIDE(&nv12_vf, 0);
        int uvp = GST_VIDEO_FRAME_PLANE_STRIDE(&nv12_vf, 1);
        for (int r = 0; r < 8; r++)
            std::memset(y + r * yp, r < 4 ? 0 : 255, 8);
        for (int r = 0; r < 4; r++)
            std::memset(uv + r * uvp, 255, 8);
    }
    NvDsFrameMeta *fm = nullptr;
    NvDsBatchMeta *bm = make_batch_with_frame(&fm, 8, 8);
    CHECK(nvinfer_engine_infer_frame(e, &nv12_vf, fm, bm), "NV12 bilinear BGR clampu8");

    /* I420 format -> hits sample_rgb fallback *r=*g=*b=0 (1116) */
    GstBuffer *i420_buf = nullptr;
    GstVideoFrame i420_vf = make_video_frame(GST_VIDEO_FORMAT_I420, 8, 8, &i420_buf);
    CHECK(nvinfer_engine_infer_frame(e, &i420_vf, fm, bm), "I420 sample_rgb fallback (1116)");

    /* Synthetic 0x0 frame -> hits frame_w/h < 1 (1457, 1459) and roi_w/h <= 0 (1461-1464) */
    GstVideoFrame zero_vf = i420_vf;
    zero_vf.info.width = 0;
    zero_vf.info.height = 0;
    CHECK(nvinfer_engine_infer_frame(e, &zero_vf, fm, bm),
          "0x0 frame clamp (1457, 1459, 1461-1464)");

    /* ROI clamping on infer_object: x<0, y<0, x>=fw, y>=fh, x+w>fw, y+h>fh, w<1, h<1 */
    /* Direct call via bound? No, infer_object clamps x0/x1 to [0,fw], wait: preproc_roi_frame
     * lines 1467-1485 can be hit if vf has smaller width than frame or negative roi:
     * Wait: infer_object computes rx = (int)x0 >= 0, rw = ceil(x1) - rx <= fw - rx!
     * How can preproc_roi_frame see roi_x < 0 or roi_x >= frame_w? When preproc_surf has smaller
     * width than vf? Look at infer_object lines 4395-4431: fw comes from preproc_surf!
     * Wait: if preproc_surf has width=8 and vf has width=4? No, if preproc_surf != NULL,
     * preproc_roi uses preproc_surf! What if preproc_surf->memType == NVBUF_MEM_SYSTEM?
     * Then infer_object takes fw = preproc_surf->width (e.g. 32), computes rx = 20, rw = 10,
     * and preproc_roi sees memType != CUDA_DEVICE so uses vf (width=8) -> rx >= frame_w (1475),
     * rx + rw > frame_w (1479)! */
    NvBufSurface sys_s = {};
    NvBufSurfaceParams sys_sp = {};
    sys_sp.width = 32;
    sys_sp.height = 32;
    sys_s.memType = NVBUF_MEM_SYSTEM;
    sys_s.batchSize = 1;
    sys_s.numFilled = 1;
    sys_s.surfaceList = &sys_sp;
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
    obj->unique_component_id = 1;
    obj->class_id = 0;
    obj->rect_params = {20.f, 20.f, 12.f, 12.f, 0, {}, 0, 0, {}, 0, 0, 0};
    nvds_add_obj_meta_to_frame(fm, obj, nullptr);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvinfer_engine_bind_surface(e, &sys_s, 0);
    CHECK(nvinfer_engine_infer_object(e, &i420_vf, fm, bm, obj),
          "roi_x/y >= frame_w/h (1475,1477,1479,1481)");
    nvinfer_engine_bind_surface(e, nullptr, 0);
    fm->source_frame_width = 8;
    fm->source_frame_height = 8;
    nvinfer_engine_close(e);

    /* 2. Mean file fail on host (412-416, 1510, 1632) and on device (1520) + valid mean file (418)
     */
    {
        NvInferCfg mcfg = cfg;
        mcfg.scaling_compute_hw = 2;
        g_strlcpy(mcfg.mean_file, "/nonexistent_mean_xyz.bin", sizeof mcfg.mean_file);
        NvInferEngine *me = nvinfer_engine_open(&mcfg);
        CHECK(!nvinfer_engine_infer_frame(me, &nv12_vf, fm, bm),
              "host CPU mean fail (412-416, 1632)");
        nvinfer_engine_close(me);

        /* ROI gather path with failing mean file (1510) */
        mcfg.scaling_compute_hw = 0;
        me = nvinfer_engine_open(&mcfg);
        GstBuffer *rgba_buf = nullptr;
        GstVideoFrame rgba_vf = make_video_frame(GST_VIDEO_FORMAT_RGBA, 8, 8, &rgba_buf);
        CHECK(!nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm), "roi_gather mean fail (1510)");

        /* Valid mean file (418) */
        std::vector<float> good_mean(3 * 4 * 4, 0.1f);
        std::string gmp =
            write_temp_bytes(".bin", good_mean.data(), good_mean.size() * sizeof(float));
        g_strlcpy(mcfg.mean_file, gmp.c_str(), sizeof mcfg.mean_file);
        nvinfer_engine_close(me);
        me = nvinfer_engine_open(&mcfg);
        CHECK(nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm), "roi_gather mean ok (418)");
        nvinfer_engine_close(me);
        unlink(gmp.c_str());

        /* try_roi_gather & floats_from_rgba_surface faults (1181, 1244, 1248-1249, 1252-1254,
         * 1272-1274) */
        mcfg.mean_file[0] = 0;
        me = nvinfer_engine_open(&mcfg);
        g_fail_surf_create_at = 1;
        CHECK(nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm), "roi_gather create 1 fail (1244)");
        g_fail_surf_create_at = 2;
        CHECK(nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm),
              "roi_gather create 2 fail (1248-1249)");
        for (int fail_at = 1; fail_at <= 5; fail_at++) {
            g_fail_surf_map_at = fail_at;
            CHECK(nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm),
                  "roi_gather / floats_from_rgba map fail (1175,1252-1254)");
        }
        g_fail_surf_map_at = 0;
        g_fail_roi_gather = 1;
        CHECK(nvinfer_engine_infer_frame(me, &rgba_vf, fm, bm), "nvds_roi_gather fail (1272-1274)");
        g_fail_roi_gather = 0;
        nvinfer_engine_close(me);
        gst_video_frame_unmap(&rgba_vf);
        gst_buffer_unref(rgba_buf);
    }

    /* 3. try_frame_hip, fill_device_frame_view, preproc_roi (1348, 1352, 1356, 1365, 1377-1378,
     * 1393, 1405-1444, 1520, 1531) */
#ifdef MAINSTREAM_HAVE_HIP
    {
        g_sim_hip = 1;
        g_fake_preproc_hip_avail = 1;
        g_fake_preproc_hip_rc = 1;

        NvInferCfg hcfg = cfg;
        hcfg.scaling_compute_hw = 0;
        hcfg.auto_inc_mem = FALSE;
        hcfg.n_offsets = 3;
        hcfg.offsets[0] = 1.f;
        hcfg.offsets[1] = 2.f;
        hcfg.offsets[2] = 3.f;
        hcfg.max_gpu_mem_per = 50.f;
        NvInferEngine *he = nvinfer_engine_open(&hcfg);

        /* gpu_bytes_allowed fail in try_frame_hip (1338) */
        g_hip_fail_meminfo = 1;
        CHECK(nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm),
              "try_frame_hip gpu_bytes fail (1338)");
        g_hip_fail_meminfo = 0;
        /* hipMalloc fail (1356) */
        g_hip_fail_malloc_at = 1;
        CHECK(nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm),
              "try_frame_hip hipMalloc fail -> CPU fallback (1356)");
        /* preproc_hip_dst fail (1365) */
        g_fake_preproc_hip_rc = -1;
        CHECK(nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm),
              "try_frame_hip preproc fail -> CPU fallback (1365)");
        g_fake_preproc_hip_rc = 1;
        /* hip success with 3 offsets (1301, 1303, 1305) */
        CHECK(nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm), "try_frame_hip ok + offsets");
        nvinfer_engine_close(he);

        /* scaling_compute_hw=1 (HIP-only) with HIP unavailable -> line 1510! */
        hcfg.scaling_compute_hw = 1;
        hcfg.max_gpu_mem_per = 0.f;
        he = nvinfer_engine_open(&hcfg);
        g_fake_preproc_hip_avail = -1;
        CHECK(!nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm),
              "scaling_compute_hw=1 no CPU fallback (1510)");
        g_fake_preproc_hip_avail = 1;
        nvinfer_engine_close(he);
        hcfg.scaling_compute_hw = 0;

        /* try_frame_hip buffer growth via defer_hw (infer_h/w==0): auto_inc_mem=0 (1336) &
         * auto_inc_mem=1 (1340) */
        {
            GstBuffer *nv12_big_buf = nullptr;
            GstVideoFrame nv12_big_vf =
                make_video_frame(GST_VIDEO_FORMAT_NV12, 16, 16, &nv12_big_buf);
            std::vector<float> bt4(3 * 4 * 4, 0.f);
            for (int auto_inc = 0; auto_inc <= 1; auto_inc++) {
                NvInferCfg gcfg;
                nvinfer_cfg_init(&gcfg);
                gcfg.batch_size = 1;
                gcfg.network_type = 1;
                gcfg.input_tensor_meta = TRUE;
                gcfg.auto_inc_mem = auto_inc ? TRUE : FALSE;
                g_strlcpy(gcfg.onnx_file, onnx.c_str(), sizeof gcfg.onnx_file);
                NvInferEngine *ge = nvinfer_engine_open(&gcfg);
                nvinfer_engine_bind_tensor(ge, bt4.data(), 0, 3, 4, 4, 0, 0, 16, 16);
                CHECK(nvinfer_engine_infer_frame(ge, nullptr, fm, bm), "defer_hw compile");
                nvinfer_engine_bind_tensor(ge, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
                CHECK(nvinfer_engine_infer_frame(ge, &nv12_vf, fm, bm), "try_frame_hip 8x8 alloc");
                CHECK(nvinfer_engine_infer_frame(ge, &nv12_big_vf, fm, bm),
                      "try_frame_hip 16x16 grow (1336/1340)");
                nvinfer_engine_close(ge);
                nvinfer_cfg_clear(&gcfg);
            }
            gst_video_frame_unmap(&nv12_big_vf);
            gst_buffer_unref(nv12_big_buf);
        }

        /* Device mean file fail (1520) */
        g_strlcpy(hcfg.mean_file, "/nonexistent_dev_mean.bin", sizeof hcfg.mean_file);
        he = nvinfer_engine_open(&hcfg);
        CHECK(!nvinfer_engine_infer_frame(he, &nv12_vf, fm, bm), "try_frame_hip mean fail (1520)");
        nvinfer_engine_close(he);
        hcfg.mean_file[0] = 0;

        /* fill_device_frame_view & preproc_roi faults */
        he = nvinfer_engine_open(&hcfg);
        uint8_t dev_px[64] = {};
        NvBufSurface dev_s = {};
        NvBufSurfaceParams dev_sp = {};
        dev_sp.width = 8;
        dev_sp.height = 8;
        dev_sp.colorFormat = NVBUF_COLOR_FORMAT_YUV420; /* hits 1377-1378 */
        dev_sp.planeParams.num_planes = 3;
        dev_sp.planeParams.pitch[0] = 8;
        dev_sp.planeParams.pitch[1] = 4;
        dev_sp.planeParams.pitch[2] = 4;
        dev_sp.dataPtr = dev_px;
        dev_s.memType = NVBUF_MEM_CUDA_DEVICE;
        dev_s.batchSize = 1;
        dev_s.numFilled = 1;
        dev_s.surfaceList = &dev_sp;

        /* idx >= batchSize -> fill_device_frame_view fail (1393, 1437) */
        nvinfer_engine_bind_surface(he, &dev_s, 5);
        CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
              "fill_device_frame_view idx>=batch (1393,1437)");

        /* cudaPtr == NULL -> 1410-1412, 1420-1422 */
        g_fake_surf_map_cuda = 1;
        g_fake_surf_map_cuda_null = 1;
        nvinfer_engine_bind_surface(he, &dev_s, 0);
        CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
              "fill_device_frame_view null cudaPtr (1410-1412,1420-1422)");

        /* YUV420 valid cudaPtr -> hits 1377-1378 + src_device=1 CPU fallback refused (1531)! */
        g_fake_surf_map_cuda_null = 0;
        CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
              "YUV420 device -> src_device CPU refuse (1377-1378, 1531)");

        /* NV12 device (1363-1364) + UNKNOWN format (1369-1370, 1385) */
        dev_sp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        dev_sp.planeParams.num_planes = 2;
        CHECK(nvinfer_engine_infer_frame(he, nullptr, fm, bm), "NV12 device ok (1363-1364)");
        dev_sp.colorFormat = NVBUF_COLOR_FORMAT_BGR;
        CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
              "BGR unknown device format (1369-1370, 1385)");

#ifdef MAINSTREAM_HAVE_VA
        /* Real VA/CUDA_DEVICE surface on GPU: turn off simulated HIP so VA/HIP import & destroy use
         * real HIP! Keep g_fake_surf_map_cuda=1 during infer_frame so NvBufSurfaceMapCudaBuffer
         * succeeds without calling nv_va_surface_hip_acquire first, letting fill_device_frame_view
         * hit lines 1392-1393 & 1404! */
        g_sim_hip = 0;
        NvBufSurface *va_s = nullptr;
        NvBufSurfaceCreateParams vcp = {};
        vcp.width = 8;
        vcp.height = 8;
        vcp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        vcp.layout = NVBUF_LAYOUT_PITCH;
        vcp.memType = NVBUF_MEM_CUDA_DEVICE;
        g_fake_surf_map_cuda = 0;
        if (NvBufSurfaceCreate(&va_s, 1, &vcp) == 0 && va_s) {
            g_fake_surf_map_cuda = 1;
            g_fail_va_hip_acquire = 1;
            nvinfer_engine_bind_surface(he, va_s, 0);
            CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
                  "fill_device_frame_view va_hip_acquire fail (1392-1393)");
            g_fail_va_hip_acquire = 2;
            CHECK(!nvinfer_engine_infer_frame(he, nullptr, fm, bm),
                  "fill_device_frame_view va_hip_acquire null ptr (1404)");
            g_fail_va_hip_acquire = 0;
            g_fake_surf_map_cuda = 0;
            nvinfer_engine_bind_surface(he, nullptr, 0);
            NvBufSurfaceDestroy(va_s);
        }
        g_sim_hip = 1;
#endif
        nvinfer_engine_bind_surface(he, nullptr, 0);
        nvinfer_engine_close(he);
        reset_hooks();
    }
#endif

    gst_video_frame_unmap(&nv12_vf);
    gst_buffer_unref(nv12_buf);
    gst_video_frame_unmap(&i420_vf);
    gst_buffer_unref(i420_buf);
    nvds_destroy_batch_meta(bm);
    unlink(onnx.c_str());
    nvinfer_cfg_clear(&cfg);
}

/* Group 4: Decoders (attach_det, YOLO, ResNet, custom parsers, seg, masks, IO faults) */
void test_group4_decoders_and_io()
{
    reset_hooks();
    mock_reset();

    std::string onnx = write_temp_str(".onnx", "fake");
    std::string lbls = write_temp_str(".txt", "car\nperson\n");
    GstBuffer *rgba_buf = nullptr;
    GstVideoFrame rgba_vf = make_video_frame(GST_VIDEO_FORMAT_RGBA, 16, 16, &rgba_buf);

    /* 1. attach_det edge paths + YOLO fallback layouts + evidence boxes */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 0;
        cfg.num_classes = 2;
        cfg.infer_c = 3;
        cfg.infer_h = 16;
        cfg.infer_w = 16;
        cfg.scaling_compute_hw = 2;
        cfg.precluster = 0.2f;
        cfg.postcluster = 0.2f;
        cfg.cluster_mode = 4; /* no clustering */
        cfg.n_labels = 2;
        cfg.labels = g_new0(gchar *, 2);
        cfg.labels[0] = g_strdup("car");
        cfg.labels[1] = g_strdup("person");
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

        /* Layout [1, 5+nc, 2] -> layout_cn=1, has_obj=1 (1855) + labels (1769-1770) + evidence 2
         * boxes (1788-1798) */
        mock_reset();
        float y_cn[7 * 2] = {
            8.f,  8.f,  /* cx */
            8.f,  8.f,  /* cy */
            4.f,  4.f,  /* bw */
            4.f,  4.f,  /* bh */
            0.9f, 0.9f, /* obj */
            0.9f, 0.1f, /* cls 0 */
            0.1f, 0.9f  /* cls 1 */
        };
        int64_t sh_cn[3] = {1, 7, 2};
        mock_output("out", sh_cn, 3, y_cn, sizeof y_cn, NV_PROV_FLOAT);
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        NvDsFrameMeta *fm = nullptr;
        NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);
        nvinfer_evidence_arm_boxes(TRUE);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "YOLO [1,5+nc,N] + labels + ev_boxes");
        nvinfer_evidence_arm_boxes(FALSE);

        /* Layout fallback d1 > 4 && d2 > 4 && d1 < d2 (1825-1829): nc=2 so 4+nc=6, use [1, 8, 9] */
        mock_reset();
        std::vector<float> y_fb1(8 * 9, 0.f);
        int64_t sh_fb1[3] = {1, 8, 9};
        mock_output("out", sh_fb1, 3, y_fb1.data(), y_fb1.size() * sizeof(float), NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "YOLO fallback d1<d2 (1825-1829)");

        /* Layout fallback d2 > 4 (1833-1836): [1, 2, 8] */
        mock_reset();
        std::vector<float> y_fb2(2 * 8, 0.f);
        int64_t sh_fb2[3] = {1, 2, 8};
        mock_output("out", sh_fb2, 3, y_fb2.data(), y_fb2.size() * sizeof(float), NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "YOLO fallback d2>4 (1833-1836)");

        /* Small dims returning early (1841): [1, 2, 2] */
        mock_reset();
        float y_sm[4] = {};
        int64_t sh_sm[3] = {1, 2, 2};
        mock_output("out", sh_sm, 3, y_sm, sizeof y_sm, NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "YOLO small dims (1841)");

        /* attach_det: non-finite coords (1673-1674), roi_top >= roi_bottom (1702),
         * box outside ROI with crop_objects_to_roi_boundary=1 (1707) */
        mock_reset();
        float y_nan[6 * 2] = {NAN, 8.f, 8.f, 50.f, 4.f, 4.f, 4.f, 4.f, 0.9f, 0.9f, 0.1f, 0.1f};
        int64_t sh_nan[3] = {1, 6, 2};
        mock_output("out", sh_nan, 3, y_nan, sizeof y_nan, NV_PROV_FLOAT);
        nvinfer_engine_close(e);
        cfg.crop_objects_to_roi_boundary = TRUE;
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_det NaN (1673-1674) + outside ROI (1707)");
        nvinfer_engine_close(e);

        cfg.roi_top_offset = 10;
        cfg.roi_bottom_offset = 10; /* 10 >= 16-10 -> line 1702 */
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_det roi_top>=roi_bottom (1702)");
        nvinfer_engine_close(e);

        /* attach_det with class_id >= NVINFER_CFG_MAX_CLASS_IDS (64) -> hits NULL ternary arm at
         * 1640 & 1715! */
        cfg.roi_top_offset = 0;
        cfg.roi_bottom_offset = 0;
        cfg.network_type = 100;
        mock_reset();
        float t100_box[6] = {2.f, 2.f, 6.f, 6.f, 0.9f, 500.f};
        int64_t sh_t100[2] = {1, 6};
        mock_output("det6", sh_t100, 2, t100_box, sizeof t100_box, NV_PROV_FLOAT);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_det cls>=MAX_CLASS_IDS (1640, 1715)");
        nvinfer_engine_close(e);
        nvds_destroy_batch_meta(bm);
        nvinfer_cfg_clear(&cfg);
    }

    /* 2. ResNet pair edge paths (1945, 1951, 1964-1966, 1974, 1976, 1998, 2008) */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 0;
        cfg.num_classes = 1;
        cfg.infer_c = 3;
        cfg.infer_h = 16;
        cfg.infer_w = 16;
        cfg.scaling_compute_hw = 2;
        cfg.precluster = 0.2f;
        cfg.cluster_mode = 4;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        NvDsFrameMeta *fm = nullptr;
        NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);

        /* Bad rank (1945) */
        mock_reset();
        float d2[4] = {0.9f, 0.f, 0.f, 0.f};
        int64_t sh_r2[2] = {1, 4};
        mock_output("output_cov", sh_r2, 2, d2, sizeof d2, NV_PROV_FLOAT);
        mock_output("output_bbox", sh_r2, 2, d2, sizeof d2, NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "resnet bad rank (1945)");

        /* Bad dims (1951): box channels < classes*4 */
        mock_reset();
        int64_t sh_c[4] = {1, 1, 1, 1};
        int64_t sh_b_bad[4] = {1, 2, 1, 1};
        mock_output("output_cov", sh_c, 4, d2, sizeof(float), NV_PROV_FLOAT);
        mock_output("output_bbox", sh_b_bad, 4, d2, 2 * sizeof(float), NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "resnet bad dims (1951)");

        /* NaN corners (1998) + inverted box right<=left (2008) + sx==0/sy==0 (1974,1976) */
        mock_reset();
        float cov2[2] = {0.9f, 0.9f};
        /* grid=1x2: cell 0 has NaN, cell 1 has x1=15, x2=0 -> right <= left */
        float box2[8] = {NAN, -10.f, 0.f, 0.f, 0.f, -10.f, 0.f, 0.f};
        int64_t sh_cov2[4] = {1, 1, 1, 2};
        int64_t sh_box2[4] = {1, 4, 1, 2};
        mock_output("output_cov", sh_cov2, 4, cov2, sizeof cov2, NV_PROV_FLOAT);
        mock_output("output_bbox", sh_box2, 4, box2, sizeof box2, NV_PROV_FLOAT);
        std::vector<float> btens(3 * 16 * 16, 0.f);
        nvinfer_engine_bind_tensor(e, btens.data(), 0, 3, 16, 16, 0, 0, 16, 16);
        nvinfer_engine_bind_tensor_transform(e, 0.f, 0.f, 0.f, 0.f);
        CHECK(nvinfer_engine_infer_frame(e, nullptr, fm, bm), "resnet NaN + inverted + sx/sy=0");
        nvinfer_engine_bind_tensor(e, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);

        /* Null host floats in resnet (1964-1966): force bad dtype on output_cov */
        mock_reset();
        mock_output("output_cov", sh_cov2, 4, cov2, sizeof cov2, static_cast<ProviderDataType>(99));
        mock_output("output_bbox", sh_box2, 4, box2, sizeof box2, NV_PROV_FLOAT);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "resnet null host floats (1964-1966)");

        nvinfer_engine_close(e);
        nvds_destroy_batch_meta(bm);
        nvinfer_cfg_clear(&cfg);
    }

    /* 3. Custom parsers: bbox, classifier, segmentation, instance-masks (2129-2155, 2455-2519,
     * 3367-3525, 3771, 4529-4536) */
    {
        NvDsFrameMeta *fm = nullptr;
        NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
        obj->unique_component_id = 1;
        obj->class_id = 0;
        obj->rect_params = {0, 0, 8, 8, 0, {}, 0, 0, {}, 0, 0, 0};
        nvds_add_obj_meta_to_frame(fm, obj, nullptr);

        mock_reset();
        float out4[4] = {0.1f, 0.9f, 0.2f, 0.8f};
        int64_t sh4[2] = {1, 4};
        /* Include one invalid-dtype layer to hit host_out_raw NULL skip (2140, 2465, 3417) */
        mock_output("bad", sh4, 2, out4, sizeof out4, static_cast<ProviderDataType>(99));
        mock_output("good", sh4, 2, out4, sizeof out4, NV_PROV_FLOAT);

        /* Custom bbox missing symbol (2129-2131), then ParseBboxFalse (2155), then ParseBboxOk on
         * infer_object (4535-4536) */
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 0;
        cfg.num_classes = 2;
        cfg.infer_c = 3;
        cfg.infer_h = 4;
        cfg.infer_w = 4;
        cfg.scaling_compute_hw = 2;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);
        g_strlcpy(cfg.parse_bbox_func_name, "NoSuchBbox", sizeof cfg.parse_bbox_func_name);
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "custom bbox missing sym (2129-2131)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_bbox_func_name, "ParseBboxFalse", sizeof cfg.parse_bbox_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "custom bbox false + bad layer (2140,2155)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_bbox_func_name, "ParseBboxOk", sizeof cfg.parse_bbox_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "custom bbox on object (4535-4536)");
        nvinfer_engine_close(e);
        cfg.parse_bbox_func_name[0] = 0;

        /* Custom classifier: missing sym (2455-2456), ParseClassifierFalseWithAttr (2519),
         * ParseClassifierOk on primary frame (2505-2513, 3771), and on object with label pool fail
         * (2487) */
        cfg.network_type = 1;
        g_strlcpy(cfg.parse_classifier_func_name, "NoSuchCls",
                  sizeof cfg.parse_classifier_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "custom cls missing sym (2455-2456)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_classifier_func_name, "ParseClassifierFalseWithAttr",
                  sizeof cfg.parse_classifier_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "custom cls false + bad layer (2465,2519)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_classifier_func_name, "ParseClassifierOk",
                  sizeof cfg.parse_classifier_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "custom cls primary (2505-2513,3771)");
        g_fail_acq_lbl_meta = 1;
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "custom cls obj lbl fail (2487)");
        nvinfer_engine_close(e);
        cfg.parse_classifier_func_name[0] = 0;

        /* Custom segmentation: missing sym (3450-3451), ParseSegFalseSwapPmap (3459-3461),
         * ParseSegOk user meta pool fail (3472-3474), ParseSegOk on object (3481, 4529),
         * seg_meta_copy/release with NULL payload (3367, 3390) */
        cfg.network_type = 2;
        g_strlcpy(cfg.parse_segmentation_func_name, "NoSuchSeg",
                  sizeof cfg.parse_segmentation_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "seg missing sym (3450-3451)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_segmentation_func_name, "ParseSegFalseSwapPmap",
                  sizeof cfg.parse_segmentation_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "seg false + bad layer (3417,3459-3461)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_segmentation_func_name, "ParseSegOk",
                  sizeof cfg.parse_segmentation_func_name);
        e = nvinfer_engine_open(&cfg);
        g_fail_acq_user_meta = 1;
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "seg user meta fail (3472-3474)");
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj), "seg on object (3481, 4529)");
        /* Grab seg user meta copy/release and invoke with NULL payload (3367, 3390) */
        if (obj->obj_user_meta_list && obj->obj_user_meta_list->data) {
            auto *um = static_cast<NvDsUserMeta *>(obj->obj_user_meta_list->data);
            NvDsUserMeta empty = *um;
            empty.user_meta_data = nullptr;
            CHECK(um->base_meta.copy_func(&empty, nullptr) == nullptr, "seg_meta_copy null (3390)");
            um->base_meta.release_func(&empty, nullptr); /* seg_meta_free(NULL) -> 3367 */
        }
        nvinfer_engine_close(e);
        cfg.parse_segmentation_func_name[0] = 0;

        /* Custom instance masks: missing sym (3500-3501), ParseMaskFalseWithMask (3509-3511),
         * ParseMaskOkFiltered with sx/sy=0 (3515, 3517, 3522, 3525) and on infer_object (4531) */
        cfg.network_type = 3;
        cfg.precluster = 0.5f;
        g_strlcpy(cfg.parse_bbox_instance_mask_func_name, "NoSuchMask",
                  sizeof cfg.parse_bbox_instance_mask_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "mask missing sym (3500-3501)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_bbox_instance_mask_func_name, "ParseMaskFalseWithMask",
                  sizeof cfg.parse_bbox_instance_mask_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "mask false (3509-3511)");
        nvinfer_engine_close(e);

        g_strlcpy(cfg.parse_bbox_instance_mask_func_name, "ParseMaskOkFiltered",
                  sizeof cfg.parse_bbox_instance_mask_func_name);
        e = nvinfer_engine_open(&cfg);
        std::vector<float> bt4(3 * 4 * 4, 0.f);
        nvinfer_engine_bind_tensor(e, bt4.data(), 0, 3, 4, 4, 0, 0, 16, 16);
        nvinfer_engine_bind_tensor_transform(e, 0.f, 0.f, 0.f, 0.f);
        CHECK(nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "mask filtered + sx/sy=0 (3515-3525)");
        nvinfer_engine_bind_tensor(e, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj), "mask on object (4531)");
        nvinfer_engine_close(e);

        nvds_destroy_batch_meta(bm);
        nvinfer_cfg_clear(&cfg);
    }

    /* 4. Tensor dump / overwrite / raw-output-file-write & attach_tensor_meta faults */
    {
        NvDsFrameMeta *fm = nullptr;
        NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
        obj->unique_component_id = 1;
        obj->class_id = 0;
        obj->rect_params = {0, 0, 8, 8, 0, {}, 0, 0, {}, 0, 0, 0};
        nvds_add_obj_meta_to_frame(fm, obj, nullptr);

        /* Create a read-only temp dir and chdir into it so fopen(..., "wb"/"ab") fails! */
        char cwd[512] = {};
        CHECK(getcwd(cwd, sizeof cwd) != nullptr, "getcwd");
        char ro_dir[] = "/tmp/nvinfer_ro_XXXXXX";
        CHECK(mkdtemp(ro_dir) != nullptr, "mkdtemp");
        char rw_dir[] = "/tmp/nvinfer_rw_XXXXXX";
        CHECK(mkdtemp(rw_dir) != nullptr, "mkdtemp rw");

        mock_reset();
        float out2[2] = {0.1f, 0.9f};
        int64_t sh2[2] = {1, 2};
        mock_output("sub/out", sh2, 2, out2, sizeof out2, NV_PROV_FLOAT);

        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.unique_id = 1;
        cfg.batch_size = 1;
        cfg.network_type = 1;
        cfg.infer_c = 3;
        cfg.infer_h = 4;
        cfg.infer_w = 4;
        cfg.scaling_compute_hw = 2;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

        /* Successful raw_output_file_write & dump_output_tensor with '/' in layer name (660, 758)
         */
        CHECK(chdir(rw_dir) == 0, "chdir rw");
        cfg.raw_output_file_write = TRUE;
        cfg.dump_output_tensor = TRUE;
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_primary_batch_supported(e, nullptr),
              "raw_write disables primary batch");
        NvBufSurface dev_s = {};
        dev_s.memType = NVBUF_MEM_CUDA_DEVICE;
        CHECK(!nvinfer_engine_primary_batch_supported(e, &dev_s),
              "primary_config_supported dump/raw (3830)");
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "raw+dump with slash name (660, 758)");
        nvinfer_engine_close(e);

        /* Now fail fopen by switching to a read-only dir (chmod 0555) — note root ignores chmod,
         * so instead pre-create the target filenames as directories so fopen(..., "wb"/"ab") fails
         * even as root! */
        CHECK(chdir(ro_dir) == 0, "chdir ro");
        mkdir("ip_tensor_dump.bin", 0755);
        mkdir("sub-out_op_tensor.bin", 0755);
        mkdir("gstnvdsinfer_uid-01_layer-images_batch-0000000000_batchsize-01.bin", 0755);
        mkdir("gstnvdsinfer_uid-01_layer-sub_out_batch-0000000000_batchsize-01.bin", 0755);

        /* dump_input_tensor fail (733) */
        cfg.raw_output_file_write = FALSE;
        cfg.dump_output_tensor = FALSE;
        cfg.dump_input_tensor = TRUE;
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "dump_input_tensor fail (733)");
        nvinfer_engine_close(e);
        cfg.dump_input_tensor = FALSE;

        /* raw_output_file_write input fail (2708-2713) */
        cfg.raw_output_file_write = TRUE;
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "raw input write fail (2708-2713)");
        /* Remove input dir so input write succeeds and output write fails (719, 3722, 4499-4504) */
        rmdir("gstnvdsinfer_uid-01_layer-images_batch-0000000000_batchsize-01.bin");
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "raw output write fail frame (719)");
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "raw output write fail obj (4499-4504)");
        nvinfer_engine_close(e);
        cfg.raw_output_file_write = FALSE;

        /* output_tensor_io: dump fail (768, 3741-3748, 4515-4521) */
        cfg.dump_output_tensor = TRUE;
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "dump output fail frame (768,3741-3748)");
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "dump output fail obj (4515-4521)");
        nvinfer_engine_close(e);
        cfg.dump_output_tensor = FALSE;

        /* output_tensor_io: overwrite count mismatch (749), bad output_bytes (753), read fail (775)
         */
        cfg.overwrite_output_tensor = TRUE;
        cfg.n_op_tensor_files = 2;
        cfg.op_tensor_files = g_new0(gchar *, 3);
        cfg.op_tensor_files[0] = g_strdup("/nonexistent_op_xyz.bin");
        cfg.op_tensor_files[1] = g_strdup("/nonexistent_op2_xyz.bin");
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "overwrite count mismatch (749)");
        nvinfer_engine_close(e);

        g_free(cfg.op_tensor_files[1]);
        cfg.op_tensor_files[1] = nullptr;
        cfg.n_op_tensor_files = 1;
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "overwrite read fail (775)");

        mock_reset();
        mock_output("sub/out", sh2, 2, out2, sizeof out2, static_cast<ProviderDataType>(99));
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "output_tensor_io 0 bytes (753)");
        nvinfer_engine_close(e);
        cfg.overwrite_output_tensor = FALSE;

        /* attach_tensor_meta faults: pool & unpooled user_meta fail (633-638), fill fail (627-628),
         * dummy output_tensor_meta fail (621, 3797-3799), object meta_ok fail (4557),
         * tensor_meta_copy/release NULL payload (234, 440) + pooled release (427) */
        mock_reset();
        mock_output("prob", sh2, 2, out2, sizeof out2, NV_PROV_FLOAT);
        cfg.output_tensor_meta = TRUE;
        cfg.tensor_meta_pool_size = 2;
        e = nvinfer_engine_open(&cfg);
        g_fail_acq_user_meta = 1;
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_tensor_meta user fail pooled (633-634)");
        g_fail_try_malloc_at = 1;
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_tensor_meta fill fail (627-628)");
        /* Success -> grab copy/release callbacks to hit 234, 427, 440, 462-463 */
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "attach_tensor_meta pooled ok");
        if (fm->frame_user_meta_list && fm->frame_user_meta_list->data) {
            auto *um = static_cast<NvDsUserMeta *>(fm->frame_user_meta_list->data);
            NvDsUserMeta empty = *um;
            empty.user_meta_data = nullptr;
            CHECK(um->base_meta.copy_func(&empty, nullptr) == nullptr,
                  "tensor_meta_copy null (440)");
            um->base_meta.release_func(&empty, nullptr); /* tensor_meta_free(NULL) -> 234 */
#ifdef MAINSTREAM_HAVE_HIP
            auto *tm = static_cast<NvDsInferTensorMeta *>(um->user_meta_data);
            if (tm && tm->out_buf_ptrs_dev) {
                g_sim_hip = 1;
                int dummy_dev = 1;
                tm->out_buf_ptrs_dev[0] = &dummy_dev;
                g_hip_fail_memcpy_at = 1;
                void *copied = um->base_meta.copy_func(um, nullptr); /* hits 462-463! */
                if (copied) {
                    NvDsUserMeta tmp = *um;
                    tmp.user_meta_data = copied;
                    um->base_meta.release_func(&tmp, nullptr);
                }
                void *copied_ok = um->base_meta.copy_func(um, nullptr); /* hits 457! */
                tm->out_buf_ptrs_dev[0] = nullptr;
                if (copied_ok) {
                    NvDsUserMeta tmp = *um;
                    tmp.user_meta_data = copied_ok;
                    um->base_meta.release_func(&tmp, nullptr);
                }
                g_sim_hip = 0;
            }
#endif
        }
        /* Destroy batch meta BEFORE closing engine so pooled release_func runs (line 427)! */
        nvds_destroy_batch_meta(bm);
        nvinfer_engine_close(e);

        bm = make_batch_with_frame(&fm, 16, 16);
        obj = nvds_acquire_obj_meta_from_pool(bm);
        obj->unique_component_id = 1;
        obj->class_id = 0;
        obj->rect_params = {0, 0, 8, 8, 0, {}, 0, 0, {}, 0, 0, 0};
        nvds_add_obj_meta_to_frame(fm, obj, nullptr);

        cfg.tensor_meta_pool_size = 0;
        e = nvinfer_engine_open(&cfg);
        g_fail_acq_user_meta = 1;
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "attach_tensor_meta user fail unpooled (636-638)");
        g_fail_acq_user_meta = 1;
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "attach_tensor_meta obj fail (4557)");
        nvinfer_engine_close(e);

        /* Dummy engine with output_tensor_meta=1 -> !outputs (621, 3797-3799) */
        cfg.onnx_file[0] = 0;
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "dummy output_tensor_meta fail (621,3797-3799)");
        nvinfer_engine_close(e);

        CHECK(chdir(cwd) == 0, "chdir back");
        /* Clean temp dirs */
        std::string cmd = std::string("rm -rf ") + ro_dir + " " + rw_dir;
        (void)std::system(cmd.c_str());
        nvds_destroy_batch_meta(bm);
        nvinfer_cfg_clear(&cfg);
    }

    gst_video_frame_unmap(&rgba_vf);
    gst_buffer_unref(rgba_buf);
    unlink(onnx.c_str());
    unlink(lbls.c_str());
}

/* Group 5: run_image_shape, run_preprocessed_n 2-input A/B, infer_frame/object/objects faults */
void test_group5_plugin_and_infer_faults()
{
    reset_hooks();
    mock_reset();
    float out2[2] = {0.1f, 0.9f};
    int64_t sh2[2] = {1, 2};
    mock_output("prob", sh2, 2, out2, sizeof out2, NV_PROV_FLOAT);

    void *fh = dlopen(NVINFER_TEST_FAULT_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(fh != nullptr, "dlopen fault lib");
    auto set_mode = reinterpret_cast<void (*)(int)>(dlsym(fh, "fault_plugin_set_mode"));
    auto set_flags = reinterpret_cast<void (*)(int, int, int)>(dlsym(fh, "fault_plugin_set_flags"));
    CHECK(set_mode != nullptr && set_flags != nullptr, "dlsym fault_plugin helpers");
    set_mode(0);
    set_flags(0, 0, 0);

    std::string onnx = write_temp_str(".onnx", "fake");
    GstBuffer *rgba_buf = nullptr;
    GstVideoFrame rgba_vf = make_video_frame(GST_VIDEO_FORMAT_RGBA, 16, 16, &rgba_buf);
    NvDsFrameMeta *fm = nullptr;
    NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
    obj->unique_component_id = 1;
    obj->class_id = 0;
    obj->rect_params = {0, 0, 8, 8, 0, {}, 0, 0, {}, 0, 0, 0};
    nvds_add_obj_meta_to_frame(fm, obj, nullptr);

    /* 1. run_image_shape (2550-2611, 2668-2670) + plugin NHWC (3689-3691, 4472-4474) + reject
     * (3707-3710, 4486-4488) */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 1;
        cfg.infer_c = 3;
        cfg.infer_h = 4;
        cfg.infer_w = 4;
        cfg.network_input_order = 1; /* NHWC -> 3689-3691, 4472-4474 */
        cfg.scaling_compute_hw = 2;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);

        /* First: plugin loaded (set_mode(0)) -> NHWC shape (3689-3691, 4472-4474) + process_tensor
         * reject (3707-3710, 4486-4488) */
        set_mode(0);
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        CHECK(e != nullptr, "open engine with loaded plugin");
        set_flags(0, 1, 0); /* enqueue returns -1 -> process_tensor fails */
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "plugin reject frame (3707-3710)");
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "plugin reject obj (4486-4488)");
        set_flags(0, 0, 0);
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "plugin obj NHWC ok (4472-4474)");
        nvinfer_engine_close(e);

        /* Second: parser-only .so (set_mode(1) -> plugin not loaded) -> image_shape path
         * (2550-2611, 2668-2670)! */
        set_mode(1);
        e = nvinfer_engine_open(&cfg);
        CHECK(e != nullptr, "open engine with image_shape init_layers");

        /* Host: first input_1 succeeds (2586-2590) */
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "image_shape host input_1 ok");
        /* Reset engine and force fallback name "images" (2592-2598) */
        nvinfer_engine_close(e);
        g_mock.accept_input = "images";
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm),
              "image_shape host fallback images ok");
        /* Force all names to fail (2601-2605, 2668-2669) */
        g_mock.accept_input = "never_match";
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "image_shape host all fail");
        g_mock.accept_input = nullptr;

#ifdef MAINSTREAM_HAVE_HIP
        /* Device image_shape: hipMalloc fail, hipMemcpy fail, device ok, device fail (2572-2580,
         * 2602-2609) */
        g_sim_hip = 1;
        std::vector<float> dt(3 * 4 * 4, 0.f);
        nvinfer_engine_bind_tensor(e, dt.data(), 1, 3, 4, 4, 0, 0, 16, 16);
        g_hip_fail_malloc_at = 1;
        CHECK(!nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "image_shape dev hipMalloc fail (2572-2577)");
        g_hip_fail_memcpy_at = 1;
        CHECK(!nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "image_shape dev hipMemcpy fail (2573-2577)");
        CHECK(nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "image_shape dev ok (2579-2580, 2608-2609)");
        g_mock.accept_input = "never_match";
        CHECK(!nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "image_shape dev all fail (2602-2605)");
        g_mock.accept_input = nullptr;
        nvinfer_engine_bind_tensor(e, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
        g_sim_hip = 0;
#endif
        set_mode(0);
        nvinfer_engine_close(e);
        nvinfer_cfg_clear(&cfg);
    }

    /* 2. run_preprocessed_n 2-input A/B + cached n_in=1 fail (2675-2679, 2685, 2698-2700) */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 1;
        cfg.infer_c = 3;
        cfg.infer_h = 4;
        cfg.infer_w = 4;
        cfg.scaling_compute_hw = 2;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

        /* Cached n_in=1 fail (2685) & object run_preprocessed fail (4493-4495) */
        NvInferEngine *e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "cache n_in=1");
        g_mock.accept_input = "wrong";
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "cached n_in=1 fail (2685)");
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "obj run_preprocessed fail (4493-4495)");
        g_mock.accept_input = nullptr;
        nvinfer_engine_close(e);

        /* Select outputs fail on object (4507-4512) */
        cfg.n_output_blob_names = 1;
        g_strlcpy(cfg.output_blob_names[0], "missing_blob", sizeof cfg.output_blob_names[0]);
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "obj select_outputs fail (4507-4512)");
        nvinfer_engine_close(e);
        cfg.n_output_blob_names = 0;

        /* 2-input A/B discovery (2698-2700), cached reuse (2675-2678), and cached fail (2679) */
        g_hook_provider_run_mode = 1;
        e = nvinfer_engine_open(&cfg);
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "2-input A/B discover (2698-2700)");
        CHECK(nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "2-input A/B reuse (2675-2678)");
        g_hook_provider_run_mode = 4;
        CHECK(!nvinfer_engine_infer_frame(e, &rgba_vf, fm, bm), "2-input A/B fail (2679)");
        g_hook_provider_run_mode = 0;
        nvinfer_engine_close(e);
        nvinfer_cfg_clear(&cfg);
    }

    /* 3. compile_on_tensor NHWC (3641-3644), compile fail (3653, 3655), compile_target (3663),
     *    infer_frame null (3600), no input (3669-3670) */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 1;
        cfg.input_tensor_meta = TRUE;
        cfg.network_input_order = 1;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

        NvInferEngine *e = nvinfer_engine_open(&cfg);
        CHECK(e != nullptr, "defer_hw NHWC open");
        CHECK(!nvinfer_engine_infer_frame(nullptr, &rgba_vf, fm, bm), "infer_frame null (3600)");
        std::vector<float> bt(3 * 4 * 4, 0.f);
        nvinfer_engine_bind_tensor(e, bt.data(), 0, 3, 4, 4, 0, 0, 16, 16);
        g_mock.fail_precision = NV_PROV_FP32;
        CHECK(!nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "compile_on_tensor fail (3641-3644,3653,3655)");
        g_mock.fail_precision = -1;
        g_fake_compile_target = 1;
        CHECK(nvinfer_engine_infer_frame(e, nullptr, fm, bm),
              "compile_on_tensor ok + target (3663)");
        g_fake_compile_target = 0;
        nvinfer_engine_bind_tensor(e, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);
        CHECK(!nvinfer_engine_infer_frame(e, nullptr, fm, bm), "infer_frame no input (3669-3670)");
        nvinfer_engine_close(e);
        nvinfer_cfg_clear(&cfg);
    }

    /* 4. infer_object & infer_objects faults (4381, 4401, 4409, 4415, 4417, 4449, 4452, 4455-4456,
     * 4467, 4582, 4594, 4596-4597) */
    {
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        cfg.batch_size = 1;
        cfg.network_type = 1;
        cfg.infer_c = 3;
        cfg.infer_h = 4;
        cfg.infer_w = 4;
        cfg.scaling_compute_hw = 2;
        g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);
        NvInferEngine *e = nvinfer_engine_open(&cfg);

        CHECK(!nvinfer_engine_infer_object(nullptr, &rgba_vf, fm, bm, obj),
              "infer_object null (4381)");
        CHECK(!nvinfer_engine_infer_objects(nullptr, &rgba_vf, fm, bm),
              "infer_objects null (4582)");

        /* fw <= 0 (4401) */
        fm->source_frame_width = 0;
        fm->source_frame_height = 0;
        CHECK(!nvinfer_engine_infer_object(e, nullptr, fm, bm, obj), "infer_object fw<=0 (4401)");
        /* frame->source_frame_width == 0 with vf != NULL (4417) */
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "infer_object src_w==0 (4417)");
        fm->source_frame_width = 16;
        fm->source_frame_height = 16;

        /* bound_tensor out of bounds ROI (4409) */
        std::vector<float> bt(3 * 4 * 4, 0.f);
        nvinfer_engine_bind_tensor(e, bt.data(), 0, 3, 4, 4, -1, 0, 4, 4);
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "infer_object bad bound ROI (4409)");
        nvinfer_engine_bind_tensor(e, nullptr, 0, 0, 0, 0, 0, 0, 0, 0);

        /* Non-finite rect_params (4415) */
        float saved_l = obj->rect_params.left;
        obj->rect_params.left = NAN;
        CHECK(nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "infer_object NaN rect (4415)");
        obj->rect_params.left = saved_l;

        /* No vf/tensor/device surf (4455-4456) */
        CHECK(!nvinfer_engine_infer_object(e, nullptr, fm, bm, obj),
              "infer_object no input (4455-4456)");

        /* preproc_roi fail (4467) */
        nvinfer_engine_close(e);
        g_strlcpy(cfg.mean_file, "/nonexistent_obj_mean.bin", sizeof cfg.mean_file);
        e = nvinfer_engine_open(&cfg);
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "infer_object preproc fail (4467)");

        /* infer_objects: tiny prepended BEFORE obj -> hits select_object skip (4525) then obj fail
         * (4596-4597) */
        NvDsObjectMeta *tiny = nvds_acquire_obj_meta_from_pool(bm);
        tiny->unique_component_id = 1;
        tiny->class_id = 0;
        tiny->rect_params = {0, 0, 0.5f, 0.5f, 0, {}, 0, 0, {}, 0, 0, 0};
        fm->obj_meta_list = g_list_prepend(fm->obj_meta_list, tiny);
        CHECK(!nvinfer_engine_infer_objects(e, &rgba_vf, fm, bm),
              "infer_objects skip + fail (4525, 4596-4597)");
        nvinfer_engine_close(e);
        cfg.mean_file[0] = 0;

        /* Dummy plugin init fail (4449) */
        cfg.onnx_file[0] = 0;
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof cfg.custom_lib_path);
        e = nvinfer_engine_open(&cfg);
        set_flags(1, 0, 0);
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "dummy plugin init fail (4449)");
        set_flags(0, 0, 0);
        nvinfer_engine_close(e);

        /* Dummy seg-only engine (no ctx, no plugin, parse_seg_func != NULL) -> 4452! */
        set_mode(1);
        cfg.network_type = 2;
        g_strlcpy(cfg.parse_segmentation_func_name, "ParseSegOk",
                  sizeof cfg.parse_segmentation_func_name);
        e = nvinfer_engine_open(&cfg);
        CHECK(e != nullptr, "dummy seg-only engine open");
        CHECK(!nvinfer_engine_infer_object(e, &rgba_vf, fm, bm, obj),
              "dummy seg-only infer_object (4452)");
        nvinfer_engine_close(e);
        set_mode(0);
        nvinfer_cfg_clear(&cfg);
    }

    dlclose(fh);
    gst_video_frame_unmap(&rgba_vf);
    gst_buffer_unref(rgba_buf);
    nvds_destroy_batch_meta(bm);
    unlink(onnx.c_str());
}

/* Group 6: Batched primary HIP paths (stage_primary_outputs, ensure_primary_input,
 * prepare_primary, infer_primary_chunk, infer_primary_batch, YOLO GPU, timing) */
void test_group6_primary_batch_hip()
{
#ifdef MAINSTREAM_HAVE_HIP
    reset_hooks();
    mock_reset();

    void *fh = dlopen(NVINFER_TEST_FAULT_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(fh != nullptr, "dlopen fault lib g6");
    auto set_mode = reinterpret_cast<void (*)(int)>(dlsym(fh, "fault_plugin_set_mode"));
    auto set_flags = reinterpret_cast<void (*)(int, int, int)>(dlsym(fh, "fault_plugin_set_flags"));
    set_mode(1);        /* keep plugin unloaded so primary_config_supported stays TRUE! */
    set_flags(0, 0, 1); /* enable YOLO GPU ABI */

    std::string onnx = write_temp_str(".onnx", "fake");

    g_sim_hip = 1;
    g_fake_surf_map_cuda = 1;
    g_fake_preproc_hip_avail = 1;
    g_fake_preproc_hip_async_rc = 1;
    g_fake_preproc_hip_sync_rc = 1;

    uint8_t dev_px[16 * 16 * 4] = {};
    NvBufSurface surf = {};
    NvBufSurfaceParams sp = {};
    sp.width = 16;
    sp.height = 16;
    sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    sp.planeParams.num_planes = 1;
    sp.planeParams.pitch[0] = 64;
    sp.dataPtr = dev_px;
    surf.memType = NVBUF_MEM_CUDA_DEVICE;
    surf.batchSize = 2;
    surf.numFilled = 1;
    surf.surfaceList = &sp;

    NvDsFrameMeta *fm = nullptr;
    NvDsBatchMeta *bm = make_batch_with_frame(&fm, 16, 16);

    /* 1. infer_primary_batch input validation (4301-4303, 4306-4307, 4311-4312) */
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 1;
    cfg.process_mode = 1;
    cfg.network_type = 0;
    cfg.num_classes = 2;
    cfg.infer_c = 3;
    cfg.infer_h = 4;
    cfg.infer_w = 4;
    cfg.precluster = 0.2f;
    cfg.cluster_mode = 4;
    g_strlcpy(cfg.onnx_file, onnx.c_str(), sizeof cfg.onnx_file);

    setenv("MAINSTREAM_NVINFER_TIMING", "1", 1);
    NvInferEngine *e = nvinfer_engine_open(&cfg);
    CHECK(e != nullptr, "open primary timing engine");

    /* Unsupported surface (4301-4303), raw_output_cb unsupported (3770), prepare unsupported
     * (3910), eligible false/true/bad-batch_id (3957-3972), infer_primary_batch invalid frame idx
     * (4251-4252) */
    NvBufSurface host_s = surf;
    host_s.memType = NVBUF_MEM_SYSTEM;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &host_s) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary unsupported surface (4301-4303)");
    CHECK(!nvinfer_engine_primary_batch_eligible(e, bm, &host_s), "eligible unsupported (3961)");
    CHECK(nvinfer_engine_primary_batch_eligible(e, bm, &surf), "eligible valid (3972)");
    fm->batch_id = 5;
    CHECK(!nvinfer_engine_primary_batch_eligible(e, bm, &surf), "eligible bad batch_id (3970)");
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_FAILED,
          "infer_primary_batch invalid frame idx (4251-4252)");
    fm->batch_id = 0;

    int dummy_cb_tok = 1;
    nvinfer_engine_set_raw_output_callback(e, &dummy_cb_tok, nullptr);
    CHECK(!nvinfer_engine_primary_batch_supported(e, &surf),
          "raw_output_cb disables primary (3770)");
    CHECK(!nvinfer_engine_prepare_primary(e, FALSE), "prepare_primary unsupported (3910)");
    nvinfer_engine_set_raw_output_callback(e, nullptr, nullptr);
    nvinfer_engine_bind_sequence(e, 2);
    CHECK(!nvinfer_engine_primary_batch_supported(e, &surf), "bound_seq disables primary (3749)");
    nvinfer_engine_bind_sequence(e, 0);
    /* Invalid surface numFilled > batchSize (4306-4307) */
    surf.numFilled = 5;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_FAILED,
          "primary numFilled>batchSize (4306-4307)");
    /* count > numFilled (4311-4312) */
    surf.numFilled = 0;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_FAILED,
          "primary count>numFilled (4311-4312)");
    surf.numFilled = 1;

    /* 2. prepare_primary hipMemset fail (3977) + ensure_primary_input hipMalloc fail (3934,
     * 4061-4062)
     *    + auto_inc_mem=0 / gpu_bytes_allowed fail (3928) */
    g_hip_fail_malloc_at = 1;
    CHECK(!nvinfer_engine_prepare_primary(e, FALSE), "prepare_primary hipMalloc fail (3934)");
    g_hip_fail_malloc_at = 1;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "infer_primary_chunk alloc fail (4061-4062)");
    g_hip_fail_memset = 1;
    CHECK(!nvinfer_engine_prepare_primary(e, FALSE), "prepare_primary hipMemset fail (3977)");
    g_hip_fail_memset = 0;

    /* 3. infer_primary_chunk faults: preproc async fail (4086), sync fail (4095), provider fail
     * (4101), select_outputs fail (4105), unsliceable output (4118-4119), g_try_malloc0 fail
     * (4167), squeezed B1 output (4190), built-in YOLO decode (4233-4238), multiple outputs
     * unstaged (4215), stage_primary_outputs: host skip (3871, 3898), total==0 (3879) */
    float y_b1[6 * 2] = {2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 0.9f, 0.1f, 0.1f, 0.9f};
    int64_t sh_y[3] = {1, 6, 2};
    mock_reset();
    mock_output("out0", sh_y, 3, y_b1, sizeof y_b1, NV_PROV_FLOAT);
    mock_output("out1", sh_y, 3, y_b1, sizeof y_b1, NV_PROV_FLOAT);

    g_fake_preproc_hip_async_rc = -1;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary preproc async fail (4086)");
    g_fake_preproc_hip_async_rc = 1;

    g_fake_preproc_hip_sync_rc = -1;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary preproc sync fail (4095)");
    g_fake_preproc_hip_sync_rc = 1;

    g_mock.accept_input = "never";
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary provider fail (4101)");
    g_mock.accept_input = nullptr;

    g_fail_try_malloc0_at = 1;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary host g_try_new0 fail (4167)");

    /* Built-in YOLO decode + 2 outputs (n_staged=1 < n_selected=2 -> 4215, 4233-4238, 3871, 3879,
     * 3853-3855, 4278-4280) */
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_SUCCEEDED,
          "primary built-in YOLO + 2 outputs + timing (3871, 3879, 4215, 4233-4238)");

    /* Squeezed B1 output (shape[0]=6 != 1 -> line 4190) */
    int64_t sh_sq[2] = {6, 2};
    mock_reset();
    mock_output("sq", sh_sq, 2, y_b1, sizeof y_b1, NV_PROV_FLOAT);
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_SUCCEEDED,
          "primary squeezed B1 output (4190)");

    /* Unsliceable output (bad dtype -> total==0 -> 4118-4119) */
    mock_reset();
    mock_output("bad", sh_y, 3, y_b1, sizeof y_b1, static_cast<ProviderDataType>(99));
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary unsliceable output (4118-4119)");

    nvinfer_engine_close(e); /* prints primary timing summary (3264)! */

    /* select_outputs fail in primary chunk (4105) + output_tensor_meta with
     * disable_output_host_copy=0 (4175)
     * + gpu_bytes_allowed fail in ensure_primary_input (3928) */
    cfg.output_tensor_meta = TRUE;
    cfg.disable_output_host_copy = FALSE;
    cfg.max_gpu_mem_per = 50.f;
    cfg.n_output_blob_names = 1;
    g_strlcpy(cfg.output_blob_names[0], "missing", sizeof cfg.output_blob_names[0]);
    mock_reset();
    mock_output("out0", sh_y, 3, y_b1, sizeof y_b1, NV_PROV_FLOAT);
    e = nvinfer_engine_open(&cfg);
    g_hip_fail_meminfo = 1;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "ensure_primary_input gpu_bytes_allowed fail (3928)");
    g_hip_fail_meminfo = 0;
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
          "primary select_outputs fail (4105)");
    nvinfer_engine_close(e);

    cfg.n_output_blob_names = 0;
    e = nvinfer_engine_open(&cfg);
    CHECK(nvinfer_engine_process_primary_batch(e, bm, &surf) == NVINFER_PRIMARY_SUCCEEDED,
          "primary output_tensor_meta host copy (4175)");
    nvinfer_engine_close(e);
    cfg.output_tensor_meta = FALSE;
    cfg.max_gpu_mem_per = 0.f;

    /* 4. stage_primary_outputs device faults (3866, 3871, 3875, 3885-3887, 3894, 3898)
     *    + YOLO GPU decode ok (3260), decode fail -> primary_output_broken (4131-4132),
     *    nvinfer_yolo_gpu_destroy fail in close (3276-3277) */
    {
        /* Mixed device + host outputs for stage_primary_outputs (3871, 3898, 3885-3887, 3894) */
        NvInferCfg scfg = cfg;
        scfg.network_type = 1; /* classifier stages all selected outputs */
        float small_out[2] = {0.2f, 0.9f};
        float big_out[64] = {};
        int64_t sh_s[2] = {1, 2};
        int64_t sh_b[2] = {1, 64};
        mock_reset();
        mock_output("d0", sh_s, 2, small_out, sizeof small_out, NV_PROV_FLOAT);
        mock_output("h1", sh_s, 2, small_out, sizeof small_out, NV_PROV_FLOAT);

        NvInferEngine *se = nvinfer_engine_open(&scfg);
        g_hook_provider_run_mode = 3; /* out[0] device, out[1] host */
        /* hipStreamCreateWithFlags fail (3894) */
        g_hip_fail_stream_create = 1;
        CHECK(nvinfer_engine_process_primary_batch(se, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
              "stage_primary_outputs stream create fail (3894)");
        g_hip_fail_stream_create = 0;

        /* Succeed once with small_out -> allocates primary_output_host + hits 3871, 3898! */
        CHECK(nvinfer_engine_infer_primary_batch(se, bm, &surf),
              "infer_primary_batch + stage_primary_outputs mixed dev+host ok (3871, 3898, "
              "4292-4295)");

        /* hipMemcpyAsync fail with clean sync drain (3849, 3856, 3859-3860) */
        g_hip_fail_memcpy_async = 1;
        CHECK(nvinfer_engine_process_primary_batch(se, bm, &surf) == NVINFER_PRIMARY_UNSUPPORTED,
              "stage_primary_outputs memcpyAsync fail clean drain (3849, 3859-3860)");
        g_hip_fail_memcpy_async = 0;

        /* Now grow output to big_out and fail hipHostFree -> sets primary_output_broken (3885-3887)
         */
        mock_reset();
        mock_output("d0", sh_b, 2, big_out, sizeof big_out, NV_PROV_FLOAT);
        g_hip_fail_host_free = 1;
        CHECK(nvinfer_engine_process_primary_batch(se, bm, &surf) == NVINFER_PRIMARY_FAILED,
              "stage_primary_outputs hipHostFree fail (3885-3887)");
        g_hip_fail_host_free = 0;
        /* Next call sees primary_output_broken at chunk entry */
        CHECK(nvinfer_engine_process_primary_batch(se, bm, &surf) == NVINFER_PRIMARY_FAILED,
              "primary_output_broken stays failed");
        nvinfer_engine_close(se);

        /* hipStreamSynchronize fail -> pending & broken (3853, 3862-3863, 4204) + close
         * retain/release (3246-3248, 3255) */
        se = nvinfer_engine_open(&scfg);
        g_hip_fail_stream_sync = 1;
        CHECK(nvinfer_engine_process_primary_batch(se, bm, &surf) == NVINFER_PRIMARY_FAILED,
              "stage_primary_outputs streamSync fail -> held (3853, 3862-3863, 4204)");
        nvinfer_engine_close(se); /* stream cannot retire -> returns early (3246-3248) */
        g_hip_fail_stream_sync = 0;
        nvinfer_engine_close(se); /* retires stream and releases primary_output_held (3255)! */
        g_hook_provider_run_mode = 0;

        /* YOLO GPU prepare_primary with graph capture (3912, 3919-3950),
         * prepare fail -> CPU fallback (3899-3903, 4100, 4162),
         * decode ok (3260), decode fail (4131-4132), destroy fail (3276-3277) */
        NvInferCfg ycfg = cfg;
        g_strlcpy(ycfg.custom_lib_path, NVINFER_TEST_FAULT_LIB, sizeof ycfg.custom_lib_path);
        g_strlcpy(ycfg.parse_bbox_func_name, "ParseBboxOk", sizeof ycfg.parse_bbox_func_name);
        float y_gpu_out[12] = {1.f, 1.f, 4.f, 4.f, 0.9f, 0.1f, 1.f, 1.f, 4.f, 4.f, 0.1f, 0.9f};
        int64_t sh_yg[3] = {1, 6, 2};
        mock_reset();
        mock_output("boxes", sh_yg, 3, y_gpu_out, sizeof y_gpu_out, NV_PROV_FLOAT);

        NvInferEngine *ye = nvinfer_engine_open(&ycfg);
        CHECK(ye != nullptr, "open YOLO GPU engine");
        g_hook_provider_run_mode = 2; /* device output */
        /* prepare_primary with warm run failure (3942) */
        g_mock.accept_input = "never";
        setenv("MAINSTREAM_MIGRAPHX_GRAPH", "1", 1);
        CHECK(!nvinfer_engine_prepare_primary(ye, TRUE), "prepare_primary warm fail (3942)");
        g_mock.accept_input = nullptr;
        /* prepare_primary with graph capture + YOLO prepare (3919-3950) + idempotent 2nd call
         * (3912) */
        g_hook_yolo_prepare = 1;
        CHECK(nvinfer_engine_prepare_primary(ye, TRUE),
              "prepare_primary graph + yolo ok (3919-3950)");
        CHECK(nvinfer_engine_prepare_primary(ye, TRUE), "prepare_primary already prepared (3912)");
        unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");

        /* YOLO GPU decode ok (3260) */
        g_hook_yolo_decode = 1;
        CHECK(nvinfer_engine_process_primary_batch(ye, bm, &surf) == NVINFER_PRIMARY_SUCCEEDED,
              "YOLO GPU decode ok (3260)");

        /* primary_yolo_prepare returns -1 -> CPU fallback (3899-3903, 4100, 4162) */
        NvInferEngine *ye_fb = nvinfer_engine_open(&ycfg);
        g_hook_yolo_prepare = -1;
        CHECK(nvinfer_engine_process_primary_batch(ye_fb, bm, &surf) == NVINFER_PRIMARY_SUCCEEDED,
              "YOLO GPU prepare fail -> CPU fallback (3899-3903, 4100, 4162)");
        nvinfer_engine_close(ye_fb);

        /* YOLO GPU decode fail (4131-4132) + destroy fail (3276-3277) */
        g_hook_yolo_prepare = 1;
        g_hook_yolo_decode = -1;
        CHECK(nvinfer_engine_process_primary_batch(ye, bm, &surf) == NVINFER_PRIMARY_FAILED,
              "YOLO GPU decode fail -> broken (4131-4132)");
        g_hook_yolo_destroy_fail = 1;
        nvinfer_engine_close(ye); /* hits 3260, 3264, 3276-3277! */
        g_hook_yolo_destroy_fail = 0;
        nvinfer_engine_close(ye);
        g_hook_provider_run_mode = 0;
        g_hook_yolo_prepare = 0;
        g_hook_yolo_decode = 0;
    }

    unsetenv("MAINSTREAM_NVINFER_TIMING");
    set_mode(0);
    set_flags(0, 0, 0);
    dlclose(fh);
    nvds_destroy_batch_meta(bm);
    unlink(onnx.c_str());
    nvinfer_cfg_clear(&cfg);
    reset_hooks();
#endif
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_group1_core_and_meta();
    test_group2_open_close_pb();
    test_group3_preproc_and_sampling();
    test_group4_decoders_and_io();
    test_group5_plugin_and_infer_faults();
    test_group6_primary_batch_hip();
    if (g_fails > 0) {
        std::fprintf(stderr, "%d checks failed\n", g_fails);
        return 1;
    }
    return 0;
}
