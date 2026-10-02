/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ORT_H
#define NVINFERSERVER_ORT_H

#include <glib.h>
#include <stddef.h>
#include <stdint.h>

G_BEGIN_DECLS

typedef struct NvInferServerOrt NvInferServerOrt;

/* infer_provider values on NvInferServerCfg. Not nvinfer config-file keys.
 * AUTO reads MAINSTREAM_INFER_PROVIDER=ort-migraphx; otherwise native. */
#define NVINFERSERVER_PROV_AUTO 0
#define NVINFERSERVER_PROV_ORT_MIGRAPHX 1
#define NVINFERSERVER_PROV_NATIVE 2

typedef enum NvInferServerOrtEpResult {
    NVINFERSERVER_ORT_EP_OK = 0,
    NVINFERSERVER_ORT_EP_FAILED = 1,
    NVINFERSERVER_ORT_EP_FALLBACK_NATIVE = 2,
    NVINFERSERVER_ORT_EP_MISSING = 3
} NvInferServerOrtEpResult;

typedef struct NvInferServerOrtEpOpts {
    const char *onnx_path;
    int device_id;
    /* When set, EP init/session failure returns FALLBACK_NATIVE and no session. */
    int fallback_native;
    /* Optional full path. NULL uses MAINSTREAM_ORT_LIB, then libonnxruntime sonames. */
    const char *lib_path;
    /* session.disable_cpu_ep_fallback=1 before the session exists. Default on. */
    int disable_cpu_fallback;
} NvInferServerOrtEpOpts;

gboolean nvinferserver_ort_available(void);
/* Legacy entry. Opens an ORT+MIGraphX session only when the provider choice is
 * ort-migraphx. Never returns a CPU session. */
NvInferServerOrt *nvinferserver_ort_open(const char *onnx);
void nvinferserver_ort_close(NvInferServerOrt *s);
gboolean nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                               int32_t shape_len, const char *in_name, float **out, int64_t *oshape,
                               int32_t *oshape_len, size_t *nelem);
gboolean nvinferserver_ort_run_named(NvInferServerOrt *s, const char *const *names,
                                     const float *const *inputs, const int64_t *const *shapes,
                                     const int32_t *shape_lens, int32_t n_in, float **out,
                                     int64_t *oshape, int32_t *oshape_len, size_t *nelem);

int nvinferserver_provider_resolve(int infer_provider);
NvInferServerOrtEpResult nvinferserver_ort_open_ep(const NvInferServerOrtEpOpts *opts,
                                                   NvInferServerOrt **out);
int nvinferserver_ort_ep_selected(const NvInferServerOrt *s);
int nvinferserver_ort_ep_device_id(const NvInferServerOrt *s);
uint64_t nvinferserver_ort_ep_run_count(const NvInferServerOrt *s);
const char *nvinferserver_ort_ep_providers(const NvInferServerOrt *s);
const char *nvinferserver_ort_ep_log(const NvInferServerOrt *s);
const char *nvinferserver_ort_last_error(void);
const char *nvinferserver_ort_runtime_version(void);
int nvinferserver_ort_cpu_session_count(void);
int nvinferserver_ort_dlopen_count(void);

G_END_DECLS
#endif
