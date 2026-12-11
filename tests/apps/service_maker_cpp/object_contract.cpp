// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for Object, Object::Value and Element property access
// (object.hpp, element.hpp, custom_object.hpp) using CPU GStreamer elements.
#include <climits>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <gst/gst.h>
#include "element.hpp"
#include "pipeline.hpp"

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

// Runs one contract section; an escaping exception fails that section only.
template <typename F> void section(const char *name, F &&fn)
{
    try {
        fn();
    }
    catch (const std::exception &error) {
        std::fprintf(stderr, "%s: unexpected exception: %s\n", name, error.what());
        ++failures;
    }
}

template <typename F> bool throws(F &&fn)
{
    try {
        fn();
    }
    catch (const std::exception &) {
        return true;
    }
    return false;
}

using namespace deepstream;
using Value = Object::Value;

// "A value instance can be initialized with a specific type, meanwhile it can
// be casted back to its raw type."
void values_cast_back_to_their_raw_type()
{
    CHECK(static_cast<char>(Value('a')) == 'a');
    CHECK(Value('a').isChar());
    CHECK(static_cast<unsigned char>(Value(static_cast<unsigned char>(200))) == 200);
    CHECK(Value(static_cast<unsigned char>(200)).isUnsignedChar());
    CHECK(static_cast<int>(Value(-7)) == -7);
    CHECK(Value(-7).isInteger());
    CHECK(static_cast<unsigned int>(Value(4000000000U)) == 4000000000U);
    CHECK(Value(4000000000U).isUnsignedInteger());
    CHECK(static_cast<long>(Value(-5L)) == -5L);
    CHECK(static_cast<long>(Value(LONG_MAX)) == LONG_MAX);
    CHECK(static_cast<unsigned long>(Value(7UL)) == 7UL);
    CHECK(static_cast<unsigned long>(Value(ULONG_MAX)) == ULONG_MAX);
    CHECK(static_cast<float>(Value(1.5f)) == 1.5f);
    CHECK(Value(1.5f).isFloat());
    CHECK(static_cast<double>(Value(2.25)) == 2.25);
    CHECK(static_cast<bool>(Value(true)) && !static_cast<bool>(Value(false)));
    CHECK(Value(true).isBoolean());
    CHECK(static_cast<std::string>(Value(std::string("abc"))) == "abc");
    CHECK(std::string(static_cast<const char *>(Value("xyz"))) == "xyz");
    CHECK(Value("xyz").isString());

    // The default value is an empty string.
    Value empty;
    CHECK(empty.isString() && static_cast<std::string>(empty).empty());

    // Type predicates are exclusive.
    CHECK(!Value(1).isUnsignedInteger() && !Value(1).isString() && !Value(1).isBoolean());
    CHECK(!Value("1").isInteger() && !Value(1.0f).isInteger() && !Value('a').isUnsignedChar());
}

void values_convert_between_compatible_types()
{
    // Numeric strings read from YAML convert to numbers.
    CHECK(static_cast<int>(Value("42")) == 42);
    CHECK(static_cast<unsigned int>(Value("42")) == 42U);
    CHECK(static_cast<double>(Value("42")) == 42.0);
    CHECK(static_cast<bool>(Value("1")));
    CHECK(!static_cast<bool>(Value("0")));
    CHECK(static_cast<bool>(Value("true")) && !static_cast<bool>(Value("False")));
    CHECK(static_cast<long>(Value("-9000000000")) == -9000000000L);
    // Numbers widen and narrow between integer kinds.
    CHECK(static_cast<int>(Value(9U)) == 9);
    CHECK(static_cast<long>(Value(9)) == 9L);
    CHECK(static_cast<double>(Value(9)) == 9.0);
    CHECK(static_cast<double>(Value(0.5f)) == 0.5);
    CHECK(static_cast<int>(Value(true)) == 1);
    CHECK(static_cast<bool>(Value(3)));
    // Scalars print as strings.
    CHECK(static_cast<std::string>(Value(true)) == "true");
    CHECK(static_cast<std::string>(Value(false)) == "false");
    CHECK(static_cast<std::string>(Value(-3)) == "-3");
    CHECK(static_cast<std::string>(Value(3U)) == "3");
    // A non-string value has no C string form.
    CHECK(std::string(static_cast<const char *>(Value(3))).empty());
}

void values_copy_by_value()
{
    Value original(12);
    Value copy(original);
    CHECK(copy.isInteger() && static_cast<int>(copy) == 12);
    Value assigned("text");
    assigned = original;
    CHECK(assigned.isInteger() && static_cast<int>(assigned) == 12);
    Value &self = assigned;
    assigned = self;
    CHECK(static_cast<int>(assigned) == 12);
    original = Value("changed");
    CHECK(static_cast<int>(copy) == 12 && original.isString());
}

void objects_are_reference_based()
{
    Object empty;
    CHECK(!empty && empty.getName().empty());
    // A type id makes an object of that GstObject type; 0 is not one.
    Object named(GST_TYPE_BIN, "name");
    CHECK(named && named.getName() == "name");
    bool refused = false;
    try {
        Object none(0, "none");
    }
    catch (const std::invalid_argument &) {
        refused = true;
    }
    CHECK(refused);

    Element identity("identity", "id0");
    CHECK(static_cast<bool>(identity) && identity.getName() == "id0");

    // Copies refer to the same underlying object.
    Object copy(identity);
    CHECK(copy == identity && copy.getName() == "id0");
    Element downcast(copy);
    CHECK(downcast == identity);
    Object assigned;
    assigned = copy;
    CHECK(assigned == identity);
    assigned = assigned;
    CHECK(assigned == identity);

    // Moves transfer the reference and leave the source void.
    Object moved(std::move(assigned));
    CHECK(moved == identity && !assigned);
    Object move_assigned;
    move_assigned = std::move(moved);
    CHECK(move_assigned == identity && !moved);
    Element moved_element(std::move(move_assigned));
    CHECK(moved_element == identity && !move_assigned);
    move_assigned = std::move(move_assigned);

    // give() hands the reference to the caller; take() and seize() adopt one.
    Element donor("identity", "donor");
    GstObject *raw = donor.give();
    CHECK(!donor && raw != nullptr);
    CHECK(GST_OBJECT_REFCOUNT_VALUE(raw) == 1);
    Object taker;
    taker.take(raw);  // already owned: take adopts that reference
    CHECK(taker.getName() == "donor");
    CHECK(GST_OBJECT_REFCOUNT_VALUE(raw) == 1);
    Object seizer;
    seizer.seize(taker.getGObject());  // seize adds its own reference
    CHECK(seizer == taker);
    CHECK(GST_OBJECT_REFCOUNT_VALUE(raw) == 2);
    taker.take(nullptr);
    CHECK(!taker && seizer.getName() == "donor");
    seizer.seize(nullptr);
    CHECK(!seizer);

    // Assigning over a live reference releases the old object.
    Object holder(identity);
    holder = Object(Element("identity", "other"));
    CHECK(holder.getName() == "other");
    holder = Element("identity", "third");
    CHECK(holder.getName() == "third");
    const Object fourth(Element("identity", "fourth"));
    holder = fourth;
    CHECK(holder == const_cast<Object &>(fourth) && holder.getName() == "fourth");
}

void element_properties()
{
    Element sink("fakesink", "sink");
    // Typed set/get through the variadic helpers.
    sink.set("sync", false, "num-buffers", 3, "name", std::string("renamed"));
    bool sync = true;
    int buffers = 0;
    std::string name;
    sink.getProperty("sync", sync, "num-buffers", buffers, "name", name);
    CHECK(!sync && buffers == 3 && name == "renamed");

    // Values from YAML arrive as strings and convert to the property type.
    sink.set(YAML::Load("{sync: true, num-buffers: 7, ts-offset: -20, max-lateness: 5000, "
                        "qos: '1', blocksize: 8192, state-error: 2, empty: ~}"));
    sink.getProperty("sync", sync, "num-buffers", buffers);
    CHECK(sync && buffers == 7);
    long ts_offset = 0, lateness = 0;
    unsigned int blocksize = 0;
    int state_error = 0;
    bool qos = false;
    sink.getProperty("ts-offset", ts_offset, "max-lateness", lateness, "blocksize", blocksize,
                     "state-error", state_error, "qos", qos);
    CHECK(ts_offset == -20 && lateness == 5000 && blocksize == 8192U && qos);
    CHECK(state_error == 2);
    sink.set(YAML::Load("[1, 2]"));  // not a map: ignored

    // Enum properties accept the value nick used by gst-launch and YAML configs.
    Element source("videotestsrc", "src");
    source.set(YAML::Load("{pattern: ball}"));
    int pattern = -1;
    source.getProperty("pattern", pattern);
    CHECK(pattern == 18);  // GstVideoTestSrcPattern "ball"
    source.set("pattern", 1);
    source.getProperty("pattern", pattern);
    CHECK(pattern == 1);

    // Double properties accept YAML scalars.
    Element volume("volume", "vol");
    volume.set(YAML::Load("{volume: 0.5, mute: false}"));
    double level = 0;
    volume.getProperty("volume", level);
    CHECK(level == 0.5);

    // Flags properties accept numbers.
    Element playbin("playbin", "pb");
    playbin.set("flags", 3U);
    unsigned int flags = 0;
    playbin.getProperty("flags", flags);
    CHECK(flags == 3U);

    // Caps properties accept a caps string.
    Element filter("capsfilter", "filter");
    filter.set("caps", "video/x-raw,width=320,height=240");
    GstCaps *read = nullptr;
    g_object_get(filter.getGObject(), "caps", &read, nullptr);
    CHECK(read && gst_caps_get_size(read) == 1);
    if (read) {
        gint width = 0;
        gst_structure_get_int(gst_caps_get_structure(read, 0), "width", &width);
        CHECK(width == 320);
        gst_caps_unref(read);
    }

    // Unknown properties are errors, both for set and get.
    CHECK(throws([&] { sink.set("no-such-property", 1); }));
    CHECK(throws([&] {
        int unused = 0;
        sink.getProperty("no-such-property", unused);
    }));
    // A value that cannot become the property type is an error.
    CHECK(throws([&] { sink.set("num-buffers", "many"); }));
    CHECK(throws([&] { sink.set("sync", Value(1.5f)); }));

    // A void object has no properties to change.
    Object empty;
    empty.set("anything", 1);
    std::string nothing = "unchanged";
    empty.getProperty("anything", nothing);
    CHECK(nothing.empty());
}

class OwnerProbe final : public SignalEmitter::IActionOwner {
  public:
    explicit OwnerProbe(bool *destroyed) : destroyed_(destroyed)
    {
    }
    ~OwnerProbe() override
    {
        *destroyed_ = true;
    }
    std::vector<std::string> list() override
    {
        return {"start"};
    }
    void onAttached(SignalEmitter *, const std::string &, const std::string &) override
    {
    }

  private:
    bool *destroyed_;
};

class Provider final : public SignalHandler::IActionProvider {
  public:
    const SignalHandler::Callback *getCallbacks() override
    {
        return nullptr;
    }
};

void custom_objects_hold_properties()
{
    // Custom objects store arbitrary properties for their plugin to read.
    SignalHandler handler("handler", new Provider);
    CHECK(handler.getName() == "handler");
    handler.set("location", "/tmp/frames.raw", "frame-width", 320);
    handler.set(YAML::Load("{format: RGBA, use-gpu-memory: 'false'}"));
    std::string location, format;
    int width = 0;
    handler.getProperty("location", location, "frame-width", width, "format", format);
    CHECK(location == "/tmp/frames.raw" && width == 320 && format == "RGBA");
    handler.set("frame-width", 640);
    handler.getProperty("frame-width", width);
    CHECK(width == 640);
    std::string missing = "x";
    handler.getProperty("not-set", missing);
    CHECK(missing.empty());

    CHECK(BufferProbe::type() != SignalHandler::type());
    CHECK(SignalHandler::type() != SignalEmitter::type());

    bool destroyed = false;
    {
        SignalEmitter emitter("emitter", new OwnerProbe(&destroyed));
        CHECK(emitter.getName() == "emitter");
    }
    CHECK(destroyed);  // the emitter owns its action owner
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    section("values_cast_back_to_their_raw_type", [&] { values_cast_back_to_their_raw_type(); });
    section("values_convert_between_compatible_types",
            [&] { values_convert_between_compatible_types(); });
    section("values_copy_by_value", [&] { values_copy_by_value(); });
    section("objects_are_reference_based", [&] { objects_are_reference_based(); });
    section("element_properties", [&] { element_properties(); });
    section("custom_objects_hold_properties", [&] { custom_objects_hold_properties(); });
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
