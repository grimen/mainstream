// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// MaskTracker open-SAM2 selection (src/libs/tracker/masktracker/sam2_open.h
// and the MASKTRACKER_SAM2_*_ONNX switches): with no switch set the tracker
// consumes upstream masks; once any switch is set, all three graphs must be
// given and must build, or NvMOT_Init fails instead of silently tracking
// without SAM2. Each case runs in a child process because the SAM2 choice is
// made once per process.
//
// libmigraphx_c is the model boundary: dlopen / dlsym are wrapped (linker
// --wrap). In a child, MASKTRACKER_TEST_NO_MIGRAPHX hides the library and
// MASKTRACKER_TEST_REFUSE names one entry point that refuses its calls.
#include "mask.h"
#include "nvdstracker.h"
#include "sam2_open.h"

#include <dlfcn.h>
#include <glib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifndef VALID_ONNX
#define VALID_ONNX ""
#endif

static int g_fake_mgx_handle = 1;
static int g_fake_step_fail = 0; /* 1..12: fail specific MIGraphX call */
static int g_fake_call_index = 0;
static int g_fake_fail_on_run_call = 0; /* fail on Nth run_graph call (1=img,2=mem,3=dec) */
static int g_fake_zero_mask = 0;
static int g_fake_short_out = 0;
static float g_fake_out_buf[128];
static size_t g_fake_out_bytes = sizeof(float) * 64;
static int g_hip_force_avail = 0;
static int g_hip_force_iou_fail = 0;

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
    return (g_fake_step_fail == 12) ? 1 : 0;
}
static int fake_prog_destroy(void *)
{
    return 0;
}
static int fake_shape_create(void **p, int, size_t *, size_t)
{
    g_fake_call_index++;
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
    if (g_fake_step_fail == 4)
        return 1;
    return 0;
}
static int fake_run(void **p, void *, void *)
{
    if (g_fake_step_fail == 5 &&
        (g_fake_fail_on_run_call == 0 || g_fake_call_index == g_fake_fail_on_run_call))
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
    *b = g_fake_short_out ? sizeof(float) : g_fake_out_bytes;
    return 0;
}
static int fake_arg_buffer(char **b, const void *)
{
    if (g_fake_step_fail == 10)
        return 1;
    for (int i = 0; i < 128; ++i)
        g_fake_out_buf[i] = g_fake_zero_mask ? 0.f : 1.f;
    *b = reinterpret_cast<char *>(g_fake_out_buf);
    return 0;
}

extern "C" void *__real_dlopen(const char *name, int flags);
extern "C" void *__real_dlsym(void *lib, const char *name);
extern "C" int __real_dladdr(const void *addr, Dl_info *info);
extern "C" char *__real_realpath(const char *path, char *resolved);
extern "C" gboolean __real_g_file_get_contents(const gchar *filename, gchar **contents,
                                               gsize *length, GError **error);
extern "C" int __real_masktracker_hip_available(void);
extern "C" int __real_masktracker_hip_iou(const float *a, int ntrack, const float *b, int ndet,
                                          int feat, float *scores);

extern "C" int __wrap_masktracker_hip_available(void)
{
    if (g_hip_force_avail)
        return 1;
    return __real_masktracker_hip_available();
}
extern "C" int __wrap_masktracker_hip_iou(const float *a, int ntrack, const float *b, int ndet,
                                          int feat, float *scores)
{
    if (g_hip_force_iou_fail)
        return 0;
    return __real_masktracker_hip_iou(a, ntrack, b, ndet, feat, scores);
}
extern "C" int __wrap_dladdr(const void *addr, Dl_info *info)
{
    if (getenv("MASKTRACKER_TEST_FAIL_DLADDR"))
        return 0;
    return __real_dladdr(addr, info);
}
extern "C" char *__wrap_realpath(const char *path, char *resolved)
{
    if (getenv("MASKTRACKER_TEST_FAIL_REALPATH"))
        return nullptr;
    return __real_realpath(path, resolved);
}
extern "C" gboolean __wrap_g_file_get_contents(const gchar *filename, gchar **contents,
                                               gsize *length, GError **error)
{
    if (getenv("MASKTRACKER_TEST_FAIL_READLIB"))
        return FALSE;
    return __real_g_file_get_contents(filename, contents, length, error);
}

extern "C" void *__wrap_dlopen(const char *name, int flags)
{
    if (getenv("MASKTRACKER_TEST_NO_MIGRAPHX"))
        return nullptr;
    if (getenv("MASKTRACKER_TEST_FAKE_MGX"))
        return &g_fake_mgx_handle;
    return __real_dlopen(name, flags);
}

static int refuse_create(void **)
{
    return 1;
}
static int refuse_offload(void *, bool)
{
    return 1;
}
static int refuse_target(void **, const char *)
{
    return 1;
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
    const char *refuse = getenv("MASKTRACKER_TEST_REFUSE");
    if (!refuse || strcmp(refuse, name))
        return __real_dlsym(lib, name);
    if (!strcmp(name, "migraphx_compile_options_set_offload_copy"))
        return reinterpret_cast<void *>(&refuse_offload);
    if (!strcmp(name, "migraphx_target_create"))
        return reinterpret_cast<void *>(&refuse_target);
    return reinterpret_cast<void *>(&refuse_create);
}

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* Exit status of a child that sets the three switches and calls NvMOT_Init:
 * 0 Init OK, 1 Init Error, 2 Init OK twice in a row. */
/* Exit code: 2 when both Init rounds succeed, 1 when both fail, 3 when only
 * the second fails, 4 when only the first fails. */
static int init_with_env(const char *image, const char *memory, const char *decoder,
                         const char *test_var = nullptr, const char *test_value = "1")
{
    pid_t pid = fork();
    if (pid == 0) {
        if (test_var)
            setenv(test_var, test_value, 1);
        unsetenv("MASKTRACKER_SAM2_IMAGE_ONNX");
        unsetenv("MASKTRACKER_SAM2_MEMORY_ONNX");
        unsetenv("MASKTRACKER_SAM2_DECODER_ONNX");
        if (image)
            setenv("MASKTRACKER_SAM2_IMAGE_ONNX", image, 1);
        if (memory)
            setenv("MASKTRACKER_SAM2_MEMORY_ONNX", memory, 1);
        if (decoder)
            setenv("MASKTRACKER_SAM2_DECODER_ONNX", decoder, 1);
        bool ok[2];
        for (int round = 0; round < 2; round++) {
            NvMOTConfig cfg{};
            cfg.computeConfig = NVMOTCOMP_CPU;
            NvMOTContextHandle ctx = nullptr;
            NvMOTConfigResponse resp{};
            ok[round] = NvMOT_Init(&cfg, &ctx, &resp) == NvMOTStatus_OK;
            if (ok[round])
                NvMOT_DeInit(ctx);
        }
        exit(ok[0] ? (ok[1] ? 2 : 3) : (ok[1] ? 4 : 1));
    }
    int status = 0;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}

int main()
{
    char dir[] = "/tmp/masktracker_sam2_XXXXXX";
    CHECK(mkdtemp(dir) != nullptr, "mkdtemp");
    const std::string junk = std::string(dir) + "/not_a_graph.onnx";
    FILE *f = fopen(junk.c_str(), "w");
    CHECK(f != nullptr, "write junk model");
    if (f) {
        fputs("not an onnx graph", f);
        fclose(f);
    }

    CHECK(init_with_env(nullptr, nullptr, nullptr) == 2, "no SAM2 switch: Init succeeds, again");
    CHECK(init_with_env("", "", "") == 2, "empty switches count as unset");
    CHECK(init_with_env(junk.c_str(), nullptr, nullptr) == 1, "image graph alone fails Init");
    CHECK(init_with_env(junk.c_str(), junk.c_str(), nullptr) == 1, "missing decoder fails Init");
    CHECK(init_with_env(junk.c_str(), junk.c_str(), junk.c_str()) == 1,
          "graphs that do not build fail Init");
    /* A valid ONNX image graph with unbuildable peers still fails Init,
     * whether or not the image graph compiles on this host. */
    CHECK(init_with_env(VALID_ONNX, junk.c_str(), junk.c_str()) == 1,
          "one buildable graph is not enough");

    CHECK(init_with_env(VALID_ONNX, VALID_ONNX, VALID_ONNX, "MASKTRACKER_TEST_NO_MIGRAPHX") == 1,
          "SAM2 switches without the MIGraphX library fail Init");
    for (const char *entry :
         {"migraphx_onnx_options_create", "migraphx_compile_options_create",
          "migraphx_compile_options_set_offload_copy", "migraphx_target_create"})
        CHECK(init_with_env(VALID_ONNX, VALID_ONNX, VALID_ONNX, "MASKTRACKER_TEST_REFUSE", entry) ==
                  1,
              "a MIGraphX refusal fails Init");

    /* Fake MIGraphX C-API: compile failure, library identity failures, full segment/status/fault
     * paths, and MaskTracker SAM2 emit failure + HIP IoU fallback. */
    {
        auto run_child = [&](auto &&fn) -> int {
            pid_t pid = fork();
            if (pid == 0)
                exit(fn());
            int st = 0;
            if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
                return -1;
            return WEXITSTATUS(st);
        };

        /* compile() failure -> Init fails. */
        CHECK(run_child([&]() {
                  setenv("MASKTRACKER_TEST_FAKE_MGX", "1", 1);
                  setenv("MASKTRACKER_SAM2_IMAGE_ONNX", VALID_ONNX, 1);
                  setenv("MASKTRACKER_SAM2_MEMORY_ONNX", VALID_ONNX, 1);
                  setenv("MASKTRACKER_SAM2_DECODER_ONNX", VALID_ONNX, 1);
                  g_fake_step_fail = 12;
                  return sam2_open_prepare() == -1 ? 0 : 1;
              }) == 0,
              "SAM2 compile failure fails prepare");

        /* Library identity failures: dladdr, realpath, g_file_get_contents. */
        for (const char *var : {"MASKTRACKER_TEST_FAIL_DLADDR", "MASKTRACKER_TEST_FAIL_REALPATH",
                                "MASKTRACKER_TEST_FAIL_READLIB"}) {
            CHECK(run_child([&]() {
                      setenv("MASKTRACKER_TEST_FAKE_MGX", "1", 1);
                      setenv(var, "1", 1);
                      setenv("MASKTRACKER_SAM2_IMAGE_ONNX", VALID_ONNX, 1);
                      setenv("MASKTRACKER_SAM2_MEMORY_ONNX", VALID_ONNX, 1);
                      setenv("MASKTRACKER_SAM2_DECODER_ONNX", VALID_ONNX, 1);
                      return sam2_open_prepare() == -1 ? 0 : 1;
                  }) == 0,
                  "SAM2 identity failure fails prepare");
        }

        /* Inactive sam2_open_segment + HIP IoU fallback in NvMOT_Process. */
        CHECK(run_child([&]() {
                  unsetenv("MASKTRACKER_SAM2_IMAGE_ONNX");
                  unsetenv("MASKTRACKER_SAM2_MEMORY_ONNX");
                  unsetenv("MASKTRACKER_SAM2_DECODER_ONNX");
                  float m[16] = {};
                  uint32_t mw = 0, mh = 0;
                  if (sam2_open_segment(0, 0, 4, 4, m, 16, &mw, &mh) != -1)
                      return 1;
                  g_hip_force_avail = 1;
                  g_hip_force_iou_fail = 1;
                  NvMOTConfig cfg{};
                  cfg.computeConfig = NVMOTCOMP_GPU;
                  NvMOTContextHandle ctx = nullptr;
                  if (NvMOT_Init(&cfg, &ctx, nullptr) != NvMOTStatus_OK)
                      return 2;
                  std::vector<float> mask_in(64, 1.f);
                  MaskTrackerMask mview{};
                  mview.magic = MASKTRACKER_MASK_MAGIC;
                  mview.data = mask_in.data();
                  mview.width = 8;
                  mview.height = 8;
                  mview.threshold = 0.5f;
                  mview.size_bytes = (uint32_t)(mask_in.size() * sizeof(float));
                  NvMOTObjToTrack obj{};
                  obj.classId = 0;
                  obj.bbox = {10.f, 10.f, 8.f, 8.f};
                  obj.confidence = 0.9f;
                  obj.doTracking = true;
                  obj.pPreservedData = &mview;
                  NvMOTFrame frame{};
                  frame.streamID = 1;
                  frame.doTracking = true;
                  frame.srcFrameWidth = 64;
                  frame.srcFrameHeight = 64;
                  frame.objectsIn.list = &obj;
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
                  for (uint32_t fn = 1; fn <= 2; ++fn) {
                      frame.frameNum = fn;
                      if (NvMOT_Process(ctx, &pp, &out_batch) != NvMOTStatus_OK) {
                          NvMOT_DeInit(ctx);
                          return 3;
                      }
                  }
                  NvMOT_DeInit(ctx);
                  return 0;
              }) == 0,
              "inactive segment rejects and MaskTracker HIP IoU fallback succeeds");

        /* Full active SAM2 child: every run_graph fault, status file paths, arg clamps,
         * empty mask, and NvMOT_Process emit failure when mask storage is missing. */
        const std::string status_path = std::string(dir) + "/sam2_status.json";
        CHECK(run_child([&]() {
                  setenv("MASKTRACKER_TEST_FAKE_MGX", "1", 1);
                  setenv("MASKTRACKER_SAM2_IMAGE_ONNX", VALID_ONNX, 1);
                  setenv("MASKTRACKER_SAM2_MEMORY_ONNX", VALID_ONNX, 1);
                  setenv("MASKTRACKER_SAM2_DECODER_ONNX", VALID_ONNX, 1);
                  if (sam2_open_prepare() != 1 || sam2_open_prepare() != 1 || !sam2_open_active())
                      return 1;
                  float buf[64] = {};
                  uint32_t mw = 0, mh = 0;
                  /* Invalid args + insufficient allocated capacity. */
                  if (sam2_open_segment(0, 0, 4, 4, nullptr, 64, &mw, &mh) != -1)
                      return 2;
                  if (sam2_open_segment(0, 0, 4, 4, buf, 1, &mw, &mh) != -1)
                      return 3;
                  /* Tiny w/h clamp to 1x1 + unset status env. */
                  unsetenv("MASKTRACKER_SAM2_STATUS");
                  if (sam2_open_segment(1, 1, 0.2f, 0.2f, buf, 64, &mw, &mh) != 0 || mw != 1 ||
                      mh != 1)
                      return 4;
                  /* Unwritable status path. */
                  setenv("MASKTRACKER_SAM2_STATUS", "/nonexistent_sam2_dir/status.json", 1);
                  if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != 0)
                      return 5;
                  /* Valid status path. */
                  setenv("MASKTRACKER_SAM2_STATUS", status_path.c_str(), 1);
                  if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != 0 || mw != 4 ||
                      mh != 4)
                      return 6;
                  /* run_graph step faults 1..10 + short output. */
                  for (int step = 1; step <= 10; ++step) {
                      g_fake_step_fail = step;
                      g_fake_call_index = 0;
                      g_fake_fail_on_run_call = 0;
                      if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != -1)
                          return 10 + step;
                  }
                  g_fake_step_fail = 0;
                  g_fake_short_out = 1;
                  if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != -1)
                      return 21;
                  g_fake_short_out = 0;
                  /* Fail specifically on memory (2nd call) and decoder (3rd call) run_graph. */
                  for (int which : {2, 3}) {
                      g_fake_step_fail = 5;
                      g_fake_call_index = 0;
                      g_fake_fail_on_run_call = which;
                      if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != -1)
                          return 20 + which;
                  }
                  g_fake_step_fail = 0;
                  g_fake_fail_on_run_call = 0;
                  /* Empty decoder mask. */
                  g_fake_zero_mask = 1;
                  if (sam2_open_segment(1, 1, 4.f, 4.f, buf, 64, &mw, &mh) != -1)
                      return 25;
                  g_fake_zero_mask = 0;
                  /* NvMOT_Process with SAM2 active and null output mask buffer -> emit error. */
                  NvMOTConfig cfg{};
                  cfg.computeConfig = NVMOTCOMP_CPU;
                  NvMOTContextHandle ctx = nullptr;
                  if (NvMOT_Init(&cfg, &ctx, nullptr) != NvMOTStatus_OK)
                      return 26;
                  NvMOTObjToTrack obj{};
                  obj.classId = 0;
                  obj.bbox = {10.f, 10.f, 8.f, 8.f};
                  obj.confidence = 0.9f;
                  obj.doTracking = true;
                  NvMOTFrame frame{};
                  frame.streamID = 1;
                  frame.frameNum = 1;
                  frame.doTracking = true;
                  frame.srcFrameWidth = 64;
                  frame.srcFrameHeight = 64;
                  frame.objectsIn.list = &obj;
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
                  /* First with valid output mask storage -> SAM2 segment succeeds in emit(). */
                  out_objs[0].mask.data = buf;
                  out_objs[0].mask.allocatedSize = 64;
                  if (NvMOT_Process(ctx, &pp, &out_batch) != NvMOTStatus_OK ||
                      out_objs[0].mask.width != 8 || out_objs[0].mask.height != 8) {
                      NvMOT_DeInit(ctx);
                      return 27;
                  }
                  /* Second with null output mask buffer -> emit error. */
                  frame.frameNum = 2;
                  out_objs[0].mask.data = nullptr;
                  out_objs[0].mask.allocatedSize = 0;
                  NvMOTStatus st = NvMOT_Process(ctx, &pp, &out_batch);
                  NvMOT_DeInit(ctx);
                  return st == NvMOTStatus_Error ? 0 : 28;
              }) == 0,
              "active SAM2 segment/status/fault paths and emit error");
        unlink(status_path.c_str());
    }

    unlink(junk.c_str());
    rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_masktracker_sam2: all checks passed\n");
    return 0;
}
