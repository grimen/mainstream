// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <algorithm>
#include <cstdarg>
#include <map>
#include <mutex>
#include <vector>
#include <stdexcept>
#include <fstream>
#include <iostream>
#include <cstring>
#include <cstdio>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include "gstnvdsmeta.h"
#include "gst-nvdssr.h"
#include "nvbufsurface.h"
#include "element.hpp"
#include "pipeline.hpp"
#include "common_factory.hpp"
#include "signal_emitter.hpp"
#include "custom_factory.hpp"
#include "runtime_internal.hpp"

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
struct FeedState {
    SignalHandler *handler;
    std::ifstream file;
    uint64_t frame = 0;
    bool ended = false;
};
GstBuffer *device_frame(const std::vector<uint8_t> &frame, int width, int height,
                        const std::string &format)
{
    NvBufSurfaceCreateParams params{};
    params.width = width;
    params.height = height;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.colorFormat = format == "RGBA"   ? NVBUF_COLOR_FORMAT_RGBA
                         : format == "NV12" ? NVBUF_COLOR_FORMAT_NV12
                                            : NVBUF_COLOR_FORMAT_YUV420;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *host = nullptr;
    if (NvBufSurfaceCreate(&host, 1, &params) != 0)
        return nullptr;
    bool copied = NvBufSurfaceMap(host, 0, -1, NVBUF_MAP_WRITE) == 0;
    if (copied) {
        const auto &planes = host->surfaceList[0].planeParams;
        size_t offset = 0;
        for (uint32_t plane = 0; plane < planes.num_planes && copied; ++plane) {
            const size_t row_bytes =
                static_cast<size_t>(planes.width[plane]) * planes.bytesPerPix[plane];
            auto *target = static_cast<uint8_t *>(host->surfaceList[0].mappedAddr.addr[plane]);
            if (!target)
                copied = false;
            for (uint32_t row = 0; row < planes.height[plane] && copied; ++row) {
                if (offset + row_bytes > frame.size()) {
                    copied = false;
                    break;
                }
                std::memcpy(target + static_cast<size_t>(row) * planes.pitch[plane],
                            frame.data() + offset, row_bytes);
                offset += row_bytes;
            }
        }
        copied = NvBufSurfaceUnMap(host, 0, -1) == 0 && copied && offset == frame.size();
    }
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *device = nullptr;
    if (!copied || NvBufSurfaceCreate(&device, 1, &params) != 0 ||
        NvBufSurfaceCopy(host, device) != 0) {
        if (device)
            NvBufSurfaceDestroy(device);
        NvBufSurfaceDestroy(host);
        return nullptr;
    }
    NvBufSurfaceDestroy(host);
    return gst_buffer_new_wrapped_full(
        GST_MEMORY_FLAG_READONLY, device, sizeof(*device), 0, sizeof(*device), device,
        [](gpointer raw) { NvBufSurfaceDestroy(static_cast<NvBufSurface *>(raw)); });
}
// sample_video_feeder "need-data": one frame of the file per request. The
// handler keeps the open file and frame count with its object.
void on_need_data(GstElement *appsrc, guint, gpointer raw)
{
    auto *handler = static_cast<SignalHandler *>(raw);
    auto *holder = G_OBJECT(handler->getGObject());
    auto *state = static_cast<FeedState *>(g_object_get_data(holder, "mainstream-sm-feed"));
    if (!state) {
        state = new FeedState{handler};
        g_object_set_data_full(holder, "mainstream-sm-feed", state,
                               [](gpointer p) { delete static_cast<FeedState *>(p); });
    }
    if (state->ended)
        return;
    std::string location;
    int width = 0, height = 0;
    bool use_gpu_memory = false;
    std::string format;
    state->handler->getProperty("location", location)
        .getProperty("frame-width", width)
        .getProperty("frame-height", height)
        .getProperty("format", format)
        .getProperty("use-gpu-memory", use_gpu_memory);
    if (!state->file.is_open())
        state->file.open(location, std::ios::binary);
    if (!state->file || width <= 0 || height <= 0) {
        state->ended = true;
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
        return;
    }
    size_t frame_size = static_cast<size_t>(width) * height * (format == "RGBA" ? 4 : 3) /
                        (format == "RGBA" ? 1 : 2);
    std::vector<uint8_t> frame(frame_size);
    state->file.read(reinterpret_cast<char *>(frame.data()), frame_size);
    const auto received = state->file.gcount();
    if (received != static_cast<std::streamsize>(frame_size)) {
        state->ended = true;
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
        return;
    }
    auto *buffer = use_gpu_memory ? device_frame(frame, width, height, format)
                                  : gst_buffer_new_allocate(nullptr, frame_size, nullptr);
    if (!buffer) {
        state->ended = true;
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
        return;
    }
    if (!use_gpu_memory)
        gst_buffer_fill(buffer, 0, frame.data(), frame_size);
    guint64 duration = GST_SECOND / 30;
    GstCaps *caps = gst_app_src_get_caps(GST_APP_SRC(appsrc));
    if (caps) {
        gint numerator = 0, denominator = 1;
        if (gst_structure_get_fraction(gst_caps_get_structure(caps, 0), "framerate", &numerator,
                                       &denominator) &&
            numerator > 0 && denominator > 0)
            duration = gst_util_uint64_scale(GST_SECOND, denominator, numerator);
        gst_caps_unref(caps);
    }
    GST_BUFFER_PTS(buffer) = state->frame * duration;
    GST_BUFFER_DURATION(buffer) = duration;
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
// sample_video_feeder "enough-data": frames are pushed only on need-data,
// one per request, so there is no feeding to hold back.
void on_enough_data(GstElement *, gpointer)
{
}
// smart_recording_signal "sr-done", as its open module reports it
// (src/service-maker/sources/modules/smart_recording_signal/
// smart_recording_signal.cpp).
void on_sr_done(GstElement *, NvDsSRRecordingInfo *info, gpointer, gpointer)
{
    printf("Source recorded at %s/%s. Duration %.2f sec", info->dirpath, info->filename,
           info->duration / 1000.0);
}
const SignalHandler::Callback kFeederCallbacks[] = {
    {"need-data", (void *)on_need_data}, {"enough-data", (void *)on_enough_data}, {"", nullptr}};
const SignalHandler::Callback kReceiverCallbacks[] = {{"new-sample", (void *)on_new_sample},
                                                      {"", nullptr}};
const SignalHandler::Callback kSmartRecordingCallbacks[] = {{"sr-done", (void *)on_sr_done},
                                                            {"", nullptr}};
class BuiltinProvider final : public SignalHandler::IActionProvider {
  public:
    explicit BuiltinProvider(const SignalHandler::Callback *callbacks) : callbacks_(callbacks)
    {
    }
    const SignalHandler::Callback *getCallbacks() override
    {
        return callbacks_;
    }

  private:
    const SignalHandler::Callback *callbacks_;
};
// The signal handler modules the samples name. Native Service Maker loads no
// module files, so their open callbacks are built in here.
const SignalHandler::Callback *builtin_callbacks(const std::string &factory)
{
    if (factory == "sample_video_feeder")
        return kFeederCallbacks;
    if (factory == "sample_video_receiver")
        return kReceiverCallbacks;
    if (factory == "smart_recording_signal")
        return kSmartRecordingCallbacks;
    return nullptr;
}
// Calls fn with each of the '/'-separated signal names.
template <typename F> void for_each_signal(const std::string &names, F &&fn)
{
    size_t begin = 0;
    size_t end = 0;
    while ((end = names.find('/', begin)) != std::string::npos) {
        fn(names.substr(begin, end - begin));
        begin = end + 1;
    }
    fn(names.substr(begin));
}
class Factory final : public CommonFactory {
  public:
    std::unique_ptr<CustomObject> createObject(const std::string &key,
                                               const std::string &name) override
    {
        if (auto *factory = getCustomFactory(key.c_str()))
            return std::unique_ptr<CustomObject>(factory->createObject(name));
        if (key == "smart_recording_action")
            return std::make_unique<SignalEmitter>(name, new NoopOwner);
        return std::make_unique<BufferProbe>(name, new NoopProbe);
    }
    /* The registry owns every factory it is given; a key keeps its first
     * factory, as a later registration under the same key is refused. */
    bool addCustomFactory(CustomFactory *factory, const char *key) override
    {
        std::unique_ptr<CustomFactory> owned(factory);
        if (!factory || !key || !key[0])
            return false;
        std::lock_guard<std::mutex> lock(mutex_);
        return factories_.emplace(key, std::move(owned)).second;
    }
    CustomFactory *getCustomFactory(const char *key) override
    {
        if (!key)
            return nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = factories_.find(key);
        return it == factories_.end() ? nullptr : it->second.get();
    }

  private:
    std::mutex mutex_;
    std::map<std::string, std::unique_ptr<CustomFactory>> factories_;
};
std::mutex factory_types_mutex;
std::map<const CustomFactory *, unsigned long> factory_types;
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
// element.hpp: the element takes ownership of the handler and connects it to
// each signal named, "separated by '/'". Every name must be a signal of the
// element that the handler has a callback for; nothing is connected unless
// all of them are.
Element &Element::connectSignal(const std::string &signal_names, SignalHandler *handler)
{
    if (!handler)
        throw std::invalid_argument("no signal handler to connect to " + getName());
    add_(handler);
    for_each_signal(signal_names, [&](const std::string &name) {
        guint id = 0;
        GQuark detail = 0;
        if (!g_signal_parse_name(name.c_str(), G_OBJECT_TYPE(object_), &id, &detail, TRUE))
            throw std::runtime_error(getName() + " has no signal '" + name + "' for handler " +
                                     handler->getName());
        if (!handler->getCallbackFn(name))
            throw std::runtime_error("signal handler " + handler->getName() +
                                     " has no callback for '" + name + "'");
    });
    for_each_signal(signal_names,
                    [&](const std::string &name) { Object::connectSignal(name, *handler); });
    return *this;
}
// The handler comes from the factory registered under the plugin name, or
// from the built-in sample modules.
Element &Element::connectSignal(const std::string &factory, const std::string &name,
                                const std::string &signal_names)
{
    SignalHandler *handler = nullptr;
    if (auto *custom = CommonFactory::getInstance().getCustomFactory(factory.c_str())) {
        CustomObject *made = custom->createObject(name);
        handler = dynamic_cast<SignalHandler *>(made);
        if (!handler) {
            delete made;
            throw std::runtime_error("factory did not create a signal handler: " + factory);
        }
    }
    else if (const auto *callbacks = builtin_callbacks(factory)) {
        handler = new SignalHandler(name, factory.c_str(), new BuiltinProvider(callbacks));
    }
    else {
        throw std::runtime_error("unknown signal handler factory: " + factory);
    }
    return connectSignal(signal_names, handler);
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
    return custom_object_subtype("GstDsBufferProbe");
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
    return custom_object_subtype("GstDsSignalHandler");
}
void *SignalHandler::getCallbackFn(const std::string &name) const
{
    /* IActionProvider lists callbacks up to an entry with an empty name. */
    const Callback *callback = provider_ ? provider_->getCallbacks() : nullptr;
    for (; callback && !callback->name.empty(); ++callback) {
        if (callback->name == name)
            return callback->fn;
    }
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
    return custom_object_subtype("GstDsSignalEmitter");
}
SignalEmitter &SignalEmitter::attach(const std::string &action_name, Object &object)
{
    if (!owner_ || !object)
        return *this;
    const auto actions = owner_->list();
    if (std::find(actions.begin(), actions.end(), action_name) == actions.end())
        return *this;
    object_map_.emplace(action_name, object);
    owner_->onAttached(this, action_name, object.getName());
    return *this;
}
SignalEmitter &SignalEmitter::emit(const std::string &action_name, const std::string &object_name,
                                   ...)
{
    const auto range = object_map_.equal_range(action_name);
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second.getName() != object_name)
            continue;
        va_list args;
        va_start(args, object_name);
        it->second.emitSignal(action_name, args);
        va_end(args);
    }
    return *this;
}
// plugin.h passes gst_custom_factory_get_type(name); other numbers name the
// factory's object type only, so they make a plain custom object.
CustomFactory::CustomFactory(const std::string &name, unsigned long factory_type)
    : Object(custom_object_type(factory_type), name)
{
    std::lock_guard<std::mutex> lock(factory_types_mutex);
    factory_types[this] = factory_type;
}
CustomFactory::~CustomFactory()
{
    std::lock_guard<std::mutex> lock(factory_types_mutex);
    factory_types.erase(this);
}
unsigned long CustomFactory::getObjectType()
{
    std::lock_guard<std::mutex> lock(factory_types_mutex);
    return factory_types[this];
}
CommonFactory &CommonFactory::getInstance()
{
    static Factory instance;
    return instance;
}
bool CommonFactory::_load(const std::string &plugin_name)
{
    /* Native Service Maker has no plugin modules to open: a name loads when
     * a factory is registered under it. */
    return getInstance().getCustomFactory(plugin_name.c_str()) != nullptr;
}
}  // namespace deepstream
