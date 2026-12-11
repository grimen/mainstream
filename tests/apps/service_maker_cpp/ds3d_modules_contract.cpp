// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// lidar_feeder and ensemble_render, the DS3D Service Maker modules, driven
// with DS3D datamaps end to end:
//
//  - lidar_feeder (sources/modules/lidar_feeder) is a DataFeeder whose
//    provider loads the ds3d::dataloader named by its "config-path"
//    component config, reads one datamap per buffer and ends the stream at
//    the loader's end of stream. The loader here is the open lidar file
//    reader (src/utils/ds3d/dataloader/lidarsource, createLidarFileLoader),
//    configured as its README shows, reading frames from CPU memory.
//  - ensemble_render (sources/modules/ensemble_render) is a DataReceiver
//    whose consumer loads the ds3d::datarender named by its "config-path",
//    starts it and renders the first datamap of every buffer. The render is
//    a test library that counts what it is handed.
#include <dlfcn.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>
#include <string>
#include <gst/gst.h>
#include "pipeline.hpp"

using namespace deepstream;

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

std::string temp_dir()
{
    char path[] = "/tmp/sm-ds3d-XXXXXX";
    return mkdtemp(path);
}

template <typename T> T render_value(const char *symbol)
{
    void *library = dlopen(SM_TEST_DS3D_RENDER, RTLD_NOW | RTLD_NOLOAD);
    if (!library)
        return T{};
    auto fn = reinterpret_cast<T (*)()>(dlsym(library, symbol));
    T value = fn ? fn() : T{};
    dlclose(library);
    return value;
}

void lidar_frames_reach_the_render()
{
    const std::string dir = temp_dir();
    // Two lidar frames of 4 XYZI points each (FP32).
    for (int frame = 0; frame < 2; ++frame) {
        std::ofstream out(dir + "/frame" + std::to_string(frame) + ".bin", std::ios::binary);
        for (int i = 0; i < 16; ++i) {
            const float value = static_cast<float>(frame * 100 + i);
            out.write(reinterpret_cast<const char *>(&value), sizeof value);
        }
    }
    std::ofstream(dir + "/lidar_list.yaml") << "source-list:\n"
                                               "  - 0: frame0.bin\n"
                                               "  - 100: frame1.bin\n";
    const std::string loader = dir + "/lidar_source.yaml";
    std::ofstream(loader) << "name: lidarsrc\n"
                             "type: ds3d::dataloader\n"
                             "out_caps: ds3d/datamap\n"
                             "custom_lib_path: " SM_TEST_LIDAR_LOADER "\n"
                             "custom_create_function: createLidarFileLoader\n"
                             "config_body:\n"
                             "  data_config_file: lidar_list.yaml\n"
                             "  points_num: 4\n"
                             "  mem_type: cpu\n"
                             "  mem_pool_size: 4\n"
                             "  element_size: 4\n"
                             "  element_stride: 4\n"
                             "  file_loop: false\n"
                             "  data_type: FP32\n"
                             "  output_datamap_key: DS3D::LidarXYZI\n";
    const std::string render = dir + "/render.yaml";
    std::ofstream(render) << "name: counter\n"
                             "type: ds3d::datarender\n"
                             "in_caps: ds3d/datamap\n"
                             "custom_lib_path: " SM_TEST_DS3D_RENDER "\n"
                             "custom_create_function: createSmTestRender\n"
                             "config_body:\n"
                             "  key: DS3D::LidarXYZI\n";
    {
        Pipeline pipeline("ds3d-modules");
        pipeline.add("appsrc", "appsrc", "caps", "ds3d/datamap")
            .add("appsink", "appsink", "emit-signals", true, "sync", false);
        pipeline.link("appsrc", "appsink");
        pipeline.attach("appsrc", "lidar_feeder", "lidar", "need-data/enough-data");
        pipeline["appsrc"].getSignalHandler("lidar")->set("config-path", loader);
        pipeline.attach("appsink", "ensemble_render", "render", "new-sample");
        pipeline["appsink"].getSignalHandler("render")->set("config-path", render);
        pipeline.start().wait();  // the loader's end of stream ends the pipeline
    }
    CHECK(render_value<int>("sm_test_render_started") == 1);
    CHECK(render_value<int>("sm_test_render_frames") == 2);
    CHECK(render_value<int>("sm_test_render_points") == 4);
    // The second frame's first X is the file's first float.
    CHECK(render_value<float>("sm_test_render_first_x") == 100.0f);
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    lidar_frames_reach_the_render();
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
