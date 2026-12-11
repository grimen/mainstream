// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Cloud2DeviceReceiver (includes/lib/msgbroker_c2d_receiver.hpp). Its context
// is the NvDsC2DContext of the open cloud-to-device session
// (src/apps/common/src/deepstream_c2d_msg.c), which connects to the broker
// and subscribes to the topic list; messages are parsed by
// nvds_c2d_parse_cloud_message and the sensor list by nvds_c2d_parse_sensor
// (deepstream_c2d_msg_util.c).
#include <cstdint>
#include <string>
#include <glib.h>
#include "deepstream_c2d_msg.h"
#include "deepstream_c2d_msg_util.h"
#include "lib/msgbroker_c2d_receiver.hpp"

namespace deepstream {
namespace {
void on_message(NvMsgBrokerErrorType status, void *message, int length, char *topic, void *user)
{
    if (status != NV_MSGBROKER_API_OK)
        return;
    static_cast<Cloud2DeviceReceiver *>(user)->handleMessage(
        topic, static_cast<const char *>(message), static_cast<unsigned int>(length));
}
}  // namespace

Cloud2DeviceReceiver::Cloud2DeviceReceiver() = default;
Cloud2DeviceReceiver::~Cloud2DeviceReceiver()
{
    disconnect();
}
Cloud2DeviceReceiver &Cloud2DeviceReceiver::getInstance()
{
    static Cloud2DeviceReceiver instance;
    return instance;
}
void Cloud2DeviceReceiver::connect(Config &config)
{
    if (context_)
        return;
    sensor_name_id_map_.clear();
    sensor_sr_session_id_map_.clear();
    if (!config.sensor_list_file.empty() && !parse_msgconv_config(config.sensor_list_file))
        return;
    config_path_ = config.config_file_path;
    // Topic lists are ';' separated, as deepstream-app's subscribe-topic-list.
    GPtrArray *topics = g_ptr_array_new_with_free_func(g_free);
    gchar **names = g_strsplit(config.topicList.c_str(), ";", -1);
    for (gchar **name = names; *name; ++name) {
        g_strstrip(*name);
        if (**name)
            g_ptr_array_add(topics, g_strdup(*name));
    }
    g_strfreev(names);
    NvDsMsgConsumerConfig consumer{};
    consumer.enable = TRUE;
    consumer.proto_lib = const_cast<gchar *>(config.proto_lib.c_str());
    consumer.conn_str = const_cast<gchar *>(config.conn_str.c_str());
    consumer.config_file_path =
        config_path_.empty() ? nullptr : const_cast<gchar *>(config_path_.c_str());
    consumer.topicList = topics;
    context_ = start_cloud_to_device_messaging(&consumer, on_message, this);
    g_ptr_array_unref(topics);
}
void Cloud2DeviceReceiver::disconnect()
{
    if (!context_)
        return;
    stop_cloud_to_device_messaging(context_);
    context_ = nullptr;
    sensor_sr_session_id_map_.clear();
}
// subscribe_cb (deepstream_c2d_msg.c): a sensor list maps sensor ids to camera
// numbers; without one the sensor id is the camera number. Unlike its atoi, a
// sensor id that is not a number is refused rather than read as camera 0.
bool Cloud2DeviceReceiver::handleMessage(const char *, const char *payload, unsigned int size)
{
    if (!payload || !size)
        return false;
    NvDsC2DMsg *message = nvds_c2d_parse_cloud_message(const_cast<char *>(payload), size);
    if (!message)
        return false;
    const auto *record = static_cast<NvDsC2DMsgSR *>(message->message);
    const std::string sensor = record->sensorStr;
    int64_t camera = -1;
    bool known = false;
    if (!sensor_name_id_map_.empty()) {
        const auto it = sensor_name_id_map_.find(sensor);
        known = it != sensor_name_id_map_.end();
        if (known)
            camera = it->second;
    }
    else {
        gint64 number = 0;
        known = g_ascii_string_to_signed(sensor.c_str(), 10, 0, G_MAXINT64, &number, nullptr);
        camera = number;
    }
    bool handled = false;
    const auto session = sensor_sr_session_id_map_.find(sensor);
    for (IHandler *handler : handlers_) {
        auto *controller = dynamic_cast<ISmartRecordingController *>(handler);
        if (!known || !controller)
            continue;
        if (message->type == NVDS_C2D_MSG_SR_START) {
            uint32_t id = 0;
            controller->startSmartRecord(camera, &id, static_cast<unsigned int>(record->startTime),
                                         record->duration, nullptr);
            sensor_sr_session_id_map_[sensor] = id;
            handled = true;
        }
        else if (session != sensor_sr_session_id_map_.end()) {
            controller->stopSmartRecord(camera, session->second);
            handled = true;
        }
    }
    if (handled && message->type == NVDS_C2D_MSG_SR_STOP)
        sensor_sr_session_id_map_.erase(sensor);
    nvds_c2d_release_message(message);
    return handled;
}
// The [sensorN] groups of the message converter config: each enabled group's
// "id" names camera N (nvds_c2d_parse_sensor).
bool Cloud2DeviceReceiver::parse_msgconv_config(const std::string &file_path)
{
    NvDsC2DContext context{};
    context.hashMap = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    const bool parsed = nvds_c2d_parse_sensor(&context, file_path.c_str());
    GHashTableIter it;
    gpointer key = nullptr;
    gpointer value = nullptr;
    g_hash_table_iter_init(&it, context.hashMap);
    while (g_hash_table_iter_next(&it, &key, &value))
        sensor_name_id_map_[static_cast<const char *>(key)] = *static_cast<gint *>(value);
    g_hash_table_unref(context.hashMap);
    return parsed;
}
}  // namespace deepstream
