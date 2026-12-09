// SPDX-License-Identifier: Apache-2.0
// Metadata-only IOU workload from the public NvMOT interface and SDK YAML keys.
#include "nvdstracker.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#ifdef PERF_NVDCF_QUERY
static const char *perf_names[] = {"NvMOT_Query"};
static const int perf_serial = 0;
static NvMOTContextHandle shared_context;
static void release_shared_context()
{
    NvMOT_DeInit(shared_context);
}
#else
static const char *perf_names[] = {
    "NvMOT_Init",          "NvMOT_DeInit",           "NvMOT_Process",     "NvMOT_Query",
    "NvMOT_RemoveStreams", "NvMOT_RetrieveMiscData", "NvMOT_UpdateParams"};
static const int perf_serial = 1;
#endif
static char config_path[4096] = "/tmp/interface-iou-XXXXXX";
static const std::string update = "DataAssociator:\n  minMatchingScore4Iou: 0.2\n";
static void remove_config()
{
    unlink(config_path);
}
struct perf_fixture {
    NvMOTContextHandle context;
    NvMOTConfig config;
    NvMOTConfigResponse response;
    NvMOTPerTransformBatchConfig transform;
    NvMOTQuery query;
    NvMOTFrame frame;
    NvMOTObjToTrack detections[4];
    NvMOTTrackedObj tracked[32];
    NvMOTTrackedObjList list;
    NvMOTTrackedObjBatch batch;
    NvMOTProcessParams params;
    NvMOTTrackerMiscData misc;
    NvMOTStatus rc;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argv;
    if (argc != 3 && argc != 4)
        return;
    int fd = mkstemp(config_path);
    assert(fd >= 0);
    FILE *file = fdopen(fd, "w");
    assert(file);
    fputs("%YAML:1.0\nBaseConfig:\n  minDetectorConfidence: 0\n"
          "TargetManagement:\n  preserveStreamUpdateOrder: 1\n  maxTargetsPerStream: 16\n"
          "  probationAge: 1\n  maxShadowTrackingAge: 5\n"
          "TrajectoryManagement:\n  useUniqueID: 0\n"
          "DataAssociator:\n  dataAssociatorType: 0\n  associationMatcherType: 0\n"
          "  minMatchingScore4Iou: 0.1\n  matchingScoreWeight4Iou: 1.0\n",
          file);
#ifdef PERF_NVDCF_QUERY
    fputs("VisualTracker:\n  visualTrackerType: 1\n  useHog: 1\n  useColorNames: 1\n  "
          "featureImgSizeLevel: 1\n",
          file);
#endif
    assert(!fclose(file));
    assert(!atexit(remove_config));
}
static void prepare_output(struct perf_fixture *f)
{
    memset(f->tracked, 0, sizeof(f->tracked));
    f->list = {};
    f->list.list = f->tracked;
    f->list.numAllocated = 32;
    f->batch = {};
    f->batch.list = &f->list;
    f->batch.numAllocated = 1;
    f->batch.numFilled = 1;
}
static void process(struct perf_fixture *f)
{
    prepare_output(f);
    assert(NvMOT_Process(f->context, &f->params, &f->batch) == NvMOTStatus_OK);
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
#ifdef PERF_NVDCF_QUERY
    which = 3;
#endif
    memset(f, 0, sizeof(*f));
    f->config.computeConfig = NVMOTCOMP_CPU;
    f->config.maxStreams = 1;
    f->config.maxBufSurfAddrSize = 16;
    f->transform.maxWidth = 640;
    f->transform.maxHeight = 480;
    f->transform.maxPitch = 640 * 4;
    f->transform.maxSize = 640 * 480 * 4;
    f->config.perTransformBatchConfig = &f->transform;
#ifdef PERF_NVDCF_QUERY
    f->config.numTransforms = 1;
#endif
    f->config.customConfigFilePath = config_path;
    f->config.customConfigFilePathSize = (uint16_t)strlen(config_path);
    f->frame.streamID = 7;
    f->frame.srcFrameWidth = 640;
    f->frame.srcFrameHeight = 480;
    f->frame.doTracking = true;
    f->frame.objectsIn.list = f->detections;
    f->frame.objectsIn.numAllocated = f->frame.objectsIn.numFilled = 4;
    f->frame.objectsIn.detectionDone = true;
    for (unsigned i = 0; i < 4; ++i) {
        f->detections[i].bbox = {float(i * 100 + 10), 20, 32, 24};
        f->detections[i].confidence = 0.9f;
        f->detections[i].doTracking = true;
    }
    f->params.numFrames = 1;
    f->params.frameList = &f->frame;
    if (which != 0) {
#ifdef PERF_NVDCF_QUERY
        if (!shared_context) {
            assert(NvMOT_Init(&f->config, &shared_context, &f->response) == NvMOTStatus_OK);
            assert(shared_context && f->response.summaryStatus == NvMOTConfigStatus_OK);
            assert(!atexit(release_shared_context));
        }
        f->context = shared_context;
#else
        assert(NvMOT_Init(&f->config, &f->context, &f->response) == NvMOTStatus_OK);
        assert(f->context && f->response.summaryStatus == NvMOTConfigStatus_OK);
#endif
        for (unsigned i = 0; which != 3 && i < 4; ++i) {
            f->frame.frameNum = i;
            process(f);
        }
        f->frame.frameNum = 4;
    }
    f->query.contextHandle = f->context;
    prepare_output(f);
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
#ifdef PERF_NVDCF_QUERY
    which = 3;
#endif
    switch (which) {
        case 0:
            f->rc = NvMOT_Init(&f->config, &f->context, &f->response);
            break;
        case 1:
            NvMOT_DeInit(f->context);
            f->context = nullptr;
            break;
        case 2:
            f->rc = NvMOT_Process(f->context, &f->params, &f->batch);
            break;
        case 3:
            f->rc = NvMOT_Query((uint16_t)strlen(config_path), config_path, &f->query);
            break;
        case 4:
            f->rc = NvMOT_RemoveStreams(f->context, 7);
            break;
        case 5:
            f->rc = NvMOT_RetrieveMiscData(f->context, &f->params, &f->misc);
            break;
        case 6:
            f->rc = NvMOT_UpdateParams(f->context, update);
            break;
    }
}
static void check_tracks(struct perf_fixture *f)
{
    assert(f->batch.numFilled == 1 && f->list.numFilled == 4 && f->list.valid);
    assert(f->list.streamID == 7 && f->list.frameNum == f->frame.frameNum);
    for (unsigned i = 0; i < 4; ++i) {
        auto &o = f->tracked[i];
        assert(o.classId == 0 && o.bbox.width > 0 && o.bbox.height > 0);
        assert(o.bbox.x >= 0 && o.bbox.x + o.bbox.width <= 640);
        assert(o.bbox.y >= 0 && o.bbox.y + o.bbox.height <= 480);
        for (unsigned j = 0; j < i; ++j)
            assert(o.trackingId != f->tracked[j].trackingId);
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
#ifdef PERF_NVDCF_QUERY
    which = 3;
#endif
    if (which == 1) {
        assert(!f->context);
        return;
    }
    assert(f->rc == NvMOTStatus_OK);
    if (which == 0)
        assert(f->context && f->response.summaryStatus == NvMOTConfigStatus_OK);
    if (which == 3) {
#ifdef PERF_NVDCF_QUERY
        assert(f->query.numTransforms == 1);
        assert(f->query.colorFormats[0] == NVBUF_COLOR_FORMAT_RGBA ||
               f->query.colorFormats[0] == NVBUF_COLOR_FORMAT_NV12);
#else
        assert(f->query.numTransforms == 0);
#endif
        assert((f->query.batchMode & NvMOTBatchMode_Batch) && f->query.maxTargetsPerStream >= 4);
    }
    if (which == 2)
        check_tracks(f);
    if (which == 4) {
        /* Removed streams create new tentative tracks; let probation complete. */
        for (unsigned i = 0; i < 4; ++i) {
            ++f->frame.frameNum;
            process(f);
        }
        check_tracks(f);
    }
    if (which == 6) {
        process(f);
        check_tracks(f);
    }
    if (which == 5)
        assert(!f->misc.pPastFrameObjBatch && !f->misc.pTerminatedTrackBatch &&
               !f->misc.pShadowTrackBatch);
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
#ifndef PERF_NVDCF_QUERY
    if (f->context)
        NvMOT_DeInit(f->context);
#else
    (void)f;
#endif
}
#include "bench_driver.h"
