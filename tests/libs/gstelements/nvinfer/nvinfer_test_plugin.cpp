/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fixture custom-lib for IPlugin stand-in (issue #190). Exports
 * NvDsInferPluginFactoryRuntimeGet with a HIP vtable (not TensorRT),
 * NvDsInferHipPluginEnqueue, NvDsInferInitializeInputLayers, and registers
 * MIGraphX experimental custom op nvinfer_iplugin (dlopen libmigraphx_c).
 */
#include "nvinfer_plugin_abi.h"
#include "nvinfer_test_plugin_expect.h"

#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <stdexcept>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <vector>

static std::atomic<int> g_enqueue_hits{0};
static std::atomic<int> g_mgx_hits{0};
static std::atomic<int> g_init_hits{0};
/* Test controls let the same custom library exercise the public callback contract. */
static std::atomic<int> g_mode{0};
static std::atomic<int> g_destroy_hits{0};
static std::atomic<int> g_last_device{-1};
static std::atomic<int> g_last_elements{0};

#ifdef MAINSTREAM_HAVE_HIP
extern "C" int nvinfer_test_plugin_hip_enqueue(float *dev, int n, float scale, void *stream);
extern "C" int nvinfer_test_plugin_hip_present(void);
#else
static int nvinfer_test_plugin_hip_enqueue(float *dev, int n, float scale, void *stream)
{
    (void)dev;
    (void)n;
    (void)scale;
    (void)stream;
    return -1;
}
static int nvinfer_test_plugin_hip_present(void)
{
    return 0;
}
#endif

static void host_scale(float *p, int n, float s)
{
    if (!p)
        return;
    for (int i = 0; i < n; i++)
        p[i] *= s;
}

static int run_enqueue(void *stream, void *const *bufs, int nbufs, int device, const int64_t *shape,
                       int32_t ndim)
{
    int n = 1;
    float *p;
    if (!bufs || nbufs < 1 || !bufs[0])
        return -1;
    if (shape && ndim > 0) {
        n = 1;
        for (int32_t i = 0; i < ndim; i++)
            n *= shape[i] > 0 ? (int)shape[i] : 1;
    }
    g_last_device.store(device, std::memory_order_relaxed);
    g_last_elements.store(n, std::memory_order_relaxed);
    if (g_mode.load(std::memory_order_relaxed) == 2)
        return -1;
    if (g_mode.load(std::memory_order_relaxed) == 8)
        throw std::runtime_error("enqueue callback failure");
    p = (float *)bufs[0];
    if (device && nvinfer_test_plugin_hip_present()) {
        if (nvinfer_test_plugin_hip_enqueue(p, n, g_mode.load() == 1 ? 2.f : 1.f, stream) != 0)
            return -1;
    }
    else
        host_scale(p, n, g_mode.load() == 1 ? 2.f : 1.f);
    g_enqueue_hits.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

static int plugin_enqueue(NvDsInferHipPlugin *self, void *stream, void *const *bufs, int nbufs,
                          int device, const int64_t *shape, int32_t ndim)
{
    (void)self;
    return run_enqueue(stream, bufs, nbufs, device, shape, ndim);
}

static NvDsInferHipPlugin g_plugin = {NVINFER_HIP_PLUGIN_ABI, plugin_enqueue};

struct DynamicFactory {
    NvDsInferHipPluginFactory factory;
    NvDsInferHipPlugin plugin;
};

static NvDsInferHipPlugin *factory_create(NvDsInferHipPluginFactory *self, const char *name);
static NvDsInferHipPluginFactory g_factory = {NVINFER_HIP_PLUGIN_ABI, factory_create};

static NvDsInferHipPlugin *factory_create(NvDsInferHipPluginFactory *self, const char *name)
{
    (void)name;
    if (g_mode.load(std::memory_order_relaxed) == 10)
        throw std::runtime_error("create callback failure");
    if (self != &g_factory)
        return &((DynamicFactory *)self)->plugin;
    return &g_plugin;
}

extern "C" bool NvDsInferPluginFactoryRuntimeGet(NvDsInferHipPluginFactory **pluginFactory)
{
    if (!pluginFactory)
        return false;
    int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == 6)
        return false;
    if (mode == 12)
        throw std::runtime_error("get callback failure");
    if (mode == 5 || mode == 7 || mode == 11) {
        void *mem = mmap(NULL, sizeof(DynamicFactory), PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED)
            return false;
        DynamicFactory *dyn = (DynamicFactory *)mem;
        dyn->factory = {mode == 7 ? 99 : NVINFER_HIP_PLUGIN_ABI, factory_create};
        dyn->plugin = {mode == 11 ? 99 : NVINFER_HIP_PLUGIN_ABI, plugin_enqueue};
        *pluginFactory = &dyn->factory;
        return true;
    }
    *pluginFactory = &g_factory;
    return true;
}

extern "C" void NvDsInferPluginFactoryRuntimeDestroy(NvDsInferHipPluginFactory *pluginFactory)
{
    g_destroy_hits.fetch_add(1, std::memory_order_relaxed);
    if (pluginFactory && pluginFactory != &g_factory)
        munmap(pluginFactory, sizeof(DynamicFactory));
    if (g_mode.load(std::memory_order_relaxed) == 13)
        throw std::runtime_error("destroy callback failure");
}

extern "C" int NvDsInferHipPluginEnqueue(void *stream, void *const *bufs, int nbufs, int device,
                                         const int64_t *shape, int32_t ndim)
{
    return run_enqueue(stream, bufs, nbufs, device, shape, ndim);
}

extern "C" bool
NvDsInferInitializeInputLayers(std::vector<NvDsInferLayerInfo> const &inputLayersInfo,
                               NvDsInferNetworkInfo const &networkInfo, unsigned int maxBatchSize)
{
    (void)inputLayersInfo;
    (void)networkInfo;
    (void)maxBatchSize;
    g_init_hits.fetch_add(1, std::memory_order_relaxed);
    if (g_mode.load(std::memory_order_relaxed) == 9)
        throw std::runtime_error("initialize callback failure");
    return g_mode.load(std::memory_order_relaxed) != 3;
}

extern "C" void nvinfer_test_plugin_set_mode(int mode)
{
    g_mode.store(mode, std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_destroy_hits(void)
{
    return g_destroy_hits.load(std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_last_device(void)
{
    return g_last_device.load(std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_last_elements(void)
{
    return g_last_elements.load(std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_enqueue_hits(void)
{
    return g_enqueue_hits.load(std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_mgx_hits(void)
{
    return g_mgx_hits.load(std::memory_order_relaxed);
}

extern "C" int nvinfer_test_plugin_init_hits(void)
{
    return g_init_hits.load(std::memory_order_relaxed);
}

extern "C" void nvinfer_test_plugin_reset_hits(void)
{
    g_enqueue_hits.store(0, std::memory_order_relaxed);
    g_mgx_hits.store(0, std::memory_order_relaxed);
    g_init_hits.store(0, std::memory_order_relaxed);
    g_destroy_hits.store(0, std::memory_order_relaxed);
    g_last_device.store(-1, std::memory_order_relaxed);
    g_last_elements.store(0, std::memory_order_relaxed);
    g_mode.store(0, std::memory_order_relaxed);
}

/* ---- MIGraphX experimental custom op (dlopen, not linked) ---------------- */

typedef int (*mgx_create_op)(void **, void *, void *, void *, const char *, const char *);
typedef int (*mgx_set_fn)(void *, void *);
typedef int (*mgx_reg)(void *);
typedef int (*mgx_destroy)(void *);
typedef int (*mgx_shapes_get)(const void **, void *, size_t);
typedef int (*mgx_shape_assign)(void *, const void *);
typedef int (*mgx_args_get)(const void **, void *, size_t);
typedef int (*mgx_arg_assign)(void *, const void *);

struct MgxReg {
    void *h;
    mgx_create_op create;
    mgx_set_fn set_compute;
    mgx_set_fn set_compute_shape;
    mgx_set_fn set_output_alias;
    mgx_set_fn set_offload;
    mgx_reg register_op;
    mgx_destroy destroy;
    mgx_shapes_get shapes_get;
    mgx_shape_assign shape_assign;
    mgx_args_get args_get;
    mgx_arg_assign arg_assign;
    int (*arg_buffer)(char **, const void *);
    int (*arg_shape)(const void **, const void *);
    int (*shape_elements)(size_t *, const void *);
    int (*shape_create)(void **, int, size_t *, size_t);
    int (*shape_destroy)(void *);
    int (*arg_create)(void **, const void *, void *);
    int (*arg_destroy)(void *);
};

static MgxReg g_mgx;

static int mgx_copy(void **out, void *input)
{
    int *p = (int *)malloc(sizeof(int));
    if (!p)
        return 4;
    *p = input ? *(int *)input : 0;
    *out = p;
    return 0;
}

static int mgx_delete(void *input)
{
    free(input);
    return 0;
}

static int mgx_compute_shape(void *out, void *obj, char *emsg, size_t emsg_sz, void *inputs)
{
    const void *in0 = NULL;
    void *changed = NULL;
    (void)obj;
    (void)emsg;
    (void)emsg_sz;
    if (!g_mgx.shapes_get || !g_mgx.shape_assign || !out || !inputs)
        return 4;
    if (g_mgx.shapes_get(&in0, inputs, 0) != 0 || !in0)
        return 4;
    int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == 14) {
        size_t lengths[2] = {2, 2};
        int status = g_mgx.shape_create(&changed, 10, lengths, 2);
        if (status != 0 || !changed)
            return 4;
        status = g_mgx.shape_assign(out, changed);
        g_mgx.shape_destroy(changed);
        return status;
    }
    return g_mgx.shape_assign(out, in0);
}

static int mgx_compute(void *out, void *obj, char *emsg, size_t emsg_sz, void *ctx, void *output,
                       void *inputs)
{
    const void *in0 = NULL;
    const void *shape = NULL;
    char *buffer = NULL;
    size_t elements = 0;
    (void)obj;
    (void)emsg;
    (void)emsg_sz;
    (void)ctx;
    (void)output;
    if (!g_mgx.args_get || !g_mgx.arg_assign || !out || !inputs)
        return 4;
    if (g_mgx.args_get(&in0, inputs, 0) != 0 || !in0)
        return 4;
    int mode = g_mode.load(std::memory_order_relaxed);
    if (mode == 16)
        return 4;
    if (mode == 14) {
        void *changed = NULL, *arg = NULL;
        size_t lengths[2] = {2, 2};
        if (!g_mgx.arg_buffer || !g_mgx.arg_create || !g_mgx.arg_destroy ||
            g_mgx.arg_buffer(&buffer, in0) != 0 || !buffer)
            return 4;
        int status = g_mgx.shape_create(&changed, 10, lengths, 2);
        if (status != 0 || !changed)
            return 4;
        status = g_mgx.arg_create(&arg, changed, buffer);
        if (status == 0 && arg)
            status = g_mgx.arg_assign(out, arg);
        if (arg)
            g_mgx.arg_destroy(arg);
        g_mgx.shape_destroy(changed);
        return status;
    }
    if (g_mode.load(std::memory_order_relaxed) == 4) {
        if (!g_mgx.arg_buffer || !g_mgx.arg_shape || !g_mgx.shape_elements ||
            g_mgx.arg_shape(&shape, in0) != 0 || !shape ||
            g_mgx.shape_elements(&elements, shape) != 0 || g_mgx.arg_buffer(&buffer, in0) != 0 ||
            !buffer)
            return 4;
        float *values = (float *)buffer;
        for (size_t i = 0; i < elements; i++)
            values[i] *= 3.f;
    }
    if (g_mgx.arg_assign(out, in0) != 0)
        return 4;
    g_mgx_hits.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

static int mgx_output_alias(size_t *out, size_t *out_size, void *obj, char *emsg, size_t emsg_sz,
                            void *inputs)
{
    (void)out;
    (void)obj;
    (void)emsg;
    (void)emsg_sz;
    (void)inputs;
    if (out_size)
        *out_size = 0;
    return 0;
}

static int mgx_runs_offload(bool *out, void *obj, char *emsg, size_t emsg_sz)
{
    (void)obj;
    (void)emsg;
    (void)emsg_sz;
    if (out)
        *out = false;
    return 0;
}

static void *load_mgx_lib(void)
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

static void register_mgx_op(void)
{
    static int done;
    void *op = NULL;
    int dummy = 1;
    if (done)
        return;
    memset(&g_mgx, 0, sizeof g_mgx);
    g_mgx.h = load_mgx_lib();
    if (!g_mgx.h)
        return;
    g_mgx.create = (mgx_create_op)dlsym(g_mgx.h, "migraphx_experimental_custom_op_create");
    g_mgx.set_compute = (mgx_set_fn)dlsym(g_mgx.h, "migraphx_experimental_custom_op_set_compute");
    g_mgx.set_compute_shape =
        (mgx_set_fn)dlsym(g_mgx.h, "migraphx_experimental_custom_op_set_compute_shape");
    g_mgx.set_output_alias =
        (mgx_set_fn)dlsym(g_mgx.h, "migraphx_experimental_custom_op_set_output_alias");
    g_mgx.set_offload =
        (mgx_set_fn)dlsym(g_mgx.h, "migraphx_experimental_custom_op_set_runs_on_offload_target");
    g_mgx.register_op = (mgx_reg)dlsym(g_mgx.h, "migraphx_experimental_custom_op_register");
    g_mgx.destroy = (mgx_destroy)dlsym(g_mgx.h, "migraphx_experimental_custom_op_destroy");
    g_mgx.shapes_get = (mgx_shapes_get)dlsym(g_mgx.h, "migraphx_shapes_get");
    g_mgx.shape_assign = (mgx_shape_assign)dlsym(g_mgx.h, "migraphx_shape_assign_to");
    g_mgx.args_get = (mgx_args_get)dlsym(g_mgx.h, "migraphx_arguments_get");
    g_mgx.arg_assign = (mgx_arg_assign)dlsym(g_mgx.h, "migraphx_argument_assign_to");
    g_mgx.arg_buffer = (int (*)(char **, const void *))dlsym(g_mgx.h, "migraphx_argument_buffer");
    g_mgx.arg_shape =
        (int (*)(const void **, const void *))dlsym(g_mgx.h, "migraphx_argument_shape");
    g_mgx.shape_elements =
        (int (*)(size_t *, const void *))dlsym(g_mgx.h, "migraphx_shape_elements");
    g_mgx.shape_create =
        (int (*)(void **, int, size_t *, size_t))dlsym(g_mgx.h, "migraphx_shape_create");
    g_mgx.shape_destroy = (int (*)(void *))dlsym(g_mgx.h, "migraphx_shape_destroy");
    g_mgx.arg_create =
        (int (*)(void **, const void *, void *))dlsym(g_mgx.h, "migraphx_argument_create");
    g_mgx.arg_destroy = (int (*)(void *))dlsym(g_mgx.h, "migraphx_argument_destroy");
    if (!g_mgx.create || !g_mgx.set_compute || !g_mgx.set_compute_shape ||
        !g_mgx.set_output_alias || !g_mgx.set_offload || !g_mgx.register_op || !g_mgx.destroy ||
        !g_mgx.shape_create || !g_mgx.shape_destroy || !g_mgx.arg_create || !g_mgx.arg_destroy)
        return;
    if (g_mgx.create(&op, &dummy, (void *)mgx_copy, (void *)mgx_delete, "nvinfer_test_plugin",
                     NVINFER_TEST_PLUGIN_OP_NAME) != 0 ||
        !op)
        return;
    g_mgx.set_compute(op, (void *)mgx_compute);
    g_mgx.set_compute_shape(op, (void *)mgx_compute_shape);
    g_mgx.set_output_alias(op, (void *)mgx_output_alias);
    g_mgx.set_offload(op, (void *)mgx_runs_offload);
    if (g_mgx.register_op(op) == 0)
        done = 1;
    /* Keep the handle for process lifetime. Destroying after register leaves
     * the op map holding a custom_operation whose dtor crashes at exit. */
    (void)g_mgx.destroy;
}

__attribute__((constructor)) static void nvinfer_test_plugin_ctor(void)
{
    register_mgx_op();
}
