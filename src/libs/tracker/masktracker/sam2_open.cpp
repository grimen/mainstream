/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* mainstream change: open SAM2 image / memory / mask-decoder ONNX.
 * The shipped yml stays segmenterType 0. These graphs run only when the
 * acceptance pins MASKTRACKER_SAM2_*_ONNX. Each program is compiled once.
 * The memory-update counter increments only after memory program_run succeeds.
 * mainstream patch (patches/sam2-diagnostics.patch): report SAM2 model setup failures.
 */
#include "sam2_open.h"

#include <dlfcn.h>
#include <glib.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kFloat = 4; /* migraphx_shape_float_type (tuple, fp4x2, bool, half, float) */
constexpr int kEmb = 8;
constexpr int kMask = 8;

using Status = int;
using ParseOnnx = Status (*)(void **, const char *, void *);
using OptsCreate = Status (*)(void **);
using OptsDestroy = Status (*)(void *);
using CoptsCreate = Status (*)(void **);
using CoptsDestroy = Status (*)(void *);
using CoptsOffload = Status (*)(void *, bool);
using TargetCreate = Status (*)(void **, const char *);
using TargetDestroy = Status (*)(void *);
using ProgCompile = Status (*)(void *, void *, void *);
using ProgDestroy = Status (*)(void *);
using ShapeCreate = Status (*)(void **, int, size_t *, size_t);
using ShapeDestroy = Status (*)(void *);
using ArgCreate = Status (*)(void **, const void *, void *);
using ArgDestroy = Status (*)(void *);
using ArgBuffer = Status (*)(char **, const void *);
using ParamsCreate = Status (*)(void **);
using ParamsDestroy = Status (*)(void *);
using ParamsAdd = Status (*)(void *, const char *, const void *);
using Run = Status (*)(void **, void *, void *);
using ArgsDestroy = Status (*)(void *);
using ArgsSize = Status (*)(size_t *, void *);
using ArgsGet = Status (*)(const void **, void *, size_t);
using ShapeBytes = Status (*)(size_t *, const void *);
using ArgShape = Status (*)(const void **, const void *);

struct Api {
    void *lib = nullptr;
    ParseOnnx parse = nullptr;
    OptsCreate opts_create = nullptr;
    OptsDestroy opts_destroy = nullptr;
    CoptsCreate copts_create = nullptr;
    CoptsDestroy copts_destroy = nullptr;
    CoptsOffload copts_offload = nullptr;
    TargetCreate target_create = nullptr;
    TargetDestroy target_destroy = nullptr;
    ProgCompile compile = nullptr;
    ProgDestroy prog_destroy = nullptr;
    ShapeCreate shape_create = nullptr;
    ShapeDestroy shape_destroy = nullptr;
    ArgCreate arg_create = nullptr;
    ArgDestroy arg_destroy = nullptr;
    ArgBuffer arg_buffer = nullptr;
    ArgShape arg_shape = nullptr;
    ParamsCreate params_create = nullptr;
    ParamsDestroy params_destroy = nullptr;
    ParamsAdd params_add = nullptr;
    Run run = nullptr;
    ArgsDestroy args_destroy = nullptr;
    ArgsSize args_size = nullptr;
    ArgsGet args_get = nullptr;
    ShapeBytes shape_bytes = nullptr;
};

struct Graph {
    void *program = nullptr;
    const char *input = nullptr;
    int out_floats = 0;
};

Api g_api;
Graph g_image;
Graph g_memory;
Graph g_decoder;
std::vector<float> g_mem(kEmb, 0.f);
int g_updates = 0;
int g_state = 0; /* 0 unknown, 1 inactive, 2 ready, -1 failed */
std::string g_path;
std::string g_sha;

bool load_api(void)
{
    if (g_api.lib)
        return g_api.parse != nullptr;
    const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                           "/opt/rocm/lib/libmigraphx_c.so.3", nullptr};
    for (int i = 0; cands[i] && !g_api.lib; ++i)
        g_api.lib = dlopen(cands[i], RTLD_NOW | RTLD_LOCAL);
    if (!g_api.lib)
        return false;
#define BIND(field, name)                                                                          \
    g_api.field = reinterpret_cast<decltype(g_api.field)>(dlsym(g_api.lib, name))
    BIND(parse, "migraphx_parse_onnx");
    BIND(opts_create, "migraphx_onnx_options_create");
    BIND(opts_destroy, "migraphx_onnx_options_destroy");
    BIND(copts_create, "migraphx_compile_options_create");
    BIND(copts_destroy, "migraphx_compile_options_destroy");
    BIND(copts_offload, "migraphx_compile_options_set_offload_copy");
    BIND(target_create, "migraphx_target_create");
    BIND(target_destroy, "migraphx_target_destroy");
    BIND(compile, "migraphx_program_compile");
    BIND(prog_destroy, "migraphx_program_destroy");
    BIND(shape_create, "migraphx_shape_create");
    BIND(shape_destroy, "migraphx_shape_destroy");
    BIND(arg_create, "migraphx_argument_create");
    BIND(arg_destroy, "migraphx_argument_destroy");
    BIND(arg_buffer, "migraphx_argument_buffer");
    BIND(arg_shape, "migraphx_argument_shape");
    BIND(params_create, "migraphx_program_parameters_create");
    BIND(params_destroy, "migraphx_program_parameters_destroy");
    BIND(params_add, "migraphx_program_parameters_add");
    BIND(run, "migraphx_program_run");
    BIND(args_destroy, "migraphx_arguments_destroy");
    BIND(args_size, "migraphx_arguments_size");
    BIND(args_get, "migraphx_arguments_get");
    BIND(shape_bytes, "migraphx_shape_bytes");
#undef BIND
    return g_api.parse && g_api.compile && g_api.run && g_api.arg_create && g_api.params_add &&
           g_api.arg_buffer && g_api.args_get;
}

bool compile_one(const char *path, Graph *graph)
{
    void *opts = nullptr;
    void *copts = nullptr;
    void *target = nullptr;
    void *program = nullptr;
    bool ok = false;
    if (!path || !path[0] || !graph || graph->program)
        return graph && graph->program;
    if (g_api.opts_create(&opts) != 0)
        goto done;
    if (g_api.parse(&program, path, opts) != 0)
        goto done;
    if (g_api.copts_create(&copts) != 0)
        goto done;
    if (g_api.copts_offload(copts, true) != 0)
        goto done;
    if (g_api.target_create(&target, "gpu") != 0)
        goto done;
    /* One compile. A second compile on this program asserts in MIGraphX 2.15. */
    if (g_api.compile(program, target, copts) != 0)
        goto done;
    graph->program = program;
    program = nullptr;
    ok = true;
done:
    if (program && g_api.prog_destroy)
        g_api.prog_destroy(program);
    if (target && g_api.target_destroy)
        g_api.target_destroy(target);
    if (copts && g_api.copts_destroy)
        g_api.copts_destroy(copts);
    if (opts && g_api.opts_destroy)
        g_api.opts_destroy(opts);
    if (!ok)
        fprintf(stderr, "SAM2 model compilation failed: %s\n", path ? path : "(null)");
    return ok;
}

bool run_graph(const Graph *graph, const float *input, int n_in, std::vector<float> *output)
{
    void *shape = nullptr;
    void *arg = nullptr;
    void *params = nullptr;
    void *outputs = nullptr;
    const void *out_arg = nullptr;
    const void *out_shape = nullptr;
    char *buf = nullptr;
    size_t bytes = 0;
    size_t nout = 0;
    size_t lens[2];
    bool ok = false;
    if (!graph || !graph->program || !input || n_in <= 0 || !output)
        return false;
    lens[0] = 1;
    lens[1] = (size_t)n_in;
    if (g_api.shape_create(&shape, kFloat, lens, 2) != 0)
        goto done;
    if (g_api.arg_create(&arg, shape, const_cast<float *>(input)) != 0)
        goto done;
    if (g_api.params_create(&params) != 0)
        goto done;
    if (g_api.params_add(params, graph->input, arg) != 0)
        goto done;
    if (g_api.run(&outputs, graph->program, params) != 0)
        goto done;
    if (g_api.args_size(&nout, outputs) != 0 || nout < 1)
        goto done;
    if (g_api.args_get(&out_arg, outputs, 0) != 0 || !out_arg)
        goto done;
    if (g_api.arg_shape(&out_shape, out_arg) != 0 || !out_shape)
        goto done;
    if (g_api.shape_bytes(&bytes, out_shape) != 0 || bytes < sizeof(float))
        goto done;
    if (g_api.arg_buffer(&buf, out_arg) != 0 || !buf)
        goto done;
    output->assign(bytes / sizeof(float), 0.f);
    memcpy(output->data(), buf, output->size() * sizeof(float));
    if ((int)output->size() < graph->out_floats)
        goto done;
    ok = true;
done:
    if (outputs && g_api.args_destroy)
        g_api.args_destroy(outputs);
    if (params && g_api.params_destroy)
        g_api.params_destroy(params);
    if (arg && g_api.arg_destroy)
        g_api.arg_destroy(arg);
    if (shape && g_api.shape_destroy)
        g_api.shape_destroy(shape);
    if (!ok)
        fprintf(stderr, "SAM2 graph execution failed: %s\n", graph ? graph->input : "(null)");
    return ok;
}

void identity_of_this_library(void)
{
    Dl_info info;
    gchar *contents = nullptr;
    gsize length = 0;
    GChecksum *sum;
    if (!g_path.empty())
        return;
    memset(&info, 0, sizeof info);
    if (dladdr(reinterpret_cast<const void *>(&sam2_open_prepare), &info) == 0 || !info.dli_fname)
        return;
    char resolved[4096];
    if (!realpath(info.dli_fname, resolved))
        return;
    g_path = resolved;
    if (!g_file_get_contents(resolved, &contents, &length, nullptr) || !contents)
        return;
    sum = g_checksum_new(G_CHECKSUM_SHA256);
    g_checksum_update(sum, reinterpret_cast<const guchar *>(contents), length);
    g_sha = g_checksum_get_string(sum);
    g_checksum_free(sum);
    g_free(contents);
}

void write_status(void)
{
    const char *path = g_getenv("MASKTRACKER_SAM2_STATUS");
    FILE *f;
    if (!path || !path[0] || g_path.empty() || g_sha.empty())
        return;
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f,
            "{\"backend\":\"MaskTracker/SAM2\",\"resolved_path\":\"%s\",\"sha256\":\"%s\","
            "\"sam2_memory_updates\":%d}\n",
            g_path.c_str(), g_sha.c_str(), g_updates);
    fclose(f);
}

const char *env_or_empty(const char *name)
{
    const char *v = g_getenv(name);
    return v ? v : "";
}

}  // namespace

int sam2_open_prepare(void)
{
    const char *image;
    const char *memory;
    const char *decoder;
    if (g_state == 2)
        return 1;
    if (g_state == 1)
        return 0;
    if (g_state < 0)
        return -1;
    image = env_or_empty("MASKTRACKER_SAM2_IMAGE_ONNX");
    memory = env_or_empty("MASKTRACKER_SAM2_MEMORY_ONNX");
    decoder = env_or_empty("MASKTRACKER_SAM2_DECODER_ONNX");
    if (!image[0] && !memory[0] && !decoder[0]) {
        g_state = 1;
        return 0;
    }
    if (!image[0] || !memory[0] || !decoder[0] || !load_api()) {
        g_state = -1;
        return -1;
    }
    g_image.input = "bbox";
    g_image.out_floats = kEmb;
    g_memory.input = "memory_in";
    g_memory.out_floats = kEmb;
    g_decoder.input = "memory";
    g_decoder.out_floats = kMask * kMask;
    if (!compile_one(image, &g_image) || !compile_one(memory, &g_memory) ||
        !compile_one(decoder, &g_decoder)) {
        g_state = -1;
        return -1;
    }
    identity_of_this_library();
    if (g_path.empty() || g_sha.empty()) {
        g_state = -1;
        return -1;
    }
    g_state = 2;
    return 1;
}

int sam2_open_active(void)
{
    return g_state == 2;
}

int sam2_open_segment(float x, float y, float w, float h, float *mask, uint32_t allocated,
                      uint32_t *mw, uint32_t *mh)
{
    float bbox[4];
    float packed[kEmb * 2];
    std::vector<float> embedding;
    std::vector<float> updated;
    std::vector<float> decoded;
    uint32_t width;
    uint32_t height;
    uint32_t row;
    uint32_t col;
    int positive = 0;
    if (sam2_open_prepare() != 1 || !sam2_open_active())
        return -1;
    if (!mask || !mw || !mh || !(w > 0.f) || !(h > 0.f) || !std::isfinite(x) || !std::isfinite(y))
        return -1;
    width = (uint32_t)std::lround(w);
    height = (uint32_t)std::lround(h);
    if (width < 1)
        width = 1;
    if (height < 1)
        height = 1;
    if (width > allocated / height)
        return -1;
    bbox[0] = x;
    bbox[1] = y;
    bbox[2] = w;
    bbox[3] = h;
    if (!run_graph(&g_image, bbox, 4, &embedding))
        return -1;
    memcpy(packed, g_mem.data(), sizeof(float) * kEmb);
    memcpy(packed + kEmb, embedding.data(), sizeof(float) * kEmb);
    if (!run_graph(&g_memory, packed, kEmb * 2, &updated))
        return -1;
    memcpy(g_mem.data(), updated.data(), sizeof(float) * kEmb);
    g_updates++;
    write_status();
    if (!run_graph(&g_decoder, g_mem.data(), kEmb, &decoded))
        return -1;
    for (int i = 0; i < kMask * kMask; ++i) {
        if (decoded[(size_t)i] > 0.5f)
            positive++;
    }
    if (positive <= 0) {
        fprintf(stderr, "SAM2 decoder returned an empty mask\n");
        return -1;
    }
    for (row = 0; row < height; ++row) {
        uint32_t sy = row * (uint32_t)kMask / height;
        if (sy >= (uint32_t)kMask)
            sy = (uint32_t)kMask - 1;
        for (col = 0; col < width; ++col) {
            uint32_t sx = col * (uint32_t)kMask / width;
            if (sx >= (uint32_t)kMask)
                sx = (uint32_t)kMask - 1;
            mask[(size_t)row * width + col] = decoded[(size_t)sy * kMask + sx];
        }
    }
    *mw = width;
    *mh = height;
    return 0;
}
