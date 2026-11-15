/* provider.h — PROPOSED freeze (A8 ratifies; spec §11.1 rule 1)
 *
 * InferenceProvider: the seam the open nvdsinfer backend calls instead of
 * TensorRT. Implementations: MIGraphX (A4/B4), ORT-MGX-EP (fallback),
 * OpenVINO (Intel, later), TensorRT passthrough (hook, later).
 *
 * C ABI: no exceptions cross this boundary; all calls return ProviderStatus.
 * Compile-cache contract: program binaries (.mxr et al.) keyed by
 * (model-content-hash, input-shape, batch-size, precision) — cache-key logic
 * is provider-owned but must satisfy the unit contract in A4 tests.
 */
#ifndef NV_INFER_PROVIDER_H
#define NV_INFER_PROVIDER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NV_PROVIDER_API_VERSION 1

typedef enum {
    NV_PROV_OK = 0,
    NV_PROV_ERR_BAD_ARG,
    NV_PROV_ERR_MODEL,        /* parse/unsupported-op (see error_string) */
    NV_PROV_ERR_COMPILE,
    NV_PROV_ERR_RUN,
    NV_PROV_ERR_DEVICE,
    NV_PROV_ERR_CACHE,
    NV_PROV_ERR_UNSUPPORTED,
} ProviderStatus;

typedef enum { NV_PROV_FP32, NV_PROV_FP16, NV_PROV_INT8 } ProviderPrecision;
typedef enum {
    NV_PROV_FLOAT = 0,
    NV_PROV_HALF = 1,
    NV_PROV_DATA_INT8 = 2,
    NV_PROV_INT32 = 3,
    NV_PROV_INT64 = 4,
    NV_PROV_UINT8 = 5,
} ProviderDataType;
typedef enum {
    NV_PROV_MIGRAPHX,         /* native                                    */
    NV_PROV_ORT_MGX_EP,       /* ONNX Runtime + MIGraphX EP fallback       */
    NV_PROV_OPENVINO = 16,    /* reserved (Intel wave)                     */
    NV_PROV_TENSORRT  = 32,   /* reserved (NVIDIA passthrough hook)        */
} ProviderKind;

typedef struct {
    const char *model_path;      /* .onnx (or provider-native, e.g. .mxr) */
    const char *cache_dir;       /* compiled-program cache; NULL = disable */
    ProviderPrecision precision;
    int  batch_mode;             /* 0 = compile-per-batch variants,
                                    1 = pad to fixed batch (batch_fixed)   */
    int  batch_fixed;            /* fixed batch when batch_mode==1          */
    int  gpu_id;
    int  enable_fp16_fallback;   /* downgrade instead of failing            */
    int  reserved[8];            /* must be zero-initialized                */
} ProviderConfig;

typedef struct ProviderCtx ProviderCtx;        /* opaque session      */
typedef struct ProviderProgram ProviderProgram;/* opaque compiled model*/

/* A host- or device-resident tensor view. `device` true ⇒ ptr is HIP device
 * memory (zero-copy path from NvVaSurface via nv_va_surface_hip_acquire);
 * false ⇒ host staging copy. */
typedef struct {
    const char *name;
    const void *ptr;
    const int64_t *shape; int32_t shape_len;
    const int64_t *strides;      /* element strides; NULL = contiguous */
    int  device;
    ProviderDataType data_type;    /* zero-initialized views default to float32 */
} ProviderTensor;

/* Lifecycle ---------------------------------------------------------------- */
ProviderStatus provider_create(const ProviderConfig *cfg, ProviderKind kind,
                               ProviderCtx **out);
/* Yields the compiled program for (shape,batch); compiles+persists to cache
 * on miss. Shape/batch values must match the model's declared inputs.     */
ProviderStatus provider_program_get(ProviderCtx *ctx,
                                    const int64_t *input_shape, int32_t shape_len,
                                    int batch, ProviderProgram **out);
/* Synchronous run; outputs array sized by model; tensors valid until next
 * run or provider_outputs_release. */
ProviderStatus provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                            const ProviderTensor *inputs, int32_t n_inputs,
                            ProviderTensor **outputs, int32_t *n_outputs);
ProviderStatus provider_outputs_release(ProviderCtx *ctx, ProviderTensor *outputs);
ProviderStatus provider_destroy(ProviderCtx *ctx);

/* Introspection ------------------------------------------------------------ */
/* Op-coverage probe (dry compile, no execution): returns NV_PROV_ERR_MODEL
 * with error_string listing unsupported ops when the model won't compile. */
ProviderStatus provider_probe(ProviderCtx *ctx, const char *model_path);
const char    *provider_status_string(ProviderStatus s);
const char    *provider_error_string(ProviderCtx *ctx); /* last error detail */
/* "gpu" or "ref" after the last successful MIGraphX compile; empty if none. */
const char    *provider_compile_target(void);
uint32_t       provider_api_version(void);

#ifdef __cplusplus
}
#endif
#endif /* NV_INFER_PROVIDER_H */
