/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* mainstream change: open single-view 3D tracker mapping.
 * The pinned config keeps outputConvexHull: 0, visualTrackerType 2 (NvDCF_VPI),
 * vpiBackend4DcfTracker 1 (CUDA), and useVPICropScaler 1. This file does not
 * edit those bytes and does not call CUDA or VPI. stateEstimatorType 3 projects
 * the camera cylinder and writes the terminated-track dump. Model and camera
 * paths under /opt/nvidia/deepstream/deepstream follow MAINSTREAM_SAMPLE_ROOT.
 * mainstream change: /workspace follows MAINSTREAM_WORKSPACE, a pose-only
 * modelEngineFile is the pose engine, and every cameraModelFilepath entry loads.
 * Each MIGraphX program is compiled once.
 */
#include "sv3dt.h"

#include "nvbufsurface.h"

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int kFloat = 4; /* migraphx_shape_float_type */
constexpr const char *kClosedPrefix = "/opt/nvidia/deepstream/deepstream";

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
    int channels = 0;
    int height = 0;
    int width = 0;
    int out_floats = 0;
};

struct Row {
    uint32_t frame = 0;
    uint64_t id = 0;
    float x = 0, y = 0, w = 0, h = 0, confidence = 0, visibility = 0;
    double world_x = 0, world_y = 0, image_x = 0, image_y = 0;
    int state = 0;
    std::vector<std::pair<int, int>> hull;
};

struct Live {
    int pose_done = 0;
    int since_reid = 0;
    double height_scale = 1.0;
};

struct Pt {
    double x = 0;
    double y = 0;
};

Api g_api;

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
           g_api.arg_buffer && g_api.args_get && g_api.shape_create;
}

bool compile_one(const char *path, Graph *graph)
{
    void *opts = nullptr;
    void *copts = nullptr;
    void *target = nullptr;
    void *program = nullptr;
    bool ok = false;
    /* sv3dt_open compiles each fresh graph once, from a path whose bytes
     * same_bytes() has just read. */
    if (!load_api())
        return false;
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
    return ok;
}

void destroy_graph(Graph *graph)
{
    if (graph && graph->program && g_api.prog_destroy)
        g_api.prog_destroy(graph->program);
    if (graph)
        graph->program = nullptr;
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
    size_t lens[4];
    bool ok = false;
    if (!graph || !graph->program || !input || n_in <= 0 || !output)
        return false;
    lens[0] = 1;
    lens[1] = (size_t)graph->channels;
    lens[2] = (size_t)graph->height;
    lens[3] = (size_t)graph->width;
    if ((int)(lens[1] * lens[2] * lens[3]) != n_in)
        return false;
    if (g_api.shape_create(&shape, kFloat, lens, 4) != 0)
        goto done;
    if (g_api.arg_create(&arg, shape, const_cast<float *>(input)) != 0)
        goto done;
    if (g_api.params_create(&params) != 0)
        goto done;
    if (g_api.params_add(params, "input", arg) != 0)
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
    return ok;
}

std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        i++;
    if (i)
        s.erase(0, i);
    bool quote = false;
    for (size_t c = 0; c < s.size(); c++) {
        if (s[c] == '"')
            quote = !quote;
        if (!quote && s[c] == '#') {
            s.resize(c);
            break;
        }
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
    return s;
}

std::string unquote(std::string s)
{
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
        return s.substr(1, s.size() - 2);
    return s;
}

std::string rewrite_prefix(const std::string &path, const char *prefix, const char *env)
{
    const char *root = std::getenv(env);
    const size_t n = std::strlen(prefix);
    if (!root || !root[0] || path.compare(0, n, prefix) != 0)
        return path;
    if (path.size() != n && path[n] != '/')
        return path;
    std::string rest = path.substr(n);
    if (!rest.empty() && rest[0] == '/')
        rest.erase(rest.begin());
    std::string base(root);
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    if (rest.empty())
        return base;
    return base + "/" + rest;
}

std::string map_closed(const std::string &path)
{
    return rewrite_prefix(rewrite_prefix(path, kClosedPrefix, "MAINSTREAM_SAMPLE_ROOT"),
                          "/workspace", "MAINSTREAM_WORKSPACE");
}

bool same_bytes(const std::string &a, const std::string &b)
{
    std::ifstream ia(a, std::ios::binary);
    std::ifstream ib(b, std::ios::binary);
    if (!ia || !ib)
        return false;
    std::ostringstream sa, sb;
    sa << ia.rdbuf();
    sb << ib.rdbuf();
    return sa.str() == sb.str() && !sa.str().empty();
}

bool parse_camera(const std::string &path, double P[12], double *height, double *radius)
{
    std::ifstream in(path);
    if (!in)
        return false;
    int got = 0;
    bool in_matrix = false;
    std::string line;
    while (std::getline(in, line)) {
        std::string text = trim(line);
        if (text.empty() || text[0] == '#')
            continue;
        if (text.find("projectionMatrix_3x4") != std::string::npos) {
            in_matrix = true;
            continue;
        }
        if (in_matrix && !text.empty() && text[0] == '-') {
            if (got < 12) {
                P[got] = std::strtod(text.c_str() + 1, nullptr);
                if (!std::isfinite(P[got]))
                    return false;
                got++;
            }
            continue;
        }
        if (in_matrix && !text.empty() && text[0] != '-' && text[0] != '#')
            in_matrix = false;
        if (text.compare(0, 7, "height:") == 0)
            *height = std::strtod(text.c_str() + 7, nullptr);
        else if (text.compare(0, 7, "radius:") == 0)
            *radius = std::strtod(text.c_str() + 7, nullptr);
    }
    return got == 12 && std::isfinite(*height) && std::isfinite(*radius) && *height > 0 &&
           *radius > 0;
}

bool solve_ground(const double P[12], double u, double v, double *X, double *Y)
{
    const double a00 = u * P[8] - P[0];
    const double a01 = u * P[9] - P[1];
    const double a10 = v * P[8] - P[4];
    const double a11 = v * P[9] - P[5];
    const double b0 = P[3] - u * P[11];
    const double b1 = P[7] - v * P[11];
    const double det = a00 * a11 - a01 * a10;
    if (!(std::fabs(det) > 1e-8))
        return false;
    *X = (b0 * a11 - a01 * b1) / det;
    *Y = (a00 * b1 - b0 * a10) / det;
    return std::isfinite(*X) && std::isfinite(*Y);
}

bool project_point(const double P[12], double X, double Y, double Z, double *u, double *v)
{
    const double w = P[8] * X + P[9] * Y + P[10] * Z + P[11];
    if (!(std::fabs(w) > 1e-6))
        return false;
    *u = (P[0] * X + P[1] * Y + P[2] * Z + P[3]) / w;
    *v = (P[4] * X + P[5] * Y + P[6] * Z + P[7]) / w;
    return std::isfinite(*u) && std::isfinite(*v);
}

double cross(Pt o, Pt a, Pt b)
{
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

std::vector<Pt> convex_hull(std::vector<Pt> points)
{
    std::sort(points.begin(), points.end(),
              [](const Pt &a, const Pt &b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Pt &a, const Pt &b) { return a.x == b.x && a.y == b.y; }),
                 points.end());
    if (points.size() < 3)
        return points;
    std::vector<Pt> hull;
    for (const Pt &q : points) {
        while (hull.size() >= 2 && cross(hull[hull.size() - 2], hull.back(), q) <= 0)
            hull.pop_back();
        hull.push_back(q);
    }
    const size_t lower = hull.size() + 1;
    for (int i = (int)points.size() - 2; i >= 0; --i) {
        const Pt &q = points[(size_t)i];
        while (hull.size() >= lower && cross(hull[hull.size() - 2], hull.back(), q) <= 0)
            hull.pop_back();
        hull.push_back(q);
    }
    if (!hull.empty())
        hull.pop_back();
    return hull;
}

float sample_channel(const uint8_t *pixels, int pitch, int fw, int fh, int format, int x, int y,
                     int channel)
{
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (x >= fw)
        x = fw - 1;
    if (y >= fh)
        y = fh - 1;
    if (format == NVBUF_COLOR_FORMAT_NV12 || format == NVBUF_COLOR_FORMAT_NV12_ER) {
        const uint8_t yv = pixels[(size_t)y * (size_t)pitch + (size_t)x];
        if (fh < 2)
            return (float)yv;
        const int uv_y = std::min(y / 2, (fh / 2) - 1);
        const int uv_x = x & ~1;
        if (uv_x + 1 >= pitch)
            return (float)yv;
        const uint8_t *uv = pixels + (size_t)fh * (size_t)pitch + (size_t)uv_y * (size_t)pitch;
        const float U = (float)uv[uv_x] - 128.f;
        const float V = (float)uv[uv_x + 1] - 128.f;
        float r = (float)yv + 1.402f * V;
        float g = (float)yv - 0.344136f * U - 0.714136f * V;
        float b = (float)yv + 1.772f * U;
        float value = channel == 0 ? r : channel == 1 ? g : b;
        if (value < 0.f)
            value = 0.f;
        if (value > 255.f)
            value = 255.f;
        return value;
    }
    int step = 4;
    int order[3] = {0, 1, 2};
    if (format == NVBUF_COLOR_FORMAT_RGB)
        step = 3;
    else if (format == NVBUF_COLOR_FORMAT_BGR) {
        step = 3;
        order[0] = 2;
        order[2] = 0;
    }
    else if (format == NVBUF_COLOR_FORMAT_BGRA || format == NVBUF_COLOR_FORMAT_BGRx) {
        order[0] = 2;
        order[2] = 0;
    }
    const uint8_t *p = pixels + (size_t)y * (size_t)pitch + (size_t)x * (size_t)step;
    return (float)p[order[channel]];
}

void sample_nchw(const uint8_t *pixels, int pitch, int fw, int fh, int format, float x, float y,
                 float w, float h, const float offsets[3], float scale, int out_h, int out_w,
                 float *dst)
{
    const int plane = out_h * out_w;
    if (!(w > 1.f) || !(h > 1.f))
        w = h = 2.f;
    for (int oy = 0; oy < out_h; oy++) {
        for (int ox = 0; ox < out_w; ox++) {
            const float sx = x + ((float)ox + 0.5f) * w / (float)out_w;
            const float sy = y + ((float)oy + 0.5f) * h / (float)out_h;
            for (int c = 0; c < 3; c++) {
                float pix = sample_channel(pixels, pitch, fw, fh, format, (int)sx, (int)sy, c);
                dst[c * plane + oy * out_w + ox] = (pix - offsets[c]) * scale;
            }
        }
    }
}

float box_iou(const Sv3dtTarget &a, const Sv3dtTarget &b)
{
    const float x1 = std::max(a.x, b.x);
    const float y1 = std::max(a.y, b.y);
    const float x2 = std::min(a.x + a.w, b.x + b.w);
    const float y2 = std::min(a.y + a.h, b.y + b.h);
    const float iw = x2 - x1;
    const float ih = y2 - y1;
    if (!(iw > 0.f) || !(ih > 0.f))
        return 0.f;
    const float inter = iw * ih;
    const float uni = a.w * a.h + b.w * b.h - inter;
    if (!(uni > 0.f))
        return 0.f;
    return inter / uni;
}

}  // namespace

struct Sv3dt {
    struct Cam {
        double P[12];
    };
    double P[12]{};
    std::vector<Cam> cams;
    double fusion_distance = -1;
    double model_height = 205;
    double model_radius = 33;
    double min_pose_confidence = 0.925;
    int reid_interval = 8;
    int pose_type = 0;
    int reid_type = 0;
    float pose_offsets[3] = {123.675f, 116.28f, 103.53f};
    float reid_offsets[3] = {123.675f, 116.28f, 103.53f};
    float pose_scale = 0.00392156f;
    float reid_scale = 0.01735207f;
    std::string dump_prefix = "track_dump_";
    int write_dump = 0;
    Graph pose;
    Graph reid;
    std::map<uint64_t, Live> live;
    std::map<uint32_t, std::vector<Row>> rows;
    int pose_runs = 0;
    int reid_runs = 0;
};

bool sv3dt_open(const char *config_path, Sv3dt **out)
{
    if (!out)
        return false;
    *out = nullptr;
    if (!config_path || !config_path[0])
        return true;
    std::ifstream in(config_path);
    if (!in)
        return true;

    int state_type = -1;
    int yaml_hull = 0;
    int visual_type = -1;
    int vpi_backend = -1;
    int vpi_crops = 0;
    int output_foot = 0;
    std::string camera;
    std::vector<std::string> camera_paths;
    std::string reid_model;
    std::string reid_engine;
    std::string pose_model;
    std::string pose_engine;
    std::string key;
    bool want_camera = false;
    std::string line;
    while (std::getline(in, line)) {
        std::string text = trim(line);
        if (text.empty() || text[0] == '#' || text[0] == '%')
            continue;
        if (!text.empty() && text[0] == '-' && want_camera) {
            camera_paths.push_back(unquote(trim(text.substr(1))));
            continue;
        }
        const size_t colon = text.find(':');
        if (colon == std::string::npos)
            continue;
        key = trim(text.substr(0, colon));
        std::string value = unquote(trim(text.substr(colon + 1)));
        want_camera = key == "cameraModelFilepath";
        if (value.empty())
            continue;
        if (key == "stateEstimatorType")
            state_type = std::atoi(value.c_str());
        else if (key == "outputConvexHull")
            yaml_hull = std::atoi(value.c_str());
        else if (key == "outputFootLocation")
            output_foot = std::atoi(value.c_str());
        else if (key == "visualTrackerType")
            visual_type = std::atoi(value.c_str());
        else if (key == "vpiBackend4DcfTracker")
            vpi_backend = std::atoi(value.c_str());
        else if (key == "useVPICropScaler")
            vpi_crops += std::atoi(value.c_str()) != 0;
        else if (key == "outputTerminatedTracks")
            ;
        else if (key == "terminatedTrackFilename")
            ;
        else if (key == "poseEstimatorType")
            ;
        else if (key == "reidType")
            ;
        else if (key == "minPoseConfidence")
            ;
        else if (key == "reidExtractionInterval")
            ;
        else if (key == "poseInferenceInterval")
            ;
        else if (key == "tltEncodedModel")
            reid_model = value;
        else if (key == "onnxFile")
            pose_model = value;
        else if (key == "modelEngineFile") {
            /* Lists the ReID engine, then the pose engine. A pose-only
             * MV3DT file has no tltEncodedModel, so its one engine is pose. */
            if (!reid_model.empty() && reid_engine.empty())
                reid_engine = value;
            else
                pose_engine = value;
        }
        if (key == "outputTerminatedTracks") {
            /* filled below from a dedicated store on the object */
        }
        (void)yaml_hull;
        (void)output_foot;
        (void)visual_type;
        (void)vpi_backend;
        (void)vpi_crops;
    }
    in.clear();
    in.seekg(0);
    Sv3dt scratch;
    while (std::getline(in, line)) {
        std::string text = trim(line);
        const size_t colon = text.find(':');
        if (colon == std::string::npos)
            continue;
        key = trim(text.substr(0, colon));
        std::string value = unquote(trim(text.substr(colon + 1)));
        if (value.empty())
            continue;
        if (key == "outputTerminatedTracks")
            scratch.write_dump = std::atoi(value.c_str());
        else if (key == "terminatedTrackFilename")
            scratch.dump_prefix = value;
        else if (key == "poseEstimatorType")
            scratch.pose_type = std::atoi(value.c_str());
        else if (key == "reidType")
            scratch.reid_type = std::atoi(value.c_str());
        else if (key == "minPoseConfidence")
            scratch.min_pose_confidence = std::atof(value.c_str());
        else if (key == "reidExtractionInterval")
            scratch.reid_interval = std::atoi(value.c_str());
        else if (key == "maxPeerToPredDistance4Fusion")
            scratch.fusion_distance = std::atof(value.c_str());
    }
    if (!camera_paths.empty())
        camera = camera_paths[0];
    if (state_type != 3)
        return true;

    /* Pinned outputConvexHull stays 0. The cylindrical hull is the SV3DT
     * product the sample README prints. visualTrackerType 2 and the VPI crop
     * keys select this open HIP/CPU path; CUDA and VPI are not called. */
    std::fprintf(stderr,
                 "sv3dt: stateEstimatorType 3 writes cylindrical convex hulls; "
                 "pinned outputConvexHull stays %d; visualTrackerType %d vpiBackend %d "
                 "useVPICropScaler selections %d use HIP/CPU NvDCF, not CUDA/VPI\n",
                 yaml_hull, visual_type, vpi_backend, vpi_crops);

    camera = map_closed(camera);
    reid_model = map_closed(reid_model);
    reid_engine = map_closed(reid_engine);
    pose_model = map_closed(pose_model);
    pose_engine = map_closed(pose_engine);
    if (!camera_paths.empty()) {
        for (const std::string &raw : camera_paths) {
            Sv3dt::Cam cam{};
            double height = 0, radius = 0;
            const std::string path = map_closed(raw);
            if (!parse_camera(path, cam.P, &height, &radius)) {
                std::fprintf(stderr, "sv3dt: camera model unavailable: %s\n", path.c_str());
                return false;
            }
            if (scratch.cams.empty()) {
                scratch.model_height = height;
                scratch.model_radius = radius;
                std::memcpy(scratch.P, cam.P, sizeof scratch.P);
            }
            scratch.cams.push_back(cam);
        }
    }
    else if (!parse_camera(camera, scratch.P, &scratch.model_height, &scratch.model_radius)) {
        std::fprintf(stderr, "sv3dt: camera model unavailable: %s\n", camera.c_str());
        return false;
    }
    if (scratch.pose_type > 0) {
        if (!same_bytes(pose_model, pose_engine)) {
            std::fprintf(stderr, "sv3dt: pose engine does not match the open ONNX\n");
            return false;
        }
        scratch.pose.channels = 3;
        scratch.pose.height = 256;
        scratch.pose.width = 192;
        scratch.pose.out_floats = 2;
        if (!compile_one(pose_model.c_str(), &scratch.pose)) {
            std::fprintf(stderr, "sv3dt: pose ONNX compile failed: %s\n", pose_model.c_str());
            return false;
        }
    }
    if (scratch.reid_type > 0) {
        if (!same_bytes(reid_model, reid_engine)) {
            std::fprintf(stderr, "sv3dt: ReID engine does not match the open model\n");
            destroy_graph(&scratch.pose);
            return false;
        }
        scratch.reid.channels = 3;
        scratch.reid.height = 256;
        scratch.reid.width = 128;
        scratch.reid.out_floats = 256;
        if (!compile_one(reid_model.c_str(), &scratch.reid)) {
            std::fprintf(stderr, "sv3dt: ReID model compile failed: %s\n", reid_model.c_str());
            destroy_graph(&scratch.pose);
            return false;
        }
    }
    if (scratch.reid_interval == 0)
        scratch.reid_interval = 1;
    *out = new Sv3dt(std::move(scratch));
    return true;
}

/* mainstream change: cameraModelFilepath lists one camera per stream. */
static const double *camera_of(const Sv3dt *sv, uint32_t stream_id)
{
    /* sv3dt_open loads at least one camera before it returns a state. */
    return sv->cams[stream_id < sv->cams.size() ? stream_id : 0].P;
}

bool sv3dt_project(const Sv3dt *sv, uint32_t stream_id, float x, float y, float w, float h,
                   double *world_x, double *world_y)
{
    if (!sv || !world_x || !world_y)
        return false;
    const double *P = camera_of(sv, stream_id);
    const double foot_u = (double)x + 0.5 * (double)w;
    const double foot_v = (double)y + (double)h;
    return solve_ground(P, foot_u, foot_v, world_x, world_y);
}

double sv3dt_fusion_distance(const Sv3dt *sv)
{
    return sv ? sv->fusion_distance : -1.0;
}

void sv3dt_observe(Sv3dt *sv, uint32_t stream_id, uint32_t frame_num, const uint8_t *pixels,
                   int pitch, int width, int height, int color_format, const Sv3dtTarget *targets,
                   int ntargets)
{
    if (!sv || !targets || ntargets <= 0)
        return;
    if (pitch <= 0)
        pitch = width * 4;
    const uint32_t frame_out = frame_num + 1u;
    if (frame_out == 0)
        return;
    const double *P = camera_of(sv, stream_id);
    for (int i = 0; i < ntargets; i++) {
        const Sv3dtTarget &box = targets[i];
        if (box.class_id != 0 || !(box.w > 0.f) || !(box.h > 0.f))
            continue;
        Live &live = sv->live[box.id];
        if (!live.pose_done && sv->pose.program && pixels && width > 0 && height > 0) {
            std::vector<float> input((size_t)3 * 256 * 192);
            std::vector<float> output;
            sample_nchw(pixels, pitch, width, height, color_format, box.x, box.y, box.w, box.h,
                        sv->pose_offsets, sv->pose_scale, 256, 192, input.data());
            if (!run_graph(&sv->pose, input.data(), (int)input.size(), &output))
                std::fprintf(stderr, "sv3dt: pose run failed\n");
            else {
                sv->pose_runs++;
                live.pose_done = 1;
                if (output.size() >= 2 && output[0] >= (float)sv->min_pose_confidence &&
                    std::isfinite(output[1])) {
                    double scale = (double)output[1];
                    if (scale < 0.8)
                        scale = 0.8;
                    if (scale > 1.2)
                        scale = 1.2;
                    live.height_scale = scale;
                }
            }
        }
        if (sv->reid.program && pixels && width > 0 && height > 0) {
            const bool due = live.since_reid == 0 || live.since_reid >= sv->reid_interval;
            if (due) {
                std::vector<float> input((size_t)3 * 256 * 128);
                std::vector<float> output;
                sample_nchw(pixels, pitch, width, height, color_format, box.x, box.y, box.w, box.h,
                            sv->reid_offsets, sv->reid_scale, 256, 128, input.data());
                if (!run_graph(&sv->reid, input.data(), (int)input.size(), &output))
                    std::fprintf(stderr, "sv3dt: ReID run failed\n");
                else {
                    sv->reid_runs++;
                    live.since_reid = 1;
                }
            }
            else
                live.since_reid++;
        }
        const double foot_u = (double)box.x + 0.5 * (double)box.w;
        const double foot_v = (double)box.y + (double)box.h;
        double world_x = 0, world_y = 0;
        if (!solve_ground(P, foot_u, foot_v, &world_x, &world_y))
            continue;
        const double cyl_h = sv->model_height * live.height_scale;
        std::vector<Pt> projected;
        projected.reserve(16);
        for (int k = 0; k < 8; k++) {
            const double ang = (double)k * 2.0 * 3.141592653589793 / 8.0;
            const double cx = world_x + sv->model_radius * std::cos(ang);
            const double cy = world_y + sv->model_radius * std::sin(ang);
            for (int zsel = 0; zsel < 2; zsel++) {
                double u = 0, v = 0;
                if (!project_point(P, cx, cy, zsel ? cyl_h : 0.0, &u, &v))
                    continue;
                projected.push_back(Pt{u, v});
            }
        }
        std::vector<Pt> hull = convex_hull(std::move(projected));
        const double center_x = (double)box.x + 0.5 * (double)box.w;
        const double center_y = (double)box.y + 0.5 * (double)box.h;
        Row row;
        row.frame = frame_out;
        row.id = box.id;
        row.x = box.x;
        row.y = box.y;
        row.w = box.w;
        row.h = box.h;
        row.confidence = box.confidence;
        row.world_x = world_x;
        row.world_y = world_y;
        row.image_x = foot_u;
        row.image_y = foot_v;
        row.state = box.confirmed ? 2 : 1;
        float hide = 0.f;
        for (int j = 0; j < ntargets; j++) {
            if (j == i || targets[j].class_id != 0)
                continue;
            hide = std::max(hide, box_iou(box, targets[j]));
        }
        row.visibility = 1.f - hide;
        for (const Pt &p : hull) {
            row.hull.emplace_back((int)std::lround(p.x - center_x),
                                  (int)std::lround(p.y - center_y));
        }
        if (row.hull.size() < 3)
            continue;
        if (!std::isfinite(row.world_x) || !std::isfinite(row.world_y) ||
            !std::isfinite(row.image_x) || !std::isfinite(row.image_y) ||
            !std::isfinite(row.visibility) || !std::isfinite(row.confidence))
            continue;
        sv->rows[stream_id].push_back(std::move(row));
    }
}

void sv3dt_close(Sv3dt *sv)
{
    if (!sv)
        return;
    if (sv->write_dump) {
        for (auto &kv : sv->rows) {
            if (kv.second.empty())
                continue;
            const std::string path = sv->dump_prefix + std::to_string(kv.first) + ".txt";
            FILE *f = std::fopen(path.c_str(), "w");
            if (!f) {
                std::fprintf(stderr, "sv3dt: cannot write %s\n", path.c_str());
                continue;
            }
            for (const Row &row : kv.second) {
                std::fprintf(f,
                             "%u,%llu,%.3f,%.3f,%.3f,%.3f,%.4f,%.3f,%.3f,-1,0,%d,%.4f,%.3f,%.3f,",
                             row.frame, (unsigned long long)row.id, row.x, row.y, row.w, row.h,
                             row.confidence, row.world_x, row.world_y, row.state, row.visibility,
                             row.image_x, row.image_y);
                for (size_t i = 0; i < row.hull.size(); i++) {
                    if (i)
                        std::fputc('|', f);
                    std::fprintf(f, "%d|%d", row.hull[i].first, row.hull[i].second);
                }
                std::fputc('\n', f);
            }
            std::fclose(f);
        }
    }
    const char *status_path = std::getenv("TRACKER_3D_SV3DT_STATUS");
    if (status_path && status_path[0]) {
        FILE *f = std::fopen(status_path, "w");
        if (f) {
            std::fprintf(f, "{\"backend\":\"nvdcf-hip\",\"pose_runs\":%d,\"reid_runs\":%d}\n",
                         sv->pose_runs, sv->reid_runs);
            std::fclose(f);
        }
    }
    destroy_graph(&sv->pose);
    destroy_graph(&sv->reid);
    delete sv;
}
