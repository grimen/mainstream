// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <mutex>
#include <string>
#include <vector>
#include <stdexcept>
#include <gst/gst.h>
#include "object.hpp"
#include "custom_object.hpp"
#include "factory_metadata.h"
#include "signal_handler.hpp"
#include "runtime_internal.hpp"

// Instances of custom objects (probes, handlers, emitters, factories): a
// named GstObject with no behaviour of its own.
typedef struct {
    GstObject parent;
} GstDsCustomObject;
typedef struct {
    GstObjectClass parent_class;
} GstDsCustomObjectClass;
G_DEFINE_TYPE(GstDsCustomObject, gst_ds_custom_object, GST_TYPE_OBJECT)
static void gst_ds_custom_object_init(GstDsCustomObject *)
{
}
static void gst_ds_custom_object_class_init(GstDsCustomObjectClass *)
{
}

namespace deepstream {
namespace {
// Whether wanted is root or one of its subclasses. Only registered types are
// visited, so a number that is not a type is never dereferenced as one.
bool descends_from(GType wanted, GType root)
{
    if (wanted == root)
        return true;
    guint count = 0;
    GType *children = g_type_children(root, &count);
    bool found = false;
    for (guint i = 0; i < count && !found; ++i)
        found = descends_from(wanted, children[i]);
    g_free(children);
    return found;
}
bool concrete_gst_object_type(unsigned long type_id)
{
    // GstObject types are never fundamental, and fundamental numbers are the
    // only ones GLib looks up without dereferencing them.
    return type_id > G_TYPE_FUNDAMENTAL_MAX && descends_from(type_id, GST_TYPE_OBJECT) &&
           !G_TYPE_IS_ABSTRACT(type_id);
}
std::mutex subtype_lock;
template <typename F> GValue *make_value(GType type, F setter)
{
    auto *value = new GValue{};
    g_value_init(value, type);
    setter(value);
    return value;
}
// Reads a value as another fundamental type through the GLib transforms, which
// cover every numeric, boolean, enum and flags pairing. Strings parse as numbers.
template <typename T, typename Get, typename Parse>
T cast_value(const GValue *value, GType type, Get get, Parse parse)
{
    // An empty string, which is also what an unset custom object property
    // reads as, is zero: the open modules read parameters nobody set
    // (sample_video_feeder's "gpu-id").
    if (G_VALUE_HOLDS_STRING(value)) {
        const char *text = g_value_get_string(value);
        return text && *text ? static_cast<T>(parse(text)) : T{};
    }
    GValue target{};
    g_value_init(&target, type);
    const T result = g_value_transform(value, &target) ? static_cast<T>(get(&target)) : T{};
    g_value_unset(&target);
    return result;
}
long parse_long(const char *text)
{
    return std::stol(text);
}
unsigned long parse_ulong(const char *text)
{
    return std::stoul(text);
}
double parse_double(const char *text)
{
    return std::stod(text);
}
bool parse_bool(const char *text)
{
    if (!g_ascii_strcasecmp(text, "true") || !g_ascii_strcasecmp(text, "yes"))
        return true;
    if (!g_ascii_strcasecmp(text, "false") || !g_ascii_strcasecmp(text, "no"))
        return false;
    return std::stol(text) != 0;
}
}  // namespace

Object::Value::Value()
    : value_(make_value(G_TYPE_STRING, [](GValue *v) { g_value_set_string(v, ""); }))
{
}
#define SM_VALUE_CTOR(CXX, TYPE, SET)                                                              \
    Object::Value::Value(CXX input) : value_(make_value(TYPE, [&](GValue *v) { SET(v, input); }))  \
    {                                                                                              \
    }
SM_VALUE_CTOR(char, G_TYPE_CHAR, g_value_set_schar)
SM_VALUE_CTOR(unsigned char, G_TYPE_UCHAR, g_value_set_uchar)
SM_VALUE_CTOR(int, G_TYPE_INT, g_value_set_int)
SM_VALUE_CTOR(unsigned int, G_TYPE_UINT, g_value_set_uint)
SM_VALUE_CTOR(long, G_TYPE_LONG, g_value_set_long)
SM_VALUE_CTOR(unsigned long, G_TYPE_ULONG, g_value_set_ulong)
SM_VALUE_CTOR(float, G_TYPE_FLOAT, g_value_set_float)
SM_VALUE_CTOR(double, G_TYPE_DOUBLE, g_value_set_double)
SM_VALUE_CTOR(bool, G_TYPE_BOOLEAN, g_value_set_boolean)
#undef SM_VALUE_CTOR
Object::Value::Value(const std::string input) : Value(input.c_str())
{
}
Object::Value::Value(const char *input)
    : value_(make_value(G_TYPE_STRING, [&](GValue *v) { g_value_set_string(v, input); }))
{
}
Object::Value::Value(const Value &other) : value_(new GValue{})
{
    g_value_init(value_, G_VALUE_TYPE(other.value_));
    g_value_copy(other.value_, value_);
}
Object::Value::~Value()
{
    g_value_unset(value_);
    delete value_;
}
Object::Value &Object::Value::operator=(const Value &other)
{
    if (this != &other) {
        g_value_unset(value_);
        g_value_init(value_, G_VALUE_TYPE(other.value_));
        g_value_copy(other.value_, value_);
    }
    return *this;
}
Object::Value::operator char() const
{
    return cast_value<gchar>(value_, G_TYPE_CHAR, g_value_get_schar, parse_long);
}
Object::Value::operator unsigned char() const
{
    return cast_value<guchar>(value_, G_TYPE_UCHAR, g_value_get_uchar, parse_ulong);
}
Object::Value::operator int() const
{
    return cast_value<gint>(value_, G_TYPE_INT, g_value_get_int, parse_long);
}
Object::Value::operator unsigned int() const
{
    return cast_value<guint>(value_, G_TYPE_UINT, g_value_get_uint, parse_ulong);
}
Object::Value::operator long() const
{
    return cast_value<glong>(value_, G_TYPE_LONG, g_value_get_long, parse_long);
}
Object::Value::operator unsigned long() const
{
    return cast_value<gulong>(value_, G_TYPE_ULONG, g_value_get_ulong, parse_ulong);
}
Object::Value::operator float() const
{
    return static_cast<float>(static_cast<double>(*this));
}
Object::Value::operator double() const
{
    return cast_value<gdouble>(value_, G_TYPE_DOUBLE, g_value_get_double, parse_double);
}
Object::Value::operator std::string() const
{
    if (G_VALUE_HOLDS_STRING(value_))
        return g_value_get_string(value_) ?: "";
    if (G_VALUE_HOLDS_BOOLEAN(value_))
        return g_value_get_boolean(value_) ? "true" : "false";
    if (G_VALUE_HOLDS_UINT(value_))
        return std::to_string(g_value_get_uint(value_));
    if (G_VALUE_HOLDS_INT(value_))
        return std::to_string(g_value_get_int(value_));
    return "";
}
Object::Value::operator const char *() const
{
    return G_VALUE_HOLDS_STRING(value_) ? g_value_get_string(value_) : "";
}
Object::Value::operator bool() const
{
    return cast_value<bool>(value_, G_TYPE_BOOLEAN, g_value_get_boolean, parse_bool);
}
bool Object::Value::isChar() const
{
    return G_VALUE_HOLDS_CHAR(value_);
}
bool Object::Value::isUnsignedChar() const
{
    return G_VALUE_HOLDS_UCHAR(value_);
}
bool Object::Value::isInteger() const
{
    return G_VALUE_HOLDS_INT(value_);
}
bool Object::Value::isUnsignedInteger() const
{
    return G_VALUE_HOLDS_UINT(value_);
}
bool Object::Value::isFloat() const
{
    return G_VALUE_HOLDS_FLOAT(value_);
}
bool Object::Value::isString() const
{
    return G_VALUE_HOLDS_STRING(value_);
}
bool Object::Value::isBoolean() const
{
    return G_VALUE_HOLDS_BOOLEAN(value_);
}

Object::Object() : object_(nullptr)
{
}
// object.hpp: "Create an object from a type id", named by the given name.
// The id must be a concrete GstObject type, as every Object wraps one; an
// empty name lets GStreamer pick a unique default.
Object::Object(unsigned long type_id, const std::string &name) : object_(nullptr)
{
    if (!concrete_gst_object_type(type_id))
        throw std::invalid_argument("type id " + std::to_string(type_id) +
                                    " is not a concrete GstObject type");
    take(GST_OBJECT(
        g_object_new(GType(type_id), "name", name.empty() ? nullptr : name.c_str(), nullptr)));
}
Object::Object(const Object &other)
    : object_(other.object_ ? GST_OBJECT(gst_object_ref(other.object_)) : nullptr)
{
}
Object::Object(Object &&other) noexcept : object_(other.object_)
{
    other.object_ = nullptr;
}
Object &Object::operator=(const Object &other)
{
    if (this != &other) {
        if (object_)
            gst_object_unref(object_);
        object_ = other.object_ ? GST_OBJECT(gst_object_ref(other.object_)) : nullptr;
    }
    return *this;
}
Object &Object::operator=(Object &&other) noexcept
{
    if (this != &other) {
        if (object_)
            gst_object_unref(object_);
        object_ = other.object_;
        other.object_ = nullptr;
    }
    return *this;
}
Object::~Object()
{
    if (object_)
        gst_object_unref(object_);
}
const std::string Object::getName() const
{
    return object_ ? GST_OBJECT_NAME(object_) : "";
}
GstObject *Object::give()
{
    auto *object = object_;
    object_ = nullptr;
    return object;
}
Object &Object::take(GstObject *object)
{
    if (object_)
        gst_object_unref(object_);
    // Taking ownership sinks a floating reference and adopts an owned one as is.
    if (object && g_object_is_floating(object))
        gst_object_ref_sink(object);
    object_ = object;
    return *this;
}
Object &Object::seize(GstObject *object)
{
    if (object_)
        gst_object_unref(object_);
    object_ = object ? GST_OBJECT(gst_object_ref(object)) : nullptr;
    return *this;
}
Object &Object::set(const YAML::Node &params)
{
    if (params.IsMap())
        for (const auto &entry : params)
            set_(entry.first.as<std::string>(), entry.second);
    return *this;
}
void Object::set_(const std::string &name, const YAML::Node &value)
{
    if (!value || value.IsNull())
        return;
    if (value.IsScalar())
        set_(name, Value(value.as<std::string>()));
}
void Object::set_(const std::string &name, const Value &value)
{
    if (!object_)
        return;
    if (name == "config-file-path") {
        const char *override = g_getenv("MAINSTREAM_SM_INFER_CONFIG");
        const auto supplied = static_cast<std::string>(value);
        if (override && supplied.rfind("/opt/nvidia/", 0) == 0) {
            set_(name, Value(override));
            return;
        }
    }
    auto *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(object_), name.c_str());
    if (!spec)
        throw std::runtime_error("unknown property " + name + " on " + getName());
    GValue dst{};
    g_value_init(&dst, G_PARAM_SPEC_VALUE_TYPE(spec));
    bool converted = false;
    if (G_VALUE_HOLDS(&dst, GST_TYPE_CAPS)) {
        auto *caps = gst_caps_from_string(static_cast<std::string>(value).c_str());
        g_value_take_boxed(&dst, caps);
        converted = true;
    }
    else if (G_VALUE_TYPE(&dst) == G_VALUE_TYPE(value.value_)) {
        g_value_copy(value.value_, &dst);
        converted = true;
    }
    else if (value.isString()) {
        // YAML scalars arrive as strings: parse them as gst-launch does, which
        // accepts enum nicks, flags, 64-bit integers and doubles.
        converted = gst_value_deserialize(&dst, static_cast<std::string>(value).c_str());
    }
    else if (G_VALUE_HOLDS_ENUM(&dst)) {
        g_value_set_enum(&dst, static_cast<int>(value));
        converted = true;
    }
    else if (G_VALUE_HOLDS_FLAGS(&dst)) {
        g_value_set_flags(&dst, static_cast<unsigned int>(value));
        converted = true;
    }
    else {
        converted = g_value_transform(value.value_, &dst);
    }
    if (!converted) {
        g_value_unset(&dst);
        throw std::runtime_error("invalid property " + name);
    }
    g_object_set_property(G_OBJECT(object_), name.c_str(), &dst);
    g_value_unset(&dst);
}
Object::Value Object::get_(const std::string &name)
{
    if (!object_)
        return Value();
    auto *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(object_), name.c_str());
    if (!spec)
        throw std::runtime_error("unknown property " + name + " on " + getName());
    GValue value{};
    g_value_init(&value, G_PARAM_SPEC_VALUE_TYPE(spec));
    g_object_get_property(G_OBJECT(object_), name.c_str(), &value);
    Value result;
    g_value_unset(result.value_);
    g_value_init(result.value_, G_VALUE_TYPE(&value));
    g_value_copy(&value, result.value_);
    g_value_unset(&value);
    return result;
}
std::vector<std::string> Object::listSignals(bool is_action)
{
    std::vector<std::string> names;
    if (!object_)
        return names;
    for (GType type = G_OBJECT_TYPE(object_); type; type = g_type_parent(type)) {
        guint count = 0;
        guint *ids = g_signal_list_ids(type, &count);
        for (guint i = 0; i < count; ++i) {
            GSignalQuery query;
            g_signal_query(ids[i], &query);
            if (((query.signal_flags & G_SIGNAL_ACTION) != 0) == is_action)
                names.emplace_back(query.signal_name);
        }
        g_free(ids);
    }
    return names;
}
bool Object::connectSignal(const std::string &signal_name, SignalHandler &handler)
{
    guint id = 0;
    GQuark detail = 0;
    if (!object_ ||
        !g_signal_parse_name(signal_name.c_str(), G_OBJECT_TYPE(object_), &id, &detail, TRUE))
        return false;
    void *fn = handler.getCallbackFn(signal_name);
    if (!fn)
        return false;
    return g_signal_connect(object_, signal_name.c_str(), G_CALLBACK(fn), &handler) != 0;
}
void Object::emitSignal(const std::string &signal_name, va_list args)
{
    guint id = 0;
    GQuark detail = 0;
    if (!object_ ||
        !g_signal_parse_name(signal_name.c_str(), G_OBJECT_TYPE(object_), &id, &detail, FALSE))
        return;
    g_signal_emit_valist(object_, id, detail, args);
}
// object.hpp: "Return the object's type id". Every Object wraps a
// GstObject, so its type id is the GType of GstObject.
unsigned long Object::type()
{
    return GST_TYPE_OBJECT;
}

GType custom_object_subtype(const char *type_name)
{
    std::lock_guard<std::mutex> guard(subtype_lock);
    GType type = g_type_from_name(type_name);
    if (type)
        return type;
    GTypeQuery base;
    g_type_query(gst_ds_custom_object_get_type(), &base);
    return g_type_register_static_simple(gst_ds_custom_object_get_type(), type_name,
                                         base.class_size, nullptr, base.instance_size, nullptr,
                                         GTypeFlags(0));
}
GType custom_object_type(unsigned long type_id)
{
    return concrete_gst_object_type(type_id) ? GType(type_id) : gst_ds_custom_object_get_type();
}
// custom_object.hpp: type_id is "a unique 64-bit number to represent the
// type", so a number that is not a GstObject type still makes a named object.
CustomObject::CustomObject(unsigned long type_id, const char *, const std::string &name)
    : Object(custom_object_type(type_id), name)
{
}
void CustomObject::set_(const std::string &name, const Value &value)
{
    properties_.insert_or_assign(name, value);
}
void CustomObject::set_(const std::string &name, const YAML::Node &value)
{
    set_(name, Value(value.as<std::string>()));
}
Object::Value CustomObject::get_(const std::string &name)
{
    const auto it = properties_.find(name);
    return it == properties_.end() ? Value() : it->second;
}
}  // namespace deepstream

// factory_metadata.h: the type id plugin.h gives each custom factory, one
// GstObject type per factory name. GType names allow letters, digits, '-',
// '_' and '+', so other bytes (and '_') are spelled as _xx to keep names apart.
extern "C" unsigned long gst_custom_factory_get_type(const char *name)
{
    if (!name)
        return 0;
    std::string type_name = "GstDsCustomFactory-";
    for (const char *c = name; *c; ++c) {
        if (g_ascii_isalnum(*c) || *c == '-') {
            type_name += *c;
        }
        else {
            char escaped[4];
            g_snprintf(escaped, sizeof escaped, "_%02x", static_cast<unsigned char>(*c));
            type_name += escaped;
        }
    }
    return deepstream::custom_object_subtype(type_name.c_str());
}
