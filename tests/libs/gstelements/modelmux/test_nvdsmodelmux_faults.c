/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsmodelmux:
 * plugin module registration, fallback primary pad when sink_0 is absent,
 * aggregate with no sink pads / empty primary / NULL pop_buffer, iterator
 * RESYNC handling, invalid PTS pairing in arrival order, missing batch meta,
 * and unmatched source_id in secondary branch.
 */
#include "gstnvdsmeta.h"
#include "gstnvdsmodelmux.h"

#include <dlfcn.h>
#include <gst/base/gstaggregator.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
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

static int g_resync_once = 0;
static int g_null_pop_once = 0;

GstIteratorResult __real_gst_iterator_next(GstIterator *it, GValue *elem);
GstIteratorResult __wrap_gst_iterator_next(GstIterator *it, GValue *elem)
{
    if (g_resync_once) {
        g_resync_once = 0;
        return GST_ITERATOR_RESYNC;
    }
    return __real_gst_iterator_next(it, elem);
}

GstBuffer *__real_gst_aggregator_pad_pop_buffer(GstAggregatorPad *pad);
GstBuffer *__wrap_gst_aggregator_pad_pop_buffer(GstAggregatorPad *pad)
{
    if (g_null_pop_once) {
        g_null_pop_once = 0;
        return NULL;
    }
    return __real_gst_aggregator_pad_pop_buffer(pad);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!dl)
            exit(2);
        const void *(*get_desc)(void) =
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvdsmodelmux_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsmodelmux_register");
        int rc = (get_desc && get_desc() && reg) ? 0 : 3;
        if (rc == 0)
            reg();
        dlclose(dl);
        exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "plugin .so register child ok");
}

static GstBuffer *make_buf_with_src(guint src_id, GstClockTime pts)
{
    GstBuffer *b = gst_buffer_new_allocate(NULL, 64, NULL);
    GST_BUFFER_PTS(b) = pts;
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->source_id = src_id;
    nvds_add_frame_meta_to_batch(bm, fm);
    gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
    return b;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvdsmodelmux_register(NULL), "register nvdsmodelmux");

    /* 1. Direct aggregate() with zero sink pads (245) and with only sink_1 (64, 254). */
    {
        GstElement *el = gst_element_factory_make("nvdsmodelmux", "mm-empty");
        CHECK(el != NULL, "create nvdsmodelmux");
        GstAggregatorClass *ac = GST_AGGREGATOR_CLASS(G_OBJECT_GET_CLASS(el));
        CHECK(ac->aggregate(GST_AGGREGATOR(el), FALSE) == GST_AGGREGATOR_FLOW_NEED_DATA,
              "aggregate with no sink pads returns NEED_DATA (245)");

        GstPad *p1 = gst_element_request_pad_simple(el, "sink_1");
        CHECK(p1 != NULL, "request sink_1 without sink_0");
        CHECK(ac->aggregate(GST_AGGREGATOR(el), FALSE) == GST_AGGREGATOR_FLOW_NEED_DATA,
              "aggregate with sink_1 primary & empty queue returns NEED_DATA (64, 254)");
        gst_element_release_request_pad(el, p1);
        gst_object_unref(p1);
        gst_object_unref(el);
    }

    /* 2. Harness with sink_0 + sink_1:
     *    - invalid PTS pairing (115, 141)
     *    - missing NvDsBatchMeta (92)
     *    - unmatched source_id in secondary branch (79, 98)
     *    - iterator RESYNC (171-174)
     *    - pop_buffer returning NULL (268). */
    {
        const char *caps = "video/x-raw,format=RGBA,width=8,height=8,framerate=30/1";
        GstHarness *h = gst_harness_new_with_padnames("nvdsmodelmux", "sink_0", "src");
        GstHarness *h1 = gst_harness_new_with_element(h->element, "sink_1", NULL);
        gst_harness_set_caps_str(h, caps, caps);
        gst_harness_set_src_caps_str(h1, caps);

        /* 2a: No-batch buffers with GST_CLOCK_TIME_NONE PTS -> hits 92, 115, 141, + RESYNC! */
        g_resync_once = 1;
        GstBuffer *b0 = gst_buffer_new_allocate(NULL, 64, NULL);
        GstBuffer *b1 = gst_buffer_new_allocate(NULL, 64, NULL);
        GST_BUFFER_PTS(b0) = GST_CLOCK_TIME_NONE;
        GST_BUFFER_PTS(b1) = GST_CLOCK_TIME_NONE;
        CHECK(gst_harness_push(h1, b1) == GST_FLOW_OK, "push b1 no-pts");
        CHECK(gst_harness_push(h, b0) == GST_FLOW_OK, "push b0 no-pts");
        GstBuffer *out = gst_harness_pull(h);
        CHECK(out != NULL, "pull merged no-pts/no-batch (92, 115, 141, 171-174)");
        if (out)
            gst_buffer_unref(out);

        /* 2b: Unmatched source_id (src 0 vs src 99) -> hits 79 & 98, plus g_null_pop_once (268)! */
        g_null_pop_once = 1;
        CHECK(gst_harness_push(h1, make_buf_with_src(99, 100 * GST_MSECOND)) == GST_FLOW_OK,
              "push src 99");
        CHECK(gst_harness_push(h, make_buf_with_src(0, 100 * GST_MSECOND)) == GST_FLOW_OK,
              "push src 0 (triggers null pop 268)");
        /* Push a second buffer on sink_1 to wake GstAggregator so it pops the queued sink_0 buf! */
        CHECK(gst_harness_push(h1, make_buf_with_src(99, 200 * GST_MSECOND)) == GST_FLOW_OK,
              "push wake src 99");
        out = gst_harness_pull(h);
        CHECK(out != NULL, "pull src 0 after wake (79, 98, 268)");
        if (out)
            gst_buffer_unref(out);

        /* 2c: Primary pad queued while secondary pad empty & non-EOS -> settle_other NEED_DATA
         * (164-165, 202, 262) */
        CHECK(gst_harness_push(h, make_buf_with_src(0, 300 * GST_MSECOND)) == GST_FLOW_OK,
              "push primary while secondary empty");
        GstAggregatorClass *ac = GST_AGGREGATOR_GET_CLASS(h->element);
        CHECK(ac->aggregate(GST_AGGREGATOR(h->element), FALSE) == GST_AGGREGATOR_FLOW_NEED_DATA,
              "aggregate returns NEED_DATA while secondary empty (164-165, 202, 262)");
        CHECK(gst_harness_push(h1, make_buf_with_src(0, 300 * GST_MSECOND)) == GST_FLOW_OK,
              "push matching secondary");
        out = gst_harness_pull(h);
        CHECK(out != NULL, "pull after secondary arrives");
        if (out)
            gst_buffer_unref(out);

        gst_harness_teardown(h1);
        gst_harness_teardown(h);
    }

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdsmodelmux faults ok\n");
    return 0;
}
