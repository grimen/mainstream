// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <stdexcept>
#include "source_config.hpp"

namespace deepstream {
SourceConfig::SourceConfig(const std::string &path)
{
    auto root = YAML::LoadFile(path);
    const auto config = root["source-config"];
    const auto kind = config["source-bin"].as<std::string>("nvurisrcbin");
    use_nvmultiurisrcbin_ = kind == "nvmultiurisrcbin";
    use_nvurisrcbin_ = kind == "nvurisrcbin";
    use_camerabin_ = kind == "camerabin";
    properties_ = config["properties"];
    for (const auto &item : root["source-list"]) {
        SensorInfo info;
        info.uri = item["uri"].as<std::string>("");
        info.sensor_id = item["sensor-id"].as<std::string>("");
        info.sensor_name = item["sensor-name"].as<std::string>("");
        sensor_info_.push_back(std::move(info));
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
