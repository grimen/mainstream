// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract checks for the Service Maker runtime helpers that the open
// deepstream_test5 sample drives (src/service-maker/sources/apps/cpp/
// deepstream_test5_app/deepstream_test5.cpp):
//
//  - PerfMonitor (includes/lib/perf_monitor.hpp). Expected output and
//    pause/resume/stream semantics come from the Apache reference app:
//    src/apps/common/src/deepstream_perf.c and perf_cb() in
//    src/apps/sample_apps/deepstream-test5/deepstream_test5_app_main.c.
//  - Pipeline::startRTSP (includes/pipeline.hpp). Expected server, mount
//    point and banner come from start_rtsp_streaming() in
//    src/apps/common/src/deepstream_sink_bin.c.
//  - NvDsModelEngineWatchOTFTrigger (includes/lib/
//    model_engine_watch_otf_trigger.hpp). Expected behaviour comes from
//    ota_handler_thread(), apply_ota() and infer_model_updated_cb() in
//    deepstream_test5_app_main.c and from the public Service Maker guide:
//    "whenever [the engine file] is updated the inference will restart".
//  - NvDsTilerEventHandler (includes/tiler_event_handler.hpp). Expected key
//    and mouse handling comes from event_thread_func() and
//    nvds_x_event_thread() in src/apps/sample_apps/deepstream-app/
//    deepstream_app_main.c.
//  - Object::type() (includes/object.hpp: "Return the object's type id").
//
// Stand-ins sit only at process boundaries: elements with the nvinfer and
// nvmultistreamtiler properties the helpers drive, a pad probe that attaches
// NvDsBatchMeta, a pipe in place of the terminal, and (when the library is
// built with X11) an interposed Xlib that records calls and replays events.
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <deque>
#include <dlfcn.h>
#include <fcntl.h>
#include <pty.h>
#include <termios.h>
#include <functional>
#include <mutex>
#include <netinet/in.h>
#include <regex>
#include <stdexcept>
#include <string>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include "deepstream_perf.h"
#include "gstnvdsmeta.h"
#include "lib/model_engine_watch_otf_trigger.hpp"
#include "lib/perf_monitor.hpp"
#include "pipeline.hpp"
#include "tiler_event_handler.hpp"
#ifdef SM_TEST_HAVE_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#endif

// inotify failure injection: the library resolves these from the executable.
static std::atomic<bool> g_fail_inotify_init{false};
static std::atomic<bool> g_fail_inotify_watch{false};
extern "C" int inotify_init1(int flags)
{
    if (g_fail_inotify_init) {
        errno = EMFILE;
        return -1;
    }
    return reinterpret_cast<int (*)(int)>(dlsym(RTLD_NEXT, "inotify_init1"))(flags);
}
extern "C" int inotify_add_watch(int fd, const char *path, uint32_t mask)
{
    if (g_fail_inotify_watch) {
        errno = ENOSPC;
        return -1;
    }
    return reinterpret_cast<int (*)(int, const char *, uint32_t)>(
        dlsym(RTLD_NEXT, "inotify_add_watch"))(fd, path, mask);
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
using namespace std::chrono_literals;

bool eventually(const std::function<bool()> &condition,
                std::chrono::milliseconds limit = std::chrono::milliseconds(3000))
{
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (condition())
            return true;
        std::this_thread::sleep_for(20ms);
    }
    return condition();
}

// Redirects a standard stream into a temporary file for the lifetime of the
// object; text() returns what was written so far.
class Capture {
  public:
    explicit Capture(int fd = STDOUT_FILENO) : fd_(fd)
    {
        flush();
        char path[] = "/tmp/sm-runtime-capture-XXXXXX";
        const int file = mkstemp(path);
        path_ = path;
        saved_ = dup(fd_);
        dup2(file, fd_);
        close(file);
    }
    ~Capture()
    {
        flush();
        dup2(saved_, fd_);
        close(saved_);
        unlink(path_.c_str());
    }
    std::string text() const
    {
        flush();
        std::string out;
        if (FILE *file = std::fopen(path_.c_str(), "r")) {
            char chunk[4096];
            size_t n;
            while ((n = std::fread(chunk, 1, sizeof chunk, file)) > 0)
                out.append(chunk, n);
            std::fclose(file);
        }
        return out;
    }

  private:
    static void flush()
    {
        std::fflush(stdout);
        std::fflush(stderr);
    }
    int fd_;
    int saved_;
    std::string path_;
};

size_t count(const std::string &text, const std::string &needle)
{
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
        ++n;
    return n;
}

// --- stand-in elements --------------------------------------------------------
// nvmultistreamtiler properties the tiler handler drives.
struct FakeTiler {
    GstElement parent;
    gint show_source;
    guint rows, columns, width, height;
};
struct FakeTilerClass {
    GstElementClass parent_class;
};
G_DEFINE_TYPE(FakeTiler, fake_tiler, GST_TYPE_ELEMENT)
enum { TILER_SHOW_SOURCE = 1, TILER_ROWS, TILER_COLUMNS, TILER_WIDTH, TILER_HEIGHT };
void fake_tiler_set(GObject *object, guint id, const GValue *value, GParamSpec *)
{
    auto *self = reinterpret_cast<FakeTiler *>(object);
    if (id == TILER_SHOW_SOURCE)
        self->show_source = g_value_get_int(value);
    else if (id == TILER_ROWS)
        self->rows = g_value_get_uint(value);
    else if (id == TILER_COLUMNS)
        self->columns = g_value_get_uint(value);
    else if (id == TILER_WIDTH)
        self->width = g_value_get_uint(value);
    else
        self->height = g_value_get_uint(value);
}
void fake_tiler_get(GObject *object, guint id, GValue *value, GParamSpec *)
{
    auto *self = reinterpret_cast<FakeTiler *>(object);
    if (id == TILER_SHOW_SOURCE)
        g_value_set_int(value, self->show_source);
    else if (id == TILER_ROWS)
        g_value_set_uint(value, self->rows);
    else if (id == TILER_COLUMNS)
        g_value_set_uint(value, self->columns);
    else if (id == TILER_WIDTH)
        g_value_set_uint(value, self->width);
    else
        g_value_set_uint(value, self->height);
}
void fake_tiler_class_init(FakeTilerClass *klass)
{
    auto *object = G_OBJECT_CLASS(klass);
    object->set_property = fake_tiler_set;
    object->get_property = fake_tiler_get;
    const auto rw = GParamFlags(G_PARAM_READWRITE);
    g_object_class_install_property(object, TILER_SHOW_SOURCE,
                                    g_param_spec_int("show-source", "", "", -1, G_MAXINT, -1, rw));
    g_object_class_install_property(object, TILER_ROWS,
                                    g_param_spec_uint("rows", "", "", 1, 64, 1, rw));
    g_object_class_install_property(object, TILER_COLUMNS,
                                    g_param_spec_uint("columns", "", "", 1, 64, 1, rw));
    g_object_class_install_property(object, TILER_WIDTH,
                                    g_param_spec_uint("width", "", "", 0, 8192, 0, rw));
    g_object_class_install_property(object, TILER_HEIGHT,
                                    g_param_spec_uint("height", "", "", 0, 8192, 0, rw));
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "Tiler stand-in", "Filter",
                                          "nvmultistreamtiler properties", "mainstream");
}
void fake_tiler_init(FakeTiler *self)
{
    self->show_source = -1;
    self->rows = self->columns = 1;
}

// nvinfer property and signal the model watch drives.
struct FakeInfer {
    GstElement parent;
    gchar *engine;
};
struct FakeInferClass {
    GstElementClass parent_class;
};
G_DEFINE_TYPE(FakeInfer, fake_infer, GST_TYPE_ELEMENT)
void fake_infer_set(GObject *object, guint, const GValue *value, GParamSpec *)
{
    auto *self = reinterpret_cast<FakeInfer *>(object);
    g_free(self->engine);
    self->engine = g_value_dup_string(value);
}
void fake_infer_get(GObject *object, guint, GValue *value, GParamSpec *)
{
    g_value_set_string(value, reinterpret_cast<FakeInfer *>(object)->engine);
}
void fake_infer_finalize(GObject *object)
{
    g_free(reinterpret_cast<FakeInfer *>(object)->engine);
    G_OBJECT_CLASS(fake_infer_parent_class)->finalize(object);
}
void fake_infer_class_init(FakeInferClass *klass)
{
    auto *object = G_OBJECT_CLASS(klass);
    object->set_property = fake_infer_set;
    object->get_property = fake_infer_get;
    object->finalize = fake_infer_finalize;
    g_object_class_install_property(
        object, 1,
        g_param_spec_string("model-engine-file", "", "", nullptr, GParamFlags(G_PARAM_READWRITE)));
    g_signal_new("model-updated", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, nullptr, nullptr,
                 nullptr, G_TYPE_NONE, 2, G_TYPE_INT, G_TYPE_STRING);
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "Infer stand-in", "Filter",
                                          "nvinfer model update", "mainstream");
}
void fake_infer_init(FakeInfer *self)
{
    self->engine = nullptr;
}

// A renderer that implements GstVideoOverlay and records the window handle.
struct FakeOverlaySink {
    GstElement parent;
    guintptr handle;
    int exposed;
};
struct FakeOverlaySinkClass {
    GstElementClass parent_class;
};
void fake_overlay_set_handle(GstVideoOverlay *overlay, guintptr handle)
{
    reinterpret_cast<FakeOverlaySink *>(overlay)->handle = handle;
}
void fake_overlay_expose(GstVideoOverlay *overlay)
{
    ++reinterpret_cast<FakeOverlaySink *>(overlay)->exposed;
}
void fake_overlay_iface_init(GstVideoOverlayInterface *iface)
{
    iface->set_window_handle = fake_overlay_set_handle;
    iface->expose = fake_overlay_expose;
}
G_DEFINE_TYPE_WITH_CODE(FakeOverlaySink, fake_overlay_sink, GST_TYPE_ELEMENT,
                        G_IMPLEMENT_INTERFACE(GST_TYPE_VIDEO_OVERLAY, fake_overlay_iface_init))
void fake_overlay_sink_class_init(FakeOverlaySinkClass *klass)
{
    gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(klass), "Overlay sink stand-in",
                                          "Sink/Video", "window handle", "mainstream");
}
void fake_overlay_sink_init(FakeOverlaySink *self)
{
    self->handle = 0;
    self->exposed = 0;
}

void register_stand_ins()
{
    gst_element_register(nullptr, "smfaketiler", GST_RANK_NONE, fake_tiler_get_type());
    gst_element_register(nullptr, "smfakeinfer", GST_RANK_NONE, fake_infer_get_type());
    gst_element_register(nullptr, "smfakeoverlaysink", GST_RANK_NONE, fake_overlay_sink_get_type());
}

// Muxer stand-in: one frame per buffer, with the pad index the test chooses.
GstPadProbeReturn attach_batch(GstPad *, GstPadProbeInfo *info, gpointer pad_index)
{
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->pad_index = GPOINTER_TO_UINT(pad_index);
    frame->source_id = frame->pad_index;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}

// videotestsrc (20 fps, live) -> caps -> identity "tiler" -> fakesink, with
// batch meta for source `pad_index` attached at the caps filter.
void make_counted_pipeline(Pipeline &pipeline, guint pad_index)
{
    pipeline.add("videotestsrc", "src", "is-live", true)
        .add("capsfilter", "caps", "caps", "video/x-raw,width=64,height=48,framerate=20/1")
        .add("identity", "tiler")
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "caps", "tiler", "sink");
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(pipeline["caps"].getGObject()), "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, attach_batch, GUINT_TO_POINTER(pad_index),
                      nullptr);
    gst_object_unref(pad);
}

const std::regex kAsctime(R"([A-Z][a-z]{2} [A-Z][a-z]{2} [ 0-9]\d \d\d:\d\d:\d\d \d{4}\n)");

// --- PerfMonitor ---------------------------------------------------------------
// perf_cb(): "Active sources : N", the header every 20 reports, an asctime
// line, then "**PERF:  " and "%.2f (%.2f)\t" per source.
void perf_print_formats_a_report()
{
    PerfMonitor perf(2, 1, "nvurisrcbin", true);
    auto *report = static_cast<NvDsAppPerfStruct *>(g_malloc0(sizeof(NvDsAppPerfStruct)));
    report->num_instances = 2;
    report->fps[0] = 30.0;
    report->fps_avg[0] = 29.5;
    {
        Capture out;
        perf.print(report);
        const std::string text = out.text();
        const std::regex shape("Active sources : 1\n\n\\*\\*PERF:  FPS 0 \\(Avg\\)\tFPS 1 "
                               "\\(Avg\\)\t\n[^\n]+\n\\*\\*PERF:  30\\.00 \\(29\\.50\\)\t0\\.00 "
                               "\\(0\\.00\\)\t\n");
        CHECK(std::regex_match(text, shape));
        CHECK(std::regex_search(text, kAsctime));
    }
    {
        // The header repeats only every 20th report.
        Capture out;
        for (int i = 0; i < 20; ++i)
            perf.print(report);
        CHECK(count(out.text(), "FPS 0 (Avg)") == 1);
    }
    {
        // nvmultiurisrcbin reports list the active streams by source id and,
        // with show_name, prefix "sensor_id[sensor_name]".
        report->use_nvmultiurisrcbin = TRUE;
        report->stream_name_display = TRUE;
        report->active_source_size = 1;
        report->source_detail[0].source_id = 1;
        report->source_detail[0].sensor_id = "cam-1";
        report->source_detail[0].sensor_name = "Gate";
        report->fps[1] = 12.0;
        report->fps_avg[1] = 11.25;
        Capture out;
        perf.print(report);
        const std::string text = out.text();
        CHECK(text.find("Active sources : 1\n") == 0);
        CHECK(text.find("**PERF:  \ncam-1[Gate] 12.00 (11.25)\t\n") != std::string::npos);
        report->stream_name_display = FALSE;
        Capture plain;
        perf.print(report);
        CHECK(plain.text().find("**PERF:  \n12.00 (11.25)\t\n") != std::string::npos);
    }
    {
        Capture out;
        perf.print(nullptr);  // no report, no output
        CHECK(out.text().empty());
    }
    g_free(report);
}

// The fps of the last "**PERF:  fps (avg)" row, or -1 without one.
double last_fps(const std::string &text)
{
    const std::regex row(R"(\*\*PERF:  (\d+\.\d\d) \((\d+\.\d\d)\)\t\n)");
    double fps = -1.0;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), row);
         it != std::sregex_iterator(); ++it)
        fps = std::stod((*it)[1]);
    return fps;
}

void perf_measures_frames_on_the_pad()
{
    Pipeline pipeline("perf");
    make_counted_pipeline(pipeline, 0);
    PerfMonitor perf(1, 1, "nvurisrcbin", true);
    Capture out;
    perf.apply(pipeline["tiler"], "sink");
    pipeline.start();
    CHECK(eventually([&] { return count(out.text(), "Active sources : ") >= 2; }, 4000ms));
    const std::string running = out.text();
    // 20 fps live source, one-second interval.
    const double fps = last_fps(running);
    CHECK(fps >= 10.0 && fps <= 30.0);
    CHECK(running.find("Active sources : 1\n") != std::string::npos);

    // pause_perf_measurement(): no more reports until resume.
    perf.pause();
    const size_t paused_at = out.text().size();
    std::this_thread::sleep_for(1600ms);
    CHECK(out.text().size() == paused_at);
    perf.resume();
    CHECK(eventually([&] { return out.text().size() > paused_at; }, 2500ms));
    perf.resume();  // resuming a running monitor changes nothing
    pipeline.stop();
}

void perf_without_batch_meta_counts_nothing()
{
    Pipeline pipeline("perf-nometa");
    pipeline.add("videotestsrc", "src", "is-live", true)
        .add("identity", "tiler")
        .add("fakesink", "sink", "sync", false);
    pipeline.link("src", "tiler", "sink");
    PerfMonitor perf(1, 1, "nvurisrcbin", false);
    Capture out;
    perf.apply(pipeline["tiler"], "sink");
    pipeline.start();
    CHECK(eventually([&] { return count(out.text(), "Active sources : ") >= 1; }, 2500ms));
    pipeline.stop();
    CHECK(out.text().find("Active sources : 0\n") != std::string::npos);
    CHECK(last_fps(out.text()) == 0.0);
}

void perf_tracks_dynamic_streams()
{
    Pipeline pipeline("perf-dynamic");
    make_counted_pipeline(pipeline, 3);
    PerfMonitor perf(4, 1, "nvmultiurisrcbin", true);
    Capture out;
    perf.apply(pipeline["tiler"], "sink");
    perf.addStream(3, "file:///a.mp4", "cam-3", "Front");
    pipeline.start();
    CHECK(
        eventually([&] { return out.text().find("cam-3[Front] ") != std::string::npos; }, 2500ms));
    CHECK(out.text().find("FPS 3 (Avg)") != std::string::npos);
    perf.removeStream(3);
    perf.removeStream(42);  // unknown streams are ignored
    const size_t removed_at = out.text().size();
    CHECK(
        eventually([&] { return count(out.text().substr(removed_at), "**PERF:  ") >= 1; }, 2500ms));
    CHECK(out.text().substr(removed_at).find("cam-3") == std::string::npos);
    pipeline.stop();
}

void perf_ignores_out_of_range_sources()
{
    // Pad indices beyond MAX_SOURCE_BINS are not counted.
    Pipeline pipeline("perf-range");
    make_counted_pipeline(pipeline, MAX_SOURCE_BINS + 5);
    PerfMonitor perf(1, 1, "nvurisrcbin", true);
    Capture out;
    perf.apply(pipeline["tiler"], "src");
    perf.apply(pipeline["tiler"], "sink");  // a second apply moves the probe
    pipeline.start();
    CHECK(eventually([&] { return count(out.text(), "Active sources : ") >= 2; }, 3500ms));
    pipeline.stop();
    CHECK(out.text().find("Active sources : 1") == std::string::npos);
}

void perf_without_interval_reports_nothing()
{
    Pipeline pipeline("perf-zero");
    make_counted_pipeline(pipeline, 0);
    PerfMonitor perf(1, 0, "nvurisrcbin", true);
    Capture out;
    Capture err(STDERR_FILENO);
    perf.apply(pipeline["tiler"], "sink");
    pipeline.start();
    std::this_thread::sleep_for(500ms);
    pipeline.stop();
    CHECK(out.text().find("**PERF") == std::string::npos);
    CHECK(err.text().find("interval") != std::string::npos);
}

void perf_apply_needs_the_pad()
{
    Pipeline pipeline("perf-pad");
    pipeline.add("identity", "tiler");
    PerfMonitor perf(1, 1, "nvurisrcbin");
    bool thrown = false;
    try {
        perf.apply(pipeline["tiler"], "nope");
    }
    catch (const std::runtime_error &) {
        thrown = true;
    }
    CHECK(thrown);
}

// --- Pipeline::startRTSP --------------------------------------------------------
uint16_t free_port(int type)
{
    const int fd = socket(AF_INET, type, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr);
    socklen_t len = sizeof addr;
    getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len);
    close(fd);
    return ntohs(addr.sin_port);
}

// Sends one RTSP request and returns the reply ("" if the connection is
// refused or nothing answers).
std::string rtsp_reply(uint16_t port, const std::string &method, const std::string &path)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    timeval timeout{3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string status;
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0) {
        const std::string request = method + " rtsp://127.0.0.1:" + std::to_string(port) + path +
                                    " RTSP/1.0\r\nCSeq: 1\r\n\r\n";
        if (send(fd, request.data(), request.size(), 0) == ssize_t(request.size())) {
            char reply[4096];
            ssize_t n;
            // Header and body may arrive apart; stop once the body is in.
            while ((n = recv(fd, reply, sizeof reply, 0)) > 0) {
                status.append(reply, size_t(n));
                const auto end = status.find("\r\n\r\n");
                const auto length = status.find("Content-Length: ");
                if (end != std::string::npos &&
                    (length == std::string::npos ||
                     status.size() >= end + 4 + std::stoul(status.substr(length + 16))))
                    break;
            }
        }
    }
    close(fd);
    return status;
}

std::string rtsp_status(uint16_t port, const std::string &method, const std::string &path)
{
    const std::string reply = rtsp_reply(port, method, path);
    return reply.substr(0, reply.find("\r\n"));
}

// Sends H.264 RTP packets (payload 96) to udp_port while alive, as the
// pipeline's udpsink would: the shared media prepares only once data flows.
class RtpFeed {
  public:
    explicit RtpFeed(uint16_t udp_port)
        : thread_([this, udp_port] {
              const int fd = socket(AF_INET, SOCK_DGRAM, 0);
              sockaddr_in addr{};
              addr.sin_family = AF_INET;
              addr.sin_port = htons(udp_port);
              addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
              for (uint16_t seq = 0; !stop_; ++seq) {
                  unsigned char packet[16] = {0x80,
                                              0x80 | 96,
                                              uint8_t(seq >> 8),
                                              uint8_t(seq),
                                              0,
                                              0,
                                              0,
                                              0,
                                              0,
                                              0,
                                              0x12,
                                              0x34,
                                              0x65,
                                              0x88,
                                              0x80,
                                              0};
                  sendto(fd, packet, sizeof packet, 0, reinterpret_cast<sockaddr *>(&addr),
                         sizeof addr);
                  std::this_thread::sleep_for(20ms);
              }
              close(fd);
          })
    {
    }
    ~RtpFeed()
    {
        stop_ = true;
        thread_.join();
    }

  private:
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

void start_rtsp_serves_ds_test()
{
    const uint16_t port = free_port(SOCK_STREAM);
    const uint16_t udp = free_port(SOCK_DGRAM);
    {
        Pipeline pipeline("rtsp");
        Capture out;
        const uint32_t id = pipeline.startRTSP(port, udp);
        CHECK(id != 0);
        CHECK(out.text().find("\n *** DeepStream: Launched RTSP Streaming at rtsp://localhost:" +
                              std::to_string(port) + "/ds-test ***\n\n") != std::string::npos);
        CHECK(rtsp_status(port, "OPTIONS", "/ds-test") == "RTSP/1.0 200 OK");
        CHECK(rtsp_status(port, "DESCRIBE", "/not-mounted") == "RTSP/1.0 404 Not Found");
        // The media re-serves H.264 RTP (payload 96) from the UDP port.
        RtpFeed feed(udp);
        const std::string sdp = rtsp_reply(port, "DESCRIBE", "/ds-test");
        CHECK(sdp.find("RTSP/1.0 200 OK") == 0);
        CHECK(sdp.find("a=rtpmap:96 H264/90000") != std::string::npos);

        // A port that is already served cannot start a second server.
        Pipeline other("rtsp-busy");
        CHECK(other.startRTSP(port, udp, 1 << 20) == 0);
        CHECK(rtsp_status(port, "OPTIONS", "/ds-test") == "RTSP/1.0 200 OK");

        // Keep one connected RTSP client open across ~Pipeline so the server
        // disconnects active clients during teardown.
        int keep_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (keep_fd >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(port);
            if (::connect(keep_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
                const std::string req = "OPTIONS rtsp://127.0.0.1:" + std::to_string(port) +
                                        "/ds-test RTSP/1.0\r\nCSeq: 1\r\n\r\n";
                (void)::send(keep_fd, req.data(), req.size(), 0);
                char buf[256];
                (void)::recv(keep_fd, buf, sizeof(buf), 0);
            }
        }
        // Destroy pipeline while keep_fd is still connected, then close keep_fd.
        {
            Pipeline *p = new Pipeline("rtsp-active-client");
            const uint16_t p2 = free_port(SOCK_STREAM);
            const uint16_t u2 = free_port(SOCK_DGRAM);
            if (p->startRTSP(p2, u2) != 0) {
                int cfd = ::socket(AF_INET, SOCK_STREAM, 0);
                if (cfd >= 0) {
                    sockaddr_in a2{};
                    a2.sin_family = AF_INET;
                    a2.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                    a2.sin_port = htons(p2);
                    if (::connect(cfd, reinterpret_cast<sockaddr *>(&a2), sizeof(a2)) == 0) {
                        const std::string req = "OPTIONS rtsp://127.0.0.1:" + std::to_string(p2) +
                                                "/ds-test RTSP/1.0\r\nCSeq: 1\r\n\r\n";
                        (void)::send(cfd, req.data(), req.size(), 0);
                        char buf[256];
                        (void)::recv(cfd, buf, sizeof(buf), 0);
                    }
                    delete p;
                    ::close(cfd);
                    p = nullptr;
                }
            }
            delete p;
        }
        if (keep_fd >= 0)
            ::close(keep_fd);
    }
    // The server ends with its pipeline.
    CHECK(rtsp_status(port, "OPTIONS", "/ds-test").empty());
    delete new PerfMonitor(1, 1, "nvurisrcbin", false);

    // An H.265 encoder or payloader in the pipeline makes the media H.265.
    const uint16_t port265 = free_port(SOCK_STREAM);
    Pipeline hevc("rtsp-h265");
    hevc.add("rtph265pay", "pay");
    const uint16_t udp265 = free_port(SOCK_DGRAM);
    CHECK(hevc.startRTSP(port265, udp265) != 0);
    RtpFeed feed(udp265);
    CHECK(rtsp_reply(port265, "DESCRIBE", "/ds-test").find("a=rtpmap:96 H265/90000") !=
          std::string::npos);
}

// --- NvDsModelEngineWatchOTFTrigger ----------------------------------------------
std::string engine_of(Element &element)
{
    std::string value;
    gchar *raw = nullptr;
    g_object_get(element.getGObject(), "model-engine-file", &raw, nullptr);
    if (raw)
        value = raw;
    g_free(raw);
    return value;
}

void write_file(const std::string &path, const char *text)
{
    FILE *file = std::fopen(path.c_str(), "w");
    std::fputs(text, file);
    std::fclose(file);
}

void model_watch_reloads_engine(const std::string &directory)
{
    const std::string engine = directory + "/model.engine";
    write_file(engine, "v1");
    Pipeline pipeline("otf");
    pipeline.add("smfakeinfer", "pgie");
    Element &pgie = pipeline["pgie"];
    NvDsModelEngineWatchOTFTrigger trigger(&pgie, engine);
    Capture out;
    CHECK(trigger.start() && trigger.started);
    CHECK(trigger.start());  // already watching

    // Other files in the directory do not trigger an update.
    write_file(directory + "/other.engine", "x");
    std::this_thread::sleep_for(400ms);
    CHECK(engine_of(pgie).empty());

    // Rewriting the engine file (IN_CLOSE_WRITE) sets model-engine-file.
    write_file(engine, "v2");
    CHECK(eventually([&] { return engine_of(pgie) == engine; }));
    CHECK(out.text().find("New Model Update Request pgie ----> " + engine) != std::string::npos);

    // nvinfer's "model-updated" signal reports the result.
    g_signal_emit_by_name(pgie.getGObject(), "model-updated", 0, engine.c_str());
    CHECK(out.text().find("Model Update Status: Updated model : " + engine + ", OTATime = ") !=
          std::string::npos);
    CHECK(out.text().find(" ms, result: ok \n") != std::string::npos);
    g_signal_emit_by_name(pgie.getGObject(), "model-updated", 1, engine.c_str());
    CHECK(out.text().find(" ms, result: failed \n") != std::string::npos);

    // An atomic replace (rename onto the file, IN_MOVED_TO) also updates.
    g_object_set(pgie.getGObject(), "model-engine-file", "", nullptr);
    write_file(directory + "/model.engine.tmp", "v3");
    std::rename((directory + "/model.engine.tmp").c_str(), engine.c_str());
    CHECK(eventually([&] { return engine_of(pgie) == engine; }));

    CHECK(trigger.stop() && !trigger.started);
    g_object_set(pgie.getGObject(), "model-engine-file", "", nullptr);
    write_file(engine, "v4");
    std::this_thread::sleep_for(400ms);
    CHECK(engine_of(pgie).empty());  // no watch after stop
    CHECK(trigger.stop());           // stopping twice is harmless

    // Restarting after stop watches again.
    CHECK(trigger.start());
    write_file(engine, "v5");
    CHECK(eventually([&] { return engine_of(pgie) == engine; }));
    trigger.stop();
    std::remove((directory + "/other.engine").c_str());
    std::remove(engine.c_str());
}

void model_watch_rejects_missing_paths(const std::string &directory)
{
    Pipeline pipeline("otf-missing");
    pipeline.add("smfakeinfer", "pgie");
    Capture err(STDERR_FILENO);
    NvDsModelEngineWatchOTFTrigger missing(&pipeline["pgie"], directory + "/no/such/dir/m.engine");
    CHECK(!missing.start());
    NvDsModelEngineWatchOTFTrigger empty(&pipeline["pgie"], "");
    CHECK(!err.text().empty());  // a path that cannot be watched is logged
    CHECK(!empty.start());       // no engine configured: nothing to watch
    // An element without model-engine-file is reported, not crashed on.
    pipeline.add("identity", "plain");
    const std::string engine = directory + "/plain.engine";
    write_file(engine, "v1");
    NvDsModelEngineWatchOTFTrigger plain(&pipeline["plain"], engine);
    CHECK(plain.start());
    write_file(engine, "v2");
    CHECK(eventually([&] { return err.text().find("model-engine-file") != std::string::npos; }));
    plain.stop();
    std::remove(engine.c_str());

    // A bare file name is watched in the working directory.
    {
        char cwd[4096];
        CHECK(getcwd(cwd, sizeof cwd) != nullptr);
        CHECK(chdir(directory.c_str()) == 0);
        NvDsModelEngineWatchOTFTrigger relative(&pipeline["pgie"], "relative.engine");
        CHECK(relative.start());
        write_file("relative.engine", "v1");
        CHECK(eventually([&] { return engine_of(pipeline["pgie"]) == "relative.engine"; }));
        relative.stop();
        std::remove("relative.engine");
        CHECK(chdir(cwd) == 0);
    }

    // inotify refusals are reported and leave the trigger stopped.
    NvDsModelEngineWatchOTFTrigger refused(&pipeline["pgie"], directory + "/m.engine");
    g_fail_inotify_init = true;
    CHECK(!refused.start() && !refused.started);
    g_fail_inotify_init = false;
    g_fail_inotify_watch = true;
    CHECK(!refused.start() && !refused.started);
    g_fail_inotify_watch = false;
    CHECK(err.text().find("inotify") != std::string::npos);
}

// A soft-linked engine (a Kubernetes config map) is replaced by swapping the
// directory's "..data" link: ota_handler_thread() reloads on that rename.
void model_watch_follows_config_map_swap(const std::string &directory)
{
    const std::string real = directory + "/real.engine";
    const std::string link = directory + "/linked.engine";
    write_file(real, "v1");
    CHECK(symlink(real.c_str(), link.c_str()) == 0);
    Pipeline pipeline("otf-link");
    pipeline.add("smfakeinfer", "pgie");
    NvDsModelEngineWatchOTFTrigger trigger(&pipeline["pgie"], link);
    Capture out;
    CHECK(trigger.start());
    CHECK(symlink(real.c_str(), (directory + "/..data_tmp").c_str()) == 0);
    std::rename((directory + "/..data_tmp").c_str(), (directory + "/..data").c_str());
    CHECK(eventually([&] { return engine_of(pipeline["pgie"]) == link; }));
    trigger.stop();
    std::remove((directory + "/..data").c_str());
    std::remove(link.c_str());
    std::remove(real.c_str());
}

// --- NvDsTilerEventHandler: terminal keys ------------------------------------------
struct StdinPipe {
    int saved;
    int write_end;
    StdinPipe()
    {
        int fds[2];
        CHECK(pipe(fds) == 0);
        saved = dup(STDIN_FILENO);
        dup2(fds[0], STDIN_FILENO);
        close(fds[0]);
        write_end = fds[1];
    }
    void type(const char *keys) const
    {
        CHECK(write(write_end, keys, std::strlen(keys)) == ssize_t(std::strlen(keys)));
    }
    void close_input()
    {
        if (write_end >= 0)
            close(write_end);
        write_end = -1;
    }
    ~StdinPipe()
    {
        close_input();
        dup2(saved, STDIN_FILENO);
        close(saved);
    }
};

int show_source(Element &tiler)
{
    gint value = 0;
    g_object_get(tiler.getGObject(), "show-source", &value, nullptr);
    return value;
}

void tiler_keyboard_selects_sources()
{
    Pipeline pipeline("tiler-keys");
    pipeline.add("smfaketiler", "tiler", "rows", 2U, "columns", 2U)
        .add("identity", "osd")
        .add("fakesink", "sink");
    std::mutex keys_mutex;
    std::string keys;
    pipeline.install([&](Pipeline &, int key) {
        std::lock_guard<std::mutex> lock(keys_mutex);
        keys += char(key);
    });
    auto seen = [&] {
        std::lock_guard<std::mutex> lock(keys_mutex);
        return keys;
    };
    StdinPipe input;
    Capture out;
    NvDsTilerEventHandler handler(&pipeline["tiler"], &pipeline["osd"], &pipeline["sink"]);
    CHECK(handler.start() && handler.started);
    CHECK(handler.start());  // already started

    // p, r and q reach the pipeline's keyboard listener.
    input.type("p");
    CHECK(eventually([&] { return seen() == "p"; }));
    input.type("r");
    CHECK(eventually([&] { return seen() == "pr"; }));

    // h prints the runtime commands.
    input.type("h");
    CHECK(eventually([&] { return out.text().find("Runtime commands:") != std::string::npos; }));

    // z, row, column selects a source: 2 columns, row 1, column 1 -> source 3.
    input.type("z11");
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == 3; }));
    CHECK(handler.active_source_index == 3);
    CHECK(out.text().find("--selecting source --") != std::string::npos);
    CHECK(out.text().find("--selecting source  row 1--") != std::string::npos);
    CHECK(out.text().find("--selecting source  col 1 sou=3--") != std::string::npos);

    // z again goes back to the tiled view.
    input.type("z");
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == -1; }));
    CHECK(eventually([&] { return out.text().find("--tiled mode --") != std::string::npos; }));
    CHECK(handler.active_source_index == -1);

    // Rows and columns outside the grid are refused and re-entered.
    input.type("z5");
    CHECK(eventually([&] {
        return out.text().find("--selected source  row 5 out of bound, reenter") !=
               std::string::npos;
    }));
    input.type("17");
    CHECK(eventually([&] {
        return out.text().find("--selected source  col 7 out of bound, reenter") !=
               std::string::npos;
    }));
    input.type("0");
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == 2; }));
    input.type("z");
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == -1; }));
    CHECK(seen() == "pr");  // selection keys are consumed by the tiler

    // set_active_source() shows one source; -1 restores the tiled view.
    handler.set_active_source(1);
    CHECK(show_source(pipeline["tiler"]) == 1 && handler.active_source_index == 1);
    handler.set_active_source(-1);
    CHECK(show_source(pipeline["tiler"]) == -1 && handler.active_source_index == -1);

    // Idle input keeps the thread waiting; end of input stops it and stop()
    // then returns at once.
    std::this_thread::sleep_for(300ms);
    input.close_input();
    CHECK(handler.stop() && !handler.started);
    CHECK(handler.stop());
}

void tiler_without_window_or_terminal()
{
    // The renderer is not a video overlay: no window is needed and none is made.
    Pipeline pipeline("tiler-headless");
    pipeline.add("identity", "tiler").add("identity", "osd").add("fakesink", "sink");
    NvDsTilerEventHandler handler(&pipeline["tiler"], &pipeline["osd"], &pipeline["sink"]);
    CHECK(!handler.create_x_window());
    handler.destroy_x_window();  // nothing to destroy
    StdinPipe input;
    CHECK(handler.start() && handler.started);
    input.type("zp");  // a tiler without show-source ignores selection keys
    input.close_input();
    CHECK(handler.stop() && !handler.started);
    handler.set_active_source(0);  // no show-source property: only the index
    CHECK(handler.active_source_index == 0);

    // A tiler outside any pipeline has no keyboard listener to reach.
    Element loose("identity", "loose-tiler");
    NvDsTilerEventHandler orphan(&loose, nullptr, nullptr);
    StdinPipe keys;
    CHECK(orphan.start());
    keys.type("p");
    std::this_thread::sleep_for(200ms);
    keys.close_input();
    CHECK(orphan.stop());
}

// changemode() of deepstream-app: on a terminal, keys arrive without Enter
// while the handler runs, and the terminal mode is restored by stop().
void tiler_terminal_mode()
{
    int master = -1, slave = -1;
    CHECK(openpty(&master, &slave, nullptr, nullptr, nullptr) == 0);
    const int saved = dup(STDIN_FILENO);
    dup2(slave, STDIN_FILENO);
    Pipeline pipeline("tiler-tty");
    pipeline.add("identity", "tiler").add("identity", "osd").add("fakesink", "sink");
    std::atomic<int> last_key{0};
    pipeline.install([&](Pipeline &, int key) { last_key = key; });
    NvDsTilerEventHandler handler(&pipeline["tiler"], &pipeline["osd"], &pipeline["sink"]);
    struct termios mode;
    tcgetattr(slave, &mode);
    CHECK(mode.c_lflag & ICANON);
    CHECK(handler.start());
    tcgetattr(slave, &mode);
    CHECK(!(mode.c_lflag & ICANON));
    CHECK(write(master, "q", 1) == 1);  // no newline needed
    CHECK(eventually([&] { return last_key == 'q'; }));
    CHECK(handler.stop());
    tcgetattr(slave, &mode);
    CHECK(mode.c_lflag & ICANON);
    dup2(saved, STDIN_FILENO);
    close(saved);
    close(slave);
    close(master);
}

// --- NvDsTilerEventHandler: X window -------------------------------------------------
#ifdef SM_TEST_HAVE_X11
// Interposed Xlib: the library under test resolves these symbols from the
// executable. Events are replayed from a queue; calls are recorded.
struct FakeX {
    std::mutex mutex;
    bool open = true;
    int opened = 0, closed = 0, destroyed = 0, mapped = 0;
    unsigned int width = 0, height = 0;
    long mask = 0;
    std::string title;
    std::deque<XEvent> events;
} g_x;
Display *const kDisplay = reinterpret_cast<Display *>(0x5d15);
const Window kWindow = 0x77;
const Atom kDelete = 0x99;
}  // namespace

extern "C" {
Display *XOpenDisplay(const char *)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    ++g_x.opened;
    return g_x.open ? kDisplay : nullptr;
}
int XCloseDisplay(Display *)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    ++g_x.closed;
    return 0;
}
Window XDefaultRootWindow(Display *)
{
    return 1;
}
Window XCreateSimpleWindow(Display *, Window, int, int, unsigned int width, unsigned int height,
                           unsigned int, unsigned long, unsigned long)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    g_x.width = width;
    g_x.height = height;
    return kWindow;
}
int XStoreName(Display *, Window, const char *name)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    g_x.title = name;
    return 1;
}
int XSelectInput(Display *, Window, long mask)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    g_x.mask = mask;
    return 1;
}
Atom XInternAtom(Display *, const char *, Bool)
{
    return kDelete;
}
Status XSetWMProtocols(Display *, Window, Atom *, int)
{
    return 1;
}
int XMapRaised(Display *, Window)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    ++g_x.mapped;
    return 1;
}
int XSync(Display *, Bool)
{
    return 1;
}
int XFlush(Display *)
{
    return 1;
}
int XPending(Display *)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    return int(g_x.events.size());
}
int XNextEvent(Display *, XEvent *event)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    *event = g_x.events.front();
    g_x.events.pop_front();
    return 0;
}
Status XGetWindowAttributes(Display *, Window, XWindowAttributes *attributes)
{
    std::memset(attributes, 0, sizeof *attributes);
    attributes->width = 640;
    attributes->height = 480;
    return 1;
}
KeyCode XKeysymToKeycode(Display *, KeySym keysym)
{
    return KeyCode(keysym & 0xff);
}
int XDestroyWindow(Display *, Window)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    ++g_x.destroyed;
    return 1;
}
}

namespace {
void queue_event(const XEvent &event)
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    g_x.events.push_back(event);
}
void click(unsigned int button, int x, int y)
{
    XEvent event{};
    event.xbutton.type = ButtonPress;
    event.xbutton.window = kWindow;
    event.xbutton.button = button;
    event.xbutton.x = x;
    event.xbutton.y = y;
    queue_event(event);
}
void press(KeySym keysym)
{
    XEvent event{};
    event.xkey.type = KeyPress;
    event.xkey.window = kWindow;
    event.xkey.keycode = keysym & 0xff;
    queue_event(event);
}
bool drained()
{
    std::lock_guard<std::mutex> lock(g_x.mutex);
    return g_x.events.empty();
}

void tiler_x_window_events()
{
    Pipeline pipeline("tiler-x");
    pipeline.add("smfaketiler", "tiler", "rows", 2U, "columns", 2U, "width", 960U, "height", 540U)
        .add("identity", "osd")
        .add("smfakeoverlaysink", "sink");
    std::mutex keys_mutex;
    std::string keys;
    pipeline.install([&](Pipeline &, int key) {
        std::lock_guard<std::mutex> lock(keys_mutex);
        keys += char(key);
    });
    auto seen = [&] {
        std::lock_guard<std::mutex> lock(keys_mutex);
        return keys;
    };
    auto *sink = reinterpret_cast<FakeOverlaySink *>(pipeline["sink"].getGObject());
    StdinPipe input;
    input.close_input();  // no terminal: only the window delivers keys

    // No X display: a clean no-op with a log line.
    {
        g_x.open = false;
        Capture err(STDERR_FILENO);
        NvDsTilerEventHandler handler(&pipeline["tiler"], &pipeline["osd"], &pipeline["sink"]);
        CHECK(handler.start() && handler.started);
        CHECK(handler.display == nullptr && handler.window == 0 && sink->handle == 0);
        CHECK(err.text().find("Could not open X Display") != std::string::npos);
        CHECK(handler.stop());
        g_x.open = true;
    }

    NvDsTilerEventHandler handler(&pipeline["tiler"], &pipeline["osd"], &pipeline["sink"]);
    CHECK(handler.start());
    // The window is sized from the tiler and handed to the renderer.
    CHECK(handler.display == kDisplay && handler.window == kWindow);
    CHECK(sink->handle == kWindow && sink->exposed >= 1);
    CHECK(g_x.width == 960 && g_x.height == 540 && g_x.mapped == 1);
    CHECK((g_x.mask & ButtonPressMask) && (g_x.mask & KeyPressMask));

    // Left click on a tile shows it: (500, 400) of 640x480 -> column 1, row 1.
    click(Button1, 500, 400);
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == 3; }));
    CHECK(handler.active_source_index == 3);
    // Left click while one source is shown changes nothing.
    click(Button1, 10, 10);
    CHECK(eventually(drained));
    std::this_thread::sleep_for(100ms);
    CHECK(show_source(pipeline["tiler"]) == 3);
    // Right click goes back to the tiled view.
    click(Button3, 10, 10);
    CHECK(eventually([&] { return show_source(pipeline["tiler"]) == -1; }));
    CHECK(handler.active_source_index == -1);

    // P, R and Q reach the keyboard listener.
    press(XK_P);
    press(XK_R);
    press(XK_Q);
    CHECK(eventually([&] { return seen() == "prq"; }));
    // Closing the window quits.
    XEvent close{};
    close.xclient.type = ClientMessage;
    close.xclient.window = kWindow;
    close.xclient.format = 32;
    close.xclient.data.l[0] = long(kDelete);
    queue_event(close);
    CHECK(eventually([&] { return seen() == "prqq"; }));

    // With mouse handling off, clicks are ignored.
    handler.handle_mouse_events_ = false;
    click(Button1, 500, 400);
    CHECK(eventually(drained));
    std::this_thread::sleep_for(100ms);
    CHECK(show_source(pipeline["tiler"]) == -1);

    CHECK(handler.create_x_window());  // the window already exists
    CHECK(g_x.mapped == 1);
    // The event thread ends when the window goes away under it.
    handler.destroy_x_window();
    std::this_thread::sleep_for(150ms);
    CHECK(handler.stop() && !handler.started);
    CHECK(g_x.destroyed == 1 && g_x.closed == 1 && handler.display == nullptr);
}
#endif

// --- Object::type ---------------------------------------------------------------------
void object_type_is_the_gobject_type()
{
    // object.hpp: "Return the object's type id"; every Object wraps a GstObject.
    CHECK(Object::type() == GST_TYPE_OBJECT);
    Element element("identity", "typed");
    CHECK(g_type_is_a(G_OBJECT_TYPE(element.getGObject()), Object::type()));
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    register_stand_ins();
    std::signal(SIGALRM, [](int) {
        std::fprintf(stderr, "watchdog: a contract section did not return\n");
        std::_Exit(3);
    });
    alarm(150);
    char directory[] = "/tmp/sm-runtime-XXXXXX";
    if (!mkdtemp(directory))
        return 2;
    const std::string dir = directory;
    section("perf_print_formats_a_report", [] { perf_print_formats_a_report(); });
    section("perf_measures_frames_on_the_pad", [] { perf_measures_frames_on_the_pad(); });
    section("perf_without_batch_meta_counts_nothing",
            [] { perf_without_batch_meta_counts_nothing(); });
    section("perf_tracks_dynamic_streams", [] { perf_tracks_dynamic_streams(); });
    section("perf_ignores_out_of_range_sources", [] { perf_ignores_out_of_range_sources(); });
    section("perf_without_interval_reports_nothing",
            [] { perf_without_interval_reports_nothing(); });
    section("perf_apply_needs_the_pad", [] { perf_apply_needs_the_pad(); });
    section("start_rtsp_serves_ds_test", [] { start_rtsp_serves_ds_test(); });
    section("model_watch_reloads_engine", [&] { model_watch_reloads_engine(dir); });
    section("model_watch_rejects_missing_paths", [&] { model_watch_rejects_missing_paths(dir); });
    section("model_watch_follows_config_map_swap",
            [&] { model_watch_follows_config_map_swap(dir); });
    section("tiler_keyboard_selects_sources", [] { tiler_keyboard_selects_sources(); });
    section("tiler_without_window_or_terminal", [] { tiler_without_window_or_terminal(); });
    section("tiler_terminal_mode", [] { tiler_terminal_mode(); });
#ifdef SM_TEST_HAVE_X11
    section("tiler_x_window_events", [] { tiler_x_window_events(); });
#endif
    section("object_type_is_the_gobject_type", [] { object_type_is_the_gobject_type(); });
    rmdir(directory);
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
