// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <vector>
#include <stdexcept>
#include <gst/gst.h>
#include "object.hpp"
#include "custom_object.hpp"

namespace deepstream {
namespace {
template <typename F> GValue *make_value(GType type, F setter)
{
    auto *value = new GValue{};
    g_value_init(value, type);
    setter(value);
    return value;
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
    return static_cast<char>(static_cast<int>(*this));
}
Object::Value::operator unsigned char() const
{
    return static_cast<unsigned char>(static_cast<unsigned int>(*this));
}
Object::Value::operator int() const
{
    if (G_VALUE_HOLDS_INT(value_))
        return g_value_get_int(value_);
    if (G_VALUE_HOLDS_UINT(value_))
        return static_cast<int>(g_value_get_uint(value_));
    if (G_VALUE_HOLDS_BOOLEAN(value_))
        return g_value_get_boolean(value_);
    if (G_VALUE_HOLDS_STRING(value_))
        return std::stoi(g_value_get_string(value_));
    return 0;
}
Object::Value::operator unsigned int() const
{
    return static_cast<unsigned int>(static_cast<int>(*this));
}
Object::Value::operator long() const
{
    return static_cast<long>(static_cast<int>(*this));
}
Object::Value::operator unsigned long() const
{
    return static_cast<unsigned long>(static_cast<unsigned int>(*this));
}
Object::Value::operator float() const
{
    return static_cast<float>(static_cast<double>(*this));
}
Object::Value::operator double() const
{
    if (G_VALUE_HOLDS_DOUBLE(value_))
        return g_value_get_double(value_);
    if (G_VALUE_HOLDS_FLOAT(value_))
        return g_value_get_float(value_);
    return static_cast<int>(*this);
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
    if (G_VALUE_HOLDS_BOOLEAN(value_))
        return g_value_get_boolean(value_);
    return static_cast<int>(*this) != 0;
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
Object::Object(unsigned long, const std::string &) : object_(nullptr)
{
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
    object_ = object ? GST_OBJECT(gst_object_ref_sink(object)) : nullptr;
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
    else if (G_VALUE_HOLDS_ENUM(&dst)) {
        g_value_set_enum(&dst, static_cast<int>(value));
        converted = true;
    }
    else if (G_VALUE_HOLDS_FLAGS(&dst)) {
        g_value_set_flags(&dst, static_cast<unsigned int>(value));
        converted = true;
    }
    else if (G_VALUE_TYPE(&dst) == G_VALUE_TYPE(value.value_)) {
        g_value_copy(value.value_, &dst);
        converted = true;
    }
    else {
        converted = g_value_transform(value.value_, &dst);
        if (!converted && value.isString()) {
            const auto string = static_cast<std::string>(value);
            if (G_VALUE_HOLDS_BOOLEAN(&dst)) {
                g_value_set_boolean(&dst, string == "true" || string == "1");
                converted = true;
            }
            else if (G_VALUE_HOLDS_INT(&dst)) {
                g_value_set_int(&dst, std::stoi(string));
                converted = true;
            }
            else if (G_VALUE_HOLDS_UINT(&dst)) {
                g_value_set_uint(&dst, std::stoul(string));
                converted = true;
            }
        }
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
std::vector<std::string> Object::listSignals(bool)
{
    return {};
}
bool Object::connectSignal(const std::string &, SignalHandler &)
{
    return false;
}
void Object::emitSignal(const std::string &, va_list)
{
}
unsigned long Object::type()
{
    return 0;
}

CustomObject::CustomObject(unsigned long type_id, const char *, const std::string &name)
    : Object(type_id, name)
{
    take(GST_OBJECT(gst_pipeline_new(name.c_str())));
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
