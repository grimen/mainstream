/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * ABI contract. Explicit C vs C++ selection, the GObject* constructor,
 * caps ownership, events, result codes, repeated load, and in-flight unref.
 * Cross-loading the other ABI must fail before CreateCustomAlgoCtx is called.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "customlib.h"
#include "gstnvdsmeta.h"
#include "gstnvdsvideotemplate.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

#ifndef CXX_LIB
#define CXX_LIB ""
#endif
#ifndef IDENTITY_LIB
#define IDENTITY_LIB ""
#endif
#ifndef NULL_LIB
#define NULL_LIB ""
#endif
#ifndef MISSING_LIB
#define MISSING_LIB ""
#endif
#ifndef PARTIAL_LIB
#define PARTIAL_LIB ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int refcount(gpointer obj)
{
    return (int)GST_MINI_OBJECT_REFCOUNT_VALUE(obj);
}

static void *noload(const char *path)
{
    return dlopen(path, RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
}

static gboolean open_lib(NvDsCustomLib *lib, const char *path, int abi, GstElement *element,
                         GstCaps *in_caps, GstCaps *out_caps, GError **err)
{
    NvDsCustomLibCreateParams params;

    memset(&params, 0, sizeof(params));
    params.element = element ? GST_BASE_TRANSFORM(element) : NULL;
    params.in_caps = in_caps;
    params.out_caps = out_caps;
    params.gpu_id = 3;
    params.abi = abi;
    return nvds_customlib_open(lib, path, &params, err);
}

static void expect_fail(const char *path, int abi, const char *needle)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    gboolean ok;

    CHECK(element != NULL, "element for negative open");
    ok = open_lib(&lib, path, abi, element, NULL, NULL, &err);
    CHECK(ok == FALSE, "cross-load or negative open must fail");
    CHECK(err && err->message && strstr(err->message, needle) != NULL,
          err ? err->message : "no error");
    if (ok)
        nvds_customlib_close(&lib);
    g_clear_error(&err);
    if (element)
        gst_object_unref(element);
}

static void test_selection(void)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    void *so;
    int (*was_element)(void);
    GObject *(*factory_obj)(void);
    int i;

    CHECK(element != NULL, "element");
    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_AUTO, element, NULL, NULL, &err),
          err ? err->message : "auto cxx open");
    g_clear_error(&err);
    so = noload(CXX_LIB);
    CHECK(so != NULL, "cxx so resident");
    was_element = so ? dlsym(so, "ids_test_factory_was_element") : NULL;
    factory_obj = so ? dlsym(so, "ids_test_factory_object") : NULL;
    CHECK(was_element && was_element() == 1, "factory argument was a GstElement");
    CHECK(factory_obj && factory_obj() == G_OBJECT(element), "factory received this element");
    if (so)
        dlclose(so);
    nvds_customlib_close(&lib);

    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, NULL, NULL, &err),
          err ? err->message : "explicit cxx open");
    g_clear_error(&err);
    nvds_customlib_close(&lib);

    CHECK(open_lib(&lib, IDENTITY_LIB, NVDS_CUSTOMLIB_ABI_AUTO, element, NULL, NULL, &err),
          err ? err->message : "auto c open");
    g_clear_error(&err);
    nvds_customlib_close(&lib);
    CHECK(open_lib(&lib, IDENTITY_LIB, NVDS_CUSTOMLIB_ABI_C, element, NULL, NULL, &err),
          err ? err->message : "explicit c open");
    g_clear_error(&err);
    nvds_customlib_close(&lib);

    expect_fail(IDENTITY_LIB, NVDS_CUSTOMLIB_ABI_CXX, "C callback symbols are present");
    expect_fail(CXX_LIB, NVDS_CUSTOMLIB_ABI_C, "ProcessBuffer/DestroyCustomAlgoCtx are absent");
    expect_fail(PARTIAL_LIB, NVDS_CUSTOMLIB_ABI_AUTO, "incomplete C callback ABI");
    expect_fail(PARTIAL_LIB, NVDS_CUSTOMLIB_ABI_C, "ProcessBuffer/DestroyCustomAlgoCtx are absent");
    expect_fail(MISSING_LIB, NVDS_CUSTOMLIB_ABI_AUTO, "CreateCustomAlgoCtx missing");
    expect_fail(NULL_LIB, NVDS_CUSTOMLIB_ABI_AUTO, "CreateCustomAlgoCtx returned NULL");
    expect_fail(CXX_LIB, 99, "customlib-abi must be auto, c, or cxx");

    for (i = 0; i < 8; i++) {
        CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_AUTO, element, NULL, NULL, &err),
              "repeated cxx open");
        g_clear_error(&err);
        nvds_customlib_close(&lib);
    }
    gst_object_unref(element);
}

static void test_caps_events_query(void)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    GstCaps *in_caps = gst_caps_from_string("video/x-raw,format=RGBA,width=64,height=8");
    GstCaps *out_caps = gst_caps_from_string("video/x-raw,format=NV12,width=64,height=8");
    GstCaps *rgb = gst_caps_from_string("video/x-raw,format=RGB,width=64,height=8");
    GstCaps *got;
    GstEvent *event;
    char *query;
    int in0, out0;
    void *so;
    int (*last_event)(void);

    CHECK(element && in_caps && out_caps, "caps fixtures");
    in0 = refcount(in_caps);
    out0 = refcount(out_caps);
    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, in_caps, out_caps, &err),
          err ? err->message : "open with caps");
    g_clear_error(&err);
    CHECK(refcount(in_caps) == in0 + 1, "SetInitParams refs in caps");
    CHECK(refcount(out_caps) == out0 + 1, "SetInitParams refs out caps");

    event = gst_event_new_eos();
    CHECK(nvds_customlib_handle_event(&lib, event) == 1, "HandleEvent");
    so = noload(CXX_LIB);
    last_event = so ? dlsym(so, "ids_test_last_event") : NULL;
    CHECK(last_event && last_event() == (int)GST_EVENT_EOS, "EOS forwarded");
    gst_event_unref(event);
    if (so)
        dlclose(so);

    query = nvds_customlib_query(&lib);
    CHECK(query && strcmp(query, "cxx-ids") == 0, "QueryProperties");
    g_free(query);

    /* The library owns the othercaps reference it is given. */
    got = nvds_customlib_get_compatible_caps(&lib, GST_PAD_SINK, in_caps, gst_caps_ref(out_caps));
    CHECK(got && gst_caps_is_equal(got, out_caps), "compatible caps returns othercaps");
    if (got)
        gst_caps_unref(got);
    CHECK(refcount(out_caps) == out0 + 1, "othercaps reference consumed by the library");

    got = nvds_customlib_get_compatible_caps(&lib, GST_PAD_SINK, rgb, gst_caps_ref(rgb));
    CHECK(got && gst_caps_is_empty(got), "RGB is an empty caps intersection");
    if (got)
        gst_caps_unref(got);

    nvds_customlib_close(&lib);
    CHECK(refcount(in_caps) == in0, "in caps unref on destroy");
    CHECK(refcount(out_caps) == out0, "out caps unref on destroy");
    gst_caps_unref(in_caps);
    gst_caps_unref(out_caps);
    gst_caps_unref(rgb);
    gst_object_unref(element);
}

static void test_inflight(void)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64, NULL);
    void *so;
    int (*inflight)(void);
    int before;
    GstMapInfo map;

    CHECK(element && buf, "inflight fixtures");
    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, NULL, NULL, &err), "open hold");
    g_clear_error(&err);
    CHECK(nvds_customlib_set_property(&lib, "mode", "hold") == 1, "mode=hold");
    before = refcount(buf);
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "hold process");
    CHECK(refcount(buf) == before + 1, "ProcessBuffer took a ref");
    so = noload(CXX_LIB);
    inflight = so ? dlsym(so, "ids_test_inflight") : NULL;
    CHECK(inflight && inflight() == 1, "in-flight buffer counted");
    if (so)
        dlclose(so);
    nvds_customlib_close(&lib);
    CHECK(refcount(buf) == before, "destructor dropped the in-flight ref");
    CHECK(gst_buffer_map(buf, &map, GST_MAP_READ), "caller buffer still maps");
    gst_buffer_unmap(buf, &map);
    gst_buffer_unref(buf);
    gst_object_unref(element);
}

static GstBuffer *rgba_column(int col, GstClockTime pts)
{
    GstVideoInfo info;
    GstBuffer *buf;
    GstVideoMeta *meta;
    guint8 *data;
    int x, y;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 64, 8);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    meta =
        gst_buffer_add_video_meta_full(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, 64, 8,
                                       GST_VIDEO_INFO_N_PLANES(&info), info.offset, info.stride);
    CHECK(meta != NULL, "video meta");
    {
        GstMapInfo map;
        if (gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
            memset(map.data, 0, map.size);
            data = map.data;
            for (y = 0; y < 8; y++) {
                guint8 *row = data + y * info.stride[0];
                for (x = 0; x < 64; x++) {
                    if (x == col) {
                        row[x * 4 + 0] = 255;
                        row[x * 4 + 1] = 255;
                        row[x * 4 + 2] = 255;
                        row[x * 4 + 3] = 255;
                    }
                }
            }
            gst_buffer_unmap(buf, &map);
        }
    }
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void attach_batch(GstBuffer *buf)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);

    nvds_add_frame_meta_to_batch(batch, frame);
    gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
}

static int brightest_rgba(GstBuffer *buf)
{
    GstVideoInfo info;
    GstVideoFrame frame;
    int best_x = 0;
    uint64_t best = 0;
    int x, y;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 64, 8);
    if (!gst_video_frame_map(&frame, &info, buf, GST_MAP_READ))
        return -1;
    for (x = 0; x < 64; x++) {
        uint64_t sum = 0;
        for (y = 0; y < 8; y++) {
            guint8 *p = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&frame, 0) +
                        y * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0) + x * 4;
            sum += (77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8;
        }
        if (sum > best) {
            best = sum;
            best_x = x;
        }
    }
    gst_video_frame_unmap(&frame);
    return best_x;
}

static void test_orient_and_results(void)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    gchar *dir = g_dir_make_tmp("nvdsvt-XXXXXX", NULL);
    gchar *cfg = g_build_filename(dir, "match.yaml", NULL);
    gchar *props;
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsUserMeta *user;
    int column;
    float center = 0.5f;
    float can_width = 1.f;
    float yaw = 0.f;
    float expected;
    int implied;
    uint8_t *pixels;
    NvBufSurface *surf;
    NvBufSurfaceParams *sp;

    CHECK(g_file_set_contents(cfg, "center: 0.5\ncan_width: 1.0\n", -1, NULL), "write yaml");
    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_AUTO, element, NULL, NULL, &err),
          "orient open");
    g_clear_error(&err);
    CHECK(nvds_customlib_set_property(&lib, "config-file", "/no/such/can.yaml") == 0,
          "missing config-file is rejected");
    CHECK(nvds_customlib_set_property(&lib, "config-file", cfg) == 1, "config-file accepted");
    CHECK(nvds_customlib_set_property(&lib, "reject", "1") == 0, "reject property");

    buf = rgba_column(43, 0);
    attach_batch(buf);
    column = brightest_rgba(buf);
    CHECK(column == 43, "test image column");
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "orient process");
    batch = gst_buffer_get_nvds_batch_meta(buf);
    frame = batch ? (NvDsFrameMeta *)batch->frame_meta_list->data : NULL;
    user = frame ? (NvDsUserMeta *)frame->frame_user_meta_list->data : NULL;
    CHECK(user && user->base_meta.meta_type == (NvDsMetaType)(NVDS_GST_CUSTOM_META + 100),
          "can result meta type");
    if (user && user->user_meta_data)
        yaw = *(float *)user->user_meta_data;
    expected = (((float)column + 0.5f) / 64.f - center) * 360.f * can_width;
    implied = (int)lround((((double)yaw / (360.0 * can_width)) + center) * 64.0 - 0.5);
    CHECK(fabsf(yaw - expected) < 0.05f, "yaw matches the column formula");
    CHECK(implied >= 0 && abs(implied - column) <= 1, "yaw decodes to the bright column");
    CHECK(frame && frame->display_meta_list, "display meta attached");
    if (frame && frame->display_meta_list) {
        NvDsDisplayMeta *display = frame->display_meta_list->data;
        char text[64];
        snprintf(text, sizeof(text), "yaw: %.03f", yaw);
        CHECK(display->num_labels == 1 && display->text_params[0].display_text &&
                  strcmp(display->text_params[0].display_text, text) == 0,
              "display text yaw: %.03f");
    }
    gst_buffer_unref(buf);

    /* Host GRAY8 surface, no video meta. Independent of the RGBA path above. */
    pixels = g_malloc0(64 * 4);
    {
        int y;
        for (y = 0; y < 4; y++)
            pixels[y * 64 + 10] = 200;
    }
    surf = g_new0(NvBufSurface, 1);
    sp = g_new0(NvBufSurfaceParams, 1);
    surf->gpuId = 0;
    surf->batchSize = 1;
    surf->numFilled = 1;
    surf->memType = NVBUF_MEM_SYSTEM;
    surf->surfaceList = sp;
    sp->width = 64;
    sp->height = 4;
    sp->pitch = 64;
    sp->colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    sp->dataPtr = pixels;
    sp->planeParams.num_planes = 1;
    sp->planeParams.width[0] = 64;
    sp->planeParams.height[0] = 4;
    sp->planeParams.pitch[0] = 64;
    sp->planeParams.bytesPerPix[0] = 1;
    buf = gst_buffer_new();
    attach_batch(buf);
    gst_mini_object_set_qdata(GST_MINI_OBJECT(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, NULL);
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "system surface orient");
    batch = gst_buffer_get_nvds_batch_meta(buf);
    frame = (NvDsFrameMeta *)batch->frame_meta_list->data;
    user = (NvDsUserMeta *)frame->frame_user_meta_list->data;
    yaw = *(float *)user->user_meta_data;
    expected = ((10.f + 0.5f) / 64.f - 0.5f) * 360.f;
    CHECK(fabsf(yaw - expected) < 0.05f, "GRAY8 surface yaw");
    gst_buffer_unref(buf);
    g_free(sp);
    g_free(surf);
    g_free(pixels);

    CHECK(nvds_customlib_set_property(&lib, "mode", "contract") == 1, "back to contract");
    CHECK(nvds_customlib_set_property(&lib, "result", "drop") == 1, "result drop");
    buf = gst_buffer_new();
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_DROP, "drop code");
    gst_buffer_unref(buf);
    CHECK(nvds_customlib_set_property(&lib, "result", "async") == 1, "result async");
    buf = gst_buffer_new();
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_ASYNC, "async code");
    gst_buffer_unref(buf);
    CHECK(nvds_customlib_set_property(&lib, "result", "error") == 1, "result error");
    buf = gst_buffer_new();
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_ERROR, "error code");
    gst_buffer_unref(buf);
    buf = gst_buffer_new();
    CHECK(nvds_customlib_set_property(&lib, "mode", "orient") == 1, "orient without meta");
    CHECK(nvds_customlib_process(&lib, buf) == NVDS_CUSTOM_BUFFER_ERROR,
          "orient without batch meta");
    gst_buffer_unref(buf);

    nvds_customlib_close(&lib);
    props = g_strdup_printf("customlib-abi=cxx\ncustomlib-name=%s\ncustomlib-props=result:ok\n",
                            CXX_LIB);
    {
        gchar *abi_path = g_build_filename(dir, "abi.txt", NULL);
        GstElement *vt = gst_element_factory_make("nvdsvideotemplate", NULL);
        gchar *got = NULL;
        CHECK(g_file_set_contents(abi_path, props, -1, NULL), "abi config");
        g_object_set(vt, "config-file", abi_path, NULL);
        g_object_get(vt, "customlib-abi", &got, NULL);
        CHECK(got && strcmp(got, "cxx") == 0, "config key customlib-abi");
        g_free(got);
        gst_object_unref(vt);
        g_free(abi_path);
    }
    g_free(props);
    g_free(cfg);
    rmdir(dir);
    g_free(dir);
    gst_object_unref(element);
}

static void push_one(const char *abi, const char *prop, int expect_sample, int expect_error)
{
    GError *err = NULL;
    gchar *desc;
    GstElement *pipe, *src, *sink, *vt;
    GstBuffer *buf;
    GstSample *sample = NULL;
    GstBus *bus;
    GstMessage *msg;

    desc = g_strdup_printf("appsrc name=s format=time is-live=false block=true "
                           "caps=video/x-raw,format=RGBA,width=64,height=8,framerate=30/1 ! "
                           "nvdsvideotemplate name=vt customlib-name=\"%s\" customlib-abi=%s ! "
                           "appsink name=out sync=false drop=false wait-on-eos=false",
                           CXX_LIB, abi);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, err ? err->message : "parse");
    g_clear_error(&err);
    if (!pipe)
        return;
    vt = gst_bin_get_by_name(GST_BIN(pipe), "vt");
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    if (prop)
        g_object_set(vt, "customlib-props", prop, NULL);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    buf = rgba_column(1, 0);
    CHECK(gst_app_src_push_buffer(GST_APP_SRC(src), buf) == GST_FLOW_OK || expect_error, "push");
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND);
    if (expect_sample)
        CHECK(sample != NULL, "expected a sample");
    else
        CHECK(sample == NULL, "drop/async/error produced no sample");
    if (sample)
        gst_sample_unref(sample);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 2 * GST_SECOND,
                                     expect_error ? GST_MESSAGE_ERROR : GST_MESSAGE_EOS);
    if (expect_error)
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR, "process error on the bus");
    else
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS after result code");
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(vt);
    gst_object_unref(pipe);
}

static void test_element_property(void)
{
    GstElement *vt = gst_element_factory_make("nvdsvideotemplate", NULL);
    GParamSpec *ps;
    gchar *abi = NULL;

    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(vt), "customlib-abi");
    CHECK(ps != NULL, "customlib-abi property");
    g_object_get(vt, "customlib-abi", &abi, NULL);
    CHECK(abi && strcmp(abi, "auto") == 0, "abi default auto");
    g_free(abi);
    g_object_set(vt, "customlib-abi", "cxx", NULL);
    g_object_get(vt, "customlib-abi", &abi, NULL);
    CHECK(abi && strcmp(abi, "cxx") == 0, "abi roundtrip");
    g_free(abi);
    g_object_set(vt, "customlib-name", CXX_LIB, "customlib-abi", "nope", NULL);
    CHECK(gst_element_set_state(vt, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE,
          "bad abi fails start");
    gst_element_set_state(vt, GST_STATE_NULL);
    gst_object_unref(vt);

    push_one("cxx", "result:ok", 1, 0);
    push_one("auto", "result:drop", 0, 0);
    push_one("auto", "result:async", 0, 0);
    push_one("cxx", "result:error", 0, 1);
}

static void test_cxx_exceptions_and_null_guards(void)
{
    NvDsCustomLib lib;
    GError *err = NULL;
    GstElement *element = gst_element_factory_make("nvdsvideotemplate", NULL);
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=NV12,width=16,height=16");
    NvDsCustomLibCreateParams params;

    CHECK(element != NULL && caps != NULL, "element and caps for C++ exception tests");
    if (!element || !caps)
        goto done;

    /* Missing dl handle or element fails bind cleanly. */
    memset(&lib, 0, sizeof(lib));
    memset(&params, 0, sizeof(params));
    CHECK(!nvds_customlib_bind_cxx(&lib, &params, &err) && err != NULL,
          "bind_cxx rejects unopened lib");
    g_clear_error(&err);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, NULL, NULL, NULL, &err) && err != NULL,
          "bind_cxx rejects NULL element");
    g_clear_error(&err);

    /* CreateCustomAlgoCtx throwing std::exception and non-std exception. */
    g_setenv("MAINSTREAM_TEST_CXX_FAULT", "create_throw_std", TRUE);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, NULL, NULL, &err) && err &&
              strstr(err->message, "create boom") != NULL,
          "CreateCustomAlgoCtx std::exception caught");
    g_clear_error(&err);

    g_setenv("MAINSTREAM_TEST_CXX_FAULT", "create_throw_int", TRUE);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, NULL, NULL, &err) &&
              err != NULL,
          "CreateCustomAlgoCtx unknown exception caught");
    g_clear_error(&err);

    /* SetInitParams during open (when in_caps & out_caps are non-NULL). */
    g_setenv("MAINSTREAM_TEST_CXX_FAULT", "init_throw_std", TRUE);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, caps, caps, &err) && err &&
              strstr(err->message, "init boom") != NULL,
          "SetInitParams std::exception caught");
    g_clear_error(&err);

    g_setenv("MAINSTREAM_TEST_CXX_FAULT", "init_throw_int", TRUE);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, caps, caps, &err) &&
              err != NULL,
          "SetInitParams unknown exception caught");
    g_clear_error(&err);

    g_setenv("MAINSTREAM_TEST_CXX_FAULT", "init_false", TRUE);
    CHECK(!open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, caps, caps, &err) && err &&
              strstr(err->message, "returned false") != NULL,
          "SetInitParams returning false rejected");
    g_clear_error(&err);
    g_unsetenv("MAINSTREAM_TEST_CXX_FAULT");

    /* Open cleanly and test NULL-ctx guards + method exception catching + unknown BufferResult. */
    CHECK(open_lib(&lib, CXX_LIB, NVDS_CUSTOMLIB_ABI_CXX, element, caps, caps, &err),
          err ? err->message : "open cxx with caps");
    g_clear_error(&err);

    /* NULL ctx guards on every bound adapter function. */
    lib.destroy(NULL);
    CHECK(lib.set_property(NULL, "k", "v") == 0, "set_property NULL ctx");
    CHECK(lib.set_property(lib.ctx, NULL, "v") == 0, "set_property NULL key");
    CHECK(lib.set_init_params(NULL, NULL) == 0, "set_init_params NULL ctx");
    CHECK(lib.handle_event(NULL, NULL) == 0, "handle_event NULL ctx");
    CHECK(lib.get_compatible_caps(NULL, GST_PAD_SINK, caps, caps) == NULL,
          "get_compatible_caps NULL ctx");
    CHECK(lib.process(NULL, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "process NULL ctx");
    CHECK(lib.query(NULL) == NULL, "query NULL ctx");

    /* Exception-catching across every adapter method. */
    CHECK(lib.set_property(lib.ctx, "throw", "prop") == 0, "SetProperty exception caught");
    CHECK(lib.set_property(lib.ctx, "throw", "init") == 1, "arm init throw");
    CHECK(lib.set_init_params(lib.ctx, NULL) == 0, "SetInitParams exception caught");
    CHECK(lib.set_property(lib.ctx, "throw", "event") == 1, "arm event throw");
    CHECK(lib.handle_event(lib.ctx, NULL) == 0, "HandleEvent exception caught");
    CHECK(lib.set_property(lib.ctx, "throw", "caps") == 1, "arm caps throw");
    CHECK(lib.get_compatible_caps(lib.ctx, GST_PAD_SINK, caps, caps) == NULL,
          "GetCompatibleCaps exception caught");
    CHECK(lib.set_property(lib.ctx, "throw", "process") == 1, "arm process throw");
    CHECK(lib.process(lib.ctx, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "ProcessBuffer exception caught");
    CHECK(lib.set_property(lib.ctx, "throw", "query") == 1, "arm query throw");
    CHECK(lib.query(lib.ctx) == NULL, "QueryProperties exception caught");

    /* Disarm throw and verify unknown BufferResult enum maps to ERROR. */
    CHECK(lib.set_property(lib.ctx, "throw", "") == 1, "disarm throw");
    CHECK(lib.set_property(lib.ctx, "result", "unknown") == 1, "set unknown result");
    CHECK(lib.process(lib.ctx, NULL) == NVDS_CUSTOM_BUFFER_ERROR,
          "unknown BufferResult maps to ERROR");

    nvds_customlib_close(&lib);

done:
    if (caps)
        gst_caps_unref(caps);
    if (element)
        gst_object_unref(element);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsvideotemplate_register(NULL), "register");
    test_selection();
    test_caps_events_query();
    test_inflight();
    test_orient_and_results();
    test_element_property();
    test_cxx_exceptions_and_null_guards();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("customlib ABI ok\n");
    return 0;
}
