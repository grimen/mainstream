// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <map>
#include <vector>
#include <stdexcept>
#include <mutex>
#include <gst/gst.h>
#include <gst/rtsp-server/rtsp-server.h>
#include "pipeline.hpp"
#include "common_factory.hpp"
#include "custom_factory.hpp"
#include "custom_object.hpp"
#include "runtime_internal.hpp"
#include "source_config.hpp"
#include "lib/perf_monitor.hpp"
#include "lib/model_engine_watch_otf_trigger.hpp"
#include "tiler_event_handler.hpp"
#include "gst-nvdssr.h"

namespace deepstream {
namespace {
bool custom_node(const std::string &type)
{
    return type.find('.') != std::string::npos;
}
std::pair<std::string, std::string> endpoint(const std::string &value)
{
    const auto dot = value.find('.');
    if (dot == std::string::npos)
        return {value, ""};
    return {value.substr(0, dot), value.substr(dot + 1)};
}
struct RecordingCallback {
    std::function<void(const RecordingInfo &)> fn;
};
void on_record_done(GstElement *, gpointer raw, gpointer, gpointer user)
{
    auto *callback = static_cast<RecordingCallback *>(user);
    callback->fn(RecordingInfo(raw));
}
void free_record_callback(gpointer raw, GClosure *)
{
    delete static_cast<RecordingCallback *>(raw);
}

const char kRtspServers[] = "mainstream-sm-rtsp-servers";

// GstPipeline -> Pipeline, for the runtime helpers that are handed elements.
std::mutex registry_lock;
std::map<GstObject *, Pipeline *> registry;

// The udpsink codec decides the RTP encoding the RTSP server announces.
const char *rtp_encoding(const std::map<std::string, Element> &elements)
{
    for (const auto &entry : elements) {
        GstElementFactory *factory =
            gst_element_get_factory(GST_ELEMENT(const_cast<Element &>(entry.second).getGObject()));
        const gchar *name = factory ? gst_plugin_feature_get_name(factory) : "";
        if (g_strrstr(name, "h265") || g_strrstr(name, "265enc"))
            return "H265";
    }
    return "H264";
}
}  // namespace

Pipeline *pipeline_of(GstElement *element)
{
    std::lock_guard<std::mutex> guard(registry_lock);
    for (GstObject *object = GST_OBJECT(element); object; object = GST_OBJECT_PARENT(object)) {
        const auto it = registry.find(object);
        if (it != registry.end())
            return it->second;
    }
    return nullptr;
}

RecordingInfo::RecordingInfo(void *data) : data_(data)
{
}
RecordingInfo::~RecordingInfo() = default;
unsigned int RecordingInfo::getSessionId() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->sessionId : 0;
}
std::string RecordingInfo::getFileName() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->filename : "";
}
std::string RecordingInfo::getFileDirectory() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->dirpath : "";
}
unsigned int RecordingInfo::getDuration() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->duration : 0;
}
std::string RecordingInfo::getContainerType() const
{
    return data_ && static_cast<NvDsSRRecordingInfo *>(data_)->containerType == NVDSSR_CONTAINER_MP4
               ? "MP4"
               : "MKV";
}
unsigned int RecordingInfo::getWidth() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->width : 0;
}
unsigned int RecordingInfo::getHeight() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->height : 0;
}
bool RecordingInfo::containsVideo() const
{
    return data_ && static_cast<NvDsSRRecordingInfo *>(data_)->containsVideo;
}
bool RecordingInfo::containsAudio() const
{
    return data_ && static_cast<NvDsSRRecordingInfo *>(data_)->containsAudio;
}
unsigned int RecordingInfo::getChannels() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->channels : 0;
}
unsigned int RecordingInfo::getSamplingRate() const
{
    return data_ ? static_cast<NvDsSRRecordingInfo *>(data_)->samplingRate : 0;
}

Pipeline::EOSMessage::EOSMessage(void *) : Message(1)
{
}
Pipeline::DynamicSourceMessage::DynamicSourceMessage(void *raw) : Message(2)
{
    const auto *structure = gst_message_get_structure(static_cast<GstMessage *>(raw));
    source_added_ = gst_structure_has_name(structure, "stream-add");
    gst_structure_get_uint(structure, "source-id", &source_id_);
    const auto *sensor_id = gst_structure_get_string(structure, "sensor-id");
    const auto *sensor_name = gst_structure_get_string(structure, "sensor-name");
    const auto *uri = gst_structure_get_string(structure, "uri");
    sensor_id_ = sensor_id ? sensor_id : "";
    sensor_name_ = sensor_name ? sensor_name : "";
    uri_ = uri ? uri : "";
}
Pipeline::DynamicSourceMessage::DynamicSourceMessage(uint32_t source_id, bool added) : Message(2)
{
    source_id_ = source_id;
    source_added_ = added;
}
Pipeline::StateTransitionMessage::StateTransitionMessage(void *raw) : Message(3)
{
    GstState old_state, new_state, pending;
    auto *message = static_cast<GstMessage *>(raw);
    gst_message_parse_state_changed(message, &old_state, &new_state, &pending);
    const auto state = [](GstState value) {
        switch (value) {
            case GST_STATE_READY:
                return READY;
            case GST_STATE_PAUSED:
                return PAUSED;
            case GST_STATE_PLAYING:
                return PLAYING;
            default:
                return EMPTY;
        }
    };
    old_state_ = state(old_state);
    new_state_ = state(new_state);
    name_ = GST_MESSAGE_SRC(message) ? GST_OBJECT_NAME(GST_MESSAGE_SRC(message)) : "";
}

Pipeline::Pipeline(const char *name)
{
    gst_init(nullptr, nullptr);
    take(GST_OBJECT(gst_pipeline_new(name)));
    std::lock_guard<std::mutex> guard(registry_lock);
    registry[object_] = this;
}
Pipeline::Pipeline(const char *name, const std::string &config_file) : Pipeline(name)
{
    const auto graph = YAML::LoadFile(config_file)["deepstream"];
    // Nodes typed "<module>.<factory>" are custom objects (the Service Maker
    // sample YAMLs: "type: sample_video_probe.sample_video_probe").
    std::map<std::string, YAML::Node> custom_nodes;
    for (const auto &node : graph["nodes"]) {
        if (node["enable"] && !node["enable"].as<bool>())
            continue;
        const auto type = node["type"].as<std::string>();
        const auto node_name = node["name"].as<std::string>();
        if (custom_node(type)) {
            custom_nodes.emplace(node_name, node);
            continue;
        }
        add(type, node_name);
        if (node["properties"])
            elements_.at(node_name).set(node["properties"]);
    }
    // An edge from an element (and pad) to a custom node attaches the object
    // there, "nvvideoconvert.src: [nvdsosd, samplevideoprobe]"; to an element
    // it links the two.
    const auto connect = [&](const std::pair<std::string, std::string> &source,
                             const std::string &value) {
        const auto target = endpoint(value);
        if (find(target.first)) {
            link({source.first, target.first}, {source.second, target.second});
            return;
        }
        const auto custom = custom_nodes.find(target.first);
        if (custom == custom_nodes.end())
            return;
        const auto type = endpoint(custom->second["type"].as<std::string>());
        auto object = create_module_object(type.first, type.second, custom->first);
        if (!object)
            throw std::runtime_error("unknown custom node type " +
                                     custom->second["type"].as<std::string>());
        if (custom->second["properties"])
            object->set(custom->second["properties"]);
        attach(source.first, object.release(), source.second);
    };
    const auto edges = graph["edges"];
    if (edges.IsMap())
        for (const auto &edge : edges) {
            auto source = endpoint(edge.first.as<std::string>());
            if (!find(source.first))
                continue;
            const auto targets = edge.second;
            if (targets.IsSequence()) {
                for (const auto &item : targets)
                    connect(source, item.as<std::string>());
            }
            else if (targets.IsScalar())
                connect(source, targets.as<std::string>());
        }
}
Pipeline::~Pipeline()
{
    {
        std::lock_guard<std::mutex> guard(registry_lock);
        for (auto it = registry.begin(); it != registry.end();)
            it = it->second == this ? registry.erase(it) : std::next(it);
    }
    stop();
    // The RTSP servers run on the pipeline's own main loop.
    if (loop_)
        g_main_loop_quit(static_cast<GMainLoop *>(loop_));
    if (thread_.joinable())
        thread_.join();
    // Close the RTSP clients; the last context reference then destroys the
    // server and client sources.
    if (loop_) {
        auto *servers =
            static_cast<GPtrArray *>(g_object_get_data(G_OBJECT(object_), kRtspServers));
        for (guint i = 0; i < servers->len; i++)
            gst_rtsp_server_client_filter(
                GST_RTSP_SERVER(g_ptr_array_index(servers, i)),
                [](GstRTSPServer *, GstRTSPClient *, gpointer) { return GST_RTSP_FILTER_REMOVE; },
                nullptr);
        g_main_loop_unref(static_cast<GMainLoop *>(loop_));
    }
    delete static_cast<std::function<void(Pipeline &, const Message &)> *>(bus_data_);
}
Pipeline &Pipeline::add(Element element)
{
    const auto name = element.getName();
    if (elements_.count(name))
        throw std::runtime_error("duplicate element " + name);
    auto *gst_element = GST_ELEMENT(element.getGObject());
    if (!gst_bin_add(GST_BIN(object_), gst_element))
        throw std::runtime_error("cannot add " + name);
    auto result = elements_.emplace(name, std::move(element));
    result.first->second.pipeline_ = this;
    return *this;
}
Element *Pipeline::find(const std::string &name)
{
    auto it = elements_.find(name);
    return it == elements_.end() ? nullptr : &it->second;
}
Pipeline &Pipeline::link(std::pair<std::string, std::string> route,
                         std::pair<std::string, std::string> tips)
{
    auto *source = find(route.first);
    auto *target = find(route.second);
    if (!source || !target)
        throw std::runtime_error("unknown link endpoint " + route.first + " -> " + route.second);
    source->link(*target, tips);
    return *this;
}
Pipeline &Pipeline::attach(const std::string &element_name, CustomObject *object,
                           const std::string tip)
{
    // pipeline.hpp: "Supported custom objects can be buffer probes, signal
    // handlers". The pipeline was handed the object, so a refused one is
    // released before the refusal is reported.
    auto *element = find(element_name);
    if (!element) {
        delete object;
        throw std::runtime_error("unknown attach target " + element_name);
    }
    if (!object)
        throw std::invalid_argument("nothing to attach to " + element_name);
    if (auto *probe = dynamic_cast<BufferProbe *>(object))
        element->addProbe(probe, tip);
    else if (auto *handler = dynamic_cast<SignalHandler *>(object))
        element->connectSignal(tip, handler);
    else {
        const auto name = object->getName();
        delete object;
        throw std::invalid_argument("cannot attach " + name + " to " + element_name +
                                    ": only buffer probes and signal handlers attach");
    }
    return *this;
}
Pipeline &Pipeline::attach(const std::string &element_name, const std::string &plugin,
                           const std::string &name, const std::string tip)
{
    if (!find(element_name))
        throw std::runtime_error("unknown attach target " + element_name);
    // pipeline.hpp: "The custom object will be created through factory".
    auto object = CommonFactory::getInstance().createObject(plugin, name);
    if (!object)
        throw std::runtime_error("unknown plugin " + plugin + " for " + element_name);
    return attach(element_name, object.release(), tip);
}
// pipeline.hpp: "Intialize the pipeline". The open reference apps initialise
// a pipeline by setting it to PAUSED and report a refused change as -1
// before going to PLAYING (main() of src/apps/sample_apps/deepstream-app/
// deepstream_app_main.c and deepstream-test5/deepstream_test5_app_main.c).
int Pipeline::prepare()
{
    return gst_element_set_state(GST_ELEMENT(object_), GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE
               ? -1
               : 0;
}
int Pipeline::prepare(std::function<void(Pipeline &, const Message &)> listener)
{
    delete static_cast<std::function<void(Pipeline &, const Message &)> *>(bus_data_);
    bus_data_ = new std::function<void(Pipeline &, const Message &)>(std::move(listener));
    return prepare();
}
Pipeline &Pipeline::start()
{
    if (gst_element_set_state(GST_ELEMENT(object_), GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        throw std::runtime_error("pipeline did not start");
    return *this;
}
Pipeline &Pipeline::start(std::function<void(Pipeline &, const Message &)> listener)
{
    prepare(std::move(listener));
    return start();
}
Pipeline &Pipeline::activate()
{
    return start();
}
Pipeline &Pipeline::wait()
{
    auto *bus = gst_element_get_bus(GST_ELEMENT(object_));
    auto *listener = static_cast<std::function<void(Pipeline &, const Message &)> *>(bus_data_);
    bool completed = false;
    while (!completed) {
        auto *msg = gst_bus_timed_pop(bus, 100 * GST_MSECOND);
        if (!msg) {
            /* stop() from another thread posts no EOS or error: the pipeline
             * has ended once it rests in NULL. */
            GstState state = GST_STATE_VOID_PENDING;
            GstState pending = GST_STATE_VOID_PENDING;
            gst_element_get_state(GST_ELEMENT(object_), &state, &pending, 0);
            if (state == GST_STATE_NULL && pending == GST_STATE_VOID_PENDING)
                break;
            continue;
        }
        if (listener && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_STATE_CHANGED) {
            StateTransitionMessage event(msg);
            (*listener)(*this, event);
        }
        else if (listener && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ELEMENT) {
            const auto *structure = gst_message_get_structure(msg);
            if (structure && (gst_structure_has_name(structure, "stream-add") ||
                              gst_structure_has_name(structure, "stream-remove"))) {
                DynamicSourceMessage event(msg);
                (*listener)(*this, event);
            }
        }
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *error = nullptr;
            gchar *detail = nullptr;
            gst_message_parse_error(msg, &error, &detail);
            const std::string message = error ? error->message : "unknown pipeline error";
            g_clear_error(&error);
            g_free(detail);
            gst_message_unref(msg);
            gst_object_unref(bus);
            stop();
            throw std::runtime_error(message);
        }
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
            if (listener) {
                EOSMessage event(msg);
                (*listener)(*this, event);
            }
            completed = true;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    stop();
    return *this;
}
Pipeline &Pipeline::stop()
{
    if (object_)
        gst_element_set_state(GST_ELEMENT(object_), GST_STATE_NULL);
    return *this;
}
bool Pipeline::isRunning() const
{
    if (!object_)
        return false;
    GstState state = GST_STATE_NULL;
    gst_element_get_state(GST_ELEMENT(object_), &state, nullptr, 0);
    return state == GST_STATE_PLAYING;
}
Pipeline &Pipeline::pause()
{
    gst_element_set_state(GST_ELEMENT(object_), GST_STATE_PAUSED);
    return *this;
}
Pipeline &Pipeline::resume()
{
    return start();
}
Pipeline &Pipeline::seek(uint64_t timestamp)
{
    gst_element_seek_simple(GST_ELEMENT(object_), GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH, timestamp);
    return *this;
}
// start_rtsp_streaming() of deepstream-app (src/apps/common/src/
// deepstream_sink_bin.c): an RTSP server on rtsp_port whose shared
// "/ds-test" media re-serves the RTP stream sent to udp_port.
uint32_t Pipeline::startRTSP(uint16_t rtsp_port, uint16_t udp_port, uint32_t buffer_size)
{
    if (buffer_size == 0)
        buffer_size = 512 * 1024;
    gchar *launch = g_strdup_printf(
        "( udpsrc name=pay0 port=%u buffer-size=%u caps=\"application/x-rtp, media=video, "
        "clock-rate=90000, encoding-name=%s, payload=96 \" )",
        unsigned(udp_port), buffer_size, rtp_encoding(elements_));
    const std::string service = std::to_string(rtsp_port);

    GstRTSPServer *server = gst_rtsp_server_new();
    g_object_set(server, "service", service.c_str(), nullptr);
    GstRTSPMountPoints *mounts = gst_rtsp_server_get_mount_points(server);
    GstRTSPMediaFactory *factory = gst_rtsp_media_factory_new();
    gst_rtsp_media_factory_set_shared(factory, TRUE);
    gst_rtsp_media_factory_set_launch(factory, launch);
    g_free(launch);
    gst_rtsp_mount_points_add_factory(mounts, "/ds-test", factory);
    g_object_unref(mounts);

    // Pipeline::wait() drains the bus without a GLib main loop, so the
    // servers get a loop of their own.
    if (!loop_) {
        GMainContext *context = g_main_context_new();
        loop_ = g_main_loop_new(context, FALSE);
        g_main_context_unref(context);
        thread_ = std::thread([loop = static_cast<GMainLoop *>(loop_)] { g_main_loop_run(loop); });
        g_object_set_data_full(G_OBJECT(object_), kRtspServers,
                               g_ptr_array_new_with_free_func(g_object_unref),
                               GDestroyNotify(g_ptr_array_unref));
    }
    const guint id =
        gst_rtsp_server_attach(server, g_main_loop_get_context(static_cast<GMainLoop *>(loop_)));
    if (id == 0) {
        g_object_unref(server);
        g_printerr("startRTSP: cannot serve RTSP on port %u\n", unsigned(rtsp_port));
        return 0;
    }
    g_ptr_array_add(static_cast<GPtrArray *>(g_object_get_data(G_OBJECT(object_), kRtspServers)),
                    server);
    g_print("\n *** DeepStream: Launched RTSP Streaming at rtsp://localhost:%d/ds-test ***\n\n",
            int(rtsp_port));
    return id;
}
uint32_t Pipeline::startRecording(const std::string &element_name, uint32_t start_time,
                                  uint32_t duration,
                                  std::function<void(const RecordingInfo &)> callback,
                                  void *user_data)
{
    auto *source = find(element_name);
    if (!source)
        throw std::runtime_error("smart-record source not found: " + element_name);
    auto *callback_data = new RecordingCallback{std::move(callback)};
    g_signal_connect_data(source->getGObject(), "sr-done", G_CALLBACK(on_record_done),
                          callback_data, free_record_callback, GConnectFlags(0));
    uint32_t session = 0;
    g_signal_emit_by_name(source->getGObject(), "start-sr", &session, start_time, duration,
                          user_data);
    if (session) {
        element_to_session_id[element_name] = session;
        session_id_to_element[session] = element_name;
    }
    return session;
}
bool Pipeline::stopRecording(const std::string &element_name)
{
    auto *source = find(element_name);
    if (!source)
        return false;
    const auto it = element_to_session_id.find(element_name);
    if (it == element_to_session_id.end())
        return false;
    g_signal_emit_by_name(source->getGObject(), "stop-sr", it->second);
    return true;
}
bool Pipeline::stopRecording(uint32_t session)
{
    const auto it = session_id_to_element.find(session);
    return it != session_id_to_element.end() && stopRecording(it->second);
}
void Pipeline::handleKey(int key)
{
    if (keyboard_listener_)
        keyboard_listener_(*this, key);
}
// The reference apps' main(): initialise, play until the end, and return 0,
// or -1 when a step fails.
int Pipeline::run()
{
    const int status = prepare();
    return status ? status : run_after_prepare();
}
int Pipeline::run_after_prepare()
{
    try {
        activate().wait();
    }
    catch (const std::exception &error) {
        g_printerr("%s\n", error.what());
        stop();
        return -1;
    }
    return 0;
}

}  // namespace deepstream
