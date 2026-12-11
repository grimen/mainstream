// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <vector>
#include <stdexcept>
#include <gst/gst.h>
#include "pipeline.hpp"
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
}  // namespace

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
}
Pipeline::Pipeline(const char *name, const std::string &config_file) : Pipeline(name)
{
    const auto graph = YAML::LoadFile(config_file)["deepstream"];
    for (const auto &node : graph["nodes"]) {
        if (node["enable"] && !node["enable"].as<bool>())
            continue;
        const auto type = node["type"].as<std::string>();
        if (custom_node(type))
            continue;
        const auto node_name = node["name"].as<std::string>();
        add(type == "nvdslogger" ? "identity" : type, node_name);
        if (node["properties"])
            elements_.at(node_name).set(node["properties"]);
    }
    const auto edges = graph["edges"];
    if (edges.IsMap())
        for (const auto &edge : edges) {
            auto source = endpoint(edge.first.as<std::string>());
            if (!find(source.first))
                continue;
            const auto targets = edge.second;
            if (targets.IsSequence()) {
                for (const auto &item : targets) {
                    const auto target = endpoint(item.as<std::string>());
                    if (find(target.first))
                        link({source.first, target.first}, {source.second, target.second});
                }
            }
            else if (targets.IsScalar()) {
                const auto target = endpoint(targets.as<std::string>());
                if (find(target.first))
                    link({source.first, target.first}, {source.second, target.second});
            }
        }
}
Pipeline::~Pipeline()
{
    stop();
    if (thread_.joinable())
        thread_.join();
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
    auto *element = find(element_name);
    if (!element)
        throw std::runtime_error("unknown attach target " + element_name);
    if (auto *probe = dynamic_cast<BufferProbe *>(object))
        element->addProbe(probe, tip);
    else if (auto *handler = dynamic_cast<SignalHandler *>(object))
        element->connectSignal(tip, handler);
    else
        delete object;
    return *this;
}
Pipeline &Pipeline::attach(const std::string &element_name, const std::string &plugin,
                           const std::string &name, const std::string tip)
{
    auto *element = find(element_name);
    if (!element)
        throw std::runtime_error("unknown attach target " + element_name);
    if (plugin == "sample_video_feeder" || plugin == "sample_video_receiver" ||
        plugin == "smart_recording_signal")
        element->connectSignal(plugin, name, tip);
    else
        element->addProbe(plugin, name, tip);
    return *this;
}
int Pipeline::prepare()
{
    return 0;
}
int Pipeline::prepare(std::function<void(Pipeline &, const Message &)> listener)
{
    delete static_cast<std::function<void(Pipeline &, const Message &)> *>(bus_data_);
    bus_data_ = new std::function<void(Pipeline &, const Message &)>(std::move(listener));
    return 0;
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
uint32_t Pipeline::startRTSP(uint16_t, uint16_t, uint32_t)
{
    return 0;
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
int Pipeline::run()
{
    return 0;
}
int Pipeline::run_after_prepare()
{
    return 0;
}

PerfMonitor::PerfMonitor(unsigned int batch, uint64_t seconds, const std::string, bool)
    : batch_size_(batch), interval_sec_(seconds), priv_(nullptr), fps_data_(nullptr)
{
}
PerfMonitor::~PerfMonitor() = default;
void PerfMonitor::apply(Element &, const std::string &)
{
}
void PerfMonitor::pause()
{
}
void PerfMonitor::resume()
{
}
void PerfMonitor::addStream(uint32_t, const char *, const char *, const char *)
{
}
void PerfMonitor::removeStream(uint32_t)
{
}
void PerfMonitor::print(void *)
{
}
bool NvDsModelEngineWatchOTFTrigger::start()
{
    started = true;
    return true;
}
bool NvDsModelEngineWatchOTFTrigger::stop()
{
    started = false;
    return true;
}
void NvDsModelEngineWatchOTFTrigger::file_watch_thread_func()
{
}
bool NvDsTilerEventHandler::start()
{
    started = true;
    return true;
}
bool NvDsTilerEventHandler::stop()
{
    started = false;
    return true;
}
bool NvDsTilerEventHandler::create_x_window()
{
    return false;
}
void NvDsTilerEventHandler::destroy_x_window()
{
}
void NvDsTilerEventHandler::x_event_handler_thread_func()
{
}
void NvDsTilerEventHandler::kb_event_handler_thread_func()
{
}
void NvDsTilerEventHandler::set_active_source(int source)
{
    active_source_index = source;
}
}  // namespace deepstream
