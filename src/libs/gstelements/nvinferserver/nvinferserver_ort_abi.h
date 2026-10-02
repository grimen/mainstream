/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * ORT 1.23.2 C API (ORT_API_VERSION 23) slot indices.
 * Computed as offsetof(OrtApi, name) / sizeof(void *) from the public header.
 * GetApi(23) keeps this layout even on newer runtimes that still serve v23.
 * Not a frozen public header. Do not link libonnxruntime.
 */
#ifndef NVINFERSERVER_ORT_ABI_H
#define NVINFERSERVER_ORT_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MS_ORT_API_VERSION 23
#define MS_ORT_API_SLOTS 390

#define MS_ORT_FLOAT 1
#define MS_ORT_LOG_VERBOSE 0
#define MS_ORT_ARENA_ALLOCATOR 1
#define MS_ORT_MEM_DEFAULT 0

#define MS_ORT_CreateStatus 0
#define MS_ORT_GetErrorMessage 2
#define MS_ORT_CreateEnv 3
#define MS_ORT_CreateEnvWithCustomLogger 4
#define MS_ORT_CreateSession 7
#define MS_ORT_Run 9
#define MS_ORT_CreateSessionOptions 10
#define MS_ORT_SessionGetInputCount 30
#define MS_ORT_SessionGetOutputName 37
#define MS_ORT_CreateTensorWithDataAsOrtValue 49
#define MS_ORT_GetTensorMutableData 51
#define MS_ORT_GetDimensionsCount 61
#define MS_ORT_GetDimensions 62
#define MS_ORT_GetTensorTypeAndShape 65
#define MS_ORT_CreateCpuMemoryInfo 69
#define MS_ORT_MemoryInfoGetName 71
#define MS_ORT_GetAllocatorWithDefaultOptions 78
#define MS_ORT_ReleaseStatus 93
#define MS_ORT_ReleaseMemoryInfo 94
#define MS_ORT_ReleaseSession 95
#define MS_ORT_ReleaseValue 96
#define MS_ORT_ReleaseTensorTypeAndShapeInfo 99
#define MS_ORT_ReleaseSessionOptions 100
#define MS_ORT_GetAvailableProviders 125
#define MS_ORT_ReleaseAvailableProviders 126
#define MS_ORT_AddSessionConfigEntry 130
#define MS_ORT_AppendMIGraphX 209
#define MS_ORT_MemoryInfoGetDeviceType 225
#define MS_ORT_SessionGetMemoryInfoForInputs 380

/* Layout matches OrtMIGraphXProviderOptions in ORT 1.23.2 (88 bytes on LP64). */
typedef struct MsOrtMxOpts {
    int device_id;
    int migraphx_fp16_enable;
    int migraphx_fp8_enable;
    int migraphx_int8_enable;
    int migraphx_use_native_calibration_table;
    const char *migraphx_int8_calibration_table_name;
    int migraphx_save_compiled_model;
    const char *migraphx_save_model_path;
    int migraphx_load_compiled_model;
    const char *migraphx_load_model_path;
    bool migraphx_exhaustive_tune;
    size_t migraphx_mem_limit;
    int migraphx_arena_extend_strategy;
} MsOrtMxOpts;

typedef struct MsOrtAllocator {
    uint32_t version;
    void *(*Alloc)(struct MsOrtAllocator *this_, size_t size);
    void (*Free)(struct MsOrtAllocator *this_, void *p);
} MsOrtAllocator;

#endif
