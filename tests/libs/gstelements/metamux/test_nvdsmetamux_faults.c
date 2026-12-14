/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsmetamux:
 * plugin registration, invalid property IDs, empty/malformed config keys,
 * wildcard -1 source filter, no active pad aggregate, flush vfunc, pop_buffer
 * race returning NULL, enable=0 branch discard, active EOS before branch EOS,
 * invalid PTS matching/staleness, source_id >= 64 mask overflow, batchless
 * branch buffer staleness, and superseded-frame staleness in held queue.
 */
#include "gstnvdsmetamux.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

#include <dlfcn.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstaggregator.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_null_pop_active = 0;
GstBuffer *__real_gst_aggregator_pad_pop_buffer(GstAggregatorPad *pad);
GstBuffer *__wrap_gst_aggregator_pad_pop_buffer(GstAggregatorPad *pad)
{
    if (g_null_pop_active && pad && g_strcmp0(GST_PAD_NAME(pad), "sink_0") == 0) {
        g_null_pop_active = 0;
        return NULL;
    }
    return __real_gst_aggregator_pad_pop_buffer(pad);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void *(*desc)(void) = (void *(*)(void))dlsym(dl, "gst_plugin_nvdsmetamux_get_desc");
            if (desc)
                (void)desc();
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsmetamux_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvdsmetamux_register succeeded in child");
}

static char *write_tmp_cfg(const char *body)
{
    char tmpl[] = "/tmp/metamux_cfg_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return NULL;
    (void)write(fd, body, strlen(body));
    close(fd);
    return g_strdup(tmpl);
}

static GstBuffer *make_batch_buf(guint source_id, GstClockTime pts, gint obj_comp_id)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    GST_BUFFER_PTS(buf) = pts;
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->source_id = source_id;
    fm->buf_pts = pts;
    nvds_add_frame_meta_to_batch(bm, fm);
    if (obj_comp_id >= 0) {
        NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(bm);
        o->unique_component_id = obj_comp_id;
        nvds_add_obj_meta_to_frame(fm, o, NULL);
        /* Also attach a second unmapped model obj (190) and non-tensor user meta (232). */
        NvDsObjectMeta *o2 = nvds_acquire_obj_meta_from_pool(bm);
        o2->unique_component_id = 99;
        nvds_add_obj_meta_to_frame(fm, o2, NULL);
        NvDsUserMeta *u = nvds_acquire_user_meta_from_pool(bm);
        u->base_meta.meta_type = NVDS_START_USER_META;
        u->user_meta_data = NULL;
        nvds_add_user_meta_to_frame(fm, u);
    }
    gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    return buf;
}

typedef struct {
    GstElement *pipe;
    GstElement *src0;
    GstElement *src1;
    GstElement *mux;
    GstElement *sink;
} Harness;

static void harness_init(Harness *h, const char *cfg_path, gint64 tol)
{
    memset(h, 0, sizeof *h);
    h->pipe = gst_pipeline_new("mm-pipe");
    h->src0 = gst_element_factory_make("appsrc", "s0");
    h->src1 = gst_element_factory_make("appsrc", "s1");
    h->mux = gst_element_factory_make("nvdsmetamux", "mux");
    h->sink = gst_element_factory_make("appsink", "asink");

    GstCaps *caps = gst_caps_from_string("video/x-raw,format=RGBA,width=4,height=4");
    g_object_set(h->src0, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    g_object_set(h->src1, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    gst_caps_unref(caps);
    g_object_set(h->sink, "sync", FALSE, NULL);
    g_object_set(h->mux, "active-pad", "sink_0", "pts-tolerance", tol, NULL);
    if (cfg_path)
        g_object_set(h->mux, "config-file", cfg_path, NULL);

    gst_bin_add_many(GST_BIN(h->pipe), h->src0, h->src1, h->mux, h->sink, NULL);
    GstPad *p0 = gst_element_request_pad_simple(h->mux, "sink_0");
    GstPad *p1 = gst_element_request_pad_simple(h->mux, "sink_1");
    GstPad *sp0 = gst_element_get_static_pad(h->src0, "src");
    GstPad *sp1 = gst_element_get_static_pad(h->src1, "src");
    CHECK(gst_pad_link(sp0, p0) == GST_PAD_LINK_OK, "link src0 -> sink_0");
    CHECK(gst_pad_link(sp1, p1) == GST_PAD_LINK_OK, "link src1 -> sink_1");
    gst_object_unref(sp0);
    gst_object_unref(sp1);
    gst_object_unref(p0);
    gst_object_unref(p1);
    CHECK(gst_element_link(h->mux, h->sink), "link mux -> sink");
    CHECK(gst_element_set_state(h->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "pipe -> PLAYING");
}

static void harness_close(Harness *h)
{
    gst_element_set_state(h->pipe, GST_STATE_NULL);
    gst_object_unref(h->pipe);
}

static GstSample *pull_one(GstElement *sink)
{
    return gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvdsmetamux_register(NULL), "register nvdsmetamux");

    /* 1. Property & config-file error edges, plus aggregate with no active pad (700) & flush
     * vfunc (799-802). */
    {
        GstElement *mux = gst_element_factory_make("nvdsmetamux", "mux-props");
        CHECK(mux != NULL, "create nvdsmetamux");
        GObjectClass *oc = G_OBJECT_GET_CLASS(mux);
        GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
        GValue gv = G_VALUE_INIT;
        g_value_init(&gv, G_TYPE_INT);
        oc->set_property(G_OBJECT(mux), 9999, &gv, ps);
        oc->get_property(G_OBJECT(mux), 9999, &gv, ps);
        g_value_unset(&gv);
        g_param_spec_unref(ps);

        /* Empty config-file path (558). */
        g_object_set(mux, "config-file", "", NULL);

        /* Malformed src-ids-model- suffix (600) + bad integer list (603). */
        char *bad_cfg = write_tmp_cfg("[property]\nenable=1\n[group-0]\n"
                                      "src-ids-model-notnum=1\n"
                                      "src-ids-model-2=badint\n");
        g_object_set(mux, "config-file", bad_cfg, NULL);
        unlink(bad_cfg);
        g_free(bad_cfg);

        /* aggregate with no sink pads -> !active returns GST_AGGREGATOR_FLOW_NEED_DATA (700). */
        GstAggregatorClass *ac = GST_AGGREGATOR_GET_CLASS(mux);
        CHECK(ac->aggregate(GST_AGGREGATOR(mux), FALSE) == GST_AGGREGATOR_FLOW_NEED_DATA,
              "aggregate without active pad returns NEED_DATA");
        CHECK(ac->flush(GST_AGGREGATOR(mux)) == GST_FLOW_OK, "flush returns GST_FLOW_OK");
        gst_object_unref(mux);
    }

    /* 2. Wildcard -1 source filter (192), invalid PTS (266, 344, 415), high source_id >= 64
     * (317-318, 335), batchless branch buffer (297, 438), pop_buffer NULL race (738-739),
     * superseded-frame staleness (427), and active EOS before branch EOS (536, 711). */
    {
        char *wild_cfg = write_tmp_cfg("[property]\nenable=1\nactive-pad=sink_0\n"
                                       "pts-tolerance=5000\n"
                                       "[group-0]\nsrc-ids-model-5=-1\n");
        Harness h;
        harness_init(&h, wild_cfg, 5000);
        unlink(wild_cfg);
        g_free(wild_cfg);

        /* 2a: invalid PTS on both active & branch + obj comp_id=5 (-1 wildcard) + pop_buffer race
         * on first aggregate call (738-739). Push a second branch buffer (src1's pad queue was
         * already drained into held) so GstAggregator wakes up right after NEED_DATA. */
        g_null_pop_active = 1;
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(0, GST_CLOCK_TIME_NONE, 5));
        gst_app_src_push_buffer(GST_APP_SRC(h.src0), make_batch_buf(0, GST_CLOCK_TIME_NONE, 5));
        g_usleep(30000);
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(0, GST_CLOCK_TIME_NONE, 5));
        GstSample *s = pull_one(h.sink);
        CHECK(s != NULL, "pulled sample with invalid PTS and wildcard -1 filter");
        if (s)
            gst_sample_unref(s);

        /* 2b: batchless buffer on branch BEFORE any high source_id so seen_high==FALSE ->
         * hits batch_omits_source_at(!bm) (297) and buffer_stale(!bm) (438). */
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), gst_buffer_new_allocate(NULL, 8, NULL));
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(2, 200 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src0), make_batch_buf(2, 200 * GST_MSECOND, -1));
        s = pull_one(h.sink);
        CHECK(s != NULL, "pulled sample after batchless branch buffer");
        if (s)
            gst_sample_unref(s);

        /* 2c: superseded-frame staleness (425) in clean held queue: branch holds 310ms & 320ms
         * for source 3, then 350ms to satisfy active 330ms; tolerance=5ms -> last_matched unset,
         * last_active[3]=330ms -> 310ms (at head!) sees later 320ms <= 330ms -> 425! */
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(3, 310 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(3, 320 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(3, 350 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src0), make_batch_buf(3, 330 * GST_MSECOND, -1));
        s = pull_one(h.sink);
        CHECK(s != NULL, "pulled sample triggering superseded-frame staleness");
        if (s)
            gst_sample_unref(s);

        /* 2d: high source_id >= 64 on branch (317-318) + active asks for source_id 66 ->
         * source_was_seen returns TRUE (335), then send matching 66 to unblock. */
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(65, 400 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(66, 400 * GST_MSECOND, -1));
        gst_app_src_push_buffer(GST_APP_SRC(h.src0), make_batch_buf(66, 400 * GST_MSECOND, -1));
        s = pull_one(h.sink);
        CHECK(s != NULL, "pulled sample with source_id >= 64");
        if (s)
            gst_sample_unref(s);

        /* 2e: active EOS while branch still has buffered data and is NOT EOS yet -> hits
         * discard_branch_data pop (536) and all_eos = FALSE (711), then finish branch EOS. */
        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(3, 500 * GST_MSECOND, -1));
        gst_app_src_end_of_stream(GST_APP_SRC(h.src0));
        g_usleep(50000);
        gst_app_src_end_of_stream(GST_APP_SRC(h.src1));
        g_usleep(50000);
        harness_close(&h);
    }

    /* 3. enable=0 path: active buffer outputs while branch buffer is popped & discarded (765-768).
     */
    {
        char *off_cfg = write_tmp_cfg("[property]\nenable=0\nactive-pad=sink_0\n");
        Harness h;
        harness_init(&h, off_cfg, 50000);
        unlink(off_cfg);
        g_free(off_cfg);

        gst_app_src_push_buffer(GST_APP_SRC(h.src1), make_batch_buf(0, 10 * GST_MSECOND, 1));
        g_usleep(20000);
        gst_app_src_push_buffer(GST_APP_SRC(h.src0), make_batch_buf(0, 10 * GST_MSECOND, -1));
        GstSample *s = pull_one(h.sink);
        CHECK(s != NULL, "pulled sample with enable=0 discarding branch buffer");
        if (s)
            gst_sample_unref(s);
        gst_app_src_end_of_stream(GST_APP_SRC(h.src0));
        gst_app_src_end_of_stream(GST_APP_SRC(h.src1));
        harness_close(&h);
    }

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdsmetamux faults ok\n");
    return 0;
}
