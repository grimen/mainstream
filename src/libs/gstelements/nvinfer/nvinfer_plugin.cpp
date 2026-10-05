/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Loader for frozen NvDsInferPluginFactoryRuntimeGet /
 * NvDsInferInitializeInputLayers. Frozen includes/nvdsinfer_custom_impl.h
 * uses nvinfer1::IPluginFactory; this TU never includes NvInfer.h. HIP vtable
 * stand-in is nvinfer_plugin_abi.h. Missing Get/Enqueue/Initialize is OK.
 *
 * After Get, nvinfer compiles a 1-op MIGraphX program named nvinfer_iplugin
 * (dlopen libmigraphx_c, not linked) so the custom-lib's experimental op
 * compute runs at infer time. HIP enqueue is the IPlugin::enqueue analog.
 */
#include "nvinfer_plugin.h"

#include "nvinfer_plugin_abi.h"

#include <dlfcn.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

#include <vector>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

#define PLUGIN_SCRATCH_N 8

typedef bool (*PluginGetFn)(NvDsInferHipPluginFactory **);
typedef void (*PluginDestroyFn)(NvDsInferHipPluginFactory *);
typedef bool (*PluginInitFn)(std::vector<NvDsInferLayerInfo> const &, NvDsInferNetworkInfo const &,
                             unsigned int);

struct NvInferPlugin {
    void *lib;
    PluginGetFn get;
    PluginDestroyFn destroy;
    PluginInitFn init_layers;
    NvDsInferHipPluginEnqueueFn enqueue_fn;
    NvDsInferHipPluginFactory *factory;
    NvDsInferHipPlugin *plugin;
    int inited;
    int have_image_shape;
    float image_shape[2];
    float *scratch;
    int scratch_device;
    size_t scratch_cap;
    int64_t scratch_shape[1];
    /* 1-op MIGraphX program (optional). */
    void *mgx_h;
    void *mgx_prog;
    int mgx_registered;
    int mgx_ndim;
    int64_t mgx_shape[8];
    void (*mgx_prog_destroy)(void *);
    int (*mgx_run)(void **, void *, void *);
    int (*mgx_params_create)(void **);
    int (*mgx_params_destroy)(void *);
    int (*mgx_params_add)(void *, const char *, const void *);
    int (*mgx_arg_create)(void **, const void *, void *);
    int (*mgx_arg_destroy)(void *);
    int (*mgx_args_destroy)(void *);
    int (*mgx_args_get)(const void **, void *, size_t);
    int (*mgx_arg_buffer)(char **, const void *);
    int (*mgx_arg_shape)(const void **, const void *);
    int (*mgx_shape_bytes)(size_t *, const void *);
    int (*mgx_shape_type)(int *, const void *);
    int (*mgx_shape_lengths)(const size_t **, size_t *, const void *);
    int (*mgx_shape_strides)(const size_t **, size_t *, const void *);
    int (*mgx_pshapes)(void **, void *);
    int (*mgx_pshapes_destroy)(void *);
    int (*mgx_pshapes_get)(const void **, void *, const char *);
    int (*mgx_pshapes_names)(const char **, void *);
};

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

static int hip_present(void)
{
#ifdef MAINSTREAM_HAVE_HIP
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return 0;
    return 1;
#else
    return 0;
#endif
}

static void free_scratch(NvInferPlugin *p)
{
    if (!p || !p->scratch)
        return;
#ifdef MAINSTREAM_HAVE_HIP
    if (p->scratch_device)
        (void)hipFree(p->scratch);
    else
#endif
        g_free(p->scratch);
    p->scratch = NULL;
    p->scratch_device = 0;
    p->scratch_cap = 0;
}

static int ensure_scratch(NvInferPlugin *p, size_t bytes, int device)
{
    if (p->scratch && p->scratch_device == device && p->scratch_cap >= bytes)
        return 0;
    free_scratch(p);
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        if (hipMalloc((void **)&p->scratch, bytes) != hipSuccess || !p->scratch)
            return -1;
        p->scratch_device = 1;
        p->scratch_cap = bytes;
        return 0;
    }
#else
    if (device)
        return -1;
#endif
    p->scratch = (float *)g_try_malloc0(bytes);
    p->scratch_device = 0;
    p->scratch_cap = bytes;
    return p->scratch ? 0 : -1;
}

static void mgx_close_prog(NvInferPlugin *p)
{
    if (p->mgx_prog && p->mgx_prog_destroy)
        p->mgx_prog_destroy(p->mgx_prog);
    p->mgx_prog = NULL;
}

static void probe_mgx_op(NvInferPlugin *p)
{
    void *op = NULL;
    int (*op_create)(void **, const char *, const char *, ...);
    int (*op_destroy)(void *);
    p->mgx_h = load_mgx();
    if (!p->mgx_h)
        return;
    op_create = (int (*)(void **, const char *, const char *, ...))dlsym(
        p->mgx_h, "migraphx_operation_create");
    op_destroy = (int (*)(void *))dlsym(p->mgx_h, "migraphx_operation_destroy");
    if (!op_create || !op_destroy)
        return;
    int status = op_create(&op, NVINFER_MIGRAPHX_CUSTOM_OP_NAME, NULL);
    if (status == 0 && op)
        p->mgx_registered = 1;
    if (op)
        op_destroy(op);
}

static int try_compile_mgx(NvInferPlugin *p, const int64_t *dims, int ndim)
{
    void *h;
    int (*prog_create)(void **);
    int (*main_mod)(void **, void *);
    int (*shape_create)(void **, int, size_t *, size_t);
    int (*shape_destroy)(void *);
    int (*add_param)(void **, void *, const char *, const void *);
    int (*op_create)(void **, const char *, const char *, ...);
    int (*op_destroy)(void *);
    int (*ins_create)(void **, const void **, size_t);
    int (*ins_destroy)(void *);
    int (*add_ins)(void **, void *, void *, void *);
    int (*add_ret)(void **, void *, void *);
    int (*copts_create)(void **);
    int (*copts_destroy)(void *);
    int (*copts_offload)(void *, int);
    int (*tgt_create)(void **, const char *);
    int (*tgt_destroy)(void *);
    int (*prog_compile)(void *, void *, void *);
    void *prog = NULL, *mod = NULL, *shape = NULL, *param = NULL, *op = NULL;
    void *inslist = NULL, *ins = NULL, *retlist = NULL, *ret = NULL;
    void *copts = NULL, *tgt = NULL;
    size_t lens[8];
    const void *pref[1];
    int st;

    if (!dims || ndim < 1 || ndim > 8)
        return -1;
    for (int i = 0; i < ndim; i++) {
        if (dims[i] <= 0 || (uint64_t)dims[i] > SIZE_MAX)
            return -1;
        lens[i] = (size_t)dims[i];
    }
    h = p->mgx_h ? p->mgx_h : load_mgx();
    if (!h)
        return -1;
    p->mgx_h = h;
    prog_create = (int (*)(void **))dlsym(h, "migraphx_program_create");
    main_mod = (int (*)(void **, void *))dlsym(h, "migraphx_program_get_main_module");
    shape_create = (int (*)(void **, int, size_t *, size_t))dlsym(h, "migraphx_shape_create");
    shape_destroy = (int (*)(void *))dlsym(h, "migraphx_shape_destroy");
    add_param = (int (*)(void **, void *, const char *, const void *))dlsym(
        h, "migraphx_module_add_parameter");
    op_create =
        (int (*)(void **, const char *, const char *, ...))dlsym(h, "migraphx_operation_create");
    op_destroy = (int (*)(void *))dlsym(h, "migraphx_operation_destroy");
    ins_create = (int (*)(void **, const void **, size_t))dlsym(h, "migraphx_instructions_create");
    ins_destroy = (int (*)(void *))dlsym(h, "migraphx_instructions_destroy");
    add_ins = (int (*)(void **, void *, void *, void *))dlsym(h, "migraphx_module_add_instruction");
    add_ret = (int (*)(void **, void *, void *))dlsym(h, "migraphx_module_add_return");
    copts_create = (int (*)(void **))dlsym(h, "migraphx_compile_options_create");
    copts_destroy = (int (*)(void *))dlsym(h, "migraphx_compile_options_destroy");
    copts_offload = (int (*)(void *, int))dlsym(h, "migraphx_compile_options_set_offload_copy");
    tgt_create = (int (*)(void **, const char *))dlsym(h, "migraphx_target_create");
    tgt_destroy = (int (*)(void *))dlsym(h, "migraphx_target_destroy");
    prog_compile = (int (*)(void *, void *, void *))dlsym(h, "migraphx_program_compile");
    p->mgx_prog_destroy = (void (*)(void *))dlsym(h, "migraphx_program_destroy");
    p->mgx_run = (int (*)(void **, void *, void *))dlsym(h, "migraphx_program_run");
    p->mgx_params_create = (int (*)(void **))dlsym(h, "migraphx_program_parameters_create");
    p->mgx_params_destroy = (int (*)(void *))dlsym(h, "migraphx_program_parameters_destroy");
    p->mgx_params_add =
        (int (*)(void *, const char *, const void *))dlsym(h, "migraphx_program_parameters_add");
    p->mgx_arg_create =
        (int (*)(void **, const void *, void *))dlsym(h, "migraphx_argument_create");
    p->mgx_arg_destroy = (int (*)(void *))dlsym(h, "migraphx_argument_destroy");
    p->mgx_args_destroy = (int (*)(void *))dlsym(h, "migraphx_arguments_destroy");
    p->mgx_args_get = (int (*)(const void **, void *, size_t))dlsym(h, "migraphx_arguments_get");
    p->mgx_arg_buffer = (int (*)(char **, const void *))dlsym(h, "migraphx_argument_buffer");
    p->mgx_arg_shape = (int (*)(const void **, const void *))dlsym(h, "migraphx_argument_shape");
    p->mgx_shape_bytes = (int (*)(size_t *, const void *))dlsym(h, "migraphx_shape_bytes");
    p->mgx_shape_type = (int (*)(int *, const void *))dlsym(h, "migraphx_shape_type");
    p->mgx_shape_lengths =
        (int (*)(const size_t **, size_t *, const void *))dlsym(h, "migraphx_shape_lengths");
    p->mgx_shape_strides =
        (int (*)(const size_t **, size_t *, const void *))dlsym(h, "migraphx_shape_strides");
    p->mgx_pshapes = (int (*)(void **, void *))dlsym(h, "migraphx_program_get_parameter_shapes");
    p->mgx_pshapes_destroy = (int (*)(void *))dlsym(h, "migraphx_program_parameter_shapes_destroy");
    p->mgx_pshapes_get = (int (*)(const void **, void *, const char *))dlsym(
        h, "migraphx_program_parameter_shapes_get");
    p->mgx_pshapes_names =
        (int (*)(const char **, void *))dlsym(h, "migraphx_program_parameter_shapes_names");
    if (!prog_create || !main_mod || !shape_create || !shape_destroy || !add_param || !op_create ||
        !op_destroy || !ins_create || !ins_destroy || !add_ins || !add_ret || !copts_create ||
        !copts_destroy || !tgt_create || !tgt_destroy || !prog_compile || !p->mgx_prog_destroy ||
        !p->mgx_run || !p->mgx_params_create || !p->mgx_params_destroy || !p->mgx_params_add ||
        !p->mgx_arg_create || !p->mgx_arg_destroy || !p->mgx_args_destroy || !p->mgx_args_get ||
        !p->mgx_arg_buffer || !p->mgx_arg_shape || !p->mgx_shape_bytes || !p->mgx_shape_type ||
        !p->mgx_shape_lengths || !p->mgx_shape_strides || !p->mgx_pshapes ||
        !p->mgx_pshapes_destroy || !p->mgx_pshapes_get)
        return -1;

    /* migraphx_shape_float_type: tuple, fp4x2, then VISIT_TYPES bool, half, float. */
    const int k_float = 4;
    if (prog_create(&prog) != 0 || !prog)
        return -1;
    if (main_mod(&mod, prog) != 0 || !mod)
        goto fail;
    if (shape_create(&shape, k_float, lens, (size_t)ndim) != 0 || !shape)
        goto fail;
    if (add_param(&param, mod, "x", shape) != 0 || !param)
        goto fail;
    if (op_create(&op, NVINFER_MIGRAPHX_CUSTOM_OP_NAME, NULL) != 0 || !op)
        goto fail;
    pref[0] = param;
    if (ins_create(&inslist, pref, 1) != 0 || !inslist)
        goto fail;
    if (add_ins(&ins, mod, op, inslist) != 0 || !ins)
        goto fail;
    pref[0] = ins;
    if (ins_create(&retlist, pref, 1) != 0 || !retlist)
        goto fail;
    if (add_ret(&ret, mod, retlist) != 0)
        goto fail;
    if (copts_create(&copts) != 0 || !copts)
        goto fail;
    if (copts_offload)
        copts_offload(copts, 1);
    st = -1;
    if (tgt_create(&tgt, "ref") == 0 && tgt)
        st = prog_compile(prog, tgt, copts);
    if (st != 0) {
        if (tgt && tgt_destroy)
            tgt_destroy(tgt);
        tgt = NULL;
        if (tgt_create(&tgt, "gpu") == 0 && tgt)
            st = prog_compile(prog, tgt, copts);
    }
    if (st != 0)
        goto fail;
    mgx_close_prog(p);
    p->mgx_prog = prog;
    p->mgx_ndim = ndim;
    for (int i = 0; i < ndim; i++)
        p->mgx_shape[i] = dims[i];
    p->mgx_registered = 1;
    prog = NULL;
fail:
    (void)ret;
    if (inslist && ins_destroy)
        ins_destroy(inslist);
    if (retlist && ins_destroy)
        ins_destroy(retlist);
    if (op && op_destroy)
        op_destroy(op);
    if (shape && shape_destroy)
        shape_destroy(shape);
    if (copts && copts_destroy)
        copts_destroy(copts);
    if (tgt && tgt_destroy)
        tgt_destroy(tgt);
    if (prog && p->mgx_prog_destroy)
        p->mgx_prog_destroy(prog);
    return p->mgx_prog && p->mgx_ndim == ndim &&
                   memcmp(p->mgx_shape, dims, (size_t)ndim * sizeof(int64_t)) == 0
               ? 0
               : -1;
}

gboolean nvinfer_plugin_dense_fp32_layout(int type, const size_t *lengths, const size_t *strides,
                                          size_t ndim, const int64_t *expected,
                                          size_t expected_ndim)
{
    if (type != 4 || !lengths || !strides || !expected || ndim == 0 || ndim != expected_ndim)
        return FALSE;
    size_t expected_stride = 1;
    for (size_t i = ndim; i > 0; i--) {
        size_t index = i - 1;
        if (expected[index] <= 0 || lengths[index] != (size_t)expected[index] ||
            strides[index] != expected_stride || expected_stride > SIZE_MAX / lengths[index])
            return FALSE;
        expected_stride *= lengths[index];
    }
    return TRUE;
}

static int run_mgx(NvInferPlugin *p, void *input, void *output, size_t bytes)
{
    void *params = NULL, *arg = NULL, *outs = NULL, *pshapes = NULL;
    const void *shp = NULL, *result = NULL, *result_shape = NULL;
    char *result_data = NULL;
    const char *names[16] = {0};
    size_t result_bytes = 0;
    const size_t *lengths = NULL, *strides = NULL;
    size_t length_count = 0, stride_count = 0;
    int result_type = -1;
    int status = -1;

    if (!p->mgx_prog || !input || !output || !bytes)
        return -1;
    if (p->mgx_pshapes(&pshapes, p->mgx_prog) != 0 || !pshapes)
        return -1;
    if (p->mgx_pshapes_names)
        p->mgx_pshapes_names(names, pshapes);
    if (p->mgx_pshapes_get)
        p->mgx_pshapes_get(&shp, pshapes, names[0] ? names[0] : "x");
    if (!shp || p->mgx_arg_create(&arg, shp, input) != 0 || !arg ||
        p->mgx_params_create(&params) != 0 || !params ||
        p->mgx_params_add(params, names[0] ? names[0] : "x", arg) != 0 ||
        p->mgx_run(&outs, p->mgx_prog, params) != 0 || !outs ||
        p->mgx_args_get(&result, outs, 0) != 0 || !result ||
        p->mgx_arg_shape(&result_shape, result) != 0 || !result_shape ||
        p->mgx_shape_bytes(&result_bytes, result_shape) != 0 || result_bytes != bytes ||
        p->mgx_shape_type(&result_type, result_shape) != 0 ||
        p->mgx_shape_lengths(&lengths, &length_count, result_shape) != 0 || !lengths ||
        p->mgx_shape_strides(&strides, &stride_count, result_shape) != 0 || !strides ||
        stride_count != length_count || p->mgx_arg_buffer(&result_data, result) != 0 ||
        !result_data)
        goto done;
    if (!nvinfer_plugin_dense_fp32_layout(result_type, lengths, strides, length_count, p->mgx_shape,
                                          (size_t)p->mgx_ndim))
        goto done;
    memmove(output, result_data, bytes);
    status = 0;
done:
    if (outs)
        p->mgx_args_destroy(outs);
    if (params)
        p->mgx_params_destroy(params);
    if (arg)
        p->mgx_arg_destroy(arg);
    p->mgx_pshapes_destroy(pshapes);
    return status;
}

static int run_mgx_tensor(NvInferPlugin *p, const int64_t *shape, int ndim, int device,
                          size_t bytes)
{
    if (!p->mgx_registered)
        return 0;
    if (!p->mgx_prog || p->mgx_ndim != ndim ||
        memcmp(p->mgx_shape, shape, (size_t)ndim * sizeof(int64_t)) != 0) {
        if (try_compile_mgx(p, shape, ndim) != 0)
            return -1;
    }
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        void *host = g_try_malloc(bytes);
        if (!host)
            return -1;
        int status = hipMemcpy(host, p->scratch, bytes, hipMemcpyDeviceToHost) == hipSuccess &&
                             run_mgx(p, host, host, bytes) == 0 &&
                             hipMemcpy(p->scratch, host, bytes, hipMemcpyHostToDevice) == hipSuccess
                         ? 0
                         : -1;
        g_free(host);
        return status;
    }
#else
    if (device)
        return -1;
#endif
    return run_mgx(p, p->scratch, p->scratch, bytes);
}

gboolean nvinfer_plugin_open(const char *lib_path, NvInferPlugin **out)
{
    NvInferPlugin *p;
    NvDsInferHipPluginFactory *fac = NULL;
    const char *err;

    if (out)
        *out = NULL;
    if (!lib_path || !lib_path[0] || !out)
        return FALSE;
    p = g_new0(NvInferPlugin, 1);
    p->lib = dlopen(lib_path, RTLD_LAZY | RTLD_LOCAL);
    if (!p->lib) {
        GST_ERROR("nvinfer: dlopen(%s) failed: %s", lib_path, dlerror());
        g_free(p);
        return FALSE;
    }
    dlerror();
    p->get = (PluginGetFn)dlsym(p->lib, "NvDsInferPluginFactoryRuntimeGet");
    err = dlerror();
    if (err)
        p->get = NULL;
    dlerror();
    p->destroy = (PluginDestroyFn)dlsym(p->lib, "NvDsInferPluginFactoryRuntimeDestroy");
    dlerror();
    p->init_layers = (PluginInitFn)dlsym(p->lib, "NvDsInferInitializeInputLayers");
    dlerror();
    /* Standalone enqueue is the legacy extension only when Get is absent.
     * A present but rejected factory must not silently select it. */
    if (!p->get) {
        p->enqueue_fn = (NvDsInferHipPluginEnqueueFn)dlsym(p->lib, "NvDsInferHipPluginEnqueue");
        dlerror();
    }
    if (p->get) {
        bool got = false;
        try {
            got = p->get(&fac);
        }
        catch (...) {
            GST_WARNING("nvinfer: NvDsInferPluginFactoryRuntimeGet threw");
        }
        if (!got || !fac) {
            GST_WARNING("nvinfer: NvDsInferPluginFactoryRuntimeGet returned false");
            if (fac && p->destroy) {
                try {
                    p->destroy(fac);
                }
                catch (...) {
                    GST_WARNING("nvinfer: PluginFactoryRuntimeDestroy threw");
                }
            }
        }
        else {
            if (fac->abi != NVINFER_HIP_PLUGIN_ABI) {
                GST_WARNING("nvinfer: unsupported HIP plugin factory ABI %d", fac->abi);
                if (p->destroy) {
                    try {
                        p->destroy(fac);
                    }
                    catch (...) {
                        GST_WARNING("nvinfer: PluginFactoryRuntimeDestroy threw");
                    }
                }
            }
            else {
                p->factory = fac;
            }
            if (p->factory && fac->create) {
                try {
                    p->plugin = fac->create(fac, NVINFER_MIGRAPHX_CUSTOM_OP_NAME);
                }
                catch (...) {
                    GST_WARNING("nvinfer: HIP plugin factory create threw");
                }
            }
            if (p->plugin && p->plugin->abi != NVINFER_HIP_PLUGIN_ABI) {
                GST_WARNING("nvinfer: unsupported HIP plugin ABI %d", p->plugin->abi);
                p->plugin = NULL;
            }
        }
    }
    if (p->factory && nvinfer_plugin_loaded(p))
        probe_mgx_op(p);
    *out = p;
    return TRUE;
}

void nvinfer_plugin_close(NvInferPlugin *p)
{
    if (!p)
        return;
    /* The custom library may register callbacks in MIGraphX's process-global
     * op map. Decide retention before Destroy invalidates factory storage. */
    int retain_lib = p->get || p->enqueue_fn || p->mgx_registered;
    mgx_close_prog(p);
    if (p->mgx_h)
        dlclose(p->mgx_h);
    p->mgx_h = NULL;
    free_scratch(p);
    NvDsInferHipPluginFactory *factory = p->factory;
    p->factory = NULL;
    p->plugin = NULL;
    if (p->destroy && factory) {
        try {
            p->destroy(factory);
        }
        catch (...) {
            GST_WARNING("nvinfer: PluginFactoryRuntimeDestroy threw");
        }
    }
    if (p->lib && !retain_lib)
        dlclose(p->lib);
    g_free(p);
}

int nvinfer_plugin_loaded(const NvInferPlugin *p)
{
    if (!p)
        return 0;
    if (p->plugin && p->plugin->enqueue)
        return 1;
    if (p->enqueue_fn)
        return 1;
    return 0;
}

gboolean nvinfer_plugin_copy_image_shape(const NvInferPlugin *p, float out[2])
{
    if (!p || !out || !p->have_image_shape)
        return FALSE;
    out[0] = p->image_shape[0];
    out[1] = p->image_shape[1];
    return TRUE;
}

gboolean nvinfer_plugin_init_inputs(NvInferPlugin *p, unsigned max_batch, unsigned net_w,
                                    unsigned net_h, unsigned net_c)
{
    NvDsInferNetworkInfo net{};
    std::vector<NvDsInferLayerInfo> extra;
    NvDsInferLayerInfo shape_layer;
    float shape_buf[2] = {0.f, 0.f};
    int pass_shape;
    if (!p)
        return TRUE;
    if (p->inited)
        return TRUE;
    if (!p->init_layers) {
        p->inited = 1;
        return TRUE;
    }
    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;
    /* mainstream change (#460): enqueue plugins keep the empty layer list.
     * A parser-only .so has no enqueue symbol, so pass image_shape and keep
     * a false return from failing the infer. */
    pass_shape = !nvinfer_plugin_loaded(p);
    if (pass_shape) {
        memset(&shape_layer, 0, sizeof shape_layer);
        shape_layer.layerName = "image_shape";
        shape_layer.buffer = shape_buf;
        shape_layer.dataType = FLOAT;
        shape_layer.isInput = 1;
        extra.push_back(shape_layer);
    }
    try {
        bool ok = p->init_layers(extra, net, max_batch ? max_batch : 1u);
        if (pass_shape && shape_buf[0] != 0.f && shape_buf[1] != 0.f) {
            p->image_shape[0] = shape_buf[0];
            p->image_shape[1] = shape_buf[1];
            p->have_image_shape = 1;
        }
        if (!ok && !pass_shape) {
            GST_ERROR("nvinfer: NvDsInferInitializeInputLayers returned false");
            return FALSE;
        }
        p->inited = 1;
    }
    catch (...) {
        GST_ERROR("nvinfer: NvDsInferInitializeInputLayers threw");
        return FALSE;
    }
    return TRUE;
}

gboolean nvinfer_plugin_enqueue(NvInferPlugin *p, int prefer_device)
{
    void *bufs[1];
    int rc = -1;
    if (!nvinfer_plugin_loaded(p))
        return FALSE;
    int device = prefer_device && hip_present();
    if (ensure_scratch(p, sizeof(float) * PLUGIN_SCRATCH_N, device) != 0)
        return FALSE;
    p->scratch_shape[0] = PLUGIN_SCRATCH_N;
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        if (hipMemset(p->scratch, 0, sizeof(float) * PLUGIN_SCRATCH_N) != hipSuccess)
            return FALSE;
    }
    else
#endif
        memset(p->scratch, 0, sizeof(float) * PLUGIN_SCRATCH_N);
    bufs[0] = p->scratch;
    if (p->plugin && p->plugin->enqueue)
        try {
            rc = p->plugin->enqueue(p->plugin, NULL, bufs, 1, p->scratch_device, p->scratch_shape,
                                    1);
        }
        catch (...) {
            GST_WARNING("nvinfer: HIP plugin enqueue threw");
        }
    else if (p->enqueue_fn)
        try {
            rc = p->enqueue_fn(NULL, bufs, 1, p->scratch_device, p->scratch_shape, 1);
        }
        catch (...) {
            GST_WARNING("nvinfer: standalone HIP plugin enqueue threw");
        }
    if (rc != 0) {
        GST_WARNING("nvinfer: HIP plugin enqueue failed");
        return FALSE;
    }
    if (run_mgx_tensor(p, p->scratch_shape, 1, p->scratch_device,
                       sizeof(float) * PLUGIN_SCRATCH_N) != 0)
        return FALSE;
    return TRUE;
}

gboolean nvinfer_plugin_process_tensor(NvInferPlugin *p, const float *input, int device,
                                       const int64_t *shape, int32_t ndim, const float **output)
{
    size_t count = 1;
    void *bufs[1];
    int rc = -1;
    if (output)
        *output = NULL;
    if (!nvinfer_plugin_loaded(p) || !input || !shape || ndim <= 0 || ndim > 8 || !output ||
        (device != 0 && device != 1))
        return FALSE;
    for (int32_t i = 0; i < ndim; i++) {
        if (shape[i] <= 0 || (uint64_t)shape[i] > SIZE_MAX / count)
            return FALSE;
        count *= (size_t)shape[i];
    }
    if (count > SIZE_MAX / sizeof(float) || count > INT_MAX)
        return FALSE;
    size_t bytes = count * sizeof(float);
    if (ensure_scratch(p, bytes, device) != 0)
        return FALSE;
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        if (hipMemcpy(p->scratch, input, bytes, hipMemcpyDeviceToDevice) != hipSuccess)
            return FALSE;
    }
    else
#endif
        memcpy(p->scratch, input, bytes);
    bufs[0] = p->scratch;
    if (p->plugin && p->plugin->enqueue)
        try {
            rc = p->plugin->enqueue(p->plugin, NULL, bufs, 1, device, shape, ndim);
        }
        catch (...) {
            GST_WARNING("nvinfer: HIP plugin enqueue threw");
        }
    else
        try {
            rc = p->enqueue_fn(NULL, bufs, 1, device, shape, ndim);
        }
        catch (...) {
            GST_WARNING("nvinfer: standalone HIP plugin enqueue threw");
        }
    if (rc != 0)
        return FALSE;
#ifdef MAINSTREAM_HAVE_HIP
    if (device && hipDeviceSynchronize() != hipSuccess)
        return FALSE;
#endif
    if (run_mgx_tensor(p, shape, ndim, device, bytes) != 0)
        return FALSE;
    *output = p->scratch;
    return TRUE;
}
