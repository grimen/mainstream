/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MIGraphX InferenceProvider (packet A4).
 * Contract: src/libs/infer/providers/provider.h (frozen).
 *
 * Production path dlopens libmigraphx_c and wraps the public C API
 * (migraphx_parse_onnx, migraphx_program_compile, migraphx_save/load,
 * migraphx_program_run, …). Tests inject a mock MgxApi via mgx_set_api().
 *
 * INT8: compile calls migraphx_quantize_int8 (dlsym, optional). Missing
 * symbol or quantize failure is NV_PROV_ERR_COMPILE unless
 * enable_fp16_fallback (then persist under the fp16 cache key — never
 * claim INT8). nvinfer does not set that fallback. A portable FP32 corpus
 * attached with provider_set_int8_calibration is passed to
 * migraphx_quantize_int8_options_add_calibration_data. An empty corpus is
 * not claimed as calibrated. This is not a TensorRT calibrator cache.
 *
 * .mxr cache: keyed by (content-hash, input-shape, batch, precision,
 * offload_copy, calibration digest). Host tensors compile with offload_copy=1; device tensors
 * compile a distinct offload_copy=0 program so the two cannot clobber.
 * Eviction: unbounded for the life of the ProviderCtx; in-memory programs
 * are destroyed in provider_destroy. Files in cache_dir are not deleted
 * (operator-managed).
 *
 * Staged copy: required for host inputs or when pad-to-fixed-batch grows a
 * tensor. Device padding stays on HIP memory; an unpadded device pointer is
 * passed through to a program compiled with offload_copy=0. Non-contiguous
 * strides are rejected.
 */
#include "mgx_api.h"
#include "provider.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- real C API (dlsym) ------------------------------------------------ */
typedef struct MgxRaw {
    int (*onnx_options_create)(void **);
    int (*onnx_options_destroy)(void *);
    int (*onnx_options_set_default_dim_value)(void *, size_t);
    int (*onnx_options_set_input_parameter_shape)(void *, const char *, size_t *, size_t);
    int (*parse_onnx)(void **, const char *, void *);
    int (*quantize_fp16)(void *);
    int (*quantize_int8)(void *, void *, void *);
    int (*quantize_int8_options_create)(void **);
    int (*quantize_int8_options_destroy)(void *);
    int (*quantize_int8_options_add_op_name)(void *, const char *);
    int (*quantize_int8_options_add_calibration_data)(void *, void *);
    int (*compile_options_create)(void **);
    int (*compile_options_destroy)(void *);
    int (*compile_options_set_offload_copy)(void *, bool);
    int (*compile_options_set_compile_mode)(void *, int8_t);
    int (*target_create)(void **, const char *);
    int (*target_destroy)(void *);
    int (*program_compile)(void *, void *, void *);
    int (*program_destroy)(void *);
    int (*file_options_create)(void **);
    int (*file_options_destroy)(void *);
    int (*save)(void *, const char *, void *);
    int (*load)(void **, const char *, void *);
    int (*program_get_parameter_shapes)(void **, void *);
    int (*program_parameter_shapes_destroy)(void *);
    int (*program_parameter_shapes_size)(size_t *, void *);
    int (*program_parameter_shapes_names)(const char **, void *);
    int (*program_parameter_shapes_get)(const void **, void *, const char *);
    int (*shape_create)(void **, int, size_t *, size_t);
    int (*shape_destroy)(void *);
    int (*shape_bytes)(size_t *, const void *);
    int (*shape_type)(int *, const void *);
    int (*shape_lengths)(const size_t **, size_t *, const void *);
    int (*argument_create)(void **, const void *, void *);
    int (*argument_destroy)(void *);
    int (*argument_buffer)(char **, const void *);
    int (*argument_shape)(const void **, const void *);
    int (*program_parameters_create)(void **);
    int (*program_parameters_destroy)(void *);
    int (*program_parameters_add)(void *, const char *, const void *);
    int (*program_run)(void **, void *, void *);
    int (*program_run_async)(void **, void *, void *, void *, const char *);
    int (*arguments_destroy)(void *);
    int (*arguments_size)(size_t *, void *);
    int (*arguments_get)(const void **, void *, size_t);
} MgxRaw;

static MgxRaw g_raw;
static void *g_mgx_h;
typedef struct RawError {
    char text[256];
} RawError;
static pthread_key_t g_raw_err_key;
static pthread_once_t g_raw_err_once = PTHREAD_ONCE_INIT;
static RawError g_raw_err_fallback;

static void raw_err_key_create(void)
{
    (void)pthread_key_create(&g_raw_err_key, free);
}

static RawError *raw_err(void)
{
    (void)pthread_once(&g_raw_err_once, raw_err_key_create);
    RawError *err = pthread_getspecific(g_raw_err_key);
    if (!err) {
        err = calloc(1, sizeof *err);
        if (err && pthread_setspecific(g_raw_err_key, err) != 0) {
            free(err);
            err = NULL;
        }
    }
    return err ? err : &g_raw_err_fallback;
}

#define g_raw_err (raw_err()->text)
static size_t contig_bytes(const ProviderTensor *t);

/* HIP is dlopen-only (cpu-ci has no libamdhip64). Used to bind extra GPU
 * parameters MIGraphX exposes when compiled with offload_copy=0 (outputs). */
static void *g_hip_h;
static int (*g_hipMalloc)(void **, size_t);
static int (*g_hipFree)(void *);
static int (*g_hipDeviceSynchronize)(void);
static int (*g_hipMemcpy)(void *, const void *, size_t, int);
static int (*g_hipMemset)(void *, int, size_t);
static int (*g_hipStreamCreate)(void **);
static int (*g_hipStreamCreateWithFlags)(void **, unsigned);
static int (*g_hipStreamSynchronize)(void *);
static int (*g_hipStreamDestroy)(void *);
static int (*g_hipEventCreateWithFlags)(void **, unsigned);
static int (*g_hipEventRecord)(void *, void *);
static int (*g_hipStreamWaitEvent)(void *, void *, unsigned);
static int (*g_hipEventDestroy)(void *);
/* Optional HIP graph APIs. Missing symbols keep ordinary synchronous execution. */
static int (*g_hipStreamBeginCapture)(void *, int);
static int (*g_hipStreamEndCapture)(void *, void **);
static int (*g_hipStreamIsCapturing)(void *, int *);
static int (*g_hipGraphInstantiate)(void **, void *, void **, char *, size_t);
static int (*g_hipGraphLaunch)(void *, void *);
static int (*g_hipGraphExecDestroy)(void *);
static int (*g_hipGraphDestroy)(void *);
static pthread_mutex_t g_hip_bind_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct RealStream {
    void *prog;
    void *stream;
    void *ready_event;
    int graph_compatible;
    pthread_mutex_t lock;
    struct RealStream *next;
} RealStream;

static RealStream *g_streams;
static pthread_mutex_t g_streams_lock = PTHREAD_MUTEX_INITIALIZER;

#ifndef HIP_MEMCPY_HOST_TO_DEVICE
#define HIP_MEMCPY_HOST_TO_DEVICE 1
#endif
#ifndef HIP_MEMCPY_DEVICE_TO_DEVICE
#define HIP_MEMCPY_DEVICE_TO_DEVICE 3
#endif

static int bind_hip_unlocked(void)
{
    static const char *cands[] = {"libamdhip64.so", "/opt/rocm/lib/libamdhip64.so", NULL};
    if (g_hipMalloc && g_hipFree && g_hipMemcpy)
        return 0;
    const char *env = getenv("HIP_LIB");
    if (env && env[0]) {
        g_hip_h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
    }
    for (int i = 0; !g_hip_h && cands[i]; i++)
        g_hip_h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
    if (!g_hip_h)
        return -1;
    g_hipMalloc = (int (*)(void **, size_t))dlsym(g_hip_h, "hipMalloc");
    g_hipFree = (int (*)(void *))dlsym(g_hip_h, "hipFree");
    g_hipDeviceSynchronize = (int (*)(void))dlsym(g_hip_h, "hipDeviceSynchronize");
    g_hipMemcpy = (int (*)(void *, const void *, size_t, int))dlsym(g_hip_h, "hipMemcpy");
    g_hipMemset = (int (*)(void *, int, size_t))dlsym(g_hip_h, "hipMemset");
    g_hipStreamCreate = (int (*)(void **))dlsym(g_hip_h, "hipStreamCreate");
    g_hipStreamCreateWithFlags =
        (int (*)(void **, unsigned))dlsym(g_hip_h, "hipStreamCreateWithFlags");
    g_hipStreamSynchronize = (int (*)(void *))dlsym(g_hip_h, "hipStreamSynchronize");
    g_hipStreamDestroy = (int (*)(void *))dlsym(g_hip_h, "hipStreamDestroy");
    g_hipEventCreateWithFlags =
        (int (*)(void **, unsigned))dlsym(g_hip_h, "hipEventCreateWithFlags");
    g_hipEventRecord = (int (*)(void *, void *))dlsym(g_hip_h, "hipEventRecord");
    g_hipStreamWaitEvent = (int (*)(void *, void *, unsigned))dlsym(g_hip_h, "hipStreamWaitEvent");
    g_hipEventDestroy = (int (*)(void *))dlsym(g_hip_h, "hipEventDestroy");
    g_hipStreamBeginCapture = (int (*)(void *, int))dlsym(g_hip_h, "hipStreamBeginCapture");
    g_hipStreamEndCapture = (int (*)(void *, void **))dlsym(g_hip_h, "hipStreamEndCapture");
    g_hipStreamIsCapturing = (int (*)(void *, int *))dlsym(g_hip_h, "hipStreamIsCapturing");
    g_hipGraphInstantiate =
        (int (*)(void **, void *, void **, char *, size_t))dlsym(g_hip_h, "hipGraphInstantiate");
    g_hipGraphLaunch = (int (*)(void *, void *))dlsym(g_hip_h, "hipGraphLaunch");
    g_hipGraphExecDestroy = (int (*)(void *))dlsym(g_hip_h, "hipGraphExecDestroy");
    g_hipGraphDestroy = (int (*)(void *))dlsym(g_hip_h, "hipGraphDestroy");
    if (!g_hipMalloc || !g_hipFree || !g_hipMemcpy)
        return -1;
    return 0;
}

static int bind_hip(void)
{
    pthread_mutex_lock(&g_hip_bind_lock);
    int rc = bind_hip_unlocked();
    pthread_mutex_unlock(&g_hip_bind_lock);
    return rc;
}

/* Ubuntu CI and local ROCm dev shells use different clang-format versions. */
// clang-format off
#define SYM(field, name) {name, offsetof(MgxRaw, field)}
// clang-format on
static const struct {
    const char *name;
    size_t off;
} k_symtab[] = {
    SYM(onnx_options_create, "migraphx_onnx_options_create"),
    SYM(onnx_options_destroy, "migraphx_onnx_options_destroy"),
    SYM(onnx_options_set_default_dim_value, "migraphx_onnx_options_set_default_dim_value"),
    SYM(onnx_options_set_input_parameter_shape, "migraphx_onnx_options_set_input_parameter_shape"),
    SYM(parse_onnx, "migraphx_parse_onnx"),
    SYM(quantize_fp16, "migraphx_quantize_fp16"),
    SYM(quantize_int8, "migraphx_quantize_int8"),
    SYM(quantize_int8_options_create, "migraphx_quantize_int8_options_create"),
    SYM(quantize_int8_options_destroy, "migraphx_quantize_int8_options_destroy"),
    SYM(quantize_int8_options_add_op_name, "migraphx_quantize_int8_options_add_op_name"),
    SYM(quantize_int8_options_add_calibration_data,
        "migraphx_quantize_int8_options_add_calibration_data"),
    SYM(compile_options_create, "migraphx_compile_options_create"),
    SYM(compile_options_destroy, "migraphx_compile_options_destroy"),
    SYM(compile_options_set_offload_copy, "migraphx_compile_options_set_offload_copy"),
    SYM(compile_options_set_compile_mode, "migraphx_compile_options_set_compile_mode"),
    SYM(target_create, "migraphx_target_create"),
    SYM(target_destroy, "migraphx_target_destroy"),
    SYM(program_compile, "migraphx_program_compile"),
    SYM(program_destroy, "migraphx_program_destroy"),
    SYM(file_options_create, "migraphx_file_options_create"),
    SYM(file_options_destroy, "migraphx_file_options_destroy"),
    SYM(save, "migraphx_save"),
    SYM(load, "migraphx_load"),
    SYM(program_get_parameter_shapes, "migraphx_program_get_parameter_shapes"),
    SYM(program_parameter_shapes_destroy, "migraphx_program_parameter_shapes_destroy"),
    SYM(program_parameter_shapes_size, "migraphx_program_parameter_shapes_size"),
    SYM(program_parameter_shapes_names, "migraphx_program_parameter_shapes_names"),
    SYM(program_parameter_shapes_get, "migraphx_program_parameter_shapes_get"),
    SYM(shape_create, "migraphx_shape_create"),
    SYM(shape_destroy, "migraphx_shape_destroy"),
    SYM(shape_bytes, "migraphx_shape_bytes"),
    SYM(shape_type, "migraphx_shape_type"),
    SYM(shape_lengths, "migraphx_shape_lengths"),
    SYM(argument_create, "migraphx_argument_create"),
    SYM(argument_destroy, "migraphx_argument_destroy"),
    SYM(argument_buffer, "migraphx_argument_buffer"),
    SYM(argument_shape, "migraphx_argument_shape"),
    SYM(program_parameters_create, "migraphx_program_parameters_create"),
    SYM(program_parameters_destroy, "migraphx_program_parameters_destroy"),
    SYM(program_parameters_add, "migraphx_program_parameters_add"),
    SYM(program_run, "migraphx_program_run"),
    SYM(program_run_async, "migraphx_program_run_async"),
    SYM(arguments_destroy, "migraphx_arguments_destroy"),
    SYM(arguments_size, "migraphx_arguments_size"),
    SYM(arguments_get, "migraphx_arguments_get"),
};
#undef SYM

const char *const *mgx_required_symbols(size_t *n)
{
    static const char *names[sizeof k_symtab / sizeof k_symtab[0]];
    static int once;
    if (!once) {
        for (size_t i = 0; i < sizeof k_symtab / sizeof k_symtab[0]; i++)
            names[i] = k_symtab[i].name;
        once = 1;
    }
    if (n)
        *n = sizeof k_symtab / sizeof k_symtab[0];
    return names;
}

static void set_raw_err(const char *msg)
{
    snprintf(g_raw_err, sizeof g_raw_err, "%s", msg ? msg : "");
}

static void *load_mgx(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

static pthread_mutex_t g_raw_bind_lock = PTHREAD_MUTEX_INITIALIZER;

static int bind_raw_unlocked(void)
{
    if (g_raw.parse_onnx || g_mgx_h)
        return g_raw.parse_onnx ? 0 : -1;
    void *h = load_mgx();
    if (!h) {
        set_raw_err("libmigraphx_c.so not found");
        return -1;
    }
    g_mgx_h = h;
    for (size_t i = 0; i < sizeof k_symtab / sizeof k_symtab[0]; i++) {
        void **slot = (void **)((char *)&g_raw + k_symtab[i].off);
        *slot = dlsym(h, k_symtab[i].name);
        if (!*slot) {
            /* ROCm 7.2.4 libmigraphx_c has no compile_mode setter; develop
             * migraphx.h does. Optional: real_compile already NULL-checks. */
            if (strcmp(k_symtab[i].name, "migraphx_compile_options_set_compile_mode") == 0 ||
                strcmp(k_symtab[i].name, "migraphx_onnx_options_set_input_parameter_shape") == 0 ||
                strcmp(k_symtab[i].name, "migraphx_shape_create") == 0 ||
                strcmp(k_symtab[i].name, "migraphx_shape_destroy") == 0 ||
                strcmp(k_symtab[i].name, "migraphx_program_run_async") == 0 ||
                strstr(k_symtab[i].name, "quantize_int8") != NULL)
                continue;
            snprintf(g_raw_err, sizeof g_raw_err, "missing %s", k_symtab[i].name);
            memset(&g_raw, 0, sizeof g_raw);
            return -1;
        }
    }
    return 0;
}

static int bind_raw(void)
{
    /* Publish the complete API table before another context can use it. */
    pthread_mutex_lock(&g_raw_bind_lock);
    int status = bind_raw_unlocked();
    pthread_mutex_unlock(&g_raw_bind_lock);
    return status;
}

static int real_parse_onnx(const char *path, int batch, const int64_t *shape, int32_t n_dim,
                           void **out_prog)
{
    if (!g_raw.parse_onnx || !path || !out_prog)
        return -1;
    void *opts = NULL;
    if (g_raw.onnx_options_create(&opts) != 0 || !opts) {
        set_raw_err("onnx_options_create failed");
        return -1;
    }
    if (batch > 0)
        g_raw.onnx_options_set_default_dim_value(opts, (size_t)batch);
    /* Honor provider_program_get's input_shape (nvinfer infer-dims). Without
     * this, default_dim_value=batch collapses YOLO dynamic H/W to 1. */
    if (shape && n_dim > 0 && g_raw.onnx_options_set_input_parameter_shape) {
        size_t dims[8];
        int nd = n_dim > 8 ? 8 : (int)n_dim;
        for (int i = 0; i < nd; i++)
            dims[i] = shape[i] > 0 ? (size_t)shape[i] : 1;
        /* The caller supplies the unpadded input view. Fixed-batch variants
         * must be parsed at their compiled batch, not that view's batch. */
        if (nd >= 4 && batch > 0)
            dims[0] = (size_t)batch;
        /* mainstream change: open parallel-infer graphs use these names. */
        static const char *names[] = {"images",    "input",       "input_rgb", "data", "input_1",
                                      "input_1:0", "image_input", "A",         "B",    NULL};
        for (int i = 0; names[i]; i++)
            (void)g_raw.onnx_options_set_input_parameter_shape(opts, names[i], dims, (size_t)nd);
    }
    void *prog = NULL;
    int st = g_raw.parse_onnx(&prog, path, opts);
    g_raw.onnx_options_destroy(opts);
    if (st != 0 || !prog) {
        set_raw_err("onnx parse failed (unsupported op?)");
        return -1;
    }
    *out_prog = prog;
    return 0;
}

/* migraphx_shape_datatype_t values from the public C header. */
enum {
    MGX_SHAPE_HALF = 3,
    MGX_SHAPE_FLOAT = 4,
    MGX_SHAPE_UINT8 = 6,
    MGX_SHAPE_INT8 = 7,
    MGX_SHAPE_INT32 = 10,
    MGX_SHAPE_INT64 = 11,
};

static int provider_data_type(int mgx_type)
{
    switch (mgx_type) {
        case MGX_SHAPE_HALF:
            return NV_PROV_HALF;
        case MGX_SHAPE_FLOAT:
            return NV_PROV_FLOAT;
        case MGX_SHAPE_UINT8:
            return NV_PROV_UINT8;
        case MGX_SHAPE_INT8:
            return NV_PROV_DATA_INT8;
        case MGX_SHAPE_INT32:
            return NV_PROV_INT32;
        case MGX_SHAPE_INT64:
            return NV_PROV_INT64;
        default:
            return -1;
    }
}

static int g_int8_calib_samples_used;

int provider_int8_calibration_samples_used(void)
{
    return g_int8_calib_samples_used;
}

static void calib_args_release(void **shps, void **args, void **params, int n)
{
    for (int i = 0; i < n; i++) {
        if (params[i] && g_raw.program_parameters_destroy)
            g_raw.program_parameters_destroy(params[i]);
        if (args[i] && g_raw.argument_destroy)
            g_raw.argument_destroy(args[i]);
        if (shps[i] && g_raw.shape_destroy)
            g_raw.shape_destroy(shps[i]);
    }
}

static int real_quantize_int8(void *prog, void *tgt, const NvInt8Calib *calib)
{
    void *i8opts = NULL;
    void *shps[64] = {0};
    void *args[64] = {0};
    void *params[64] = {0};
    int nkeep = 0;
    int st;
    if (!g_raw.quantize_int8 || !g_raw.quantize_int8_options_create) {
        set_raw_err("quantize_int8 not available");
        return -1;
    }
    if (g_raw.quantize_int8_options_create(&i8opts) != 0 || !i8opts) {
        set_raw_err("quantize_int8_options_create failed");
        return -1;
    }
    /* Op names make INT8 an explicit request. A corpus, when present, is
     * representative FP32 data — not a TensorRT calibration cache. */
    if (g_raw.quantize_int8_options_add_op_name) {
        (void)g_raw.quantize_int8_options_add_op_name(i8opts, "convolution");
        (void)g_raw.quantize_int8_options_add_op_name(i8opts, "dot");
    }
    if (calib) {
        if (!g_raw.quantize_int8_options_add_calibration_data || !g_raw.shape_create ||
            !g_raw.argument_create || !g_raw.program_parameters_create ||
            !g_raw.program_parameters_add) {
            set_raw_err("INT8 calibration API missing");
            if (g_raw.quantize_int8_options_destroy)
                g_raw.quantize_int8_options_destroy(i8opts);
            return -1;
        }
        if (calib->nsamples <= 0 || calib->nsamples > 64 || !calib->data || !calib->name[0] ||
            calib->ndim <= 0 || calib->numel == 0) {
            set_raw_err("INT8 calibration corpus is empty");
            if (g_raw.quantize_int8_options_destroy)
                g_raw.quantize_int8_options_destroy(i8opts);
            return -1;
        }
        size_t dims[NV_INT8_CALIB_MAX_DIM];
        for (int d = 0; d < calib->ndim; d++)
            dims[d] = (size_t)calib->shape[d];
        for (int s = 0; s < calib->nsamples; s++) {
            void *shp = NULL, *arg = NULL, *par = NULL;
            float *sample = calib->data + (size_t)s * calib->numel;
            if (g_raw.shape_create(&shp, MGX_SHAPE_FLOAT, dims, (size_t)calib->ndim) != 0 || !shp) {
                set_raw_err("calibration shape_create failed");
                calib_args_release(shps, args, params, nkeep);
                if (g_raw.quantize_int8_options_destroy)
                    g_raw.quantize_int8_options_destroy(i8opts);
                return -1;
            }
            if (g_raw.argument_create(&arg, shp, sample) != 0 || !arg) {
                set_raw_err("calibration argument_create failed");
                shps[nkeep] = shp;
                calib_args_release(shps, args, params, nkeep + 1);
                if (g_raw.quantize_int8_options_destroy)
                    g_raw.quantize_int8_options_destroy(i8opts);
                return -1;
            }
            if (g_raw.program_parameters_create(&par) != 0 || !par ||
                g_raw.program_parameters_add(par, calib->name, arg) != 0) {
                set_raw_err("calibration parameters_add failed (input name mismatch?)");
                shps[nkeep] = shp;
                args[nkeep] = arg;
                params[nkeep] = par;
                calib_args_release(shps, args, params, nkeep + 1);
                if (g_raw.quantize_int8_options_destroy)
                    g_raw.quantize_int8_options_destroy(i8opts);
                return -1;
            }
            if (g_raw.quantize_int8_options_add_calibration_data(i8opts, par) != 0) {
                set_raw_err("add_calibration_data failed");
                shps[nkeep] = shp;
                args[nkeep] = arg;
                params[nkeep] = par;
                calib_args_release(shps, args, params, nkeep + 1);
                if (g_raw.quantize_int8_options_destroy)
                    g_raw.quantize_int8_options_destroy(i8opts);
                return -1;
            }
            shps[nkeep] = shp;
            args[nkeep] = arg;
            params[nkeep] = par;
            nkeep++;
        }
    }
    st = g_raw.quantize_int8(prog, tgt, i8opts);
    calib_args_release(shps, args, params, nkeep);
    if (g_raw.quantize_int8_options_destroy)
        g_raw.quantize_int8_options_destroy(i8opts);
    if (st != 0) {
        set_raw_err(calib ? "calibrated quantize_int8 failed" : "quantize_int8 failed");
        return -1;
    }
    if (calib)
        g_int8_calib_samples_used = calib->nsamples;
    return 0;
}

static int g_compile_target;

const char *provider_compile_target(void)
{
    int target = __atomic_load_n(&g_compile_target, __ATOMIC_RELAXED);
    return target == 1 ? "gpu" : target == 2 ? "ref" : "";
}

static int real_compile_with(void *prog, ProviderPrecision precision, int offload_copy,
                             const NvInt8Calib *calib)
{
    if (!g_raw.program_compile || !prog)
        return -1;
    if (precision == NV_PROV_FP16) {
        if (!g_raw.quantize_fp16 || g_raw.quantize_fp16(prog) != 0) {
            set_raw_err("quantize_fp16 failed");
            return -1;
        }
    }
    void *copts = NULL, *tgt = NULL;
    if (g_raw.compile_options_create(&copts) != 0 || !copts) {
        set_raw_err("compile_options_create failed");
        return -1;
    }
    g_raw.compile_options_set_offload_copy(copts, offload_copy ? true : false);
    if (g_raw.compile_options_set_compile_mode)
        g_raw.compile_options_set_compile_mode(copts, (int8_t)50); /* balanced */
    int used_ref = 0;
    int st = g_raw.target_create(&tgt, "gpu");
    if (st != 0) {
        if (tgt)
            g_raw.target_destroy(tgt);
        tgt = NULL;
        st = g_raw.target_create(&tgt, "ref");
        used_ref = 1;
    }
    if (st != 0 || !tgt) {
        set_raw_err("target_create failed");
        g_raw.compile_options_destroy(copts);
        if (tgt)
            g_raw.target_destroy(tgt);
        return -1;
    }
    if (precision == NV_PROV_INT8 && real_quantize_int8(prog, tgt, calib) != 0) {
        g_raw.compile_options_destroy(copts);
        g_raw.target_destroy(tgt);
        return -1;
    }
    st = g_raw.program_compile(prog, tgt, copts);
    if (st != 0 && access("/dev/kfd", F_OK) == 0 && !getenv("MAINSTREAM_MIGRAPHX_ALLOW_REF")) {
        g_raw.target_destroy(tgt);
        g_raw.compile_options_destroy(copts);
        __atomic_store_n(&g_compile_target, 0, __ATOMIC_RELAXED);
        set_raw_err("MIGraphX GPU compile failed");
        return -1;
    }
    if (st != 0) {
        g_raw.target_destroy(tgt);
        tgt = NULL;
        st = g_raw.target_create(&tgt, "ref");
        used_ref = 1;
        if (st == 0 && tgt) {
            /* INT8 already applied on the gpu target if requested. */
            st = g_raw.program_compile(prog, tgt, copts);
        }
    }
    g_raw.compile_options_destroy(copts);
    if (tgt)
        g_raw.target_destroy(tgt);
    if (st != 0) {
        __atomic_store_n(&g_compile_target, 0, __ATOMIC_RELAXED);
        set_raw_err(precision == NV_PROV_INT8
                        ? (calib ? "calibrated INT8 compile failed" : "INT8 compile failed")
                        : "compile failed");
        return -1;
    }
    __atomic_store_n(&g_compile_target, used_ref ? 2 : 1, __ATOMIC_RELAXED);
    return 0;
}

static int real_compile(void *prog, ProviderPrecision precision, int offload_copy)
{
    return real_compile_with(prog, precision, offload_copy, NULL);
}

static int real_compile_calibrated(void *prog, ProviderPrecision precision, int offload_copy,
                                   const NvInt8Calib *calib)
{
    if (!calib) {
        set_raw_err("INT8 calibration corpus missing");
        return -1;
    }
    return real_compile_with(prog, precision, offload_copy, calib);
}

static int real_save(void *prog, const char *path)
{
    if (!g_raw.save || !prog || !path)
        return -1;
    void *fopts = NULL;
    if (g_raw.file_options_create(&fopts) != 0 || !fopts)
        return -1;
    int st = g_raw.save(prog, path, fopts);
    g_raw.file_options_destroy(fopts);
    if (st != 0) {
        set_raw_err("save failed");
        return -1;
    }
    return 0;
}

static int real_load(const char *path, void **out_prog)
{
    if (!g_raw.load || !path || !out_prog)
        return -1;
    void *fopts = NULL;
    if (g_raw.file_options_create(&fopts) != 0 || !fopts)
        return -1;
    void *prog = NULL;
    int st = g_raw.load(&prog, path, fopts);
    g_raw.file_options_destroy(fopts);
    if (st != 0 || !prog)
        return -1;
    *out_prog = prog;
    return 0;
}

static RealStream *real_stream_acquire(void *prog, int capture_requested)
{
    pthread_mutex_lock(&g_streams_lock);
    for (RealStream *s = g_streams; s; s = s->next) {
        if (s->prog == prog) {
            pthread_mutex_unlock(&g_streams_lock);
            return s;
        }
    }
    RealStream *s = calloc(1, sizeof *s);
    if (!s) {
        pthread_mutex_unlock(&g_streams_lock);
        return NULL;
    }
    s->prog = prog;
    if (pthread_mutex_init(&s->lock, NULL) != 0) {
        free(s);
        pthread_mutex_unlock(&g_streams_lock);
        return NULL;
    }
    int can_capture = capture_requested && g_hipStreamCreateWithFlags && g_hipStreamSynchronize &&
                      g_hipStreamDestroy && g_hipEventCreateWithFlags && g_hipEventRecord &&
                      g_hipStreamWaitEvent && g_hipEventDestroy && g_hipStreamBeginCapture &&
                      g_hipStreamEndCapture && g_hipStreamIsCapturing && g_hipGraphInstantiate &&
                      g_hipGraphLaunch && g_hipGraphExecDestroy && g_hipGraphDestroy;
    /* A capturing stream must not participate in legacy default-stream
     * dependencies from another context's preprocessing or metadata copies.
     * The caller completes input production before this synchronous run. */
    int status = can_capture ? g_hipStreamCreateWithFlags(&s->stream, 1u) /* hipStreamNonBlocking */
                 : g_hipStreamCreate ? g_hipStreamCreate(&s->stream)
                                     : -1;
    s->graph_compatible = can_capture;
    if (can_capture && (status != 0 || !s->stream)) {
        if (s->stream)
            (void)g_hipStreamDestroy(s->stream);
        s->stream = NULL;
        s->graph_compatible = 0;
        status = g_hipStreamCreate ? g_hipStreamCreate(&s->stream) : -1;
    }
    if (status == 0 && s->stream && s->graph_compatible &&
        (g_hipEventCreateWithFlags(&s->ready_event, 2u) != 0 || !s->ready_event)) {
        /* Optional graph setup can fall back before any model commands run. */
        if (s->ready_event)
            (void)g_hipEventDestroy(s->ready_event);
        s->ready_event = NULL;
        (void)g_hipStreamDestroy(s->stream);
        s->stream = NULL;
        s->graph_compatible = 0;
        status = g_hipStreamCreate ? g_hipStreamCreate(&s->stream) : -1;
    }
    if (status != 0 || !s->stream) {
        if (s->stream && g_hipStreamDestroy)
            (void)g_hipStreamDestroy(s->stream);
        pthread_mutex_destroy(&s->lock);
        free(s);
        pthread_mutex_unlock(&g_streams_lock);
        return NULL;
    }
    s->next = g_streams;
    g_streams = s;
    pthread_mutex_unlock(&g_streams_lock);
    return s;
}

static void real_stream_release(void *prog)
{
    pthread_mutex_lock(&g_streams_lock);
    RealStream **pp = &g_streams;
    while (*pp && (*pp)->prog != prog)
        pp = &(*pp)->next;
    RealStream *s = *pp;
    if (s)
        *pp = s->next;
    pthread_mutex_unlock(&g_streams_lock);
    if (!s)
        return;
    pthread_mutex_lock(&s->lock);
    /* Include consumer copies queued on the default stream after the last
     * provider return before releasing borrowed program output storage. */
    if (s->ready_event && g_hipEventRecord(s->ready_event, NULL) == 0)
        (void)g_hipStreamWaitEvent(s->stream, s->ready_event, 0);
    if (s->stream && g_hipStreamSynchronize)
        (void)g_hipStreamSynchronize(s->stream);
    if (s->ready_event && g_hipEventDestroy)
        (void)g_hipEventDestroy(s->ready_event);
    if (s->stream && g_hipStreamDestroy)
        (void)g_hipStreamDestroy(s->stream);
    pthread_mutex_unlock(&s->lock);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

int mgx_program_run_sync(void **out, void *prog, void *params, void *stream, const MgxAsyncApi *api)
{
    if (!out || !prog || !params || !stream || !api || !api->run_async || !api->synchronize)
        return -1;
    *out = NULL;
    int st = api->run_async(out, prog, params, stream, "ihipStream_t");
    if (st != 0 || !*out)
        return st != 0 ? st : -1;
    return api->synchronize(stream);
}

static void real_bindings_release(void *prog);

static void real_destroy(void *prog)
{
    real_stream_release(prog);
    real_bindings_release(prog);
    if (prog && g_raw.program_destroy)
        g_raw.program_destroy(prog);
}

/* Each raw program belongs to one provider context. Its run mutex protects
 * these reusable bindings; the registry lock protects lookup and destruction. */
typedef struct RealBindings {
    void *prog, *parameter_shapes, *params;
    size_t count;
    const char *names[16];
    const void *shapes[16];
    const size_t *dims[16];
    size_t ranks[16], bytes[16];
    void *args[16], *pointers[16], *storage[16];
    void *graph, *graph_exec, *graph_outputs, *graph_stream;
    unsigned graph_warm_runs;
    unsigned long long graph_attempts, graph_replays, ordinary_runs, graph_fallbacks;
    int graph_enabled, graph_capture_allowed, graph_disabled, graph_needs_drain;
    struct RealBindings *next;
} RealBindings;

static RealBindings *g_bindings;
static pthread_mutex_t g_bindings_lock = PTHREAD_MUTEX_INITIALIZER;

/* A graph borrows the program's parameter storage. Previous output views have
 * already expired before any binding update reaches this private state. */
static void real_graph_clear(RealBindings *b)
{
    if (b->graph_exec)
        (void)g_hipGraphExecDestroy(b->graph_exec);
    if (b->graph)
        (void)g_hipGraphDestroy(b->graph);
    if (b->graph_outputs)
        g_raw.arguments_destroy(b->graph_outputs);
    b->graph_exec = b->graph = b->graph_outputs = NULL;
    b->graph_warm_runs = 0;
}

static int real_graph_ensure_idle(RealBindings *b)
{
    if (!b->graph_needs_drain)
        return 0;
    if (!b->graph_stream || !g_hipStreamSynchronize ||
        g_hipStreamSynchronize(b->graph_stream) != 0) {
        set_raw_err("program stream is not ready after execution failure");
        return -1;
    }
    b->graph_needs_drain = 0;
    b->graph_disabled = 1;
    real_graph_clear(b);
    return 0;
}

static void real_bindings_free(RealBindings *b)
{
    if (!b)
        return;
    const char *timing = getenv("MAINSTREAM_NVINFER_TIMING");
    if (b->graph_enabled && timing && strcmp(timing, "1") == 0)
        fprintf(stderr,
                "mainstream-migraphx-graph: captures=%llu replays=%llu ordinary=%llu "
                "fallbacks=%llu disabled=%d\n",
                b->graph_attempts, b->graph_replays, b->ordinary_runs, b->graph_fallbacks,
                b->graph_disabled);
    real_graph_clear(b);
    if (b->params)
        g_raw.program_parameters_destroy(b->params);
    for (size_t i = 0; i < 16; i++) {
        if (b->args[i])
            g_raw.argument_destroy(b->args[i]);
        if (b->storage[i] && g_hipFree)
            (void)g_hipFree(b->storage[i]);
    }
    if (b->parameter_shapes)
        g_raw.program_parameter_shapes_destroy(b->parameter_shapes);
    free(b);
}

static RealBindings *real_bindings_acquire(void *prog)
{
    pthread_mutex_lock(&g_bindings_lock);
    for (RealBindings *b = g_bindings; b; b = b->next) {
        if (b->prog == prog) {
            pthread_mutex_unlock(&g_bindings_lock);
            return b;
        }
    }
    RealBindings *b = calloc(1, sizeof *b);
    if (!b)
        goto fail;
    b->prog = prog;
    const char *graph_control = getenv("MAINSTREAM_MIGRAPHX_GRAPH");
    b->graph_enabled = graph_control && strcmp(graph_control, "1") == 0;
    if (g_raw.program_get_parameter_shapes(&b->parameter_shapes, prog) != 0 ||
        !b->parameter_shapes ||
        g_raw.program_parameter_shapes_size(&b->count, b->parameter_shapes) != 0 || b->count == 0 ||
        b->count > 16 || g_raw.program_parameter_shapes_names(b->names, b->parameter_shapes) != 0 ||
        g_raw.program_parameters_create(&b->params) != 0 || !b->params)
        goto fail;
    for (size_t i = 0; i < b->count; i++) {
        if (!b->names[i] ||
            g_raw.program_parameter_shapes_get(&b->shapes[i], b->parameter_shapes, b->names[i]) !=
                0 ||
            !b->shapes[i] || g_raw.shape_lengths(&b->dims[i], &b->ranks[i], b->shapes[i]) != 0 ||
            !b->dims[i] || g_raw.shape_bytes(&b->bytes[i], b->shapes[i]) != 0 || !b->bytes[i])
            goto fail;
    }
    b->next = g_bindings;
    g_bindings = b;
    pthread_mutex_unlock(&g_bindings_lock);
    return b;
fail:
    real_bindings_free(b);
    pthread_mutex_unlock(&g_bindings_lock);
    set_raw_err("compiled parameter metadata unavailable");
    return NULL;
}

static void real_bindings_release(void *prog)
{
    pthread_mutex_lock(&g_bindings_lock);
    RealBindings **link = &g_bindings;
    while (*link && (*link)->prog != prog)
        link = &(*link)->next;
    RealBindings *b = *link;
    if (b)
        *link = b->next;
    pthread_mutex_unlock(&g_bindings_lock);
    real_bindings_free(b);
}

typedef struct RealKeep {
    void *args;
    int borrowed_args;
    int64_t shapes[8][8];
    char names[8][64];
} RealKeep;

static void real_run_release(void *keep)
{
    RealKeep *k = keep;
    if (!k)
        return;
    if (k->args && !k->borrowed_args && g_raw.arguments_destroy)
        g_raw.arguments_destroy(k->args);
    free(k);
}

/* ROCm can leave an invalidated stream marked as capturing after EndCapture.
 * Retrying EndCapture can fail or access already released capture state. Retire
 * that stream instead; capture commands never ran and prior runs completed.
 * A stream whose destruction fails is abandoned, never reused or destroyed
 * again: it holds no pending work, and keeping it would make every later
 * completion wait fail on a stream that still reports capturing. */
static int real_capture_ended(RealStream *owner)
{
    int status = -1;
    if (g_hipStreamIsCapturing(owner->stream, &status) == 0 && status == 0)
        return 1;
    (void)g_hipStreamDestroy(owner->stream);
    owner->stream = NULL;
    owner->graph_compatible = 0;
    return g_hipStreamCreate && g_hipStreamCreate(&owner->stream) == 0 && owner->stream;
}

/* Runs under both the context run lock and the program stream lock. Captured
 * output arguments belong to the graph state, not an individual result view. */
static int real_async_run(RealBindings *b, void **outputs, int *borrowed, RealStream *owner)
{
    void *stream = owner->stream;
    *outputs = NULL;
    *borrowed = 0;
    if (!stream &&
        (!g_hipStreamCreate || g_hipStreamCreate(&owner->stream) != 0 || !owner->stream)) {
        set_raw_err("program fallback stream creation failed");
        return -1;
    }
    stream = owner->stream;
    b->graph_stream = stream;
    /* Preserve legacy producer ordering explicitly on the nonblocking stream.
     * The event is recorded after padding/H2D/D2D work on the default stream,
     * before capture begins or a cached graph is launched. */
    if (owner->ready_event && (g_hipEventRecord(owner->ready_event, NULL) != 0 ||
                               g_hipStreamWaitEvent(stream, owner->ready_event, 0) != 0)) {
        b->graph_needs_drain = 1;
        set_raw_err("program input readiness event failed");
        return -1;
    }
    int available = owner->graph_compatible;
    if (b->graph_enabled && b->graph_capture_allowed && !b->graph_disabled && available &&
        !b->graph_exec && b->graph_warm_runs >= MGX_GRAPH_WARM_RUNS) {
        b->graph_attempts++;
        int begin = g_hipStreamBeginCapture(stream, 1); /* hipStreamCaptureModeThreadLocal */
        int capture = -1, end = -1;
        if (begin == 0) {
            capture = g_raw.program_run_async(&b->graph_outputs, b->prog, b->params, stream,
                                              "ihipStream_t");
            end = g_hipStreamEndCapture(stream, &b->graph);
        }
        if (!real_capture_ended(owner)) {
            b->graph_disabled = 1;
            b->graph_needs_drain = owner->stream != NULL;
            b->graph_stream = owner->stream;
            if (!owner->stream)
                real_graph_clear(b);
            set_raw_err("failed to retire invalidated program capture stream");
            return -1;
        }
        if (!owner->graph_compatible) {
            stream = owner->stream;
            b->graph_stream = stream;
            b->graph_disabled = 1;
            if (owner->ready_event && (g_hipEventRecord(owner->ready_event, NULL) != 0 ||
                                       g_hipStreamWaitEvent(stream, owner->ready_event, 0) != 0)) {
                b->graph_needs_drain = 1;
                set_raw_err("program fallback input readiness event failed");
                return -1;
            }
        }
        if (!owner->graph_compatible || begin != 0 || capture != 0 || end != 0 || !b->graph ||
            !b->graph_outputs ||
            g_hipGraphInstantiate(&b->graph_exec, b->graph, NULL, NULL, 0) != 0 || !b->graph_exec) {
            /* Capture never executed its commands. Discard its views/resources
             * and complete this invocation through the ordinary path. */
            real_graph_clear(b);
            b->graph_disabled = 1;
            b->graph_fallbacks++;
        }
    }
    if (b->graph_exec) {
        int launch = g_hipGraphLaunch(b->graph_exec, stream);
        int sync = g_hipStreamSynchronize(stream);
        if (launch != 0 || sync != 0) {
            b->graph_disabled = 1;
            if (sync != 0)
                b->graph_needs_drain = 1;
            else
                real_graph_clear(b);
            set_raw_err(launch ? "program graph launch failed" : "program graph wait failed");
            return -1;
        }
        *outputs = b->graph_outputs;
        *borrowed = 1;
        b->graph_replays++;
        return 0;
    }
    MgxAsyncApi api = {.run_async = g_raw.program_run_async, .synchronize = g_hipStreamSynchronize};
    int status = mgx_program_run_sync(outputs, b->prog, b->params, stream, &api);
    if (status == 0)
        b->ordinary_runs++;
    if (status != 0) {
        /* Without the graph switch a failed run keeps the plain retry: the
         * next run goes straight to execution, with no drain before it. */
        if (b->graph_enabled)
            b->graph_needs_drain = 1;
    }
    else if (b->graph_enabled && b->graph_capture_allowed && !b->graph_disabled && available)
        b->graph_warm_runs++;
    return status;
}

static int real_run(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
                    int32_t *n_out, int32_t out_cap, void **keep)
{
    if (keep)
        *keep = NULL;
    if (!g_raw.program_run || !prog || !in || n_in <= 0 || !out || !n_out || out_cap < 1)
        return -1;
    set_raw_err("");
    RealKeep *k = calloc(1, sizeof *k);
    if (!k)
        return -1;

    RealBindings *bindings = real_bindings_acquire(prog);
    if (!bindings) {
        /* real_bindings_acquire recorded the reason. */
        free(k);
        return -1;
    }
    if (bindings->count < (size_t)n_in) {
        snprintf(g_raw_err, sizeof g_raw_err, "n_inputs=%d npar=%zu", n_in, bindings->count);
        free(k);
        return -1;
    }
    if (real_graph_ensure_idle(bindings) != 0) {
        free(k);
        return -1;
    }
    size_t npar = bindings->count;
    int any_dev = 0;
    for (int j = 0; j < n_in; j++)
        any_dev |= in[j].device != 0;
    int counts_equal = (int32_t)npar == n_in;
    if ((!counts_equal || any_dev) && bind_hip() != 0) {
        set_raw_err("HIP unavailable for device parameters");
        free(k);
        return -1;
    }
    /* Program-owned input staging exists only to keep captured addresses
     * stable. It is paid only while replay is possible: the switch is on, no
     * failure disabled it, the program stream can capture, and capture is
     * admitted now or a graph is already captured. */
    int stage_inputs = 0;
    if (bindings->graph_enabled && !bindings->graph_disabled &&
        (bindings->graph_capture_allowed || bindings->graph_exec) && any_dev &&
        g_raw.program_run_async) {
        RealStream *graph_stream = real_stream_acquire(prog, 1);
        if (graph_stream) {
            pthread_mutex_lock(&graph_stream->lock);
            stage_inputs = graph_stream->graph_compatible;
            pthread_mutex_unlock(&graph_stream->lock);
        }
    }
    int n_bound = 0;
    char bound[8] = {0};
    for (size_t i = 0; i < npar; i++) {
        const ProviderTensor *t = NULL;
        int which = -1;
        for (int j = 0; j < n_in; j++) {
            if (in[j].name && strcmp(in[j].name, bindings->names[i]) == 0) {
                t = &in[j];
                which = j;
                break;
            }
        }
        if (!t && counts_equal) {
            t = &in[i];
            which = (int)i;
        }
        void *buf = NULL;
        if (t && t->ptr) {
            if (bindings->ranks[i] != (size_t)t->shape_len ||
                bindings->bytes[i] != contig_bytes(t)) {
                set_raw_err("input shape or float32 size differs from compiled program");
                goto bind_fail;
            }
            for (size_t d = 0; d < bindings->ranks[i]; d++) {
                if (bindings->dims[i][d] != (size_t)t->shape[d]) {
                    set_raw_err("input shape differs from compiled program");
                    goto bind_fail;
                }
            }
            buf = (void *)(uintptr_t)t->ptr;
            if (stage_inputs && t->device) {
                /* Capture only program-owned addresses. Full and padded
                 * caller inputs may alternate after startup is sealed. A
                 * bounded D2D copy keeps replay valid without late capture. */
                if (!bindings->storage[i] &&
                    (!g_hipMalloc || g_hipMalloc(&bindings->storage[i], bindings->bytes[i]) != 0 ||
                     !bindings->storage[i])) {
                    set_raw_err("graph input capacity allocation failed");
                    goto bind_fail;
                }
                if (g_hipMemcpy(bindings->storage[i], t->ptr, bindings->bytes[i],
                                HIP_MEMCPY_DEVICE_TO_DEVICE) != 0) {
                    set_raw_err("graph input staging copy failed");
                    goto bind_fail;
                }
                buf = bindings->storage[i];
            }
            if (!bound[which]) {
                bound[which] = 1;
                n_bound++;
            }
        }
        else {
            if (!bindings->storage[i]) {
                void *storage = NULL;
                if (!g_hipMalloc || g_hipMalloc(&storage, bindings->bytes[i]) != 0 || !storage) {
                    set_raw_err("device parameter capacity allocation failed");
                    goto bind_fail;
                }
                bindings->storage[i] = storage;
            }
            buf = bindings->storage[i];
        }
        if (bindings->pointers[i] != buf || !bindings->args[i]) {
            /* Kernel parameters captured by an older graph must never refer to
             * a previous caller input address after a binding update. */
            real_graph_clear(bindings);
            void *arg = NULL;
            if (g_raw.argument_create(&arg, bindings->shapes[i], buf) != 0 || !arg ||
                g_raw.program_parameters_add(bindings->params, bindings->names[i], arg) != 0) {
                if (arg)
                    g_raw.argument_destroy(arg);
                set_raw_err("argument binding update failed");
                goto bind_fail;
            }
            if (bindings->args[i])
                g_raw.argument_destroy(bindings->args[i]);
            bindings->args[i] = arg;
            if (bindings->graph_enabled && bindings->storage[i] && buf != bindings->storage[i] &&
                bindings->pointers[i] == bindings->storage[i]) {
                /* Staging that replay no longer needs is not retained: the
                 * parameter now refers to the caller input again, no graph
                 * holds the old address, and earlier runs have completed. */
                if (g_hipFree)
                    (void)g_hipFree(bindings->storage[i]);
                bindings->storage[i] = NULL;
            }
            bindings->pointers[i] = buf;
        }
    }
    if (n_bound != n_in) {
        set_raw_err("input names do not match compiled parameters");
        goto bind_fail;
    }
    void *params = bindings->params;
    void *outs = NULL;
    int async_used = g_raw.program_run_async != NULL && any_dev;
    int st = -1;
    if (async_used && bind_hip() == 0) {
        RealStream *stream = real_stream_acquire(prog, bindings->graph_enabled);
        if (stream) {
            pthread_mutex_lock(&stream->lock);
            st = real_async_run(bindings, &outs, &k->borrowed_args, stream);
            pthread_mutex_unlock(&stream->lock);
        }
    }
    else if (!async_used) {
        st = g_raw.program_run(&outs, prog, params);
    }
    k->args = outs;
    if (st != 0 || !outs) {
        if (!g_raw_err[0])
            set_raw_err(async_used ? "program_run_async or stream synchronization failed"
                                   : "program_run failed");
        real_run_release(k);
        return -1;
    }
    /* Legacy execution still needs checked completion before output staging. */
    if (!async_used && any_dev && g_hipDeviceSynchronize) {
        int sync_status = g_hipDeviceSynchronize();
        if (sync_status != 0) {
            set_raw_err("device synchronization failed after program_run");
            real_run_release(k);
            return -1;
        }
    }
    size_t nout = 0;
    int out_dev = 0;
    for (int j = 0; j < n_in; j++)
        if (in[j].device)
            out_dev = 1;
    g_raw.arguments_size(&nout, outs);
    if (nout > (size_t)out_cap)
        nout = (size_t)out_cap;
    if (nout > 8)
        nout = 8;
    int type_fail = 0;
    for (size_t i = 0; i < nout; i++) {
        const void *oarg = NULL;
        g_raw.arguments_get(&oarg, outs, i);
        char *buf = NULL;
        if (oarg)
            g_raw.argument_buffer(&buf, oarg);
        const void *osh = NULL;
        if (oarg)
            g_raw.argument_shape(&osh, oarg);
        const size_t *lens = NULL;
        size_t nd = 0;
        if (osh)
            g_raw.shape_lengths(&lens, &nd, osh);
        if (nd > 8)
            nd = 8;
        for (size_t d = 0; d < nd; d++)
            k->shapes[i][d] = lens ? (int64_t)lens[d] : 0;
        if (i == 0)
            snprintf(k->names[i], sizeof k->names[i], "output");
        else
            snprintf(k->names[i], sizeof k->names[i], "output%zu", i);
        /* ProviderDataType has no negative member, so its enum type may be
         * unsigned: test the mapped value before storing it. */
        int mgx_type = -1, data_type = -1;
        if (!osh || g_raw.shape_type(&mgx_type, osh) != 0 ||
            (data_type = provider_data_type(mgx_type)) < 0)
            type_fail = 1;
        else
            out[i].data_type = (ProviderDataType)data_type;
        out[i].name = k->names[i];
        out[i].ptr = buf;
        out[i].shape = k->shapes[i];
        out[i].shape_len = (int32_t)nd;
        out[i].strides = NULL;
        /* offload_copy=0 leaves outputs in device memory (same as inputs). */
        out[i].device = out_dev;
    }
    if (type_fail) {
        set_raw_err("unsupported output tensor data type");
        real_run_release(k);
        return -1;
    }
    *n_out = (int32_t)nout;
    if (keep)
        *keep = k;
    else
        real_run_release(k);
    return 0;
bind_fail:
    real_run_release(k);
    return -1;
}

static const char *real_last_error(void)
{
    return g_raw_err;
}

static const MgxApi g_real_api = {
    .parse_onnx = real_parse_onnx,
    .compile = real_compile,
    .compile_calibrated = real_compile_calibrated,
    .save = real_save,
    .load = real_load,
    .destroy = real_destroy,
    .run = real_run,
    .run_release = real_run_release,
    .last_error = real_last_error,
};
static const MgxApi *g_api = &g_real_api;

void mgx_set_api(const MgxApi *a)
{
    g_api = a ? a : &g_real_api;
}

/* ---- context / program cache -------------------------------------------- */
typedef struct Prog {
    char key[256];
    void *prog;
    int batch;
    int offload_copy;
    int32_t shape_len;
    int64_t shape[8];
    struct Prog *device_variant;
    void *host_pad[8], *stage[8];
    size_t host_pad_capacity[8], stage_capacity[8];
    char output_names[8][64];
    uint32_t output_names_valid;
    struct Prog *next;
} Prog;

typedef struct OutHold {
    ProviderTensor views[8];
    int64_t shapes[8][8];
    int64_t strides[8][8];
    char names[8][64];
    void *keep;
    int n;
} OutHold;

struct ProviderCtx {
    ProviderConfig cfg;
    char model_path[512];
    char cache_dir[512];
    char last_err[256];
    Prog *programs;
    OutHold out;
    NvInt8Calib calib;
    int has_calib;
    int graph_capture_state; /* 0 unadmitted, 1 quiescent startup, 2 permanently sealed */
    pthread_mutex_t lock;
    pthread_mutex_t run_lock;
};

static void set_err(ProviderCtx *c, const char *msg)
{
    if (c)
        snprintf(c->last_err, sizeof c->last_err, "%s", msg ? msg : "");
}

static void set_err_api(ProviderCtx *c, const char *fallback)
{
    const char *d = (g_api->last_error) ? g_api->last_error() : NULL;
    set_err(c, (d && d[0]) ? d : fallback);
}

static int file_digest(const char *path, unsigned long long *out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    unsigned long long h = 1469598103934665603ULL;
    int ch;
    while ((ch = fgetc(f)) != EOF) {
        h ^= (unsigned char)ch;
        h *= 1099511628211ULL;
    }
    fclose(f);
    *out = h;
    return 0;
}

static void mk_key(char *dst, size_t n, unsigned long long digest, const int64_t *shape,
                   int32_t len, int batch, ProviderPrecision p, int offload_copy,
                   unsigned long long calib_digest)
{
    char sh[128] = "";
    int off = 0;
    for (int i = 0; i < len && off < 100; i++)
        off += snprintf(sh + off, sizeof(sh) - (size_t)off, "%lld.", (long long)shape[i]);
    const char *ps = "fp32";
    if (p == NV_PROV_FP16)
        ps = "fp16";
    else if (p == NV_PROV_INT8)
        ps = "int8";
    /* v3 adds the calibration-corpus digest. c0 is the uncalibrated path. */
    snprintf(dst, n, "v3|%llx|%s|b%d|%s|oc%d|c%llx", digest, sh, batch, ps, offload_copy ? 1 : 0,
             calib_digest);
}

static void cache_path(char *dst, size_t n, const char *dir, const char *key)
{
    char k2[256];
    snprintf(k2, sizeof k2, "%s", key);
    for (char *s = k2; *s; s++)
        if (*s == '|' || *s == '/' || *s == '.')
            *s = '_';
    snprintf(dst, n, "%s/%s.mxr", dir, k2);
}

static Prog *find_prog(ProviderCtx *c, const char *key)
{
    for (Prog *p = c->programs; p; p = p->next)
        if (!strcmp(p->key, key))
            return p;
    return NULL;
}

static Prog *insert_prog(ProviderCtx *c, const char *key, void *prog, int batch,
                         const int64_t *shape, int32_t shape_len, int offload_copy)
{
    Prog *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    snprintf(p->key, sizeof p->key, "%s", key);
    p->prog = prog;
    p->batch = batch;
    p->offload_copy = offload_copy ? 1 : 0;
    p->shape_len = shape_len > 8 ? 8 : (shape_len < 0 ? 0 : shape_len);
    if (shape) {
        for (int i = 0; i < p->shape_len; i++)
            p->shape[i] = shape[i];
    }
    p->next = c->programs;
    c->programs = p;
    return p;
}

static void release_out_locked(ProviderCtx *c)
{
    if (c->out.keep && g_api->run_release)
        g_api->run_release(c->out.keep);
    memset(&c->out, 0, sizeof c->out);
}

/* ProviderTensor has no dtype tag: the host ABI supplies float32 tensors.
 * Model precision changes compiled operations, not the input view's bytes.
 * The real argument builder does not consume strides, so reject layouts it
 * would otherwise read incorrectly. */
static size_t contig_bytes(const ProviderTensor *t)
{
    if (!t || !t->ptr || !t->shape || t->shape_len <= 0 || t->shape_len > 8)
        return 0;
    size_t elements = 1;
    for (int i = t->shape_len - 1; i >= 0; i--) {
        if (t->shape[i] <= 0)
            return 0;
        if (t->strides && (t->strides[i] < 0 ||
                           (t->shape[i] > 1 && (uint64_t)t->strides[i] != (uint64_t)elements)))
            return 0;
        if ((uint64_t)t->shape[i] > SIZE_MAX / elements)
            return 0;
        elements *= (size_t)t->shape[i];
    }
    return elements <= SIZE_MAX / sizeof(float) ? elements * sizeof(float) : 0;
}

/* ---- API ----------------------------------------------------------------- */
uint32_t provider_api_version(void)
{
    return NV_PROVIDER_API_VERSION;
}
const char *provider_status_string(ProviderStatus s)
{
    switch (s) {
        case NV_PROV_OK:
            return "ok";
        case NV_PROV_ERR_BAD_ARG:
            return "bad argument";
        case NV_PROV_ERR_MODEL:
            return "model error (parse/unsupported op)";
        case NV_PROV_ERR_COMPILE:
            return "compile error";
        case NV_PROV_ERR_RUN:
            return "run error";
        case NV_PROV_ERR_DEVICE:
            return "device error";
        case NV_PROV_ERR_CACHE:
            return "cache error";
        case NV_PROV_ERR_UNSUPPORTED:
            return "unsupported";
    }
    return "?";
}
const char *provider_error_string(ProviderCtx *c)
{
    return c ? c->last_err : "no context";
}

ProviderStatus provider_create(const ProviderConfig *cfg, ProviderKind kind, ProviderCtx **out)
{
    if (!cfg || !out || !cfg->model_path)
        return NV_PROV_ERR_BAD_ARG;
    if (kind != NV_PROV_MIGRAPHX)
        return NV_PROV_ERR_UNSUPPORTED;
    for (int i = 0; i < 8; i++)
        if (cfg->reserved[i])
            return NV_PROV_ERR_BAD_ARG;
    if (strlen(cfg->model_path) >= 512)
        return NV_PROV_ERR_BAD_ARG;
    if (cfg->cache_dir && strlen(cfg->cache_dir) >= 512)
        return NV_PROV_ERR_BAD_ARG;
    ProviderCtx *c = calloc(1, sizeof *c);
    if (!c)
        return NV_PROV_ERR_DEVICE;
    c->cfg = *cfg;
    snprintf(c->model_path, sizeof c->model_path, "%s", cfg->model_path);
    c->cfg.model_path = c->model_path;
    if (cfg->cache_dir) {
        snprintf(c->cache_dir, sizeof c->cache_dir, "%s", cfg->cache_dir);
        c->cfg.cache_dir = c->cache_dir;
    }
    pthread_mutex_init(&c->lock, NULL);
    pthread_mutex_init(&c->run_lock, NULL);
    (void)bind_raw(); /* best-effort; tests inject a mock */
    *out = c;
    return NV_PROV_OK;
}

static ProviderStatus program_get_oc(ProviderCtx *c, const int64_t *shape, int32_t shape_len,
                                     int batch, int offload_copy, ProviderProgram **out)
{
    if (!c || !shape || shape_len <= 0 || !out || batch <= 0)
        return NV_PROV_ERR_BAD_ARG;
    unsigned long long digest;
    if (file_digest(c->cfg.model_path, &digest) != 0) {
        set_err(c, "model file unreadable");
        return NV_PROV_ERR_MODEL;
    }
    int eff_batch = c->cfg.batch_mode == 1 ? c->cfg.batch_fixed : batch;
    if (eff_batch <= 0)
        return NV_PROV_ERR_BAD_ARG;
    int oc = offload_copy ? 1 : 0;
    unsigned long long calib_digest = c->has_calib ? c->calib.digest : 0;
    if (c->has_calib) {
        if (c->cfg.precision != NV_PROV_INT8) {
            set_err(c, "INT8 calibration file set but precision is not INT8");
            return NV_PROV_ERR_BAD_ARG;
        }
        if (c->calib.ndim != shape_len) {
            set_err(c, "INT8 calibration shape rank does not match the model input");
            return NV_PROV_ERR_BAD_ARG;
        }
        for (int i = 0; i < shape_len; i++) {
            if (c->calib.shape[i] != shape[i]) {
                set_err(c, "INT8 calibration shape does not match the model input");
                return NV_PROV_ERR_BAD_ARG;
            }
        }
    }
    char key[256];
    mk_key(key, sizeof key, digest, shape, shape_len, eff_batch, c->cfg.precision, oc,
           calib_digest);

    pthread_mutex_lock(&c->lock);
    Prog *hit = find_prog(c, key);
    if (hit) {
        *out = (ProviderProgram *)hit;
        pthread_mutex_unlock(&c->lock);
        return NV_PROV_OK;
    }
    pthread_mutex_unlock(&c->lock);

    if (c->cfg.cache_dir)
        mkdir(c->cfg.cache_dir, 0755);

    void *prog = NULL;
    if (c->cfg.cache_dir && g_api->load) {
        char path[512];
        cache_path(path, sizeof path, c->cfg.cache_dir, key);
        /* migraphx_load logs a hard error when the cache file is absent. */
        if (access(path, R_OK) == 0 && g_api->load(path, &prog) == 0 && prog) {
            pthread_mutex_lock(&c->lock);
            hit = find_prog(c, key);
            if (hit) {
                if (g_api->destroy)
                    g_api->destroy(prog);
                *out = (ProviderProgram *)hit;
                pthread_mutex_unlock(&c->lock);
                return NV_PROV_OK;
            }
            Prog *p = insert_prog(c, key, prog, eff_batch, shape, shape_len, oc);
            pthread_mutex_unlock(&c->lock);
            if (!p) {
                if (g_api->destroy)
                    g_api->destroy(prog);
                return NV_PROV_ERR_DEVICE;
            }
            *out = (ProviderProgram *)p;
            return NV_PROV_OK;
        }
        prog = NULL;
    }

    if (!g_api->parse_onnx ||
        g_api->parse_onnx(c->cfg.model_path, eff_batch, shape, shape_len, &prog) != 0 || !prog) {
        set_err_api(c, "onnx parse failed (unsupported op?)");
        return NV_PROV_ERR_MODEL;
    }
    ProviderPrecision want = c->cfg.precision;
    int st_compile;
    if (c->has_calib) {
        if (!g_api->compile_calibrated) {
            set_err(c, "INT8 calibration requested but the compile backend cannot apply it");
            if (g_api->destroy)
                g_api->destroy(prog);
            return NV_PROV_ERR_COMPILE;
        }
        st_compile = g_api->compile_calibrated(prog, want, oc, &c->calib);
    }
    else
        st_compile = !g_api->compile || g_api->compile(prog, want, oc) != 0;
    if (st_compile != 0) {
        int can_fb = c->cfg.enable_fp16_fallback && want != NV_PROV_FP16;
        if (!can_fb) {
            set_err_api(c, "compile failed");
            if (g_api->destroy)
                g_api->destroy(prog);
            return NV_PROV_ERR_COMPILE;
        }
        if (g_api->destroy)
            g_api->destroy(prog);
        prog = NULL;
        if (!g_api->parse_onnx ||
            g_api->parse_onnx(c->cfg.model_path, eff_batch, shape, shape_len, &prog) != 0 ||
            !prog) {
            set_err_api(c, "onnx parse failed after compile fallback");
            return NV_PROV_ERR_COMPILE;
        }
        if (!g_api->compile || g_api->compile(prog, NV_PROV_FP16, oc) != 0) {
            set_err_api(c, "compile failed");
            if (g_api->destroy)
                g_api->destroy(prog);
            return NV_PROV_ERR_COMPILE;
        }
        want = NV_PROV_FP16;
        mk_key(key, sizeof key, digest, shape, shape_len, eff_batch, want, oc, 0);
    }
    if (c->cfg.cache_dir) {
        char path[512];
        cache_path(path, sizeof path, c->cfg.cache_dir, key);
        if (!g_api->save || g_api->save(prog, path) != 0) {
            set_err_api(c, "cache save failed");
            if (g_api->destroy)
                g_api->destroy(prog);
            return NV_PROV_ERR_CACHE;
        }
    }

    pthread_mutex_lock(&c->lock);
    hit = find_prog(c, key);
    if (hit) {
        if (g_api->destroy)
            g_api->destroy(prog);
        *out = (ProviderProgram *)hit;
        pthread_mutex_unlock(&c->lock);
        return NV_PROV_OK;
    }
    Prog *p = insert_prog(c, key, prog, eff_batch, shape, shape_len, oc);
    pthread_mutex_unlock(&c->lock);
    if (!p) {
        if (g_api->destroy)
            g_api->destroy(prog);
        return NV_PROV_ERR_DEVICE;
    }
    *out = (ProviderProgram *)p;
    return NV_PROV_OK;
}

ProviderStatus provider_program_get(ProviderCtx *c, const int64_t *shape, int32_t shape_len,
                                    int batch, ProviderProgram **out)
{
    /* Frozen ABI has no device flag: default is host staging (offload_copy=1). */
    return program_get_oc(c, shape, shape_len, batch, 1, out);
}

ProviderStatus provider_probe(ProviderCtx *c, const char *model_path)
{
    if (!c || !model_path)
        return NV_PROV_ERR_BAD_ARG;
    void *prog = NULL;
    if (!g_api->parse_onnx || g_api->parse_onnx(model_path, 1, NULL, 0, &prog) != 0 || !prog) {
        set_err_api(c, "probe: parse failed");
        return NV_PROV_ERR_MODEL;
    }
    if (!g_api->compile || g_api->compile(prog, c->cfg.precision, 1) != 0) {
        set_err_api(c, "probe: unsupported op");
        if (g_api->destroy)
            g_api->destroy(prog);
        return NV_PROV_ERR_MODEL;
    }
    if (g_api->destroy)
        g_api->destroy(prog);
    return NV_PROV_OK;
}

/* MIGraphX program_run does not return ONNX output names (they become
 * main:#output_N). Tensor consumers match the graph's output names, in
 * graph order, which is the order program_run returns. */
static int onnx_pb_varint(const unsigned char *p, size_t n, size_t *i, uint64_t *out)
{
    uint64_t v = 0;
    int shift = 0;
    while (*i < n && shift <= 63) {
        unsigned char b = p[(*i)++];
        v |= (uint64_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) {
            *out = v;
            return 1;
        }
        shift += 7;
    }
    return 0;
}

static int onnx_pb_take(const unsigned char *p, size_t n, size_t *i, uint32_t *field, int *wire,
                        const unsigned char **payload, size_t *plen, uint64_t *varint)
{
    uint64_t key = 0, len = 0;
    if (!onnx_pb_varint(p, n, i, &key))
        return 0;
    *field = (uint32_t)(key >> 3);
    *wire = (int)(key & 7);
    *payload = NULL;
    *plen = 0;
    *varint = 0;
    if (*wire == 0)
        return onnx_pb_varint(p, n, i, varint);
    if (*wire == 1) {
        if (*i + 8 > n)
            return 0;
        *i += 8;
        return 1;
    }
    if (*wire == 5) {
        if (*i + 4 > n)
            return 0;
        *i += 4;
        return 1;
    }
    if (*wire != 2 || !onnx_pb_varint(p, n, i, &len) || len > n - *i)
        return 0;
    *payload = p + *i;
    *plen = (size_t)len;
    *i += (size_t)len;
    return 1;
}

static int onnx_pb_message(const unsigned char *p, size_t n, uint32_t want, int index,
                           const unsigned char **out, size_t *out_n)
{
    size_t i = 0;
    int seen = 0;
    while (i < n) {
        uint32_t field = 0;
        int wire = 0;
        const unsigned char *payload = NULL;
        size_t plen = 0;
        uint64_t varint = 0;
        if (!onnx_pb_take(p, n, &i, &field, &wire, &payload, &plen, &varint))
            return 0;
        if (field == want && wire == 2) {
            if (seen == index) {
                *out = payload;
                *out_n = plen;
                return 1;
            }
            seen++;
        }
    }
    return 0;
}

static int onnx_value_info_name(const unsigned char *p, size_t n, char *dst, size_t dst_n)
{
    size_t i = 0;
    while (i < n) {
        uint32_t field = 0;
        int wire = 0;
        const unsigned char *payload = NULL;
        size_t plen = 0;
        uint64_t varint = 0;
        if (!onnx_pb_take(p, n, &i, &field, &wire, &payload, &plen, &varint))
            return 0;
        if (field == 1 && wire == 2 && payload && plen > 0 && dst_n > 1) {
            size_t copy = plen < dst_n - 1 ? plen : dst_n - 1;
            memcpy(dst, payload, copy);
            dst[copy] = 0;
            return dst[0] != 0;
        }
    }
    return 0;
}

static int onnx_graph_output_name(const char *path, int index, char *dst, size_t dst_n)
{
    FILE *f;
    long sz;
    unsigned char *buf;
    const unsigned char *graph = NULL, *info = NULL;
    size_t n = 0, graph_n = 0, info_n = 0;
    int ok = 0;
    if (!path || !dst || dst_n < 2 || index < 0)
        return 0;
    dst[0] = 0;
    f = fopen(path, "rb");
    if (!f)
        return 0;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return 0;
    }
    buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);
    n = (size_t)sz;
    if (onnx_pb_message(buf, n, 7, 0, &graph, &graph_n) &&
        onnx_pb_message(graph, graph_n, 12, index, &info, &info_n))
        ok = onnx_value_info_name(info, info_n, dst, dst_n);
    free(buf);
    return ok;
}

/* Program-owned input staging also retains Identity output aliases until the
 * next run. Reserve replacement storage before releasing an older capacity. */
static int reserve_input_capacity(void **buffer, size_t *capacity, size_t bytes, int device)
{
    if (*buffer && *capacity >= bytes)
        return 0;
    void *replacement = NULL;
    if (device) {
        if (!g_hipMalloc || g_hipMalloc(&replacement, bytes) != 0 || !replacement)
            return -1;
    }
    else
        replacement = malloc(bytes);
    if (!replacement)
        return -1;
    if (*buffer) {
        if (device)
            (void)g_hipFree(*buffer);
        else
            free(*buffer);
    }
    *buffer = replacement;
    *capacity = bytes;
    return 0;
}

/* Check model input descriptors before reserving any persistent staging. A
 * rejected spatial shape must not raise the program's retained high-water mark. */
static ProviderStatus validate_real_inputs(ProviderCtx *c, Prog *p, const ProviderTensor *inputs,
                                           int32_t count)
{
    RealBindings *bindings = real_bindings_acquire(p->prog);
    if (!bindings) {
        set_err_api(c, "compiled input metadata unavailable");
        return NV_PROV_ERR_RUN;
    }
    if (real_graph_ensure_idle(bindings) != 0) {
        set_err_api(c, "program stream completion failed");
        return NV_PROV_ERR_RUN;
    }
    unsigned seen = 0;
    for (int32_t j = 0; j < count; j++) {
        const ProviderTensor *input = &inputs[j];
        size_t index = bindings->count;
        for (size_t i = 0; i < bindings->count; i++) {
            if (input->name && strcmp(input->name, bindings->names[i]) == 0) {
                index = i;
                break;
            }
        }
        if (index == bindings->count && bindings->count == (size_t)count)
            index = (size_t)j;
        if (index == bindings->count || (seen & (1u << index)) ||
            bindings->ranks[index] != (size_t)input->shape_len) {
            set_err(c, "input names or ranks differ from compiled program");
            return NV_PROV_ERR_BAD_ARG;
        }
        seen |= 1u << index;
        for (int32_t d = 0; d < input->shape_len; d++) {
            size_t actual = (size_t)input->shape[d];
            size_t expected = bindings->dims[index][d];
            if (actual != expected && !(d == 0 && c->cfg.batch_mode == 1 && actual < expected)) {
                set_err(c, "input dimensions differ from compiled program");
                return NV_PROV_ERR_BAD_ARG;
            }
        }
        size_t sample = contig_bytes(input) / (size_t)input->shape[0];
        size_t capacity = bindings->dims[index][0];
        if (!capacity || sample > SIZE_MAX / capacity ||
            sample * capacity != bindings->bytes[index]) {
            set_err(c, "input byte size differs from compiled float32 program");
            return NV_PROV_ERR_BAD_ARG;
        }
    }
    return NV_PROV_OK;
}

static ProviderStatus provider_run_locked(ProviderCtx *c, ProviderProgram *prog,
                                          const ProviderTensor *in, int32_t n_in,
                                          ProviderTensor **out, int32_t *n_out)
{
    if (!c || !prog || !in || n_in <= 0 || n_in > 8 || !out || !n_out)
        return NV_PROV_ERR_BAD_ARG;
    if (!g_api->run) {
        set_err(c, "run not bound");
        return NV_PROV_ERR_RUN;
    }
    Prog *p = (Prog *)prog;
    ProviderTensor local[8];
    int64_t sh[8][8];
    int saw_host = 0, saw_dev = 0;
    memcpy(local, in, (size_t)n_in * sizeof *local);
    for (int i = 0; i < n_in; i++) {
        if (contig_bytes(&local[i]) == 0) {
            set_err(c, "invalid or non-contiguous input tensor");
            return NV_PROV_ERR_BAD_ARG;
        }
        if (p->batch > 0 && ((c->cfg.batch_mode == 1 && local[i].shape[0] > p->batch) ||
                             (c->cfg.batch_mode != 1 && local[i].shape[0] != p->batch))) {
            set_err(c, "input batch differs from compiled program");
            return NV_PROV_ERR_BAD_ARG;
        }
        if (local[i].device)
            saw_dev = 1;
        else
            saw_host = 1;
    }
    if (saw_host && saw_dev) {
        set_err(c, "mixed host/device inputs");
        return NV_PROV_ERR_BAD_ARG;
    }
    /* The previous output views are replaced only once this run has produced
     * new ones (below), so a run that fails keeps them allocated and a caller
     * may pass a previous output as an input. A run rejected before staging
     * (bad arguments, compile or shape validation failure) also leaves their
     * contents intact. Once staging starts, retained program capacity is
     * reused: the earlier contents are then unspecified even if the run fails,
     * and a device output fed back as an input is computed in place. */
    const int64_t *cshape = p->shape_len > 0 ? p->shape : local[0].shape;
    int32_t clen = p->shape_len > 0 ? p->shape_len : local[0].shape_len;
    int cbatch = p->batch > 0 ? p->batch : 1;
    int use_oc0 = saw_dev;
    /* Real MIGraphX + HIP: always offload_copy=0. Mixing oc=1 program_run
     * after an oc=0 compile hits hipHostRegister(invalid argument). Host
     * tensors are H2D-staged below. Mock APIs keep the oc=1 host path. */
    if (!use_oc0 && g_api == &g_real_api && bind_hip() == 0)
        use_oc0 = 1;
    if (use_oc0) {
        pthread_mutex_lock(&c->lock);
        Prog *device_variant = p->device_variant;
        pthread_mutex_unlock(&c->lock);
        if (!device_variant) {
            ProviderProgram *dp = NULL;
            ProviderStatus gst = program_get_oc(c, cshape, clen, cbatch, 0, &dp);
            if (gst != NV_PROV_OK || !dp)
                return gst != NV_PROV_OK ? gst : NV_PROV_ERR_COMPILE;
            pthread_mutex_lock(&c->lock);
            if (!p->device_variant)
                p->device_variant = (Prog *)dp;
            device_variant = p->device_variant;
            pthread_mutex_unlock(&c->lock);
        }
        p = device_variant;
    }

    if (g_api == &g_real_api) {
        ProviderStatus status = validate_real_inputs(c, p, local, n_in);
        if (status != NV_PROV_OK)
            return status;
    }
    int want_batch = p->batch;
    if (c->cfg.batch_mode == 1 && want_batch > 0) {
        for (int i = 0; i < n_in; i++) {
            int64_t have = local[i].shape[0];
            if (have >= want_batch)
                continue;
            size_t src = contig_bytes(&local[i]);
            size_t per_batch = src / (size_t)have;
            if (per_batch > SIZE_MAX / (size_t)want_batch) {
                set_err(c, "pad size");
                return NV_PROV_ERR_RUN;
            }
            size_t dst = per_batch * (size_t)want_batch;
            if (local[i].device) {
                if (bind_hip() != 0 || !g_hipMemset ||
                    reserve_input_capacity(&p->stage[i], &p->stage_capacity[i], dst, 1) != 0 ||
                    g_hipMemset(p->stage[i], 0, dst) != 0 ||
                    g_hipMemcpy(p->stage[i], local[i].ptr, src, HIP_MEMCPY_DEVICE_TO_DEVICE) != 0) {
                    set_err(c, "device pad failed");
                    return NV_PROV_ERR_DEVICE;
                }
                local[i].ptr = p->stage[i];
            }
            else {
                if (reserve_input_capacity(&p->host_pad[i], &p->host_pad_capacity[i], dst, 0) !=
                    0) {
                    set_err(c, "host pad capacity allocation failed");
                    return NV_PROV_ERR_DEVICE;
                }
                memset(p->host_pad[i], 0, dst);
                memcpy(p->host_pad[i], local[i].ptr, src);
                local[i].ptr = p->host_pad[i];
            }
            memcpy(sh[i], local[i].shape, (size_t)local[i].shape_len * sizeof sh[i][0]);
            sh[i][0] = want_batch;
            local[i].shape = sh[i];
            local[i].strides = NULL;
        }
    }
    if (use_oc0 && !saw_dev) {
        for (int i = 0; i < n_in; i++) {
            size_t bytes = contig_bytes(&local[i]);
            if (reserve_input_capacity(&p->stage[i], &p->stage_capacity[i], bytes, 1) != 0 ||
                g_hipMemcpy(p->stage[i], local[i].ptr, bytes, HIP_MEMCPY_HOST_TO_DEVICE) != 0) {
                set_err(c, "host tensor H2D staging failed");
                return NV_PROV_ERR_DEVICE;
            }
            local[i].ptr = p->stage[i];
            local[i].device = 1;
            local[i].strides = NULL;
        }
    }

    ProviderTensor tmp[8];
    memset(tmp, 0, sizeof tmp);
    int32_t ntmp = 0;
    void *keep = NULL;
    if (g_api == &g_real_api) {
        RealBindings *bindings = real_bindings_acquire(p->prog);
        if (!bindings) {
            set_err_api(c, "run failed");
            return NV_PROV_ERR_RUN;
        }
        bindings->graph_capture_allowed = c->graph_capture_state == 1;
    }
    int st = g_api->run(p->prog, local, n_in, tmp, &ntmp, 8, &keep);
    if (st != 0 || ntmp < 0 || ntmp > 8) {
        set_err_api(c, "run failed");
        if (keep && g_api->run_release)
            g_api->run_release(keep);
        return NV_PROV_ERR_RUN;
    }

    pthread_mutex_lock(&c->lock);
    release_out_locked(c);
    c->out.keep = keep;
    c->out.n = ntmp;
    for (int i = 0; i < ntmp; i++) {
        int nd = tmp[i].shape_len;
        if (nd > 8)
            nd = 8;
        if (nd < 0)
            nd = 0;
        if (tmp[i].shape) {
            for (int d = 0; d < nd; d++)
                c->out.shapes[i][d] = tmp[i].shape[d];
        }
        if (tmp[i].strides) {
            for (int d = 0; d < nd; d++)
                c->out.strides[i][d] = tmp[i].strides[d];
        }
        const char *chosen = tmp[i].name ? tmp[i].name : "output";
        if (p->output_names_valid & (1u << i)) {
            chosen = p->output_names[i];
        }
        else {
            int synthetic = 0;
            char recovered[64];
            if (i == 0)
                synthetic = strcmp(chosen, "output") == 0;
            else {
                char placeholder[32];
                snprintf(placeholder, sizeof placeholder, "output%d", i);
                synthetic = strcmp(chosen, placeholder) == 0;
            }
            if (synthetic && c->cfg.model_path) {
                if (onnx_graph_output_name(c->cfg.model_path, i, recovered, sizeof recovered))
                    chosen = recovered;
            }
            snprintf(p->output_names[i], sizeof p->output_names[i], "%s", chosen);
            p->output_names_valid |= 1u << i;
        }
        snprintf(c->out.names[i], sizeof c->out.names[i], "%s", p->output_names[i]);
        c->out.views[i] = tmp[i];
        c->out.views[i].name = c->out.names[i];
        c->out.views[i].shape = c->out.shapes[i];
        c->out.views[i].shape_len = nd;
        c->out.views[i].strides = tmp[i].strides ? c->out.strides[i] : NULL;
    }
    *out = c->out.views;
    *n_out = c->out.n;
    pthread_mutex_unlock(&c->lock);
    return NV_PROV_OK;
}

ProviderStatus provider_run(ProviderCtx *c, ProviderProgram *prog, const ProviderTensor *in,
                            int32_t n_in, ProviderTensor **out, int32_t *n_out)
{
    if (!c)
        return NV_PROV_ERR_BAD_ARG;
    pthread_mutex_lock(&c->run_lock);
    ProviderStatus status = provider_run_locked(c, prog, in, n_in, out, n_out);
    pthread_mutex_unlock(&c->run_lock);
    return status;
}

ProviderStatus mgx_graph_capture_scope(ProviderCtx *c, int enabled)
{
    if (!c || (enabled != 0 && enabled != 1))
        return NV_PROV_ERR_BAD_ARG;
    pthread_mutex_lock(&c->run_lock);
    if (enabled && c->graph_capture_state == 2) {
        pthread_mutex_unlock(&c->run_lock);
        return NV_PROV_ERR_BAD_ARG;
    }
    c->graph_capture_state = enabled ? 1 : 2;
    pthread_mutex_unlock(&c->run_lock);
    return NV_PROV_OK;
}

ProviderStatus provider_outputs_release(ProviderCtx *c, ProviderTensor *outputs)
{
    (void)outputs;
    if (!c)
        return NV_PROV_ERR_BAD_ARG;
    pthread_mutex_lock(&c->run_lock);
    pthread_mutex_lock(&c->lock);
    release_out_locked(c);
    pthread_mutex_unlock(&c->lock);
    pthread_mutex_unlock(&c->run_lock);
    return NV_PROV_OK;
}

ProviderStatus provider_destroy(ProviderCtx *c)
{
    if (!c)
        return NV_PROV_ERR_BAD_ARG;
    release_out_locked(c);
    for (Prog *p = c->programs; p;) {
        Prog *n = p->next;
        if (g_api->destroy && p->prog)
            g_api->destroy(p->prog);
        for (int i = 0; i < 8; i++) {
            free(p->host_pad[i]);
            if (p->stage[i] && g_hipFree)
                (void)g_hipFree(p->stage[i]);
        }
        free(p);
        p = n;
    }
    nv_int8_calib_free(&c->calib);
    pthread_mutex_destroy(&c->lock);
    pthread_mutex_destroy(&c->run_lock);
    free(c);
    return NV_PROV_OK;
}

ProviderStatus provider_set_int8_calibration(ProviderCtx *ctx, const char *path)
{
    if (!ctx)
        return NV_PROV_ERR_BAD_ARG;
    pthread_mutex_lock(&ctx->lock);
    if (ctx->programs) {
        set_err(ctx, "INT8 calibration must be set before the model is compiled");
        pthread_mutex_unlock(&ctx->lock);
        return NV_PROV_ERR_BAD_ARG;
    }
    nv_int8_calib_free(&ctx->calib);
    ctx->has_calib = 0;
    if (!path || !path[0]) {
        set_err(ctx, "");
        pthread_mutex_unlock(&ctx->lock);
        return NV_PROV_OK;
    }
    char err[256];
    if (nv_int8_calib_load(path, &ctx->calib, err, sizeof err) != 0) {
        set_err(ctx, err[0] ? err : "INT8 calibration file rejected");
        pthread_mutex_unlock(&ctx->lock);
        return NV_PROV_ERR_BAD_ARG;
    }
    ctx->has_calib = 1;
    set_err(ctx, "");
    pthread_mutex_unlock(&ctx->lock);
    return NV_PROV_OK;
}
