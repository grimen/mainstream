// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Service Maker runtime helpers: PerfMonitor, the model-engine watch and the
// tiler event handler. Their behaviour follows the Apache DeepStream
// reference apps that Service Maker mirrors:
//  - PerfMonitor: src/apps/common/src/deepstream_perf.c (probe, interval
//    report, pause/resume) and perf_cb() in
//    src/apps/sample_apps/deepstream-test5/deepstream_test5_app_main.c
//    (printed report).
//  - NvDsModelEngineWatchOTFTrigger: ota_handler_thread(), apply_ota() and
//    infer_model_updated_cb() in deepstream_test5_app_main.c.
//  - NvDsTilerEventHandler: event_thread_func(), nvds_x_event_thread() and
//    the window set-up in main() of
//    src/apps/sample_apps/deepstream-app/deepstream_app_main.c.
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <libgen.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/video/videooverlay.h>
#include "deepstream_perf.h"
#include "gstnvdsmeta.h"
#include "pipeline.hpp"
#include "lib/perf_monitor.hpp"
#include "lib/model_engine_watch_otf_trigger.hpp"
#include "tiler_event_handler.hpp"
#include "runtime_internal.hpp"
#ifdef NVDS_SERVICE_MAKER_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#endif

namespace deepstream {
namespace {
// The header flags are plain bools shared with worker threads.
bool load_flag(const bool &flag)
{
    return __atomic_load_n(&flag, __ATOMIC_ACQUIRE);
}
void store_flag(bool &flag, bool value)
{
    __atomic_store_n(&flag, value, __ATOMIC_RELEASE);
}

bool has_property(GObject *object, const char *name)
{
    return object && g_object_class_find_property(G_OBJECT_GET_CLASS(object), name);
}

// --- PerfMonitor ---------------------------------------------------------------
struct StreamInfo {
    std::string uri, sensor_id, sensor_name;
};

struct PerfState {
    std::mutex lock;
    std::condition_variable wake;
    bool stop = true;  // enable_perf_measurement() starts stopped, then resumes
    bool shutdown = false;
    uint64_t generation = 0;
    bool multi = false;
    bool show_name = true;
    guint num_instances = 0;
    gulong interval_ms = 0;
    std::vector<NvDsInstancePerfStruct> instances =
        std::vector<NvDsInstancePerfStruct>(MAX_SOURCE_BINS);
    std::map<uint32_t, StreamInfo> streams;
    std::vector<StreamInfo> reported;  // owns the strings of the last report
    GstPad *pad = nullptr;
    gulong probe = 0;
    std::thread timer;
    std::mutex print_lock;
    guint header_print_cnt = 0;
};

using PerfHandle = std::shared_ptr<PerfState>;

PerfState &state_of(void *priv)
{
    return **static_cast<PerfHandle *>(priv);
}

// sink_bin_buf_probe(): count frames per pad index.
GstPadProbeReturn perf_probe(GstPad *, GstPadProbeInfo *info, gpointer data)
{
    auto &state = **static_cast<PerfHandle *>(data);
    NvDsBatchMeta *batch_meta = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    // As sink_bin_buf_probe(): a paused monitor costs the streaming thread
    // one flag read, no lock.
    if (!batch_meta || load_flag(state.stop))
        return GST_PAD_PROBE_OK;
    std::lock_guard<std::mutex> guard(state.lock);
    for (NvDsMetaList *l = batch_meta->frame_meta_list; l; l = l->next) {
        const auto *frame = static_cast<NvDsFrameMeta *>(l->data);
        if (frame->pad_index >= MAX_SOURCE_BINS)
            continue;
        NvDsInstancePerfStruct &instance = state.instances[frame->pad_index];
        gettimeofday(&instance.last_fps_time, nullptr);
        if (instance.start_fps_time.tv_sec == 0 && instance.start_fps_time.tv_usec == 0)
            instance.start_fps_time = instance.last_fps_time;
        else
            instance.buffer_cnt++;
    }
    return GST_PAD_PROBE_OK;
}

double seconds(const timeval &value)
{
    return value.tv_sec + value.tv_usec / 1000000.0;
}

// perf_measurement_callback(): one interval's report. Called with the lock.
void measure(PerfState &state, NvDsAppPerfStruct &report)
{
    std::vector<guint> ids;
    report.use_nvmultiurisrcbin = state.multi;
    report.stream_name_display = state.show_name;
    report.num_instances = state.num_instances;
    if (!state.multi) {
        for (guint i = 0; i < state.num_instances; i++)
            ids.push_back(i);
    }
    else {
        state.reported.clear();
        for (const auto &stream : state.streams)
            state.reported.push_back(stream.second);
        guint j = 0;
        for (const auto &stream : state.streams) {
            NvDsAppSourceDetail &detail = report.source_detail[j];
            detail.source_id = stream.first;
            detail.stream_name = const_cast<char *>(state.reported[j].uri.c_str());
            detail.sensor_id = state.reported[j].sensor_id.c_str();
            detail.sensor_name = state.reported[j].sensor_name.c_str();
            if (stream.first < MAX_SOURCE_BINS)
                ids.push_back(stream.first);
            ++j;
        }
        report.active_source_size = j;
    }
    timeval now;
    gettimeofday(&now, nullptr);
    for (const guint i : ids) {
        NvDsInstancePerfStruct &instance = state.instances[i];
        const guint buffer_cnt = instance.buffer_cnt;
        instance.buffer_cnt = 0;
        const double elapsed =
            seconds(instance.total_fps_time) + seconds(now) - seconds(instance.start_fps_time);
        instance.total_buffer_cnt += buffer_cnt;
        report.fps[i] = buffer_cnt / (state.interval_ms / 1000.0);
        report.fps_avg[i] = elapsed > 0 ? instance.total_buffer_cnt / elapsed : 0;
        instance.last_sample_fps_time = instance.last_fps_time;
    }
}

void perf_timer(PerfMonitor *monitor, PerfHandle handle, NvDsAppPerfStruct *report)
{
    PerfState &state = *handle;
    std::unique_lock<std::mutex> lock(state.lock);
    while (!state.shutdown) {
        if (state.stop) {
            state.wake.wait(lock, [&] { return state.shutdown || !state.stop; });
            continue;
        }
        // resume_perf_measurement() restarts the interval.
        const uint64_t generation = state.generation;
        if (state.wake.wait_for(lock, std::chrono::milliseconds(state.interval_ms), [&] {
                return state.shutdown || state.stop || state.generation != generation;
            }))
            continue;
        measure(state, *report);
        lock.unlock();
        monitor->print(report);
        lock.lock();
    }
}
}  // namespace

PerfMonitor::PerfMonitor(unsigned int batch_size, uint64_t interval, const std::string src_type,
                         bool show_name)
    : batch_size_(batch_size), interval_sec_(interval), priv_(nullptr), fps_data_(nullptr)
{
    auto handle = std::make_shared<PerfState>();
    handle->multi = src_type == "nvmultiurisrcbin";
    handle->show_name = show_name;
    handle->num_instances = batch_size < MAX_SOURCE_BINS ? batch_size : MAX_SOURCE_BINS;
    handle->interval_ms = interval * 1000;
    priv_ = new PerfHandle(std::move(handle));
    fps_data_ = g_malloc0(sizeof(NvDsAppPerfStruct));
}

PerfMonitor::~PerfMonitor()
{
    PerfState &state = state_of(priv_);
    {
        std::lock_guard<std::mutex> guard(state.lock);
        state.shutdown = true;
    }
    state.wake.notify_all();
    if (state.timer.joinable())
        state.timer.join();
    if (state.pad) {
        gst_pad_remove_probe(state.pad, state.probe);
        gst_object_unref(state.pad);
    }
    delete static_cast<PerfHandle *>(priv_);
    g_free(fps_data_);
}

void PerfMonitor::apply(Element &element, const std::string &tips)
{
    PerfState &state = state_of(priv_);
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(element.getGObject()), tips.c_str());
    if (!pad)
        throw std::runtime_error("PerfMonitor: no pad '" + tips + "' on " + element.getName());
    if (state.pad) {
        gst_pad_remove_probe(state.pad, state.probe);
        gst_object_unref(state.pad);
    }
    state.pad = pad;
    state.probe = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, perf_probe,
                                    new PerfHandle(*static_cast<PerfHandle *>(priv_)),
                                    [](gpointer data) { delete static_cast<PerfHandle *>(data); });
    if (state.interval_ms == 0) {
        g_printerr("PerfMonitor: measurement interval is 0, no performance reports\n");
        return;
    }
    if (!state.timer.joinable())
        state.timer = std::thread(perf_timer, this, *static_cast<PerfHandle *>(priv_),
                                  static_cast<NvDsAppPerfStruct *>(fps_data_));
    resume();
}

void PerfMonitor::pause()
{
    PerfState &state = state_of(priv_);
    {
        std::lock_guard<std::mutex> guard(state.lock);
        store_flag(state.stop, true);
        for (guint i = 0; i < MAX_SOURCE_BINS; i++) {
            // total += last - start, carried in microseconds.
            NvDsInstancePerfStruct &instance = state.instances[i];
            const int64_t total_us =
                int64_t(instance.total_fps_time.tv_sec) * 1000000 +
                instance.total_fps_time.tv_usec +
                (int64_t(instance.last_fps_time.tv_sec) - instance.start_fps_time.tv_sec) *
                    1000000 +
                instance.last_fps_time.tv_usec - instance.start_fps_time.tv_usec;
            instance.total_fps_time.tv_sec = total_us / 1000000;
            instance.total_fps_time.tv_usec = total_us % 1000000;
            instance.start_fps_time.tv_sec = instance.start_fps_time.tv_usec = 0;
        }
    }
    state.wake.notify_all();
}

void PerfMonitor::resume()
{
    PerfState &state = state_of(priv_);
    {
        std::lock_guard<std::mutex> guard(state.lock);
        if (!state.stop)
            return;
        store_flag(state.stop, false);
        for (auto &instance : state.instances)
            instance.buffer_cnt = 0;
        ++state.generation;
    }
    state.wake.notify_all();
}

void PerfMonitor::addStream(uint32_t source_id, const char *uri, const char *sensor_id,
                            const char *sensor_name)
{
    PerfState &state = state_of(priv_);
    std::lock_guard<std::mutex> guard(state.lock);
    state.streams[source_id] =
        StreamInfo{uri ? uri : "", sensor_id ? sensor_id : "", sensor_name ? sensor_name : ""};
}

void PerfMonitor::removeStream(uint32_t source_id)
{
    PerfState &state = state_of(priv_);
    std::lock_guard<std::mutex> guard(state.lock);
    state.streams.erase(source_id);
}

// perf_cb() of deepstream-test5 for one NvDsAppPerfStruct report.
void PerfMonitor::print(void *info)
{
    if (!info)
        return;
    const auto *str = static_cast<const NvDsAppPerfStruct *>(info);
    PerfState &state = state_of(priv_);
    std::lock_guard<std::mutex> guard(state.print_lock);
    guint active_src_count = 0;
    std::vector<guint> ids;
    if (!str->use_nvmultiurisrcbin) {
        for (guint i = 0; i < str->num_instances && i < MAX_SOURCE_BINS; i++)
            ids.push_back(i);
    }
    else {
        for (guint j = 0; j < str->active_source_size && j < MAX_SOURCE_BINS; j++)
            if (str->source_detail[j].source_id < MAX_SOURCE_BINS)
                ids.push_back(str->source_detail[j].source_id);
    }
    for (const guint i : ids)
        if (str->fps[i])
            active_src_count++;
    g_print("Active sources : %u\n", active_src_count);
    if (state.header_print_cnt % 20 == 0) {
        g_print("\n**PERF:  ");
        for (const guint i : ids)
            g_print("FPS %d (Avg)\t", i);
        g_print("\n");
        state.header_print_cnt = 0;
    }
    state.header_print_cnt++;

    time_t t = time(nullptr);
    struct tm tm_buf;
    char time_buf[26];
    g_print("%s", asctime_r(localtime_r(&t, &tm_buf), time_buf));
    g_print("**PERF:  ");
    if (!str->use_nvmultiurisrcbin) {
        for (const guint i : ids)
            g_print("%.2f (%.2f)\t", str->fps[i], str->fps_avg[i]);
    }
    else {
        g_print("\n");
        guint j = 0;
        for (const guint i : ids) {
            const NvDsAppSourceDetail &detail = str->source_detail[j++];
            if (!str->stream_name_display)
                g_print("%.2f (%.2f)\t", str->fps[i], str->fps_avg[i]);
            else
                g_print("%s[%s] %.2f (%.2f)\t", detail.sensor_id ? detail.sensor_id : "",
                        detail.sensor_name ? detail.sensor_name : "", str->fps[i], str->fps_avg[i]);
        }
    }
    g_print("\n");
    std::fflush(stdout);
}

// --- NvDsModelEngineWatchOTFTrigger -------------------------------------------------
namespace {
const char kRequestTime[] = "mainstream-sm-ota-request-us";

// infer_model_updated_cb(): nvinfer reports the outcome of a model update.
void on_model_updated(GstElement *infer, gint err, const gchar *config_file, gpointer)
{
    const auto *requested = static_cast<gint64 *>(g_object_get_data(G_OBJECT(infer), kRequestTime));
    const double ota_ms = requested ? (g_get_real_time() - *requested) / 1000.0 : 0.0;
    g_print("\nModel Update Status: Updated model : %s, OTATime = %f ms, result: %s \n\n",
            config_file ? config_file : "", ota_ms, err == 0 ? "ok" : "failed");
    std::fflush(stdout);
}

// apply_ota(): hand the rewritten engine to the inference element.
void apply_model_update(Element *infer, const std::string &path)
{
    GObject *object = G_OBJECT(infer->getGObject());
    if (!has_property(object, "model-engine-file")) {
        g_printerr("Model update: %s has no model-engine-file property\n",
                   infer->getName().c_str());
        return;
    }
    g_object_set_data_full(object, kRequestTime, g_new(gint64, 1), g_free);
    *static_cast<gint64 *>(g_object_get_data(object, kRequestTime)) = g_get_real_time();
    g_print("\nNew Model Update Request %s ----> %s\n", infer->getName().c_str(), path.c_str());
    std::fflush(stdout);
    g_object_set(object, "model-engine-file", path.c_str(), nullptr);
}

std::string base_name(const std::string &path)
{
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}
std::string dir_name(const std::string &path)
{
    const auto slash = path.rfind('/');
    if (slash == std::string::npos)
        return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}
}  // namespace

bool NvDsModelEngineWatchOTFTrigger::start()
{
    if (started)
        return true;
    // No engine file configured: nothing to watch. The samples retry start()
    // on every state change, so this stays silent.
    if (!infer_ || watch_file_path_.empty())
        return false;
    // ota_handler_thread() watches the directory of the file, so an engine
    // that does not exist yet is picked up once it is written.
    char *directory = realpath(dir_name(watch_file_path_).c_str(), nullptr);
    if (!directory) {
        g_printerr("Model update: cannot watch %s: %s\n", watch_file_path_.c_str(),
                   std::strerror(errno));
        return false;
    }
    ota_inotify_fd_ = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (ota_inotify_fd_ < 0 ||
        inotify_add_watch(ota_inotify_fd_, directory, IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
        g_printerr("Model update: inotify on %s failed: %s\n", directory, std::strerror(errno));
        if (ota_inotify_fd_ >= 0)
            close(ota_inotify_fd_);
        free(directory);
        return false;
    }
    // A soft-linked file (Kubernetes config maps) is replaced through the
    // parent directory's "..data" link.
    struct stat file_stat = {};
    if (lstat(watch_file_path_.c_str(), &file_stat) == 0 && S_ISLNK(file_stat.st_mode)) {
        const std::string parent = std::string(directory) + "/..";
        inotify_add_watch(ota_inotify_fd_, parent.c_str(), IN_MOVED_TO);
    }
    free(directory);

    GObject *object = G_OBJECT(infer_->getGObject());
    if (g_signal_lookup("model-updated", G_OBJECT_TYPE(object)))
        g_signal_connect(object, "model-updated", G_CALLBACK(on_model_updated), this);
    store_flag(stop_watch, false);
    file_watch_thread_ = std::thread(&NvDsModelEngineWatchOTFTrigger::file_watch_thread_func, this);
    started = true;
    return true;
}

bool NvDsModelEngineWatchOTFTrigger::stop()
{
    if (!started)
        return true;
    store_flag(stop_watch, true);
    if (file_watch_thread_.joinable())
        file_watch_thread_.join();
    close(ota_inotify_fd_);
    ota_inotify_fd_ = -1;
    g_signal_handlers_disconnect_by_data(infer_->getGObject(), this);
    store_flag(stop_watch, false);
    started = false;
    return true;
}

void NvDsModelEngineWatchOTFTrigger::file_watch_thread_func()
{
    const std::string name = base_name(watch_file_path_);
    alignas(struct inotify_event) char buffer[16 * (sizeof(struct inotify_event) + NAME_MAX + 1)];
    while (!load_flag(stop_watch)) {
        pollfd poll_fd = {ota_inotify_fd_, POLLIN, 0};
        if (poll(&poll_fd, 1, 100) <= 0)
            continue;
        const ssize_t length = read(ota_inotify_fd_, buffer, sizeof buffer);
        bool update = false;
        for (ssize_t i = 0; i < length;) {
            const auto *event = reinterpret_cast<const struct inotify_event *>(buffer + i);
            if (event->len && !(event->mask & IN_ISDIR)) {
                const std::string changed = event->name;
                if (changed == name)
                    update = true;
                else if ((event->mask & IN_MOVED_TO) && changed == "..data")
                    update = true;
            }
            i += sizeof(struct inotify_event) + event->len;
        }
        if (update)
            apply_model_update(infer_, watch_file_path_);
    }
}

// --- NvDsTilerEventHandler --------------------------------------------------------------
namespace {
std::mutex terminal_lock;
bool terminal_changed = false;
struct termios terminal_saved;

// changemode(): non-canonical input so single keys arrive at once.
void terminal_raw()
{
    std::lock_guard<std::mutex> guard(terminal_lock);
    if (terminal_changed || !isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &terminal_saved))
        return;
    struct termios raw = terminal_saved;
    raw.c_lflag &= ~(ICANON);
    terminal_changed = tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0;
}
void terminal_restore()
{
    std::lock_guard<std::mutex> guard(terminal_lock);
    if (terminal_changed)
        tcsetattr(STDIN_FILENO, TCSANOW, &terminal_saved);
    terminal_changed = false;
}

void forward_key(Element *tiler, int key)
{
    Pipeline *pipeline = tiler ? pipeline_of(GST_ELEMENT(tiler->getGObject())) : nullptr;
    if (pipeline)
        pipeline->handleKey(key);
}

int tiler_int(Element *tiler, const char *name)
{
    gint value = 0;
    g_object_get(tiler->getGObject(), name, &value, nullptr);
    return value;
}
unsigned int tiler_uint(Element *tiler, const char *name)
{
    guint value = 0;
    g_object_get(tiler->getGObject(), name, &value, nullptr);
    return value;
}
bool tiler_selectable(Element *tiler)
{
    return tiler && has_property(G_OBJECT(tiler->getGObject()), "show-source");
}

// print_runtime_commands() of deepstream-app.
void print_runtime_commands(bool tiled)
{
    g_print("\nRuntime commands:\n"
            "\th: Print this help\n"
            "\tq: Quit\n\n"
            "\tp: Pause\n"
            "\tr: Resume\n\n");
    if (tiled)
        g_print("NOTE: To expand a source in the 2D tiled display and view object details,"
                " left-click on the source.\n"
                "      To go back to the tiled display, right-click anywhere on the window.\n\n");
}
}  // namespace

bool NvDsTilerEventHandler::start()
{
    if (started)
        return true;
    store_flag(x_event_thread_stop, false);
    store_flag(kb_event_thread_stop, false);
    if (create_x_window())
        x_event_thread = std::thread(&NvDsTilerEventHandler::x_event_handler_thread_func, this);
    terminal_raw();
    kb_event_thread = std::thread(&NvDsTilerEventHandler::kb_event_handler_thread_func, this);
    started = true;
    return true;
}

bool NvDsTilerEventHandler::stop()
{
    if (!started)
        return true;
    store_flag(x_event_thread_stop, true);
    store_flag(kb_event_thread_stop, true);
    if (x_event_thread.joinable())
        x_event_thread.join();
    if (kb_event_thread.joinable())
        kb_event_thread.join();
    destroy_x_window();
    terminal_restore();
    started = false;
    return true;
}

bool NvDsTilerEventHandler::create_x_window()
{
    std::lock_guard<std::mutex> guard(mutex);
    if (display)
        return true;
    // deepstream-app only creates windows for sinks that take one.
    if (!renderer || !GST_IS_VIDEO_OVERLAY(renderer->getGObject()))
        return false;
#ifdef NVDS_SERVICE_MAKER_X11
    Display *x_display = XOpenDisplay(nullptr);
    if (!x_display) {
        g_printerr("Could not open X Display: tiler mouse and window keys are disabled\n");
        return false;
    }
    unsigned int width = 0, height = 0;
    if (tiler && has_property(G_OBJECT(tiler->getGObject()), "width")) {
        width = tiler_uint(tiler, "width");
        height = tiler_uint(tiler, "height");
    }
    width = width ? width : 1920;
    height = height ? height : 1080;
    const Window x_window = XCreateSimpleWindow(x_display, XDefaultRootWindow(x_display), 0, 0,
                                                width, height, 2, 0x00000000, 0x00000000);
    XStoreName(x_display, x_window, "DeepStream");
    XSelectInput(x_display, x_window, ButtonPressMask | KeyPressMask);
    Atom wm_delete = XInternAtom(x_display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(x_display, x_window, &wm_delete, 1);
    XMapRaised(x_display, x_window);
    XSync(x_display, True);
    auto *overlay = GST_VIDEO_OVERLAY(renderer->getGObject());
    gst_video_overlay_set_window_handle(overlay, guintptr(x_window));
    gst_video_overlay_expose(overlay);
    display = x_display;
    window = x_window;
    return true;
#else
    g_printerr("Service Maker built without X11: tiler mouse and window keys are disabled\n");
    return false;
#endif
}

void NvDsTilerEventHandler::destroy_x_window()
{
    std::lock_guard<std::mutex> guard(mutex);
#ifdef NVDS_SERVICE_MAKER_X11
    if (display) {
        auto *x_display = static_cast<Display *>(display);
        XDestroyWindow(x_display, Window(window));
        XCloseDisplay(x_display);
    }
#endif
    display = nullptr;
    window = 0;
}

void NvDsTilerEventHandler::x_event_handler_thread_func()
{
#ifdef NVDS_SERVICE_MAKER_X11
    while (!load_flag(x_event_thread_stop)) {
        std::vector<int> keys;
        {
            std::lock_guard<std::mutex> guard(mutex);
            auto *x_display = static_cast<Display *>(display);
            if (!x_display)
                return;
            while (XPending(x_display)) {
                XEvent e;
                XNextEvent(x_display, &e);
                if (e.type == ButtonPress && load_flag(handle_mouse_events_) &&
                    tiler_selectable(tiler)) {
                    XWindowAttributes attributes = {};
                    XGetWindowAttributes(x_display, e.xbutton.window, &attributes);
                    const int source = tiler_int(tiler, "show-source");
                    if (e.xbutton.button == Button1 && source == -1 && attributes.width > 0 &&
                        attributes.height > 0) {
                        // get_source_id_from_coordinates()
                        const int rows = int(tiler_uint(tiler, "rows"));
                        const int columns = int(tiler_uint(tiler, "columns"));
                        int selected = int(e.xbutton.x * 1.0 / attributes.width * columns);
                        selected += int(e.xbutton.y * 1.0 / attributes.height * rows) * columns;
                        if (selected >= 0 && selected < rows * columns) {
                            g_object_set(tiler->getGObject(), "show-source", selected, nullptr);
                            active_source_index = selected;
                        }
                    }
                    else if (e.xbutton.button == Button3) {
                        g_object_set(tiler->getGObject(), "show-source", -1, nullptr);
                        active_source_index = -1;
                    }
                }
                else if (e.type == KeyPress) {
                    if (e.xkey.keycode == XKeysymToKeycode(x_display, XK_P))
                        keys.push_back('p');
                    else if (e.xkey.keycode == XKeysymToKeycode(x_display, XK_R))
                        keys.push_back('r');
                    else if (e.xkey.keycode == XKeysymToKeycode(x_display, XK_Q))
                        keys.push_back('q');
                }
                else if (e.type == ClientMessage) {
                    const Atom wm_delete = XInternAtom(x_display, "WM_DELETE_WINDOW", True);
                    if (wm_delete != None && Atom(e.xclient.data.l[0]) == wm_delete)
                        keys.push_back('q');
                }
            }
        }
        for (const int key : keys)
            forward_key(tiler, key);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
}

void NvDsTilerEventHandler::kb_event_handler_thread_func()
{
    while (!load_flag(kb_event_thread_stop)) {
        pollfd poll_fd = {STDIN_FILENO, POLLIN, 0};
        if (poll(&poll_fd, 1, 100) <= 0)
            continue;
        char c = 0;
        if (read(STDIN_FILENO, &c, 1) != 1)
            return;  // end of input: no terminal to read keys from
        g_print("\n");
        bool consumed = false;
        if (tiler_selectable(tiler)) {
            const unsigned int rows = tiler_uint(tiler, "rows");
            const unsigned int columns = tiler_uint(tiler, "columns");
            const int source = tiler_int(tiler, "show-source");
            if (kb_selecting && c >= '0' && c <= '9') {
                consumed = true;
                const unsigned int digit = c - '0';
                if (!kb_row_selected) {
                    if (digit < rows) {
                        selected_row = digit;
                        g_print("--selecting source  row %d--\n", digit);
                        kb_row_selected = true;
                    }
                    else {
                        g_print("--selected source  row %d out of bound, reenter\n", digit);
                    }
                }
                else if (digit < columns) {
                    selected_col = digit;
                    kb_selecting = false;
                    kb_row_selected = false;
                    // Row and column are inside the grid, so the tile exists.
                    const int selected = int(columns * selected_row + selected_col);
                    g_print("--selecting source  col %d sou=%d--\n", digit, selected);
                    active_source_index = selected;
                    g_object_set(tiler->getGObject(), "show-source", selected, nullptr);
                }
                else {
                    g_print("--selected source  col %d out of bound, reenter\n", digit);
                }
            }
            else if (c == 'z') {
                consumed = true;
                if (source == -1 && !kb_selecting) {
                    g_print("--selecting source --\n");
                    kb_selecting = true;
                }
                else {
                    g_object_set(tiler->getGObject(), "show-source", -1, nullptr);
                    active_source_index = -1;
                    kb_selecting = false;
                    kb_row_selected = false;
                    g_print("--tiled mode --\n");
                }
            }
        }
        if (c == 'h') {
            consumed = true;
            print_runtime_commands(tiler_selectable(tiler));
        }
        std::fflush(stdout);
        if (!consumed)
            forward_key(tiler, c);
    }
}

void NvDsTilerEventHandler::set_active_source(int source)
{
    active_source_index = source;
    if (tiler_selectable(tiler))
        g_object_set(tiler->getGObject(), "show-source", source, nullptr);
}
}  // namespace deepstream
