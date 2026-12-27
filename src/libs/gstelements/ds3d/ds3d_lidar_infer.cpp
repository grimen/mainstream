/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* mainstream change: run the pinned PointPillars ONNX on the datamap
 * the lidar loader attached, then keep boxes with the sample's 9-float rule
 * (score - threshold > 1e-6) and ParseCustomBatchedNMS. */
#include <dlfcn.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#if __has_include(<migraphx/migraphx.h>)
#define DS3D_HAVE_MIGRAPHX 1
#include <migraphx/migraphx.h>
#endif

#include <gst/gst.h>

#include "ds3d_cfg.h"

#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/impl/impl_frames.h>
#include <ds3d/gst/nvds3d_meta.h>

#include "lidar_postprocess.hpp"

#ifdef DS3D_HAVE_MIGRAPHX
namespace {

using ParseOnnx = migraphx_status (*)(migraphx_program_t *, const char *, migraphx_onnx_options_t);
using OptsCreate = migraphx_status (*)(migraphx_onnx_options_t *);
using OptsDestroy = migraphx_status (*)(migraphx_onnx_options_t);
using CoptsCreate = migraphx_status (*)(migraphx_compile_options_t *);
using CoptsDestroy = migraphx_status (*)(migraphx_compile_options_t);
using CoptsOffload = migraphx_status (*)(migraphx_compile_options_t, bool);
using TargetCreate = migraphx_status (*)(migraphx_target_t *, const char *);
using TargetDestroy = migraphx_status (*)(migraphx_target_t);
using ProgCompile = migraphx_status (*)(migraphx_program_t, migraphx_target_t,
                                        migraphx_compile_options_t);
using ProgDestroy = migraphx_status (*)(migraphx_program_t);
using ShapeCreate = migraphx_status (*)(migraphx_shape_t *, migraphx_shape_datatype_t, size_t *,
                                        size_t);
using ShapeDestroy = migraphx_status (*)(migraphx_shape_t);
using ArgCreate = migraphx_status (*)(migraphx_argument_t *, const_migraphx_shape_t, void *);
using ArgDestroy = migraphx_status (*)(migraphx_argument_t);
using ArgBuffer = migraphx_status (*)(char **, const_migraphx_argument_t);
using ArgShape = migraphx_status (*)(const_migraphx_shape_t *, const_migraphx_argument_t);
using ParamsCreate = migraphx_status (*)(migraphx_program_parameters_t *);
using ParamsDestroy = migraphx_status (*)(migraphx_program_parameters_t);
using ParamsAdd = migraphx_status (*)(migraphx_program_parameters_t, const char *,
                                      const_migraphx_argument_t);
using Run = migraphx_status (*)(migraphx_arguments_t *, migraphx_program_t,
                                migraphx_program_parameters_t);
using ArgsDestroy = migraphx_status (*)(migraphx_arguments_t);
using ArgsSize = migraphx_status (*)(size_t *, migraphx_arguments_t);
using ArgsGet = migraphx_status (*)(const_migraphx_argument_t *, migraphx_arguments_t, size_t);
using ShapeType = migraphx_status (*)(migraphx_shape_datatype_t *, const_migraphx_shape_t);
using ShapeBytes = migraphx_status (*)(size_t *, const_migraphx_shape_t);

struct Mgx {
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
    ShapeType shape_type = nullptr;
    ShapeBytes shape_bytes = nullptr;
    migraphx_program_t program = nullptr;
    std::string path;
};

Mgx *mgx()
{
    static Mgx self;
    return &self;
}

bool load_mgx(Mgx *api)
{
    if (api->lib)
        return api->parse != nullptr;
    const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                           "/opt/rocm/lib/libmigraphx_c.so.3", nullptr};
    for (int i = 0; cands[i] && !api->lib; ++i)
        api->lib = dlopen(cands[i], RTLD_NOW | RTLD_LOCAL);
    if (!api->lib)
        return false;
#define BIND(field, name) api->field = reinterpret_cast<decltype(api->field)>(dlsym(api->lib, name))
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
    BIND(shape_type, "migraphx_shape_type");
    BIND(shape_bytes, "migraphx_shape_bytes");
#undef BIND
    return api->parse && api->opts_create && api->compile && api->run && api->arg_create &&
           api->params_add;
}

bool ensure_program(Mgx *api, const std::string &path)
{
    if (api->program && api->path == path)
        return true;
    if (!load_mgx(api))
        return false;
    migraphx_onnx_options_t opts = nullptr;
    migraphx_compile_options_t copts = nullptr;
    migraphx_target_t target = nullptr;
    migraphx_program_t program = nullptr;
    bool ok = false;
    if (api->opts_create(&opts) != migraphx_status_success)
        goto done;
    if (api->parse(&program, path.c_str(), opts) != migraphx_status_success)
        goto done;
    if (api->copts_create(&copts) != migraphx_status_success)
        goto done;
    if (api->copts_offload(copts, true) != migraphx_status_success)
        goto done;
    if (api->target_create(&target, "gpu") != migraphx_status_success)
        goto done;
    if (api->compile(program, target, copts) != migraphx_status_success)
        goto done;
    if (api->program && api->prog_destroy)
        api->prog_destroy(api->program);
    api->program = program;
    api->path = path;
    program = nullptr;
    ok = true;
done:
    if (program && api->prog_destroy)
        api->prog_destroy(program);
    if (target && api->target_destroy)
        api->target_destroy(target);
    if (copts && api->copts_destroy)
        api->copts_destroy(copts);
    if (opts && api->opts_destroy)
        api->opts_destroy(opts);
    return ok;
}

std::string onnx_path(const GstNvDs3dCfg *cfg)
{
    std::string file = cfg->onnx_file;
    if (file.empty() || file[0] == '/')
        return file;
    std::string base = cfg->config_path;
    auto slash = base.find_last_of('/');
    if (slash == std::string::npos)
        return file;
    return base.substr(0, slash + 1) + file;
}

bool attach_boxes(ds3d::GuardDataMap &map, const float *rows, int count, float score_thresh)
{
    std::vector<Lidar3DBbox> kept;
    std::vector<Lidar3DBbox> raw;
    for (int i = 0; i < count; ++i) {
        const float *row = rows + i * 9;
        float score = row[8];
        if (score - score_thresh > 1e-6f) {
            raw.emplace_back(row[0], row[1], row[2], row[3], row[4], row[5], row[6],
                             static_cast<int>(row[7]), score);
        }
    }
    ParseCustomBatchedNMS(raw, 0.2f, kept, 4096);
    if (kept.empty())
        return false;
    const int n = static_cast<int>(kept.size());
    auto *bytes = new uint8_t[sizeof(Lidar3DBbox) * static_cast<size_t>(n)];
    std::memcpy(bytes, kept.data(), sizeof(Lidar3DBbox) * static_cast<size_t>(n));
    ds3d::Shape shape{3, {1, n, static_cast<int>(sizeof(Lidar3DBbox))}};
    ds3d::FrameGuard frame = ds3d::impl::WrapFrame<uint8_t, ds3d::FrameType::kCustom>(
        bytes, sizeof(Lidar3DBbox) * static_cast<size_t>(n), shape, ds3d::MemType::kCpu, 0,
        [bytes](void *) { delete[] bytes; });
    if (!ds3d::isGood(map.setGuardData(ds3d::kLidar3DBboxRawData, frame)))
        return false;
    std::printf("LIDAR_INFERENCE_INFER boxes=%d first_score=%.3f\n", n, kept[0].score);
    std::fflush(stdout);
    return true;
}

}  // namespace

extern "C" gboolean gst_nvds3d_lidar_infer(GstBuffer *buf, const GstNvDs3dCfg *cfg)
{
    if (!buf || !cfg || !cfg->onnx_file[0])
        return FALSE;
    const ds3d::abiRefDataMap *ref = nullptr;
    if (!ds3d::isGood(NvDs3D_Find1stDataMap(buf, ref)) || !ref)
        return FALSE;
    ds3d::GuardDataMap map(*ref);
    ds3d::FrameGuard points;
    if (!map.hasData(ds3d::kLidarXYZI) ||
        !ds3d::isGood(map.getGuardData(ds3d::kLidarXYZI, points)) || !points)
        return FALSE;
    const auto &shape = points->shape();
    if (shape.numDims != 2 || shape.d[0] != 204800 || shape.d[1] != 4)
        return FALSE;
    if (!ds3d::isCpuMem(points->memType()) || !points->base())
        return FALSE;
    std::string model = onnx_path(cfg);
    Mgx *api = mgx();
    if (!ensure_program(api, model)) {
        g_printerr("lidar MIGraphX compile failed for %s (%s)\n", model.c_str(), dlerror());
        return FALSE;
    }
    std::vector<float> host(static_cast<size_t>(shape.d[0]) * 4);
    std::memcpy(host.data(), points->base(), host.size() * sizeof(float));
    int32_t num_points = shape.d[0];
    size_t point_lens[3] = {1, 204800, 4};
    size_t count_lens[1] = {1};
    migraphx_shape_t point_shape = nullptr;
    migraphx_shape_t count_shape = nullptr;
    migraphx_argument_t point_arg = nullptr;
    migraphx_argument_t count_arg = nullptr;
    migraphx_program_parameters_t params = nullptr;
    migraphx_arguments_t outputs = nullptr;
    bool ok = false;
    std::vector<float> boxes;
    int box_count = 0;
    if (api->shape_create(&point_shape, migraphx_shape_float_type, point_lens, 3) !=
        migraphx_status_success)
        goto done;
    if (api->shape_create(&count_shape, migraphx_shape_int32_type, count_lens, 1) !=
        migraphx_status_success)
        goto done;
    if (api->arg_create(&point_arg, point_shape, host.data()) != migraphx_status_success)
        goto done;
    if (api->arg_create(&count_arg, count_shape, &num_points) != migraphx_status_success)
        goto done;
    if (api->params_create(&params) != migraphx_status_success)
        goto done;
    if (api->params_add(params, "points", point_arg) != migraphx_status_success)
        goto done;
    if (api->params_add(params, "num_points", count_arg) != migraphx_status_success)
        goto done;
    if (api->run(&outputs, api->program, params) != migraphx_status_success)
        goto done;
    {
        size_t nout = 0;
        if (api->args_size(&nout, outputs) != migraphx_status_success)
            goto done;
        for (size_t i = 0; i < nout; ++i) {
            const_migraphx_argument_t arg = nullptr;
            const_migraphx_shape_t oshape = nullptr;
            migraphx_shape_datatype_t dtype = migraphx_shape_tuple_type;
            char *raw = nullptr;
            size_t bytes = 0;
            if (api->args_get(&arg, outputs, i) != migraphx_status_success)
                goto done;
            if (api->arg_shape(&oshape, arg) != migraphx_status_success)
                goto done;
            if (api->shape_type(&dtype, oshape) != migraphx_status_success)
                goto done;
            if (api->shape_bytes(&bytes, oshape) != migraphx_status_success)
                goto done;
            if (api->arg_buffer(&raw, arg) != migraphx_status_success || !raw)
                goto done;
            if (dtype == migraphx_shape_float_type) {
                boxes.resize(bytes / sizeof(float));
                std::memcpy(boxes.data(), raw, bytes);
            }
            else if (dtype == migraphx_shape_int32_type && bytes >= sizeof(int32_t)) {
                std::memcpy(&box_count, raw, sizeof(int32_t));
            }
        }
    }
    if (box_count <= 0 || boxes.size() < static_cast<size_t>(box_count) * 9)
        goto done;
    ok = attach_boxes(map, boxes.data(), box_count, cfg->score_thresh);
done:
    if (outputs && api->args_destroy)
        api->args_destroy(outputs);
    if (params && api->params_destroy)
        api->params_destroy(params);
    if (point_arg && api->arg_destroy)
        api->arg_destroy(point_arg);
    if (count_arg && api->arg_destroy)
        api->arg_destroy(count_arg);
    if (point_shape && api->shape_destroy)
        api->shape_destroy(point_shape);
    if (count_shape && api->shape_destroy)
        api->shape_destroy(count_shape);
    return ok ? TRUE : FALSE;
}
#else
/* Built without ROCm: an onnx_file cannot run, so the filter reports failure. */
extern "C" gboolean gst_nvds3d_lidar_infer(GstBuffer *buf, const GstNvDs3dCfg *cfg)
{
    if (buf && cfg && cfg->onnx_file[0])
        g_printerr("lidar inference needs MIGraphX; this build has none\n");
    return FALSE;
}
#endif
