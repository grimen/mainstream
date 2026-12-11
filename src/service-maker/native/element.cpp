// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <algorithm>
#include <cstdarg>
#include <map>
#include <mutex>
#include <vector>
#include <stdexcept>
#include <cstring>
#include <cstdio>
#include <gst/gst.h>
#include "gstnvdsmeta.h"
#include "element.hpp"
#include "pipeline.hpp"
#include "common_factory.hpp"
#include "signal_emitter.hpp"
#include "custom_factory.hpp"
#include "runtime_internal.hpp"
#include <yaml-cpp/yaml.h>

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
// The handler a pad probe calls, chosen once when the probe is attached so
// that no buffer pays for finding it.
struct ProbeHook {
    BufferProbe *probe;
    BufferProbe::IHandler *handler;
};
probeReturn batch_observer(ProbeHook *hook, BatchMetadata &batch)
{
    return static_cast<BufferProbe::IBatchMetadataObserver *>(hook->handler)
        ->handleData(*hook->probe, batch);
}
probeReturn batch_operator(ProbeHook *hook, BatchMetadata &batch)
{
    return static_cast<BufferProbe::IBatchMetadataOperator *>(hook->handler)
        ->handleData(*hook->probe, batch);
}
template <probeReturn (*Handle)(ProbeHook *, BatchMetadata &)>
GstPadProbeReturn on_batch(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!batch)
        return GST_PAD_PROBE_OK;
    BatchMetadata metadata(batch);
    return Handle(static_cast<ProbeHook *>(raw), metadata) == probeReturn::Probe_Drop
               ? GST_PAD_PROBE_DROP
               : GST_PAD_PROBE_OK;
}
// The pad's buffer seen through Buffer without a reference of its own: the
// probe info keeps holding it, and a buffer an operator writes stays
// writable without a copy.
class PadBuffer final : public Buffer {
  public:
    explicit PadBuffer(GstBuffer *buffer)
    {
        buffer_ = buffer;
    }
};
GstPadProbeReturn on_buffer_observer(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *hook = static_cast<ProbeHook *>(raw);
    PadBuffer buffer(GST_PAD_PROBE_INFO_BUFFER(info));
    const probeReturn result = static_cast<BufferProbe::IBufferObserver *>(hook->handler)
                                   ->handleBuffer(*hook->probe, buffer);
    buffer.give();
    return result == probeReturn::Probe_Drop ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}
GstPadProbeReturn on_buffer_operator(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *hook = static_cast<ProbeHook *>(raw);
    PadBuffer buffer(gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info)));
    const probeReturn result = static_cast<BufferProbe::IBufferOperator *>(hook->handler)
                                   ->handleBuffer(*hook->probe, buffer);
    // The operator may have put another buffer in place, or none.
    GstBuffer *out = buffer.give();
    GST_PAD_PROBE_INFO_DATA(info) = out;
    if (!out)
        return GST_PAD_PROBE_HANDLED;
    return result == probeReturn::Probe_Drop ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
}
GstPadProbeCallback probe_callback(const BufferProbe &probe, BufferProbe::IHandler *&handler)
{
    BufferProbe::IBufferOperator *buffer_operator = nullptr;
    BufferProbe::IBufferObserver *buffer_observer = nullptr;
    BufferProbe::IBatchMetadataOperator *batch_op = nullptr;
    BufferProbe::IBatchMetadataObserver *batch_obs = nullptr;
    if (probe.query(buffer_operator)) {
        handler = buffer_operator;
        return on_buffer_operator;
    }
    if (probe.query(buffer_observer)) {
        handler = buffer_observer;
        return on_buffer_observer;
    }
    if (probe.query(batch_op)) {
        handler = batch_op;
        return on_batch<batch_operator>;
    }
    if (probe.query(batch_obs)) {
        handler = batch_obs;
        return on_batch<batch_observer>;
    }
    return nullptr;
}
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
// plugin.h: DS_CUSTOM_FACTORY_DEFINE_PARAM lists each parameter as
// {name: N, type: T, brief: "..", description: "..", default_value: V}, in a
// flow sequence. A new object starts with every parameter at its default.
void apply_defaults(CustomObject &object, const std::string &spec)
{
    YAML::Node params;
    try {
        params = YAML::Load(spec);
    }
    catch (const YAML::Exception &) {
        return;
    }
    for (const auto &param : params) {
        if (!param.IsMap() || !param["name"] || !param["default_value"])
            continue;
        const auto name = param["name"].as<std::string>();
        const auto type = param["type"] ? param["type"].as<std::string>() : std::string();
        const YAML::Node value = param["default_value"];
        int integer = 0;
        bool boolean = false;
        double real = 0;
        if (type == "integer" && YAML::convert<int>::decode(value, integer))
            object.set(name, Object::Value(integer));
        else if (type == "boolean" && YAML::convert<bool>::decode(value, boolean))
            object.set(name, Object::Value(boolean));
        else if ((type == "float" || type == "double") &&
                 YAML::convert<double>::decode(value, real))
            object.set(name, Object::Value(real));
        else if (type != "integer" && type != "boolean" && type != "float" && type != "double" &&
                 value.IsScalar())
            object.set(name, Object::Value(value.as<std::string>()));
    }
}
class Factory final : public CommonFactory {
  public:
    std::unique_ptr<CustomObject> createObject(const std::string &key,
                                               const std::string &name) override
    {
        // common_factory.hpp: objects come from registered factories; a key
        // with no factory names a module to load. No module, no object: the
        // samples report a null object as a failure.
        CustomFactory *factory = getCustomFactory(key.c_str());
        if (!factory && _load(key))
            factory = getCustomFactory(key.c_str());
        if (!factory)
            return nullptr;
        std::unique_ptr<CustomObject> object(factory->createObject(name));
        if (object)
            apply_defaults(*object, module_param_spec(key));
        return object;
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

    static bool load(const std::string &module)
    {
        return _load(module);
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
    if (!object)
        throw std::runtime_error("unknown probe factory: " + factory);
    auto *probe = dynamic_cast<BufferProbe *>(object.get());
    if (!probe)
        throw std::runtime_error("factory did not create a probe: " + factory);
    object.release();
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
    auto object = CommonFactory::getInstance().createObject(factory, name);
    if (!object)
        throw std::runtime_error("unknown signal handler factory: " + factory);
    auto *handler = dynamic_cast<SignalHandler *>(object.get());
    if (!handler)
        throw std::runtime_error("factory did not create a signal handler: " + factory);
    object.release();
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
    IHandler *handler = nullptr;
    GstPadProbeCallback callback = probe_callback(*this, handler);
    if (target_pad && callback)
        gst_pad_add_probe(target_pad, GST_PAD_PROBE_TYPE_BUFFER, callback,
                          new ProbeHook{this, handler},
                          [](gpointer hook) { delete static_cast<ProbeHook *>(hook); });
    if (target_pad)
        gst_object_unref(target_pad);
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
std::unique_ptr<CustomObject>
create_module_object(const std::string &module, const std::string &factory, const std::string &name)
{
    if (module.empty() || factory.empty())
        return nullptr;
    auto &common = CommonFactory::getInstance();
    if (!common.getCustomFactory(factory.c_str()))
        Factory::load(module);
    return common.createObject(factory, name);
}
}  // namespace deepstream
