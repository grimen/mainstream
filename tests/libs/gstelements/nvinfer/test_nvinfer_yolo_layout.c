/* SPDX-License-Identifier: Apache-2.0 */
#include "nvinfer_yolo_gpu.h"
#include <assert.h>
#include <limits.h>
#include <string.h>

int main(void)
{
    int64_t dims[] = {8, 84, 8400};
    int64_t strides[] = {84 * 8400, 8400, 1};
    ProviderTensor out = {
        .ptr = (void *)1, .shape = dims, .shape_len = 3, .device = 1, .data_type = NV_PROV_FLOAT};
    NvInferYoloGpuSpec spec;
    assert(nvinfer_yolo_gpu_layout(&out, 3, 80, 640, 640, &spec) == 1);
    assert(spec.batch == 3 && spec.anchors == 8400 && spec.classes == 80);
    out.strides = strides;
    assert(nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec) == 1);
    strides[1]++;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    out.strides = NULL;
    assert(!nvinfer_yolo_gpu_layout(&out, 9, 80, 640, 640, &spec));
    assert(!nvinfer_yolo_gpu_layout(&out, 0, 80, 640, 640, &spec));
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 79, 640, 640, &spec));
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 0, 640, &spec));
    assert(!nvinfer_yolo_gpu_layout(NULL, 8, 80, 640, 640, &spec));
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, NULL));
    out.device = 0;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    out.device = 1;
    out.data_type = NV_PROV_HALF;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    out.data_type = NV_PROV_FLOAT;
    dims[2] = INT64_MAX;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    dims[2] = 0;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    dims[2] = 8400;
    out.shape_len = 2;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    out.shape_len = 3;
    out.ptr = NULL;
    assert(!nvinfer_yolo_gpu_layout(&out, 8, 80, 640, 640, &spec));
    return 0;
}
