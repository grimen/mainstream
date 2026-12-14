// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// sv3dt.h module contract, called directly:
//  - sv3dt_open: no config, or a config without stateEstimatorType 3, gives
//    no 3D state; a 3D config needs every camera model and every enabled
//    pose / ReID model to build. /workspace follows MAINSTREAM_WORKSPACE.
//  - Camera model = projectionMatrix_3x4 + modelInfo height/radius
//    (Gst-nvtracker low-level config docs).
//  - Dump rows (deepstream-tracker-3d README): frame from 1, finite values,
//    visibility in [0, 1], hull points relative to the box centre, one
//    row per person whose foot lies on the ground plane.
// libmigraphx_c is the model boundary: dlopen / dlsym are wrapped (linker
// --wrap) so a missing library or a failing entry point can be selected.
#include "nvdstracker.h"
#include "sv3dt.h"

#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static bool g_no_library = false;
/* Name of the MIGraphX entry point that refuses its next call. */
static const char *g_refuse = nullptr;

static int g_fake_mgx_handle = 1;
static bool g_fake_mgx = false;
static int g_fake_step_fail = 0;
static bool g_fake_short_out = false;
static float g_fake_out_vals[256] = {0.9f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};

static int fake_opts_create(void **p)
{
    *p = (void *)0x11;
    return 0;
}
static int fake_opts_destroy(void *)
{
    return 0;
}
static int fake_parse(void **p, const char *, void *)
{
    *p = (void *)0x22;
    return 0;
}
static int fake_copts_create(void **p)
{
    *p = (void *)0x33;
    return 0;
}
static int fake_copts_destroy(void *)
{
    return 0;
}
static int fake_copts_offload(void *, bool)
{
    return 0;
}
static int fake_target_create(void **p, const char *)
{
    *p = (void *)0x44;
    return 0;
}
static int fake_target_destroy(void *)
{
    return 0;
}
static int fake_compile(void *, void *, void *)
{
    return g_fake_step_fail == 12 ? 1 : 0;
}
static int fake_prog_destroy(void *)
{
    return 0;
}
static int fake_shape_create(void **p, int, size_t *, size_t)
{
    if (g_fake_step_fail == 1)
        return 1;
    *p = (void *)0x55;
    return 0;
}
static int fake_shape_destroy(void *)
{
    return 0;
}
static int fake_arg_create(void **p, const void *, void *)
{
    if (g_fake_step_fail == 2)
        return 1;
    *p = (void *)0x66;
    return 0;
}
static int fake_arg_destroy(void *)
{
    return 0;
}
static int fake_params_create(void **p)
{
    if (g_fake_step_fail == 3)
        return 1;
    *p = (void *)0x77;
    return 0;
}
static int fake_params_destroy(void *)
{
    return 0;
}
static int fake_params_add(void *, const char *, const void *)
{
    return g_fake_step_fail == 4 ? 1 : 0;
}
static int fake_run(void **p, void *, void *)
{
    if (g_fake_step_fail == 5)
        return 1;
    *p = (void *)0x88;
    return 0;
}
static int fake_args_destroy(void *)
{
    return 0;
}
static int fake_args_size(size_t *n, void *)
{
    if (g_fake_step_fail == 6)
        return 1;
    *n = 1;
    return 0;
}
static int fake_args_get(const void **o, void *, size_t)
{
    if (g_fake_step_fail == 7)
        return 1;
    *o = (const void *)0x99;
    return 0;
}
static int fake_arg_shape(const void **s, const void *)
{
    if (g_fake_step_fail == 8)
        return 1;
    *s = (const void *)0xAA;
    return 0;
}
static int fake_shape_bytes(size_t *b, const void *)
{
    if (g_fake_step_fail == 9)
        return 1;
    *b = g_fake_short_out ? sizeof(float) : sizeof(g_fake_out_vals);
    return 0;
}
static int fake_arg_buffer(char **b, const void *)
{
    if (g_fake_step_fail == 10)
        return 1;
    *b = reinterpret_cast<char *>(g_fake_out_vals);
    return 0;
}

/* NvDCF HIP wrappers for deterministic CPU+GPU fault coverage in nvmot_nvdcf.cpp. */
static bool g_nvdcf_fake_hip = false;
static const void *g_nvdcf_dev_ptr = nullptr;
static bool g_nvdcf_fail_ncc = false;

extern "C" int __real_nvdcf_hip_available(void);
extern "C" int __real_nvdcf_hip_ptr_is_device(const void *ptr);
extern "C" int __real_nvdcf_hip_d2h(const void *dev, void *host, size_t bytes);
extern "C" int __real_nvdcf_hip_crop_gray(const unsigned char *rgba, int pitch, int fw, int fh,
                                          int rgba_is_device, const float *boxes, int ndet,
                                          int feat, float *crops_host);
extern "C" int __real_nvdcf_hip_ncc(const float *templates, int ntrack, const float *crops,
                                    int ndet, int feat, float *scores);

extern "C" int __wrap_nvdcf_hip_available(void)
{
    return g_nvdcf_fake_hip ? 1 : __real_nvdcf_hip_available();
}
extern "C" int __wrap_nvdcf_hip_ptr_is_device(const void *ptr)
{
    if (g_nvdcf_fake_hip)
        return ptr != nullptr && ptr == g_nvdcf_dev_ptr;
    return __real_nvdcf_hip_ptr_is_device(ptr);
}
extern "C" int __wrap_nvdcf_hip_d2h(const void *dev, void *host, size_t bytes)
{
    if (g_nvdcf_fake_hip && dev && host) {
        memcpy(host, dev, bytes);
        return 1;
    }
    return __real_nvdcf_hip_d2h(dev, host, bytes);
}
extern "C" int __wrap_nvdcf_hip_crop_gray(const unsigned char *rgba, int pitch, int fw, int fh,
                                          int rgba_is_device, const float *boxes, int ndet,
                                          int feat, float *crops_host)
{
    if (g_nvdcf_fake_hip) {
        memset(crops_host, 0, sizeof(float) * (size_t)ndet * (size_t)feat * (size_t)feat);
        return 1;
    }
    return __real_nvdcf_hip_crop_gray(rgba, pitch, fw, fh, rgba_is_device, boxes, ndet, feat,
                                      crops_host);
}
extern "C" int __wrap_nvdcf_hip_ncc(const float *templates, int ntrack, const float *crops,
                                    int ndet, int feat, float *scores)
{
    if (g_nvdcf_fake_hip)
        return g_nvdcf_fail_ncc ? 0 : 1;
    return __real_nvdcf_hip_ncc(templates, ntrack, crops, ndet, feat, scores);
}

extern "C" void *__real_dlopen(const char *name, int flags);
extern "C" void *__real_dlsym(void *lib, const char *name);

extern "C" void *__wrap_dlopen(const char *name, int flags)
{
    if (g_no_library)
        return nullptr;
    if (g_fake_mgx)
        return &g_fake_mgx_handle;
    return __real_dlopen(name, flags);
}

static bool refused(const char *entry)
{
    if (g_refuse && !strcmp(g_refuse, entry)) {
        g_refuse = nullptr;
        return true;
    }
    return false;
}

using Create = int (*)(void **);
using Offload = int (*)(void *, bool);
using Target = int (*)(void **, const char *);
static Create g_opts_create = nullptr, g_copts_create = nullptr;
static Offload g_offload = nullptr;
static Target g_target = nullptr;

static int opts_create(void **out)
{
    return refused("migraphx_onnx_options_create") ? 1 : g_opts_create(out);
}
static int copts_create(void **out)
{
    return refused("migraphx_compile_options_create") ? 1 : g_copts_create(out);
}
static int offload(void *o, bool on)
{
    return refused("migraphx_compile_options_set_offload_copy") ? 1 : g_offload(o, on);
}
static int target(void **out, const char *name)
{
    return refused("migraphx_target_create") ? 1 : g_target(out, name);
}

extern "C" void *__wrap_dlsym(void *lib, const char *name)
{
    if (lib == &g_fake_mgx_handle) {
#define RET(s, fn)                                                                                 \
    if (!strcmp(name, s))                                                                          \
    return reinterpret_cast<void *>(&fn)
        RET("migraphx_parse_onnx", fake_parse);
        RET("migraphx_onnx_options_create", fake_opts_create);
        RET("migraphx_onnx_options_destroy", fake_opts_destroy);
        RET("migraphx_compile_options_create", fake_copts_create);
        RET("migraphx_compile_options_destroy", fake_copts_destroy);
        RET("migraphx_compile_options_set_offload_copy", fake_copts_offload);
        RET("migraphx_target_create", fake_target_create);
        RET("migraphx_target_destroy", fake_target_destroy);
        RET("migraphx_program_compile", fake_compile);
        RET("migraphx_program_destroy", fake_prog_destroy);
        RET("migraphx_shape_create", fake_shape_create);
        RET("migraphx_shape_destroy", fake_shape_destroy);
        RET("migraphx_argument_create", fake_arg_create);
        RET("migraphx_argument_destroy", fake_arg_destroy);
        RET("migraphx_argument_buffer", fake_arg_buffer);
        RET("migraphx_argument_shape", fake_arg_shape);
        RET("migraphx_program_parameters_create", fake_params_create);
        RET("migraphx_program_parameters_destroy", fake_params_destroy);
        RET("migraphx_program_parameters_add", fake_params_add);
        RET("migraphx_program_run", fake_run);
        RET("migraphx_arguments_destroy", fake_args_destroy);
        RET("migraphx_arguments_size", fake_args_size);
        RET("migraphx_arguments_get", fake_args_get);
        RET("migraphx_shape_bytes", fake_shape_bytes);
#undef RET
        return nullptr;
    }
    void *sym = __real_dlsym(lib, name);
    if (!sym)
        return sym;
    if (!strcmp(name, "migraphx_onnx_options_create")) {
        g_opts_create = reinterpret_cast<Create>(sym);
        return reinterpret_cast<void *>(&opts_create);
    }
    if (!strcmp(name, "migraphx_compile_options_create")) {
        g_copts_create = reinterpret_cast<Create>(sym);
        return reinterpret_cast<void *>(&copts_create);
    }
    if (!strcmp(name, "migraphx_compile_options_set_offload_copy")) {
        g_offload = reinterpret_cast<Offload>(sym);
        return reinterpret_cast<void *>(&offload);
    }
    if (!strcmp(name, "migraphx_target_create")) {
        g_target = reinterpret_cast<Target>(sym);
        return reinterpret_cast<void *>(&target);
    }
    return sym;
}

static std::string g_dir;

static std::string path_of(const char *name)
{
    return g_dir + "/" + name;
}

static void write_file(const std::string &path, const std::string &text)
{
    std::ofstream out(path, std::ios::binary);
    out << text;
}

static std::string camera(const double p[12], const char *radius = "10")
{
    std::ostringstream s;
    s.precision(17);
    s << "projectionMatrix_3x4:\n";
    for (int i = 0; i < 12; i++)
        s << "  - " << p[i] << "\n";
    s << "modelInfo:\n  height: 100\n  radius: " << radius << "\n";
    return s.str();
}

static std::string config(const std::string &cam, const std::string &extra = "")
{
    return "TargetManagement:\n  outputTerminatedTracks: 1\n  terminatedTrackFilename: " +
           path_of("dump_") +
           "\nStateEstimator:\n  stateEstimatorType: 3\n"
           "ObjectModelProjection:\n  cameraModelFilepath:\n  - " +
           cam + "\n" + extra;
}

static Sv3dt *open_cfg(const std::string &text)
{
    write_file(path_of("cfg.yml"), text);
    Sv3dt *sv = nullptr;
    CHECK(sv3dt_open(path_of("cfg.yml").c_str(), &sv) && sv, "3D config opens");
    return sv;
}

struct Row {
    unsigned long long id = 0;
    double visibility = -1;
    int hull_points = 0;
};

static std::vector<Row> dump_rows(uint32_t stream)
{
    std::vector<Row> rows;
    std::ifstream in(path_of("dump_") + std::to_string(stream) + ".txt");
    std::string line;
    while (std::getline(in, line)) {
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, ','))
            f.push_back(cell);
        if (f.size() < 16)
            continue;
        Row r;
        r.id = std::strtoull(f[1].c_str(), nullptr, 10);
        r.visibility = std::atof(f[12].c_str());
        r.hull_points = (int)(std::count(f[15].begin(), f[15].end(), '|') + 1) / 2;
        rows.push_back(r);
    }
    std::remove((path_of("dump_") + std::to_string(stream) + ".txt").c_str());
    return rows;
}

static const double kAffine[12] = {1, 0, 0, 100, 0, 1, -1, 200, 0, 0, 0, 1};

static void null_and_empty_inputs()
{
    Sv3dt *sv = reinterpret_cast<Sv3dt *>(1);
    CHECK(!sv3dt_open(path_of("cfg.yml").c_str(), nullptr), "no output slot");
    CHECK(sv3dt_open(nullptr, &sv) && !sv, "no config, no 3D state");
    sv = reinterpret_cast<Sv3dt *>(1);
    CHECK(sv3dt_open(path_of("absent.yml").c_str(), &sv) && !sv, "unreadable config, no 3D state");
    double x = 0, y = 0;
    CHECK(!sv3dt_project(nullptr, 0, 0, 0, 1, 1, &x, &y), "no state, no projection");
    CHECK(sv3dt_fusion_distance(nullptr) < 0, "no state, no fusion");
    sv3dt_observe(nullptr, 0, 0, nullptr, 0, 0, 0, 0, nullptr, 0);
    sv3dt_close(nullptr);
}

/* "/workspace" itself maps to MAINSTREAM_WORKSPACE. A stream beyond the
 * camera list uses the first camera. Frame numbers count from 0, dumped
 * from 1, so the last frame number has no dump frame. Rows with a
 * non-finite confidence are not written. */
static void rows_and_cameras()
{
    write_file(path_of("cam.yml"), camera(kAffine));
    setenv("MAINSTREAM_WORKSPACE", path_of("cam.yml").c_str(), 1);
    Sv3dt *sv = open_cfg(config("/workspace"));
    unsetenv("MAINSTREAM_WORKSPACE");
    if (!sv)
        return;
    double x = 0, y = 0;
    CHECK(sv3dt_project(sv, 0, 140, 100, 20, 120, &x, &y) && x == 50 && y == 20,
          "foot (150, 220) stands on world (50, 20)");
    CHECK(!sv3dt_project(sv, 0, 140, 100, 20, 120, nullptr, &y), "no output, no projection");

    const float nan = std::numeric_limits<float>::quiet_NaN();
    /* Ids 3 and 4: the same box, foot at the image origin, area above
     * FLT_MAX. */
    Sv3dtTarget t[4] = {{1, 0, 140, 100, 20, 120, 0.9f, 1},
                        {2, 0, 300, 100, 20, 120, nan, 1},
                        {3, 0, -5e19f, -1e20f, 1e20f, 1e20f, 0.8f, 1},
                        {4, 0, -5e19f, -1e20f, 1e20f, 1e20f, 0.8f, 1}};
    sv3dt_observe(sv, 5, 0, nullptr, 0, 640, 480, 0, t, 4);
    sv3dt_observe(sv, 6, UINT32_MAX, nullptr, 0, 640, 480, 0, t, 1);
    sv3dt_observe(sv, 6, 0, nullptr, 0, 640, 480, 0, t, 0);
    sv3dt_close(sv);

    std::vector<Row> rows = dump_rows(5);
    bool saw1 = false, saw2 = false, saw3 = false;
    for (const Row &r : rows) {
        saw1 |= r.id == 1;
        saw2 |= r.id == 2;
        saw3 |= r.id == 3;
        CHECK(r.visibility >= 0 && r.visibility <= 1, "visibility is in [0, 1]");
    }
    CHECK(saw1, "stream beyond the camera list uses the first camera");
    CHECK(!saw2, "non-finite confidence is not dumped");
    CHECK(saw3, "overlapping boxes too large for a float area still dump");
    CHECK(dump_rows(6).empty(), "a frame number without a dump frame writes nothing");
}

/* A camera whose image plane contains the ground (w = Z) still places the
 * foot; the cylinder base is behind the camera and only its top is drawn.
 * A cylinder too thin to change any coordinate has no hull and no row. */
static void degenerate_cameras()
{
    const double plane[12] = {1, 0, 0, -50, 0, 1, 0, -20, 0, 0, 1, 0};
    write_file(path_of("plane.yml"), camera(plane));
    Sv3dt *sv = open_cfg(config(path_of("plane.yml")));
    if (sv) {
        Sv3dtTarget t = {7, 0, 10, 10, 20, 40, 0.9f, 1};
        sv3dt_observe(sv, 0, 0, nullptr, 0, 640, 480, 0, &t, 1);
        sv3dt_close(sv);
        std::vector<Row> rows = dump_rows(0);
        CHECK(rows.size() == 1 && rows[0].hull_points >= 3, "top ring alone forms the hull");
    }

    write_file(path_of("thin.yml"), camera(kAffine, "1e-300"));
    sv = open_cfg(config(path_of("thin.yml")));
    if (sv) {
        Sv3dtTarget t = {8, 0, 140, 100, 20, 120, 0.9f, 1};
        sv3dt_observe(sv, 0, 0, nullptr, 0, 640, 480, 0, &t, 1);
        sv3dt_close(sv);
        CHECK(dump_rows(0).empty(), "a cylinder without area has no row");
    }
}

/* A pose model must build through MIGraphX. Without the library, or when
 * the library refuses, the 3D config fails. A valid ONNX graph builds on a
 * GPU host only. */
static void pose_model_build()
{
    write_file(path_of("cam.yml"), camera(kAffine));
    const std::string pose = std::string("PoseEstimator:\n  poseEstimatorType: 1\n  onnxFile: ") +
                             VALID_ONNX + "\n  modelEngineFile: " + VALID_ONNX + "\n";
    write_file(path_of("pose.yml"), config(path_of("cam.yml"), pose));
    Sv3dt *sv = nullptr;
    g_no_library = true;
    CHECK(!sv3dt_open(path_of("pose.yml").c_str(), &sv) && !sv, "no MIGraphX, no pose model");
    g_no_library = false;
    for (const char *entry :
         {"migraphx_onnx_options_create", "migraphx_compile_options_create",
          "migraphx_compile_options_set_offload_copy", "migraphx_target_create"}) {
        g_refuse = entry;
        CHECK(!sv3dt_open(path_of("pose.yml").c_str(), &sv) && !sv, "MIGraphX refusal fails");
        CHECK(!g_refuse, "the refusing entry point was called");
    }
    const bool gpu = access("/dev/kfd", F_OK) == 0;
    bool ok = sv3dt_open(path_of("pose.yml").c_str(), &sv);
    if (gpu)
        CHECK(ok && sv, "valid pose ONNX builds on a GPU host");
    else
        CHECK(!ok && !sv, "valid pose ONNX needs a GPU to build");
    sv3dt_close(sv);
}

/* Exercise sv3dt MIGraphX pose + ReID run_graph faults, pixel format sampling,
 * coordinate clamping, and height_scale clamping in a child process (clean g_api). */
static void pose_reid_and_sampling_faults()
{
    write_file(path_of("cam.yml"), camera(kAffine));
    const std::string extra =
        std::string(
            "PoseEstimator:\n  poseEstimatorType: 1\n  minPoseConfidence: 0.5\n  onnxFile: ") +
        VALID_ONNX + "\n  modelEngineFile: " + VALID_ONNX +
        "\nReID:\n  reidType: 1\n  reidExtractionInterval: 3\n  tltEncodedModel: " + VALID_ONNX +
        "\n  modelEngineFile: " + VALID_ONNX + "\n";
    write_file(path_of("pose_reid.yml"), config(path_of("cam.yml"), extra));

    pid_t pid = fork();
    if (pid == 0) {
        g_fake_mgx = true;
        Sv3dt *sv = nullptr;
        /* Compile failure (sv3dt.cpp:185). */
        g_fake_step_fail = 12;
        if (sv3dt_open(path_of("pose_reid.yml").c_str(), &sv) || sv)
            exit(1);
        g_fake_step_fail = 0;

        /* Open with both pose + ReID graphs compiled via stub. */
        if (!sv3dt_open(path_of("pose_reid.yml").c_str(), &sv) || !sv)
            exit(2);

        std::vector<uint8_t> img(64 * 64 * 4, 180);
        /* Test all run_graph step faults 1..10 + short output on both pose & reid. */
        Sv3dtTarget box = {1, 0, -5.f, -5.f, 40.f, 40.f, 0.9f, 1};
        for (int step = 1; step <= 10; ++step) {
            g_fake_step_fail = step;
            sv3dt_observe(sv, 0, (uint32_t)step, img.data(), 16 * 4, 16, 16,
                          NVBUF_COLOR_FORMAT_RGBA, &box, 1);
        }
        g_fake_step_fail = 0;
        g_fake_short_out = true;
        sv3dt_observe(sv, 0, 11, img.data(), 16 * 4, 16, 16, NVBUF_COLOR_FORMAT_RGBA, &box, 1);
        g_fake_short_out = false;

        /* Pose scale < 0.8 clamp + NV12 normal (with Y=0, U/V=255 for <0 and Y=255 for >255)
         * / fh=1 / pitch=1 + tiny box (w<=1). */
        std::vector<uint8_t> nv12_img(16 * 16 + 16 * 8, 255);
        for (size_t i = 0; i < 16 * 8; ++i)
            nv12_img[i] = 0; /* top half Y=0 with UV=255 -> negative G clamp (<0) */
        g_fake_out_vals[0] = 0.9f;
        g_fake_out_vals[1] = 0.5f;
        Sv3dtTarget t_low = {2, 0, -2.f, -2.f, 0.5f, 0.5f, 0.9f, 1};
        sv3dt_observe(sv, 0, 12, nv12_img.data(), 16, 16, 16, NVBUF_COLOR_FORMAT_NV12, &t_low, 1);
        Sv3dtTarget t_nv12_full = {22, 0, 0.f, 0.f, 16.f, 16.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 19, nv12_img.data(), 16, 16, 16, NVBUF_COLOR_FORMAT_NV12, &t_nv12_full,
                      1);
        Sv3dtTarget t_fh1 = {3, 0, 0.f, 0.f, 10.f, 10.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 13, img.data(), 16, 16, 1, NVBUF_COLOR_FORMAT_NV12, &t_fh1, 1);
        Sv3dtTarget t_p1 = {4, 0, 0.f, 0.f, 10.f, 10.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 14, img.data(), 1, 1, 4, NVBUF_COLOR_FORMAT_NV12, &t_p1, 1);

        /* Pose scale > 1.2 clamp + RGB / BGR / BGRA / RGBA + reid_interval skip. */
        g_fake_out_vals[1] = 1.5f;
        Sv3dtTarget t_hi = {5, 0, -4.f, -4.f, 30.f, 30.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 15, img.data(), 16 * 3, 16, 16, NVBUF_COLOR_FORMAT_RGB, &t_hi, 1);
        Sv3dtTarget t_bgr = {7, 0, 1.f, 1.f, 10.f, 10.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 16, img.data(), 16 * 3, 16, 16, NVBUF_COLOR_FORMAT_BGR, &t_bgr, 1);
        Sv3dtTarget t_bgra = {6, 0, 2.f, 2.f, 8.f, 8.f, 0.9f, 1};
        sv3dt_observe(sv, 0, 17, img.data(), 16 * 4, 16, 16, NVBUF_COLOR_FORMAT_BGRA, &t_bgra, 1);
        sv3dt_observe(sv, 0, 18, img.data(), 16 * 4, 16, 16, NVBUF_COLOR_FORMAT_RGBA, &t_bgra, 1);
        sv3dt_close(sv);
        exit(0);
    }
    int st = 0;
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "sv3dt pose/reid/sampling faults child passed");
    std::remove(path_of("pose_reid.yml").c_str());
    dump_rows(0);
}

/* Exercise NvDCF HIP device-pointer D2H, pitch==0 fallback, mappedAddr.addr[0],
 * nvdcf_hip_ncc failure fallback, and sv3dt host_copy handoff (nvmot_nvdcf.cpp). */
static void nvdcf_hip_faults()
{
    write_file(path_of("cam.yml"), camera(kAffine));
    write_file(path_of("nvdcf_3d.yml"), config(path_of("cam.yml")));

    g_nvdcf_fake_hip = true;
    NvMOTConfig cfg{};
    cfg.computeConfig = NVMOTCOMP_GPU;
    std::string cfg_path = path_of("nvdcf_3d.yml");
    cfg.customConfigFilePath = cfg_path.data();
    cfg.customConfigFilePathSize = (uint16_t)cfg_path.size();
    NvMOTContextHandle ctx = nullptr;
    CHECK(NvMOT_Init(&cfg, &ctx, nullptr) == NvMOTStatus_OK && ctx, "NvDCF 3D GPU init");
    if (ctx) {
        std::vector<uint8_t> rgba(32 * 32 * 4, 200);
        for (size_t i = 0; i < rgba.size(); i += 4)
            rgba[i] = (uint8_t)(i & 255);
        NvBufSurfaceParams bp{};
        bp.width = 32;
        bp.height = 32;
        bp.pitch = 0; /* triggers pitch <= 0 fallback in both D2H and rgba_for_hip */
        bp.planeParams.pitch[0] = 0;
        bp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        bp.dataPtr = rgba.data();
        bp.dataSize = (uint32_t)rgba.size();
        NvBufSurfaceParams *slot = &bp;

        NvMOTObjToTrack det{};
        det.classId = 0;
        det.bbox = {4.f, 4.f, 16.f, 16.f};
        det.confidence = 0.95f;
        det.doTracking = true;

        NvMOTFrame frame{};
        frame.streamID = 0;
        frame.doTracking = true;
        frame.srcFrameWidth = 32;
        frame.srcFrameHeight = 32;
        frame.numBuffers = 1;
        frame.bufferList = &slot;
        frame.objectsIn.list = &det;
        frame.objectsIn.numFilled = 1;
        frame.objectsIn.numAllocated = 1;
        frame.objectsIn.detectionDone = true;

        NvMOTTrackedObj out_objs[4]{};
        NvMOTTrackedObjList out_list{};
        out_list.list = out_objs;
        out_list.numAllocated = 4;
        NvMOTTrackedObjBatch out_batch{};
        out_batch.list = &out_list;
        out_batch.numAllocated = 1;
        out_batch.numFilled = 1;
        NvMOTProcessParams pp{};
        pp.numFrames = 1;
        pp.frameList = &frame;

        /* Frames 1-2: dataPtr treated as device ptr, pitch==0, hip_ncc fails -> fallback. */
        g_nvdcf_dev_ptr = rgba.data();
        g_nvdcf_fail_ncc = true;
        frame.frameNum = 1;
        CHECK(NvMOT_Process(ctx, &pp, &out_batch) == NvMOTStatus_OK, "NvDCF dev frame 1");
        frame.frameNum = 2;
        CHECK(NvMOT_Process(ctx, &pp, &out_batch) == NvMOTStatus_OK, "NvDCF dev frame 2");

        /* Frame 3: host pointer in mappedAddr.addr[0], hip_ncc succeeds. */
        g_nvdcf_dev_ptr = nullptr;
        g_nvdcf_fail_ncc = false;
        bp.dataPtr = nullptr;
        bp.mappedAddr.addr[0] = rgba.data();
        bp.pitch = 32 * 4;
        frame.frameNum = 3;
        CHECK(NvMOT_Process(ctx, &pp, &out_batch) == NvMOTStatus_OK, "NvDCF mappedAddr frame 3");

        /* Frame 4: NV12 host surface -> hits dcf_surface_host_readable NV12 and rgba_for_hip
         * non-RGBA return. */
        std::vector<uint8_t> nv12(32 * 32 + 32 * 16, 128);
        bp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        bp.dataPtr = nv12.data();
        bp.mappedAddr.addr[0] = nullptr;
        bp.pitch = 32;
        bp.planeParams.pitch[0] = 32;
        bp.planeParams.pitch[1] = 32;
        bp.dataSize = (uint32_t)nv12.size();
        frame.frameNum = 4;
        CHECK(NvMOT_Process(ctx, &pp, &out_batch) == NvMOTStatus_OK, "NvDCF NV12 frame 4");

        NvMOT_DeInit(ctx);
    }
    g_nvdcf_fake_hip = false;
    g_nvdcf_dev_ptr = nullptr;
    g_nvdcf_fail_ncc = false;
    std::remove(path_of("nvdcf_3d.yml").c_str());
    dump_rows(0);
}

int main()
{
    char tmpl[] = "/tmp/sv3dt_unit_XXXXXX";
    const char *dir = mkdtemp(tmpl);
    if (!dir) {
        fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    g_dir = dir;
    null_and_empty_inputs();
    rows_and_cameras();
    degenerate_cameras();
    pose_reid_and_sampling_faults();
    nvdcf_hip_faults();
    pose_model_build();
    for (const char *f : {"cfg.yml", "cam.yml", "plane.yml", "thin.yml", "pose.yml"})
        std::remove(path_of(f).c_str());
    rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("sv3dt: all checks passed\n");
    return 0;
}
