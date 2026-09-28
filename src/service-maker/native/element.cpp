// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <vector>
#include <stdexcept>
#include <fstream>
#include <iostream>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include "gstnvdsmeta.h"
#include "element.hpp"
#include "pipeline.hpp"
#include "common_factory.hpp"
#include "signal_emitter.hpp"

namespace deepstream {
namespace {
GstPad *output_pad(GstElement *element, const std::string &name)
{
    auto *pad = gst_element_get_static_pad(element, name.empty() ? "src" : name.c_str());
    auto *factory = gst_element_get_factory(element);
    if (!pad && name.empty() && factory &&
        g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "tee") == 0)
        pad = gst_element_request_pad_simple(element, "src_%u");
    return pad;
}
GstPad *input_pad(GstElement *element, const std::string &name)
{
    auto *pad = gst_element_get_static_pad(element, name.empty() ? "sink" : name.c_str());
    if (!pad && name.find("%u") != std::string::npos)
        pad = gst_element_request_pad_simple(element, name.c_str());
    if (!pad && name.empty())
        pad = gst_element_request_pad_simple(element, "sink_%u");
    return pad;
}
struct PendingLink {
    GstPad *sink;
};
void on_pad_added(GstElement *, GstPad *pad, gpointer raw)
{
    auto *pending = static_cast<PendingLink *>(raw);
    if (GST_PAD_IS_LINKED(pad))
        return;
    if (!GST_PAD_IS_LINKED(pending->sink))
        gst_pad_link(pad, pending->sink);
}
void free_pending(gpointer raw, GClosure *)
{
    auto *pending = static_cast<PendingLink *>(raw);
    gst_object_unref(pending->sink);
    delete pending;
}
GstPadProbeReturn on_buffer(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *probe = static_cast<BufferProbe *>(raw);
    auto *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    auto *batch = buffer ? gst_buffer_get_nvds_batch_meta(buffer) : nullptr;
    if (!batch)
        return GST_PAD_PROBE_OK;
    BatchMetadata metadata(batch);
    BufferProbe::IBatchMetadataObserver *observer = nullptr;
    BufferProbe::IBatchMetadataOperator *operation = nullptr;
    probeReturn result = probeReturn::Probe_Ok;
    if (probe->query(operation))
        result = operation->handleData(*probe, metadata);
    else if (probe->query(observer))
        result = observer->handleData(*probe, metadata);
    return result == probeReturn::Probe_Drop ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}
class NoopProbe final : public BufferProbe::IBatchMetadataObserver {
  public:
    probeReturn handleData(BufferProbe &, const BatchMetadata &) override
    {
        return probeReturn::Probe_Ok;
    }
};
class NoopOwner final : public SignalEmitter::IActionOwner {
  public:
    std::vector<std::string> list() override
    {
        return {"start-sr", "stop-sr"};
    }
    void onAttached(SignalEmitter *, const std::string &, const std::string &) override
    {
    }
};
class NoopProvider final : public SignalHandler::IActionProvider {
  public:
    const SignalHandler::Callback *getCallbacks() override
    {
        return nullptr;
    }
};
struct FeedState {
    SignalHandler *handler;
    std::ifstream file;
    uint64_t frame = 0;
    bool ended = false;
};
void on_need_data(GstElement *appsrc, guint, gpointer raw)
{
    auto *state = static_cast<FeedState *>(raw);
    if (state->ended)
        return;
    std::string location;
    int width = 0, height = 0;
    std::string format;
    state->handler->getProperty("location", location)
        .getProperty("frame-width", width)
        .getProperty("frame-height", height)
        .getProperty("format", format);
    if (!state->file.is_open())
        state->file.open(location, std::ios::binary);
    if (!state->file || width <= 0 || height <= 0) {
        state->ended = true;
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
        return;
    }
    size_t frame_size = static_cast<size_t>(width) * height * (format == "RGBA" ? 4 : 3) /
                        (format == "RGBA" ? 1 : 2);
    auto *buffer = gst_buffer_new_allocate(nullptr, frame_size, nullptr);
    GstMapInfo map{};
    gst_buffer_map(buffer, &map, GST_MAP_WRITE);
    state->file.read(reinterpret_cast<char *>(map.data), frame_size);
    const auto received = state->file.gcount();
    gst_buffer_unmap(buffer, &map);
    if (received != static_cast<std::streamsize>(frame_size)) {
        gst_buffer_unref(buffer);
        state->ended = true;
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
        return;
    }
    GST_BUFFER_PTS(buffer) = state->frame * GST_SECOND / 30;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / 30;
    ++state->frame;
    if (gst_app_src_push_buffer(GST_APP_SRC(appsrc), buffer) != GST_FLOW_OK)
        state->ended = true;
}
GstFlowReturn on_new_sample(GstElement *appsink, gpointer)
{
    GstSample *sample = gst_app_sink_pull_sample(GST_APP_SINK(appsink));
    if (!sample)
        return GST_FLOW_ERROR;
    auto *batch = gst_buffer_get_nvds_batch_meta(gst_sample_get_buffer(sample));
    if (batch) {
        BatchMetadata metadata(batch);
        metadata.iterate([](const FrameMetadata &frame) {
            int vehicle = 0, person = 0;
            frame.iterate([&](const ObjectMetadata &object) {
                if (object.classId() == 0)
                    ++vehicle;
                if (object.classId() == 2)
                    ++person;
            });
            std::cout << "Object Counter: Pad Idx = " << frame.padIndex()
                      << " Frame Number = " << frame.frameNum() << " Vehicle Count = " << vehicle
                      << " Person Count = " << person << std::endl;
        });
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}
class Factory final : public CommonFactory {
  public:
    std::unique_ptr<CustomObject> createObject(const std::string &key,
                                               const std::string &name) override
    {
        if (key == "smart_recording_action")
            return std::make_unique<SignalEmitter>(name, new NoopOwner);
        return std::make_unique<BufferProbe>(name, new NoopProbe);
    }
    bool addCustomFactory(CustomFactory *, const char *) override
    {
        return true;
    }
    CustomFactory *getCustomFactory(const char *) override
    {
        return nullptr;
    }
};
}  // namespace

Pad::Pad() : Object()
{
}
Pad::Pad(bool is_input, const std::string &name) : Object()
{
    auto *pad = gst_pad_new(name.empty() ? (is_input ? "sink" : "src") : name.c_str(),
                            is_input ? GST_PAD_SINK : GST_PAD_SRC);
    take(GST_OBJECT(pad));
}
Pad::Pad(const Object &other) : Object(other)
{
}
Pad::Pad(Object &&other) : Object(std::move(other))
{
}

Element::Element(const std::string &type, std::string name)
    : objects_(std::make_shared<std::unordered_map<std::string, std::unique_ptr<CustomObject>>>())
{
    auto *element = gst_element_factory_make(type.c_str(), name.empty() ? nullptr : name.c_str());
    if (!element)
        throw std::runtime_error("GStreamer element unavailable: " + type);
    take(GST_OBJECT(element));
}
Element::Element(const Object &other)
    : Object(other),
      objects_(std::make_shared<std::unordered_map<std::string, std::unique_ptr<CustomObject>>>())
{
}
Element::Element(Object &&other)
    : Object(std::move(other)),
      objects_(std::make_shared<std::unordered_map<std::string, std::unique_ptr<CustomObject>>>())
{
}
Element::~Element() = default;
Element &Element::link(Element &dst, std::pair<std::string, std::string> hint)
{
    auto *src_element = GST_ELEMENT(object_);
    auto *dst_element = GST_ELEMENT(dst.object_);
    GstPad *src = output_pad(src_element, hint.first);
    if (!src) {
        GstPad *sink = input_pad(dst_element, hint.second);
        if (!sink)
            throw std::runtime_error("no sink pad on " + dst.getName());
        auto *pending = new PendingLink{sink};
        g_signal_connect_data(src_element, "pad-added", G_CALLBACK(on_pad_added), pending,
                              free_pending, GConnectFlags(0));
        return dst;
    }
    GstPad *sink = input_pad(dst_element, hint.second);
    if (!sink) {
        gst_object_unref(src);
        throw std::runtime_error("no sink pad on " + dst.getName());
    }
    auto result = gst_pad_link(src, sink);
    gst_object_unref(src);
    gst_object_unref(sink);
    if (result != GST_PAD_LINK_OK)
        throw std::runtime_error("link failed: " + getName() + " -> " + dst.getName());
    return dst;
}
Element &Element::link(Element &dst)
{
    return link(dst, {"", ""});
}
Element &Element::add_(CustomObject *object)
{
    (*objects_)[object->getName()] = std::unique_ptr<CustomObject>(object);
    return *this;
}
Element &Element::addProbe(const std::string &factory, const std::string &name,
                           const std::string tip)
{
    auto object = CommonFactory::getInstance().createObject(factory, name);
    auto *probe = dynamic_cast<BufferProbe *>(object.release());
    if (!probe)
        throw std::runtime_error("factory did not create a probe: " + factory);
    return addProbe(probe, tip);
}
Element &Element::addProbe(BufferProbe *probe, const std::string tip)
{
    probe->attach(this, Pad(false, tip));
    return add_(probe);
}
Element &Element::connectSignal(const std::string &, SignalHandler *handler)
{
    return add_(handler);
}
Element &Element::connectSignal(const std::string &factory, const std::string &name,
                                const std::string &)
{
    auto *handler = new SignalHandler(name, new NoopProvider);
    add_(handler);
    if (factory == "sample_video_feeder") {
        auto *state = new FeedState{handler};
        g_object_set_data_full(G_OBJECT(object_), "mainstream-sm-feed", state,
                               [](gpointer p) { delete static_cast<FeedState *>(p); });
        g_signal_connect(object_, "need-data", G_CALLBACK(on_need_data), state);
    }
    else if (factory == "sample_video_receiver") {
        g_signal_connect(object_, "new-sample", G_CALLBACK(on_new_sample), nullptr);
    }
    return *this;
}
bool Element::setState(Element::State state)
{
    GstState gst_state = GST_STATE_NULL;
    if (state == READY)
        gst_state = GST_STATE_READY;
    else if (state == PAUSED)
        gst_state = GST_STATE_PAUSED;
    else if (state == PLAYING)
        gst_state = GST_STATE_PLAYING;
    return gst_element_set_state(GST_ELEMENT(object_), gst_state) != GST_STATE_CHANGE_FAILURE;
}

BufferProbe::BufferProbe(const std::string &name, IHandler *handler)
    : BufferProbe(name, nullptr, handler)
{
}
BufferProbe::BufferProbe(const std::string &name, const char *factory, IHandler *handler)
    : CustomObject(type(), factory, name), metadata_handler_(handler), target_(nullptr)
{
}
BufferProbe::~BufferProbe() = default;
unsigned long BufferProbe::type()
{
    return 1;
}
BufferProbe &BufferProbe::attach(Element *target, Pad pad)
{
    target_ = target;
    pad_ = std::move(pad);
    auto *element = GST_ELEMENT(target->getGObject());
    auto *target_pad = gst_element_get_static_pad(element, pad_.getName().c_str());
    if (target_pad) {
        gst_pad_add_probe(target_pad, GST_PAD_PROBE_TYPE_BUFFER, on_buffer, this, nullptr);
        gst_object_unref(target_pad);
    }
    return *this;
}

SignalHandler::SignalHandler(const std::string &name, IActionProvider *provider)
    : SignalHandler(name, nullptr, provider)
{
}
SignalHandler::SignalHandler(const std::string &name, const char *factory,
                             IActionProvider *provider)
    : CustomObject(type(), factory, name), provider_(provider)
{
}
SignalHandler::~SignalHandler() = default;
unsigned long SignalHandler::type()
{
    return 2;
}
void *SignalHandler::getCallbackFn(const std::string &) const
{
    return nullptr;
}
SignalEmitter::SignalEmitter(const std::string &name, IActionOwner *owner)
    : SignalEmitter(name, nullptr, owner)
{
}
SignalEmitter::SignalEmitter(const std::string &name, const char *factory, IActionOwner *owner)
    : CustomObject(type(), factory, name), owner_(owner)
{
}
SignalEmitter::~SignalEmitter() = default;
unsigned long SignalEmitter::type()
{
    return 3;
}
SignalEmitter &SignalEmitter::attach(const std::string &, Object &)
{
    return *this;
}
SignalEmitter &SignalEmitter::emit(const std::string &, const std::string &, ...)
{
    return *this;
}
CommonFactory &CommonFactory::getInstance()
{
    static Factory instance;
    return instance;
}
bool CommonFactory::_load(const std::string &)
{
    return true;
}
}  // namespace deepstream
