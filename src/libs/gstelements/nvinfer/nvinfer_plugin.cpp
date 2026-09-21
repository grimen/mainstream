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
    float *scratch;
    int scratch_device;
    int64_t scratch_shape[1];
    /* 1-op MIGraphX program (optional). */
    void *mgx_h;
    void *mgx_prog;
    void (*mgx_prog_destroy)(void *);
    int (*mgx_run)(void **, void *, void *);
    int (*mgx_params_create)(void **);
    int (*mgx_params_destroy)(void *);
    int (*mgx_params_add)(void *, const char *, const void *);
    int (*mgx_arg_create)(void **, const void *, void *);
    int (*mgx_arg_destroy)(void *);
    int (*mgx_args_destroy)(void *);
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
}

static int ensure_scratch(NvInferPlugin *p, int prefer_device)
{
    int want_dev = prefer_device && hip_present();
    size_t bytes = sizeof(float) * PLUGIN_SCRATCH_N;
    if (p->scratch && p->scratch_device == want_dev)
        return 0;
    free_scratch(p);
    p->scratch_shape[0] = PLUGIN_SCRATCH_N;
#ifdef MAINSTREAM_HAVE_HIP
    if (want_dev) {
        if (hipMalloc((void **)&p->scratch, bytes) != hipSuccess || !p->scratch)
            return -1;
        p->scratch_device = 1;
        (void)hipMemset(p->scratch, 0, bytes);
        return 0;
    }
#endif
    p->scratch = g_new0(float, PLUGIN_SCRATCH_N);
    p->scratch_device = 0;
    (void)bytes;
    return p->scratch ? 0 : -1;
}

static void mgx_close_prog(NvInferPlugin *p)
{
    if (p->mgx_prog && p->mgx_prog_destroy)
        p->mgx_prog_destroy(p->mgx_prog);
    p->mgx_prog = NULL;
}

static void try_compile_mgx(NvInferPlugin *p)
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
    size_t lens[1] = {PLUGIN_SCRATCH_N};
    const void *pref[1];
    int st;

    h = load_mgx();
    if (!h)
        return;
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
    p->mgx_pshapes = (int (*)(void **, void *))dlsym(h, "migraphx_program_get_parameter_shapes");
    p->mgx_pshapes_destroy = (int (*)(void *))dlsym(h, "migraphx_program_parameter_shapes_destroy");
    p->mgx_pshapes_get = (int (*)(const void **, void *, const char *))dlsym(
        h, "migraphx_program_parameter_shapes_get");
    p->mgx_pshapes_names =
        (int (*)(const char **, void *))dlsym(h, "migraphx_program_parameter_shapes_names");
    if (!prog_create || !main_mod || !shape_create || !add_param || !op_create || !ins_create ||
        !add_ins || !add_ret || !copts_create || !tgt_create || !prog_compile ||
        !p->mgx_prog_destroy || !p->mgx_run)
        return;

    /* migraphx_shape_float_type: tuple, fp4x2, then VISIT_TYPES bool, half, float. */
    const int k_float = 4;
    if (prog_create(&prog) != 0 || !prog)
        return;
    if (main_mod(&mod, prog) != 0 || !mod)
        goto fail;
    if (shape_create(&shape, k_float, lens, 1) != 0 || !shape)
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
    p->mgx_prog = prog;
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
}

static int run_mgx(NvInferPlugin *p)
{
    void *params = NULL, *arg = NULL, *outs = NULL, *pshapes = NULL;
    const void *shp = NULL;
    const char *names[16] = {0};
    int st;

    if (!p->mgx_prog || !p->mgx_run || !p->scratch)
        return -1;
    if (!p->mgx_params_create || !p->mgx_arg_create || !p->mgx_pshapes)
        return -1;
    if (p->mgx_pshapes(&pshapes, p->mgx_prog) != 0 || !pshapes)
        return -1;
    if (p->mgx_pshapes_names)
        p->mgx_pshapes_names(names, pshapes);
    if (p->mgx_pshapes_get)
        p->mgx_pshapes_get(&shp, pshapes, names[0] ? names[0] : "x");
    if (!shp) {
        p->mgx_pshapes_destroy(pshapes);
        return -1;
    }
    if (p->mgx_arg_create(&arg, shp, p->scratch) != 0 || !arg) {
        p->mgx_pshapes_destroy(pshapes);
        return -1;
    }
    if (p->mgx_params_create(&params) != 0 || !params) {
        p->mgx_arg_destroy(arg);
        p->mgx_pshapes_destroy(pshapes);
        return -1;
    }
    p->mgx_params_add(params, names[0] ? names[0] : "x", arg);
    st = p->mgx_run(&outs, p->mgx_prog, params);
    p->mgx_params_destroy(params);
    p->mgx_arg_destroy(arg);
    p->mgx_pshapes_destroy(pshapes);
    if (outs && p->mgx_args_destroy)
        p->mgx_args_destroy(outs);
    return st == 0 ? 0 : -1;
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
    p->enqueue_fn = (NvDsInferHipPluginEnqueueFn)dlsym(p->lib, "NvDsInferHipPluginEnqueue");
    dlerror();
    if (p->get) {
        if (!p->get(&fac) || !fac) {
            GST_WARNING("nvinfer: NvDsInferPluginFactoryRuntimeGet returned false");
            fac = NULL;
        }
        else {
            p->factory = fac;
            if (fac->create)
                p->plugin = fac->create(fac, NVINFER_MIGRAPHX_CUSTOM_OP_NAME);
        }
    }
    if (nvinfer_plugin_loaded(p))
        try_compile_mgx(p);
    *out = p;
    return TRUE;
}

void nvinfer_plugin_close(NvInferPlugin *p)
{
    if (!p)
        return;
    mgx_close_prog(p);
    free_scratch(p);
    if (p->destroy && p->factory)
        p->destroy(p->factory);
    /* Keep the custom-lib mapped if it registered nvinfer_iplugin — dlclose
     * plus MIGraphX op-map destruction is a UAF. Parse-only libs close. */
    if (p->lib && !p->mgx_prog && !nvinfer_plugin_loaded(p))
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

gboolean nvinfer_plugin_init_inputs(NvInferPlugin *p, unsigned max_batch, unsigned net_w,
                                    unsigned net_h, unsigned net_c)
{
    NvDsInferNetworkInfo net{};
    std::vector<NvDsInferLayerInfo> extra;
    if (!p)
        return TRUE;
    if (p->inited)
        return TRUE;
    p->inited = 1;
    if (!p->init_layers)
        return TRUE;
    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;
    try {
        if (!p->init_layers(extra, net, max_batch ? max_batch : 1u)) {
            GST_ERROR("nvinfer: NvDsInferInitializeInputLayers returned false");
            return FALSE;
        }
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
    if (ensure_scratch(p, prefer_device) != 0)
        return FALSE;
    bufs[0] = p->scratch;
    if (p->plugin && p->plugin->enqueue)
        rc = p->plugin->enqueue(p->plugin, NULL, bufs, 1, p->scratch_device, p->scratch_shape, 1);
    else if (p->enqueue_fn)
        rc = p->enqueue_fn(NULL, bufs, 1, p->scratch_device, p->scratch_shape, 1);
    if (rc != 0) {
        GST_WARNING("nvinfer: HIP plugin enqueue failed");
        return FALSE;
    }
    if (p->mgx_prog)
        (void)run_mgx(p);
    return TRUE;
}
