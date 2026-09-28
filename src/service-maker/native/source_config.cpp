// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <stdexcept>
#include "source_config.hpp"

namespace deepstream {
SourceConfig::SourceConfig(const std::string &path)
{
    auto root = YAML::LoadFile(path);
    const auto config = root["source-config"];
    const auto kind = config && config["source-bin"]
                          ? config["source-bin"].as<std::string>()
                          : (root["camera-list"] ? "camerabin" : "nvurisrcbin");
    use_nvmultiurisrcbin_ = kind == "nvmultiurisrcbin";
    use_nvurisrcbin_ = kind == "nvurisrcbin";
    use_camerabin_ = kind == "camerabin";
    properties_ = config ? config["properties"] : YAML::Node(YAML::NodeType::Map);
    const auto source_list = root["source-list"];
    if (source_list)
        for (const auto &item : source_list) {
            SensorInfo info;
            info.uri = item["uri"].as<std::string>("");
            info.sensor_id = item["sensor-id"].as<std::string>("");
            info.sensor_name = item["sensor-name"].as<std::string>("");
            sensor_info_.push_back(std::move(info));
        }
    const auto camera_list = root["camera-list"];
    if (camera_list)
        for (const auto &item : camera_list) {
            CameraInfo info;
            const auto field = [&](const char *name, std::string &target) {
                if (item[name])
                    target = item[name].as<std::string>();
            };
            field("camera-type", info.camera_type);
            field("camera-video-format", info.camera_video_format);
            field("camera-width", info.camera_width);
            field("camera-height", info.camera_height);
            field("camera-fps-n", info.camera_fps_n);
            field("camera-fps-d", info.camera_fps_d);
            field("camera-v4l2-dev-node", info.camera_v4l2_dev_node);
            if (item["camera-csi-sensor-id"])
                info.camera_csi_sensor_id = item["camera-csi-sensor-id"].as<int>();
            if (item["gpu-id"])
                info.gpu_id = item["gpu-id"].as<int>();
            if (item["nvbuf-mem-type"])
                info.nvbuf_mem_type = item["nvbuf-mem-type"].as<int>();
            if (item["nvvideoconvert-copy-hw"])
                info.nvvideoconvert_copy_hw = item["nvvideoconvert-copy-hw"].as<int>();
            camera_info_.push_back(std::move(info));
        }
}
uint32_t SourceConfig::nSources() const
{
    return sensor_info_.size();
}
uint32_t SourceConfig::nCameraSources() const
{
    return camera_info_.size();
}
std::string SourceConfig::listSensorIds() const
{
    std::string result;
    for (const auto &info : sensor_info_) {
        if (!result.empty())
            result += ";";
        result += info.sensor_id;
    }
    return result;
}
std::string SourceConfig::listSensorNames() const
{
    std::string result;
    for (const auto &info : sensor_info_) {
        if (!result.empty())
            result += ";";
        result += info.sensor_name;
    }
    return result;
}
std::string SourceConfig::listUris() const
{
    std::string result;
    for (const auto &info : sensor_info_) {
        if (!result.empty())
            result += ";";
        result += info.uri;
    }
    return result;
}
SensorInfo SourceConfig::getSensorInfo(uint32_t index) const
{
    return sensor_info_.at(index);
}
CameraInfo SourceConfig::getCameraInfo(uint32_t index) const
{
    return camera_info_.at(index);
}
const YAML::Node &SourceConfig::getProperties() const
{
    return properties_;
}
bool SourceConfig::useMultiUriSrcBin() const
{
    return use_nvmultiurisrcbin_;
}
bool SourceConfig::useUriSrcBin() const
{
    return use_nvurisrcbin_;
}
bool SourceConfig::useCameraBin() const
{
    return use_camerabin_;
}
}  // namespace deepstream
