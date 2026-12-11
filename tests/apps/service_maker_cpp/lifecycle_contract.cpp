// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for the Service Maker pipeline life cycle, signal wiring
// and typed object construction.
//
//  - Pipeline::prepare / activate / run / run_after_prepare
//    (includes/pipeline.hpp: "Intialize the pipeline", "Start the pipeline
//    after it is already intialized"). The open reference apps initialise a
//    pipeline by setting it to PAUSED, report a refused state change as -1,
//    and only then go to PLAYING (main() of src/apps/sample_apps/
//    deepstream-app/deepstream_app_main.c and deepstream-test5/
//    deepstream_test5_app_main.c). deepstream_test5.cpp in the Service Maker
//    samples calls prepare(listener) and later activate() and wait().
//  - Element::connectSignal (includes/element.hpp: "Connect a signal handler
//    to the element"; "names of the signals for the handler to connect,
//    separated by '/'") and the smart_recording_signal handler, whose open
//    module (src/service-maker/sources/modules/smart_recording_signal/
//    smart_recording_signal.cpp) answers "sr-done" with
//    "Source recorded at %s/%s. Duration %.2f sec".
//  - Pipeline::attach (includes/pipeline.hpp: "Supported custom objects can
//    be buffer probes, signal handlers").
//  - Object(type_id, name) (includes/object.hpp: "Create an object from a
//    type id") and gst_custom_factory_get_type() (includes/
//    factory_metadata.h), which plugin.h hands to CustomFactory.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <gst/gst.h>
#include "common_factory.hpp"
#include "custom_factory.hpp"
#include "factory_metadata.h"
#include "gst-nvdssr.h"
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

GstState settled_state(Pipeline &pipeline)
{
    GstState state = GST_STATE_VOID_PENDING;
    gst_element_get_state(GST_ELEMENT(pipeline.getGObject()), &state, nullptr, 5 * GST_SECOND);
    return state;
}

// Everything the library writes to stdout while fn runs.
std::string stdout_of(const std::function<void()> &fn)
{
    std::fflush(stdout);
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0)
        return "";
    const int saved = dup(STDOUT_FILENO);
    dup2(pipe_fds[1], STDOUT_FILENO);
    close(pipe_fds[1]);
    fn();
    std::fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    std::string text;
    char chunk[512];
    ssize_t got = 0;
    while ((got = read(pipe_fds[0], chunk, sizeof chunk)) > 0)
        text.append(chunk, size_t(got));
    close(pipe_fds[0]);
    return text;
}

// Exposes the protected run helpers of the header.
class Runner : public Pipeline {
  public:
    explicit Runner(const char *name) : Pipeline(name)
    {
    }
    int runAll()
    {
        return run();
    }
    int runPrepared()
    {
        return run_after_prepare();
    }
};

void build_test_stream(Pipeline &pipeline)
{
    pipeline.add("videotestsrc", "src", "num-buffers", 3).add("fakesink", "sink", "sync", false);
    pipeline.link("src", "sink");
}

// A source whose start fails: READY -> PAUSED is refused synchronously.
void build_missing_file(Pipeline &pipeline)
{
    pipeline.add("filesrc", "src", "location", "/nonexistent/mainstream-sm-input")
        .add("fakesink", "sink");
    pipeline.link("src", "sink");
}

// --- prepare / activate / run ----------------------------------------------
void prepare_initialises_to_paused()
{
    Pipeline pipeline("prepared");
    build_test_stream(pipeline);
    CHECK(pipeline.prepare() == 0);
    CHECK(settled_state(pipeline) == GST_STATE_PAUSED);
    CHECK(!pipeline.isRunning());
    pipeline.activate();
    CHECK(settled_state(pipeline) == GST_STATE_PLAYING);
    pipeline.wait();
}

void prepare_listener_sees_initialisation()
{
    Pipeline pipeline("prepared-listener");
    build_test_stream(pipeline);
    int paused = 0, playing = 0, eos = 0;
    CHECK(pipeline.prepare([&](Pipeline &, const Pipeline::Message &message) {
        if (auto *state = dynamic_cast<const Pipeline::StateTransitionMessage *>(&message)) {
            if (state->getName() != "prepared-listener")
                return;
            Pipeline::State old_state, new_state;
            state->getState(old_state, new_state);
            paused += new_state == Pipeline::PAUSED && old_state == Pipeline::READY;
            playing += new_state == Pipeline::PLAYING;
        }
        if (dynamic_cast<const Pipeline::EOSMessage *>(&message))
            ++eos;
    }) == 0);
    pipeline.activate().wait();
    CHECK(paused == 1 && playing == 1 && eos == 1);
}

void prepare_reports_a_refused_initialisation()
{
    Pipeline pipeline("unprepared");
    build_missing_file(pipeline);
    CHECK(pipeline.prepare() != 0);
    Pipeline listened("unprepared-listener");
    build_missing_file(listened);
    CHECK(listened.prepare([](Pipeline &, const Pipeline::Message &) {}) != 0);
}

void run_prepares_starts_and_waits()
{
    Runner good("run-good");
    build_test_stream(good);
    CHECK(good.runAll() == 0);
    GstState state = GST_STATE_VOID_PENDING;
    gst_element_get_state(GST_ELEMENT(good.getGObject()), &state, nullptr, 0);
    CHECK(state == GST_STATE_NULL);  // ran to the end and was torn down

    Runner missing("run-missing");
    build_missing_file(missing);
    CHECK(missing.runAll() != 0);

    Runner prepared("run-prepared");
    build_test_stream(prepared);
    CHECK(prepared.prepare() == 0);
    CHECK(prepared.runPrepared() == 0);

    // A streaming error ends the run with a failure status, not an exception.
    Runner broken("run-broken");
    broken.add("videotestsrc", "src", "num-buffers", 3).add("identity", "dangling");
    broken.link("src", "dangling");
    int status = 0;
    CHECK(!throws([&] { status = broken.runAll(); }));
    CHECK(status != 0);
}

// --- signal handlers --------------------------------------------------------
std::atomic<int> g_handoffs{0};
std::atomic<void *> g_handoff_user{nullptr};
void on_handoff(GstElement *, GstBuffer *, gpointer user)
{
    g_handoff_user = user;
    ++g_handoffs;
}
const SignalHandler::Callback kHandoff[] = {{"handoff", (void *)on_handoff}, {"", nullptr}};
class HandoffProvider final : public SignalHandler::IActionProvider {
  public:
    const SignalHandler::Callback *getCallbacks() override
    {
        return kHandoff;
    }
};

void connect_signal_delivers_to_the_handler()
{
    Pipeline pipeline("handoffs");
    pipeline.add("videotestsrc", "src", "num-buffers", 3)
        .add("identity", "id", "signal-handoffs", true)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "id").link("id", "sink");
    auto *handler = new SignalHandler("counter", new HandoffProvider);
    g_handoffs = 0;
    pipeline["id"].connectSignal("handoff", handler);
    CHECK(pipeline["id"].getSignalHandler("counter") == handler);
    pipeline.start().wait();
    CHECK(g_handoffs == 3);
    CHECK(g_handoff_user == handler);

    // Pipeline::attach connects a handler to the signal named by the tip.
    Pipeline attached("attached-handoffs");
    attached.add("videotestsrc", "src", "num-buffers", 2)
        .add("identity", "id", "signal-handoffs", true)
        .add("fakesink", "sink", "sync", false);
    attached.link("src", "id").link("id", "sink");
    g_handoffs = 0;
    attached.attach("id", new SignalHandler("attached", new HandoffProvider), "handoff");
    attached.start().wait();
    CHECK(g_handoffs == 2);
}

void connect_signal_refuses_what_it_cannot_connect()
{
    Element identity("identity", "refuser");
    // The element has no such signal.
    CHECK(throws([&] {
        identity.connectSignal("no-such-signal", new SignalHandler("a", new HandoffProvider));
    }));
    // The handler has no callback for the signal.
    CHECK(throws([&] {
        identity.connectSignal("handoff/notify", new SignalHandler("b", new HandoffProvider));
    }));
    // The first of several names already fails.
    CHECK(throws([&] {
        identity.connectSignal("no-such-signal/handoff",
                               new SignalHandler("d", new HandoffProvider));
    }));
    // No signal named at all.
    CHECK(throws([&] { identity.connectSignal("", new SignalHandler("c", new HandoffProvider)); }));
    // The element owns the handler either way: nothing leaks, nothing dangles.
    CHECK(identity.getSignalHandler("a") != nullptr);
    CHECK(throws([&] { identity.connectSignal("handoff", nullptr); }));
    // Factories that do not exist cannot make handlers.
    CHECK(throws([&] { identity.connectSignal("no_such_signal_factory", "x", "handoff"); }));
}

// --- smart_recording_signal -------------------------------------------------
struct SrElement {
    GstElement parent;
};
struct SrElementClass {
    GstElementClass parent_class;
};
G_DEFINE_TYPE(SrElement, sr_element, GST_TYPE_ELEMENT)
void sr_element_init(SrElement *)
{
}
void sr_element_class_init(SrElementClass *klass)
{
    // The "sr-done" signal of nvurisrcbin (src/gst-plugins/gst-nvurisrcbin/
    // gstdsnvurisrcbin.cpp): recording info and the user data.
    g_signal_new("sr-done", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, nullptr, nullptr,
                 nullptr, G_TYPE_NONE, 2, G_TYPE_POINTER, G_TYPE_POINTER);
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "sr stand-in", "Source",
                                          "sr-done stand-in", "mainstream");
}

void smart_recording_signal_reports_sr_done()
{
    gst_element_register(nullptr, "smsrstandin", GST_RANK_NONE, sr_element_get_type());
    Element source("smsrstandin", "src_0");
    source.connectSignal("smart_recording_signal", "sr", "sr-done");
    SignalHandler *sr = source.getSignalHandler("sr");
    CHECK(sr != nullptr);
    CHECK(sr && sr->getCallbackFn("sr-done") != nullptr);
    NvDsSRRecordingInfo info{};
    char dir[] = "/rec";
    char file[] = "clip.mp4";
    info.dirpath = dir;
    info.filename = file;
    info.duration = 1500;
    const auto out =
        stdout_of([&] { g_signal_emit_by_name(source.getGObject(), "sr-done", &info, nullptr); });
    CHECK(out == "Source recorded at /rec/clip.mp4. Duration 1.50 sec");

    // The handler only answers sr-done.
    Element plain("fakesink", "plain");
    CHECK(throws([&] { plain.connectSignal("smart_recording_signal", "sr", "start-sr"); }));
}

// A registered factory makes the handler that connectSignal connects.
class HandoffFactory final : public CustomFactory {
  public:
    HandoffFactory()
        : CustomFactory("lifecycle_handoff", gst_custom_factory_get_type("lifecycle_handoff"))
    {
    }
    CustomObject *createObject(const std::string &name) override
    {
        return new SignalHandler(name, "lifecycle_handoff", new HandoffProvider);
    }
};

class ProbeOnlyFactory final : public CustomFactory {
  public:
    ProbeOnlyFactory()
        : CustomFactory("lifecycle_probe", gst_custom_factory_get_type("lifecycle_probe"))
    {
    }
    CustomObject *createObject(const std::string &name) override
    {
        return new BufferProbe(name, "lifecycle_probe", nullptr);
    }
};

void registered_factories_make_handlers()
{
    CHECK(CommonFactory::getInstance().addCustomFactory(new HandoffFactory, "lifecycle_handoff"));
    Pipeline pipeline("factory-handoffs");
    pipeline.add("videotestsrc", "src", "num-buffers", 2)
        .add("identity", "id", "signal-handoffs", true)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "id").link("id", "sink");
    g_handoffs = 0;
    pipeline.attach("id", "lifecycle_handoff", "made", "handoff");
    CHECK(pipeline["id"].getSignalHandler("made") != nullptr);
    pipeline.start().wait();
    CHECK(g_handoffs == 2);

    // Element::connectSignal takes the handler from the same factory.
    Element direct("identity", "direct");
    direct.connectSignal("lifecycle_handoff", "connected", "handoff");
    CHECK(direct.getSignalHandler("connected") != nullptr);

    // A factory that makes something other than a signal handler is refused.
    CHECK(CommonFactory::getInstance().addCustomFactory(new ProbeOnlyFactory, "lifecycle_probe"));
    CHECK(throws([&] { direct.connectSignal("lifecycle_probe", "not-a-handler", "handoff"); }));
    CHECK(direct.getSignalHandler("not-a-handler") == nullptr);
}

// The built-in sample_video_feeder answers both appsrc signals.
void feeder_answers_need_and_enough_data()
{
    Element appsrc("appsrc", "feeder-src");
    appsrc.connectSignal("sample_video_feeder", "feeder", "need-data/enough-data");
    SignalHandler *feeder = appsrc.getSignalHandler("feeder");
    CHECK(feeder && feeder->getCallbackFn("need-data") && feeder->getCallbackFn("enough-data"));
    g_signal_emit_by_name(appsrc.getGObject(), "enough-data");  // nothing to hold back
}

// --- attach -----------------------------------------------------------------
class Owner final : public SignalEmitter::IActionOwner {
  public:
    explicit Owner(bool *destroyed) : destroyed_(destroyed)
    {
    }
    ~Owner() override
    {
        *destroyed_ = true;
    }
    std::vector<std::string> list() override
    {
        return {};
    }
    void onAttached(SignalEmitter *, const std::string &, const std::string &) override
    {
    }

  private:
    bool *destroyed_;
};

void attach_refuses_other_objects()
{
    Pipeline pipeline("attach-refuses");
    pipeline.add("identity", "id");
    bool destroyed = false;
    CHECK(throws(
        [&] { pipeline.attach("id", new SignalEmitter("emitter", new Owner(&destroyed))); }));
    CHECK(destroyed);  // refused, and released rather than leaked
    CHECK(throws([&] { pipeline.attach("id", nullptr); }));
}

// --- typed objects ----------------------------------------------------------
void object_from_a_type_id()
{
    Object bin(GST_TYPE_BIN, "made-bin");
    CHECK(bin);
    CHECK(bin.getName() == "made-bin");
    CHECK(bin && G_OBJECT_TYPE(bin.getGObject()) == GST_TYPE_BIN);
    CHECK(bin && !g_object_is_floating(bin.getGObject()));

    Object unnamed(GST_TYPE_PIPELINE, "");
    CHECK(unnamed && !unnamed.getName().empty());

    // Only concrete GstObject types make objects.
    CHECK(throws([] { Object(G_TYPE_OBJECT, "plain-gobject"); }));
    CHECK(throws([] { Object(GST_TYPE_OBJECT, "abstract"); }));
    CHECK(throws([] { Object(GST_TYPE_ELEMENT, "abstract-element"); }));
    CHECK(throws([] { Object(0, "zero"); }));
    CHECK(throws([] { Object(77, "not-a-type"); }));
    CHECK(throws([] { Object(0x5eedbeefUL, "stray"); }));

    // Custom factories get a type of their own per name.
    const unsigned long first = gst_custom_factory_get_type("lifecycle-factory");
    CHECK(first != 0);
    CHECK(gst_custom_factory_get_type("lifecycle-factory") == first);
    CHECK(gst_custom_factory_get_type("lifecycle other/factory") != first);
    CHECK(g_type_is_a(first, GST_TYPE_OBJECT));
    CHECK(gst_custom_factory_get_type(nullptr) == 0);
    Object factory_object(first, "factory-instance");
    CHECK(factory_object.getName() == "factory-instance");

    // Probes, handlers and emitters are objects of their own types.
    BufferProbe probe("typed-probe", nullptr);
    CHECK(probe && probe.getName() == "typed-probe");
    CHECK(probe && G_OBJECT_TYPE(probe.getGObject()) == BufferProbe::type());
    SignalHandler handler("typed-handler", nullptr);
    CHECK(handler && G_OBJECT_TYPE(handler.getGObject()) == SignalHandler::type());
    SignalEmitter emitter("typed-emitter", nullptr);
    CHECK(emitter && G_OBJECT_TYPE(emitter.getGObject()) == SignalEmitter::type());
    // A custom object with a number of its own still gets a named object.
    CustomObject custom(4242, nullptr, "numbered");
    CHECK(custom && custom.getName() == "numbered");
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    section("prepare_initialises_to_paused", [] { prepare_initialises_to_paused(); });
    section("prepare_listener_sees_initialisation", [] { prepare_listener_sees_initialisation(); });
    section("prepare_reports_a_refused_initialisation",
            [] { prepare_reports_a_refused_initialisation(); });
    section("run_prepares_starts_and_waits", [] { run_prepares_starts_and_waits(); });
    section("connect_signal_delivers_to_the_handler",
            [] { connect_signal_delivers_to_the_handler(); });
    section("connect_signal_refuses_what_it_cannot_connect",
            [] { connect_signal_refuses_what_it_cannot_connect(); });
    section("smart_recording_signal_reports_sr_done",
            [] { smart_recording_signal_reports_sr_done(); });
    section("registered_factories_make_handlers", [] { registered_factories_make_handlers(); });
    section("feeder_answers_need_and_enough_data", [] { feeder_answers_need_and_enough_data(); });
    section("attach_refuses_other_objects", [] { attach_refuses_other_objects(); });
    section("object_from_a_type_id", [] { object_from_a_type_id(); });
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
