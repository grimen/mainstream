// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// NvDs3D_GstAppSinkSetDataRender contract.
// Sources: includes/ds3d/gst/nvds3d_gst_plugin.h (NvDs3D_CreateDataRenderSink
// builds an appsink and hands it the released datarender reference),
// common/abi_dataprocess.h (abiDataRender: preroll_i "when 1st buffer is
// coming", render_i with a data-done callback), impl/impl_datarender.h
// (render_i/preroll_i fail with kState unless the render is started), the
// deepstream-3d-depth-camera and deepstream-lidar-inference-app READMEs
// ("ds3d::datarender is created by explicit call of
// NvDs3D_CreateDataRenderSink") and the sample render configs, whose render
// consumes every ds3d/datamap buffer that reaches the sink.
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include <ds3d/common/common.h>
#include <ds3d/common/func_utils.h>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/datarender.hpp>
#include <ds3d/common/impl/impl_datarender.h>
#include <ds3d/gst/nvds3d_gst_plugin.h>
#include <ds3d/gst/nvds3d_meta.h>

// Fault injection (-Wl,--wrap): appsink has no preroll sample to hand out,
// as when it is flushing.
static bool g_no_preroll;
extern "C" GstSample *__real_gst_app_sink_pull_preroll(GstAppSink *);
extern "C" GstSample *__wrap_gst_app_sink_pull_preroll(GstAppSink *sink)
{
    if (g_no_preroll)
        return nullptr;
    return __real_gst_app_sink_pull_preroll(sink);
}

namespace {

int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

struct Seen {
    std::mutex mu;
    std::vector<uint32_t> prerolled;
    std::vector<uint32_t> rendered;
    std::atomic<int> done{0};
    std::atomic<bool> destroyed{false};
};

uint32_t frame_of(ds3d::GuardDataMap &map)
{
    uint32_t v = 0;
    map.getData("frame", v);
    return v;
}

class CountRender : public ds3d::impl::BaseImplDataRender {
  public:
    explicit CountRender(Seen *seen, bool fail_render = false) : seen_(seen), fail_(fail_render)
    {
    }
    ~CountRender() override
    {
        seen_->destroyed = true;
    }

  protected:
    ds3d::ErrCode startImpl(const std::string &, const std::string &) override
    {
        setInputCaps("ds3d/datamap");
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode stopImpl() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode flushImpl() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode prerollImpl(ds3d::GuardDataMap datamap) override
    {
        std::lock_guard<std::mutex> lock(seen_->mu);
        seen_->prerolled.push_back(frame_of(datamap));
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode renderImpl(ds3d::GuardDataMap datamap, OnGuardDataCBImpl dataDoneCb) override
    {
        if (fail_)
            return ds3d::ErrCode::kUnknown;
        {
            std::lock_guard<std::mutex> lock(seen_->mu);
            seen_->rendered.push_back(frame_of(datamap));
        }
        seen_->done++;
        dataDoneCb(ds3d::ErrCode::kGood, datamap);
        return ds3d::ErrCode::kGood;
    }

  private:
    Seen *seen_;
    bool fail_;
};

ds3d::abiRefDataRender *make_render(Seen *seen, bool start, bool fail_render = false)
{
    auto *ref = ds3d::NewAbiRef<ds3d::abiDataRender>(new CountRender(seen, fail_render));
    if (start)
        ref->data()->start_i("", 0, "");
    return ref;
}

GstBuffer *frame_buffer(uint32_t value)
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    map.setData("frame", value);
    GstBuffer *buf = nullptr;
    NvDs3D_CreateGstBuf(buf, map.abiRef(), false);
    return buf;
}

struct Pipe {
    GstElement *pipe = nullptr;
    GstElement *src = nullptr;
    GstElement *sink = nullptr;
};

Pipe make_pipe()
{
    Pipe p;
    p.pipe = gst_parse_launch("appsrc name=src caps=ds3d/datamap format=time ! "
                              "appsink name=sink sync=false",
                              nullptr);
    if (!p.pipe)
        return p;
    p.src = gst_bin_get_by_name(GST_BIN(p.pipe), "src");
    p.sink = gst_bin_get_by_name(GST_BIN(p.pipe), "sink");
    return p;
}

void free_pipe(Pipe &p)
{
    if (p.pipe)
        gst_element_set_state(p.pipe, GST_STATE_NULL);
    if (p.src)
        gst_object_unref(p.src);
    if (p.sink)
        gst_object_unref(p.sink);
    if (p.pipe)
        gst_object_unref(p.pipe);
    p = Pipe();
}

GstMessageType wait_end(GstElement *pipe)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 10 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    GstMessageType t = msg ? GST_MESSAGE_TYPE(msg) : GST_MESSAGE_UNKNOWN;
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    return t;
}

void test_null_args()
{
    Seen seen;
    CHECK(NvDs3D_GstAppSinkSetDataRender(nullptr, nullptr) == ds3d::ErrCode::kNullPtr,
          "null sink and render");
    Pipe p = make_pipe();
    CHECK(p.sink != nullptr, "pipeline");
    if (!p.sink)
        return;
    CHECK(NvDs3D_GstAppSinkSetDataRender(GST_APP_SINK(p.sink), nullptr) == ds3d::ErrCode::kNullPtr,
          "null render");
    CHECK(NvDs3D_GstAppSinkSetDataRender(nullptr, make_render(&seen, true)) ==
              ds3d::ErrCode::kNullPtr,
          "null sink");
    free_pipe(p);
}

// The attached render prerolls on the first buffer and renders every buffer
// in order; it lives until the appsink is gone.
void test_render_every_buffer()
{
    Seen seen;
    Pipe p = make_pipe();
    CHECK(p.sink != nullptr, "pipeline");
    if (!p.sink)
        return;
    CHECK(ds3d::isGood(
              NvDs3D_GstAppSinkSetDataRender(GST_APP_SINK(p.sink), make_render(&seen, true))),
          "set render");
    CHECK(!seen.destroyed, "render kept by the appsink");
    gst_element_set_state(p.pipe, GST_STATE_PLAYING);
    for (uint32_t i = 0; i < 3; ++i) {
        GstBuffer *b = frame_buffer(10 + i);
        GST_BUFFER_PTS(b) = i * GST_MSECOND;
        CHECK(gst_app_src_push_buffer(GST_APP_SRC(p.src), b) == GST_FLOW_OK, "push");
    }
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(wait_end(p.pipe) == GST_MESSAGE_EOS, "stream reaches EOS");
    {
        std::lock_guard<std::mutex> lock(seen.mu);
        CHECK(seen.prerolled.size() == 1 && seen.prerolled[0] == 10, "preroll on the 1st buffer");
        CHECK(seen.rendered == std::vector<uint32_t>({10, 11, 12}), "render every buffer in order");
    }
    CHECK(seen.done == 3, "each render completed");
    free_pipe(p);
    CHECK(seen.destroyed, "appsink released the render");
}

// render_i failing (here: render never started, impl_datarender.h kState)
// is a stream error, not a silent drop.
void test_render_error_is_reported()
{
    for (int started = 0; started < 2; ++started) {
        Seen seen;
        Pipe p = make_pipe();
        if (!p.sink) {
            CHECK(0, "pipeline");
            return;
        }
        CHECK(ds3d::isGood(NvDs3D_GstAppSinkSetDataRender(
                  GST_APP_SINK(p.sink), make_render(&seen, started != 0, started != 0))),
              "set render");
        gst_element_set_state(p.pipe, GST_STATE_PLAYING);
        gst_app_src_push_buffer(GST_APP_SRC(p.src), frame_buffer(1));
        gst_app_src_end_of_stream(GST_APP_SRC(p.src));
        CHECK(wait_end(p.pipe) == GST_MESSAGE_ERROR,
              started ? "render_i error posts a bus error" : "unstarted render posts a bus error");
        free_pipe(p);
        CHECK(seen.destroyed, "render released after error");
    }
}

// A buffer that is not a DS3D datamap buffer cannot be rendered.
void test_non_ds3d_buffer_is_error()
{
    Seen seen;
    Pipe p = make_pipe();
    if (!p.sink) {
        CHECK(0, "pipeline");
        return;
    }
    NvDs3D_GstAppSinkSetDataRender(GST_APP_SINK(p.sink), make_render(&seen, true));
    gst_element_set_state(p.pipe, GST_STATE_PLAYING);
    GstBuffer *plain = gst_buffer_new_allocate(nullptr, 64, nullptr);
    gst_buffer_memset(plain, 0, 0, 64);
    gst_app_src_push_buffer(GST_APP_SRC(p.src), plain);
    gst_app_src_end_of_stream(GST_APP_SRC(p.src));
    CHECK(wait_end(p.pipe) == GST_MESSAGE_ERROR, "non-DS3D buffer posts a bus error");
    {
        std::lock_guard<std::mutex> lock(seen.mu);
        CHECK(seen.rendered.empty(), "nothing rendered");
    }
    free_pipe(p);
}

// No sample to pull (flushing): nothing is rendered and no error is posted.
void test_flushing_sink_renders_nothing()
{
    Seen seen;
    Pipe p = make_pipe();
    if (!p.sink) {
        CHECK(0, "pipeline");
        return;
    }
    NvDs3D_GstAppSinkSetDataRender(GST_APP_SINK(p.sink), make_render(&seen, true));
    g_no_preroll = true;
    gst_element_set_state(p.pipe, GST_STATE_PLAYING);
    gst_app_src_push_buffer(GST_APP_SRC(p.src), frame_buffer(1));
    GstBus *bus = gst_element_get_bus(p.pipe);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, 500 * GST_MSECOND, GST_MESSAGE_ERROR);
    CHECK(msg == nullptr, "flushing is not an error");
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    {
        std::lock_guard<std::mutex> lock(seen.mu);
        CHECK(seen.prerolled.empty() && seen.rendered.empty(), "nothing rendered");
    }
    free_pipe(p);
    g_no_preroll = false;
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_null_args();
    test_render_every_buffer();
    test_render_error_is_reported();
    test_non_ds3d_buffer_is_error();
    test_flushing_sink_renders_nothing();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("ds3d render: all checks passed\n");
    return 0;
}
