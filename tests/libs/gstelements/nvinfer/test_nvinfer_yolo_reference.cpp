/* SPDX-License-Identifier: Apache-2.0 */
#include "nvdsinfer_custom_impl.h"
#include "mainstream_yolo_gpu_abi.h"
#include <cassert>
#include <dlfcn.h>
#include <vector>

int main(int argc, char **argv)
{
    assert(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    void *address = dlsym(lib, "NvDsInferParseYoloV11");
    assert(address);
    auto parse = reinterpret_cast<NvDsInferParseCustomFunc>(address);
    constexpr unsigned anchors = 7, classes = 3;
    std::vector<float> data((4 + classes) * anchors, 0.f);
    auto set = [&](unsigned a, float cx, float cy, float w, float h, float p0, float p1, float p2) {
        const float fields[] = {cx, cy, w, h, p0, p1, p2};
        for (unsigned f = 0; f < 4 + classes; ++f)
            data[f * anchors + a] = fields[f];
    };
    set(0, 32, 32, 20, 20, .5f, 0, 0);
    set(1, 32, 32, 20, 20, .1f, .9f, .9f);
    set(2, -1, -1, 10, 10, 0, 0, .8f);
    set(3, 32, 32, .5f, 8, 1, 0, 0);
    set(4, 32, 32, 10, 10, .499f, 0, 0);
    set(5, 32, 32, 10, 10, 0, 0, 0);
    set(6, 639.5f, 479.5f, 1, 1, 1, 0, 0);
    NvDsInferLayerInfo layer{};
    layer.dataType = FLOAT;
    layer.buffer = data.data();
    layer.inferDims.numDims = 2;
    layer.inferDims.d[0] = 4 + classes;
    layer.inferDims.d[1] = anchors;
    layer.inferDims.numElements = data.size();
    std::vector<NvDsInferLayerInfo> layers{layer};
    NvDsInferNetworkInfo network{640, 480, 3};
    NvDsInferParseDetectionParams params;
    params.numClassesConfigured = classes;
    params.perClassPreclusterThreshold = {.5f, .75f, .8f};
    std::vector<NvDsInferObjectDetectionInfo> boxes;
    assert(parse(layers, network, params, boxes));
    assert(boxes.size() == 4);
    assert(boxes[0].classId == 0 && boxes[0].detectionConfidence == .5f);
    assert(boxes[0].left == 22 && boxes[0].top == 22 && boxes[0].width == 20);
    assert(boxes[1].classId == 1 && boxes[1].detectionConfidence == .9f);
    assert(boxes[2].classId == 2 && boxes[2].left == 0 && boxes[2].top == 0);
    assert(boxes[2].width == 4 && boxes[2].height == 4);
    assert(boxes[3].left == 639 && boxes[3].top == 479 && boxes[3].width == 1);
    auto query =
        reinterpret_cast<MainstreamYoloGpuAbiQuery>(dlsym(lib, "mainstream_yolo_gpu_decode_abi"));
    assert(query && "reference library must explicitly opt in; names alone are insufficient");
    assert(query(address) == MAINSTREAM_YOLO_GPU_CHANNEL_MAJOR_V1);
    assert(query(nullptr) == 0);
    assert(query(dlsym(lib, "NvDsInferParseCustomYoloV8")) == 0);
    dlclose(lib);
}
