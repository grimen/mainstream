/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract and fault-injection tests for gstnvmsgbroker:
 * property edges, pre-start render, empty payload skip, send failures across
 * direct GstMeta / batch user meta / frame user meta (plus NULL frame guard),
 * and plugin module registration.
 */
#include "gstnvmsgbroker.h"
#include "gstnvdsmeta.h"
#include "nvds_msgapi.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

#include <dlfcn.h>
#include <gst/base/gstbasesink.h>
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

static int g_fail_send = 0;
NvDsMsgApiErrorType __real_nvds_msgapi_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf);
NvDsMsgApiErrorType __wrap_nvds_msgapi_send(NvDsMsgApiHandle h, char *topic, const uint8_t *payload,
                                            size_t nbuf)
{
    if (g_fail_send) {
        g_fail_send = 0;
        return NVDS_MSGAPI_ERR;
    }
    return __real_nvds_msgapi_send(h, topic, payload, nbuf);
}

static void test_plugin_register_child(void)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork for plugin register");
    if (pid == 0) {
        int rc = 1;
        void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvmsgbroker_register");
            if (reg) {
                reg();
                rc = 0;
            }
            dlclose(dl);
        }
        _exit(rc);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "gst_plugin_nvmsgbroker_register succeeded in child");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvmsgbroker_register(NULL), "register nvmsgbroker");

    GstElement *el = gst_element_factory_make("nvmsgbroker", "mb");
    CHECK(el != NULL, "create nvmsgbroker");

    /* Set & get config/topic properties, plus invalid property ID on set/get. */
    g_object_set(el, "conn-str", "mem:", "topic", "topic-a", "config", "/tmp/mb.cfg", NULL);
    gchar *topic = NULL;
    gchar *cfg = NULL;
    g_object_get(el, "topic", &topic, "config", &cfg, NULL);
    CHECK(g_strcmp0(topic, "topic-a") == 0, "topic round-trip");
    CHECK(g_strcmp0(cfg, "/tmp/mb.cfg") == 0, "config round-trip");
    g_free(topic);
    g_free(cfg);

    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_int("bogus", "bogus", "bogus", 0, 1, 0, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_INT);
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    GstBaseSinkClass *bsc = GST_BASE_SINK_GET_CLASS(el);

    /* Render before start -> !self->h returns GST_FLOW_ERROR. */
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 8, NULL);
    CHECK(bsc->render(GST_BASE_SINK(el), buf) == GST_FLOW_ERROR, "render before start fails");

    CHECK(bsc->start(GST_BASE_SINK(el)) == TRUE, "start with mem:");

    /* Non-NvDsMeta + empty NvDsPayload on direct GstMeta -> skips non-NvDsMeta (157) & empty (122).
     */
    GstCaps *ref_caps = gst_caps_new_empty_simple("timestamp/x-test");
    gst_buffer_add_reference_timestamp_meta(buf, ref_caps, 0, 0);
    gst_caps_unref(ref_caps);
    NvDsPayload empty_p = {0};
    NvDsMeta *m_empty = gst_buffer_add_nvds_meta(buf, &empty_p, NULL, NULL, NULL);
    m_empty->meta_type = NVDS_PAYLOAD_META;
    CHECK(bsc->render(GST_BASE_SINK(el), buf) == GST_FLOW_OK, "empty payload skipped");
    gst_buffer_unref(buf);

    /* Direct GstMeta payload send failure -> GST_FLOW_ERROR. */
    char msg[] = "{\"ok\":true}";
    NvDsPayload good_p = {0};
    good_p.payload = msg;
    good_p.payloadSize = strlen(msg);

    GstBuffer *b_direct = gst_buffer_new_allocate(NULL, 8, NULL);
    NvDsMeta *m_direct = gst_buffer_add_nvds_meta(b_direct, &good_p, NULL, NULL, NULL);
    m_direct->meta_type = NVDS_PAYLOAD_META;
    g_fail_send = 1;
    CHECK(bsc->render(GST_BASE_SINK(el), b_direct) == GST_FLOW_ERROR,
          "direct payload send error returns GST_FLOW_ERROR");
    gst_buffer_unref(b_direct);

    /* Batch user meta send failure -> GST_FLOW_ERROR. */
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsUserMeta *bum = nvds_acquire_user_meta_from_pool(bm);
    bum->base_meta.meta_type = NVDS_PAYLOAD_META;
    bum->user_meta_data = &good_p;
    nvds_add_user_meta_to_batch(bm, bum);

    GstBuffer *b_batch = gst_buffer_new_allocate(NULL, 8, NULL);
    gst_buffer_add_nvds_meta(b_batch, bm, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    g_fail_send = 1;
    CHECK(bsc->render(GST_BASE_SINK(el), b_batch) == GST_FLOW_ERROR,
          "batch user meta send error returns GST_FLOW_ERROR");

    /* Clear batch user meta, attach a frame with payload user meta + a NULL frame node. */
    nvds_remove_user_meta_from_batch(bm, bum);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    nvds_add_frame_meta_to_batch(bm, fm);
    NvDsUserMeta *fum = nvds_acquire_user_meta_from_pool(bm);
    fum->base_meta.meta_type = NVDS_PAYLOAD_META;
    fum->user_meta_data = &good_p;
    nvds_add_user_meta_to_frame(fm, fum);

    /* Prepend a NULL entry to frame_meta_list to cover !fm continue, then restore before unref. */
    bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, NULL);
    g_fail_send = 1;
    CHECK(bsc->render(GST_BASE_SINK(el), b_batch) == GST_FLOW_ERROR,
          "frame user meta send error returns GST_FLOW_ERROR");
    bm->frame_meta_list = g_list_delete_link(bm->frame_meta_list, bm->frame_meta_list);

    gst_buffer_unref(b_batch);
    CHECK(bsc->stop(GST_BASE_SINK(el)) == TRUE, "stop succeeds");
    gst_object_unref(el);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("gst_nvmsgbroker faults ok\n");
    return 0;
}
