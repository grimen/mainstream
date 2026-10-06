/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Issue #752, written from the Done text before the pad change:
 *
 *   The VA/DMABUF decode pad advertises memory:NVMM. The buffer stays
 *   VA/DMABUF. nvurisrcbin presents that feature when the app does not set
 *   va-memory. A stock cb_newpad that accepts a pad only when its caps
 *   feature is memory:NVMM links the decoder. No edit under src/apps.
 *
 * The checks read the live pad and the live buffer. A template string that
 * mentions memory:NVMM is not the result.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 8

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint buffers;
    guint device_buffers;
    gboolean nvmm_caps;
    gboolean used_va;
    gboolean inner_device;
    gchar *caps_text;
    gchar *inner_caps;
    gchar *mem_type;
    gchar *factories;
    GstPad *pad;
} ProbeCtx;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean caps_have_nvmm(const GstCaps *caps)
{
    GstCapsFeatures *feat;

    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) == 0)
        return FALSE;
    feat = gst_caps_get_features(caps, 0);
    return feat && gst_caps_features_contains(feat, "memory:NVMM");
}

/* A VA surface is GstVaAllocator ("VAMemory"), not GstDmaBufAllocator.
 * A host download is system memory and must not pass. */
static gboolean memory_is_va_or_dmabuf(GstMemory *mem)
{
    const gchar *kind;

    if (!mem)
        return FALSE;
    if (gst_is_dmabuf_memory(mem) || gst_memory_is_type(mem, "VAMemory"))
        return TRUE;
    kind = mem->allocator ? G_OBJECT_TYPE_NAME(mem->allocator) : NULL;
    return kind && g_str_has_prefix(kind, "GstVa");
}

static gboolean buffer_is_va_or_dmabuf(GstBuffer *buf)
{
    guint i, n;

    if (!buf)
        return FALSE;
    n = gst_buffer_n_memory(buf);
    if (n == 0)
        return FALSE;
    for (i = 0; i < n; i++) {
        if (!memory_is_va_or_dmabuf(gst_buffer_peek_memory(buf, i)))
            return FALSE;
    }
    return TRUE;
}

static gboolean caps_are_va_or_dmabuf(const GstCaps *caps)
{
    GstCapsFeatures *feat;

    if (!caps || gst_caps_is_empty(caps) || gst_caps_get_size(caps) == 0)
        return FALSE;
    feat = gst_caps_get_features(caps, 0);
    return feat && (gst_caps_features_contains(feat, "memory:VAMemory") ||
                    gst_caps_features_contains(feat, "memory:DMABuf"));
}

/* A NULL caps read after GST_STATE_NULL must not erase a live observation. */
static void note_caps(ProbeCtx *ctx, const GstCaps *caps)
{
    if (!caps || gst_caps_is_empty(caps))
        return;
    g_free(ctx->caps_text);
    ctx->caps_text = gst_caps_to_string(caps);
    ctx->nvmm_caps = caps_have_nvmm(caps);
}

static void note_memory(ProbeCtx *ctx, GstBuffer *buf)
{
    GstMemory *mem;

    if (ctx->mem_type || !buf || gst_buffer_n_memory(buf) == 0)
        return;
    mem = gst_buffer_peek_memory(buf, 0);
    if (mem && mem->allocator)
        ctx->mem_type = g_strdup(G_OBJECT_TYPE_NAME(mem->allocator));
    else
        ctx->mem_type = g_strdup(mem ? "no-allocator" : "no-memory");
}

static GstPadProbeReturn watch_pad(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeCtx *ctx = user;

    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_CAPS) {
            GstCaps *caps = NULL;
            gst_event_parse_caps(ev, &caps);
            note_caps(ctx, caps);
        }
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        GstCaps *cur = gst_pad_get_current_caps(pad);
        ctx->buffers++;
        note_memory(ctx, buf);
        if (buffer_is_va_or_dmabuf(buf))
            ctx->device_buffers++;
        if (cur) {
            note_caps(ctx, cur);
            gst_caps_unref(cur);
        }
    }
    if (!ctx->pad)
        ctx->pad = gst_object_ref(pad);
    return GST_PAD_PROBE_OK;
}

static gboolean va_decode_present(void)
{
    return access("/dev/dri/renderD128", R_OK) == 0 && have_factory("vah264dec") &&
           (have_factory("x264enc") || have_factory("vah264enc")) && have_factory("h264parse");
}

static gchar *bin_factory_names(GstBin *bin)
{
    GstIterator *it;
    GString *names = g_string_new("");

    it = gst_bin_iterate_recurse(bin);
    for (;;) {
        GValue v = G_VALUE_INIT;
        GstIteratorResult r = gst_iterator_next(it, &v);
        if (r == GST_ITERATOR_OK) {
            GstElement *e = g_value_get_object(&v);
            GstElementFactory *f = gst_element_get_factory(e);
            const char *name = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
            if (name)
                g_string_append_printf(names, "%s ", name);
            g_value_unset(&v);
        }
        else if (r == GST_ITERATOR_RESYNC)
            gst_iterator_resync(it);
        else
            break;
    }
    gst_iterator_free(it);
    return g_string_free(names, FALSE);
}

static gboolean bin_has_factory_prefix(GstBin *bin, const char *prefix)
{
    GstIterator *it;
    gboolean found = FALSE;

    it = gst_bin_iterate_recurse(bin);
    for (;;) {
        GValue v = G_VALUE_INIT;
        GstIteratorResult r = gst_iterator_next(it, &v);
        if (r == GST_ITERATOR_OK) {
            GstElement *e = g_value_get_object(&v);
            GstElementFactory *f = gst_element_get_factory(e);
            const char *name = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
            if (name && g_str_has_prefix(name, prefix))
                found = TRUE;
            g_value_unset(&v);
        }
        else if (r == GST_ITERATOR_RESYNC)
            gst_iterator_resync(it);
        else
            break;
    }
    gst_iterator_free(it);
    return found;
}

/* Snapshot caps and the inner factory before NULL. uridecodebin drops
 * autoplugged children on the way to NULL, and current caps go with them. */
static void snapshot_live(GstElement *pipe, ProbeCtx *ctx)
{
    if (!ctx)
        return;
    if (ctx->pad) {
        GstCaps *cur = gst_pad_get_current_caps(ctx->pad);
        if (cur) {
            note_caps(ctx, cur);
            gst_caps_unref(cur);
        }
    }
    ctx->used_va = bin_has_factory_prefix(GST_BIN(pipe), "vah264dec");
    if (!ctx->used_va) {
        g_free(ctx->factories);
        ctx->factories = bin_factory_names(GST_BIN(pipe));
    }
    {
        GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipe));
        for (;;) {
            GValue v = G_VALUE_INIT;
            GstIteratorResult r = gst_iterator_next(it, &v);
            if (r == GST_ITERATOR_OK) {
                GstElement *e = g_value_get_object(&v);
                GstElementFactory *f = gst_element_get_factory(e);
                const char *name = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
                if (name && g_str_has_prefix(name, "vah264dec")) {
                    GstPad *isrc = gst_element_get_static_pad(e, "src");
                    GstCaps *icaps = isrc ? gst_pad_get_current_caps(isrc) : NULL;
                    g_free(ctx->inner_caps);
                    ctx->inner_caps = icaps ? gst_caps_to_string(icaps) : NULL;
                    ctx->inner_device = caps_are_va_or_dmabuf(icaps);
                    if (icaps)
                        gst_caps_unref(icaps);
                    if (isrc)
                        gst_object_unref(isrc);
                }
                g_value_unset(&v);
            }
            else if (r == GST_ITERATOR_RESYNC)
                gst_iterator_resync(it);
            else
                break;
        }
        gst_iterator_free(it);
    }
}

static gboolean run_to_eos(GstElement *pipe, const char *what, ProbeCtx *ctx)
{
    GstBus *bus;
    GstMessage *msg;
    gboolean eos = FALSE;

    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, what);
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL %s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        CHECK(eos, what);
    }
    if (msg)
        gst_message_unref(msg);
    snapshot_live(pipe, ctx);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    return eos;
}

static gchar *write_clip(void)
{
    const char *enc = have_factory("x264enc")
                          ? "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15"
                          : "vah264enc";
    const char *fmt = have_factory("x264enc") ? "I420" : "NV12";
    const char *mux = have_factory("qtmux") ? "qtmux" : (have_factory("mp4mux") ? "mp4mux" : NULL);
    gchar *path = NULL;
    gint fd;
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe;

    CHECK(mux != NULL, "mp4 mux for the file source");
    if (!mux)
        return NULL;
    fd = g_file_open_tmp("nvmm-pad-XXXXXX.mp4", &path, &err);
    if (fd < 0) {
        fprintf(stderr, "FAIL clip path: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return NULL;
    }
    close(fd);
    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                           "%s ! h264parse ! %s ! filesink location=%s",
                           NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, mux, path);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "clip pipeline");
    if (!pipe) {
        fprintf(stderr, "FAIL clip parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_free(path);
        return NULL;
    }
    if (!run_to_eos(pipe, "clip reaches EOS", NULL)) {
        gst_object_unref(pipe);
        g_free(path);
        return NULL;
    }
    gst_object_unref(pipe);
    return path;
}

static void finish_probe(ProbeCtx *ctx, const char *what, gboolean device)
{
    printf("%s caps: %s buffers=%u device_buffers=%u memory=%s inner=%s\n", what,
           ctx->caps_text ? ctx->caps_text : "(none)", ctx->buffers, ctx->device_buffers,
           ctx->mem_type ? ctx->mem_type : "(none)", ctx->inner_caps ? ctx->inner_caps : "(none)");
    if (!ctx->used_va && ctx->factories)
        fprintf(stderr, "factories: %s\n", ctx->factories);
    CHECK(ctx->nvmm_caps, "live pad caps feature is memory:NVMM");
    CHECK(ctx->buffers >= 1, "decoded at least one buffer");
    if (device) {
        CHECK(ctx->device_buffers == ctx->buffers, "buffer memory stayed VA/DMABUF");
        CHECK(ctx->inner_device, "vah264dec negotiated VA/DMABUF, not a host frame");
    }
    CHECK(ctx->used_va, "decode ran on vah264dec");
    g_free(ctx->caps_text);
    g_free(ctx->inner_caps);
    g_free(ctx->mem_type);
    g_free(ctx->factories);
    if (ctx->pad)
        gst_object_unref(ctx->pad);
}

/* Peer asks only for memory:NVMM. va-memory stays at the element default. */
static int test_decoder(void)
{
    const char *enc = have_factory("x264enc")
                          ? "x264enc tune=zerolatency speed-preset=ultrafast bframes=0"
                          : "vah264enc";
    const char *fmt = have_factory("x264enc") ? "I420" : "NV12";
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *dec;
    GstPad *src;
    ProbeCtx ctx = {0};
    gboolean va_memory = TRUE;

    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                           "%s ! h264parse ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                           "nvv4l2decoder name=dec ! video/x-raw(memory:NVMM) ! "
                           "fakesink name=sink sync=false",
                           NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "decoder pipeline");
    if (!pipe) {
        fprintf(stderr, "FAIL decoder parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
    CHECK(dec != NULL, "nvv4l2decoder");
    if (dec && g_object_class_find_property(G_OBJECT_GET_CLASS(dec), "va-memory")) {
        g_object_get(dec, "va-memory", &va_memory, NULL);
        CHECK(va_memory == FALSE, "app left va-memory unset");
    }
    src = dec ? gst_element_get_static_pad(dec, "src") : NULL;
    CHECK(src != NULL, "decoder src pad");
    if (src) {
        ctx.pad = gst_object_ref(src);
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          watch_pad, &ctx, NULL);
    }
    run_to_eos(pipe, "decoder reaches EOS", &ctx);
    finish_probe(&ctx, "nvv4l2decoder", TRUE);
    if (src)
        gst_object_unref(src);
    if (dec)
        gst_object_unref(dec);
    gst_object_unref(pipe);
    return g_fail ? 1 : 0;
}

static void urisrc_pad_added(GstElement *element, GstPad *pad, gpointer user)
{
    ProbeCtx *ctx = user;
    GstCaps *caps;

    (void)element;
    caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    if (caps && gst_caps_get_size(caps) > 0 &&
        g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "video")) {
        if (!ctx->pad)
            ctx->pad = gst_object_ref(pad);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          watch_pad, ctx, NULL);
    }
    if (caps)
        gst_caps_unref(caps);
}

static int test_urisrcbin(void)
{
    gchar *path;
    gchar *uri;
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *src;
    ProbeCtx ctx = {0};

    path = write_clip();
    if (!path)
        return 1;
    uri = gst_filename_to_uri(path, &err);
    CHECK(uri != NULL, "file uri");
    if (!uri) {
        g_free(path);
        return 1;
    }
    /* No va-memory property is set on nvurisrcbin or on any child. */
    desc = g_strdup_printf("nvurisrcbin name=src uri=%s ! fakesink sync=false", uri);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "nvurisrcbin pipeline");
    if (!pipe) {
        fprintf(stderr, "FAIL nvurisrcbin parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_free(uri);
        g_free(path);
        return 1;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    CHECK(src != NULL, "nvurisrcbin");
    CHECK(src && g_object_class_find_property(G_OBJECT_GET_CLASS(src), "va-memory") == NULL,
          "the app has no va-memory property to set");
    if (src)
        g_signal_connect(src, "pad-added", G_CALLBACK(urisrc_pad_added), &ctx);
    run_to_eos(pipe, "nvurisrcbin reaches EOS", &ctx);
    finish_probe(&ctx, "nvurisrcbin", FALSE);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);
    g_free(uri);
    remove(path);
    g_free(path);
    return g_fail ? 1 : 0;
}

static void stock_cb_newpad(GstElement *decodebin, GstPad *decoder_src_pad, gpointer data)
{
    GstElement *downstream = data;
    GstCaps *caps;
    const GstStructure *str;
    const gchar *name;
    GstCapsFeatures *features;
    ProbeCtx *ctx;

    (void)decodebin;
    ctx = g_object_get_data(G_OBJECT(downstream), "probe");
    caps = gst_pad_get_current_caps(decoder_src_pad);
    if (!caps)
        caps = gst_pad_query_caps(decoder_src_pad, NULL);
    if (!caps || gst_caps_get_size(caps) == 0) {
        if (caps)
            gst_caps_unref(caps);
        return;
    }
    str = gst_caps_get_structure(caps, 0);
    name = gst_structure_get_name(str);
    features = gst_caps_get_features(caps, 0);
    /* deepstream-test3 cb_newpad: link only when the feature is memory:NVMM. */
    if (name && !strncmp(name, "video", 5) && features &&
        gst_caps_features_contains(features, "memory:NVMM")) {
        GstPad *sinkpad = gst_element_get_static_pad(downstream, "sink");
        if (sinkpad && gst_pad_link(decoder_src_pad, sinkpad) == GST_PAD_LINK_OK) {
            g_object_set_data(G_OBJECT(downstream), "linked", GINT_TO_POINTER(1));
            if (ctx && !ctx->pad)
                ctx->pad = gst_object_ref(decoder_src_pad);
            gst_pad_add_probe(decoder_src_pad,
                              GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                              watch_pad, ctx, NULL);
        }
        if (sinkpad)
            gst_object_unref(sinkpad);
    }
    gst_caps_unref(caps);
}

static void assert_apps_unmodified(void)
{
    gchar *cmd;
    gchar *out = NULL;
    gchar *err = NULL;
    gint status = -1;
    GError *gerr = NULL;
    gboolean ok;

    cmd = g_strdup_printf("git -C \"%s\" diff --exit-code -- src/apps", MAINSTREAM_REPO_ROOT);
    ok = g_spawn_command_line_sync(cmd, &out, &err, &status, &gerr);
    CHECK(ok && gerr == NULL, "git diff src/apps");
    CHECK(status == 0, "src/apps sources unchanged");
    if (status != 0)
        fprintf(stderr, "%s%s\n", out ? out : "", err ? err : "");
    g_free(cmd);
    g_free(out);
    g_free(err);
    g_clear_error(&gerr);
}

static int test_cb_newpad(void)
{
    gchar *path;
    gchar *uri;
    GError *err = NULL;
    GstElement *pipe, *dec, *cap, *sink;
    GstCaps *nvmm;
    ProbeCtx ctx = {0};

    path = write_clip();
    if (!path)
        return 1;
    uri = gst_filename_to_uri(path, &err);
    CHECK(uri != NULL, "file uri");
    if (!uri) {
        g_free(path);
        return 1;
    }
    pipe = gst_pipeline_new("stock-link");
    dec = gst_element_factory_make("uridecodebin", "dec");
    cap = gst_element_factory_make("capsfilter", "nvmm");
    sink = gst_element_factory_make("fakesink", "sink");
    CHECK(pipe && dec && cap && sink, "stock link elements");
    if (!pipe || !dec || !cap || !sink) {
        g_free(uri);
        g_free(path);
        return 1;
    }
    g_object_set(dec, "uri", uri, NULL);
    nvmm = gst_caps_from_string("video/x-raw(memory:NVMM)");
    g_object_set(cap, "caps", nvmm, NULL);
    gst_caps_unref(nvmm);
    g_object_set(sink, "sync", FALSE, NULL);
    g_object_set_data(G_OBJECT(cap), "probe", &ctx);
    gst_bin_add_many(GST_BIN(pipe), dec, cap, sink, NULL);
    CHECK(gst_element_link(cap, sink), "capsfilter to fakesink");
    g_signal_connect(dec, "pad-added", G_CALLBACK(stock_cb_newpad), cap);
    run_to_eos(pipe, "stock cb_newpad reaches EOS", &ctx);
    CHECK(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cap), "linked")) == 1,
          "stock memory:NVMM check linked the decoder pad");
    finish_probe(&ctx, "cb_newpad", TRUE);
    assert_apps_unmodified();
    gst_object_unref(pipe);
    g_free(uri);
    remove(path);
    g_free(path);
    return g_fail ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *mode;
    int rc;

    gst_init(&argc, &argv);
    mode = argc > 1 ? argv[1] : "decoder";
    if (!have_factory("nvv4l2decoder") || !have_factory("nvurisrcbin")) {
        fprintf(stderr, "FAIL nvv4l2decoder or nvurisrcbin is not loaded\n");
        return 1;
    }
    if (!va_decode_present()) {
        fprintf(stderr, "FAIL VA decode is not available on this box\n");
        return 1;
    }
    if (strcmp(mode, "decoder") == 0)
        rc = test_decoder();
    else if (strcmp(mode, "urisrcbin") == 0)
        rc = test_urisrcbin();
    else if (strcmp(mode, "cb_newpad") == 0)
        rc = test_cb_newpad();
    else {
        fprintf(stderr, "FAIL unknown mode %s\n", mode);
        return 1;
    }
    if (rc == 0 && g_fail == 0)
        printf("nvmm %s: passed\n", mode);
    return rc;
}
