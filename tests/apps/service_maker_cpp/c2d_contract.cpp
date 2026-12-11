// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for Cloud2DeviceReceiver (includes/lib/
// msgbroker_c2d_receiver.hpp) and the smart_recording_action module that
// uses it (src/service-maker/sources/modules/smart_recording_action).
//
//  - The receiver's context is an NvDsC2DContext, the cloud-to-device
//    session of src/apps/common/src/deepstream_c2d_msg.c: it connects with
//    nv_msgbroker_connect and subscribes to its topic list. Messages are the
//    smart record commands nvds_c2d_parse_cloud_message reads
//    (deepstream_c2d_msg_util.c): "command" start-recording / stop-recording,
//    "start", "end" and "sensor.id".
//  - A sensor id is looked up in the [sensorN] groups of the sensor list
//    (nvds_c2d_parse_sensor: "id" of each enabled group); without a sensor
//    list it is the camera number itself (subscribe_cb in
//    deepstream_c2d_msg.c). Topic lists are ';' separated, as
//    deepstream-app's subscribe-topic-list key.
//  - smart_recording_action reads proto-lib, conn-str, msgconv-config-file,
//    proto-config-file and topic-list when an action is attached and maps
//    object "name_N" to camera N.
//
// nv_msgbroker_subscribe is replaced here so the test holds the subscription
// callback the broker would call with each message.
#include <atomic>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>
#include <gst/gst.h>
#include "common_factory.hpp"
#include "lib/msgbroker_c2d_receiver.hpp"
#include "nvmsgbroker.h"
#include "pipeline.hpp"
#include "signal_emitter.hpp"

namespace {
nv_msgbroker_subscribe_cb_t g_callback = nullptr;
void *g_callback_user = nullptr;
std::vector<std::string> g_topics;
bool g_refuse_subscribe = false;
}  // namespace

extern "C" NvMsgBrokerErrorType nv_msgbroker_subscribe(NvMsgBrokerClientHandle handle,
                                                       char **topics, int num_topics,
                                                       nv_msgbroker_subscribe_cb_t cb,
                                                       void *user_ctx)
{
    if (!handle || g_refuse_subscribe)
        return NV_MSGBROKER_API_ERR;
    g_topics.assign(topics, topics + num_topics);
    g_callback = cb;
    g_callback_user = user_ctx;
    return NV_MSGBROKER_API_OK;
}

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

template <typename F> void section(const char *name, F &&fn)
{
    std::fprintf(stderr, "section %s\n", name);
    try {
        fn();
    }
    catch (const std::exception &error) {
        std::fprintf(stderr, "%s: unexpected exception: %s\n", name, error.what());
        ++failures;
    }
}

using namespace deepstream;

std::string utc(time_t offset)
{
    time_t now = time(nullptr) + offset;
    struct tm parts;
    gmtime_r(&now, &parts);
    char text[64];
    strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S.000Z", &parts);
    return text;
}
std::string start_message(const std::string &sensor, int ago, int length)
{
    return "{\"command\": \"start-recording\", \"start\": \"" + utc(-ago) + "\", \"end\": \"" +
           utc(-ago + length) + "\", \"sensor\": {\"id\": \"" + sensor + "\"}}";
}
std::string stop_message(const std::string &sensor)
{
    return "{\"command\": \"stop-recording\", \"sensor\": {\"id\": \"" + sensor + "\"}}";
}
void deliver(const std::string &message, const char *topic = "sr-test")
{
    if (g_callback)
        g_callback(NV_MSGBROKER_API_OK, const_cast<char *>(message.data()),
                   static_cast<int>(message.size()), const_cast<char *>(topic), g_callback_user);
}

struct Call {
    int64_t camera;
    uint32_t session;
    unsigned start;
    unsigned duration;
};
class Recorder final : public Cloud2DeviceReceiver::ISmartRecordingController {
  public:
    void startSmartRecord(int64_t camera, uint32_t *session, unsigned int start,
                          unsigned int duration, void *) override
    {
        *session = next_session;
        starts.push_back({camera, *session, start, duration});
        ++next_session;
    }
    void stopSmartRecord(int64_t camera, uint32_t session) override
    {
        stops.push_back({camera, session, 0, 0});
    }
    uint32_t next_session = 40;
    std::vector<Call> starts;
    std::vector<Call> stops;
};
class Bystander final : public Cloud2DeviceReceiver::IHandler {};

std::string sensor_list()
{
    char path[] = "/tmp/sm-c2d-sensors-XXXXXX";
    const int fd = mkstemp(path);
    close(fd);
    std::ofstream(path) << "[sensor0]\nenable=1\nid=CAM-A\n\n"
                           "[sensor1]\nenable=1\nid=CAM-B\n\n"
                           "[sensor2]\nenable=0\nid=CAM-C\n";
    return path;
}

void receiver_maps_sensors_to_cameras()
{
    Cloud2DeviceReceiver receiver;
    CHECK(!receiver.isConnected());
    Recorder recorder;
    Bystander bystander;
    receiver.addHandler(&bystander);
    receiver.addHandler(&recorder);
    CHECK(receiver.hasHandler(&recorder));
    Cloud2DeviceReceiver::Config config;
    config.proto_lib = "libnvds_kafka_proto.so";
    config.conn_str = "c2d-contract";
    config.topicList = "sr-test;sr-other";
    config.sensor_list_file = sensor_list();
    receiver.connect(config);
    CHECK(receiver.isConnected());
    CHECK((g_topics == std::vector<std::string>{"sr-test", "sr-other"}));

    // A start message for CAM-B records camera 1.
    deliver(start_message("CAM-B", 3, 5));
    CHECK(recorder.starts.size() == 1);
    if (!recorder.starts.empty()) {
        CHECK(recorder.starts[0].camera == 1);
        CHECK(recorder.starts[0].start >= 3 && recorder.starts[0].start <= 4);
        CHECK(recorder.starts[0].duration == 5);
    }
    // Its stop message stops that session.
    CHECK(receiver.handleMessage("sr-test", stop_message("CAM-B").c_str(),
                                 stop_message("CAM-B").size()));
    CHECK(recorder.stops.size() == 1);
    if (!recorder.stops.empty())
        CHECK(recorder.stops[0].camera == 1 && recorder.stops[0].session == 40);
    // Sensors the list does not enable are not recorded; nor is bad JSON.
    CHECK(!receiver.handleMessage("sr-test", start_message("CAM-C", 0, 1).c_str(),
                                  start_message("CAM-C", 0, 1).size()));
    CHECK(!receiver.handleMessage("sr-test", start_message("7", 0, 1).c_str(),
                                  start_message("7", 0, 1).size()));
    CHECK(!receiver.handleMessage("sr-test", "{not json", 9));
    CHECK(!receiver.handleMessage("sr-test", nullptr, 0));
    CHECK(recorder.starts.size() == 1);
    // A stop for a sensor that is not recording stops nothing.
    CHECK(!receiver.handleMessage("sr-test", stop_message("CAM-A").c_str(),
                                  stop_message("CAM-A").size()));
    CHECK(recorder.stops.size() == 1);
    // A start without an end records until it is stopped.
    deliver("{\"start\": \"" + utc(0) + "\", \"sensor\": {\"id\": \"CAM-A\"}}");
    CHECK(recorder.starts.size() == 2 && recorder.starts.back().camera == 0 &&
          recorder.starts.back().duration == 0);
    // Errors from the broker carry no message.
    if (g_callback)
        g_callback(NV_MSGBROKER_API_ERR, nullptr, 0, const_cast<char *>("sr-test"),
                   g_callback_user);
    CHECK(recorder.starts.size() == 2);

    receiver.disconnect();
    CHECK(!receiver.isConnected());
    receiver.disconnect();
    unlink(config.sensor_list_file.c_str());
}

void receiver_without_sensor_list_uses_numbers()
{
    Cloud2DeviceReceiver receiver;
    Recorder recorder;
    receiver.addHandler(&recorder);
    Cloud2DeviceReceiver::Config config;
    config.proto_lib = "proto";
    config.conn_str = "c2d-numbers";
    config.topicList = "sr-test";
    receiver.connect(config);
    CHECK(receiver.isConnected());
    // A second connect keeps the session it has.
    receiver.connect(config);
    CHECK(receiver.isConnected());
    deliver(start_message("2", 0, 4));
    CHECK(recorder.starts.size() == 1 && recorder.starts[0].camera == 2);
    CHECK(!receiver.handleMessage("sr-test", start_message("cam", 0, 1).c_str(),
                                  start_message("cam", 0, 1).size()));
    // A broker that refuses the subscription leaves the receiver unconnected.
    Cloud2DeviceReceiver refused;
    g_refuse_subscribe = true;
    refused.connect(config);
    g_refuse_subscribe = false;
    CHECK(!refused.isConnected());
    // A missing sensor list is a failed connection too.
    config.sensor_list_file = "/nonexistent/sensors.txt";
    Cloud2DeviceReceiver unlisted;
    unlisted.connect(config);
    CHECK(!unlisted.isConnected());
    CHECK(&Cloud2DeviceReceiver::getInstance() == &Cloud2DeviceReceiver::getInstance());
}

// --- smart_recording_action -------------------------------------------------
struct RecorderElement {
    GstElement parent;
};
struct RecorderElementClass {
    GstElementClass parent_class;
};
std::vector<Call> g_started;
std::vector<Call> g_stopped;
G_DEFINE_TYPE(RecorderElement, recorder_element, GST_TYPE_ELEMENT)
void recorder_element_init(RecorderElement *)
{
}
// nvurisrcbin's action signals: start-sr (guint *session, guint start,
// guint duration, gpointer user data) and stop-sr (guint session).
void start_sr(GstElement *self, guint *session, guint start, guint duration, gpointer)
{
    *session = 90 + static_cast<guint>(g_started.size());
    g_started.push_back({std::stoll(GST_OBJECT_NAME(self) + 4), *session, start, duration});
}
void stop_sr(GstElement *self, guint session)
{
    g_stopped.push_back({std::stoll(GST_OBJECT_NAME(self) + 4), session, 0, 0});
}
void recorder_element_class_init(RecorderElementClass *klass)
{
    g_signal_new_class_handler("start-sr", G_TYPE_FROM_CLASS(klass),
                               GSignalFlags(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
                               G_CALLBACK(start_sr), nullptr, nullptr, nullptr, G_TYPE_NONE, 4,
                               G_TYPE_POINTER, G_TYPE_UINT, G_TYPE_UINT, G_TYPE_POINTER);
    g_signal_new_class_handler(
        "stop-sr", G_TYPE_FROM_CLASS(klass), GSignalFlags(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION),
        G_CALLBACK(stop_sr), nullptr, nullptr, nullptr, G_TYPE_NONE, 1, G_TYPE_UINT);
}

void smart_recording_action_drives_sources()
{
    auto object = CommonFactory::getInstance().createObject("smart_recording_action", "sr_action");
    auto *action = dynamic_cast<SignalEmitter *>(object.get());
    CHECK(action != nullptr);
    if (!action)
        return;
    action->set("proto-lib", "libnvds_kafka_proto.so", "conn-str", "sr-action",
                "msgconv-config-file", "", "proto-config-file", "", "topic-list", "sr-test");
    Pipeline pipeline("sr-action");
    for (const char *name : {"src_0", "src_1"}) {
        GstElement *raw =
            GST_ELEMENT(g_object_new(recorder_element_get_type(), "name", name, nullptr));
        pipeline.add(Element(Object().take(GST_OBJECT(raw))));
        action->attach("start-sr", pipeline[name]);
        action->attach("stop-sr", pipeline[name]);
    }
    CHECK((g_topics == std::vector<std::string>{"sr-test"}));
    deliver(start_message("1", 2, 6));
    CHECK(g_started.size() == 1);
    if (!g_started.empty()) {
        CHECK(g_started[0].camera == 1);
        CHECK(g_started[0].start >= 2 && g_started[0].start <= 3);
        CHECK(g_started[0].duration == 6);
    }
    deliver(stop_message("1"));
    CHECK(g_stopped.size() == 1);
    if (!g_stopped.empty())
        CHECK(g_stopped[0].camera == 1 && g_stopped[0].session == 90);
    // A camera with no source attached is not recorded.
    deliver(start_message("5", 0, 1));
    CHECK(g_started.size() == 1);
    deliver(stop_message("5"));
    CHECK(g_stopped.size() == 1);
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    section("receiver_maps_sensors_to_cameras", [] { receiver_maps_sensors_to_cameras(); });
    section("receiver_without_sensor_list_uses_numbers",
            [] { receiver_without_sensor_list_uses_numbers(); });
    section("smart_recording_action_drives_sources",
            [] { smart_recording_action_drives_sources(); });
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
