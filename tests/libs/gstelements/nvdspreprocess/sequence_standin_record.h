/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* What the stand-in sequence library saw; shared by the library and its test. */
#ifndef SEQUENCE_STANDIN_RECORD_H
#define SEQUENCE_STANDIN_RECORD_H

#include <cstdint>
#include <string>
#include <vector>

struct StandinUnit {
    int source_id = -1;
    long frame_num = -1;
    float left = 0.f, top = 0.f, width = 0.f, height = 0.f;
    double scale_x = 0.0, scale_y = 0.0;
    bool roi_frame_meta = false; /* roi_meta.frame_meta == frame_meta */
    unsigned conv_w = 0, conv_h = 0, conv_pitch = 0;
    bool conv_same_ptr = false; /* converted_buffer->dataPtr == converted_frame_ptr */
    bool on_device = false;     /* converted_frame_ptr is HIP device memory */
    std::vector<uint8_t> rgb;   /* H rows of batch pitch bytes */
};

struct StandinCall {
    int scaling_pool_format = -1;
    uint32_t pitch = 0;
    bool has_batch_meta = false;
    bool has_inbuf = false;
    /* CustomTensorParams as the plugin handed it in. */
    std::vector<int> entry_shape;
    std::string entry_tensor_name;
    size_t entry_rois = 0;
    bool returned_ready = false;
    std::vector<StandinUnit> units;
};

struct StandinRecord {
    int init_calls = 0;
    int deinit_calls = 0;
    std::vector<int> init_shape;
    std::string init_tensor_name;
    int init_memory_type = -1;
    uint64_t init_buffer_size = 0;
    unsigned init_unique_id = 0;
    std::string init_config_path;
    std::vector<StandinCall> calls;
    float tensor_value = 0.f;
    void *tensor_ptr = nullptr;
};

typedef StandinRecord *(*StandinRecordFn)(void);

#endif
