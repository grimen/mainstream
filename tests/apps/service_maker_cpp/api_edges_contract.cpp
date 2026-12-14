// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for the less travelled Service Maker C++ API: object
// signals (object.hpp), signal handlers and emitters (signal_handler.hpp,
// signal_emitter.hpp), the common and custom factories (common_factory.hpp,
// custom_factory.hpp, plugin.h), Pipeline::wait/stop and smart record
// (pipeline.hpp), the sample_video_feeder / sample_video_receiver handlers, and the metadata
// wrappers fed with incomplete NvDs structures (metadata.hpp).
//
// The only stand-ins are at library and GStreamer boundaries: a recorder
// element with the nvurisrcbin smart-record signals, a muxer pad probe that
// attaches NvDsBatchMeta, and operator new failure injection.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include "buffer.hpp"
#include "common_factory.hpp"
#include "custom_factory.hpp"
#include "gst-nvdssr.h"
#include "gstnvdsmeta.h"
#include "lib/msgbroker_c2d_receiver.hpp"
#include "metadata.hpp"
#include "nvbufsurface.h"
#include "nvdspreprocess_meta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "pipeline.hpp"
#include "source_config.hpp"
#include "tensor.hpp"

// --- failure injection at library boundaries --------------------------------
// Each counter fails the Nth following call (1 = the next one); 0 disarms.
static std::atomic<int> g_fail_new{0};
static std::atomic<int> g_fail_surface_copy{0};
static std::atomic<int> g_fail_cuda_malloc{0};
static std::atomic<int> g_fail_cuda_memcpy{0};

static bool fire(std::atomic<int> &counter)
{
    int n = counter.load();
    while (n > 0 && !counter.compare_exchange_weak(n, n - 1)) {
    }
    return n == 1;
}

extern "C" int NvBufSurfaceCopy(NvBufSurface *src, NvBufSurface *dst)
{
    if (fire(g_fail_surface_copy))
        return -1;
    using Fn = int (*)(NvBufSurface *, NvBufSurface *);
    static Fn real_fn = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "NvBufSurfaceCopy"));
    return real_fn ? real_fn(src, dst) : -1;
}

extern "C" int cudaMalloc(void **devPtr, size_t size)
{
    if (fire(g_fail_cuda_malloc))
        return 2;
    using Fn = int (*)(void **, size_t);
    static Fn real_fn = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "cudaMalloc"));
    if (!real_fn)
        real_fn = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "hipMalloc"));
    return real_fn ? real_fn(devPtr, size) : 2;
}

extern "C" int cudaMemcpy(void *dst, const void *src, size_t count, int kind)
{
    if (fire(g_fail_cuda_memcpy))
        return 2;
    using Fn = int (*)(void *, const void *, size_t, int);
    static Fn real_fn = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "cudaMemcpy"));
    if (!real_fn)
        real_fn = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "hipMemcpy"));
    return real_fn ? real_fn(dst, src, count, kind) : 2;
}

void *operator new(std::size_t size)
{
    if (fire(g_fail_new))
        throw std::bad_alloc();
    if (void *p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept
{
    std::free(p);
}
void operator delete(void *p, std::size_t) noexcept
{
    std::free(p);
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

struct Counter {
    std::atomic<int> buffers{0};
};
GstPadProbeReturn count_buffer(GstPad *, GstPadProbeInfo *, gpointer raw)
{
    ++static_cast<Counter *>(raw)->buffers;
    return GST_PAD_PROBE_OK;
}
void count_on(Element &element, const char *pad_name, Counter &counter)
{
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), pad_name);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffer, &counter, nullptr);
    gst_object_unref(pad);
}

// Muxer stand-in: attaches a one-frame NvDsBatchMeta to every buffer.
GstPadProbeReturn attach_batch(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}

// --- Pipeline::wait ends when the pipeline is stopped -----------------------
void wait_returns_after_stop()
{
    Pipeline pipeline("stoppable");
    pipeline.add("videotestsrc", "src", "is-live", true).add("fakesink", "sink");
    pipeline.link("src", "sink");
    pipeline.start();
    std::thread stopper([&pipeline] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        pipeline.stop();
    });
    pipeline.wait();  // the watchdog in main() fails a wait that never returns
    stopper.join();
    CHECK(!pipeline.isRunning());
    pipeline.wait();  // a stopped pipeline has nothing left to wait for
}

// Pipeline exposes thread_ and the run hooks to subclasses.
class WorkerPipeline : public Pipeline {
  public:
    explicit WorkerPipeline(std::atomic<bool> *done) : Pipeline("worker")
    {
        thread_ = std::thread([done] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            *done = true;
        });
        add("videotestsrc", "src", "num-buffers", 2).add("fakesink", "sink", "sync", false);
        link("src", "sink");
    }
    // Both run helpers play a short stream to its end.
    int runHooks()
    {
        return run() + run_after_prepare();
    }
};

void pipeline_subclass_and_released_object()
{
    std::atomic<bool> done{false};
    {
        WorkerPipeline worker(&done);
        CHECK(worker.runHooks() == 0);
    }
    CHECK(done);  // the destructor joins the subclass worker before returning

    Pipeline pipeline("released");
    GstObject *raw = pipeline.give();
    CHECK(raw != nullptr);
    CHECK(!pipeline.isRunning());  // a pipeline without a GStreamer object never runs
    gst_object_unref(raw);
}

// --- object signals ---------------------------------------------------------
std::atomic<int> g_handoffs{0};
SignalHandler *g_handoff_handler = nullptr;
void on_handoff(GstElement *, GstBuffer *, gpointer user)
{
    if (user == g_handoff_handler)
        ++g_handoffs;
}
const SignalHandler::Callback kCallbacks[] = {{"handoff", (void *)on_handoff}, {"", nullptr}};
class Callbacks final : public SignalHandler::IActionProvider {
  public:
    const SignalHandler::Callback *getCallbacks() override
    {
        return kCallbacks;
    }
};

bool contains(const std::vector<std::string> &names, const std::string &name)
{
    for (const auto &n : names)
        if (n == name)
            return true;
    return false;
}

void object_signals()
{
    Element identity("identity", "id");
    const auto plain = identity.listSignals(false);
    const auto actions = identity.listSignals(true);
    CHECK(contains(plain, "handoff") && !contains(actions, "handoff"));
    Element appsrc("appsrc", "feed");
    CHECK(contains(appsrc.listSignals(true), "end-of-stream"));
    CHECK(contains(appsrc.listSignals(false), "need-data"));
    Object empty;
    CHECK(empty.listSignals(false).empty());

    SignalHandler handler("h", new Callbacks);
    CHECK(handler.getCallbackFn("handoff") == (void *)on_handoff);
    CHECK(handler.getCallbackFn("absent") == nullptr);
    SignalHandler bare("bare", nullptr);
    CHECK(bare.getCallbackFn("handoff") == nullptr);

    g_handoff_handler = &handler;
    g_handoffs = 0;
    Pipeline pipeline("signals");
    pipeline.add("videotestsrc", "src", "num-buffers", 3)
        .add("identity", "id", "signal-handoffs", true)
        .add("fakesink", "sink");
    pipeline.link("src", "id").link("id", "sink");
    CHECK(static_cast<Object &>(pipeline["id"]).connectSignal("handoff", handler));
    CHECK(!static_cast<Object &>(pipeline["id"]).connectSignal("no-such-signal", handler));
    CHECK(!static_cast<Object &>(pipeline["id"])
               .connectSignal("notify", handler));  // no callback for it
    CHECK(!empty.connectSignal("handoff", handler));
    pipeline.start().wait();
    CHECK(g_handoffs == 3);
    g_handoff_handler = nullptr;

    // No handler can be made for a plugin key that names no factory.
    Element feed("appsrc", "feed2");
    bool refused = false;
    try {
        feed.connectSignal("sample_video_receiver_typo", "noop", "need-data");
    }
    catch (const std::exception &) {
        refused = true;
    }
    CHECK(refused && feed.getSignalHandler("noop") == nullptr);

    CHECK(Object::type() != BufferProbe::type());
    CHECK(BufferProbe::type() != SignalHandler::type());
    CHECK(SignalHandler::type() != SignalEmitter::type());
}

void emit_through(Object &object, const char *name, ...)
{
    va_list args;
    va_start(args, name);
    object.emitSignal(name, args);
    va_end(args);
}

class Recorder final : public SignalEmitter::IActionOwner {
  public:
    explicit Recorder(std::vector<std::string> *log) : log_(log)
    {
    }
    std::vector<std::string> list() override
    {
        return {"end-of-stream"};
    }
    void onAttached(SignalEmitter *, const std::string &action, const std::string &object) override
    {
        log_->push_back(action + "@" + object);
    }

  private:
    std::vector<std::string> *log_;
};

void signal_emitter_actions()
{
    std::vector<std::string> log;
    SignalEmitter emitter("eos", new Recorder(&log));
    Pipeline pipeline("emitter");
    pipeline.add("appsrc", "feed", "caps", "video/x-raw,format=I420,width=16,height=16")
        .add("fakesink", "sink");
    pipeline.link("feed", "sink");
    emitter.attach("push-buffer", pipeline["feed"]);  // not an action this owner lists
    Object empty;
    emitter.attach("end-of-stream", empty);
    CHECK(log.empty());
    emitter.attach("end-of-stream", pipeline["feed"]);
    CHECK(log.size() == 1 && log[0] == "end-of-stream@feed");
    pipeline.start();
    GstFlowReturn other = GST_FLOW_ERROR;
    emitter.emit("end-of-stream", "elsewhere", &other);
    CHECK(other == GST_FLOW_ERROR);  // no attached object by that name
    GstFlowReturn result = GST_FLOW_ERROR;
    emitter.emit("end-of-stream", "feed", &result);
    CHECK(result == GST_FLOW_OK);
    pipeline.wait();  // the emitted end-of-stream ends the pipeline

    // Object::emitSignal ignores names the object does not have.
    Element identity("identity", "quiet");
    emit_through(identity, "no-such-signal");
    Object nothing;
    emit_through(nothing, "end-of-stream");

    // The smart_recording_action emitter supports start-sr and stop-sr.
    auto made = CommonFactory::getInstance().createObject("smart_recording_action", "sr");
    auto *sr = dynamic_cast<SignalEmitter *>(made.get());
    CHECK(sr != nullptr);
    if (sr) {
        // smart_recording_action reads the camera number from "name_N".
        Element source("identity", "quiet_0");
        sr->attach("start-sr", source);  // attaching runs the owner's set-up
        emit_through(source, "start-sr");
    }
}

// --- custom factories -------------------------------------------------------
class Quiet final : public BufferProbe::IBatchMetadataObserver {
  public:
    probeReturn handleData(BufferProbe &, const BatchMetadata &) override
    {
        return probeReturn::Probe_Ok;
    }
};
class ProbeFactory final : public CustomFactory {
  public:
    explicit ProbeFactory(int *created) : CustomFactory("edges_probe", 77), created_(created)
    {
    }
    CustomObject *createObject(const std::string &name) override
    {
        ++*created_;
        return new BufferProbe(name, "edges_probe", new Quiet);
    }

  private:
    int *created_;
};
class Loader final : public CommonFactory {
  public:
    static bool load(const std::string &name)
    {
        return _load(name);
    }
};

void custom_factories()
{
    CommonFactory &common = CommonFactory::getInstance();
    int created = 0;
    auto *factory = new ProbeFactory(&created);
    CHECK(factory->getObjectType() == 77);
    CHECK(!Loader::load("edges_probe"));
    CHECK(common.addCustomFactory(factory, "edges_probe"));
    CHECK(common.getCustomFactory("edges_probe") == factory);
    CHECK(Loader::load("edges_probe"));
    CHECK(!common.addCustomFactory(new ProbeFactory(&created), "edges_probe"));
    CHECK(common.getCustomFactory("edges_probe") == factory);  // the first one stays
    CHECK(!common.addCustomFactory(nullptr, "nothing"));
    CHECK(!common.addCustomFactory(new ProbeFactory(&created), nullptr));
    CHECK(!common.addCustomFactory(new ProbeFactory(&created), ""));
    CHECK(common.getCustomFactory("absent") == nullptr);
    CHECK(common.getCustomFactory(nullptr) == nullptr);

    auto object = common.createObject("edges_probe", "made");
    CHECK(created == 1 && object && object->getName() == "made");
    CHECK(dynamic_cast<BufferProbe *>(object.get()) != nullptr);
    Element element("identity", "user");
    element.addProbe("edges_probe", "attached");
    CHECK(created == 2 && element.getProbe("attached") != nullptr);
}

// A probe made for an unloaded module key observes batches and keeps them.
void factory_probe_sees_batches()
{
    Pipeline pipeline("noop-probe");
    pipeline.add("videotestsrc", "src", "num-buffers", 3)
        .add("identity", "mux")
        .add("fakesink", "sink");
    pipeline.link("src", "mux").link("mux", "sink");
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(pipeline["mux"].getGObject()), "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, attach_batch, nullptr, nullptr);
    gst_object_unref(pad);
    pipeline.attach("sink", "measure_fps_probe", "fps", "sink");
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    CHECK(delivered.buffers == 3);
}

// Pipeline::attach with properties sets them on whichever object it created.
void attach_sets_properties()
{
    Pipeline pipeline("properties");
    pipeline.add("appsrc", "appsrc").add("appsink", "appsink").add("identity", "id");
    const std::string location = "/no/frames.raw";
    const int width = 16;
    const char *format = "I420";
    pipeline.attach("id", "measure_fps_probe", "p1", "src", "proto-lib", "x");
    pipeline.attach("appsink", "sample_video_receiver", "r1", "new-sample", "interval", 2);
    pipeline.attach("id", "measure_fps_probe", "p1i", "src", "interval", 2);
    pipeline.attach("id", "measure_fps_probe", "p2", "src", "location", location, "frame-width",
                    width, "frame-height", 16, "format", "I420", "use-gpu-memory", false);
    pipeline.attach("id", "measure_fps_probe", "p3", "src", "location", location, "frame-width",
                    width, "frame-height", 16, "format", format, "use-gpu-memory", false);
    pipeline.attach("id", "measure_fps_probe", "p4", "src", "location", location, "frame-width", 16,
                    "frame-height", 16, "format", "RGBA", "use-gpu-memory", true,
                    "use-external-memory", true);
    std::string text;
    int number = 0;
    pipeline["id"].getProbe("p1")->getProperty("proto-lib", text);
    CHECK(text == "x");
    pipeline["appsink"].getSignalHandler("r1")->getProperty("interval", number);
    CHECK(number == 2);
    pipeline["id"].getProbe("p2")->getProperty("location", text);
    CHECK(text == location);
    pipeline["id"].getProbe("p3")->getProperty("format", text);
    CHECK(text == "I420");
    CHECK(pipeline["id"].getSignalHandler("p1") == nullptr);  // a probe is not a handler
}

// --- linking to dynamic pads ------------------------------------------------
void dynamic_pad_links_once()
{
    Pipeline pipeline("dynamic");
    GstElement *bin = gst_bin_new("dyn");
    pipeline.add(Element(Object().take(GST_OBJECT(bin))));
    pipeline.add("fakesink", "sink");
    pipeline.link("dyn", "sink");  // no src pad yet: links when one appears
    GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(pipeline["sink"].getGObject()), "sink");

    // A pad that arrives already linked is left alone.
    GstPad *linked = gst_pad_new("linked", GST_PAD_SRC);
    GstPad *peer = gst_pad_new("peer", GST_PAD_SINK);
    CHECK(gst_pad_link(linked, peer) == GST_PAD_LINK_OK);
    gst_element_add_pad(bin, linked);
    CHECK(gst_pad_get_peer(sink) == nullptr);

    GstPad *first = gst_pad_new("first", GST_PAD_SRC);
    gst_element_add_pad(bin, first);
    CHECK(gst_pad_is_linked(first) && gst_pad_is_linked(sink));
    GstPad *second = gst_pad_new("second", GST_PAD_SRC);
    gst_element_add_pad(bin, second);
    CHECK(!gst_pad_is_linked(second));  // the sink already has its peer
    gst_object_unref(sink);
    gst_pad_unlink(linked, peer);
    gst_object_unref(peer);
}

// --- sample_video_feeder / sample_video_receiver ---------------------------
bool device_memory_available()
{
    NvBufSurfaceCreateParams params{};
    params.width = 16;
    params.height = 16;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surface = nullptr;
    if (NvBufSurfaceCreate(&surface, 1, &params) != 0)
        return false;
    NvBufSurfaceDestroy(surface);
    return true;
}

int feed(const std::string &location, int width, const char *format, bool device)
{
    Pipeline pipeline("feeder");
    const std::string caps = std::string("video/x-raw,format=") + format +
                             ",width=" + std::to_string(width) + ",height=16,framerate=30/1";
    pipeline.add("appsrc", "appsrc", "caps", caps, "format", 3)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("appsrc", "sink");
    pipeline.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data", "location",
                    location, "frame-width", width, "frame-height", 16, "format", format,
                    "use-gpu-memory", device);
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    return delivered.buffers;
}

void write_frames(const std::string &path, size_t frame_bytes, int frames)
{
    std::ofstream out(path, std::ios::binary);
    const std::string frame(frame_bytes, '\x40');
    for (int i = 0; i < frames; ++i)
        out << frame;
}

void feeder_device_memory(const std::string &directory)
{
    // sample_video_feeder: use-gpu-memory writes each frame into a device
    // VideoBuffer with cudaMemcpy; without a device there is no such buffer
    // and the stream ends without frames.
    const int expect = device_memory_available() ? 3 : 0;
    const std::string i420 = directory + "/i420.raw";
    write_frames(i420, 16 * 16 * 3 / 2, 3);
    CHECK(feed(i420, 16, "I420", true) == expect);
    const std::string rgba = directory + "/rgba.raw";
    write_frames(rgba, 16 * 16 * 4, 3);
    CHECK(feed(rgba, 16, "RGBA", true) == expect);
    // NV12 with an odd width: the frame the feeder reads (width*height*3/2)
    // is not the size of the device frame, so it writes nothing.
    const std::string nv12 = directory + "/nv12.raw";
    write_frames(nv12, 15 * 16 * 3 / 2, 3);
    CHECK(feed(nv12, 15, "NV12", true) == 0);
    std::remove(i420.c_str());
    std::remove(rgba.c_str());
    std::remove(nv12.c_str());
}

void handlers_outside_a_running_pipeline(const std::string &directory)
{
    // need-data after appsrc ended: the refused buffer ends feeding.
    const std::string path = directory + "/stopped.raw";
    write_frames(path, 16 * 16 * 3 / 2, 2);
    Pipeline pipeline("stopped");
    pipeline.add("appsrc", "appsrc", "caps", "video/x-raw,format=I420,width=16,height=16");
    pipeline.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data", "location",
                    path, "frame-width", 16, "frame-height", 16, "format", "I420", "use-gpu-memory",
                    false);
    GstElement *appsrc = GST_ELEMENT(pipeline["appsrc"].getGObject());
    GstFlowReturn ended = GST_FLOW_ERROR;
    g_signal_emit_by_name(appsrc, "end-of-stream", &ended);
    CHECK(ended == GST_FLOW_OK);
    g_signal_emit_by_name(appsrc, "need-data", 4096U);
    g_signal_emit_by_name(appsrc, "need-data", 4096U);
    CHECK(gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc)) == 0);
    std::remove(path.c_str());

    // new-sample with no sample to pull: the appsink is not running.
    Element sink("appsink", "receiver");
    sink.connectSignal("sample_video_receiver", "receiver", "new-sample");
    GstFlowReturn result = GST_FLOW_OK;
    g_signal_emit_by_name(sink.getGObject(), "new-sample", &result);
    CHECK(result == GST_FLOW_FLUSHING);
}

// --- smart record with a recorder stand-in ----------------------------------
struct RecorderElement {
    GstElement parent;
};
struct RecorderElementClass {
    GstElementClass parent_class;
};
std::atomic<int> g_stopped{0};
G_DEFINE_TYPE(RecorderElement, recorder_element, GST_TYPE_ELEMENT)
void recorder_element_init(RecorderElement *)
{
}
void start_sr(GstElement *self, guint *session, guint, guint duration, gpointer user)
{
    *session = 9;
    NvDsSRRecordingInfo info{};
    info.sessionId = 9;
    info.filename = const_cast<gchar *>("clip.mp4");
    info.dirpath = const_cast<gchar *>("/rec");
    info.duration = duration * 1000;
    g_signal_emit_by_name(self, "sr-done", &info, user);
}
void stop_sr(GstElement *, guint session)
{
    if (session == 9)
        ++g_stopped;
}
void recorder_set_prop(GObject *, guint, const GValue *, GParamSpec *)
{
}
void recorder_get_prop(GObject *, guint, GValue *v, GParamSpec *)
{
    g_value_set_string(v, "");
}
void recorder_element_class_init(RecorderElementClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->set_property = recorder_set_prop;
    oc->get_property = recorder_get_prop;
    g_object_class_install_property(oc, 1,
                                    g_param_spec_string("config-file-path", "config-file-path",
                                                        "config path", "",
                                                        GParamFlags(G_PARAM_READWRITE)));
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "Recorder stand-in", "Source",
                                          "nvurisrcbin smart-record signals", "mainstream");
    g_signal_new("start-sr", G_TYPE_FROM_CLASS(klass),
                 GSignalFlags(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION), 0, nullptr, nullptr, nullptr,
                 G_TYPE_NONE, 4, G_TYPE_POINTER, G_TYPE_UINT, G_TYPE_UINT, G_TYPE_POINTER);
    g_signal_new("stop-sr", G_TYPE_FROM_CLASS(klass),
                 GSignalFlags(G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION), 0, nullptr, nullptr, nullptr,
                 G_TYPE_NONE, 1, G_TYPE_UINT);
    g_signal_new("sr-done", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, nullptr, nullptr,
                 nullptr, G_TYPE_NONE, 2, G_TYPE_POINTER, G_TYPE_POINTER);
}

void smart_record_signals()
{
    gst_element_register(nullptr, "edgesrecorder", GST_RANK_NONE, recorder_element_get_type());
    GstElement *raw = gst_element_factory_make("edgesrecorder", "rec");
    g_signal_connect(raw, "start-sr", G_CALLBACK(start_sr), nullptr);
    g_signal_connect(raw, "stop-sr", G_CALLBACK(stop_sr), nullptr);
    auto token = std::make_shared<int>(0);
    {
        Pipeline pipeline("recording");
        pipeline.add(Element(Object().take(GST_OBJECT(raw))));
        unsigned int done = 0;
        std::string file;
        const uint32_t session =
            pipeline.startRecording("rec", 0, 2, [&, token](const RecordingInfo &info) {
                done = info.getSessionId();
                file = info.getFileName();
            });
        CHECK(session == 9 && done == 9 && file == "clip.mp4");
        CHECK(pipeline.stopRecording("rec") && g_stopped == 1);
        CHECK(pipeline.stopRecording(9U) && g_stopped == 2);
        // The default callback reports the recording.
        CHECK(pipeline.startRecording("rec", 0, 1) == 9);
    }
    CHECK(token.use_count() == 1);  // the pipeline releases the recording callback
}

// --- object values, YAML and properties -------------------------------------
void values_and_properties()
{
    CHECK(static_cast<char>(Object::Value("65")) == 65);
    CHECK(static_cast<unsigned char>(Object::Value("200")) == 200);
    CHECK(static_cast<long>(Object::Value("-7")) == -7);
    CHECK(static_cast<unsigned long>(Object::Value("7")) == 7UL);
    CHECK(static_cast<bool>(Object::Value("yes")) && !static_cast<bool>(Object::Value("no")));
    CHECK(std::string(static_cast<const char *>(Object::Value(5))).empty());
    CHECK(static_cast<std::string>(Object::Value(1.5)).empty());  // only text, bool and integers

    Element identity("identity", "props");
    identity.set("silent", Object::Value(false));
    bool silent = true;
    identity.getProperty("silent", silent);
    CHECK(!silent);
}

// --- metadata wrappers on incomplete NvDs structures ------------------------
class ForeignIterator final : public AbstractIterator<FrameMetadata> {
  public:
    explicit ForeignIterator(const FrameMetadata &frame) : AbstractIterator<FrameMetadata>(frame)
    {
    }
    AbstractIterator<FrameMetadata> &next() override
    {
        return *this;
    }
    bool done() override
    {
        return true;
    }

  protected:
    bool equals(const AbstractIterator<FrameMetadata> &) const override
    {
        return false;
    }
};

void metadata_edges()
{
    // Event payloads may already be gone when the user meta is copied or released.
    NvDsUserMeta user{};
    EventMessageUserMetadata event(&user);
    NvDsObjectMeta raw_object{};
    NvDsFrameMeta raw_frame{};
    event.generate(ObjectMetadata(&raw_object), FrameMetadata(&raw_frame), "s", "u", {});
    CHECK(user.user_meta_data != nullptr);
    user.base_meta.release_func(&user, nullptr);
    user.user_meta_data = nullptr;
    CHECK(user.base_meta.copy_func(&user, nullptr) == nullptr);
    user.base_meta.release_func(&user, nullptr);

    // Iterators over the same list position compare equal.
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    for (int i = 0; i < 2; ++i)
        nvds_add_frame_meta_to_batch(batch, nvds_acquire_frame_meta_from_pool(batch));
    BatchMetadata metadata(batch);
    FrameMetadata::Iterator a, b;
    metadata.initiateIterator(a);
    metadata.initiateIterator(b);
    CHECK(*a == *b && !(*a != *b));
    b->next();
    CHECK(*a != *b);
    NvDsFrameMeta *first = static_cast<NvDsFrameMeta *>(batch->frame_meta_list->data);
    for (int i = 0; i < 2; ++i)
        nvds_add_obj_meta_to_frame(first, nvds_acquire_obj_meta_from_pool(batch), nullptr);
    ObjectMetadata::Iterator o1, o2;
    FrameMetadata(first).initiateIterator(o1);
    FrameMetadata(first).initiateIterator(o2);
    CHECK(*o1 == *o2);
    o2->next();
    CHECK(*o1 != *o2);
    ForeignIterator foreign(a->get());
    CHECK(!(*a == foreign));  // iterators over different sources never match
    nvds_destroy_batch_meta(batch);

    // A classifier label list may hold an empty slot.
    NvDsClassifierMeta classifier{};
    NvDsLabelInfo label{};
    std::strcpy(label.result_label, "car");
    classifier.label_info_list = g_list_append(nullptr, nullptr);
    classifier.label_info_list = g_list_append(classifier.label_info_list, &label);
    classifier.num_labels = 2;
    ClassifierMetadata wrapped(&classifier);
    CHECK(wrapped.getLabel(0).empty());
    CHECK(wrapped.getLabel(1) == "car");
    g_list_free(classifier.label_info_list);

    // Preprocess user meta is only read from NVDS_PREPROCESS_BATCH_META.
    NvDsUserMeta other{};
    other.base_meta.meta_type = NVDS_USER_META;
    GstNvDsPreProcessBatchMeta preprocess;
    other.user_meta_data = &preprocess;
    CHECK(PreprocessBatchUserMetadata(UserMetadata(&other)).getRois().empty());
}

// --- allocation failure while building strings ------------------------------
void allocation_failures(const std::string &directory)
{
    const std::string path = directory + "/sources.yaml";
    std::ofstream(path) << "source-list:\n"
                           "- uri: file:///one-long-enough-uri-for-the-heap.mp4\n"
                           "  sensor-id: sensor-one-long-enough-for-the-heap\n"
                           "  sensor-name: name-one-long-enough-for-the-heap\n"
                           "- uri: file:///two-long-enough-uri-for-the-heap.mp4\n"
                           "  sensor-id: sensor-two-long-enough-for-the-heap\n"
                           "  sensor-name: name-two-long-enough-for-the-heap\n";
    SourceConfig config(path);
    const auto fails = [](const auto &fn) {
        g_fail_new = 1;
        bool threw = false;
        try {
            fn();
        }
        catch (const std::bad_alloc &) {
            threw = true;
        }
        g_fail_new = 0;
        return threw;
    };
    CHECK(fails([&] { return config.listSensorIds(); }));
    CHECK(fails([&] { return config.listSensorNames(); }));
    CHECK(fails([&] { return config.listUris(); }));
    CHECK(config.listUris().find(";file:///two") != std::string::npos);

    Element identity("identity", "alloc");
    CHECK(fails([&] { return identity.listSignals(false); }));
    GstNvDsPreProcessBatchMeta preprocess;
    preprocess.roi_vector.resize(2);
    PreprocessBatchUserMetadata rois(&preprocess);
    CHECK(rois.getRois().size() == 2);
    CHECK(fails([&] { return rois.getRois(); }));
    std::remove(path.c_str());
}

// --- heap deletion of polymorphic classes, VideoBuffer/Tensor/feeder faults -
void polymorphic_destructors_and_faults(const std::string &directory)
{
    // Deleting destructors of concrete polymorphic classes across the public API.
    delete new Metadata(nullptr);
    delete new ObjectMetadata(nullptr);
    delete new FrameMetadata(nullptr);
    delete new BatchMetadata(nullptr);
    delete new UserMetadata(nullptr);
    delete new EventMessageUserMetadata(nullptr);
    delete new ClassifierMetadata(nullptr);
    delete new RoiMetadata(nullptr);
    delete new DisplayMetadata(nullptr);
    delete new PreprocessBatchUserMetadata(nullptr);
    delete new ObjectVisibilityUserMetadata(nullptr);
    delete new ObjectImageFootLocationUserMetadata(nullptr);
    delete new TrackerPastFrameUserMetadata(nullptr);
    delete new UserMetadataTemplate<int, 1>(nullptr);
    delete new Object();
    delete new Object::Value(1);
    delete new Element("identity", "heap-el");
    delete new Buffer();
    delete new RecordingInfo(nullptr);
    delete new Pipeline("heap-pipe");
    delete new Cloud2DeviceReceiver();
    delete new Cloud2DeviceReceiver::IHandler();
    delete new BufferProbe::IHandler();
    delete new BufferProbe::IMetadataHandler();
    delete new BufferProbe::IBufferHandler();
    delete new Tensor::Context();

    // Object::set config-file-path override via MAINSTREAM_SM_INFER_CONFIG.
    {
        Element rec("edgesrecorder", "cfg-override");
        setenv("MAINSTREAM_SM_INFER_CONFIG", "/tmp/override.txt", 1);
        rec.set("config-file-path", "/opt/nvidia/deepstream/fake.txt");
        unsetenv("MAINSTREAM_SM_INFER_CONFIG");
    }

    // BatchMetadataObserver returning Probe_Drop drops buffers in on_batch<batch_observer>.
    {
        class DropObserver final : public BufferProbe::IBatchMetadataObserver {
          public:
            probeReturn handleData(BufferProbe &, const BatchMetadata &) override
            {
                return probeReturn::Probe_Drop;
            }
        };
        Pipeline p("drop-obs");
        p.add("videotestsrc", "src", "num-buffers", 2)
            .add("identity", "mux")
            .add("fakesink", "sink");
        p.link("src", "mux", "sink");
        GstPad *src_pad = gst_element_get_static_pad(GST_ELEMENT(p["mux"].getGObject()), "src");
        gst_pad_add_probe(
            src_pad, GST_PAD_PROBE_TYPE_BUFFER,
            [](GstPad *, GstPadProbeInfo *info, gpointer) {
                GstBuffer *b = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
                GST_PAD_PROBE_INFO_DATA(info) = b;
                NvDsBatchMeta *batch = nvds_create_batch_meta(1);
                gst_buffer_add_nvds_meta(
                    b, batch, nullptr, [](gpointer d, gpointer) -> gpointer { return d; },
                    [](gpointer d, gpointer) {
                        nvds_destroy_batch_meta(static_cast<NvDsBatchMeta *>(d));
                    })
                    ->meta_type = NVDS_BATCH_GST_META;
                return GST_PAD_PROBE_OK;
            },
            nullptr, nullptr);
        gst_object_unref(src_pad);
        p["mux"].addProbe(new BufferProbe("drop-p", new DropObserver()), "src");
        Counter delivered;
        count_on(p["sink"], "sink", delivered);
        p.start().wait();
        CHECK(delivered.buffers.load() == 0);
    }

    // VideoBuffer wrapping a non-NVMM byte buffer: write() and clone() delegate to Buffer.
    {
        GstBuffer *raw = gst_buffer_new_allocate(nullptr, 16, nullptr);
        VideoBuffer vb{Buffer(raw)};
        gst_buffer_unref(raw);
        CHECK(vb.write([](void *data, size_t len) {
            std::memset(data, 0x5A, len);
            return len;
        }) == 16);
        VideoBuffer cloned = vb.clone();
        CHECK(cloned.size() == 16);
    }

    // Tensor::to(GPU, invalid_device_id) fails cleanly and returns nullptr.
    {
        uint8_t px[12] = {};
        const int64_t shape[] = {2, 2, 3};
        Tensor t(3, Tensor::UNSIGNED, 8, shape, nullptr, px, "HWC", 0, Tensor::CPU, nullptr);
        CHECK(t.toGPU(9999) == nullptr);
    }

    // VideoBuffer external-memory constructor when NvBufSurfaceCopy fails.
    if (device_memory_available()) {
        void *dev = nullptr;
        if (cudaMalloc(&dev, 16 * 16 * 4) == 0 && dev) {
            g_fail_surface_copy = 1;
            VideoBuffer failed(16, 16, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE, dev, 0);
            g_fail_surface_copy = 0;
            CHECK(!failed);
        }
    }

    // sample_video_feeder with use-gpu-memory + use-external-memory: cudaMalloc and
    // cudaMemcpy failures end feeding cleanly without crashing.
    {
        const std::string raw_path = directory + "/ext_fault.raw";
        write_frames(raw_path, 16 * 16 * 4, 2);
        auto feed_ext = [&](std::atomic<int> &fault) {
            Pipeline p("feeder-ext");
            p.add("appsrc", "appsrc", "caps", "video/x-raw,format=RGBA,width=16,height=16",
                  "format", 3)
                .add("fakesink", "sink", "sync", false);
            p.link("appsrc", "sink");
            p.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data", "location",
                     raw_path, "frame-width", 16, "frame-height", 16, "format", "RGBA",
                     "use-gpu-memory", true, "use-external-memory", true);
            Counter delivered;
            count_on(p["sink"], "sink", delivered);
            fault = 1;
            p.start().wait();
            fault = 0;
            return delivered.buffers.load();
        };
        CHECK(feed_ext(g_fail_cuda_malloc) == 0);
        if (device_memory_available())
            CHECK(feed_ext(g_fail_cuda_memcpy) == 0);
        std::remove(raw_path.c_str());
    }
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    std::signal(SIGALRM, [](int) {
        std::fprintf(stderr, "watchdog: a contract section did not return\n");
        std::_Exit(3);
    });
    alarm(120);
    char directory[] = "/tmp/sm-edges-XXXXXX";
    if (!mkdtemp(directory))
        return 2;
    section("wait_returns_after_stop", [] { wait_returns_after_stop(); });
    section("pipeline_subclass_and_released_object",
            [] { pipeline_subclass_and_released_object(); });
    section("object_signals", [] { object_signals(); });
    section("signal_emitter_actions", [] { signal_emitter_actions(); });
    section("custom_factories", [] { custom_factories(); });
    section("factory_probe_sees_batches", [] { factory_probe_sees_batches(); });
    section("attach_sets_properties", [] { attach_sets_properties(); });
    section("dynamic_pad_links_once", [] { dynamic_pad_links_once(); });
    section("feeder_device_memory", [&] { feeder_device_memory(directory); });
    section("handlers_outside_a_running_pipeline",
            [&] { handlers_outside_a_running_pipeline(directory); });
    section("smart_record_signals", [] { smart_record_signals(); });
    section("values_and_properties", [] { values_and_properties(); });
    section("metadata_edges", [] { metadata_edges(); });
    section("allocation_failures", [&] { allocation_failures(directory); });
    section("polymorphic_destructors_and_faults",
            [&] { polymorphic_destructors_and_faults(directory); });
    rmdir(directory);
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
