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
#include "nvdstracker.h"

#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef VALID_ONNX
#define VALID_ONNX ""
#endif

extern "C" void *__real_dlopen(const char *name, int flags);
extern "C" void *__real_dlsym(void *lib, const char *name);

extern "C" void *__wrap_dlopen(const char *name, int flags)
{
    if (getenv("MASKTRACKER_TEST_NO_MIGRAPHX"))
        return nullptr;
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

    unlink(junk.c_str());
    rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_masktracker_sam2: all checks passed\n");
    return 0;
}
