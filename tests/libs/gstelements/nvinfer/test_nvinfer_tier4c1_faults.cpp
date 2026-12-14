// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Fault-injection & edge-case tests for nvinfer Tier 4c1 files:
// plugin.c, nvinfer_yolo_gpu.c, nvinfer_overlap.c, preprocess_meta_bridge.cpp,
// nvinfer_cluster.c, nvinfer_custom_parser.cpp, nvinfer_cfg.c,
// nvinfer_plugin.cpp, and gstnvinfer.c.
#include <dlfcn.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <limits.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef MAINSTREAM_HAVE_HIP
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#endif

#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvbufsurface.h"
#include "nvds_roi_gather.h"
#include "nvdsinfer_dbscan.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_cluster.h"
#include "nvinfer_custom_parser.h"
#include "nvinfer_engine.h"
#include "nvinfer_mock_mgx.h"
#include "nvinfer_overlap.h"
#include "nvinfer_plugin.h"
#include "nvinfer_preproc_hip.h"
#include "nvinfer_yolo_gpu.h"
#include "preprocess_meta_bridge.h"

namespace {

int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- Wrap toggles ---- */
int g_fail_malloc_at = 0;
int g_fail_calloc_at = 0;
int g_fail_try_malloc_at = 0;
int g_fail_dbscan_create = 0;
int g_preproc_ptr_dev_mode = 0; /* 0=real, 1=-1, 2=device 1 gpu 99 */

int g_mock_mgx_dl = 0; /* 0=real, 1=fail all, 2=fake handle, 3=fake handle missing op_create, 4=fake
                          handle missing prog_create */
void *const kFakeMgx = reinterpret_cast<void *>(0x4c100001);
int g_mgx_fail_step = 0;
int g_mgx_ins_calls = 0;
int g_mgx_compile_calls = 0;
int g_mgx_compile_fail_mode = 0; /* 0=ok, 1=fail ref ok gpu, 2=fail both */
int g_mgx_fail_pshapes = 0;

int g_sim_hip = 0;
int g_hip_fail_count = 0;
int g_hip_fail_malloc = 0;
int g_hip_fail_memset = 0;
int g_hip_fail_memcpy = 0;
int g_hip_fail_sync = 0;

/* gstnvinfer.c hooks */
int g_hook_engine_open_fail_at = 0;
int g_hook_prepare_primary_mode = 0; /* 0=real, 1=true, 2=fail 2nd */
int g_hook_prepare_primary_calls = 0;
int g_hook_overlap_start_fail = 0;
int g_hook_overlap_drain_flow = 0; /* 0=real, 1=GST_FLOW_ERROR */
int g_hook_primary_batch_mode = 0; /* 0=real, 1=FAILED, 2=UNAVAILABLE, 3=SUCCEEDED */
int g_hook_primary_supported = 0;  /* 0=real, 1=force TRUE */
int g_hook_primary_eligible = 0;   /* 0=real, 1=force TRUE */
int g_hook_infer_frame_fail = 0;
int g_hook_infer_obj_mode = 0; /* 0=real, 1=fail, 2=ok+sleep, 3=ok+attach multi-cls */
int g_hook_create_batch_fail = 0;
int g_hook_acq_cls_fail = 0;
int g_hook_acq_lbl_fail = 0;

static int g_mgx_dummy = 1;
static size_t g_mgx_shape_lens[1] = {8};
static size_t g_mgx_shape_strides[1] = {1};
static float g_mgx_out_buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};

int m_prog_create(void **p)
{
    if (g_mgx_fail_step == 1)
        return 1;
    *p = &g_mgx_dummy;
    return 0;
}
int m_main_mod(void **m, void *)
{
    if (g_mgx_fail_step == 2)
        return 1;
    *m = &g_mgx_dummy;
    return 0;
}
int m_shape_create(void **s, int, size_t *lens, size_t)
{
    if (g_mgx_fail_step == 3)
        return 1;
    g_mgx_shape_lens[0] = lens ? lens[0] : 8;
    *s = &g_mgx_dummy;
    return 0;
}
int m_shape_destroy(void *)
{
    return 0;
}
int m_add_param(void **p, void *, const char *, const void *)
{
    if (g_mgx_fail_step == 4)
        return 1;
    *p = &g_mgx_dummy;
    return 0;
}
int m_op_create(void **o, const char *, const char *, ...)
{
    if (g_mgx_fail_step == 5)
        return 1;
    *o = &g_mgx_dummy;
    return 0;
}
int m_op_destroy(void *)
{
    return 0;
}
int m_ins_create(void **l, const void **, size_t)
{
    g_mgx_ins_calls++;
    if (g_mgx_fail_step == 6 && g_mgx_ins_calls == 1)
        return 1;
    if (g_mgx_fail_step == 8 && g_mgx_ins_calls == 2)
        return 1;
    *l = &g_mgx_dummy;
    return 0;
}
int m_ins_destroy(void *)
{
    return 0;
}
int m_add_ins(void **i, void *, void *, void *)
{
    if (g_mgx_fail_step == 7)
        return 1;
    *i = &g_mgx_dummy;
    return 0;
}
int m_add_ret(void **r, void *, void *)
{
    if (g_mgx_fail_step == 9)
        return 1;
    *r = &g_mgx_dummy;
    return 0;
}
int m_copts_create(void **c)
{
    if (g_mgx_fail_step == 10)
        return 1;
    *c = &g_mgx_dummy;
    return 0;
}
int m_copts_destroy(void *)
{
    return 0;
}
int m_copts_offload(void *, int)
{
    return 0;
}
int m_tgt_create(void **t, const char *)
{
    *t = &g_mgx_dummy;
    return 0;
}
int m_tgt_destroy(void *)
{
    return 0;
}
int m_prog_compile(void *, void *, void *)
{
    g_mgx_compile_calls++;
    if (g_mgx_compile_fail_mode == 1 && g_mgx_compile_calls == 1)
        return 1;
    if (g_mgx_compile_fail_mode == 2)
        return 1;
    return 0;
}
void m_prog_destroy(void *)
{
}
int m_run(void **outs, void *, void *)
{
    *outs = &g_mgx_dummy;
    return 0;
}
int m_params_create(void **p)
{
    *p = &g_mgx_dummy;
    return 0;
}
int m_params_destroy(void *)
{
    return 0;
}
int m_params_add(void *, const char *, const void *)
{
    return 0;
}
int m_arg_create(void **a, const void *, void *)
{
    *a = &g_mgx_dummy;
    return 0;
}
int m_arg_destroy(void *)
{
    return 0;
}
int m_args_destroy(void *)
{
    return 0;
}
int m_args_get(const void **r, void *, size_t)
{
    *r = &g_mgx_dummy;
    return 0;
}
int m_arg_buffer(char **b, const void *)
{
    *b = reinterpret_cast<char *>(g_mgx_out_buf);
    return 0;
}
int m_arg_shape(const void **s, const void *)
{
    *s = &g_mgx_dummy;
    return 0;
}
int m_shape_bytes(size_t *b, const void *)
{
    *b = g_mgx_shape_lens[0] * sizeof(float);
    return 0;
}
int m_shape_type(int *t, const void *)
{
    *t = 4;
    return 0;
}
int m_shape_lengths(const size_t **l, size_t *n, const void *)
{
    *l = g_mgx_shape_lens;
    *n = 1;
    return 0;
}
int m_shape_strides(const size_t **s, size_t *n, const void *)
{
    *s = g_mgx_shape_strides;
    *n = 1;
    return 0;
}
int m_pshapes(void **p, void *)
{
    if (g_mgx_fail_pshapes)
        return 1;
    *p = &g_mgx_dummy;
    return 0;
}
int m_pshapes_destroy(void *)
{
    return 0;
}
int m_pshapes_get(const void **s, void *, const char *)
{
    *s = &g_mgx_dummy;
    return 0;
}
int m_pshapes_names(const char **names, void *)
{
    names[0] = "x";
    return 0;
}

}  // namespace

extern "C" {

void *__real_malloc(size_t sz);
void *__wrap_malloc(size_t sz)
{
    if (g_fail_malloc_at > 0) {
        g_fail_malloc_at--;
        if (g_fail_malloc_at == 0)
            return nullptr;
    }
    return __real_malloc(sz);
}

void *__real_calloc(size_t n, size_t sz);
void *__wrap_calloc(size_t n, size_t sz)
{
    if (g_fail_calloc_at > 0) {
        g_fail_calloc_at--;
        if (g_fail_calloc_at == 0)
            return nullptr;
    }
    return __real_calloc(n, sz);
}

gpointer __real_g_try_malloc(gsize n_bytes);
gpointer __wrap_g_try_malloc(gsize n_bytes)
{
    if (g_fail_try_malloc_at > 0) {
        g_fail_try_malloc_at--;
        if (g_fail_try_malloc_at == 0)
            return nullptr;
    }
    return __real_g_try_malloc(n_bytes);
}

NvDsInferDBScanHandle __real_NvDsInferDBScanCreate(void);
NvDsInferDBScanHandle __wrap_NvDsInferDBScanCreate(void)
{
    if (g_fail_dbscan_create > 0) {
        g_fail_dbscan_create--;
        return nullptr;
    }
    return __real_NvDsInferDBScanCreate();
}

int __real_nvinfer_preproc_hip_pointer_device(const void *ptr, int *gpu_id);
int __wrap_nvinfer_preproc_hip_pointer_device(const void *ptr, int *gpu_id)
{
    if (g_preproc_ptr_dev_mode == 1)
        return -1;
    if (g_preproc_ptr_dev_mode == 2) {
        if (gpu_id)
            *gpu_id = 99;
        return 1;
    }
    return __real_nvinfer_preproc_hip_pointer_device(ptr, gpu_id);
}

void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (file && (std::strstr(file, "migraphx") || std::strstr(file, "fake_mgx"))) {
        if (g_mock_mgx_dl == 1)
            return nullptr;
        if (g_mock_mgx_dl >= 2)
            return kFakeMgx;
    }
    return __real_dlopen(file, mode);
}

int __real_dlclose(void *handle);
int __wrap_dlclose(void *handle)
{
    if (handle == kFakeMgx)
        return 0;
    return __real_dlclose(handle);
}

void *__real_dlsym(void *handle, const char *sym);
void *__wrap_dlsym(void *handle, const char *sym)
{
    if (handle == kFakeMgx && sym) {
        if (g_mock_mgx_dl == 3 && std::strcmp(sym, "migraphx_operation_create") == 0)
            return nullptr;
        if (g_mock_mgx_dl == 4 && std::strcmp(sym, "migraphx_program_create") == 0)
            return nullptr;
        if (std::strcmp(sym, "migraphx_program_create") == 0)
            return reinterpret_cast<void *>(m_prog_create);
        if (std::strcmp(sym, "migraphx_program_get_main_module") == 0)
            return reinterpret_cast<void *>(m_main_mod);
        if (std::strcmp(sym, "migraphx_shape_create") == 0)
            return reinterpret_cast<void *>(m_shape_create);
        if (std::strcmp(sym, "migraphx_shape_destroy") == 0)
            return reinterpret_cast<void *>(m_shape_destroy);
        if (std::strcmp(sym, "migraphx_module_add_parameter") == 0)
            return reinterpret_cast<void *>(m_add_param);
        if (std::strcmp(sym, "migraphx_operation_create") == 0)
            return reinterpret_cast<void *>(m_op_create);
        if (std::strcmp(sym, "migraphx_operation_destroy") == 0)
            return reinterpret_cast<void *>(m_op_destroy);
        if (std::strcmp(sym, "migraphx_instructions_create") == 0)
            return reinterpret_cast<void *>(m_ins_create);
        if (std::strcmp(sym, "migraphx_instructions_destroy") == 0)
            return reinterpret_cast<void *>(m_ins_destroy);
        if (std::strcmp(sym, "migraphx_module_add_instruction") == 0)
            return reinterpret_cast<void *>(m_add_ins);
        if (std::strcmp(sym, "migraphx_module_add_return") == 0)
            return reinterpret_cast<void *>(m_add_ret);
        if (std::strcmp(sym, "migraphx_compile_options_create") == 0)
            return reinterpret_cast<void *>(m_copts_create);
        if (std::strcmp(sym, "migraphx_compile_options_destroy") == 0)
            return reinterpret_cast<void *>(m_copts_destroy);
        if (std::strcmp(sym, "migraphx_compile_options_set_offload_copy") == 0)
            return reinterpret_cast<void *>(m_copts_offload);
        if (std::strcmp(sym, "migraphx_target_create") == 0)
            return reinterpret_cast<void *>(m_tgt_create);
        if (std::strcmp(sym, "migraphx_target_destroy") == 0)
            return reinterpret_cast<void *>(m_tgt_destroy);
        if (std::strcmp(sym, "migraphx_program_compile") == 0)
            return reinterpret_cast<void *>(m_prog_compile);
        if (std::strcmp(sym, "migraphx_program_destroy") == 0)
            return reinterpret_cast<void *>(m_prog_destroy);
        if (std::strcmp(sym, "migraphx_program_run") == 0)
            return reinterpret_cast<void *>(m_run);
        if (std::strcmp(sym, "migraphx_program_parameters_create") == 0)
            return reinterpret_cast<void *>(m_params_create);
        if (std::strcmp(sym, "migraphx_program_parameters_destroy") == 0)
            return reinterpret_cast<void *>(m_params_destroy);
        if (std::strcmp(sym, "migraphx_program_parameters_add") == 0)
            return reinterpret_cast<void *>(m_params_add);
        if (std::strcmp(sym, "migraphx_argument_create") == 0)
            return reinterpret_cast<void *>(m_arg_create);
        if (std::strcmp(sym, "migraphx_argument_destroy") == 0)
            return reinterpret_cast<void *>(m_arg_destroy);
        if (std::strcmp(sym, "migraphx_arguments_destroy") == 0)
            return reinterpret_cast<void *>(m_args_destroy);
        if (std::strcmp(sym, "migraphx_arguments_get") == 0)
            return reinterpret_cast<void *>(m_args_get);
        if (std::strcmp(sym, "migraphx_argument_buffer") == 0)
            return reinterpret_cast<void *>(m_arg_buffer);
        if (std::strcmp(sym, "migraphx_argument_shape") == 0)
            return reinterpret_cast<void *>(m_arg_shape);
        if (std::strcmp(sym, "migraphx_shape_bytes") == 0)
            return reinterpret_cast<void *>(m_shape_bytes);
        if (std::strcmp(sym, "migraphx_shape_type") == 0)
            return reinterpret_cast<void *>(m_shape_type);
        if (std::strcmp(sym, "migraphx_shape_lengths") == 0)
            return reinterpret_cast<void *>(m_shape_lengths);
        if (std::strcmp(sym, "migraphx_shape_strides") == 0)
            return reinterpret_cast<void *>(m_shape_strides);
        if (std::strcmp(sym, "migraphx_program_get_parameter_shapes") == 0)
            return reinterpret_cast<void *>(m_pshapes);
        if (std::strcmp(sym, "migraphx_program_parameter_shapes_destroy") == 0)
            return reinterpret_cast<void *>(m_pshapes_destroy);
        if (std::strcmp(sym, "migraphx_program_parameter_shapes_get") == 0)
            return reinterpret_cast<void *>(m_pshapes_get);
        if (std::strcmp(sym, "migraphx_program_parameter_shapes_names") == 0)
            return reinterpret_cast<void *>(m_pshapes_names);
        return nullptr;
    }
    return __real_dlsym(handle, sym);
}

#ifdef MAINSTREAM_HAVE_HIP
hipError_t __real_hipGetDeviceCount(int *count);
hipError_t __wrap_hipGetDeviceCount(int *count)
{
    if (g_hip_fail_count)
        return hipErrorNoDevice;
    if (g_sim_hip) {
        *count = 1;
        return hipSuccess;
    }
    return __real_hipGetDeviceCount(count);
}

hipError_t __real_hipMalloc(void **ptr, size_t sz);
hipError_t __wrap_hipMalloc(void **ptr, size_t sz)
{
    if (g_hip_fail_malloc)
        return hipErrorOutOfMemory;
    if (g_sim_hip) {
        *ptr = __real_malloc(sz ? sz : 1);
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
        return hipErrorInvalidValue;
    if (g_sim_hip) {
        std::memset(dst, val, sz);
        return hipSuccess;
    }
    return __real_hipMemset(dst, val, sz);
}

hipError_t __real_hipMemcpy(void *dst, const void *src, size_t sz, hipMemcpyKind kind);
hipError_t __wrap_hipMemcpy(void *dst, const void *src, size_t sz, hipMemcpyKind kind)
{
    if (g_hip_fail_memcpy)
        return hipErrorInvalidValue;
    if (g_sim_hip) {
        (void)kind;
        std::memcpy(dst, src, sz);
        return hipSuccess;
    }
    return __real_hipMemcpy(dst, src, sz, kind);
}

hipError_t __real_hipDeviceSynchronize(void);
hipError_t __wrap_hipDeviceSynchronize(void)
{
    if (g_hip_fail_sync)
        return hipErrorUnknown;
    if (g_sim_hip)
        return hipSuccess;
    return __real_hipDeviceSynchronize();
}
#endif

NvInferEngine *__real_nvinfer_engine_open(const NvInferCfg *cfg);
NvInferEngine *__wrap_nvinfer_engine_open(const NvInferCfg *cfg)
{
    if (g_hook_engine_open_fail_at > 0) {
        g_hook_engine_open_fail_at--;
        if (g_hook_engine_open_fail_at == 0)
            return nullptr;
    }
    return __real_nvinfer_engine_open(cfg);
}

gboolean __real_nvinfer_engine_prepare_primary(NvInferEngine *eng, gboolean capture);
gboolean __wrap_nvinfer_engine_prepare_primary(NvInferEngine *eng, gboolean capture)
{
    g_hook_prepare_primary_calls++;
    if (g_hook_prepare_primary_mode == 1)
        return TRUE;
    if (g_hook_prepare_primary_mode == 2)
        return g_hook_prepare_primary_calls == 1 ? TRUE : FALSE;
    if (g_hook_prepare_primary_mode == 3)
        return FALSE;
    return __real_nvinfer_engine_prepare_primary(eng, capture);
}

gboolean __real_nvinfer_overlap_start(NvInferOverlap *ov);
gboolean __wrap_nvinfer_overlap_start(NvInferOverlap *ov)
{
    if (g_hook_overlap_start_fail > 0) {
        g_hook_overlap_start_fail--;
        return FALSE;
    }
    return __real_nvinfer_overlap_start(ov);
}

GstFlowReturn __real_nvinfer_overlap_drain(NvInferOverlap *ov);
GstFlowReturn __wrap_nvinfer_overlap_drain(NvInferOverlap *ov)
{
    if (g_hook_overlap_drain_flow > 0) {
        g_hook_overlap_drain_flow--;
        return GST_FLOW_ERROR;
    }
    return __real_nvinfer_overlap_drain(ov);
}

gboolean __real_nvinfer_engine_primary_batch_supported(const NvInferEngine *eng,
                                                       const NvBufSurface *surf);
gboolean __wrap_nvinfer_engine_primary_batch_supported(const NvInferEngine *eng,
                                                       const NvBufSurface *surf)
{
    if (g_hook_primary_supported)
        return TRUE;
    return __real_nvinfer_engine_primary_batch_supported(eng, surf);
}

gboolean __real_nvinfer_engine_primary_batch_eligible(const NvInferEngine *eng,
                                                      const NvDsBatchMeta *batch,
                                                      const NvBufSurface *surf);
gboolean __wrap_nvinfer_engine_primary_batch_eligible(const NvInferEngine *eng,
                                                      const NvDsBatchMeta *batch,
                                                      const NvBufSurface *surf)
{
    if (g_hook_primary_eligible > 0)
        return TRUE;
    if (g_hook_primary_eligible < 0)
        return FALSE;
    return __real_nvinfer_engine_primary_batch_eligible(eng, batch, surf);
}

NvInferPrimaryResult __real_nvinfer_engine_process_primary_batch(NvInferEngine *eng,
                                                                 NvDsBatchMeta *batch,
                                                                 NvBufSurface *surf);
NvInferPrimaryResult __wrap_nvinfer_engine_process_primary_batch(NvInferEngine *eng,
                                                                 NvDsBatchMeta *batch,
                                                                 NvBufSurface *surf)
{
    if (g_hook_primary_batch_mode == 1)
        return NVINFER_PRIMARY_FAILED;
    if (g_hook_primary_batch_mode == 2)
        return NVINFER_PRIMARY_UNSUPPORTED;
    if (g_hook_primary_batch_mode == 3)
        return NVINFER_PRIMARY_SUCCEEDED;
    return __real_nvinfer_engine_process_primary_batch(eng, batch, surf);
}

gboolean __real_nvinfer_engine_infer_frame(NvInferEngine *eng, const GstVideoFrame *vf,
                                           NvDsFrameMeta *fm, NvDsBatchMeta *batch);
gboolean __wrap_nvinfer_engine_infer_frame(NvInferEngine *eng, const GstVideoFrame *vf,
                                           NvDsFrameMeta *fm, NvDsBatchMeta *batch)
{
    if (g_hook_infer_frame_fail > 0) {
        g_hook_infer_frame_fail--;
        return FALSE;
    }
    if (g_hook_infer_frame_fail < 0)
        return TRUE;
    return __real_nvinfer_engine_infer_frame(eng, vf, fm, batch);
}

static int g_hook_infer_obj_null_lbl = 0;
static int g_hook_note_dev_surf = 0;

int __real_nvinfer_engine_note_device_surface(NvBufSurface *surf, guint idx);
int __wrap_nvinfer_engine_note_device_surface(NvBufSurface *surf, guint idx)
{
    if (g_hook_note_dev_surf) {
        g_hook_note_dev_surf = 0;
        return 1;
    }
    return __real_nvinfer_engine_note_device_surface(surf, idx);
}

gboolean __real_nvinfer_engine_infer_object(NvInferEngine *eng, const GstVideoFrame *vf,
                                            NvDsFrameMeta *fm, NvDsBatchMeta *batch,
                                            NvDsObjectMeta *obj);
gboolean __wrap_nvinfer_engine_infer_object(NvInferEngine *eng, const GstVideoFrame *vf,
                                            NvDsFrameMeta *fm, NvDsBatchMeta *batch,
                                            NvDsObjectMeta *obj)
{
    if (g_hook_infer_obj_mode == 1)
        return FALSE;
    if (g_hook_infer_obj_mode == 2) {
        g_usleep(30000);
        return TRUE;
    }
    if (g_hook_infer_obj_mode == 3) {
        /* Attach one classifier with a different GIE id + one matching with a label + optional NULL
         * node */
        NvDsClassifierMeta *other = nvds_acquire_classifier_meta_from_pool(batch);
        if (other) {
            other->unique_component_id = 999;
            nvds_add_classifier_meta_to_object(obj, other);
        }
        NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(batch);
        if (cm) {
            cm->unique_component_id = 15;
            cm->classifier_type = g_intern_string("car-color");
            NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(batch);
            if (li) {
                g_strlcpy(li->result_label, "blue", MAX_LABEL_SIZE);
                li->result_prob = 0.9f;
                nvds_add_label_info_meta_to_classifier(cm, li);
            }
            if (g_hook_infer_obj_null_lbl) {
                cm->label_info_list = g_list_prepend(cm->label_info_list, nullptr);
                g_hook_infer_obj_null_lbl = 0;
            }
            nvds_add_classifier_meta_to_object(obj, cm);
        }
        return TRUE;
    }
    return __real_nvinfer_engine_infer_object(eng, vf, fm, batch, obj);
}

NvDsBatchMeta *__real_nvds_create_batch_meta(guint n);
NvDsBatchMeta *__wrap_nvds_create_batch_meta(guint n)
{
    if (g_hook_create_batch_fail > 0) {
        g_hook_create_batch_fail--;
        return nullptr;
    }
    return __real_nvds_create_batch_meta(n);
}

NvDsClassifierMeta *__real_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b)
{
    if (g_hook_acq_cls_fail > 0) {
        g_hook_acq_cls_fail--;
        return nullptr;
    }
    return __real_nvds_acquire_classifier_meta_from_pool(b);
}

NvDsLabelInfo *__real_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b)
{
    if (g_hook_acq_lbl_fail > 0) {
        g_hook_acq_lbl_fail--;
        return nullptr;
    }
    return __real_nvds_acquire_label_info_meta_from_pool(b);
}

}  // extern "C"

namespace {

std::string write_temp_file(const char *suffix, const char *content)
{
    std::string path = std::string("/tmp/nvinfer_4c1_XXXXXX") + suffix;
    std::vector<char> buf(path.begin(), path.end());
    buf.push_back('\0');
    int fd = mkstemps(buf.data(), static_cast<int>(std::strlen(suffix)));
    if (fd >= 0) {
        size_t len = std::strlen(content);
        ssize_t written = write(fd, content, len);
        (void)written;
        close(fd);
    }
    return std::string(buf.data());
}

void test_plugin_so()
{
#ifdef NVINFER_PLUGIN_SO
    pid_t pid = fork();
    CHECK(pid >= 0, "fork plugin child");
    if (pid == 0) {
        void *h = dlopen(NVINFER_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h)
            exit(2);
        auto get_desc =
            reinterpret_cast<const GstPluginDesc *(*)()>(dlsym(h, "gst_plugin_nvinfer_get_desc"));
        auto reg = reinterpret_cast<gboolean (*)()>(dlsym(h, "gst_plugin_nvinfer_register"));
        if (!get_desc || !reg || !get_desc() || !reg())
            exit(3);
        dlclose(h);
        exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "gstnvinfer plugin dlopen+register");
#endif
}

void test_yolo_gpu_layout_overflow()
{
    int64_t shape[3] = {1, 5, 10000000};
    float dummy = 0.f;
    ProviderTensor out = {};
    out.ptr = &dummy;
    out.device = 1;
    out.data_type = NV_PROV_FLOAT;
    out.shape = shape;
    out.shape_len = 3;
    NvInferYoloGpuSpec spec = {};
    CHECK(nvinfer_yolo_gpu_layout(&out, 1, 1, 640, 640, &spec) == 0,
          "yolo_gpu_layout scratch bound rejects huge anchors");
}

struct OvTestCtx {
    GMutex mu;
    GCond cv;
    gboolean hold;
    int freed;
};

gboolean ov_process(gpointer, guint, gpointer user)
{
    auto *ctx = static_cast<OvTestCtx *>(user);
    g_mutex_lock(&ctx->mu);
    while (ctx->hold)
        g_cond_wait(&ctx->cv, &ctx->mu);
    g_mutex_unlock(&ctx->mu);
    return TRUE;
}

GstFlowReturn ov_publish(gpointer, gpointer)
{
    return GST_FLOW_OK;
}

void ov_free(gpointer p, gpointer user)
{
    auto *ctx = static_cast<OvTestCtx *>(user);
    g_free(p);
    g_atomic_int_inc(&ctx->freed);
}

void test_overlap_faults()
{
    CHECK(nvinfer_overlap_new(nullptr, ov_publish, ov_free, nullptr) == nullptr, "ov new null");
    CHECK(!nvinfer_overlap_start(nullptr), "ov start null");
    CHECK(nvinfer_overlap_submit(nullptr, nullptr) == GST_FLOW_ERROR, "ov submit null");
    CHECK(nvinfer_overlap_drain(nullptr) == GST_FLOW_ERROR, "ov drain null");
    nvinfer_overlap_flush(nullptr);
    nvinfer_overlap_stop(nullptr);
    nvinfer_overlap_free(nullptr);
    CHECK(nvinfer_overlap_inflight(nullptr) == 0, "ov inflight null");

    OvTestCtx ctx = {};
    g_mutex_init(&ctx.mu);
    g_cond_init(&ctx.cv);
    NvInferOverlap *ov = nvinfer_overlap_new(ov_process, ov_publish, ov_free, &ctx);
    CHECK(ov != nullptr, "ov new ok");
    CHECK(nvinfer_overlap_submit(ov, nullptr) == GST_FLOW_ERROR, "ov submit null data");
    CHECK(nvinfer_overlap_submit(ov, g_malloc(4)) == GST_FLOW_FLUSHING, "ov submit while stopped");

    CHECK(nvinfer_overlap_start(ov), "ov start 1");
    CHECK(nvinfer_overlap_start(ov), "ov start idempotent");

    /* Block all 3 slot workers, push a 4th job into slot 0's queue while worker 0
     * is blocked, then stop() to deterministically drain slots[0].jobs (line 228). */
    g_mutex_lock(&ctx.mu);
    ctx.hold = TRUE;
    g_mutex_unlock(&ctx.mu);
    CHECK(nvinfer_overlap_submit(ov, g_malloc(4)) == GST_FLOW_OK, "ov submit 0");
    CHECK(nvinfer_overlap_submit(ov, g_malloc(4)) == GST_FLOW_OK, "ov submit 1");
    GThread *sub2 = g_thread_new(
        "sub2",
        [](gpointer data) -> gpointer {
            nvinfer_overlap_submit(static_cast<NvInferOverlap *>(data), g_malloc(4));
            return nullptr;
        },
        ov);
    g_usleep(10000);
    GThread *sub3 = g_thread_new(
        "sub3",
        [](gpointer data) -> gpointer {
            nvinfer_overlap_submit(static_cast<NvInferOverlap *>(data), g_malloc(4));
            return nullptr;
        },
        ov);
    g_usleep(10000);
    GThread *unblocker = g_thread_new(
        "unblock",
        [](gpointer data) -> gpointer {
            auto *c = static_cast<OvTestCtx *>(data);
            g_usleep(20000);
            g_mutex_lock(&c->mu);
            c->hold = FALSE;
            g_cond_broadcast(&c->cv);
            g_mutex_unlock(&c->mu);
            return nullptr;
        },
        &ctx);
    nvinfer_overlap_stop(ov);
    g_thread_join(unblocker);
    g_thread_join(sub2);
    g_thread_join(sub3);
    nvinfer_overlap_free(ov);
    g_cond_clear(&ctx.cv);
    g_mutex_clear(&ctx.mu);
}

gboolean dummy_consume(const NvInferPreprocessUnit *, gpointer)
{
    return TRUE;
}

void test_preprocess_meta_bridge_faults()
{
    gchar *err = nullptr;
    CHECK(nvinfer_preprocess_meta_foreach(nullptr, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge null batch");
    g_clear_pointer(&err, g_free);

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 0;
    frame->batch_id = 0;
    nvds_add_frame_meta_to_batch(batch, frame);

    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 2, dummy_consume, nullptr, &err) == -1,
          "bridge bad order");
    g_clear_pointer(&err, g_free);

    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    um->base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
    um->user_meta_data = nullptr;
    nvds_add_user_meta_to_batch(batch, um);
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge null payload");
    g_clear_pointer(&err, g_free);

    GstNvDsPreProcessBatchMeta pm;
    NvDsPreProcessTensorMeta tm;
    float tensor_buf[8] = {};
    tm.raw_tensor_buffer = tensor_buf;
    tm.data_type = NvDsDataType_FP32;
    tm.gpu_id = 0;
    tm.tensor_name = "input";
    pm.tensor_meta = &tm;
    um->user_meta_data = &pm;

    /* Target mismatch (line 76) */
    pm.target_unique_ids = {99};
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == 0,
          "bridge target mismatch skipped");
    pm.target_unique_ids.clear();

    /* Invalid 5D shape (c == 0 -> plane = UINT64_MAX at 108, seq > 0 at 112) */
    tm.tensor_shape = {1, 0, 2, 1, 1};
    tm.buffer_size = sizeof(float);
    pm.roi_vector.resize(1);
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge invalid 5D shape");
    g_clear_pointer(&err, g_free);

    /* Valid 4D shape, pointer device check fails (124-126) */
    tm.tensor_shape = {1, 1, 2, 2};
    tm.buffer_size = 4 * sizeof(float);
    pm.roi_vector[0].roi = {0.f, 0.f, 10.f, 10.f};
    pm.roi_vector[0].scale_ratio_x = 1.0;
    pm.roi_vector[0].scale_ratio_y = 1.0;
    pm.roi_vector[0].frame_meta = frame;
    g_preproc_ptr_dev_mode = 1;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge ptr device -1");
    g_clear_pointer(&err, g_free);
    g_preproc_ptr_dev_mode = 2;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge ptr gpu mismatch");
    g_clear_pointer(&err, g_free);
    g_preproc_ptr_dev_mode = 0;

    /* Invalid ROI geometry (137-138) */
    pm.roi_vector[0].roi.width = 0.f;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge invalid roi width");
    g_clear_pointer(&err, g_free);
    pm.roi_vector[0].roi.width = 10.f;

    /* resolve_frame: roi.frame_meta == NULL (line 15) */
    pm.roi_vector[0].frame_meta = nullptr;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge null frame_meta");
    g_clear_pointer(&err, g_free);

    /* resolve_frame: unmatched frame_meta (line 22) */
    NvDsFrameMeta alien = {};
    alien.source_id = 77;
    alien.batch_id = 77;
    pm.roi_vector[0].frame_meta = &alien;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, dummy_consume, nullptr, &err) == -1,
          "bridge alien frame_meta");
    g_clear_pointer(&err, g_free);

    um->user_meta_data = nullptr;
    nvds_destroy_batch_meta(batch);
}

void test_cluster_faults()
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);

    /* 1. group_rect: uf_union (54, 56, 58) + nested suppression (174-181) */
    cfg.cluster_mode = 0;
    cfg.group_threshold = 1;
    cfg.eps = 0.25f;
    /* Chain 0~2 (rank[0]=1), 1~2 (rank[1]=0 < rank[0]=1 -> line 56!),
     * plus 3 identical boxes for rank[a] > rank[b] (58) and a == b (54),
     * plus small inner group of 2 eaten by outer group of 4 (174-181)! */
    NvDsInferObjectDetectionInfo objs[12] = {};
    /* Group A (large outer box, 4 copies -> n2 = 4) */
    for (int i = 0; i < 4; i++) {
        objs[i].classId = 0;
        objs[i].left = 10.f;
        objs[i].top = 10.f;
        objs[i].width = 100.f;
        objs[i].height = 100.f;
        objs[i].detectionConfidence = 0.9f;
    }
    /* Group B (small inner box inside Group A, 2 copies -> n1 = 2 < 3 -> eaten!) */
    for (int i = 4; i < 6; i++) {
        objs[i].classId = 0;
        objs[i].left = 30.f;
        objs[i].top = 30.f;
        objs[i].width = 20.f;
        objs[i].height = 20.f;
        objs[i].detectionConfidence = 0.8f;
    }
    /* Chain for rank[a] < rank[b] (line 56): 6~7 (rank[6]=1), 7~9 (p[9]=6), 8~9 (rank[8]=0 <
     * rank[6]=1) */
    objs[6] = {1, 300.f, 10.f, 20.f, 20.f, 0.9f};
    objs[7] = {1, 304.f, 10.f, 20.f, 20.f, 0.8f};
    objs[8] = {1, 312.f, 10.f, 20.f, 20.f, 0.7f};
    objs[9] = {1, 308.f, 10.f, 20.f, 20.f, 0.6f};
    int kept = nvinfer_cluster_objects(&cfg, objs, 10);
    CHECK(kept >= 1, "group_rect union + nested eaten + rank[a]<rank[b]");

    /* nms_keep compaction (keep != i, line 215): box 1 suppressed, box 2 compacted to index 1 */
    cfg.cluster_mode = 2;
    cfg.nms_iou = 0.4f;
    NvDsInferObjectDetectionInfo nms_objs[3] = {
        {0, 10.f, 10.f, 20.f, 20.f, 0.9f},
        {0, 10.f, 10.f, 20.f, 20.f, 0.8f},
        {0, 100.f, 100.f, 20.f, 20.f, 0.7f},
    };
    CHECK(nvinfer_cluster_objects(&cfg, nms_objs, 3) == 2, "nms_keep compact keep != i");
    cfg.cluster_mode = 0;

    /* group_rect alloc fail (105-115) */
    g_fail_malloc_at = 1;
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 2, "group_rect malloc fail");

    /* nms_keep calloc fail (210) & default cluster_mode (279-281) */
    cfg.cluster_mode = 99;
    g_fail_calloc_at = 1;
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 2, "default mode + nms calloc fail");

    /* dbscan_run NvDsInferDBScanCreate fail (247) */
    cfg.cluster_mode = 1;
    g_fail_dbscan_create = 1;
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 2, "dbscan create fail");

    /* cluster_mode = 3 with dbscan filtering out all boxes -> nms_keep(n=0) (line 206) */
    cfg.cluster_mode = 3;
    cfg.dbscan_min_score = 10.0f;
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 0, "hybrid dbscan -> nms_keep(0)");

    /* per-class attrs (337, 339, 341) + per-class alloc fail (311-314) */
    cfg.cluster_mode = 0;
    cfg.class_attrs[0].mask =
        NVINFER_CLASS_EPS | NVINFER_CLASS_DBSCAN_SCORE | NVINFER_CLASS_GROUP_THRESHOLD;
    cfg.class_attrs[0].eps = 0.2f;
    cfg.class_attrs[0].dbscan_min_score = 0.1f;
    cfg.class_attrs[0].group_threshold = 0;
    objs[0] = {0, 10.f, 10.f, 20.f, 20.f, 0.9f};
    objs[1] = {0, 50.f, 50.f, 20.f, 20.f, 0.8f};
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 2, "per-class attrs");
    cfg.group_threshold = 0;
    g_fail_malloc_at = 1;
    CHECK(nvinfer_cluster_objects(&cfg, objs, 2) == 2, "per-class alloc fail fallback");
}

void test_custom_parser_faults()
{
    void *h = nullptr, *fn = nullptr;
    CHECK(!nvinfer_custom_parser_open(nullptr, "f", &h, &fn), "parser open null");
    CHECK(!nvinfer_custom_parser_yolo_gpu(nullptr, nullptr), "yolo gpu null");

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseBboxThrow", &h, &fn),
          "open ParseBboxThrow");
    CHECK(!nvinfer_custom_parser_yolo_gpu(h, fn), "yolo gpu abi throws -> false");

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.num_classes = 2;
    NvDsInferObjectDetectionInfo *objs = nullptr;
    int n_objs = 0;
    CHECK(!nvinfer_custom_parse_bbox(nullptr, nullptr, 0, &cfg, 32, 32, 3, &objs, &n_objs),
          "parse_bbox null");

    int64_t big_shape[10] = {1, 2, 1, 1, 1, 1, 1, 1, 1, 1};
    int64_t one_shape[1] = {1};
    int64_t zero_dim_shape[2] = {1, 0};
    float data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    NvInferHostLayer layers[3] = {};
    layers[0].name = "a";
    layers[0].data = data;
    layers[0].shape = big_shape;
    layers[0].shape_len = 10;
    layers[1].name = "b";
    layers[1].data = data;
    layers[1].shape = one_shape;
    layers[1].shape_len = -1;
    layers[2].name = "c";
    layers[2].data = data;
    layers[2].shape = one_shape;
    layers[2].shape_len = 1;

    CHECK(!nvinfer_custom_parse_bbox(fn, layers, -1, &cfg, 32, 32, 3, &objs, &n_objs),
          "parse_bbox n_layers=-1 + throw");
    CHECK(!nvinfer_custom_parse_bbox(fn, layers, 2, &cfg, 32, 32, 3, &objs, &n_objs),
          "parse_bbox shape clamp + throw");
    nvinfer_custom_parser_close(h);

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseBboxFalse", &h, &fn),
          "open ParseBboxFalse");
    CHECK(!nvinfer_custom_parse_bbox(fn, layers, 1, &cfg, 32, 32, 3, &objs, &n_objs),
          "parse_bbox returns false");
    nvinfer_custom_parser_close(h);

    /* Classifier parser */
    NvInferClassifierAttr *attrs = nullptr;
    int n_attrs = 0;
    CHECK(!nvinfer_custom_parse_classifier(nullptr, nullptr, -1, &cfg, 32, 32, 3, &attrs, &n_attrs),
          "parse_classifier bad args");
    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseClassifierThrow", &h, &fn),
          "open ParseClassifierThrow");
    layers[1].shape = zero_dim_shape;
    layers[1].shape_len = 2;
    CHECK(!nvinfer_custom_parse_classifier(fn, layers, 3, &cfg, 32, 32, 3, &attrs, &n_attrs),
          "parse_classifier 1D/clamp/0dim + throw");
    nvinfer_custom_parser_close(h);

    CHECK(
        nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseClassifierFalseWithAttr", &h, &fn),
        "open ParseClassifierFalseWithAttr");
    CHECK(!nvinfer_custom_parse_classifier(fn, layers, 1, &cfg, 32, 32, 3, &attrs, &n_attrs),
          "parse_classifier false frees attrs");
    nvinfer_custom_parser_close(h);

    /* Segmentation parser */
    int *cmap = nullptr;
    float *pmap = nullptr;
    unsigned oc = 0, ow = 0, oh = 0;
    CHECK(!nvinfer_custom_parse_segmentation(nullptr, nullptr, 0, &cfg, 2, 2, 3, &cmap, &pmap, &oc,
                                             &ow, &oh),
          "parse_seg null");

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseSegThrow", &h, &fn),
          "open ParseSegThrow");
    CHECK(!nvinfer_custom_parse_segmentation(fn, layers, -1, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow,
                                             &oh),
          "parse_seg n_layers=-1 + throw");
    layers[1].shape_len = -1;
    CHECK(!nvinfer_custom_parse_segmentation(fn, layers, 3, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow,
                                             &oh),
          "parse_seg fill_one_layer edge shapes + throw");
    /* NHWC transpose failures (323, 337, 402-403) */
    cfg.segmentation_output_order = 1;
    int64_t bad2d[2] = {1, 2};
    NvInferHostLayer nhwc = {};
    nhwc.name = "s";
    nhwc.data = data;
    nhwc.shape = bad2d;
    nhwc.shape_len = 2;
    CHECK(!nvinfer_custom_parse_segmentation(fn, &nhwc, 1, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow,
                                             &oh),
          "parse_seg nhwc 2D fail");
    int64_t bad3d[3] = {0, 2, 2};
    nhwc.shape = bad3d;
    nhwc.shape_len = 3;
    CHECK(!nvinfer_custom_parse_segmentation(fn, &nhwc, 1, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow,
                                             &oh),
          "parse_seg nhwc 3D zero dim fail");
    nvinfer_custom_parser_close(h);

    /* 3D NHWC transpose ok (331-334, 345) */
    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseSegOk", &h, &fn),
          "open ParseSegOk");
    int64_t ok3d[3] = {2, 2, 2};
    nhwc.shape = ok3d;
    nhwc.shape_len = 3;
    CHECK(
        nvinfer_custom_parse_segmentation(fn, &nhwc, 1, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow, &oh),
        "parse_seg nhwc 3D ok");
    g_free(cmap);
    g_free(pmap);
    nvinfer_custom_parser_close(h);

    /* False + pmap swap (430, 432-434) */
    cfg.segmentation_output_order = 0;
    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseSegFalseSwapPmap", &h, &fn),
          "open ParseSegFalseSwapPmap");
    CHECK(!nvinfer_custom_parse_segmentation(fn, &nhwc, 1, &cfg, 2, 2, 3, &cmap, &pmap, &oc, &ow,
                                             &oh),
          "parse_seg false swap pmap");
    nvinfer_custom_parser_close(h);

    /* Instance mask parser */
    NvDsInferInstanceMaskInfo *masks = nullptr;
    int n_masks = 0;
    CHECK(!nvinfer_custom_parse_instance_mask(nullptr, nullptr, 0, &cfg, 2, 2, 3, &masks, &n_masks),
          "parse_mask null");
    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseMaskThrow", &h, &fn),
          "open ParseMaskThrow");
    CHECK(!nvinfer_custom_parse_instance_mask(fn, layers, -1, &cfg, 2, 2, 3, &masks, &n_masks),
          "parse_mask n_layers=-1 + throw");
    nvinfer_custom_parser_close(h);

    CHECK(nvinfer_custom_parser_open(NVINFER_TEST_FAULT_LIB, "ParseMaskFalseWithMask", &h, &fn),
          "open ParseMaskFalseWithMask");
    CHECK(!nvinfer_custom_parse_instance_mask(fn, layers, 1, &cfg, 2, 2, 3, &masks, &n_masks),
          "parse_mask false frees masks");
    nvinfer_custom_parser_close(h);
}

void test_cfg_faults()
{
    nvinfer_cfg_init(nullptr);
    nvinfer_cfg_clear(nullptr);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    nvinfer_cfg_parse_class_ids(&cfg, "");
    nvinfer_cfg_parse_class_ids(&cfg, "0;;1");
    CHECK(!nvinfer_cfg_select_object(nullptr, 0, 0, 10, 10), "select null");
    CHECK(!nvinfer_cfg_select_object(&cfg, 0, 0, 0.5f, 10), "select w<1");
    cfg.max_input_object_height = 10;
    CHECK(!nvinfer_cfg_select_object(&cfg, 0, 0, 10, 20), "select h>max");
    CHECK(!nvinfer_cfg_keep_detection(nullptr, 0, 0.5f, 10, 10), "keep null");
    CHECK(nvinfer_cfg_precluster_for_class(nullptr, 0) == 0.f, "precluster null");
    CHECK(!nvinfer_cfg_parse_ini(nullptr, "/tmp/x", nullptr), "parse_ini null");
    ProviderTensor *sel = nullptr;
    int32_t nsel = 0;
    CHECK(!nvinfer_cfg_select_outputs(nullptr, nullptr, 0, &sel, &nsel), "select_outputs null");
    CHECK(nvinfer_cfg_select_outputs(&cfg, nullptr, 0, &sel, &nsel) && nsel == 0,
          "select_outputs 0");
    CHECK(nvinfer_cfg_provider_precision(nullptr) == NV_PROV_FP32, "precision null");
    ProviderConfig pc;
    nvinfer_cfg_to_provider(nullptr, nullptr);
    nvinfer_cfg_to_provider(nullptr, &pc);

    /* Huge label file with empty semicolon tokens & > NVINFER_CFG_MAX_LABELS entries */
    std::string lbl_txt = "a;;b\n";
    for (int i = 0; i < NVINFER_CFG_MAX_LABELS + 5; i++)
        lbl_txt += "l;";
    lbl_txt += "\nextra_line\n";
    std::string lbl_path = write_temp_file(".txt", lbl_txt.c_str());

    setenv("MAINSTREAM_WORKSPACE", "/tmp/ws", 1);
    std::string ini_good = "[other-group]\n"
                           "foo=bar\n"
                           "[property]\n"
                           "onnx-file=\n"
                           "model-engine-file=/workspace/sub/model.mxr\n"
                           "mean-file=/workspace\n"
                           "int8-calib-file=/workspace_other/c.bin\n"
                           "labelfile-path=" +
                           lbl_path +
                           "\n"
                           "operate-on-class-ids=0;;1\n"
                           "border-color=1;0;0;1\n"
                           "[class-attrs-0]\n"
                           "post-cluster-threshold=0.3\n"
                           "detected-min-h=10\n"
                           "detected-max-w=200\n"
                           "detected-max-h=300\n"
                           "bg-color=0;0;0;1\n"
                           "eps=0.4\n"
                           "dbscan-min-score=0.2\n"
                           "group-threshold=2\n";
    std::string p1 = write_temp_file(".ini", ini_good.c_str());
    GError *err = nullptr;
    CHECK(nvinfer_cfg_parse_ini(&cfg, p1.c_str(), &err), "parse_ini good coverage");
    g_clear_error(&err);
    unlink(p1.c_str());
    unlink(lbl_path.c_str());

    /* Unreadable labelfile-path (line 449) */
    std::string p_nolbl =
        write_temp_file(".ini", "[property]\nlabelfile-path=/nonexistent_lbl_xyz/l.txt\n");
    CHECK(nvinfer_cfg_parse_ini(&cfg, p_nolbl.c_str(), &err), "parse_ini missing label file ok");
    g_clear_error(&err);
    unlink(p_nolbl.c_str());

    /* Also multi-line label overflow (line 489) */
    std::string lbl_lines;
    for (int i = 0; i < NVINFER_CFG_MAX_LABELS + 5; i++)
        lbl_lines += "cls\n";
    std::string lbl_path2 = write_temp_file(".txt", lbl_lines.c_str());
    std::string ini_lbl2 = "[property]\nlabelfile-path=" + lbl_path2 + "\n";
    std::string p_lbl2 = write_temp_file(".ini", ini_lbl2.c_str());
    CHECK(nvinfer_cfg_parse_ini(&cfg, p_lbl2.c_str(), &err), "parse_ini multiline max labels");
    g_clear_error(&err);
    unlink(p_lbl2.c_str());
    unlink(lbl_path2.c_str());
    unsetenv("MAINSTREAM_WORKSPACE");

    /* Invalid INI cases */
    const char *bad_inis[] = {
        "[property]\ntopk=\n",
        "[property]\neps=notfloat\n",
        "[property]\nop-tensor-files=a.bin;;b.bin\n",
        "[property]\ncustom-network-config=foo\n",
        "[property]\nclass-attrs-foo=1\n",
        "[class-attrs-0]\nbatch-size=1\n",
        "[class-attrs-bad]\neps=0.5\n",
    };
    for (const char *txt : bad_inis) {
        std::string pb = write_temp_file(".ini", txt);
        CHECK(!nvinfer_cfg_parse_ini(&cfg, pb.c_str(), &err), txt);
        g_clear_error(&err);
        unlink(pb.c_str());
    }
    nvinfer_cfg_clear(&cfg);
}

void test_plugin_faults()
{
    NvInferPlugin *p = nullptr;
    CHECK(!nvinfer_plugin_open(nullptr, &p), "plugin open null");
    CHECK(!nvinfer_plugin_enqueue(nullptr, 0), "plugin enqueue null");
    float in4[4] = {1, 2, 3, 4};
    int64_t sh1[1] = {4};
    const float *outp = nullptr;
    CHECK(!nvinfer_plugin_process_tensor(nullptr, in4, 0, sh1, 1, &outp), "process_tensor null");
    CHECK(nvinfer_plugin_init_inputs(nullptr, 1, 32, 32, 3), "init_inputs null");

    void *fh = dlopen(NVINFER_TEST_FAULT_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(fh != nullptr, "dlopen fault plugin lib");
    auto set_mode = reinterpret_cast<void (*)(int)>(dlsym(fh, "fault_plugin_set_mode"));
    CHECK(set_mode != nullptr, "dlsym fault_plugin_set_mode");

    /* Mode 1: Get returns false with non-null fac whose Destroy throws (474, 476-478)
     * + parser-only init_inputs image_shape (588-593, 598-600, 559-561) */
    set_mode(1);
    CHECK(nvinfer_plugin_open(NVINFER_TEST_FAULT_LIB, &p) && p != nullptr, "plugin mode 1 open");
    CHECK(nvinfer_plugin_init_inputs(p, 1, 640, 480, 3), "plugin mode 1 init_inputs");
    float shape_out[2] = {};
    CHECK(nvinfer_plugin_copy_image_shape(p, shape_out) && shape_out[0] == 640.f &&
              shape_out[1] == 480.f,
          "copy_image_shape ok");
    nvinfer_plugin_close(p);

    /* Mode 2: Wrong ABI whose Destroy throws (488-490) */
    set_mode(2);
    CHECK(nvinfer_plugin_open(NVINFER_TEST_FAULT_LIB, &p) && p != nullptr, "plugin mode 2 open");
    nvinfer_plugin_close(p);

    /* Mode 0: valid plugin + mock MIGraphX dlopen/dlsym tests */
    set_mode(0);
    g_mock_mgx_dl = 1; /* all dlopen fail -> lines 94, 161 */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_FAULT_LIB, &p) && p != nullptr, "plugin open no mgx");
    nvinfer_plugin_close(p);

    /* MIGRAPHX_LIB env succeeds (85-87), missing op_create (166) */
    setenv("MIGRAPHX_LIB", "/tmp/fake_mgx.so", 1);
    g_mock_mgx_dl = 3;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_FAULT_LIB, &p) && p != nullptr,
          "plugin open env mgx missing op_create");
    nvinfer_plugin_close(p);

    /* Open with valid mock MIGraphX (mgx_registered = 1) */
    g_mock_mgx_dl = 2;
    g_mgx_fail_step = 0;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_FAULT_LIB, &p) && p != nullptr,
          "plugin open with mock mgx");

    /* process_tensor validation (672, 676) */
    int64_t bad_dim[1] = {0};
    int64_t huge_dim[1] = {static_cast<int64_t>(INT_MAX) + 10};
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 0, bad_dim, 1, &outp), "process_tensor dim<=0");
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 0, huge_dim, 1, &outp),
          "process_tensor count>INT_MAX");

    /* try_compile_mgx failure paths: missing dlsym (264) and steps 1..10 + compile ref/gpu fallback
     * (296-300, 303, 326, 407, 655) */
    g_mock_mgx_dl = 4;
    CHECK(!nvinfer_plugin_enqueue(p, 0), "enqueue missing prog_create");
    g_mock_mgx_dl = 2;
    for (int step = 1; step <= 10; step++) {
        g_mgx_fail_step = step;
        g_mgx_ins_calls = 0;
        CHECK(!nvinfer_plugin_enqueue(p, 0), "try_compile_mgx step fail");
    }
    g_mgx_fail_step = 0;
    g_mgx_compile_fail_mode = 2;
    g_mgx_compile_calls = 0;
    CHECK(!nvinfer_plugin_enqueue(p, 0), "compile ref+gpu both fail");
    g_mgx_compile_fail_mode = 1;
    g_mgx_compile_calls = 0;
    CHECK(nvinfer_plugin_enqueue(p, 0), "compile ref fail -> gpu fallback ok");
    g_mgx_compile_fail_mode = 0;

    /* run_mgx pshapes fail (365) */
    g_mgx_fail_pshapes = 1;
    CHECK(!nvinfer_plugin_enqueue(p, 0), "run_mgx pshapes fail");
    g_mgx_fail_pshapes = 0;

#ifdef MAINSTREAM_HAVE_HIP
    /* HIP paths (102, 132, 413, 623, 628, 679, 683, 707) */
    g_sim_hip = 1;
    g_hip_fail_count = 1;
    CHECK(nvinfer_plugin_enqueue(p, 1), "enqueue hip_present false -> host");
    g_hip_fail_count = 0;

    g_hip_fail_malloc = 1;
    CHECK(!nvinfer_plugin_enqueue(p, 1), "enqueue hipMalloc fail (132, 623)");
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 1, sh1, 1, &outp),
          "process_tensor hipMalloc fail (679)");
    g_hip_fail_malloc = 0;

    g_hip_fail_memset = 1;
    CHECK(!nvinfer_plugin_enqueue(p, 1), "enqueue hipMemset fail (628)");
    g_hip_fail_memset = 0;

    g_fail_try_malloc_at = 1;
    CHECK(!nvinfer_plugin_enqueue(p, 1), "run_mgx_tensor device host malloc fail (413)");

    /* run_mgx_on_scratch device success (lines 407-413) */
    CHECK(nvinfer_plugin_enqueue(p, 1), "run_mgx_tensor device ok (407-413)");

    g_hip_fail_memcpy = 1;
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 1, sh1, 1, &outp),
          "process_tensor hipMemcpy fail (683)");
    g_hip_fail_memcpy = 0;

    g_hip_fail_sync = 1;
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 1, sh1, 1, &outp),
          "process_tensor hipDeviceSynchronize fail (707)");
    g_hip_fail_sync = 0;
    g_sim_hip = 0;
#endif
    nvinfer_plugin_close(p);

    /* Standalone throwing plugin (642, 644, 646-648, 700-702) */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_STANDALONE_FAULT_LIB, &p) && p != nullptr,
          "open standalone fault plugin");
    CHECK(!nvinfer_plugin_enqueue(p, 0), "standalone enqueue throws");
    CHECK(!nvinfer_plugin_process_tensor(p, in4, 0, sh1, 1, &outp),
          "standalone process_tensor throws");
    nvinfer_plugin_close(p);

    g_mock_mgx_dl = 0;
    unsetenv("MIGRAPHX_LIB");
    dlclose(fh);
}

void test_gstnvinfer_faults()
{
    CHECK(gst_nvinfer_register(nullptr), "register nvinfer");
    mock_reset();
    float cls_out[2] = {0.1f, 0.9f};
    int64_t cls_shape[2] = {1, 2};
    mock_output("prob", cls_shape, 2, cls_out, sizeof(cls_out), NV_PROV_FLOAT);

    std::string model = write_temp_file(".onnx", "fake-onnx");
    std::string cfg_pri_txt = "[property]\n"
                              "gpu-id=0\n"
                              "batch-size=1\n"
                              "network-type=0\n"
                              "process-mode=1\n"
                              "num-detected-classes=2\n"
                              "infer-dims=3;16;16\n"
                              "onnx-file=" +
                              model + "\n";
    std::string cfg_pri = write_temp_file(".ini", cfg_pri_txt.c_str());

    GstElement *el = gst_element_factory_make("nvinfer", "infer_fault");
    CHECK(el != nullptr, "make nvinfer");
    GstBaseTransform *bt = GST_BASE_TRANSFORM(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);

    /* 1. Properties (696-697, 724, 756-758, 763-780, 813-818, 848-850) */
    g_object_set(el, "config-file-path", "", "model-engine-file", "dummy.mxr",
                 "output-instance-mask", TRUE, "clip-object-outside-roi", FALSE,
                 "crop-objects-to-roi-boundary", TRUE, "strongly-typed", TRUE, "dynamic-properties",
                 "k=v", nullptr);
    gpointer raw_cb = nullptr, raw_ud = nullptr;
    g_object_get(el, "raw-output-generated-callback", &raw_cb, "raw-output-generated-userdata",
                 &raw_ud, nullptr);
    GParamSpec *pspec = g_object_class_find_property(oc, "unique-id");
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    oc->set_property(G_OBJECT(el), 999, &v, pspec);
    oc->get_property(G_OBJECT(el), 999, &v, pspec);
    g_value_unset(&v);

    /* 2. reopen_engine in PAUSED with dummy_warned==FALSE (624, 626) + MAINSTREAM_MIGRAPHX_GRAPH=1
     * (630-633) */
    g_object_set(el, "config-file-path", cfg_pri.c_str(), nullptr);
    gst_element_set_state(el, GST_STATE_PAUSED);
    setenv("MAINSTREAM_MIGRAPHX_GRAPH", "1", 1);
    g_hook_engine_open_fail_at = 1;
    g_object_set(el, "config-file-path", cfg_pri.c_str(), nullptr);
    g_object_set(el, "config-file-path", cfg_pri.c_str(), nullptr);
    unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");

    /* 3. transform_ip with !have_vinfo and no surface -> !mapped (1118-1119) */
    GstBuffer *buf = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "transform_ip unmapped ok");

    /* 4. ensure_batch fails (905) */
    GstBuffer *nobatch = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
    g_hook_create_batch_fail = 1;
    CHECK(btc->transform_ip(bt, nobatch) == GST_FLOW_OK, "ensure_batch fail no overlap");
    gst_buffer_unref(nobatch);

    /* 5. Set caps, test sync primary_batch FAILED / UNAVAILABLE / NULL fm / bad batch_id /
     * infer_frame fail */
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16");
    btc->set_caps(bt, caps, caps);

    NvBufSurface fake_surf = {};
    NvBufSurfaceParams fake_sp = {};
    uint8_t fake_px[16 * 16 * 4] = {};
    fake_sp.dataPtr = fake_px;
    fake_sp.width = 16;
    fake_sp.height = 16;
    fake_sp.pitch = 16 * 4;
    fake_sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    fake_surf.memType = NVBUF_MEM_CUDA_DEVICE;
    fake_surf.batchSize = 1;
    fake_surf.numFilled = 1;
    fake_surf.surfaceList = &fake_sp;

    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              &fake_surf, nullptr);

    /* MAINSTREAM_NVINFER_OVERLAP=0 (line 267) + note_device_surface warning (1058) */
    setenv("MAINSTREAM_NVINFER_OVERLAP", "0", 1);
    g_hook_note_dev_surf = 1;
    g_hook_primary_supported = 1;
    g_hook_primary_batch_mode = 1; /* FAILED (1130-1134) */
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_ERROR, "sync primary FAILED");

    g_hook_primary_batch_mode = 2; /* UNAVAILABLE (1136) + infer_frame fail (1288) */
    g_hook_infer_frame_fail = 1;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_ERROR, "sync primary UNAVAILABLE + infer fail");

    /* NULL fm (1143) & batch_id >= numFilled (1147-1148) */
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    GList null_node = {nullptr, bm->frame_meta_list, nullptr};
    bm->frame_meta_list = &null_node;
    fake_surf.numFilled = 0;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_ERROR, "sync null fm + batch_id >= numFilled");
    bm->frame_meta_list = null_node.next;
    fake_surf.numFilled = 1;
    g_hook_primary_supported = 0;
    g_hook_primary_batch_mode = 0;
    unsetenv("MAINSTREAM_NVINFER_OVERLAP");

    /* 6. Overlap startup failure paths (276, 281-282, 288) then overlap active paths! */
    /* Restart element so overlap_tried resets */
    gst_element_set_state(el, GST_STATE_NULL);
    gst_element_set_state(el, GST_STATE_PAUSED);
    btc->set_caps(bt, caps, caps);

    /* first prepare_primary fails (line 276) */
    g_hook_infer_frame_fail = -1;
    g_hook_prepare_primary_mode = 3;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "overlap prepare 1st fail (276)");

    /* overlap engine prepare fail (281-282) */
    gst_element_set_state(el, GST_STATE_NULL);
    gst_element_set_state(el, GST_STATE_PAUSED);
    btc->set_caps(bt, caps, caps);
    g_hook_prepare_primary_mode = 2;
    g_hook_prepare_primary_calls = 0;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "overlap prepare 2nd fail");

    /* Restart & fail nvinfer_overlap_start (288) */
    gst_element_set_state(el, GST_STATE_NULL);
    gst_element_set_state(el, GST_STATE_PAUSED);
    btc->set_caps(bt, caps, caps);
    g_hook_prepare_primary_mode = 1;
    g_hook_overlap_start_fail = 1;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "overlap start fail");

    /* Restart & let overlap start SUCCEED! */
    gst_element_set_state(el, GST_STATE_NULL);
    gst_element_set_state(el, GST_STATE_PAUSED);
    btc->set_caps(bt, caps, caps);
    g_hook_primary_eligible = 1;
    g_hook_primary_batch_mode = 3; /* SUCCEEDED */
    CHECK(btc->transform_ip(bt, buf) == GST_BASE_TRANSFORM_FLOW_DROPPED,
          "overlap started + candidate queued");

    /* Now primary_overlap != NULL! Test:
     * - ensure_batch fail with overlap (1014-1016)
     * - drain error in transform_ip (1062)
     * - drain error in serialized sink_event (1368-1369, 1373-1374)
     * - GST_NVEVENT_INFER_INTERVAL_UPDATE clamping skip_left (1341)
     */
    GstBuffer *nobatch2 = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
    g_hook_create_batch_fail = 1;
    CHECK(btc->transform_ip(bt, nobatch2) == GST_FLOW_OK, "overlap ensure_batch fail drain");
    gst_buffer_unref(nobatch2);

    g_hook_primary_eligible = -1;
    g_hook_overlap_drain_flow = 1;
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_ERROR, "overlap drain error in transform_ip");

    g_hook_overlap_drain_flow = 1;
    GstEvent *eos = gst_event_new_eos();
    CHECK(btc->sink_event(bt, eos) == FALSE, "overlap drain error in serialized sink_event");

    /* Interval update clamping skip_left (1341) + skip_batch with overlap active (1033)
     * + FLUSH_START / FLUSH_STOP with overlap active (1342, 1345-1347) */
    g_object_set(el, "interval", 5u, nullptr);
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "set skip_left=5");
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "skip_batch with overlap active (1033)");
    GstEvent *iv_ev = gst_nvevent_infer_interval_update((gchar *)"0", 1);
    btc->sink_event(bt, iv_ev);
    btc->sink_event(bt, gst_event_new_flush_start());
    btc->sink_event(bt, gst_event_new_flush_stop(TRUE));
    g_object_set(el, "interval", 0u, nullptr);
    g_hook_infer_frame_fail = 0;

    /* Stabilize buffer count with overlap NULL (1019) and overlap active (1017-1018) */
    std::string cfg_stab_txt = cfg_pri_txt + "stabilize-buffer-count=5\n";
    std::string cfg_stab = write_temp_file(".ini", cfg_stab_txt.c_str());
    g_object_set(el, "config-file-path", cfg_stab.c_str(), nullptr);
    gst_element_set_state(el, GST_STATE_NULL);
    setenv("MAINSTREAM_NVINFER_OVERLAP", "0", 1);
    gst_element_set_state(el, GST_STATE_PAUSED);
    btc->set_caps(bt, caps, caps);
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "not stabilized without overlap (1019)");
    unsetenv("MAINSTREAM_NVINFER_OVERLAP");
    gst_element_set_state(el, GST_STATE_NULL);
    setenv("MAINSTREAM_MIGRAPHX_GRAPH", "1", 1);
    gst_element_set_state(el, GST_STATE_PAUSED);
    unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");
    btc->set_caps(bt, caps, caps);
    CHECK(btc->transform_ip(bt, buf) == GST_FLOW_OK, "overlap not stabilized drain (1017-1018)");
    unlink(cfg_stab.c_str());

    /* Overlap job worker paths (186-190 FAILED, 203, 206-207, 211, 215 UNAVAILABLE) via real
     * pipeline! */
    auto safe_batch_release = [](gpointer data, gpointer user_data) {
        auto *bmeta = static_cast<NvDsBatchMeta *>(data);
        if (bmeta)
            bmeta->frame_meta_list = g_list_remove_all(bmeta->frame_meta_list, nullptr);
        nvds_batch_meta_release_func(data, user_data);
    };
    auto make_surf_buf = [&](bool prepend_null_frame) -> GstBuffer * {
        GstBuffer *b = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
        NvDsBatchMeta *bmeta = nvds_create_batch_meta(1);
        NvDsFrameMeta *fmeta = nvds_acquire_frame_meta_from_pool(bmeta);
        fmeta->batch_id = 0;
        fmeta->source_id = 0;
        fmeta->source_frame_width = 16;
        fmeta->source_frame_height = 16;
        nvds_add_frame_meta_to_batch(bmeta, fmeta);
        if (prepend_null_frame) {
            bmeta->frame_meta_list = g_list_prepend(bmeta->frame_meta_list, nullptr);
        }
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bmeta, nullptr, nvds_batch_meta_copy_func,
                                               safe_batch_release);
        if (m)
            m->meta_type = NVDS_BATCH_GST_META;
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                  g_quark_from_static_string("nvbufsurface"), &fake_surf, nullptr);
        return b;
    };

    gst_element_set_state(el, GST_STATE_NULL);
    g_object_set(el, "config-file-path", cfg_pri.c_str(), nullptr);
    GstElement *pipe = gst_pipeline_new("ov_pipe");
    GstElement *sink = gst_element_factory_make("fakesink", "fs");
    gst_bin_add_many(GST_BIN(pipe), GST_ELEMENT(gst_object_ref(el)), sink, nullptr);
    gst_element_link(el, sink);
    g_hook_primary_eligible = 1;
    /* Case A: process_primary_job returns FAILED (186-190) */
    g_hook_primary_batch_mode = 1;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstPad *sinkpad = gst_element_get_static_pad(el, "sink");
    gst_pad_send_event(sinkpad, gst_event_new_stream_start("s1"));
    gst_pad_send_event(sinkpad, gst_event_new_caps(caps));
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_send_event(sinkpad, gst_event_new_segment(&seg));
    gst_pad_chain(sinkpad, make_surf_buf(false));
    gst_pad_send_event(sinkpad, gst_event_new_eos());
    gst_element_set_state(pipe, GST_STATE_NULL);

    /* Case B: process_primary_job returns UNSUPPORTED + NULL fm (203) + infer_frame fail (211, 215)
     */
    g_hook_primary_batch_mode = 2;
    g_hook_infer_frame_fail = 1;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    gst_pad_send_event(sinkpad, gst_event_new_stream_start("s2"));
    gst_pad_send_event(sinkpad, gst_event_new_caps(caps));
    gst_pad_send_event(sinkpad, gst_event_new_segment(&seg));
    gst_pad_chain(sinkpad, make_surf_buf(true));
    gst_pad_send_event(sinkpad, gst_event_new_eos());
    gst_element_set_state(pipe, GST_STATE_NULL);

    /* Case C: process_primary_job returns UNSUPPORTED + batch_id >= numFilled (206-207) */
    fake_surf.numFilled = 0;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    gst_pad_send_event(sinkpad, gst_event_new_stream_start("s3"));
    gst_pad_send_event(sinkpad, gst_event_new_caps(caps));
    gst_pad_send_event(sinkpad, gst_event_new_segment(&seg));
    gst_pad_chain(sinkpad, make_surf_buf(false));
    gst_pad_send_event(sinkpad, gst_event_new_eos());
    fake_surf.numFilled = 1;
    gst_element_set_state(pipe, GST_STATE_NULL);

    /* Case D: process_primary_job returns SUCCEEDED (182) + publish_primary_job (221-226) */
    g_hook_primary_batch_mode = 3;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    gst_pad_send_event(sinkpad, gst_event_new_stream_start("s4"));
    gst_pad_send_event(sinkpad, gst_event_new_caps(caps));
    gst_pad_send_event(sinkpad, gst_event_new_segment(&seg));
    gst_pad_chain(sinkpad, make_surf_buf(false));
    gst_pad_send_event(sinkpad, gst_event_new_eos());
    gst_element_set_state(pipe, GST_STATE_NULL);

    gst_object_unref(sinkpad);
    gst_object_unref(pipe);
    g_hook_primary_eligible = 0;
    g_hook_primary_batch_mode = 0;
    g_hook_prepare_primary_mode = 0;

    /* 6b. input-tensor-meta with MAINSTREAM_643_EVIDENCE=1 (959, 965-969) */
    {
        GstElement *t_el = gst_element_factory_make("nvinfer", "infer_tmeta");
        GstBaseTransform *t_bt = GST_BASE_TRANSFORM(t_el);
        GstBaseTransformClass *t_btc = GST_BASE_TRANSFORM_GET_CLASS(t_el);
        g_object_set(t_el, "config-file-path", cfg_pri.c_str(), "input-tensor-meta", TRUE, nullptr);
        gst_element_set_state(t_el, GST_STATE_PAUSED);
        t_btc->set_caps(t_bt, caps, caps);

        GstBuffer *tbuf = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
        NvDsBatchMeta *tbm = nvds_create_batch_meta(1);
        NvDsFrameMeta *tfm = nvds_acquire_frame_meta_from_pool(tbm);
        tfm->source_id = 0;
        tfm->frame_num = 1;
        tfm->source_frame_width = 16;
        tfm->source_frame_height = 16;
        nvds_add_frame_meta_to_batch(tbm, tfm);
        NvDsUserMeta *tum = nvds_acquire_user_meta_from_pool(tbm);
        tum->base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
        GstNvDsPreProcessBatchMeta tpm;
        NvDsPreProcessTensorMeta ttm;
        std::vector<float> tdata(3 * 16 * 16, 0.25f);
        ttm.raw_tensor_buffer = tdata.data();
        ttm.buffer_size = tdata.size() * sizeof(float);
        ttm.tensor_shape = {1, 3, 16, 16};
        ttm.data_type = NvDsDataType_FP32;
        ttm.gpu_id = 0;
        ttm.tensor_name = "input";
        tpm.tensor_meta = &ttm;
        tpm.roi_vector.resize(1);
        tpm.roi_vector[0].roi = {0.f, 0.f, 16.f, 16.f};
        tpm.roi_vector[0].scale_ratio_x = 1.0;
        tpm.roi_vector[0].scale_ratio_y = 1.0;
        tpm.roi_vector[0].frame_meta = tfm;
        tum->user_meta_data = &tpm;
        nvds_add_user_meta_to_batch(tbm, tum);
        NvDsMeta *tmeta = gst_buffer_add_nvds_meta(tbuf, tbm, nullptr, nvds_batch_meta_copy_func,
                                                   nvds_batch_meta_release_func);
        if (tmeta)
            tmeta->meta_type = NVDS_BATCH_GST_META;

        setenv("MAINSTREAM_643_EVIDENCE", "1", 1);
        g_hook_infer_frame_fail = -1;
        CHECK(t_btc->transform_ip(t_bt, tbuf) == GST_FLOW_OK,
              "input-tensor-meta evidence path (959, 965-969)");
        g_hook_infer_frame_fail = 0;
        unsetenv("MAINSTREAM_643_EVIDENCE");

        gst_buffer_unref(tbuf);
        gst_element_set_state(t_el, GST_STATE_NULL);
        gst_object_unref(t_el);
    }

    /* 6c. Secondary DETECTOR (network-type=0, process-mode=2) for should_reinfer (451-452) */
    {
        std::string cfg_sdet_txt = "[property]\n"
                                   "gpu-id=0\n"
                                   "gie-unique-id=16\n"
                                   "batch-size=1\n"
                                   "network-type=0\n"
                                   "process-mode=2\n"
                                   "secondary-reinfer-interval=100\n"
                                   "infer-dims=3;16;16\n"
                                   "onnx-file=" +
                                   model + "\n";
        std::string cfg_sdet = write_temp_file(".ini", cfg_sdet_txt.c_str());
        GstElement *sdet = gst_element_factory_make("nvinfer", "sdet_sync");
        GstBaseTransform *dbt = GST_BASE_TRANSFORM(sdet);
        GstBaseTransformClass *dbtc = GST_BASE_TRANSFORM_GET_CLASS(sdet);
        g_object_set(sdet, "config-file-path", cfg_sdet.c_str(), nullptr);
        gst_element_set_state(sdet, GST_STATE_PAUSED);
        dbtc->set_caps(dbt, caps, caps);

        GstBuffer *dbuf = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
        NvDsBatchMeta *dbm = nvds_create_batch_meta(1);
        NvDsFrameMeta *dfm = nvds_acquire_frame_meta_from_pool(dbm);
        dfm->source_id = 0;
        dfm->frame_num = 10;
        dfm->source_frame_width = 16;
        dfm->source_frame_height = 16;
        nvds_add_frame_meta_to_batch(dbm, dfm);
        NvDsObjectMeta *dobj = nvds_acquire_obj_meta_from_pool(dbm);
        dobj->unique_component_id = 1;
        dobj->class_id = 0;
        dobj->object_id = 777;
        dobj->rect_params = {0, 0, 10, 10, 0, {}, 0, 0, {}, 0, 0, 0};
        nvds_add_obj_meta_to_frame(dfm, dobj, nullptr);
        NvDsMeta *dmeta = gst_buffer_add_nvds_meta(dbuf, dbm, nullptr, nvds_batch_meta_copy_func,
                                                   nvds_batch_meta_release_func);
        if (dmeta)
            dmeta->meta_type = NVDS_BATCH_GST_META;
        g_hook_infer_obj_mode = 3;
        CHECK(dbtc->transform_ip(dbt, dbuf) == GST_FLOW_OK, "sdet infer 1");
        dfm->frame_num = 11;
        CHECK(dbtc->transform_ip(dbt, dbuf) == GST_FLOW_OK, "sdet should_reinfer (451-452)");
        g_hook_infer_obj_mode = 0;
        gst_buffer_unref(dbuf);
        gst_element_set_state(sdet, GST_STATE_NULL);
        gst_object_unref(sdet);
        unlink(cfg_sdet.c_str());
    }

    /* 7. Secondary classifier SYNC + ASYNC paths! */
    std::string cfg_sgie_sync_txt = "[property]\n"
                                    "gpu-id=0\n"
                                    "gie-unique-id=15\n"
                                    "batch-size=1\n"
                                    "network-type=1\n"
                                    "process-mode=2\n"
                                    "interval=1\n"
                                    "secondary-reinfer-interval=100\n"
                                    "infer-dims=3;16;16\n"
                                    "onnx-file=" +
                                    model + "\n";
    std::string cfg_sgie_sync = write_temp_file(".ini", cfg_sgie_sync_txt.c_str());

    GstElement *sgie = gst_element_factory_make("nvinfer", "sgie_sync");
    GstBaseTransform *sbt = GST_BASE_TRANSFORM(sgie);
    GstBaseTransformClass *sbtc = GST_BASE_TRANSFORM_GET_CLASS(sgie);
    g_object_set(sgie, "config-file-path", cfg_sgie_sync.c_str(), nullptr);
    gst_element_set_state(sgie, GST_STATE_PAUSED);
    sbtc->set_caps(sbt, caps, caps);

    GstBuffer *sbuf = gst_buffer_new_allocate(nullptr, 16 * 16 * 4, nullptr);
    NvDsBatchMeta *sbm = nvds_create_batch_meta(1);
    NvDsFrameMeta *sfm = nvds_acquire_frame_meta_from_pool(sbm);
    sfm->source_id = 0;
    sfm->frame_num = 10;
    sfm->source_frame_width = 16;
    sfm->source_frame_height = 16;
    nvds_add_frame_meta_to_batch(sbm, sfm);
    NvDsObjectMeta *sobj = nvds_acquire_obj_meta_from_pool(sbm);
    sobj->unique_component_id = 1;
    sobj->class_id = 0;
    sobj->object_id = 101;
    sobj->rect_params = {0, 0, 10, 10, 0, {}, 0, 0, {}, 0, 0, 0};
    nvds_add_obj_meta_to_frame(sfm, sobj, nullptr);
    auto safe_sbuf_release = [](gpointer data, gpointer user_data) {
        auto *bmeta = static_cast<NvDsBatchMeta *>(data);
        if (bmeta) {
            for (GList *fl = bmeta->frame_meta_list; fl; fl = fl->next) {
                auto *fm = static_cast<NvDsFrameMeta *>(fl->data);
                for (GList *ol = fm ? fm->obj_meta_list : nullptr; ol; ol = ol->next) {
                    auto *om = static_cast<NvDsObjectMeta *>(ol->data);
                    for (GList *cl = om ? om->classifier_meta_list : nullptr; cl; cl = cl->next) {
                        auto *cm = static_cast<NvDsClassifierMeta *>(cl->data);
                        if (cm)
                            cm->label_info_list = g_list_remove_all(cm->label_info_list, nullptr);
                    }
                }
            }
        }
        nvds_batch_meta_release_func(data, user_data);
    };
    NvDsMeta *sm =
        gst_buffer_add_nvds_meta(sbuf, sbm, nullptr, nvds_batch_meta_copy_func, safe_sbuf_release);
    if (sm)
        sm->meta_type = NVDS_BATCH_GST_META;

    /* Run 1: infer_object succeeds, attaches multi-classifier + NULL label node (352, 376) */
    g_hook_infer_obj_mode = 3;
    g_hook_infer_obj_null_lbl = 1;
    CHECK(sbtc->transform_ip(sbt, sbuf) == GST_FLOW_OK, "sync sgie infer 1");

    /* Run 2: skip_batch == TRUE with history (1249-1254) + restore_classifier (376) */
    CHECK(sbtc->transform_ip(sbt, sbuf) == GST_FLOW_OK, "sync sgie skip_batch restore");

    /* Test restore_classifier pool fail (373, 380) during skip_batch */
    g_object_set(sgie, "interval", 1u, nullptr);
    sbtc->transform_ip(sbt, sbuf); /* non-skip -> !should_reinfer -> restore */
    g_hook_acq_cls_fail = 1;
    sbtc->transform_ip(sbt, sbuf); /* skip_batch -> restore cls fail (373) */
    g_hook_acq_lbl_fail = 1;
    sbtc->transform_ip(sbt, sbuf); /* non-skip -> restore lbl fail (380) */

    /* should_reinfer elapsed < 0 (frame clock reset, line 449) + infer_object fail (1266-1268) */
    sfm->frame_num = 1;
    g_object_set(sgie, "interval", 0u, nullptr);
    g_hook_infer_obj_mode = 1;
    CHECK(sbtc->transform_ip(sbt, sbuf) == GST_FLOW_ERROR, "sync sgie frame reset + infer fail");

    /* Stale history cleanup at buffer_index % 256 == 0 (387, 390-392) */
    g_hook_infer_obj_mode = 3;
    sfm->frame_num = 10;
    for (int i = 0; i < 260; i++)
        sbtc->transform_ip(sbt, sbuf);

    gst_element_set_state(sgie, GST_STATE_NULL);
    gst_object_unref(sgie);
    unlink(cfg_sgie_sync.c_str());

    /* 8. Async SGIE paths (426-437, 509-513, 583, 1086, 1186, 1190-1193, 1202, 1213) */
    std::string cfg_sgie_async_txt = "[property]\n"
                                     "gpu-id=0\n"
                                     "gie-unique-id=15\n"
                                     "batch-size=1\n"
                                     "network-type=1\n"
                                     "process-mode=2\n"
                                     "classifier-async-mode=1\n"
                                     "interval=1\n"
                                     "secondary-reinfer-interval=0\n"
                                     "infer-dims=3;16;16\n"
                                     "onnx-file=" +
                                     model + "\n";
    std::string cfg_sgie_async = write_temp_file(".ini", cfg_sgie_async_txt.c_str());

    GstElement *asgie = gst_element_factory_make("nvinfer", "sgie_async");
    GstBaseTransform *abt = GST_BASE_TRANSFORM(asgie);
    GstBaseTransformClass *abtc = GST_BASE_TRANSFORM_GET_CLASS(asgie);
    g_object_set(asgie, "config-file-path", cfg_sgie_async.c_str(), nullptr);
    gst_element_set_state(asgie, GST_STATE_PAUSED);
    abtc->set_caps(abt, caps, caps);

    /* input-tensor-meta with async_worker active -> line 1086! */
    g_object_set(asgie, "interval", 0u, "input-tensor-meta", TRUE, nullptr);
    CHECK(abtc->transform_ip(abt, sbuf) == GST_FLOW_ERROR, "async + input-tensor-meta error");
    g_object_set(asgie, "input-tensor-meta", FALSE, "interval", 1u, nullptr);

    /* Device surface on sbuf -> async worker takes CUDA_DEVICE path (509-513) */
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(sbuf),
                              g_quark_from_static_string("nvbufsurface"), &fake_surf, nullptr);

    /* Add an UNTRACKED object (1174) + tracked object */
    NvDsObjectMeta *untracked = nvds_acquire_obj_meta_from_pool(sbm);
    untracked->unique_component_id = 1;
    untracked->class_id = 0;
    untracked->object_id = UNTRACKED_OBJECT_ID;
    untracked->rect_params = {0, 0, 10, 10, 0, {}, 0, 0, {}, 0, 0, 0};
    nvds_add_obj_meta_to_frame(sfm, untracked, nullptr);

    /* Fail async infer_object -> collect_async_results sets history->inferred = FALSE (575)
     * AND skip_batch=TRUE with existing history (1179)! */
    g_hook_infer_obj_mode = 1;
    sfm->source_id = 0;
    sfm->frame_num = 15;
    abtc->transform_ip(abt,
                       sbuf); /* non-skip -> creates history, enqueues task, sets skip_left=1 */
    g_usleep(30000);
    abtc->transform_ip(
        abt, sbuf); /* collects failed result (575) + skip_batch=TRUE with history (1179)! */

    /* Now succeed and reinfer existing history */
    g_hook_infer_obj_mode = 3;
    g_object_set(asgie, "interval", 0u, nullptr);
    sfm->frame_num = 20;
    abtc->transform_ip(abt, sbuf);
    g_usleep(30000);
    sfm->frame_num = 25;
    abtc->transform_ip(abt, sbuf); /* collects ok result, reinfer existing history */

    /* Slow worker -> queue tasks for source 1 FIRST, then source 0 (mixed queue -> 425, 428),
     * AND fill >= 8 tasks then re-submit existing source 0 object (1190)! */
    g_usleep(30000);
    g_hook_infer_obj_mode = 2;
    /* Add 10 tracked objects */
    std::vector<NvDsObjectMeta *> extra_objs;
    for (int i = 0; i < 10; i++) {
        NvDsObjectMeta *eo = nvds_acquire_obj_meta_from_pool(sbm);
        if (eo) {
            eo->unique_component_id = 1;
            eo->class_id = 0;
            eo->object_id = 200 + (guint64)i;
            eo->rect_params = {0, 0, 10, 10, 0, {}, 0, 0, {}, 0, 0, 0};
            nvds_add_obj_meta_to_frame(sfm, eo, nullptr);
            extra_objs.push_back(eo);
        }
    }
    /* First saturate MAX_ASYNC_OUTSTANDING (8) using source 1 so sobj (id=101, src=0,
     * with existing non-pending history) hits line 1190! */
    sfm->source_id = 1;
    sfm->frame_num = 30;
    abtc->transform_ip(abt, sbuf); /* fills all 8 slots with source 1 */
    sfm->source_id = 0;
    sfm->frame_num = 31;
    abtc->transform_ip(
        abt, sbuf); /* sobj (id=101, src=0) has history & pending==FALSE -> hits line 1190! */

    /* Wait for worker to drain, then push 3 tasks for source 1 + 4 for source 0 so
     * invalidate_source(0) keeps source 1 tasks (425, 428) and cancels source 0! */
    g_hook_infer_obj_mode = 3;
    g_usleep(300000);
    sfm->source_id = 0;
    sfm->frame_num = 32;
    abtc->transform_ip(abt, sbuf);
    g_usleep(40000);
    g_hook_infer_obj_mode = 2;
    sfm->source_id = 1;
    sfm->frame_num = 40;
    GList *all_objs = sfm->obj_meta_list;
    GList *cut_node = g_list_nth(all_objs, 4);
    GList *cut_prev = cut_node ? cut_node->prev : nullptr;
    if (cut_prev)
        cut_prev->next = nullptr;
    abtc->transform_ip(abt, sbuf); /* pushes 3 tasks for source 1 */
    if (cut_prev)
        cut_prev->next = cut_node;
    sfm->source_id = 0;
    sfm->frame_num = 41;
    abtc->transform_ip(abt, sbuf); /* fills remaining slots with source 0 */

    /* Send GST_NVEVENT_STREAM_EOS for source 0 to cancel source 0 queued tasks while keeping source
     * 1 (425, 428) */
    GstEvent *s0_eos = gst_event_new_custom(
        (GstEventType)GST_NVEVENT_STREAM_EOS,
        gst_structure_new("nv-stream-eos", "source-id", G_TYPE_UINT, 0u, nullptr));
    abtc->sink_event(abt, s0_eos);

    g_hook_infer_obj_mode = 0;
    gst_element_set_state(asgie, GST_STATE_NULL);
    gst_object_unref(asgie);
    unlink(cfg_sgie_async.c_str());

    gst_buffer_unref(sbuf);
    gst_buffer_unref(buf);
    gst_caps_unref(caps);
    gst_element_set_state(el, GST_STATE_NULL);
    gst_object_unref(el);
    unlink(cfg_pri.c_str());
    unlink(model.c_str());
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_so();
    test_yolo_gpu_layout_overflow();
    test_overlap_faults();
    test_preprocess_meta_bridge_faults();
    test_cluster_faults();
    test_custom_parser_faults();
    test_cfg_faults();
    test_plugin_faults();
    test_gstnvinfer_faults();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("nvinfer tier4c1 faults: all checks passed\n");
    return 0;
}
