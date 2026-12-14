/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection contract tests for gstnvdssr:
 * NvDsSRCreate element/link/pad-link/muxer failure rollbacks, ghost_pad_linked
 * refusal paths, reset_encode_bin state-change error logging, replay_push
 * downstream flow-error unref, zero-window cache_add, and /dev/null callback guard.
 */
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

#include "gst-nvdssr.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_make_at;
static int g_fail_link_at;
static int g_fail_pad_link_at;
static int g_fail_muxer;
static int g_fail_enc_ready;
static int g_fail_enc_sync;
static int g_fail_chain;
static GstElement *g_watched_encodebin;
static GstPad *g_watched_replay_peer;

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (g_fail_make_at > 0 && --g_fail_make_at == 0)
        return NULL;
    return __real_gst_element_factory_make(factoryname, name);
}

gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_link_at > 0 && --g_fail_link_at == 0)
        return FALSE;
    return __real_gst_element_link(src, dest);
}

GstPadLinkReturn __real_gst_pad_link(GstPad *srcpad, GstPad *sinkpad);
GstPadLinkReturn __wrap_gst_pad_link(GstPad *srcpad, GstPad *sinkpad);
GstPadLinkReturn __wrap_gst_pad_link(GstPad *srcpad, GstPad *sinkpad)
{
    if (g_fail_pad_link_at > 0 && --g_fail_pad_link_at == 0)
        return GST_PAD_LINK_REFUSED;
    return __real_gst_pad_link(srcpad, sinkpad);
}

GstElement *__real_gst_nvdssr_make_muxer(NvDsSRContainerType type, const gchar *name);
GstElement *__wrap_gst_nvdssr_make_muxer(NvDsSRContainerType type, const gchar *name);
GstElement *__wrap_gst_nvdssr_make_muxer(NvDsSRContainerType type, const gchar *name)
{
    if (g_fail_muxer)
        return NULL;
    return __real_gst_nvdssr_make_muxer(type, name);
}

GstStateChangeReturn __real_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state)
{
    if (g_fail_enc_ready && element == g_watched_encodebin && state == GST_STATE_READY) {
        g_fail_enc_ready = 0;
        return GST_STATE_CHANGE_FAILURE;
    }
    return __real_gst_element_set_state(element, state);
}

gboolean __real_gst_element_sync_state_with_parent(GstElement *element);
gboolean __wrap_gst_element_sync_state_with_parent(GstElement *element);
gboolean __wrap_gst_element_sync_state_with_parent(GstElement *element)
{
    if (g_fail_enc_sync && element == g_watched_encodebin) {
        g_fail_enc_sync = 0;
        return FALSE;
    }
    return __real_gst_element_sync_state_with_parent(element);
}

GstFlowReturn __real_gst_pad_chain(GstPad *pad, GstBuffer *buffer);
GstFlowReturn __wrap_gst_pad_chain(GstPad *pad, GstBuffer *buffer);
GstFlowReturn __wrap_gst_pad_chain(GstPad *pad, GstBuffer *buffer)
{
    if (g_fail_chain && pad == g_watched_replay_peer) {
        gst_buffer_unref(buffer);
        return GST_FLOW_FLUSHING;
    }
    return __real_gst_pad_chain(pad, buffer);
}

static int g_cb_calls;
static gpointer on_rec(NvDsSRRecordingInfo *info, gpointer user)
{
    (void)info;
    (void)user;
    g_cb_calls++;
    return NULL;
}

static void test_create_failures(const char *dir)
{
    NvDsSRInitParams p;
    memset(&p, 0, sizeof p);
    p.containerType = NVDSSR_CONTAINER_MP4;
    p.dirpath = (gchar *)dir;
    p.fileNamePrefix = (gchar *)"fault";
    p.cacheSize = 2;
    p.defaultDuration = 2;

    /* 1. Muxer creation failure. */
    NvDsSRContext *ctx = NULL;
    g_fail_muxer = 1;
    CHECK(NvDsSRCreate(&ctx, &p) == NVDSSR_STATUS_ERROR && ctx == NULL, "muxer creation fail");
    g_fail_muxer = 0;

    /* 2. Sweep gst_element_factory_make failures across video/encode/audio elements. */
    for (int at = 1; at <= 9; at++) {
        ctx = NULL;
        g_fail_make_at = at;
        NvDsSRStatus st = NvDsSRCreate(&ctx, &p);
        g_fail_make_at = 0;
        if (st == NVDSSR_STATUS_OK && ctx)
            NvDsSRDestroy(ctx);
    }

    /* 3. Sweep gst_element_link failures (video queue->tee, muxer->filesink, audio queue->tee). */
    for (int at = 1; at <= 3; at++) {
        ctx = NULL;
        g_fail_link_at = at;
        CHECK(NvDsSRCreate(&ctx, &p) == NVDSSR_STATUS_ERROR && ctx == NULL, "element link fail");
        g_fail_link_at = 0;
    }

    /* 4. Sweep gst_pad_link failures (video tee->encodebin, audio tee->encodebin). */
    for (int at = 1; at <= 2; at++) {
        ctx = NULL;
        g_fail_pad_link_at = at;
        CHECK(NvDsSRCreate(&ctx, &p) == NVDSSR_STATUS_ERROR && ctx == NULL, "pad link fail");
        g_fail_pad_link_at = 0;
    }
}

static void test_ghost_link_and_runtime_faults(const char *dir)
{
    NvDsSRInitParams p;
    memset(&p, 0, sizeof p);
    p.containerType = NVDSSR_CONTAINER_MKV;
    p.dirpath = (gchar *)dir;
    p.fileNamePrefix = (gchar *)"rt";
    p.cacheSize = 2;
    p.defaultDuration = 2;
    p.callback = on_rec;

    NvDsSRContext *ctx = NULL;
    CHECK(NvDsSRCreate(&ctx, &p) == NVDSSR_STATUS_OK && ctx != NULL, "create ctx");
    if (!ctx)
        return;

    /* ghost_pad_linked: fail inner gst_pad_link on sink pad. */
    GstPad *sink = gst_element_get_static_pad(ctx->recordbin, "sink");
    GstPad *dummy_src = gst_pad_new("dummy_src", GST_PAD_SRC);
    gst_pad_set_active(dummy_src, TRUE);
    g_fail_pad_link_at =
        2; /* 1st is outer dummy_src->sink (calls linkfunc), 2nd is inner queue->muxer */
    CHECK(gst_pad_link(dummy_src, sink) == GST_PAD_LINK_REFUSED,
          "ghost link refused when inner link fails");
    g_fail_pad_link_at = 0;

    /* ghost_pad_linked: missing nvdssr-context qdata -> refused. */
    gpointer saved = g_object_get_data(G_OBJECT(sink), "nvdssr-context");
    g_object_set_data(G_OBJECT(sink), "nvdssr-context", NULL);
    CHECK(gst_pad_link(dummy_src, sink) == GST_PAD_LINK_REFUSED, "ghost link refused without ctx");
    g_object_set_data(G_OBJECT(sink), "nvdssr-context", saved);
    gst_object_unref(dummy_src);
    gst_object_unref(sink);

    /* /dev/null callback guard + reset_encode_bin set_state/sync_state error logging. */
    GstElement *pipe = gst_pipeline_new("sr-fault-pipe");
    GstElement *src = gst_element_factory_make("appsrc", "src");
    CHECK(src != NULL, "appsrc");
    gst_bin_add_many(GST_BIN(pipe), src, gst_object_ref(ctx->recordbin), NULL);
    GstPad *vsrc = gst_element_get_static_pad(src, "src");
    GstPad *vsink = gst_element_get_static_pad(ctx->recordbin, "sink");
    CHECK(gst_pad_link(vsrc, vsink) == GST_PAD_LINK_OK, "link appsrc -> recordbin:sink");
    gst_object_unref(vsrc);
    gst_object_unref(vsink);
    GstCaps *caps = gst_caps_from_string("video/x-vp8,width=64,height=64,framerate=25/1");
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    gst_caps_unref(caps);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "pipe PLAYING");

    /* Zero-window cache_add (line 179), then populated cache + replay_push flow error (line 248).
     */
    GstPad *qsrc = gst_element_get_static_pad(ctx->recordQue, "src");
    g_watched_replay_peer = gst_pad_get_peer(qsrc);
    gst_object_unref(qsrc);

    ctx->initParams.cacheSize = 0;
    {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 8, NULL);
        gst_buffer_memset(b, 0, 0, 8);
        GST_BUFFER_PTS(b) = 0;
        GstFlowReturn ret = GST_FLOW_OK;
        g_signal_emit_by_name(src, "push-buffer", b, &ret);
        gst_buffer_unref(b);
    }
    g_usleep(50000);

    ctx->initParams.cacheSize = 5;
    for (int i = 1; i <= 3; i++) {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 8, NULL);
        gst_buffer_memset(b, 0, 0, 8);
        GST_BUFFER_PTS(b) = (GstClockTime)i * 40 * GST_MSECOND;
        GstFlowReturn ret = GST_FLOW_OK;
        g_signal_emit_by_name(src, "push-buffer", b, &ret);
        gst_buffer_unref(b);
    }
    g_usleep(50000);

    /* Start recording with 2s lookback so replay queue has >= 2 buffers, then fail replay_push. */
    NvDsSRSessionId sid = 0;
    CHECK(NvDsSRStart(ctx, &sid, 2, 2, NULL) == NVDSSR_STATUS_OK, "start for replay_push fault");
    g_fail_chain = 1;
    {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 8, NULL);
        gst_buffer_memset(b, 0, 0, 8);
        GST_BUFFER_PTS(b) = 4 * 40 * GST_MSECOND;
        GstFlowReturn ret = GST_FLOW_OK;
        g_signal_emit_by_name(src, "push-buffer", b, &ret);
        gst_buffer_unref(b);
    }
    g_usleep(80000);
    g_fail_chain = 0;
    if (g_watched_replay_peer) {
        gst_object_unref(g_watched_replay_peer);
        g_watched_replay_peer = NULL;
    }

    /* Reset filesink to /dev/null and post an EOS from encodebin while resetDone is FALSE so
     * recordbin's handle_message runs on_encode_complete -> reset_encode_bin +
     * run_user_callback(/dev/null). */
    gst_element_set_state(ctx->filesink, GST_STATE_NULL);
    g_object_set(ctx->filesink, "location", "/dev/null", NULL);
    g_watched_encodebin = ctx->encodebin;
    g_fail_enc_ready = 1;
    g_fail_enc_sync = 1;
    g_cb_calls = 0;
    g_mutex_lock(&ctx->flowLock);
    ctx->recordOn = FALSE;
    ctx->resetDone = FALSE;
    g_mutex_unlock(&ctx->flowLock);
    GstMessage *eos = gst_message_new_eos(GST_OBJECT(ctx->encodebin));
    gst_element_post_message(ctx->encodebin, eos);
    for (int i = 0; i < 200; i++) {
        g_mutex_lock(&ctx->flowLock);
        gboolean done = ctx->resetDone;
        g_mutex_unlock(&ctx->flowLock);
        if (done && !g_fail_enc_ready && !g_fail_enc_sync)
            break;
        g_usleep(5000);
    }
    g_usleep(50000);
    CHECK(g_cb_calls == 0, "/dev/null EOS does not invoke user callback");
    g_watched_encodebin = NULL;
    g_fail_enc_ready = 0;
    g_fail_enc_sync = 0;

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    NvDsSRDestroy(ctx);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gchar *dir = g_dir_make_tmp("nvdssr-faults-XXXXXX", NULL);
    CHECK(dir != NULL, "tmp dir");
    if (!dir)
        return 1;
    test_create_failures(dir);
    test_ghost_link_and_runtime_faults(dir);
    g_rmdir(dir);
    g_free(dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdssr faults: ok\n");
    return 0;
}
