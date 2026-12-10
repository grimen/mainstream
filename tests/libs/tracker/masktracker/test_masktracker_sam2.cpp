// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// MaskTracker open-SAM2 selection (src/libs/tracker/masktracker/sam2_open.h
// and the MASKTRACKER_SAM2_*_ONNX switches): with no switch set the tracker
// consumes upstream masks; once any switch is set, all three graphs must be
// given and must build, or NvMOT_Init fails instead of silently tracking
// without SAM2. Each case runs in a child process because the SAM2 choice is
// made once per process.
#include "nvdstracker.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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
static int init_with_env(const char *image, const char *memory, const char *decoder)
{
    pid_t pid = fork();
    if (pid == 0) {
        unsetenv("MASKTRACKER_SAM2_IMAGE_ONNX");
        unsetenv("MASKTRACKER_SAM2_MEMORY_ONNX");
        unsetenv("MASKTRACKER_SAM2_DECODER_ONNX");
        if (image)
            setenv("MASKTRACKER_SAM2_IMAGE_ONNX", image, 1);
        if (memory)
            setenv("MASKTRACKER_SAM2_MEMORY_ONNX", memory, 1);
        if (decoder)
            setenv("MASKTRACKER_SAM2_DECODER_ONNX", decoder, 1);
        int result = 0;
        for (int round = 0; round < 2; round++) {
            NvMOTConfig cfg{};
            cfg.computeConfig = NVMOTCOMP_CPU;
            NvMOTContextHandle ctx = nullptr;
            NvMOTConfigResponse resp{};
            if (NvMOT_Init(&cfg, &ctx, &resp) != NvMOTStatus_OK)
                exit(round == 0 ? 1 : 3);
            NvMOT_DeInit(ctx);
            result = round == 0 ? 0 : 2;
        }
        exit(result);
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

    unlink(junk.c_str());
    rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("nvmot_masktracker_sam2: all checks passed\n");
    return 0;
}
