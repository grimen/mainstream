/* SPDX-License-Identifier: Apache-2.0 */
#include "nvinfer_yolo_gpu.h"
#include "nvdsinfer_custom_impl.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <dlfcn.h>
#include <limits>
#include <vector>
#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>

static unsigned allocations, pinned_allocations, copy_failure, wait_failure, allocation_failure;
extern "C" hipError_t __real_hipMalloc(void **, size_t);
extern "C" hipError_t __real_hipHostMalloc(void **, size_t, unsigned);
extern "C" hipError_t __real_hipMemcpyAsync(void *, const void *, size_t, hipMemcpyKind,
                                            hipStream_t);
extern "C" hipError_t __real_hipStreamSynchronize(hipStream_t);
extern "C" hipError_t __wrap_hipMalloc(void **p, size_t bytes)
{
    ++allocations;
    if (allocation_failure) {
        --allocation_failure;
        return hipErrorOutOfMemory;
    }
    return __real_hipMalloc(p, bytes);
}
extern "C" hipError_t __wrap_hipHostMalloc(void **p, size_t bytes, unsigned flags)
{
    ++pinned_allocations;
    return __real_hipHostMalloc(p, bytes, flags);
}
extern "C" hipError_t __wrap_hipMemcpyAsync(void *d, const void *s, size_t n, hipMemcpyKind k,
                                            hipStream_t stream)
{
    if (copy_failure) {
        --copy_failure;
        return hipErrorInvalidValue;
    }
    return __real_hipMemcpyAsync(d, s, n, k, stream);
}
extern "C" hipError_t __wrap_hipStreamSynchronize(hipStream_t stream)
{
    if (wait_failure) {
        --wait_failure;
        return hipErrorInvalidValue;
    }
    return __real_hipStreamSynchronize(stream);
}

constexpr unsigned classes = 3, features = 4 + classes;

static std::vector<float> fixture(unsigned batch, unsigned anchors, bool dense)
{
    std::vector<float> data(batch * features * anchors);
    for (unsigned b = 0; b < batch; ++b) {
        for (unsigned a = 0; a < anchors; ++a) {
            float fields[] = {float((a + 17 * b) % 651) - 5,
                              float((a + 23 * b) % 490) - 5,
                              a % 13 ? 20.f : .5f,
                              a % 17 ? 16.f : .5f,
                              dense ? .75f : (a % 97 ? .1f : .5f),
                              a % 113 ? .1f : .9f,
                              a % 113 ? .1f : .9f};
            for (unsigned f = 0; f < features; ++f)
                data[(b * features + f) * anchors + a] = fields[f];
        }
    }
    return data;
}

/* The oracle is the unchanged CPU callback of the open reference parser. */
static void expect_reference(NvDsInferParseCustomFunc parse, const std::vector<float> &data,
                             unsigned actual, unsigned anchors, const float *thresholds,
                             const NvInferYoloGpuBox *boxes, const uint32_t *counts)
{
    for (unsigned b = 0; b < actual; ++b) {
        NvDsInferLayerInfo layer{};
        layer.buffer = const_cast<float *>(data.data()) + b * features * anchors;
        layer.dataType = FLOAT;
        layer.inferDims.numDims = 2;
        layer.inferDims.d[0] = features;
        layer.inferDims.d[1] = anchors;
        layer.inferDims.numElements = features * anchors;
        NvDsInferNetworkInfo network{640, 480, 3};
        NvDsInferParseDetectionParams params;
        params.numClassesConfigured = classes;
        params.perClassPreclusterThreshold = std::vector<float>(thresholds, thresholds + classes);
        std::vector<NvDsInferObjectDetectionInfo> expected;
        assert(parse({layer}, network, params, expected));
        assert(counts[b] == expected.size());
        for (unsigned i = 0; i < counts[b]; ++i) {
            const auto &got = boxes[b * anchors + i];
            const auto &want = expected[i];
            assert(got.class_id == want.classId && got.confidence == want.detectionConfidence);
            assert(got.left == want.left && got.top == want.top);
            assert(got.width == want.width && got.height == want.height);
            if (i)
                assert(boxes[b * anchors + i - 1].anchor < got.anchor);
        }
    }
}

static void check_case(NvDsInferParseCustomFunc parse, unsigned batch, unsigned actual,
                       unsigned anchors, bool dense)
{
    std::vector<float> data = fixture(batch, anchors, dense);
    float *device = nullptr;
    assert(hipMalloc(&device, data.size() * sizeof(float)) == hipSuccess);
    assert(hipMemcpy(device, data.data(), data.size() * sizeof(float), hipMemcpyHostToDevice) ==
           hipSuccess);
    int64_t dims[] = {batch, features, anchors};
    ProviderTensor out{};
    out.ptr = device;
    out.device = 1;
    out.shape = dims;
    out.shape_len = 3;
    NvInferYoloGpuSpec spec;
    assert(nvinfer_yolo_gpu_layout(&out, actual, classes, 640, 480, &spec));
    float thresholds[] = {.5f, .75f, .8f};
    NvInferYoloGpu *state = nullptr;
    assert(nvinfer_yolo_gpu_prepare(&state, &spec, thresholds) == 1);
    unsigned prepared_allocations = allocations, prepared_pinned = pinned_allocations;
    const NvInferYoloGpuBox *first_storage = nullptr;
    for (int repeat = 0; repeat < 3; ++repeat) {
        assert(nvinfer_yolo_gpu_prepare(&state, &spec, thresholds) == 1);
        /* An error another HIP call left behind on this thread, which its
         * caller tolerated, is not a failure of this decode. */
        if (repeat == 1)
            assert(__real_hipMalloc(nullptr, 16) != hipSuccess);
        const NvInferYoloGpuBox *boxes = nullptr;
        const uint32_t *counts = nullptr;
        assert(nvinfer_yolo_gpu_decode(state, device, &spec, &boxes, &counts) == 1);
        assert(allocations == prepared_allocations && pinned_allocations == prepared_pinned);
        assert(!nvinfer_yolo_gpu_pending(state));
        if (repeat)
            assert(boxes == first_storage);
        first_storage = boxes;
        expect_reference(parse, data, actual, anchors, thresholds, boxes, counts);
    }
    /* Reject nonfinite input for the entire batch before any metadata attaches. */
    data[anchors * 4] = std::numeric_limits<float>::quiet_NaN();
    assert(hipMemcpy(device, data.data(), data.size() * sizeof(float), hipMemcpyHostToDevice) ==
           hipSuccess);
    const NvInferYoloGpuBox *boxes = nullptr;
    const uint32_t *counts = nullptr;
    assert(nvinfer_yolo_gpu_decode(state, device, &spec, &boxes, &counts) == 0);
    assert(boxes == nullptr && counts == nullptr && !nvinfer_yolo_gpu_pending(state));
    assert(nvinfer_yolo_gpu_destroy(state) == 0);
    /* Failed copies/waits expose no stale data. Retirement may be retried,
     * but a poisoned decoder is never used for another run. */
    for (unsigned failure = 0; failure < 3; ++failure) {
        state = nullptr;
        assert(nvinfer_yolo_gpu_prepare(&state, &spec, thresholds) == 1);
        if (failure == 0)
            copy_failure = 1;
        else
            wait_failure = failure;
        assert(nvinfer_yolo_gpu_decode(state, device, &spec, &boxes, &counts) == -1);
        assert(boxes == nullptr && counts == nullptr);
        assert(bool(nvinfer_yolo_gpu_pending(state)) == (failure == 2));
        assert(nvinfer_yolo_gpu_decode(state, device, &spec, &boxes, &counts) == -1);
        assert(nvinfer_yolo_gpu_destroy(state) == 0);
    }
    state = nullptr;
    allocation_failure = 1;
    assert(nvinfer_yolo_gpu_prepare(&state, &spec, thresholds) == -1 && state == nullptr);
    thresholds[0] = std::numeric_limits<float>::infinity();
    assert(nvinfer_yolo_gpu_prepare(&state, &spec, thresholds) == 0 && state == nullptr);
    assert(hipFree(device) == hipSuccess);
}

/* One decoder follows its engine across batch sizes and thresholds: a larger
 * batch or changed thresholds replace the prepared storage, a smaller batch
 * reuses it, and a replacement that cannot allocate leaves it usable. */
static void check_replacement(NvDsInferParseCustomFunc parse)
{
    constexpr unsigned batch = 4, anchors = 8400;
    std::vector<float> data = fixture(batch, anchors, false);
    float *device = nullptr;
    assert(hipMalloc(&device, data.size() * sizeof(float)) == hipSuccess);
    assert(hipMemcpy(device, data.data(), data.size() * sizeof(float), hipMemcpyHostToDevice) ==
           hipSuccess);
    int64_t dims[] = {batch, features, anchors};
    ProviderTensor out{};
    out.ptr = device;
    out.device = 1;
    out.shape = dims;
    out.shape_len = 3;
    NvInferYoloGpuSpec one, full;
    assert(nvinfer_yolo_gpu_layout(&out, 1, classes, 640, 480, &one));
    assert(nvinfer_yolo_gpu_layout(&out, batch, classes, 640, 480, &full));
    const float thresholds[] = {.5f, .75f, .8f};
    /* Admits the low class-0 scores and rejects the class-1 scores: both
     * directions differ from the first set. */
    const float changed[] = {.05f, .95f, .8f};
    const NvInferYoloGpuBox *boxes = nullptr;
    const uint32_t *counts = nullptr;
    NvInferYoloGpu *state = nullptr;
    assert(nvinfer_yolo_gpu_prepare(&state, &one, thresholds) == 1);
    assert(nvinfer_yolo_gpu_decode(state, device, &one, &boxes, &counts) == 1);
    expect_reference(parse, data, 1, anchors, thresholds, boxes, counts);
    uint32_t first_count = counts[0];

    assert(nvinfer_yolo_gpu_prepare(&state, &full, thresholds) == 1);
    assert(nvinfer_yolo_gpu_decode(state, device, &full, &boxes, &counts) == 1);
    expect_reference(parse, data, batch, anchors, thresholds, boxes, counts);

    unsigned device_allocations = allocations, pinned = pinned_allocations;
    assert(nvinfer_yolo_gpu_prepare(&state, &one, thresholds) == 1);
    assert(allocations == device_allocations && pinned_allocations == pinned);
    assert(nvinfer_yolo_gpu_decode(state, device, &one, &boxes, &counts) == 1);
    expect_reference(parse, data, 1, anchors, thresholds, boxes, counts);

    assert(nvinfer_yolo_gpu_prepare(&state, &full, changed) == 1);
    assert(nvinfer_yolo_gpu_decode(state, device, &full, &boxes, &counts) == 1);
    expect_reference(parse, data, batch, anchors, changed, boxes, counts);
    assert(counts[0] != first_count);

    NvInferYoloGpu *kept = state;
    allocation_failure = 1;
    assert(nvinfer_yolo_gpu_prepare(&state, &full, thresholds) == -1);
    assert(allocation_failure == 0 && state == kept && !nvinfer_yolo_gpu_pending(state));
    assert(nvinfer_yolo_gpu_prepare(&state, &full, changed) == 1);
    assert(nvinfer_yolo_gpu_decode(state, device, &full, &boxes, &counts) == 1);
    expect_reference(parse, data, batch, anchors, changed, boxes, counts);
    assert(nvinfer_yolo_gpu_destroy(state) == 0);
    assert(hipFree(device) == hipSuccess);
}
#endif
int main(int argc, char **argv)
{
#ifdef MAINSTREAM_HAVE_HIP
    int devices = 0;
    if (hipGetDeviceCount(&devices) != hipSuccess || devices == 0) {
        puts("SKIP: no HIP device");
        return 0;
    }
    assert(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    auto parse = reinterpret_cast<NvDsInferParseCustomFunc>(dlsym(lib, "NvDsInferParseYoloV11"));
    assert(parse);
    check_case(parse, 1, 1, 7, false);
    check_case(parse, 4, 3, 8400, false);
    check_case(parse, 8, 8, 8400, false);
    check_case(parse, 4, 2, 8400, true);
    check_replacement(parse);
    dlclose(lib);
#else
    (void)argc;
    (void)argv;
    puts("SKIP: no HIP build");
#endif
}
