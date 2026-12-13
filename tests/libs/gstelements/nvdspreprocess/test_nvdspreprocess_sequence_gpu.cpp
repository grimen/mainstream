/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdspreprocess sequence path (CustomSequenceTensorPreparation) on a real
 * HIP device, through a stand-in custom library at the library boundary.
 *
 * Contract:
 *   src/gst-plugins/gst-nvdspreprocess/include/nvdspreprocess_interface.h
 *     (CustomInitParams, NvDsPreProcessBatch/Unit, CustomTensorParams,
 *     NvDsPreProcessAcquirer, NVDSPREPROCESS_TENSOR_NOT_READY);
 *   src/gst-plugins/gst-nvdspreprocess/gstnvdspreprocess.cpp (Apache DS 9.1):
 *     the output loop hands the library CustomTensorParams already holding
 *     the configured tensor params and the units' ROI metas, and
 *     attach_user_meta_at_batch_level attaches a GstNvDsPreProcessBatchMeta
 *     to every processed batch: with the library's tensor on success, else
 *     with tensor_meta NULL and the units' ROI metas;
 *   includes/nvdspreprocess_meta.h (GstNvDsPreProcessBatchMeta,
 *     NvDsPreProcessTensorMeta).
 */
#include <dlfcn.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "gstnvdsmeta.h"
#include "gstnvdspreprocess.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "preprocess_cfg.h"
#include "preprocess_hip.h"
#include "preprocess_sequence.h"
#include "sequence_standin_record.h"

#ifndef STANDIN_LIB
#define STANDIN_LIB ""
#endif
#ifndef MUX_PLUGIN_PATH
#define MUX_PLUGIN_PATH ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static StandinRecord *g_rec;

static std::string write_config(const std::string &body)
{
    char path[] = "/tmp/preprocess-seq-gpu-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "temp config");
    if (fd < 0)
        return "";
    CHECK(write(fd, body.data(), body.size()) == (ssize_t)body.size(), "write config");
    close(fd);
    std::string named = std::string(path) + ".txt";
    rename(path, named.c_str());
    return named;
}

static std::string seq_config(const char *shape, const char *groups, const char *extra_user)
{
    std::string s = "[property]\n"
                    "enable=1\n"
                    "target-unique-ids=1\n"
                    "network-input-order=2\n"
                    "process-on-frame=1\n"
                    "unique-id=7\n"
                    "gpu-id=0\n"
                    "network-input-shape=";
    s += shape;
    s += "\nnetwork-color-format=0\n"
         "tensor-data-type=0\n"
         "tensor-name=seq_in\n"
         "custom-lib-path=" STANDIN_LIB "\n"
         "custom-tensor-preparation-function=CustomSequenceTensorPreparation\n"
         "[user-configs]\n";
    s += extra_user;
    s += groups;
    return s;
}

/* One entry per preprocess batch meta on the buffers leaving
 * nvdspreprocess, in order; a buffer without one gives one entry with
 * metas 0. metas is the count on that entry's buffer. */
struct OutMeta {
    int metas = 0;
    bool tensor = false;
    std::vector<int> shape;
    std::string name;
    guint64 bytes = 0;
    float value0 = -2.f;
    float value_last = -2.f;
    guint gpu_id = 99;
    std::vector<NvDsRoiMeta> rois;
    std::vector<guint> roi_sources;
    std::vector<guint64> targets;
};

static GstPadProbeReturn out_probe(GstPad *, GstPadProbeInfo *info, gpointer user)
{
    auto *outs = (std::vector<OutMeta> *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    std::vector<OutMeta> found;
    for (GList *l = batch ? batch->batch_user_meta_list : NULL; l; l = l->next) {
        auto *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        OutMeta o;
        auto *pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
        if (pm) {
            o.rois = pm->roi_vector;
            for (const auto &r : pm->roi_vector)
                o.roi_sources.push_back(r.frame_meta ? r.frame_meta->source_id : 999u);
            o.targets = pm->target_unique_ids;
        }
        if (pm && pm->tensor_meta) {
            NvDsPreProcessTensorMeta *tm = pm->tensor_meta;
            o.tensor = true;
            o.shape = tm->tensor_shape;
            o.name = tm->tensor_name;
            o.bytes = tm->buffer_size;
            o.gpu_id = tm->gpu_id;
            if (tm->raw_tensor_buffer && tm->buffer_size >= sizeof(float)) {
                nvdspreprocess_hip_copy_to_host(&o.value0, tm->raw_tensor_buffer, sizeof(float));
                nvdspreprocess_hip_copy_to_host(&o.value_last,
                                                (const char *)tm->raw_tensor_buffer +
                                                    tm->buffer_size - sizeof(float),
                                                sizeof(float));
            }
        }
        found.push_back(o);
    }
    const int metas = (int)found.size();
    if (found.empty())
        found.emplace_back();
    for (OutMeta &o : found) {
        o.metas = metas;
        outs->push_back(o);
    }
    return GST_PAD_PROBE_OK;
}

/* Runs pipe to EOS or error; returns the error text ("" on EOS). */
static std::string run(GstElement *pipe, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, timeout, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    std::string err = "timeout";
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        err = "";
    else if (msg) {
        GError *e = NULL;
        gst_message_parse_error(msg, &e, NULL);
        err = e && e->message ? e->message : "error";
        g_clear_error(&e);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    return err;
}

enum { FW = 64, FH = 48 };

/* RGBA frame f: pixel (x, y) is (3x, 5y, 10f, 255). */
static GstBuffer *pattern_frame(int f)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)FW * FH * 4, NULL);
    GstMapInfo map;
    if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        for (int y = 0; y < FH; y++)
            for (int x = 0; x < FW; x++) {
                guint8 *p = map.data + ((size_t)y * FW + (size_t)x) * 4u;
                p[0] = (guint8)(3 * x);
                p[1] = (guint8)(5 * y);
                p[2] = (guint8)(10 * f);
                p[3] = 255;
            }
        gst_buffer_unmap(buf, &map);
    }
    GST_BUFFER_PTS(buf) = (GstClockTime)f * GST_SECOND / 30;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* appsrc (n pattern frames) ! nvdspreprocess config ! fakesink. */
static std::string run_single(const std::string &config, int frames, std::vector<OutMeta> *outs)
{
    gchar *launch = g_strdup_printf(
        "appsrc name=src format=time caps=video/x-raw,format=RGBA,width=%d,height=%d,"
        "framerate=30/1 ! nvdspreprocess name=pre config-file=%s ! fakesink sync=false",
        FW, FH, config.c_str());
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    g_free(launch);
    CHECK(pipe != NULL, "parse sequence pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return "parse";
    }
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *pad = gst_element_get_static_pad(pre, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, out_probe, outs, NULL);
    for (int f = 0; f < frames; f++)
        gst_app_src_push_buffer(GST_APP_SRC(src), pattern_frame(f));
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    std::string result = run(pipe, 20 * GST_SECOND);
    gst_object_unref(pad);
    gst_object_unref(pre);
    gst_object_unref(src);
    gst_object_unref(pipe);
    return result;
}

static void reset_record(void)
{
    *g_rec = StandinRecord();
}

/* One source, a 16x16 ROI at (8,4) and S=4: the library sees each frame as a
 * device RGB patch with the configured tensor params, and every output
 * buffer carries preprocess batch meta: a tensor every 4th frame, the ROI
 * metas alone in between. */
static void test_single_source_sequence(void)
{
    reset_record();
    std::string cfg = write_config(seq_config("1;3;4;16;16",
                                              "[group-0]\nsrc-ids=0\nprocess-on-roi=1\n"
                                              "roi-params-src-0=8;4;16;16\n",
                                              ""));
    std::vector<OutMeta> outs;
    std::string err = run_single(cfg, 8, &outs);
    CHECK(err.empty(), "single-source sequence reaches EOS");
    if (!err.empty())
        fprintf(stderr, "  error: %s\n", err.c_str());

    CHECK(g_rec->init_calls == 1 && g_rec->deinit_calls == 1, "initLib and deInitLib once each");
    CHECK((g_rec->init_shape == std::vector<int>{1, 3, 4, 16, 16}),
          "initLib gets the N,C,S,H,W shape");
    CHECK(g_rec->init_tensor_name == "seq_in", "initLib gets tensor-name");
    CHECK(g_rec->init_memory_type == NVBUF_MEM_CUDA_DEVICE, "initLib tensor memory is device");
    CHECK(g_rec->init_buffer_size == 1ull * 3 * 4 * 16 * 16 * sizeof(float),
          "initLib buffer_size is the FP32 tensor size");
    CHECK(g_rec->init_unique_id == 7, "initLib gets unique-id");
    CHECK(g_rec->init_config_path == cfg, "initLib gets the config file path");

    CHECK(g_rec->calls.size() == 8, "one library call per frame");
    for (size_t i = 0; i < g_rec->calls.size(); i++) {
        const StandinCall &c = g_rec->calls[i];
        CHECK(c.scaling_pool_format == 0 /* NvDsPreProcessFormat_RGB */, "RGB scaling pool");
        CHECK(c.pitch >= 16u * 3u, "batch pitch holds a W-wide RGB row");
        CHECK(c.has_batch_meta && c.has_inbuf, "batch carries batch meta and input buffer");
        CHECK((c.entry_shape == std::vector<int>{1, 3, 4, 16, 16}),
              "library is handed the configured tensor shape");
        CHECK(c.entry_tensor_name == "seq_in", "library is handed the configured tensor name");
        CHECK(c.entry_rois == c.units.size(), "library is handed the units' ROI metas");
        CHECK(c.units.size() == 1, "one ROI per frame");
        if (c.units.size() != 1)
            continue;
        const StandinUnit &u = c.units[0];
        CHECK(u.source_id == 0 && u.frame_num == (long)i, "unit names source 0 and the frame");
        CHECK(u.left == 8.f && u.top == 4.f && u.width == 16.f && u.height == 16.f,
              "unit ROI is the configured ROI");
        CHECK(u.scale_x == 1.0 && u.scale_y == 1.0, "unit scale ratios are W/roi, H/roi");
        CHECK(u.roi_frame_meta, "ROI meta points at the unit's frame meta");
        CHECK(u.conv_w == 16 && u.conv_h == 16 && u.conv_pitch == c.pitch && u.conv_same_ptr,
              "converted buffer is the W x H patch at the batch pitch");
        CHECK(u.on_device, "converted frame is in device memory");
        bool pixels = u.rgb.size() == (size_t)16 * c.pitch;
        for (int y = 0; pixels && y < 16; y++)
            for (int x = 0; pixels && x < 16; x++) {
                const uint8_t *p = u.rgb.data() + (size_t)y * c.pitch + (size_t)x * 3u;
                pixels = p[0] == (uint8_t)(3 * (8 + x)) && p[1] == (uint8_t)(5 * (4 + y)) &&
                         p[2] == (uint8_t)(10 * i);
            }
        CHECK(pixels, "converted patch holds the ROI's RGB pixels");
    }

    CHECK(outs.size() == 8, "every frame leaves the element");
    for (size_t i = 0; i < outs.size(); i++) {
        const OutMeta &o = outs[i];
        const bool ready = i % 4 == 3;
        CHECK(o.metas == 1, "every processed batch carries one preprocess batch meta");
        CHECK(o.tensor == ready, "tensor only when the sequence is ready");
        CHECK(o.rois.size() == 1 && o.roi_sources.size() == 1 && o.roi_sources[0] == 0,
              "batch meta lists the frame's ROI");
        CHECK(o.rois.size() == 1 && o.rois[0].roi.left == 8.f && o.rois[0].roi.width == 16.f,
              "batch meta ROI rectangle");
        CHECK(o.targets == std::vector<guint64>{1}, "batch meta keeps target-unique-ids");
        if (!ready)
            continue;
        CHECK((o.shape == std::vector<int>{1, 3, 4, 16, 16}), "tensor shape from the library");
        CHECK(o.name == "seq_in", "tensor name");
        CHECK(o.bytes == 1ull * 3 * 4 * 16 * 16 * sizeof(float), "tensor byte size");
        CHECK(o.gpu_id == 0, "tensor gpu-id");
        float want = (float)(3 * 8);
        CHECK(o.value0 == want && o.value_last == want, "tensor holds the library's values");
    }
    unlink(cfg.c_str());
}

/* DS output loop: whatever status the library returns other than success,
 * the batch still carries a preprocess batch meta with tensor_meta NULL and
 * its ROI metas, and the stream goes on. The same holds when the library
 * returns success without a buffer, or a tensor larger than the buffer it
 * acquired (a guard DS lacks). A library that cannot initialise fails the
 * start with the reason. */
static void test_library_failures(void)
{
    struct Case {
        const char *user;
        const char *what;
    } cases[] = {
        {"standin-status=4\n", "CUSTOM_TENSOR_FAILED"},
        {"standin-null-buffer=1\n", "success without a buffer"},
        {"standin-batch=3\n", "tensor larger than the acquired buffer"},
    };
    for (const Case &c : cases) {
        reset_record();
        std::string cfg = write_config(seq_config("1;3;2;8;8", "", c.user));
        std::vector<OutMeta> outs;
        std::string err = run_single(cfg, 4, &outs);
        CHECK(err.empty(), c.what);
        CHECK(outs.size() == 4 && g_rec->calls.size() == 4, "every frame still processed");
        for (const OutMeta &o : outs) {
            CHECK(o.metas == 1 && !o.tensor, "tensorless batch meta after a failure");
            CHECK(o.rois.size() == 1 && o.roi_sources.size() == 1 && o.roi_sources[0] == 0,
                  "tensorless meta keeps the ROI metas");
        }
        unlink(cfg.c_str());
    }

    /* A tensor of another rank is published as returned. */
    reset_record();
    std::string cfg = write_config(seq_config("1;3;2;8;8", "", "standin-shape-rank=4\n"));
    std::vector<OutMeta> outs;
    std::string err = run_single(cfg, 4, &outs);
    CHECK(err.empty(), "rank-4 tensor shape streams");
    int tensors = 0;
    for (const OutMeta &o : outs) {
        if (!o.tensor)
            continue;
        tensors++;
        CHECK((o.shape == std::vector<int>{1, 3, 2, 8}), "rank-4 shape published as returned");
        CHECK(o.bytes == 1ull * 3 * 2 * 8 * sizeof(float), "rank-4 byte size");
    }
    CHECK(tensors == 2, "rank-4 tensor every second frame");
    unlink(cfg.c_str());

    reset_record();
    cfg = write_config(seq_config("1;3;2;8;8", "", "standin-fail-init=1\n"));
    outs.clear();
    err = run_single(cfg, 2, &outs);
    CHECK(err.find("initLib failed") != std::string::npos, "initLib failure names the cause");
    CHECK(g_rec->init_calls == 1 && g_rec->calls.empty(),
          "no tensor preparation without a context");
    unlink(cfg.c_str());
}

/* DS gstnvdspreprocess.cpp loads the library and calls initLib in start()
 * and deInitLib in stop(): setting config-file starts nothing, each
 * READY->PAUSED gets a fresh context, and frames a sequence held are lost
 * at stop. */
static void test_library_follows_start_stop(void)
{
    reset_record();
    std::string cfg = write_config(seq_config("1;3;4;8;8", "", ""));
    gchar *launch = g_strdup_printf(
        "appsrc name=src format=time caps=video/x-raw,format=RGBA,width=%d,height=%d,"
        "framerate=30/1 ! nvdspreprocess name=pre config-file=%s ! fakesink sync=false",
        FW, FH, cfg.c_str());
    GstElement *pipe = gst_parse_launch(launch, NULL);
    g_free(launch);
    CHECK(pipe != NULL, "parse lifecycle pipeline");
    if (!pipe)
        return;
    CHECK(g_rec->init_calls == 0, "config-file alone does not call initLib");
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *pad = gst_element_get_static_pad(pre, "src");
    std::vector<OutMeta> outs;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, out_probe, &outs, NULL);
    for (int round = 0; round < 2; round++) {
        gst_element_set_state(pipe, GST_STATE_PAUSED);
        CHECK(g_rec->init_calls == round + 1, "initLib at start");
        for (int f = 0; f < 3; f++)
            gst_app_src_push_buffer(GST_APP_SRC(src), pattern_frame(f));
        gst_app_src_end_of_stream(GST_APP_SRC(src));
        CHECK(run(pipe, 20 * GST_SECOND).empty(), "lifecycle round reaches EOS");
        CHECK(g_rec->deinit_calls == round + 1, "deInitLib at stop");
    }
    CHECK(g_rec->calls.size() == 6, "three frames per round");
    for (const OutMeta &o : outs)
        CHECK(!o.tensor, "held frames do not carry over a restart");
    gst_object_unref(pad);
    gst_object_unref(pre);
    gst_object_unref(src);
    gst_object_unref(pipe);
    unlink(cfg.c_str());
}

/* Two explicit sources share one sequence index: each library call holds
 * one frame of each source at the same frame number, read from whatever
 * memory the muxer produced. */
static void test_lockstep_sources(void)
{
    GError *perr = NULL;
    GstPlugin *mux = gst_plugin_load_file(MUX_PLUGIN_PATH, &perr);
    CHECK(mux != NULL, "load nvstreammux plugin");
    if (!mux) {
        g_clear_error(&perr);
        return;
    }
    gst_object_unref(mux);
    reset_record();
    std::string cfg =
        write_config(seq_config("2;3;2;8;8", "[group-0]\nsrc-ids=0;1\nprocess-on-roi=0\n", ""));
    gchar *launch = g_strdup_printf(
        "nvstreammux name=m batch-size=2 width=32 height=32 batched-push-timeout=1000000 ! "
        "nvdspreprocess name=pre config-file=%s ! fakesink sync=false "
        "videotestsrc num-buffers=4 pattern=red ! "
        "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1 ! m.sink_0 "
        "videotestsrc num-buffers=4 pattern=blue ! "
        "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1 ! m.sink_1",
        cfg.c_str());
    GstElement *pipe = gst_parse_launch(launch, NULL);
    g_free(launch);
    CHECK(pipe != NULL, "parse lockstep pipeline");
    if (!pipe)
        return;
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *pad = gst_element_get_static_pad(pre, "src");
    std::vector<OutMeta> outs;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, out_probe, &outs, NULL);
    std::string err = run(pipe, 20 * GST_SECOND);
    CHECK(err.empty(), "lockstep sequence reaches EOS");
    if (!err.empty())
        fprintf(stderr, "  error: %s\n", err.c_str());
    CHECK(g_rec->calls.size() == 4, "one library call per frame index");
    int tensors = 0;
    for (const StandinCall &c : g_rec->calls) {
        CHECK(c.units.size() == 2, "each call holds both sources");
        if (c.units.size() != 2)
            continue;
        CHECK(c.units[0].source_id == 0 && c.units[1].source_id == 1, "sources in id order");
        CHECK(c.units[0].frame_num == c.units[1].frame_num, "both units share a frame number");
        CHECK(c.entry_rois == 2, "library is handed both ROI metas");
        const auto &r = c.units[0].rgb;
        const auto &b = c.units[1].rgb;
        CHECK(r.size() >= 3 && r[0] > 200 && r[2] < 50, "source 0 patch is red");
        CHECK(b.size() >= 3 && b[2] > 200 && b[0] < 50, "source 1 patch is blue");
    }
    for (const OutMeta &o : outs) {
        if (!o.tensor)
            continue;
        tensors++;
        CHECK((o.shape == std::vector<int>{2, 3, 2, 8, 8}), "lockstep tensor holds both sources");
        CHECK((o.roi_sources == std::vector<guint>{0, 1}),
              "lockstep tensor ROIs name both sources");
    }
    CHECK(tensors == 2, "a tensor every second frame index");
    gst_object_unref(pad);
    gst_object_unref(pre);
    gst_object_unref(pipe);
    unlink(cfg.c_str());
}

static void destroy_surface(gpointer data)
{
    NvBufSurfaceDestroy((NvBufSurface *)data);
}

/* BT.601 limited-range YCbCr to RGB, rounded and clamped. */
static int bt601(int y, int u, int v, int channel)
{
    double c = 1.164 * (y - 16);
    double r = c + 1.596 * (v - 128);
    double g = c - 0.392 * (u - 128) - 0.813 * (v - 128);
    double b = c + 2.017 * (u - 128);
    double x = channel == 0 ? r : channel == 1 ? g : b;
    return x < 0 ? 0 : x > 255 ? 255 : (int)(x + 0.5);
}

/* The batch's NvBufSurface (the muxer's output memory) is read where it
 * lives: NV12 and RGBA in device memory, NV12 in system memory. The
 * library gets each frame as an RGB patch. */
static void test_surface_inputs(void)
{
    struct Case {
        NvBufSurfaceMemType mem;
        NvBufSurfaceColorFormat fmt;
        const char *what;
    } cases[] = {
        {NVBUF_MEM_CUDA_DEVICE, NVBUF_COLOR_FORMAT_NV12, "device NV12"},
        {NVBUF_MEM_CUDA_DEVICE, NVBUF_COLOR_FORMAT_RGBA, "device RGBA"},
        {NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "system NV12"},
        {NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_RGBA, "system RGBA"},
    };
    const int Y = 81, U = 90, V = 240;
    for (const Case &c : cases) {
        reset_record();
        NvDsPreprocessCfg cfg;
        std::string path = write_config(seq_config("1;3;1;4;4", "", ""));
        CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "parse sequence config");
        void *session = nvdspreprocess_sequence_open(&cfg, path.c_str(), 0);
        CHECK(session != NULL, "open sequence session");
        NvBufSurfaceCreateParams params = {};
        params.width = 8;
        params.height = 4;
        params.colorFormat = c.fmt;
        params.layout = NVBUF_LAYOUT_PITCH;
        params.memType = c.mem;
        params.isContiguous = true;
        NvBufSurface *surface = NULL;
        CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0 && surface, c.what);
        if (!surface || !session) {
            nvdspreprocess_sequence_close(session);
            continue;
        }
        surface->numFilled = 1;
        NvBufSurfaceParams *sp = &surface->surfaceList[0];
        std::vector<uint8_t> bytes(sp->dataSize, 0);
        const bool nv12 = c.fmt == NVBUF_COLOR_FORMAT_NV12;
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 8; x++) {
                if (nv12) {
                    bytes[sp->planeParams.offset[0] + (size_t)y * sp->planeParams.pitch[0] + x] = Y;
                    if (y < 2 && x % 2 == 0) {
                        size_t at = sp->planeParams.offset[1] +
                                    (size_t)y * sp->planeParams.pitch[1] + (size_t)x;
                        bytes[at] = U;
                        bytes[at + 1] = V;
                    }
                }
                else {
                    size_t at = (size_t)y * sp->planeParams.pitch[0] + (size_t)x * 4u;
                    bytes[at] = 200;
                    bytes[at + 1] = 100;
                    bytes[at + 2] = 50;
                    bytes[at + 3] = 255;
                }
            }
        if (c.mem == NVBUF_MEM_CUDA_DEVICE) {
            CHECK(nvdspreprocess_hip_copy_to_device(sp->dataPtr, bytes.data(), bytes.size()) == 0,
                  "upload surface");
        }
        else {
            memcpy(sp->dataPtr, bytes.data(), bytes.size());
        }
        GstBuffer *buf = gst_buffer_new();
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), surface,
                                  destroy_surface);
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_frame_width = 8;
        frame->source_frame_height = 4;
        nvds_add_frame_meta_to_batch(batch, frame);
        guint meta_id = 0;
        CHECK(nvdspreprocess_sequence_push(session, buf, batch, NULL, &cfg, 0, &meta_id), c.what);
        CHECK(g_rec->calls.size() == 1 && g_rec->calls[0].units.size() == 1, "one unit");
        if (g_rec->calls.size() == 1 && g_rec->calls[0].units.size() == 1) {
            const std::vector<uint8_t> &rgb = g_rec->calls[0].units[0].rgb;
            int want[3] = {200, 100, 50};
            if (nv12)
                for (int ch = 0; ch < 3; ch++)
                    want[ch] = bt601(Y, U, V, ch);
            bool ok = rgb.size() >= 3;
            for (int ch = 0; ok && ch < 3; ch++)
                ok = abs((int)rgb[ch] - want[ch]) <= 2;
            CHECK(ok, c.what);
        }
        CHECK(batch->batch_user_meta_list != NULL, "S=1 publishes a tensor at once");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
        nvdspreprocess_sequence_close(session);
        unlink(path.c_str());
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!nvdspreprocess_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvdspreprocess_register(NULL), "register");
    /* The element dlopens the same path RTLD_LOCAL; this handle keeps the
     * library, and with it the record, loaded between pipelines. */
    void *lib = dlopen(STANDIN_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "load the stand-in sequence library");
    auto fn = lib ? (StandinRecordFn)dlsym(lib, "standin_record") : NULL;
    g_rec = fn ? fn() : NULL;
    CHECK(g_rec != NULL, "stand-in record");
    if (!g_rec)
        return 1;
    test_single_source_sequence();
    test_library_failures();
    test_library_follows_start_stop();
    test_lockstep_sources();
    test_surface_inputs();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess sequence gpu: all checks passed\n");
    return 0;
}
