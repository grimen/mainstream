// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include "source_config.hpp"

namespace {
// The Jetson CSI entry and the extra v4l2src props that camera_list.yaml
// documents as comments, enabled.
const char *kCsiCameras = R"(camera-list:
- camera-type: "CSI"
  camera-csi-sensor-id: 0
  camera-width: 1280
  camera-height: 720
  camera-fps-n: 30
  camera-fps-d: 1
- camera-type: "V4L2"
  camera-video-format: "YUY2"
  camera-width: 640
  camera-height: 480
  camera-fps-n: 30
  camera-fps-d: 1
  camera-v4l2-dev-node: 2
  gpu-id: 1
  nvbuf-mem-type: 2
  nvvideoconvert-copy-hw: 1
)";
// A source list without source-config uses nvurisrcbin.
const char *kDefaultBin = R"(source-list:
- uri: "file:///a.mp4"
  sensor-id: a
  sensor-name: A
)";

bool write(const std::string &path, const char *text)
{
    std::ofstream out(path);
    out << text;
    return static_cast<bool>(out);
}
}  // namespace

int main(int argc, char **argv)
{
    if (argc != 4)
        return 1;
    deepstream::SourceConfig cameras(argv[1]);
    if (!cameras.useCameraBin() || cameras.nCameraSources() != 1)
        return 2;
    const auto camera = cameras.getCameraInfo(0);
    if (camera.camera_type != "V4L2" || camera.camera_width != "640" ||
        camera.camera_height != "480" || camera.camera_fps_n != "30" ||
        camera.camera_fps_d != "1" || camera.camera_v4l2_dev_node != "2")
        return 3;
    // Fields the file leaves out keep the documented defaults.
    if (camera.camera_video_format != "NV12" || camera.camera_csi_sensor_id != -1 ||
        camera.gpu_id != 0 || camera.nvbuf_mem_type != 0 || camera.nvvideoconvert_copy_hw != 0)
        return 4;
    if (cameras.nSources() != 0 || cameras.useUriSrcBin() || cameras.useMultiUriSrcBin())
        return 5;
    deepstream::SourceConfig dynamic(argv[2]);
    if (!dynamic.useMultiUriSrcBin() || dynamic.nSources() != 2)
        return 6;

    deepstream::SourceConfig fixed(argv[3]);
    if (!fixed.useUriSrcBin() || fixed.useMultiUriSrcBin() || fixed.useCameraBin())
        return 7;
    if (fixed.nSources() != 2 || fixed.nCameraSources() != 0)
        return 8;
    if (fixed.listSensorIds() != "UniqueSensorId1;UniqueSensorId2" ||
        fixed.listSensorNames() != "UniqueSensorName1;UniqueSensorName2")
        return 9;
    const std::string uris = fixed.listUris();
    if (uris.find("sample_1080p_h264.mp4;") == std::string::npos ||
        uris.find("sample_1080p_h265.mp4") == std::string::npos)
        return 10;
    const auto second = fixed.getSensorInfo(1);
    if (second.sensor_id != "UniqueSensorId2" || second.sensor_name != "UniqueSensorName2")
        return 11;
    if (!fixed.getProperties()["file-loop"] || !fixed.getProperties()["file-loop"].as<bool>())
        return 12;
    try {
        fixed.getSensorInfo(2);
        return 13;
    }
    catch (const std::out_of_range &) {
    }
    try {
        fixed.getCameraInfo(0);
        return 14;
    }
    catch (const std::out_of_range &) {
    }

    char directory[] = "/tmp/sm-source-config-XXXXXX";
    if (!mkdtemp(directory))
        return 15;
    const std::string csi_path = std::string(directory) + "/cameras.yaml";
    const std::string default_path = std::string(directory) + "/sources.yaml";
    if (!write(csi_path, kCsiCameras) || !write(default_path, kDefaultBin))
        return 16;
    deepstream::SourceConfig csi(csi_path);
    const auto first = csi.getCameraInfo(0);
    const auto v4l2 = csi.getCameraInfo(1);
    int result = 0;
    if (csi.nCameraSources() != 2 || first.camera_type != "CSI" || first.camera_csi_sensor_id != 0)
        result = 17;
    else if (v4l2.camera_video_format != "YUY2" || v4l2.gpu_id != 1 || v4l2.nvbuf_mem_type != 2 ||
             v4l2.nvvideoconvert_copy_hw != 1)
        result = 18;
    deepstream::SourceConfig defaults(default_path);
    if (!result && (!defaults.useUriSrcBin() || defaults.nSources() != 1 ||
                    defaults.listUris() != "file:///a.mp4" || defaults.getProperties().size() != 0))
        result = 19;
    std::remove(csi_path.c_str());
    std::remove(default_path.c_str());
    rmdir(directory);
    return result;
}
