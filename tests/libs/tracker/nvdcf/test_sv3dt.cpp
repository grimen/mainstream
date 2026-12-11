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
#include "sv3dt.h"

#include <dlfcn.h>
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

extern "C" void *__real_dlopen(const char *name, int flags);
extern "C" void *__real_dlsym(void *lib, const char *name);

extern "C" void *__wrap_dlopen(const char *name, int flags)
{
    if (g_no_library)
        return nullptr;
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
