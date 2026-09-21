/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for gst-nvdssr (issue #261).
 *
 * Derived from frozen includes/gst-nvdssr.h (NvDsSRCreate/Start/Stop/Destroy,
 * NvDsSRContainerType MP4/MKV, cacheSize) and the public nvurisrcbin
 * smart-record / smart-rec-cache / smart-rec-container names. GREEN
 * gst-nvdssr.c is Apache and CUDA-free; it is not compiled here.
 *
 * Gate: feed encoded buffers, start, stop, output container has ≥1 frame.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gst-nvdssr.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static guint32 be32(const guint8 *p)
{
    return ((guint32)p[0] << 24) | ((guint32)p[1] << 16) | ((guint32)p[2] << 8) | p[3];
}

static gboolean box_type(const guint8 *p, const char *cc)
{
    return memcmp(p + 4, cc, 4) == 0;
}

static guint count_mp4_samples(const guint8 *p, gsize n)
{
    gsize i = 0;
    while (i + 8 <= n) {
        guint32 size = be32(p + i);
        gsize hdr = 8;
        if (size == 1) {
            if (i + 16 > n)
                break;
            size = (guint32)(((guint64)be32(p + i + 8) << 32) | be32(p + i + 12));
            hdr = 16;
        }
        if (size < hdr || i + size > n) {
            if (size == 0)
                size = (guint32)(n - i);
            else
                break;
        }
        if (box_type(p + i, "stsz") && size >= hdr + 12) {
            const guint8 *body = p + i + hdr;
            return be32(body + 8);
        }
        if (box_type(p + i, "moov") || box_type(p + i, "trak") || box_type(p + i, "mdia") ||
            box_type(p + i, "minf") || box_type(p + i, "stbl")) {
            guint inner = count_mp4_samples(p + i + hdr, size - hdr);
            if (inner)
                return inner;
        }
        i += size ? size : hdr;
    }
    return 0;
}

static guint count_mkv_blocks(const guint8 *p, gsize n)
{
    gsize i;
    guint clusters = 0;
    for (i = 0; i + 4 < n; i++) {
        if (p[i] == 0x1F && p[i + 1] == 0x43 && p[i + 2] == 0xB6 && p[i + 3] == 0x75)
            clusters++;
    }
    if (clusters && n > 64)
        return 1;
    return 0;
}

static guint count_container_frames(const char *path)
{
    gchar *data = NULL;
    gsize len = 0;
    guint frames = 0;
    if (!g_file_get_contents(path, &data, &len, NULL) || !data || len < 8) {
        g_free(data);
        return 0;
    }
    if (len >= 8 && memcmp(data + 4, "ftyp", 4) == 0)
        frames = count_mp4_samples((const guint8 *)data, len);
    else if (len >= 4 && (guint8)data[0] == 0x1A && (guint8)data[1] == 0x45)
        frames = count_mkv_blocks((const guint8 *)data, len);
    g_free(data);
    return frames;
}

typedef struct {
    GMutex lock;
    gboolean called;
    char *filename;
    char *dirpath;
} RecCb;

static gpointer rec_cb(NvDsSRRecordingInfo *info, gpointer user)
{
    RecCb *cb = user;
    g_mutex_lock(&cb->lock);
    cb->called = TRUE;
    g_free(cb->filename);
    g_free(cb->dirpath);
    cb->filename = g_strdup(info && info->filename ? info->filename : "");
    cb->dirpath = g_strdup(info && info->dirpath ? info->dirpath : "");
    g_mutex_unlock(&cb->lock);
    return NULL;
}

static GstPadProbeReturn count_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

static void pump(GstElement *pipe, guint ms)
{
    GstBus *bus = gst_element_get_bus(pipe);
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end) {
        GstMessage *m =
            gst_bus_timed_pop_filtered(bus, 20 * GST_MSECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        g_main_context_iteration(NULL, FALSE);
        if (!m)
            continue;
        if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
            GError *err = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(m, &err, &dbg);
            fprintf(stderr, "pipeline error: %s (%s)\n", err ? err->message : "?", dbg ? dbg : "");
            g_clear_error(&err);
            g_free(dbg);
            g_fail++;
        }
        gst_message_unref(m);
    }
    gst_object_unref(bus);
}

static gchar *filesink_location(NvDsSRContext *ctx)
{
    gchar *loc = NULL;
    if (ctx && ctx->filesink)
        g_object_get(ctx->filesink, "location", &loc, NULL);
    return loc;
}

static gchar *resolve_clip(NvDsSRContext *ctx, RecCb *cb)
{
    gchar *loc = filesink_location(ctx);
    if (loc && g_strcmp0(loc, "/dev/null") != 0 && g_file_test(loc, G_FILE_TEST_IS_REGULAR))
        return loc;
    g_free(loc);
    g_mutex_lock(&cb->lock);
    if (cb->called && cb->filename && cb->filename[0]) {
        if (cb->dirpath && cb->dirpath[0])
            loc = g_build_filename(cb->dirpath, cb->filename, NULL);
        else
            loc = g_strdup(cb->filename);
        g_mutex_unlock(&cb->lock);
        return loc;
    }
    g_mutex_unlock(&cb->lock);
    return NULL;
}

static void test_invalid_args(void)
{
    NvDsSRInitParams params = {0};
    NvDsSRContext *ctx = (NvDsSRContext *)0x1;
    NvDsSRSessionId sid = 99;

    CHECK(NvDsSRCreate(NULL, &params) == NVDSSR_STATUS_INVALID_VAL, "Create null ctx");
    CHECK(NvDsSRCreate(&ctx, NULL) == NVDSSR_STATUS_INVALID_VAL, "Create null params");
    CHECK(NvDsSRStart(NULL, &sid, 0, 0, NULL) == NVDSSR_STATUS_INVALID_VAL, "Start null ctx");
    CHECK(NvDsSRStop(NULL, 0) == NVDSSR_STATUS_INVALID_VAL, "Stop null ctx");
    CHECK(NvDsSRDestroy(NULL) == NVDSSR_STATUS_INVALID_VAL, "Destroy null ctx");
}

static void test_create_ds_names(void)
{
    NvDsSRInitParams params = {0};
    NvDsSRContext *ctx = NULL;
    GstPad *sink, *asink;
    guint64 cache_ns = 0;

    params.containerType = NVDSSR_CONTAINER_MP4;
    params.cacheSize = 4;
    params.defaultDuration = 8;
    params.fileNamePrefix = (gchar *)"clip";
    CHECK(NvDsSRCreate(&ctx, &params) == NVDSSR_STATUS_OK, "Create MP4");
    CHECK(ctx != NULL, "ctx allocated");
    if (!ctx)
        return;
    CHECK(ctx->recordbin != NULL, "recordbin");
    CHECK(ctx->recordQue != NULL, "recordQue cache");
    CHECK(ctx->encodebin != NULL, "encodebin");
    CHECK(ctx->filesink != NULL, "filesink");
    CHECK(ctx->recordOn == FALSE, "recordOn default false");
    CHECK(ctx->initParams.cacheSize == 4, "cacheSize (smart-rec-cache) stored");
    CHECK(ctx->initParams.containerType == NVDSSR_CONTAINER_MP4,
          "containerType MP4 (smart-rec-container=0)");
    CHECK(ctx->initParams.defaultDuration == 8, "defaultDuration");
    CHECK(ctx->initParams.fileNamePrefix && strcmp(ctx->initParams.fileNamePrefix, "clip") == 0,
          "fileNamePrefix");
    g_object_get(ctx->recordQue, "max-size-time", &cache_ns, NULL);
    CHECK(cache_ns == (4 + 5) * GST_SECOND, "cache queue max-size is cacheSize+5 seconds");
    sink = gst_element_get_static_pad(ctx->recordbin, "sink");
    asink = gst_element_get_static_pad(ctx->recordbin, "asink");
    CHECK(sink != NULL, "recordbin sink");
    CHECK(asink != NULL, "recordbin asink");
    if (sink)
        gst_object_unref(sink);
    if (asink)
        gst_object_unref(asink);
    CHECK(NvDsSRStart(ctx, NULL, 1, 1, NULL) == NVDSSR_STATUS_INVALID_VAL, "Start null sessionId");
    CHECK(NvDsSRStop(ctx, 0) == NVDSSR_STATUS_INVALID_OP, "Stop before Start");
    CHECK(NvDsSRDestroy(ctx) == NVDSSR_STATUS_OK, "Destroy");
}

static void test_create_defaults_mkv(void)
{
    NvDsSRInitParams params = {0};
    NvDsSRContext *ctx = NULL;

    params.containerType = NVDSSR_CONTAINER_MKV;
    CHECK(NvDsSRCreate(&ctx, &params) == NVDSSR_STATUS_OK, "Create MKV");
    if (!ctx)
        return;
    CHECK(ctx->initParams.containerType == NVDSSR_CONTAINER_MKV, "smart-rec-container mkv");
    CHECK(ctx->initParams.cacheSize == 30, "default cacheSize 30");
    CHECK(ctx->initParams.defaultDuration == 10, "default duration 10");
    CHECK(ctx->initParams.fileNamePrefix &&
              strcmp(ctx->initParams.fileNamePrefix, "Smart_Record") == 0,
          "default prefix Smart_Record");
    CHECK(NvDsSRDestroy(ctx) == NVDSSR_STATUS_OK, "Destroy mkv");
}

static gboolean record_once(NvDsSRContainerType container, const char *dir, guint *frames_out)
{
    NvDsSRInitParams params = {0};
    NvDsSRContext *ctx = NULL;
    NvDsSRSessionId sid = 0;
    RecCb cb = {0};
    GstElement *pipe, *src, *caps, *enc, *parse;
    GstCaps *vcaps;
    GstPad *sink;
    guint in_count = 0;
    gchar *path = NULL;
    guint frames = 0;
    int i;

    *frames_out = 0;
    g_mutex_init(&cb.lock);
    params.containerType = container;
    params.cacheSize = 1;
    params.defaultDuration = 5;
    params.fileNamePrefix = (gchar *)"srtest";
    params.dirpath = (gchar *)dir;
    params.callback = rec_cb;
    if (NvDsSRCreate(&ctx, &params) != NVDSSR_STATUS_OK) {
        CHECK(0, "NvDsSRCreate for record");
        g_mutex_clear(&cb.lock);
        return FALSE;
    }

    pipe = gst_pipeline_new("nvdssr-test");
    src = gst_element_factory_make("videotestsrc", "src");
    caps = gst_element_factory_make("capsfilter", "caps");
    enc = gst_element_factory_make("x264enc", "enc");
    parse = gst_element_factory_make("h264parse", "parse");
    if (!pipe || !src || !caps || !enc || !parse) {
        CHECK(0, "encoder elements");
        NvDsSRDestroy(ctx);
        g_mutex_clear(&cb.lock);
        return FALSE;
    }
    g_object_set(src, "num-buffers", -1, "is-live", FALSE, "pattern", 0, NULL);
    vcaps = gst_caps_from_string("video/x-raw,format=I420,width=160,height=120,framerate=30/1");
    g_object_set(caps, "caps", vcaps, NULL);
    gst_caps_unref(vcaps);
    g_object_set(enc, "tune", 4, "speed-preset", 1, "key-int-max", 15, "bframes", 0, "byte-stream",
                 FALSE, NULL);
    g_object_set(parse, "config-interval", 1, NULL);

    gst_bin_add_many(GST_BIN(pipe), src, caps, enc, parse, ctx->recordbin, NULL);
    if (!gst_element_link_many(src, caps, enc, parse, ctx->recordbin, NULL)) {
        CHECK(0, "link videotestsrc ! x264enc ! h264parse ! recordbin");
        gst_object_unref(pipe);
        NvDsSRDestroy(ctx);
        g_mutex_clear(&cb.lock);
        return FALSE;
    }
    sink = gst_element_get_static_pad(ctx->recordbin, "sink");
    if (sink) {
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, count_probe, &in_count, NULL);
        gst_object_unref(sink);
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    gst_element_get_state(pipe, NULL, NULL, 2 * GST_SECOND);
    for (i = 0; i < 50 && in_count < 40; i++)
        pump(pipe, 50);
    CHECK(in_count >= 1, "fed encoded buffers into recordbin");

    CHECK(NvDsSRStart(ctx, &sid, 1, 4, &cb) == NVDSSR_STATUS_OK, "NvDsSRStart");
    CHECK(ctx->recordOn == TRUE, "smart-record on");
    pump(pipe, 400);
    CHECK(NvDsSRStop(ctx, sid) == NVDSSR_STATUS_OK, "NvDsSRStop");
    for (i = 0; i < 80; i++) {
        pump(pipe, 50);
        path = resolve_clip(ctx, &cb);
        if (path) {
            frames = count_container_frames(path);
            if (frames >= 1)
                break;
            g_free(path);
            path = NULL;
        }
    }

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    CHECK(NvDsSRDestroy(ctx) == NVDSSR_STATUS_OK, "Destroy after record");

    if (!path)
        path = resolve_clip(NULL, &cb);
    if (path && frames < 1)
        frames = count_container_frames(path);
    *frames_out = frames;
    if (path)
        fprintf(stderr, "nvdssr clip %s frames=%u callback=%d\n", path, frames, cb.called);
    else
        fprintf(stderr, "nvdssr no clip callback=%d\n", cb.called);
    CHECK(path != NULL, "output container path");
    CHECK(frames >= 1, "output file has ≥1 frame");
    g_free(path);
    g_free(cb.filename);
    g_free(cb.dirpath);
    g_mutex_clear(&cb.lock);
    return frames >= 1;
}

static void test_record_file(void)
{
    gchar *dir;
    guint frames = 0;

    if (!have_factory("x264enc") || !have_factory("h264parse") || !have_factory("videotestsrc")) {
        printf("SKIP missing x264enc/h264parse/videotestsrc\n");
        return;
    }
    dir = g_dir_make_tmp("nvdssr-XXXXXX", NULL);
    CHECK(dir != NULL, "tmpdir");
    if (!dir)
        return;
    record_once(NVDSSR_CONTAINER_MP4, dir, &frames);
    record_once(NVDSSR_CONTAINER_MKV, dir, &frames);
    rmdir(dir);
    g_free(dir);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_invalid_args();
    test_create_ds_names();
    test_create_defaults_mkv();
    test_record_file();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdssr contract ok\n");
    return 0;
}
