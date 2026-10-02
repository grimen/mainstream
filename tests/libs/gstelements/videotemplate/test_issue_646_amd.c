/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #646 AMD gate for the unmodified can-orientation property strings.
 * GRAY8 appsrc -> nvvideoconvert (nvbuf-memory-type 2) -> NVMM NV12 ->
 * nvstreammux -> nvdsvideotemplate -> fakesink. customlib-name and
 * customlib-props are read from the sample yaml. customlib-abi stays auto
 * so the C++ path is selected because the open library exports no C markers.
 *
 * The probe is the app's visualMetaUpdate: user meta NVDS_GST_CUSTOM_META+100
 * becomes display text "yaw: %.03f". Expected yaw is computed from the bytes
 * this process pushed and from center/can_width in the config-file the
 * library opens. A missing 7900 XT render node skips; a missing plugin or
 * runtime fails.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

/* Same payload as NvDsCanContextResultMeta in deepstream_can_context.hpp.
 * That header is not included (it pulls ds3d). Type id is NVDS_GST_CUSTOM_META+100. */
typedef struct NvDsCanContextResultMeta {
    float rotation;
} NvDsCanContextResultMeta;

#define FRAME_W 64
#define FRAME_H 32
#define FRAME_N 2

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static char *file_text(const char *path)
{
    gchar *text = NULL;
    if (!g_file_get_contents(path, &text, NULL, NULL))
        return NULL;
    return text;
}

static char *yaml_value(const char *text, const char *key)
{
    const char *p = text;
    size_t klen = strlen(key);

    if (!text)
        return NULL;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p;
        const char *v;
        size_t vl;
        while ((size_t)(s - p) < len && (*s == ' ' || *s == '\t'))
            s++;
        if ((size_t)(s - p) + klen < len && strncmp(s, key, klen) == 0 && s[klen] == ':') {
            v = s + klen + 1;
            while (*v == ' ' || *v == '\t')
                v++;
            vl = len - (size_t)(v - p);
            while (vl && (v[vl - 1] == '\r' || v[vl - 1] == ' ' || v[vl - 1] == '\t'))
                vl--;
            return g_strndup(v, vl);
        }
        if (!nl)
            break;
        p = nl + 1;
    }
    return NULL;
}

static int brightest_column(const uint8_t *gray, int width, int height)
{
    int best_x = 0;
    uint64_t best = 0;
    int x, y;

    for (x = 0; x < width; x++) {
        uint64_t sum = 0;
        for (y = 0; y < height; y++)
            sum += gray[(size_t)y * (size_t)width + (size_t)x];
        if (sum > best) {
            best = sum;
            best_x = x;
        }
    }
    return best_x;
}

typedef struct {
    int frames;
    int matched;
    int factory_ok;
    int device_frames;
    float center;
    float can_width;
    int expect_col;
    const char *lib_path;
} ProbeState;

static void visual_meta_update(GstBuffer *buf)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *l_frame;

    if (!batch)
        return;
    for (l_frame = batch->frame_meta_list; l_frame; l_frame = l_frame->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)l_frame->data;
        NvDsCanContextResultMeta *res = NULL;
        NvDsMetaList *l_user;
        NvDsDisplayMeta *display;
        NvOSD_TextParams *txt;

        for (l_user = frame->frame_user_meta_list; l_user; l_user = l_user->next) {
            NvDsUserMeta *user = (NvDsUserMeta *)l_user->data;
            if (user->base_meta.meta_type != (NvDsMetaType)(NVDS_GST_CUSTOM_META + 100))
                continue;
            res = (NvDsCanContextResultMeta *)user->user_meta_data;
            break;
        }
        if (!res)
            continue;
        display = nvds_acquire_display_meta_from_pool(batch);
        display->num_labels = 1;
        txt = &display->text_params[0];
        txt->display_text = (char *)g_malloc0(2048);
        snprintf(txt->display_text, 2047, "yaw: %.03f", res->rotation);
        txt->x_offset = 0;
        txt->y_offset = 40;
        txt->font_params.font_name = (char *)"Serif";
        txt->font_params.font_size = 10;
        txt->font_params.font_color.red = 1.0;
        txt->font_params.font_color.green = 1.0;
        txt->font_params.font_color.blue = 1.0;
        txt->font_params.font_color.alpha = 1.0;
        txt->set_bg_clr = 1;
        txt->text_bg_clr.red = 0.0;
        txt->text_bg_clr.green = 0.0;
        txt->text_bg_clr.blue = 0.0;
        txt->text_bg_clr.alpha = 1.0;
        nvds_add_display_meta_to_frame(frame, display);
    }
}

static int count_yaw_labels(NvDsFrameMeta *frame, const char *text)
{
    int n = 0;
    NvDsMetaList *l;

    for (l = frame->display_meta_list; l; l = l->next) {
        NvDsDisplayMeta *display = l->data;
        guint i;
        for (i = 0; i < display->num_labels && i < MAX_ELEMENTS_IN_DISPLAY_META; i++) {
            if (display->text_params[i].display_text &&
                strcmp(display->text_params[i].display_text, text) == 0)
                n++;
        }
    }
    return n;
}

static GstPadProbeReturn on_template_src(GstPad *pad, GstPadProbeInfo *info, gpointer ud)
{
    ProbeState *st = ud;
    GstBuffer *buf;
    NvBufSurface *surf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsUserMeta *user = NULL;
    NvDsMetaList *l_user;
    float yaw;
    float expected;
    int implied;
    char text[64];
    int labels;
    void *so;
    int (*was)(void);

    (void)pad;
    if (!(info->type & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    surf = (NvBufSurface *)gst_mini_object_get_qdata(GST_MINI_OBJECT(buf),
                                                     g_quark_from_static_string("nvbufsurface"));
    if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE)
        st->device_frames++;
    visual_meta_update(buf);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    frame = (batch && batch->frame_meta_list) ? batch->frame_meta_list->data : NULL;
    if (frame) {
        for (l_user = frame->frame_user_meta_list; l_user; l_user = l_user->next) {
            NvDsUserMeta *cand = l_user->data;
            if (cand->base_meta.meta_type == (NvDsMetaType)(NVDS_GST_CUSTOM_META + 100)) {
                user = cand;
                break;
            }
        }
    }
    st->frames++;
    if (!user || !user->user_meta_data) {
        fprintf(stderr, "FAIL: frame %d has no can result meta\n", st->frames);
        g_fail++;
        return GST_PAD_PROBE_OK;
    }
    yaw = ((NvDsCanContextResultMeta *)user->user_meta_data)->rotation;
    expected = (((float)st->expect_col + 0.5f) / (float)FRAME_W - st->center) * 360.f * st->can_width;
    implied = (int)lround((((double)yaw / (360.0 * st->can_width)) + st->center) * (double)FRAME_W - 0.5);
    snprintf(text, sizeof(text), "yaw: %.03f", yaw);
    labels = frame ? count_yaw_labels(frame, text) : 0;
    printf("output res: buf(%d), yaw: %.04f expected %.04f column %d\n", st->frames, yaw, expected,
           implied);
    printf("display %s labels=%d\n", text, labels);
    if (!isfinite(yaw) || fabsf(yaw - expected) > 15.f || abs(implied - st->expect_col) > 2) {
        fprintf(stderr, "FAIL: yaw %.04f is not within 2 columns of %d\n", yaw, st->expect_col);
        g_fail++;
    }
    else if (labels < 2) {
        fprintf(stderr, "FAIL: expected library and probe display text, saw %d\n", labels);
        g_fail++;
    }
    else {
        st->matched++;
    }
    if (!st->factory_ok && st->lib_path) {
        so = dlopen(st->lib_path, RTLD_NOW | RTLD_NOLOAD | RTLD_LOCAL);
        was = so ? dlsym(so, "ids_test_factory_was_element") : NULL;
        if (was && was() == 1)
            st->factory_ok = 1;
        if (so)
            dlclose(so);
    }
    return GST_PAD_PROBE_OK;
}

static int run_pipeline(const char *plugin_dir, const char *lib_name, const char *lib_props,
                        float center, float can_width, int expect_col)
{
    GstElement *pipe, *src, *conv, *cf, *mux, *vt, *sink;
    GstCaps *caps, *nvmm;
    GstPad *cf_src, *mux_sink, *vt_src;
    GstBus *bus;
    GstMessage *msg;
    ProbeState st;
    uint8_t *gray;
    int i;
    int rc = 1;

    gst_registry_scan_path(gst_registry_get(), plugin_dir);
    pipe = gst_pipeline_new("can646");
    src = gst_element_factory_make("appsrc", "src");
    conv = gst_element_factory_make("nvvideoconvert", "conv");
    cf = gst_element_factory_make("capsfilter", "cf");
    mux = gst_element_factory_make("nvstreammux", "mux");
    vt = gst_element_factory_make("nvdsvideotemplate", "vt");
    sink = gst_element_factory_make("fakesink", "sink");
    if (!src || !conv || !cf || !mux || !vt || !sink) {
        fprintf(stderr, "FAIL: missing element src=%p conv=%p cf=%p mux=%p vt=%p sink=%p\n",
                (void *)src, (void *)conv, (void *)cf, (void *)mux, (void *)vt, (void *)sink);
        return 1;
    }
    gst_bin_add_many(GST_BIN(pipe), src, conv, cf, mux, vt, sink, NULL);
    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "GRAY8", "width", G_TYPE_INT,
                               FRAME_W, "height", G_TYPE_INT, FRAME_H, "framerate", GST_TYPE_FRACTION,
                               10, 1, NULL);
    g_object_set(src, "format", GST_FORMAT_TIME, "is-live", FALSE, "block", TRUE, "caps", caps, NULL);
    gst_caps_unref(caps);
    g_object_set(conv, "nvbuf-memory-type", 2, NULL);
    nvmm = gst_caps_from_string("video/x-raw(memory:NVMM),format=NV12,width=64,height=32,framerate=10/1");
    g_object_set(cf, "caps", nvmm, NULL);
    gst_caps_unref(nvmm);
    g_object_set(mux, "batch-size", 1, "width", FRAME_W, "height", FRAME_H, "batched-push-timeout",
                 40000, "nvbuf-memory-type", 2, NULL);
    /* The sample yaml's strings. auto must select the C++ factory. */
    g_object_set(vt, "customlib-name", lib_name, "customlib-props", lib_props, NULL);
    g_object_set(sink, "sync", FALSE, NULL);
    if (!gst_element_link_many(src, conv, cf, NULL)) {
        fprintf(stderr, "FAIL: link appsrc convert capsfilter\n");
        return 1;
    }
    cf_src = gst_element_get_static_pad(cf, "src");
    mux_sink = gst_element_request_pad_simple(mux, "sink_0");
    if (!cf_src || !mux_sink || gst_pad_link(cf_src, mux_sink) != GST_PAD_LINK_OK) {
        fprintf(stderr, "FAIL: link capsfilter to nvstreammux sink_0\n");
        return 1;
    }
    if (!gst_element_link_many(mux, vt, sink, NULL)) {
        fprintf(stderr, "FAIL: link mux template fakesink\n");
        return 1;
    }
    memset(&st, 0, sizeof(st));
    st.center = center;
    st.can_width = can_width;
    st.expect_col = expect_col;
    st.lib_path = lib_name;
    vt_src = gst_element_get_static_pad(vt, "src");
    gst_pad_add_probe(vt_src, GST_PAD_PROBE_TYPE_BUFFER, on_template_src, &st, NULL);

    gst_element_set_state(pipe, GST_STATE_PLAYING);
    gray = g_malloc0((size_t)FRAME_W * FRAME_H);
    for (i = 0; i < FRAME_H; i++)
        gray[(size_t)i * FRAME_W + (size_t)expect_col] = 255;
    for (i = 0; i < FRAME_N; i++) {
        GstBuffer *buf = gst_buffer_new_allocate(NULL, (size_t)FRAME_W * FRAME_H, NULL);
        GstMapInfo map;
        GstFlowReturn fr;
        gst_buffer_map(buf, &map, GST_MAP_WRITE);
        memcpy(map.data, gray, map.size);
        gst_buffer_unmap(buf, &map);
        GST_BUFFER_PTS(buf) = (GstClockTime)i * GST_SECOND / 10;
        GST_BUFFER_DURATION(buf) = GST_SECOND / 10;
        fr = gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        if (fr != GST_FLOW_OK) {
            fprintf(stderr, "FAIL: push frame %d returned %d\n", i, (int)fr);
            g_fail++;
            break;
        }
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 45 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (!msg) {
        fprintf(stderr, "FAIL: pipeline timeout\n");
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL: %s (%s)\n", e ? e->message : "error", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    else {
        printf("End of stream\n");
        printf("Returned, stopping playback\n");
        if (st.frames == FRAME_N && st.matched == FRAME_N && st.factory_ok &&
            st.device_frames == FRAME_N && g_fail == 0) {
            printf("VERIFY_OK frames=%d device_frames=%d cxx_factory_element=1\n", st.frames,
                   st.device_frames);
            rc = 0;
        }
        else {
            fprintf(stderr, "FAIL: frames=%d matched=%d device=%d factory=%d checks=%d\n", st.frames,
                    st.matched, st.device_frames, st.factory_ok, g_fail);
        }
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    printf("Deleting pipeline\n");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(vt_src);
    gst_object_unref(cf_src);
    gst_element_release_request_pad(mux, mux_sink);
    gst_object_unref(mux_sink);
    gst_object_unref(pipe);
    g_free(gray);
    return rc;
}

int main(int argc, char **argv)
{
    const char *plugin_dir;
    const char *app_yaml;
    char *app_text;
    char *match_text;
    char *lib_name;
    char *lib_props;
    char *center_s;
    char *width_s;
    float center = 0.5f;
    float can_width = 1.f;
    uint8_t *gray;
    int col;
    int rc;

    if (!g_file_test("/dev/dri/renderD128", G_FILE_TEST_EXISTS)) {
        printf("SKIP: /dev/dri/renderD128 is absent\n");
        return 0;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: %s <plugin-dir> <ds_can_orientation_raw.yaml>\n", argv[0]);
        return 1;
    }
    plugin_dir = argv[1];
    app_yaml = argv[2];
    gst_init(&argc, &argv);
    app_text = file_text(app_yaml);
    match_text = file_text("config_video_template_can_match.yaml");
    if (!app_text || !match_text) {
        fprintf(stderr, "FAIL: cannot read the sample yaml or config_video_template_can_match.yaml\n");
        g_free(app_text);
        return 1;
    }
    lib_name = yaml_value(app_text, "customlib_name");
    lib_props = yaml_value(app_text, "customlib_props");
    center_s = yaml_value(match_text, "center");
    width_s = yaml_value(match_text, "can_width");
    if (!lib_name || !lib_props || !g_str_has_prefix(lib_props, "config-file:")) {
        fprintf(stderr, "FAIL: sample yaml is missing customlib_name/customlib_props\n");
        return 1;
    }
    if (center_s)
        center = strtof(center_s, NULL);
    if (width_s)
        can_width = strtof(width_s, NULL);
    gray = g_malloc0((size_t)FRAME_W * FRAME_H);
    {
        int y;
        for (y = 0; y < FRAME_H; y++)
            gray[(size_t)y * FRAME_W + 43] = 255;
    }
    col = brightest_column(gray, FRAME_W, FRAME_H);
    g_free(gray);
    printf("customlib-name=%s\n", lib_name);
    printf("customlib-props=%s\n", lib_props);
    printf("expect_column=%d center=%g can_width=%g\n", col, center, can_width);
    rc = run_pipeline(plugin_dir, lib_name, lib_props, center, can_width, col);
    g_free(lib_name);
    g_free(lib_props);
    g_free(center_s);
    g_free(width_s);
    g_free(app_text);
    g_free(match_text);
    return rc;
}
