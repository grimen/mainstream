// SPDX-License-Identifier: Apache-2.0
// Keep one IOU context alive while processing successive frames/reconfigurations.
#define main original_cpu_timing_main
#include "iou.cpp"
#undef main
int main(int argc, char **argv)
{
    if (!perf_memory_requested(argc, argv))
        return 2;
    size_t which;
    if (!strcmp(argv[1], "NvMOT_Process"))
        which = 2;
    else if (!strcmp(argv[1], "NvMOT_UpdateParams"))
        which = 6;
    else
        return 2;
    char *end;
    unsigned long n = strtoul(argv[2], &end, 10);
    if (*end || n < 1 || n > 4096)
        return 2;
    perf_prepare(argc, argv);
    struct perf_fixture fixture;
    perf_setup(&fixture, which);
    PERF_MEMORY_PROFILE(argv[1], n, dlsym(RTLD_DEFAULT, argv[1]), {
        ++fixture.frame.frameNum;
        fixture.frame.objectsIn.numFilled = 4;
        fixture.frame.objectsIn.detectionDone = true;
        for (unsigned i = 0; i < 4; ++i) {
            fixture.detections[i].bbox = {float(i * 100 + 10), 20, 32, 24};
            fixture.detections[i].confidence = 0.9f;
            fixture.detections[i].doTracking = true;
        }
        prepare_output(&fixture);
        perf_invoke(&fixture, which);
        perf_check(&fixture, which);
    });
    perf_cleanup(&fixture, which);
    return 0;
}
