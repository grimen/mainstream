// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for Pipeline, Element linking, BufferProbe and pipeline
// messages (pipeline.hpp, element.hpp, buffer_probe.hpp) on CPU-only
// GStreamer pipelines. A pad probe stands in for nvstreammux and attaches
// NvDsBatchMeta through the public gstnvdsmeta.h/nvdsmeta.h API.
#include <atomic>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <gst/gst.h>
#include "gst-nvdscommonconfig.h"
#include "gst-nvdscustommessage.h"
#include "gst-nvdssr.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "common_factory.hpp"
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

constexpr int kBuffers = 5;
constexpr unsigned int kObjects = 3;

// --- helpers built on plain GStreamer, outside the API under test ---------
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

struct Muxer {
    unsigned int frame = 0;
    bool post_source_messages = false;
};
GstPadProbeReturn attach_batch(GstPad *pad, GstPadProbeInfo *info, gpointer raw)
{
    auto *muxer = static_cast<Muxer *>(raw);
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->frame_num = static_cast<int>(muxer->frame++);
    frame->source_id = 0;
    nvds_add_frame_meta_to_batch(batch, frame);
    for (unsigned int i = 0; i < kObjects; ++i) {
        NvDsObjectMeta *object = nvds_acquire_obj_meta_from_pool(batch);
        object->class_id = i;
        nvds_add_obj_meta_to_frame(frame, object, nullptr);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    if (muxer->post_source_messages && frame->frame_num == 0) {
        GstObject *parent = gst_pad_get_parent(pad);
        NvDsSensorInfo added{7, "file:///cam7.mp4", "cam-7", "Camera 7"};
        gst_element_post_message(GST_ELEMENT(parent), gst_nvmessage_new_stream_add(parent, &added));
        NvDsSensorInfo removed{7, "file:///cam7.mp4", "cam-7", "Camera 7"};
        gst_element_post_message(GST_ELEMENT(parent),
                                 gst_nvmessage_new_stream_remove(parent, &removed));
        gst_object_unref(parent);
    }
    return GST_PAD_PROBE_OK;
}
void mux_on(Element &element, Muxer &muxer)
{
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, attach_batch, &muxer, nullptr);
    gst_object_unref(pad);
}

// --- probe implementations, as an application would write them ------------
class CountingObserver final : public BufferProbe::IBatchMetadataObserver {
  public:
    CountingObserver(int *batches, int *objects, unsigned int *class_sum)
        : batches_(batches), objects_(objects), class_sum_(class_sum)
    {
    }
    probeReturn handleData(BufferProbe &, const BatchMetadata &data) override
    {
        ++*batches_;
        data.iterate([&](const FrameMetadata &frame) {
            frame.iterate([&](const ObjectMetadata &object) {
                ++*objects_;
                *class_sum_ += object.classId();
            });
        });
        return probeReturn::Probe_Ok;
    }

  private:
    int *batches_;
    int *objects_;
    unsigned int *class_sum_;
};

class Relabel final : public BufferProbe::IBatchMetadataOperator {
  public:
    probeReturn handleData(BufferProbe &, BatchMetadata &data) override
    {
        data.iterate([](const FrameMetadata &frame) {
            frame.iterate(
                [](const ObjectMetadata &object) { ObjectMetadata(object).setClassId(10); });
        });
        return probeReturn::Probe_Ok;
    }
};

class Dropper final : public BufferProbe::IBatchMetadataOperator {
  public:
    probeReturn handleData(BufferProbe &, BatchMetadata &) override
    {
        return probeReturn::Probe_Drop;
    }
};

void ignore_handoff(GstElement *, GstBuffer *, gpointer)
{
}
const SignalHandler::Callback kHandoffCallbacks[] = {{"handoff", (void *)ignore_handoff},
                                                     {"", nullptr}};
class Provider final : public SignalHandler::IActionProvider {
  public:
    const SignalHandler::Callback *getCallbacks() override
    {
        return kHandoffCallbacks;
    }
};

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

// --- contracts --------------------------------------------------------------
void probes_see_every_batch()
{
    Pipeline pipeline("probe-pipeline");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("identity", "mux")
        .add("identity", "edit")
        .add("identity", "read")
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "mux", "edit", "read", "sink");
    Muxer muxer;
    mux_on(pipeline["mux"], muxer);

    int batches = 0, objects = 0;
    unsigned int class_sum = 0;
    pipeline.attach("edit", new BufferProbe("relabel", new Relabel));
    pipeline.attach("read",
                    new BufferProbe("count", new CountingObserver(&batches, &objects, &class_sum)),
                    "src");
    BufferProbe *probe = pipeline["read"].getProbe("count");
    CHECK(probe != nullptr);
    if (probe) {
        CHECK(probe->getTarget() == &pipeline["read"]);
        CHECK(probe->getPad().getName() == "src");
        BufferProbe::IBatchMetadataObserver *observer = nullptr;
        BufferProbe::IBatchMetadataOperator *op = nullptr;
        CHECK(probe->query(observer) && !probe->query(op));
    }
    CHECK(pipeline["read"].getProbe("relabel") == nullptr);
    CHECK(pipeline["read"].getSignalHandler("count") == nullptr);

    pipeline.start().wait();
    CHECK(batches == kBuffers);
    CHECK(objects == kBuffers * static_cast<int>(kObjects));
    // The operator upstream rewrote every object's class before the observer saw it.
    CHECK(class_sum == 10U * kBuffers * kObjects);
}

void dropping_probe_discards_buffers()
{
    Pipeline pipeline("drop-pipeline");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("identity", "mux")
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "mux", "sink");
    Muxer muxer;
    mux_on(pipeline["mux"], muxer);
    pipeline["mux"].addProbe(new BufferProbe("drop", new Dropper), "src");
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    CHECK(delivered.buffers == 0);
}

void buffers_without_batch_metadata_bypass_probes()
{
    Pipeline pipeline("plain-pipeline");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "sink");
    int batches = 0, objects = 0;
    unsigned int class_sum = 0;
    pipeline["src"].addProbe(
        new BufferProbe("count", new CountingObserver(&batches, &objects, &class_sum)));
    pipeline["src"].addProbe(new BufferProbe("drop", new Dropper));
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    CHECK(batches == 0);
    CHECK(delivered.buffers == kBuffers);
}

void listener_receives_pipeline_messages()
{
    Pipeline pipeline("message-pipeline");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("identity", "mux")
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "mux", "sink");
    Muxer muxer;
    muxer.post_source_messages = true;
    mux_on(pipeline["mux"], muxer);

    int eos = 0, playing = 0, added = 0, removed = 0;
    pipeline.start([&](Pipeline &, const Pipeline::Message &message) {
        if (dynamic_cast<const Pipeline::EOSMessage *>(&message))
            ++eos;
        if (auto *state = dynamic_cast<const Pipeline::StateTransitionMessage *>(&message)) {
            Pipeline::State before = Pipeline::INVALID, after = Pipeline::INVALID;
            state->getState(before, after);
            if (state->getName() == "message-pipeline" && after == Pipeline::PLAYING &&
                before == Pipeline::PAUSED)
                ++playing;
        }
        if (auto *source = dynamic_cast<const Pipeline::DynamicSourceMessage *>(&message)) {
            CHECK(source->getSourceId() == 7);
            CHECK(source->getSensorId() == "cam-7");
            CHECK(source->getSensorName() == "Camera 7");
            CHECK(source->getUri() == "file:///cam7.mp4");
            ++(source->isSourceAdded() ? added : removed);
        }
    });
    pipeline.wait();
    CHECK(eos == 1);
    CHECK(playing == 1);
    CHECK(added == 1 && removed == 1);

    Pipeline::DynamicSourceMessage manual(3, false);
    CHECK(manual.getSourceId() == 3 && !manual.isSourceAdded());
    CHECK(manual.getSensorId().empty() && manual.getUri().empty());
    Pipeline::DynamicSourceMessage other(4, true);
    CHECK(other.type() == manual.type());
}

void prepare_then_activate()
{
    Pipeline pipeline("prepared-pipeline");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "sink");
    int eos = 0;
    CHECK(pipeline.prepare() == 0);
    CHECK(pipeline.prepare([&](Pipeline &, const Pipeline::Message &) {}) == 0);
    CHECK(pipeline.prepare([&](Pipeline &, const Pipeline::Message &message) {
        if (dynamic_cast<const Pipeline::EOSMessage *>(&message))
            ++eos;
    }) == 0);
    pipeline.activate().wait();
    CHECK(eos == 1);
}

void runtime_errors_surface_from_wait()
{
    // A source whose output is not linked fails while streaming.
    Pipeline unlinked("unlinked-pipeline");
    unlinked.add("videotestsrc", "src", "num-buffers", kBuffers).add("identity", "dangling");
    unlinked.link("src", "dangling");
    int messages = 0;
    unlinked.start([&](Pipeline &, const Pipeline::Message &) { ++messages; });
    CHECK(throws([&] { unlinked.wait(); }));
    CHECK(!unlinked.isRunning());
    CHECK(messages > 0);

    // A pipeline that cannot reach PLAYING fails to start.
    Pipeline missing("missing-file");
    missing.add("filesrc", "src", "location", "/nonexistent/mainstream/input.raw")
        .add("fakesink", "sink");
    missing.link("src", "sink");
    CHECK(throws([&] { missing.start(); }));
}

void state_control()
{
    Pipeline pipeline("live-pipeline");
    pipeline.add("videotestsrc", "src", "is-live", true).add("fakesink", "sink");
    pipeline.link("src", "sink");
    auto *raw = GST_ELEMENT(pipeline.getGObject());
    CHECK(!pipeline.isRunning());
    pipeline.start();
    gst_element_get_state(raw, nullptr, nullptr, 5 * GST_SECOND);
    CHECK(pipeline.isRunning());
    pipeline.pause();
    gst_element_get_state(raw, nullptr, nullptr, 5 * GST_SECOND);
    CHECK(!pipeline.isRunning());
    pipeline.resume();
    gst_element_get_state(raw, nullptr, nullptr, 5 * GST_SECOND);
    CHECK(pipeline.isRunning());
    pipeline.seek(0);
    pipeline.stop();
    CHECK(!pipeline.isRunning());

    // Elements change state individually; a failed transition is reported.
    Element sink("fakesink", "solo");
    CHECK(sink.setState(Element::READY));
    CHECK(sink.setState(Element::PAUSED));
    CHECK(sink.setState(Element::PLAYING));
    CHECK(sink.setState(Element::EMPTY));
    Element file("filesrc", "nofile");
    file.set("location", "/nonexistent/mainstream/input.raw");
    CHECK(!file.setState(Element::PAUSED));
    file.setState(Element::EMPTY);
}

void keyboard_listener()
{
    Pipeline pipeline("keys");
    pipeline.handleKey('q');  // no listener installed: ignored
    int seen = 0;
    pipeline.install([&](Pipeline &, int key) { seen = key; });
    pipeline.handleKey('q');
    CHECK(seen == 'q');
}

void link_topologies()
{
    // Tee fans out through request pads; both branches see every buffer.
    {
        Pipeline pipeline("tee-pipeline");
        pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
            .add("tee", "tee")
            .add("queue", "q1")
            .add("queue", "q2")
            .add("fakesink", "s1", "sync", false)
            .add("fakesink", "s2", "sync", false);
        pipeline.link("src", "tee", "q1", "s1");
        pipeline.link("tee", "q2", "s2");
        Counter a, b;
        count_on(pipeline["s1"], "sink", a);
        count_on(pipeline["s2"], "sink", b);
        pipeline.start().wait();
        CHECK(a.buffers == kBuffers && b.buffers == kBuffers);
    }
    // Funnel fans in through request sink pads, implicit or named by template.
    {
        Pipeline pipeline("funnel-pipeline");
        pipeline.add("videotestsrc", "a", "num-buffers", kBuffers)
            .add("videotestsrc", "b", "num-buffers", kBuffers)
            .add("funnel", "funnel")
            .add("fakesink", "sink", "sync", false);
        pipeline.link("a", "funnel");
        pipeline.link({"b", "funnel"}, {"src", "sink_%u"});
        pipeline.link({"funnel", "sink"}, {"src", "sink"});
        Counter delivered;
        count_on(pipeline["sink"], "sink", delivered);
        pipeline.start().wait();
        CHECK(delivered.buffers == 2 * kBuffers);
    }
    // Elements with dynamic output pads link once the pad appears.
    {
        Pipeline pipeline("dynamic-pipeline");
        pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
            .add("decodebin", "decode")
            .add("fakesink", "sink", "sync", false);
        pipeline.link("src", "decode", "sink");
        Counter delivered;
        count_on(pipeline["sink"], "sink", delivered);
        pipeline.start().wait();
        CHECK(delivered.buffers == kBuffers);
    }
    // Impossible links are errors.
    {
        Pipeline pipeline("bad-links");
        pipeline.add("videotestsrc", "v1")
            .add("videotestsrc", "v2")
            .add("audiotestsrc", "audio")
            .add("videoconvert", "convert")
            .add("decodebin", "decode")
            .add("fakesink", "sink");
        CHECK(throws([&] { pipeline.link("v1", "v2"); }));          // no sink pad
        CHECK(throws([&] { pipeline.link("decode", "v2"); }));      // dynamic src, no sink pad
        CHECK(throws([&] { pipeline.link("audio", "convert"); }));  // incompatible caps
        CHECK(throws([&] { pipeline.link("v1", "nowhere"); }));
        CHECK(throws([&] { pipeline.link({"nowhere", "sink"}, {"", ""}); }));
    }
}

void element_management()
{
    Pipeline pipeline("managed");
    pipeline.add("identity", "id").add(Element("fakesink", "sink"));
    CHECK(pipeline.find("id") != nullptr);
    CHECK(pipeline.find("absent") == nullptr);
    CHECK(throws([&] { pipeline["absent"]; }));
    CHECK(throws([&] { pipeline.add("identity", "id"); }));
    CHECK(throws([&] { pipeline.add("no-such-element-type", "x"); }));
    CHECK(&pipeline["id"].getPipeline() == &pipeline);

    // A bin cannot hold the same element twice, even under another wrapper name.
    Element shared("identity", "shared");
    pipeline.add(shared);
    Pipeline other("other");
    CHECK(throws([&] { other.add(shared); }));

    CHECK(throws([&] { pipeline.attach("absent", new BufferProbe("p", new Dropper)); }));
    CHECK(throws([&] { pipeline.attach("absent", "measure_fps_probe", "fps"); }));

    // Attached objects are owned by the element.
    pipeline.attach("id", new SignalHandler("handler", new Provider), "handoff");
    CHECK(pipeline["id"].getSignalHandler("handler") != nullptr);
    CHECK(pipeline["id"].getProbe("handler") == nullptr);
    bool destroyed = false;
    CHECK(throws(
        [&] { pipeline.attach("id", new SignalEmitter("emitter", new Owner(&destroyed))); }));
    CHECK(destroyed);  // not attachable to an element: refused and released, not leaked

    // Plugin-created probes and handlers are found by name and take properties.
    pipeline.attach("id", "measure_fps_probe", "fps", "src", "interval", 2);
    BufferProbe *fps = pipeline["id"].getProbe("fps");
    CHECK(fps != nullptr);
    if (fps) {
        int interval = 0;
        fps->getProperty("interval", interval);
        CHECK(interval == 2);
    }
    pipeline["id"].addProbe("kitti_dump_probe", "kitti", "src", "kitti-dir", "/tmp");
    CHECK(pipeline["id"].getProbe("kitti") != nullptr);
    pipeline.add("appsink", "appsink");
    pipeline["appsink"].connectSignal("sample_video_receiver", "receiver", "new-sample",
                                      "proto-lib", "libnvds_kafka_proto.so");
    SignalHandler *receiver = pipeline["appsink"].getSignalHandler("receiver");
    CHECK(receiver != nullptr);
    if (receiver) {
        std::string proto;
        receiver->getProperty("proto-lib", proto);
        CHECK(proto == "libnvds_kafka_proto.so");
    }
    pipeline.attach("appsink", "sample_video_receiver", "receiver2", "new-sample", "proto-lib",
                    "x");
    CHECK(pipeline["appsink"].getSignalHandler("receiver2") != nullptr);
    // smart_recording_signal answers sr-done, which a fakesink does not have.
    CHECK(throws([&] {
        pipeline["sink"].connectSignal("smart_recording_signal", "sr", "start-sr/stop-sr");
    }));
    CHECK(throws([&] { pipeline.attach("sink", "smart_recording_signal", "sr2", ""); }));
}

void pads_links_and_factory()
{
    // Pads are input or output; unnamed pads take the conventional names.
    Pad input(true), output(false), named(false, "video");
    CHECK(input.getName() == "sink" && output.getName() == "src" && named.getName() == "video");
    Pad empty;
    CHECK(!empty);
    Object base(named);
    Pad from_object(base);
    CHECK(from_object == named);
    Pad from_moved(std::move(base));
    CHECK(from_moved == named && !base);

    // The common factory is a process-wide singleton that names what it creates.
    CommonFactory &factory = CommonFactory::getInstance();
    CHECK(&factory == &CommonFactory::getInstance());
    auto object = factory.createObject("measure_fps_probe", "fps");
    CHECK(object && object->getName() == "fps");

    // Element::link without hints returns the target for chaining.
    Pipeline pipeline("chain");
    pipeline.add("videotestsrc", "src", "num-buffers", kBuffers)
        .add("identity", "id")
        .add("fakesink", "sink", "sync", false);
    Element &last = pipeline["src"].link(pipeline["id"]).link(pipeline["sink"]);
    CHECK(&last == &pipeline["sink"]);
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    CHECK(delivered.buffers == kBuffers);
}

void smart_record_bookkeeping()
{
    NvDsSRRecordingInfo raw{};
    raw.sessionId = 4;
    raw.filename = const_cast<gchar *>("clip.mp4");
    raw.dirpath = const_cast<gchar *>("/rec");
    raw.duration = 2500;
    raw.containerType = NVDSSR_CONTAINER_MP4;
    raw.width = 640;
    raw.height = 480;
    raw.containsVideo = TRUE;
    raw.containsAudio = TRUE;
    raw.channels = 2;
    raw.samplingRate = 48000;
    RecordingInfo info(&raw);
    CHECK(static_cast<bool>(info));
    CHECK(info.getSessionId() == 4 && info.getFileName() == "clip.mp4");
    CHECK(info.getFileDirectory() == "/rec" && info.getDuration() == 2500);
    CHECK(info.getContainerType() == "MP4");
    CHECK(info.getWidth() == 640 && info.getHeight() == 480);
    CHECK(info.containsVideo() && info.containsAudio());
    CHECK(info.getChannels() == 2 && info.getSamplingRate() == 48000);
    raw.containerType = NVDSSR_CONTAINER_MKV;
    CHECK(info.getContainerType() == "MKV");

    RecordingInfo empty;
    CHECK(!empty);
    CHECK(empty.getSessionId() == 0 && empty.getFileName().empty());
    CHECK(empty.getFileDirectory().empty() && empty.getDuration() == 0);
    CHECK(empty.getWidth() == 0 && empty.getHeight() == 0);
    CHECK(!empty.containsVideo() && !empty.containsAudio());
    CHECK(empty.getChannels() == 0 && empty.getSamplingRate() == 0);

    Pipeline pipeline("recorder");
    pipeline.add("fakesink", "sink");
    CHECK(throws([&] { pipeline.startRecording("absent"); }));
    CHECK(!pipeline.stopRecording("absent"));
    CHECK(!pipeline.stopRecording("sink"));  // no session was started
    CHECK(!pipeline.stopRecording(12345U));
}

// The sample_video_feeder handler pushes raw frames read from "location" into
// an appsrc on need-data, and ends the stream when the file is exhausted or
// cannot be read.
int feed(const std::string &location, int width)
{
    Pipeline pipeline("feeder");
    pipeline
        .add("appsrc", "appsrc", "caps",
             "video/x-raw,format=I420,width=16,height=16,framerate=30/1", "format", 3)
        .add("fakesink", "sink", "sync", false);
    pipeline.link("appsrc", "sink");
    pipeline.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data", "location",
                    location, "frame-width", width, "frame-height", 16, "format", "I420",
                    "use-gpu-memory", false);
    Counter delivered;
    count_on(pipeline["sink"], "sink", delivered);
    pipeline.start().wait();
    return delivered.buffers;
}

void feeder_streams_a_raw_file(const std::string &directory)
{
    const std::string path = directory + "/frames.i420";
    {
        std::ofstream out(path, std::ios::binary);
        const std::string frame(16 * 16 * 3 / 2, '\x40');
        for (int i = 0; i < 3; ++i)
            out << frame;
        out << std::string(10, '\x40');
    }
    // sample_video_feeder.hpp pushes whatever fread filled, so the trailing
    // partial frame is delivered too.
    CHECK(feed(path, 16) == 4);
    CHECK(feed(directory + "/missing.i420", 16) == 0);
    CHECK(feed(path, 0) == 0);
    std::remove(path.c_str());

    // The smart_recording_action factory provides an action emitter, not a probe.
    auto emitter = CommonFactory::getInstance().createObject("smart_recording_action", "sr");
    CHECK(dynamic_cast<SignalEmitter *>(emitter.get()) != nullptr);
    Element sink("fakesink", "sink");
    CHECK(throws([&] { sink.addProbe("smart_recording_action", "sr"); }));
}

void yaml_pipeline(const std::string &directory)
{
    const std::string path = directory + "/pipeline.yaml";
    std::ofstream(path) << R"(deepstream:
  nodes:
  - type: videotestsrc
    name: src
    properties:
      num-buffers: 4
      pattern: ball
  - type: tee
    name: tee
  - type: queue
    name: q1
  - type: queue
    name: q2
  - type: fakesink
    name: s1
    properties:
      sync: false
  - type: fakesink
    name: s2
    properties:
      sync: false
  - type: fakesink
    name: disabled
    enable: false
  - type: sample_video_probe.sample_video_probe
    name: probe
    properties:
      font-size: 15
  edges:
    src: tee
    tee:
    - q1
    - q2
    - probe
    q1.src: s1.sink
    q2: s2
    probe: s1
    s2: disabled
)";
    Pipeline pipeline("yaml-pipeline", path);
    CHECK(pipeline.find("disabled") == nullptr);
    CHECK(pipeline.find("probe") == nullptr);
    int pattern = 0;
    pipeline["src"].getProperty("pattern", pattern);
    CHECK(pattern == 18);
    Counter a, b;
    count_on(pipeline["s1"], "sink", a);
    count_on(pipeline["s2"], "sink", b);
    pipeline.start().wait();
    CHECK(a.buffers == 4 && b.buffers == 4);
    std::remove(path.c_str());
}

// A YAML nvdslogger node is the nvdslogger element (Gst-nvdslogger guide), with
// its documented properties, not a stand-in that cannot take them.
void yaml_nvdslogger(const std::string &directory)
{
    GError *error = nullptr;
    GstPlugin *plugin = gst_plugin_load_file(NVDSLOGGER_PLUGIN, &error);
    CHECK(plugin != nullptr);
    g_clear_error(&error);
    if (plugin)
        gst_object_unref(plugin);
    const std::string path = directory + "/logger.yaml";
    std::ofstream(path) << R"(deepstream:
  nodes:
  - type: videotestsrc
    name: src
    properties:
      num-buffers: 3
  - type: nvdslogger
    name: logger
    properties:
      show-fps: true
      fps-measurement-interval-sec: 2
      silent: true
      show-latency: false
      latency: 0
  - type: fakesink
    name: sink
  edges:
    src: logger
    logger: sink
)";
    try {
        Pipeline pipeline("yaml-logger", path);
        auto *logger = GST_ELEMENT(pipeline["logger"].getGObject());
        GstElementFactory *factory = gst_element_get_factory(logger);
        CHECK(factory && std::string(GST_OBJECT_NAME(factory)) == "nvdslogger");
        Counter seen;
        count_on(pipeline["sink"], "sink", seen);
        pipeline.start().wait();
        CHECK(seen.buffers == 3);
    }
    catch (const std::exception &error) {
        std::fprintf(stderr, "yaml_nvdslogger: %s\n", error.what());
        CHECK(!"nvdslogger node with documented properties builds");
    }
    std::remove(path.c_str());
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    char directory[] = "/tmp/sm-pipeline-XXXXXX";
    if (!mkdtemp(directory))
        return 2;
    section("probes_see_every_batch", [&] { probes_see_every_batch(); });
    section("dropping_probe_discards_buffers", [&] { dropping_probe_discards_buffers(); });
    section("buffers_without_batch_metadata_bypass_probes",
            [&] { buffers_without_batch_metadata_bypass_probes(); });
    section("listener_receives_pipeline_messages", [&] { listener_receives_pipeline_messages(); });
    section("prepare_then_activate", [&] { prepare_then_activate(); });
    section("runtime_errors_surface_from_wait", [&] { runtime_errors_surface_from_wait(); });
    section("state_control", [&] { state_control(); });
    section("keyboard_listener", [&] { keyboard_listener(); });
    section("link_topologies", [&] { link_topologies(); });
    section("element_management", [&] { element_management(); });
    section("pads_links_and_factory", [&] { pads_links_and_factory(); });
    section("smart_record_bookkeeping", [&] { smart_record_bookkeeping(); });
    section("yaml_pipeline", [&] { yaml_pipeline(directory); });
    section("yaml_nvdslogger", [&] { yaml_nvdslogger(directory); });
    section("feeder_streams_a_raw_file", [&] { feeder_streams_a_raw_file(directory); });
    rmdir(directory);
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
