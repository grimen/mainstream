// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for the Service Maker plugin modules and the buffer,
// feeder and receiver classes they are written against.
//
//  - CommonFactory (includes/common_factory.hpp) and plugin.h: a module is a
//    library whose DS_CUSTOM_PLUGIN_DEFINE gives gst_plugin_<name>_get_desc
//    and whose DS_CUSTOM_FACTORY_DEFINE_FULL gives register_component_factory
//    and get_custom_factory_product_param_spec. Modules are installed to
//    service-maker/modules (src/service-maker/README.md). The C++ samples ask
//    CommonFactory::createObject for "smart_recording_action" and treat a
//    null result as "Failed to create signal emitter"
//    (deepstream_sr_test.cpp, deepstream_test5.cpp). DS_CUSTOM_FACTORY_
//    DEFINE_PARAM names each parameter's default_value.
//  - Buffer and VideoBuffer (includes/buffer.hpp), whose call sites are the
//    open modules: lidar_feeder wraps an OpaqueBuffer and drops its own
//    reference, ensemble_render takes the buffer with give(),
//    sample_video_feeder hands a malloc'ed frame to Buffer(size, data) and
//    fills VideoBuffer::write with exactly one frame.
//  - BufferProbe's IBufferObserver / IBufferOperator (includes/
//    buffer_probe.hpp) and measure_latency_probe, which prints
//    Buffer::measureLatency for every buffer.
//  - DataFeeder (includes/data_feeder.hpp: "attached to elements that
//    supports need-data/enough-data signal, typically an appsrc") and
//    DataReceiver (includes/data_receiver.hpp: "new-sample", "number of
//    buffers, negative value indicates error").
//  - The open modules in src/service-maker/sources/modules, checked by the
//    output their sources write.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include "buffer_probe.hpp"
#include "common_factory.hpp"
#include "data_feeder.hpp"
#include "data_receiver.hpp"
#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "nvds_latency_meta.h"
#include "nvds_tracker_meta.h"
#include "nvdsmeta_schema.h"
#include "pipeline.hpp"
#include "signal_emitter.hpp"

extern "C" void *ds_stub_define_custom_plugin(const char *, const char *, const char *,
                                              const char *);

// appsrc refuses buffers while g_refuse_push is set, as a flushing appsrc
// does (gst_app_src_push_buffer returns GST_FLOW_FLUSHING and takes the buffer).
std::atomic<bool> g_refuse_push{false};
extern "C" GstFlowReturn gst_app_src_push_buffer(GstAppSrc *appsrc, GstBuffer *buffer)
{
    using Push = GstFlowReturn (*)(GstAppSrc *, GstBuffer *);
    static const auto real = reinterpret_cast<Push>(dlsym(RTLD_NEXT, "gst_app_src_push_buffer"));
    if (g_refuse_push) {
        gst_buffer_unref(buffer);
        return GST_FLOW_FLUSHING;
    }
    return real(appsrc, buffer);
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

// Runs fn with stdout sent to a file and returns what was printed.
template <typename F> std::string printed(F &&fn)
{
    std::fflush(stdout);
    std::cout.flush();
    char path[] = "/tmp/sm-modules-out-XXXXXX";
    const int file = mkstemp(path);
    const int saved = dup(1);
    dup2(file, 1);
    try {
        fn();
    }
    catch (...) {
        std::fflush(stdout);
        std::cout.flush();
        dup2(saved, 1);
        close(saved);
        close(file);
        unlink(path);
        throw;
    }
    std::fflush(stdout);
    std::cout.flush();
    dup2(saved, 1);
    close(saved);
    close(file);
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    unlink(path);
    return text.str();
}

std::string temp_dir()
{
    char path[] = "/tmp/sm-modules-XXXXXX";
    return mkdtemp(path);
}

std::string read_file(const std::string &path)
{
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

// A batch of one frame carrying the given objects, as nvstreammux and nvinfer
// leave it.
struct ObjectSpec {
    int class_id;
    const char *label;
    guint64 object_id;
    float left, top, width, height, confidence;
};
std::vector<ObjectSpec> g_objects;
guint g_pad_index = 0;
// With g_tracker_metas, tracked objects also carry what nvtracker attaches
// (nvds_tracker_meta.h, nvdsmeta.h): a visibility, an image foot location and,
// on the batch, the past-frame data of one object.
bool g_tracker_metas = false;
// With g_tensor_meta, every frame carries nvinfer's raw output tensors
// (gstnvdsinfer.h NVDSINFER_TENSOR_OUTPUT_META).
NvDsInferTensorMeta *g_tensor_meta = nullptr;
float g_visibility = 0.25f;
float g_foot[2] = {5.0f, 6.0f};
NvDsTargetMiscDataFrame g_past_frame{};
NvDsTargetMiscDataObject g_past_object{};
NvDsTargetMiscDataStream g_past_stream{};
NvDsTargetMiscDataBatch g_past_batch{};
gpointer keep_static(gpointer data, gpointer)
{
    return data;
}
void release_static(gpointer, gpointer)
{
}
void add_user_meta(NvDsBatchMeta *batch, NvDsObjectMeta *object, int type, void *data)
{
    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    user->user_meta_data = data;
    user->base_meta.meta_type = static_cast<NvDsMetaType>(type);
    user->base_meta.copy_func = keep_static;
    user->base_meta.release_func = release_static;
    if (object)
        nvds_add_user_meta_to_obj(object, user);
    else
        nvds_add_user_meta_to_batch(batch, user);
}
GstPadProbeReturn attach_batch(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    static gint frame_num = 0;
    frame->frame_num = frame_num++;
    frame->pad_index = g_pad_index;
    frame->source_id = g_pad_index;
    nvds_add_frame_meta_to_batch(batch, frame);
    for (const auto &spec : g_objects) {
        NvDsObjectMeta *object = nvds_acquire_obj_meta_from_pool(batch);
        object->class_id = spec.class_id;
        g_strlcpy(object->obj_label, spec.label, sizeof object->obj_label);
        object->object_id = spec.object_id;
        object->rect_params = {spec.left, spec.top, spec.width, spec.height};
        object->detector_bbox_info.org_bbox_coords = {0, 0, 1, 1};
        object->tracker_bbox_info.org_bbox_coords = {spec.left, spec.top, spec.width, spec.height};
        object->confidence = spec.confidence;
        object->tracker_confidence = spec.confidence;
        nvds_add_obj_meta_to_frame(frame, object, nullptr);
        if (g_tracker_metas && spec.object_id != UNTRACKED_OBJECT_ID) {
            // Metadata of another type is not read as tracker output.
            add_user_meta(batch, object, NVDS_USER_META, &g_visibility);
            add_user_meta(batch, object, NVDS_OBJ_VISIBILITY, &g_visibility);
            add_user_meta(batch, object, NVDS_OBJ_IMAGE_FOOT_LOCATION, g_foot);
        }
    }
    if (g_tracker_metas) {
        g_past_frame.frameNum = 3;
        g_past_frame.tBbox = {10, 20, 30, 40};
        g_past_frame.confidence = 0.125f;
        g_past_object.list = &g_past_frame;
        g_past_object.numObj = 1;
        g_past_object.uniqueId = 9;
        g_strlcpy(g_past_object.objLabel, "bicycle", sizeof g_past_object.objLabel);
        g_past_stream.list = &g_past_object;
        g_past_stream.numFilled = 1;
        g_past_stream.streamID = 2;
        g_past_batch.list = &g_past_stream;
        g_past_batch.numFilled = 1;
        add_user_meta(batch, nullptr, NVDS_TRACKER_PAST_FRAME_META, &g_past_batch);
        // Past-frame metadata without data carries no objects.
        add_user_meta(batch, nullptr, NVDS_TRACKER_PAST_FRAME_META, nullptr);
    }
    if (g_tensor_meta) {
        NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
        user->user_meta_data = g_tensor_meta;
        user->base_meta.meta_type = static_cast<NvDsMetaType>(NVDSINFER_TENSOR_OUTPUT_META);
        user->base_meta.copy_func = keep_static;
        user->base_meta.release_func = release_static;
        nvds_add_user_meta_to_frame(frame, user);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}
void add_batch_meta(Element &element, const char *pad_name)
{
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), pad_name);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, attach_batch, nullptr, nullptr);
    gst_object_unref(pad);
}

struct Seen {
    std::atomic<int> buffers{0};
    std::vector<NvDsBatchMeta *> batches;
    std::vector<GstBuffer *> kept;
};
GstPadProbeReturn keep_buffer(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *seen = static_cast<Seen *>(raw);
    ++seen->buffers;
    seen->kept.push_back(gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info)));
    return GST_PAD_PROBE_OK;
}
void watch(Element &element, const char *pad_name, Seen &seen)
{
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), pad_name);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, keep_buffer, &seen, nullptr);
    gst_object_unref(pad);
}
void release(Seen &seen)
{
    for (auto *buffer : seen.kept)
        gst_buffer_unref(buffer);
    seen.kept.clear();
}

// --- CommonFactory loads the module files -----------------------------------
void factory_loads_modules_and_refuses_unknown_keys()
{
    auto &factory = CommonFactory::getInstance();
    // Nothing has asked for the module yet; asking creates its object.
    auto object = factory.createObject("measure_fps_probe", "fps");
    CHECK(object != nullptr);
    CHECK(dynamic_cast<BufferProbe *>(object.get()) != nullptr);
    CHECK(object && object->getName() == "fps");
    // The module registered its factory under its name.
    CHECK(factory.getCustomFactory("measure_fps_probe") != nullptr);
    // The smart recording action is an emitter of start-sr / stop-sr.
    auto action = factory.createObject("smart_recording_action", "sr_action");
    CHECK(dynamic_cast<SignalEmitter *>(action.get()) != nullptr);
    // No module of that name: no object, as the samples check.
    CHECK(factory.createObject("no_such_module", "x") == nullptr);
    CHECK(factory.getCustomFactory("no_such_module") == nullptr);
    CHECK(factory.createObject("", "x") == nullptr);
    CHECK(factory.createObject("../measure_fps_probe", "x") == nullptr);
    // Every open module loads and makes the object its factory declares.
    for (const char *probe : {"measure_latency_probe", "sample_video_probe", "kitti_dump_probe",
                              "add_message_meta_probe", "resnet_tensor_parser"}) {
        auto made = factory.createObject(probe, probe);
        CHECK(dynamic_cast<BufferProbe *>(made.get()) != nullptr);
    }
    for (const char *handler : {"sample_signal_handler", "smart_recording_signal",
                                "sample_video_feeder", "sample_video_receiver"}) {
        auto made = factory.createObject(handler, handler);
        CHECK(dynamic_cast<SignalHandler *>(made.get()) != nullptr);
    }
    auto feeder = factory.createObject("sample_video_feeder", "f");
    CHECK(dynamic_cast<DataFeeder *>(feeder.get()) != nullptr);
    auto receiver = factory.createObject("sample_video_receiver", "r");
    CHECK(dynamic_cast<DataReceiver *>(receiver.get()) != nullptr);
}

// A module's parameters start at the default_value its spec gives.
void module_parameters_start_at_their_defaults()
{
    auto &factory = CommonFactory::getInstance();
    auto kitti = factory.createObject("kitti_dump_probe", "k");
    std::string dir;
    bool tracker = true;
    kitti->getProperty("kitti-dir", dir, "tracker-kitti-output", tracker);
    CHECK(dir == "/tmp/kitti");
    CHECK(!tracker);
    auto probe = factory.createObject("sample_video_probe", "p");
    int font_size = 0;
    probe->getProperty("font-size", font_size);
    CHECK(font_size == 12);
    auto feeder = factory.createObject("sample_video_feeder", "f");
    std::string format;
    feeder->getProperty("format", format);
    CHECK(format == "RGBA");
    auto action = factory.createObject("smart_recording_action", "a");
    std::string conn;
    action->getProperty("conn-str", conn);
    CHECK(conn == "127.0.0.1;9092");
    // A property set later replaces the default.
    probe->set("font-size", 20);
    probe->getProperty("font-size", font_size);
    CHECK(font_size == 20);
}

// Pipeline::attach and Element::connectSignal reach modules by name.
void attach_and_connect_load_modules()
{
    Pipeline pipeline("attach-modules");
    pipeline.add("videotestsrc", "src", "num-buffers", 2)
        .add("identity", "id")
        .add("appsink", "sink", "emit-signals", true, "sync", false);
    pipeline.link("src", "id", "sink");
    pipeline.attach("id", "measure_latency_probe", "latency", "src");
    CHECK(pipeline["id"].getProbe("latency") != nullptr);
    // pipeline.hpp: properties given to attach() go to the new probe.
    pipeline.attach("id", "measure_fps_probe", "fps", "src", "interval", 1);
    int interval = 0;
    pipeline["id"].getProbe("fps")->getProperty("interval", interval);
    CHECK(interval == 1);
    pipeline.attach("sink", "sample_video_receiver", "receiver", "new-sample");
    CHECK(pipeline["sink"].getSignalHandler("receiver") != nullptr);
    CHECK(throws([&] { pipeline.attach("id", "no_such_module", "x", "src"); }));
    CHECK(throws([&] { pipeline["sink"].connectSignal("no_such_module", "y", "new-sample"); }));
    CHECK(throws([&] { pipeline["id"].addProbe("no_such_module", "z", "src"); }));
    pipeline.start().wait();
}

// --- Buffer --------------------------------------------------------------
int g_freed = 0;
void count_free(void *data)
{
    ++g_freed;
    std::free(data);
}
void buffer_wraps_and_owns_data()
{
    Buffer empty;
    CHECK(!empty);
    CHECK(empty.size() == 0);

    Buffer allocated(16);
    CHECK(allocated && allocated.size() == 16);
    CHECK(allocated.write([](void *data, size_t len) {
        std::memset(data, 7, len);
        return len;
    }) == 16);
    unsigned sum = 0;
    CHECK(allocated.read([&](const void *data, size_t len) {
        for (size_t i = 0; i < len; ++i)
            sum += static_cast<const uint8_t *>(data)[i];
        return len;
    }) == 16);
    CHECK(sum == 16 * 7);

    // The buffer takes the caller's pointer and frees it with the given function.
    g_freed = 0;
    {
        void *data = std::malloc(8);
        std::memset(data, 3, 8);
        Buffer owned(8, data, count_free);
        CHECK(owned.size() == 8);
        CHECK(owned.read([&](const void *seen, size_t len) {
            CHECK(seen == data);
            return len;
        }) == 8);
    }
    CHECK(g_freed == 1);
    {
        // Without a free function the malloc'ed frame is still the buffer's.
        Buffer frame(4, std::malloc(4));
        CHECK(frame.size() == 4);
    }

    Buffer bytes(std::vector<uint8_t>{1, 2, 3});
    CHECK(bytes.size() == 3);
    std::vector<uint8_t> back;
    bytes.read([&](const void *data, size_t len) {
        back.assign(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + len);
        return len;
    });
    CHECK((back == std::vector<uint8_t>{1, 2, 3}));
}

void buffer_shares_opaque_buffers()
{
    GstBuffer *raw = gst_buffer_new_allocate(nullptr, 10, nullptr);
    GST_BUFFER_PTS(raw) = 42;
    {
        // lidar_feeder: Buffer(OpaqueBuffer*) takes a reference of its own.
        Buffer wrapped(raw);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 2);
        CHECK(wrapped.size() == 10 && wrapped.timestamp() == 42);
        Buffer copy(wrapped);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        Buffer moved(std::move(copy));
        CHECK(!copy);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        Buffer assigned;
        assigned = wrapped;
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 4);
        assigned = std::move(moved);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        assigned = assigned;
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        // Assigning over a held buffer drops the old reference.
        Buffer other(4);
        other = assigned;
        CHECK(other.size() == 10 && GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 4);
        other = Buffer();
        CHECK(!other && GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        // ensemble_render: give() hands the reference over.
        GstBuffer *given = assigned.give();
        CHECK(given == raw && !assigned);
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 3);
        gst_buffer_unref(given);
        CHECK(wrapped.batchSize() == 1);  // "1 for un-batched buffer"
        CHECK(!wrapped.getBatchMetadata());
        CHECK(wrapped.measureLatency().empty());
        CHECK(wrapped.chunkId(0) == 0);
        CHECK(wrapped.extract(0) == nullptr);
        wrapped.wrap(nullptr);  // no tensor to attach
        CHECK(wrapped.size() == 10);
    }
    CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(raw) == 1);
    gst_buffer_unref(raw);
    Buffer none(static_cast<OpaqueBuffer *>(nullptr));
    CHECK(!none && none.size() == 0 && none.timestamp() == GST_CLOCK_TIME_NONE);
    CHECK(none.read([](const void *, size_t len) { return len; }) == 0);
    CHECK(none.write([](void *, size_t len) { return len; }) == 0);
    CHECK(none.batchSize() == 1);
    CHECK(none.give() == nullptr);
}

void buffer_reports_batch_and_latency()
{
    // nvds_latency_meta.h: latency is measured when NVDS_ENABLE_LATENCY_MEASUREMENT is set.
    GstBuffer *raw = gst_buffer_new_allocate(nullptr, 4, nullptr);
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    for (int i = 0; i < 2; ++i) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_id = i;
        frame->frame_num = 10 + i;
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
        // A component's input stamp in milliseconds (NvDsMetaCompLatency), 5 ms ago.
        auto *latency = g_new0(NvDsMetaCompLatency, 1);
        latency->source_id = i;
        latency->frame_num = 10 + i;
        latency->in_system_timestamp = g_get_real_time() / 1000.0 - 5.0;
        user->user_meta_data = latency;
        user->base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
        user->base_meta.copy_func = [](gpointer data, gpointer) -> gpointer {
            return g_memdup2(static_cast<NvDsUserMeta *>(data)->user_meta_data,
                             sizeof(NvDsMetaCompLatency));
        };
        user->base_meta.release_func = [](gpointer data, gpointer) {
            g_free(static_cast<NvDsUserMeta *>(data)->user_meta_data);
        };
        nvds_add_user_meta_to_batch(batch, user);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(raw, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    Buffer buffer(raw);
    gst_buffer_unref(raw);
    CHECK(buffer.batchSize() == 2);
    CHECK(buffer.getBatchMetadata().nFrames() == 2);
    const auto latencies = buffer.measureLatency();
    CHECK(latencies.size() == 2);
    for (size_t i = 0; i < latencies.size(); ++i) {
        CHECK(latencies[i].source_id == i);
        CHECK(latencies[i].frame_num == 10 + i);
        CHECK(latencies[i].latency >= 5.0);
    }
    // measure_latency_probe prints each entry for the buffers it observes.
    const std::string out = printed([&] {
        auto probe = CommonFactory::getInstance().createObject("measure_latency_probe", "lat");
        BufferProbe::IBufferObserver *observer = nullptr;
        CHECK(dynamic_cast<BufferProbe *>(probe.get())->query(observer));
        if (observer)
            observer->handleBuffer(*dynamic_cast<BufferProbe *>(probe.get()), buffer);
    });
    CHECK(out.find("Source id = 0 Frame_num = 10 Frame latency = ") != std::string::npos);
    CHECK(out.find("Source id = 1 Frame_num = 11 Frame latency = ") != std::string::npos);
}

// --- VideoBuffer -----------------------------------------------------------
void video_buffer_holds_one_frame()
{
    // sample_video_feeder: write() is handed exactly one frame of the format.
    VideoBuffer rgba(64, 32, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
    CHECK(rgba && rgba.width() == 64 && rgba.height() == 32);
    CHECK(rgba.format() == NVBUF_COLOR_FORMAT_RGBA);
    size_t offered = 0;
    CHECK(rgba.write([&](void *data, size_t len) {
        offered = len;
        for (size_t i = 0; i < len; ++i)
            static_cast<uint8_t *>(data)[i] = static_cast<uint8_t>(i);
        return len;
    }) == 64 * 32 * 4);
    CHECK(offered == 64 * 32 * 4);
    VideoBuffer i420(16, 8, NVBUF_COLOR_FORMAT_YUV420, NVBUF_MEM_SYSTEM);
    CHECK(i420.write([](void *, size_t len) { return len; }) == 16 * 8 * 3 / 2);
    VideoBuffer nv12(16, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
    CHECK(nv12.read([](const void *, size_t len) { return len; }) == 16 * 8 * 3 / 2);

    // A buffer cast back to a video buffer keeps its frame.
    Buffer plain = rgba;
    VideoBuffer cast(plain);
    CHECK(cast.width() == 64 && cast.height() == 32 && cast.format() == NVBUF_COLOR_FORMAT_RGBA);
    bool same = true;
    cast.read([&](const void *data, size_t len) {
        for (size_t i = 0; i < len; ++i)
            same &= static_cast<const uint8_t *>(data)[i] == static_cast<uint8_t>(i);
        return len;
    });
    CHECK(same);

    // clone() copies the frame into a buffer of its own.
    VideoBuffer copy = rgba.clone();
    CHECK(copy && copy.width() == 64 && copy.format() == NVBUF_COLOR_FORMAT_RGBA);
    copy.write([](void *data, size_t len) {
        std::memset(data, 0, len);
        return len;
    });
    uint8_t first = 0;
    rgba.read([&](const void *data, size_t len) {
        first = static_cast<const uint8_t *>(data)[1];
        return len;
    });
    CHECK(first == 1);

    // A frame the caller allocated becomes the buffer's content.
    auto *frame = static_cast<uint8_t *>(std::malloc(8 * 4 * 4));
    std::memset(frame, 9, 8 * 4 * 4);
    VideoBuffer external(8, 4, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM, frame);
    unsigned nines = 0;
    external.read([&](const void *data, size_t len) {
        for (size_t i = 0; i < len; ++i)
            nines += static_cast<const uint8_t *>(data)[i] == 9;
        return len;
    });
    CHECK(nines == 8 * 4 * 4);

    // A plain buffer is not a frame.
    VideoBuffer not_video(Buffer(12));
    CHECK(not_video.width() == 0 && not_video.height() == 0);
    // It reads as the plain bytes it holds.
    CHECK(not_video.read([](const void *, size_t len) { return len; }) == 12);
    // Memory the size of a surface descriptor that describes no frame is not one.
    VideoBuffer zeroes(Buffer(std::vector<uint8_t>(sizeof(NvBufSurface), 0)));
    CHECK(zeroes.width() == 0);
    // A device frame without memory behind it reads as nothing and cannot be
    // cloned.
    NvBufSurfaceParams params{};
    params.width = 8;
    params.height = 8;
    params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params.layout = NVBUF_LAYOUT_PITCH;
    NvBufSurface described{};
    described.batchSize = 1;
    described.numFilled = 1;
    described.memType = NVBUF_MEM_CUDA_DEVICE;
    described.surfaceList = &params;
    GstBuffer *descriptor = gst_buffer_new_memdup(&described, sizeof described);
    VideoBuffer device{Buffer(descriptor)};
    gst_buffer_unref(descriptor);
    CHECK(device.width() == 8 && device.format() == NVBUF_COLOR_FORMAT_RGBA);
    CHECK(device.read([](const void *, size_t len) { return len; }) == 0);
    CHECK(device.write([](void *, size_t len) { return len; }) == 0);
    CHECK(!device.clone());
    // A plain buffer clones as a copy of its bytes.
    VideoBuffer bytes_clone = VideoBuffer(Buffer(std::vector<uint8_t>{4, 5})).clone();
    CHECK(bytes_clone.size() == 2);
    // A format without a frame layout makes no buffer.
    VideoBuffer invalid(8, 8, NVBUF_COLOR_FORMAT_INVALID, NVBUF_MEM_SYSTEM);
    CHECK(!invalid);
    CHECK(!invalid.clone());
}

// --- BufferProbe buffer handlers --------------------------------------------
class SizeObserver final : public BufferProbe::IBufferObserver {
  public:
    explicit SizeObserver(std::vector<size_t> &sizes) : sizes_(sizes)
    {
    }
    probeReturn handleBuffer(BufferProbe &, const Buffer &buffer) override
    {
        sizes_.push_back(buffer.size());
        return probeReturn::Probe_Ok;
    }

  private:
    std::vector<size_t> &sizes_;
};
class Stamper final : public BufferProbe::IBufferOperator {
  public:
    probeReturn handleBuffer(BufferProbe &, Buffer &buffer) override
    {
        if (++seen_ % 2 == 0)
            return probeReturn::Probe_Drop;
        buffer.write([](void *data, size_t len) {
            std::memset(data, 0xab, len);
            return len;
        });
        return probeReturn::Probe_Ok;
    }

  private:
    int seen_ = 0;
};
class Replacer final : public BufferProbe::IBufferOperator {
  public:
    probeReturn handleBuffer(BufferProbe &, Buffer &buffer) override
    {
        buffer = Buffer(std::vector<uint8_t>{5, 6});
        return probeReturn::Probe_Ok;
    }
};
class Consumer final : public BufferProbe::IBufferOperator {
  public:
    probeReturn handleBuffer(BufferProbe &, Buffer &buffer) override
    {
        buffer = Buffer();
        return probeReturn::Probe_Ok;
    }
};
void probes_handle_buffers()
{
    std::vector<size_t> sizes;
    Seen seen;
    {
        Pipeline pipeline("buffer-probes");
        pipeline.add("fakesrc", "src", "num-buffers", 4, "sizetype", 2, "sizemax", 6, "filltype", 1)
            .add("identity", "stamp")
            .add("identity", "observe")
            .add("fakesink", "sink");
        pipeline.link("src", "stamp", "observe", "sink");
        pipeline["stamp"].addProbe(new BufferProbe("stamper", new Stamper), "src");
        pipeline["observe"].addProbe(new BufferProbe("sizes", new SizeObserver(sizes)), "src");
        watch(pipeline["sink"], "sink", seen);
        pipeline.start().wait();
    }
    // The operator dropped every second buffer and filled the others.
    CHECK(sizes.size() == 2);
    CHECK(seen.buffers == 2);
    for (auto *buffer : seen.kept) {
        GstMapInfo map;
        gst_buffer_map(buffer, &map, GST_MAP_READ);
        CHECK(map.size == 6 && map.data[0] == 0xab && map.data[5] == 0xab);
        gst_buffer_unmap(buffer, &map);
    }
    release(seen);
    seen.buffers = 0;
    {
        Pipeline pipeline("replace-probe");
        pipeline.add("fakesrc", "src", "num-buffers", 2, "sizetype", 2, "sizemax", 9)
            .add("identity", "id")
            .add("fakesink", "sink");
        pipeline.link("src", "id", "sink");
        pipeline["id"].addProbe(new BufferProbe("replace", new Replacer), "src");
        // A probe without a handler watches nothing.
        pipeline["id"].addProbe(new BufferProbe("idle", nullptr), "src");
        watch(pipeline["sink"], "sink", seen);
        pipeline.start().wait();
    }
    CHECK(seen.buffers == 2);
    for (auto *buffer : seen.kept)
        CHECK(gst_buffer_get_size(buffer) == 2);
    release(seen);
    seen.buffers = 0;
    {
        // An operator that leaves no buffer has consumed it.
        Pipeline pipeline("consume-probe");
        pipeline.add("fakesrc", "src", "num-buffers", 2)
            .add("identity", "id")
            .add("fakesink", "sink");
        pipeline.link("src", "id", "sink");
        pipeline["id"].addProbe(new BufferProbe("consume", new Consumer), "src");
        watch(pipeline["sink"], "sink", seen);
        pipeline.start().wait();
    }
    CHECK(seen.buffers == 0);
}

// --- DataFeeder / DataReceiver ----------------------------------------------
class CountingProvider final : public DataFeeder::IDataProvider {
  public:
    CountingProvider(int frames, std::vector<unsigned> &sizes) : left_(frames), sizes_(sizes)
    {
    }
    Buffer read(DataFeeder &, unsigned int size, bool &eos) override
    {
        sizes_.push_back(size);
        if (left_-- <= 0) {
            eos = true;
            return Buffer();
        }
        return Buffer(std::vector<uint8_t>(32, static_cast<uint8_t>(left_)));
    }

  private:
    int left_;
    std::vector<unsigned> &sizes_;
};
void feeder_pushes_what_the_provider_reads()
{
    std::vector<unsigned> sizes;
    Seen seen;
    {
        Pipeline pipeline("feeder");
        pipeline.add("appsrc", "appsrc", "blocksize", 32).add("fakesink", "sink");
        pipeline.link("appsrc", "sink");
        pipeline["appsrc"].connectSignal("need-data/enough-data",
                                         new DataFeeder("feeder", new CountingProvider(3, sizes)));
        watch(pipeline["sink"], "sink", seen);
        pipeline.start().wait();  // the provider's eos ends the stream
    }
    CHECK(seen.buffers == 3);
    CHECK(sizes.size() == 4);
    for (unsigned size : sizes)
        CHECK(size == 32);
    release(seen);
    // A feeder attaches to an appsrc's signals only.
    Pipeline other("feeder-target");
    other.add("fakesink", "sink");
    CHECK(throws([&] {
        other["sink"].connectSignal("need-data",
                                    new DataFeeder("f", new CountingProvider(1, sizes)));
    }));
    // A feeder without a provider ends the stream.
    Seen nothing;
    {
        Pipeline pipeline("feeder-without-provider");
        pipeline.add("appsrc", "appsrc").add("fakesink", "sink");
        pipeline.link("appsrc", "sink");
        pipeline["appsrc"].connectSignal("need-data", new DataFeeder("empty", nullptr));
        watch(pipeline["sink"], "sink", nothing);
        pipeline.start().wait();
    }
    CHECK(nothing.buffers == 0);
    // A buffer the appsrc refuses stops the feed: nothing more is read.
    std::vector<unsigned> refused;
    {
        Pipeline pipeline("feeder-refused");
        pipeline.add("appsrc", "appsrc", "blocksize", 32).add("fakesink", "sink");
        pipeline.link("appsrc", "sink");
        pipeline["appsrc"].connectSignal(
            "need-data", new DataFeeder("refused", new CountingProvider(5, refused)));
        g_refuse_push = true;
        pipeline.start();
        for (int i = 0; i < 200 && refused.empty(); ++i)
            g_usleep(10000);
        g_usleep(100000);
        pipeline.stop();
        g_refuse_push = false;
    }
    CHECK(refused.size() == 1);
    // A feeder that was never started stops cleanly.
    DataFeeder idle("idle", new CountingProvider(0, sizes));
    idle.stopFeed();
}

class Counting final : public DataReceiver::IDataConsumer {
  public:
    Counting(std::vector<int> &results) : results_(results)
    {
    }
    int consume(DataReceiver &, Buffer buffer) override
    {
        const int result = results_.empty() ? 1 : results_.front();
        if (!results_.empty())
            results_.erase(results_.begin());
        ++calls;
        if (buffer.size() == 0)
            return -1;
        return result;
    }
    std::atomic<int> calls{0};

  private:
    std::vector<int> &results_;
};
void receiver_consumes_samples()
{
    std::vector<int> results;
    auto *consumer = new Counting(results);
    {
        Pipeline pipeline("receiver");
        pipeline.add("videotestsrc", "src", "num-buffers", 3)
            .add("appsink", "sink", "emit-signals", true, "sync", false);
        pipeline.link("src", "sink");
        pipeline["sink"].connectSignal("new-sample", new DataReceiver("receiver", consumer));
        pipeline.start().wait();
        CHECK(consumer->calls == 3);
    }
    // A negative result is an error and is retried up to "retries" times.
    results = {-1, -1, 1};
    DataReceiver retrying("retrying", new Counting(results), 2);
    CHECK(retrying.consume(Buffer(4)) == 1);
    results = {-1, -1, -1, 1};
    CHECK(retrying.consume(Buffer(4)) == -1);
    results.clear();
    // Without a consumer nothing is consumed.
    CHECK(DataReceiver("none", nullptr).consume(Buffer(4)) == -1);
    DataReceiver once("once", new Counting(results));
    CHECK(once.consume(Buffer(4)) == 1);
    CHECK(once.consume(Buffer()) == -1);
    // An error ends the stream with an error.
    results = {-5};
    Pipeline failing("receiver-error");
    failing.add("videotestsrc", "src", "num-buffers", 3)
        .add("appsink", "sink", "emit-signals", true, "sync", false);
    failing.link("src", "sink");
    failing["sink"].connectSignal("new-sample", new DataReceiver("failing", new Counting(results)));
    CHECK(throws([&] { failing.start().wait(); }));
    // A receiver attaches to an appsink's signal only.
    CHECK(throws(
        [&] { failing["src"].connectSignal("new-sample", new DataReceiver("r", nullptr)); }));
}

std::string write_frames(const std::string &dir, size_t frame_size, int frames)
{
    const std::string path = dir + "/frames.raw";
    std::ofstream out(path, std::ios::binary);
    for (int i = 0; i < frames; ++i)
        out << std::string(frame_size, static_cast<char>(i));
    return path;
}

// sample_video_feeder reads frames of format/frame-width/frame-height from
// "location"; sample_video_receiver counts vehicles (class 0) and persons
// (class 2) in each frame of the samples it receives.
void sample_feeder_and_receiver()
{
    const std::string dir = temp_dir();
    const std::string raw = write_frames(dir, 16 * 8 * 3 / 2, 3);
    g_objects = {{0, "car", UNTRACKED_OBJECT_ID, 1, 1, 2, 2, 0.5f},
                 {2, "person", UNTRACKED_OBJECT_ID, 3, 3, 2, 2, 0.5f},
                 {2, "person", UNTRACKED_OBJECT_ID, 5, 5, 2, 2, 0.5f}};
    for (bool external : {true, false}) {
        Seen seen;
        const std::string out = printed([&] {
            Pipeline pipeline("sample-feeder");
            pipeline
                .add("appsrc", "appsrc", "do-timestamp", true, "caps",
                     "video/x-raw, framerate=30/1, format=I420, width=16, height=8", "blocksize",
                     16 * 8 * 3 / 2)
                .add("identity", "meta")
                .add("appsink", "appsink", "emit-signals", true, "sync", false);
            pipeline.link("appsrc", "meta", "appsink");
            add_batch_meta(pipeline["meta"], "src");
            watch(pipeline["appsink"], "sink", seen);
            pipeline.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data",
                            "location", raw, "frame-width", 16, "frame-height", 8, "format", "I420",
                            "use-external-memory", external);
            pipeline.attach("appsink", "sample_video_receiver", "receiver", "new-sample");
            pipeline.start().wait();
        });
        CHECK(seen.buffers == 3);
        for (size_t i = 0; i < seen.kept.size(); ++i) {
            GstMapInfo map;
            gst_buffer_map(seen.kept[i], &map, GST_MAP_READ);
            CHECK(map.size == 16 * 8 * 3 / 2 && map.data[0] == i);
            gst_buffer_unmap(seen.kept[i], &map);
        }
        release(seen);
        CHECK(out.find("Vehicle Count = 1 Person Count = 2") != std::string::npos);
    }
    // A missing file ends the stream at once.
    Seen none;
    Pipeline missing("sample-feeder-missing");
    missing.add("appsrc", "appsrc").add("fakesink", "sink");
    missing.link("appsrc", "sink");
    watch(missing["sink"], "sink", none);
    missing.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data", "location",
                   dir + "/absent.raw");
    missing.start().wait();
    CHECK(none.buffers == 0);
    g_objects.clear();
}

// --- probe modules ----------------------------------------------------------
void run_probe(const char *module, const char *probe_name,
               const std::function<void(Pipeline &)> &configure, int buffers = 1)
{
    const std::string pipeline_name = std::string("probe-") + probe_name;
    Pipeline pipeline(pipeline_name.c_str());
    pipeline.add("fakesrc", "src", "num-buffers", buffers)
        .add("identity", "id")
        .add("fakesink", "sink");
    pipeline.link("src", "id", "sink");
    add_batch_meta(pipeline["src"], "src");
    pipeline.attach("id", module, probe_name, "src");
    configure(pipeline);
    pipeline.start().wait();
}

struct Labels {
    std::vector<std::string> texts;
    std::vector<unsigned> fonts;
    int events = 0;
    std::vector<std::string> sensors;
    std::vector<NvDsObjectMeta> objects;
};
GstPadProbeReturn collect(GstPad *, GstPadProbeInfo *info, gpointer raw)
{
    auto *labels = static_cast<Labels *>(raw);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(f->data);
        for (GList *d = frame->display_meta_list; d; d = d->next) {
            auto *display = static_cast<NvDsDisplayMeta *>(d->data);
            for (guint i = 0; i < display->num_labels; ++i) {
                labels->texts.emplace_back(display->text_params[i].display_text);
                labels->fonts.push_back(display->text_params[i].font_params.font_size);
            }
        }
        for (GList *o = frame->obj_meta_list; o; o = o->next)
            labels->objects.push_back(*static_cast<NvDsObjectMeta *>(o->data));
        for (GList *u = frame->frame_user_meta_list; u; u = u->next) {
            auto *user = static_cast<NvDsUserMeta *>(u->data);
            if (user->base_meta.meta_type != NVDS_EVENT_MSG_META)
                continue;
            ++labels->events;
            auto *event = static_cast<NvDsEventMsgMeta *>(user->user_meta_data);
            labels->sensors.emplace_back(event && event->sensorStr ? event->sensorStr : "");
        }
    }
    return GST_PAD_PROBE_OK;
}
void collect_on(Element &element, Labels &labels)
{
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, collect, &labels, nullptr);
    gst_object_unref(pad);
}

void sample_video_probe_marks_counts()
{
    g_objects = {{0, "car", UNTRACKED_OBJECT_ID, 1, 1, 2, 2, 0.5f},
                 {0, "car", UNTRACKED_OBJECT_ID, 1, 1, 2, 2, 0.5f},
                 {2, "person", UNTRACKED_OBJECT_ID, 3, 3, 2, 2, 0.5f}};
    Labels labels;
    run_probe("sample_video_probe", "marker", [&](Pipeline &pipeline) {
        pipeline["id"].getProbe("marker")->set("font-size", 15);
        collect_on(pipeline["sink"], labels);
    });
    CHECK(labels.texts.size() == 1);
    CHECK(!labels.texts.empty() && labels.texts[0] == "Person=1,Vehicle=2");
    CHECK(!labels.fonts.empty() && labels.fonts[0] == 15);
    g_objects.clear();
}

void kitti_dump_probe_writes_kitti_files()
{
    const std::string dir = temp_dir();
    g_objects = {{0, "car", UNTRACKED_OBJECT_ID, 10, 20, 30, 40, 0.75f},
                 {2, "person", 7, 1, 2, 3, 4, 0.5f}};
    g_pad_index = 1;
    run_probe("kitti_dump_probe", "kitti",
              [&](Pipeline &pipeline) { pipeline["id"].getProbe("kitti")->set("kitti-dir", dir); });
    std::string files;
    GDir *listing = g_dir_open(dir.c_str(), 0, nullptr);
    const gchar *name = nullptr;
    while (listing && (name = g_dir_read_name(listing)))
        files = name;
    if (listing)
        g_dir_close(listing);
    // "%s/%03u_%06lu.txt" from the pad index and frame number.
    CHECK(files.size() == std::string("001_000000.txt").size() && files.rfind("001_", 0) == 0);
    const std::string text = read_file(dir + "/" + files);
    CHECK(text.find("car 0.0 0 0.0 10.000000 20.000000 40.000000 60.000000 0.0 0.0 0.0 0.0 0.0 "
                    "0.0 0.0 0.750000\n") != std::string::npos);
    CHECK(text.find("person 7 0.0 0 0.0 1.000000 2.000000 4.000000 6.000000") != std::string::npos);
    // Tracker output takes the tracker box and confidence.
    const std::string tracked = temp_dir();
    run_probe("kitti_dump_probe", "tracked", [&](Pipeline &pipeline) {
        pipeline["id"].getProbe("tracked")->set("kitti-dir", tracked, "tracker-kitti-output", true);
    });
    listing = g_dir_open(tracked.c_str(), 0, nullptr);
    files.clear();
    while (listing && (name = g_dir_read_name(listing)))
        files = name;
    if (listing)
        g_dir_close(listing);
    const std::string tracked_text = read_file(tracked + "/" + files);
    CHECK(tracked_text.find("person 7 0.0 0 0.0 1.000000 2.000000 4.000000 6.000000 0.0 0.0 0.0 "
                            "0.0 0.0 0.0 0.0 0.500000\n") != std::string::npos);
    // With nvtracker's user metadata the line adds visibility and foot
    // location, and past-frame objects go to their own stream/frame file.
    const std::string projected = temp_dir();
    g_pad_index = 0;
    g_tracker_metas = true;
    run_probe("kitti_dump_probe", "projected", [&](Pipeline &pipeline) {
        pipeline["id"]
            .getProbe("projected")
            ->set("kitti-dir", projected, "tracker-kitti-output", true);
    });
    g_tracker_metas = false;
    std::string projected_text;
    listing = g_dir_open(projected.c_str(), 0, nullptr);
    while (listing && (name = g_dir_read_name(listing)))
        if (std::string(name).rfind("000_", 0) == 0)
            projected_text = read_file(projected + "/" + name);
    if (listing)
        g_dir_close(listing);
    CHECK(projected_text.find("person 7 0.0 0 0.0 1.000000 2.000000 4.000000 6.000000 0.0 0.0 "
                              "0.0 0.0 0.0 0.0 0.0 0.500000 0.250000 5.000000 6.000000\n") !=
          std::string::npos);
    // The untracked object has no tracker metadata and keeps the short line.
    CHECK(projected_text.find("car 18446744073709551615 0.0 0 0.0 10.000000 20.000000 40.000000 "
                              "60.000000 0.0 0.0 0.0 0.0 0.0 0.0 0.0 0.750000\n") !=
          std::string::npos);
    CHECK(read_file(projected + "/002_000003.txt") ==
          "bicycle 9 0.0 0 0.0 10.000000 20.000000 40.000000 60.000000 0.0 0.0 0.0 0.0 0.0 0.0 "
          "0.0 0.125000\n");
    // A directory that cannot be written leaves nothing to write to.
    g_tracker_metas = true;
    run_probe("kitti_dump_probe", "unwritable", [&](Pipeline &pipeline) {
        pipeline["id"]
            .getProbe("unwritable")
            ->set("kitti-dir", projected + "/absent/dir", "tracker-kitti-output", true);
    });
    g_tracker_metas = false;
    CHECK(!g_file_test((projected + "/absent").c_str(), G_FILE_TEST_EXISTS));
    g_objects.clear();
    g_pad_index = 0;
}

// --- metadata the modules use (metadata.hpp) ----------------------------------
struct Note {
    int value = 0;
};
void metadata_the_modules_use()
{
    NvDsBatchMeta *raw = nvds_create_batch_meta(1);
    BatchMetadata batch(raw);
    NvDsFrameMeta *frame_raw = nvds_acquire_frame_meta_from_pool(raw);
    nvds_add_frame_meta_to_batch(raw, frame_raw);
    FrameMetadata frame(frame_raw);
    // acquire() takes an object from the batch pool; append() adds it to a frame.
    ObjectMetadata object;
    CHECK(batch.acquire(object) && object);
    frame.append(object);
    CHECK(frame_raw->num_obj_meta == 1);
    frame.append(ObjectMetadata());  // an empty object adds nothing
    CHECK(frame_raw->num_obj_meta == 1);
    ObjectMetadata none;
    CHECK(!BatchMetadata(nullptr).acquire(none) && !none);
    FrameMetadata().append(object);

    // iterate() visits the user metadata of the given type only.
    auto *object_raw = static_cast<NvDsObjectMeta *>(frame_raw->obj_meta_list->data);
    add_user_meta(raw, object_raw, NVDS_USER_META, &g_visibility);
    add_user_meta(raw, object_raw, NVDS_OBJ_VISIBILITY, &g_visibility);
    add_user_meta(raw, object_raw, NVDS_OBJ_IMAGE_FOOT_LOCATION, g_foot);
    NvDsUserMeta *on_frame = nvds_acquire_user_meta_from_pool(raw);
    on_frame->base_meta.meta_type = NVDS_TRACKER_PAST_FRAME_META;
    on_frame->user_meta_data = &g_past_batch;
    on_frame->base_meta.release_func = release_static;
    nvds_add_user_meta_to_frame(frame_raw, on_frame);
    ObjectMetadata held(object_raw);
    float visibility = 0;
    CHECK(held.iterate(
              [&](const UserMetadata &user) {
                  visibility = ObjectVisibilityUserMetadata(user).getVisibility();
              },
              NVDS_OBJ_VISIBILITY) == 1);
    CHECK(visibility == 0.25f);
    std::pair<float, float> foot;
    CHECK(held.iterate(
              [&](const UserMetadata &user) {
                  foot = ObjectImageFootLocationUserMetadata(user).getImageFootLocation();
              },
              NVDS_OBJ_IMAGE_FOOT_LOCATION) == 1);
    CHECK(foot.first == 5.0f && foot.second == 6.0f);
    NvDsTargetMiscDataBatch *past = nullptr;
    CHECK(frame.iterate(
              [&](const UserMetadata &user) {
                  past = TrackerPastFrameUserMetadata(user).getTrackerMiscDataBatch();
              },
              NVDS_TRACKER_PAST_FRAME_META) == 1);
    CHECK(past == &g_past_batch);
    CHECK(ObjectMetadata().iterate([](const UserMetadata &) {}, NVDS_OBJ_VISIBILITY) == 0);
    CHECK(FrameMetadata().iterate([](const UserMetadata &) {}, NVDS_USER_META) == 0);

    // Metadata of another type reads as absent: -1, as deepstream-app's dump.
    held.iterate(
        [&](const UserMetadata &user) {
            CHECK(ObjectVisibilityUserMetadata(user).getVisibility() == -1.0f);
            CHECK(ObjectImageFootLocationUserMetadata(user).getImageFootLocation() ==
                  std::make_pair(-1.0f, -1.0f));
            CHECK(TrackerPastFrameUserMetadata(user).getTrackerMiscDataBatch() == nullptr);
        },
        NVDS_USER_META);
    CHECK(ObjectVisibilityUserMetadata().getVisibility() == -1.0f);
    CHECK(ObjectImageFootLocationUserMetadata().getImageFootLocation().first == -1.0f);
    CHECK(TrackerPastFrameUserMetadata().getTrackerMiscDataBatch() == nullptr);
    CHECK(TrackerPastFrameUserMetadata(on_frame).getTrackerMiscDataBatch() == &g_past_batch);

    // UserMetadataTemplate keeps a C++ object as user data: get() reads it,
    // and releasing the batch frees it through free().
    UserMetadataTemplate<Note, NVDS_START_USER_META + 1> note;
    CHECK(batch.acquire(note) && note);
    note.get().value = 11;
    frame.append(note);
    CHECK(frame.iterate(
              [&](const UserMetadata &user) {
                  UserMetadataTemplate<Note, NVDS_START_USER_META + 1> seen(user);
                  CHECK(seen.get().value == 11);
              },
              NVDS_START_USER_META + 1) == 1);
    // Copying the frame's user metadata copies the object through copy().
    NvDsFrameMeta *twin = nvds_acquire_frame_meta_from_pool(raw);
    nvds_add_frame_meta_to_batch(raw, twin);
    nvds_copy_frame_user_meta_list(frame_raw->frame_user_meta_list, twin);
    int copies = 0;
    FrameMetadata(twin).iterate(
        [&](const UserMetadata &user) {
            UserMetadataTemplate<Note, NVDS_START_USER_META + 1> seen(user);
            copies += seen.get().value == 11 && &seen.get() != &note.get();
        },
        NVDS_START_USER_META + 1);
    CHECK(copies == 1);
    // Without a batch nothing is acquired and the new object is freed again.
    UserMetadataTemplate<Note, NVDS_START_USER_META + 1> orphan;
    CHECK(!BatchMetadata(nullptr).acquire(orphan) && !orphan);
    nvds_destroy_batch_meta(raw);
}

void add_message_meta_probe_adds_events()
{
    g_objects = {{0, "car", 3, 1, 1, 2, 2, 0.5f}, {2, "person", 4, 1, 1, 2, 2, 0.5f}};
    Labels labels;
    run_probe("add_message_meta_probe", "msg",
              [&](Pipeline &pipeline) { collect_on(pipeline["sink"], labels); });
    // Without a source config every object gets an event for sensor "N/A".
    CHECK(labels.events == 2);
    for (const auto &sensor : labels.sensors)
        CHECK(sensor == "N/A");
    g_objects.clear();
}

// add_message_meta_probe: with "source-config" each frame's source id picks the
// sensor of that source (SourceConfig getSensorInfo); frames of a source the
// config does not list get no event. "label-file" lines are read lower-cased.
void add_message_meta_probe_uses_the_source_config()
{
    const std::string dir = temp_dir();
    const std::string sources = dir + "/sources.yaml";
    std::ofstream(sources) << "source-list:\n"
                              "- uri: file:///a.mp4\n"
                              "  sensor-id: cam-a\n"
                              "- uri: file:///b.mp4\n"
                              "  sensor-id: cam-b\n";
    const std::string label_file = dir + "/labels.txt";
    std::ofstream(label_file) << "Car\nBicycle\nPerson\n";
    g_objects = {{0, "car", 3, 1, 1, 2, 2, 0.5f}, {2, "person", 4, 1, 1, 2, 2, 0.5f}};
    g_pad_index = 1;
    Labels mapped;
    run_probe("add_message_meta_probe", "msg-mapped", [&](Pipeline &pipeline) {
        pipeline["id"]
            .getProbe("msg-mapped")
            ->set("source-config", sources, "label-file", label_file);
        collect_on(pipeline["sink"], mapped);
    });
    CHECK(mapped.events == 2);
    for (const auto &sensor : mapped.sensors)
        CHECK(sensor == "cam-b");
    g_pad_index = 5;
    Labels unmapped;
    run_probe("add_message_meta_probe", "msg-unmapped", [&](Pipeline &pipeline) {
        pipeline["id"].getProbe("msg-unmapped")->set("source-config", sources);
        collect_on(pipeline["sink"], unmapped);
    });
    CHECK(unmapped.events == 0);
    // A label file that cannot be read leaves the labels empty; events still go out.
    g_pad_index = 0;
    Labels unlabelled;
    run_probe("add_message_meta_probe", "msg-unlabelled", [&](Pipeline &pipeline) {
        pipeline["id"].getProbe("msg-unlabelled")->set("label-file", dir + "/absent.txt");
        collect_on(pipeline["sink"], unlabelled);
    });
    CHECK(unlabelled.events == 2);
    g_objects.clear();
}

// sample_video_feeder: a format other than RGBA/I420/NV12 reads frames of the
// size appsrc asks for from host memory; a frame larger than asked is still
// read whole. use-gpu-memory with use-external-memory copies each frame into
// cudaMalloc'ed memory, and without device memory ends the stream.
bool device_memory_available()
{
    return static_cast<bool>(VideoBuffer(16, 8, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE));
}
int feed_frames(const std::string &raw, unsigned blocksize, const std::string &format, int width,
                int height, bool gpu, bool external)
{
    Seen seen;
    {
        Pipeline pipeline("sample-feeder-formats");
        pipeline.add("appsrc", "appsrc", "blocksize", blocksize)
            .add("fakesink", "sink", "sync", false);
        pipeline.link("appsrc", "sink");
        watch(pipeline["sink"], "sink", seen);
        pipeline.attach("appsrc", "sample_video_feeder", "feeder", "need-data/enough-data");
        pipeline["appsrc"].getSignalHandler("feeder")->set(
            "location", raw, "frame-width", width, "frame-height", height, "format", format,
            "use-gpu-memory", gpu, "use-external-memory", external);
        pipeline.start().wait();
    }
    const int buffers = seen.buffers;
    release(seen);
    return buffers;
}
void sample_video_feeder_reads_every_format()
{
    const std::string dir = temp_dir();
    const std::string raw = write_frames(dir, 24, 2);
    // Unknown format: frames of the asked size.
    CHECK(feed_frames(raw, 24, "GRAY8", 0, 0, false, true) == 2);
    CHECK(feed_frames(raw, 12, "", 0, 0, true, false) == 4);
    // RGBA 2x3 is 24 bytes, larger than the 8 asked for.
    CHECK(feed_frames(raw, 8, "RGBA", 3, 2, false, true) == 2);
    const int expect = device_memory_available() ? 2 : 0;
    CHECK(feed_frames(raw, 24, "RGBA", 3, 2, true, true) == expect);
}

// resnet_tensor_parser: NvDsInferParseCustomResnet
// (src/utils/nvdsinfer_customparser/nvdsinfer_custombboxparser.cpp) reads
// "output_cov/Sigmoid:0" (C x H x W coverage) and "output_bbox/BiasAdd:0"
// (4C x H x W offsets, in units of 35 around each grid cell centre, cells
// network-width / W apart); the module clusters each class with DBSCAN
// (minBoxes 3) and adds the clusters as objects scaled from the network to
// the stream size.
void resnet_tensor_parser_clusters_the_output_layers()
{
    constexpr int C = 4, H = 4, W = 4, kGrid = H * W;
    std::vector<float> cov(C * kGrid, 0.0f), bbox(4 * C * kGrid, 0.0f);
    auto put = [&](int c, int w, int h, float x1, float y1, float x2, float y2) {
        const int i = w + h * W;
        cov[c * kGrid + i] = 0.9f;
        const float gx = (w * 16 + 0.5f) / 35.0f, gy = (h * 16 + 0.5f) / 35.0f;
        float *out = &bbox[c * 4 * kGrid];
        out[i] = gx - x1 / 35.0f;
        out[kGrid + i] = gy - y1 / 35.0f;
        out[2 * kGrid + i] = x2 / 35.0f - gx;
        out[3 * kGrid + i] = y2 / 35.0f - gy;
    };
    // Three vehicle boxes in neighbouring cells cluster into one object;
    // a single person box is noise.
    put(0, 0, 0, 10, 10, 40, 40);
    put(0, 1, 0, 10, 10, 40, 40);
    put(0, 0, 1, 10, 10, 40, 40);
    put(2, 3, 3, 50, 50, 60, 60);
    NvDsInferLayerInfo layers[2]{};
    layers[0].dataType = FLOAT;
    layers[0].layerName = "output_cov/Sigmoid:0";
    layers[0].inferDims = {3, {C, H, W}, C * kGrid};
    layers[1].dataType = FLOAT;
    layers[1].layerName = "output_bbox/BiasAdd:0";
    layers[1].inferDims = {3, {4 * C, H, W}, 4 * C * kGrid};
    void *host[2] = {cov.data(), bbox.data()};
    NvDsInferTensorMeta tensors{};
    tensors.num_output_layers = 2;
    tensors.output_layers_info = layers;
    tensors.out_buf_ptrs_host = host;
    g_objects.clear();
    g_tensor_meta = &tensors;
    Labels labels;
    const std::string out = printed([&] {
        run_probe("resnet_tensor_parser", "resnet", [&](Pipeline &pipeline) {
            pipeline["id"].getProbe("resnet")->set("network-width", 64, "network-height", 64,
                                                   "stream-width", 128, "stream-height", 128,
                                                   "num-classes", 4);
            collect_on(pipeline["sink"], labels);
        });
    });
    g_tensor_meta = nullptr;
    CHECK(out.find("Vehicle Count = 1 Person Count = 0") != std::string::npos);
    CHECK(labels.objects.size() == 1);
    if (labels.objects.size() == 1) {
        const NvDsObjectMeta &object = labels.objects[0];
        const auto near = [](float a, float b) { return a > b - 0.05f && a < b + 0.05f; };
        CHECK(object.class_id == 0);
        CHECK(near(object.confidence, 0.9f));
        // (10, 10) to (40, 40) on the network is 31 wide; twice that on the stream.
        CHECK(near(object.rect_params.left, 20) && near(object.rect_params.top, 20));
        CHECK(near(object.rect_params.width, 62) && near(object.rect_params.height, 62));
    }
}

// Pipeline(name, yaml): a node whose type is "<module>.<factory>" is a custom
// object made by that module's factory with the node's properties, attached
// to the element (and pad, "src" by default) of the edge leading to it, as
// the Service Maker sample YAMLs do ("nvvideoconvert.src: [nvdsosd,
// samplevideoprobe]", "pgie: [queue_tracker, osd_counter]").
void yaml_custom_nodes_attach_modules()
{
    const std::string dir = temp_dir();
    const std::string kitti = temp_dir();
    const std::string yaml = dir + "/pipeline.yaml";
    std::ofstream(yaml) << "deepstream:\n"
                           "  nodes:\n"
                           "  - type: fakesrc\n"
                           "    name: src\n"
                           "    properties:\n"
                           "      num-buffers: 1\n"
                           "  - type: identity\n"
                           "    name: id\n"
                           "  - type: fakesink\n"
                           "    name: sink\n"
                           "  - type: kitti_dump_probe.kitti_dump_probe\n"
                           "    name: kitti\n"
                           "    properties:\n"
                           "      kitti-dir: "
                        << kitti
                        << "\n"
                           "  - name: marker\n"
                           "    type: sample_video_probe.sample_video_probe\n"
                           "    properties:\n"
                           "      font-size: 21\n"
                           "  - type: sample_video_probe.sample_video_probe\n"
                           "    name: disabled\n"
                           "    enable: false\n"
                           "  - type: sample_video_probe.sample_video_probe\n"
                           "    name: unused\n"
                           "  edges:\n"
                           "    src: id\n"
                           "    id.src:\n"
                           "    - sink\n"
                           "    - kitti\n"
                           "    id: marker\n"
                           "    sink: disabled\n";
    g_objects = {{0, "car", UNTRACKED_OBJECT_ID, 1, 1, 2, 2, 0.5f}};
    Labels labels;
    {
        Pipeline pipeline("yaml-custom", yaml);
        CHECK(pipeline["id"].getProbe("kitti") != nullptr);
        CHECK(pipeline["id"].getProbe("marker") != nullptr);
        CHECK(pipeline["id"].getProbe("unused") == nullptr);
        CHECK(pipeline["sink"].getProbe("disabled") == nullptr);
        add_batch_meta(pipeline["src"], "src");
        collect_on(pipeline["sink"], labels);
        pipeline.start().wait();
    }
    std::string dumped;
    GDir *listing = g_dir_open(kitti.c_str(), 0, nullptr);
    while (const gchar *name = listing ? g_dir_read_name(listing) : nullptr)
        dumped += read_file(kitti + "/" + name);
    if (listing)
        g_dir_close(listing);
    CHECK(dumped.find("car ") == 0);
    CHECK(labels.fonts.size() == 1 && labels.fonts[0] == 21);
    g_objects.clear();

    // A custom node whose module is not installed is refused.
    const std::string unknown = dir + "/unknown.yaml";
    std::ofstream(unknown) << "deepstream:\n"
                              "  nodes:\n"
                              "  - type: identity\n"
                              "    name: id\n"
                              "  - type: no_such_module.no_such_factory\n"
                              "    name: missing\n"
                              "  edges:\n"
                              "    id: missing\n";
    CHECK(throws([&] { Pipeline refused("yaml-unknown", unknown); }));
    // A type with an empty module or factory names nothing.
    const std::string empty = dir + "/empty.yaml";
    std::ofstream(empty) << "deepstream:\n"
                            "  nodes:\n"
                            "  - type: identity\n"
                            "    name: id\n"
                            "  - type: .kitti_dump_probe\n"
                            "    name: nameless\n"
                            "  edges:\n"
                            "    id: nameless\n";
    CHECK(throws([&] { Pipeline refused("yaml-empty", empty); }));
}

// --- signal handler modules ---------------------------------------------------
struct InferStandIn {
    GstElement parent;
};
struct InferStandInClass {
    GstElementClass parent_class;
};
G_DEFINE_TYPE(InferStandIn, infer_stand_in, GST_TYPE_ELEMENT)
void infer_stand_in_init(InferStandIn *)
{
}
void infer_stand_in_class_init(InferStandInClass *klass)
{
    // gstnvinfer: "model-updated" (gint error, gchar *config file).
    g_signal_new("model-updated", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, nullptr, nullptr,
                 nullptr, G_TYPE_NONE, 2, G_TYPE_INT, G_TYPE_STRING);
}
void sample_signal_handler_reports_model_updates()
{
    GstElement *raw =
        GST_ELEMENT(g_object_new(infer_stand_in_get_type(), "name", "infer", nullptr));
    Element infer{Object().take(GST_OBJECT(raw))};
    infer.connectSignal("sample_signal_handler", "updated", "model-updated");
    const std::string out = printed([&] {
        g_signal_emit_by_name(raw, "model-updated", 0, "config.txt");
        g_signal_emit_by_name(raw, "model-updated", 1, "config.txt");
    });
    CHECK(out.find("Model Update Status:ok") != std::string::npos);
    CHECK(out.find("Model Update Status:failed") != std::string::npos);
}

void resnet_tensor_parser_ignores_frames_without_tensors()
{
    g_objects.clear();
    Labels labels;
    run_probe("resnet_tensor_parser", "parser",
              [&](Pipeline &pipeline) { collect_on(pipeline["sink"], labels); });
    CHECK(labels.texts.empty());
}
// --- loading edges ------------------------------------------------------------
// Runs before gst_init: loading a module starts GStreamer when nobody has.
void factory_works_before_gst_init()
{
    CHECK(!gst_is_initialized());
    auto object = CommonFactory::getInstance().createObject("measure_fps_probe", "early");
    CHECK(object != nullptr);
    CHECK(gst_is_initialized());
}

void loader_edges()
{
    auto &factory = CommonFactory::getInstance();
    // A plugin without a factory makes nothing.
    CHECK(factory.createObject("sm_test_plugin_only", "x") == nullptr);
    // Defaults that read as their type are set; the others stay unset.
    auto params = factory.createObject("sm_test_params", "p");
    CHECK(params != nullptr);
    if (params) {
        double ratio = 0;
        int count = -1;
        bool flag = false;
        std::string label, unset = "?", list = "?", untyped;
        params->getProperty("ratio", ratio, "count", count, "flag", flag, "label", label, "unset",
                            unset, "list", list, "untyped", untyped);
        CHECK(ratio == 1.5);
        CHECK(count == 0);
        CHECK(flag);
        CHECK(label == "text");
        CHECK(unset.empty() && list.empty());
        CHECK(untyped == "plain");
    }
    // A spec that is not YAML sets no defaults; the object is still made.
    CHECK(factory.createObject("sm_test_badspec", "b") != nullptr);
    // A plugin registered without a file has no module to register.
    auto *desc = static_cast<GstPluginDesc *>(
        ds_stub_define_custom_plugin("sm_static", "static", "0.1", "LGPL"));
    CHECK(desc == ds_stub_define_custom_plugin("sm_static", "static", "0.1", "LGPL"));
    CHECK(!gst_plugin_register_static(desc->major_version, desc->minor_version, desc->name,
                                      desc->description, desc->plugin_init, desc->version,
                                      desc->license, desc->source, desc->package, desc->origin));
}
}  // namespace

int main()
{
    // The test modules come first on GST_PLUGIN_PATH; empty entries are skipped.
    std::string plugin_path = std::string("::") + SM_TEST_MODULE_DIR;
    if (const char *inherited = std::getenv("GST_PLUGIN_PATH"))
        plugin_path += std::string(":") + inherited;
    setenv("GST_PLUGIN_PATH", plugin_path.c_str(), 1);
    unsetenv("GST_PLUGIN_PATH_1_0");
    section("factory_works_before_gst_init", [] { factory_works_before_gst_init(); });
    gst_init(nullptr, nullptr);
    section("loader_edges", [] { loader_edges(); });
    setenv("NVDS_ENABLE_LATENCY_MEASUREMENT", "1", 1);
    section("factory_loads_modules_and_refuses_unknown_keys",
            [] { factory_loads_modules_and_refuses_unknown_keys(); });
    section("module_parameters_start_at_their_defaults",
            [] { module_parameters_start_at_their_defaults(); });
    section("attach_and_connect_load_modules", [] { attach_and_connect_load_modules(); });
    section("buffer_wraps_and_owns_data", [] { buffer_wraps_and_owns_data(); });
    section("buffer_shares_opaque_buffers", [] { buffer_shares_opaque_buffers(); });
    section("buffer_reports_batch_and_latency", [] { buffer_reports_batch_and_latency(); });
    section("video_buffer_holds_one_frame", [] { video_buffer_holds_one_frame(); });
    section("probes_handle_buffers", [] { probes_handle_buffers(); });
    section("feeder_pushes_what_the_provider_reads",
            [] { feeder_pushes_what_the_provider_reads(); });
    section("receiver_consumes_samples", [] { receiver_consumes_samples(); });
    section("sample_feeder_and_receiver", [] { sample_feeder_and_receiver(); });
    section("sample_video_probe_marks_counts", [] { sample_video_probe_marks_counts(); });
    section("kitti_dump_probe_writes_kitti_files", [] { kitti_dump_probe_writes_kitti_files(); });
    section("metadata_the_modules_use", [] { metadata_the_modules_use(); });
    section("add_message_meta_probe_uses_the_source_config",
            [] { add_message_meta_probe_uses_the_source_config(); });
    section("sample_video_feeder_reads_every_format",
            [] { sample_video_feeder_reads_every_format(); });
    section("resnet_tensor_parser_clusters_the_output_layers",
            [] { resnet_tensor_parser_clusters_the_output_layers(); });
    section("yaml_custom_nodes_attach_modules", [] { yaml_custom_nodes_attach_modules(); });
    section("add_message_meta_probe_adds_events", [] { add_message_meta_probe_adds_events(); });
    section("sample_signal_handler_reports_model_updates",
            [] { sample_signal_handler_reports_model_updates(); });
    section("resnet_tensor_parser_ignores_frames_without_tensors",
            [] { resnet_tensor_parser_ignores_frames_without_tensors(); });
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
