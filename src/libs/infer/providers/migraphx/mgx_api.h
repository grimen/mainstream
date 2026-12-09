/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Injectable MIGraphX C-API boundary (packet A4).
 * Tests mock this table. Production wrappers call the public C API
 * (migraphx_parse_onnx / program_compile / save / load / program_run / …).
 * Not a frozen seam — do not confuse with provider.h.
 */
#ifndef NV_MGX_API_H
#define NV_MGX_API_H

#include "int8_calib.h"
#include "provider.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MgxApi {
    /* Parse ONNX into a program (not a module). 0 = ok. */
    int (*parse_onnx)(const char *path, int batch, const int64_t *shape, int32_t n_dim,
                      void **out_prog);
    /* Compile in place. FP16 ⇒ quantize_fp16; INT8 ⇒ quantize_int8.
     * offload_copy for host tensors. Do not silently compile FP32 as INT8. */
    int (*compile)(void *prog, ProviderPrecision precision, int offload_copy);
    /* Optional. When non-NULL, INT8 compiles that carry an NvInt8Calib use
     * this instead of compile and must pass every sample to
     * migraphx_quantize_int8_options_add_calibration_data. */
    int (*compile_calibrated)(void *prog, ProviderPrecision precision, int offload_copy,
                              const NvInt8Calib *calib);
    int (*save)(void *prog, const char *path);
    int (*load)(const char *path, void **out_prog);
    void (*destroy)(void *prog);
    /* Map n_in tensors by name/shape/strides/ptr; fill out[0..*n_out).
     * *keep holds backend state that must live until run_release. */
    int (*run)(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
               int32_t *n_out, int32_t out_cap, void **keep);
    void (*run_release)(void *keep);
    const char *(*last_error)(void);
} MgxApi;

typedef struct MgxAsyncApi {
    int (*run_async)(void **out, void *prog, void *params, void *stream, const char *name);
    int (*synchronize)(void *stream);
} MgxAsyncApi;

int mgx_program_run_sync(void **out, void *prog, void *params, void *stream,
                         const MgxAsyncApi *api);
void mgx_set_api(const MgxApi *api);
/* Ordinary runs a program must complete inside an open capture scope before
 * its next run captures the graph. A startup caller that wants a graph before
 * it closes the scope therefore runs this many times plus once more. */
#define MGX_GRAPH_WARM_RUNS 2u
/* Private startup integration. Caller guarantees other HIP work is quiescent
 * while enabled. Closing admission permits replay, but never new capture. */
__attribute__((visibility("hidden"))) ProviderStatus
mgx_graph_capture_scope(ProviderCtx *ctx, int enabled);
/* dlsym names the production wrappers bind. Tests check these against migraphx.h. */
const char *const *mgx_required_symbols(size_t *n);

#ifdef __cplusplus
}
#endif
#endif /* NV_MGX_API_H */
