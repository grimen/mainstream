/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for gstnvmsgconv:
 * plugin module registration, missing converter symbols in msg2p-lib,
 * payload_dup / copy_payload / free_payload / copy_user_payload NULL and
 * non-NULL paths, dump_payload fopen failure, attach_payloads invalid/empty
 * payload + user-meta pool exhaustion + post-failure skip, NULL obj_meta and
 * NULL frame_meta nodes, attach_dummy_without_batch NULL/empty/add_meta-fail,
 * transform_ip before start, g_access W_OK failure, msg2p-lib get_property,
 * and invalid property IDs.
 */
#include "gstnvdsmeta.h"
#include "gstnvmsgconv.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

#include <dlfcn.h>
#include <errno.h>
#include <gst/base/gstbasetransform.h>
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static int g_fail_w_ok = 0;
static int g_fail_fopen = 0;
static int g_fail_acq_um = 0;
static int g_fail_add_nvds_meta = 0;

int __real_g_access(const gchar *filename, int mode);
int __wrap_g_access(const gchar *filename, int mode)
{
    if (g_fail_w_ok && mode == W_OK) {
        g_fail_w_ok = 0;
        errno = EACCES;
        return -1;
    }
    return __real_g_access(filename, mode);
}

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (g_fail_fopen && mode && mode[0] == 'a') {
        g_fail_fopen = 0;
        errno = EACCES;
        return NULL;
    }
    return __real_fopen(path, mode);
}

NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_um) {
        g_fail_acq_um = 0;
        return NULL;
    }
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

NvDsMeta *__real_gst_buffer_add_nvds_meta(GstBuffer *buf, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func);
NvDsMeta *__wrap_gst_buffer_add_nvds_meta(GstBuffer *buf, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func)
{
    if (g_fail_add_nvds_meta) {
        g_fail_add_nvds_meta = 0;
        return NULL;
    }
    return __real_gst_buffer_add_nvds_meta(buf, meta_data, user_data, copy_func, release_func);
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
            (const void *(*)(void))dlsym(dl, "gst_plugin_nvmsgconv_get_desc");
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvmsgconv_register");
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_register_child();
    CHECK(gst_nvmsgconv_register(NULL), "register nvmsgconv");

    /* 1. Properties: msg2p-lib get (604-606), invalid prop IDs (591-592, 632-633),
     *    transform_ip before start (475), missing symbols in msg2p-lib (97-100),
     *    debug-payload-dir W_OK failure (509, 513). */
    {
        GstElement *el = gst_element_factory_make("nvmsgconv", "mc-edge");
        CHECK(el != NULL, "create nvmsgconv");
        g_object_set(el, "msg2p-lib", EMPTY_SO, NULL);
        gchar *got_lib = NULL;
        g_object_get(el, "msg2p-lib", &got_lib, NULL);
        CHECK(got_lib && strcmp(got_lib, EMPTY_SO) == 0, "get msg2p-lib (604-606)");
        g_free(got_lib);

        GObjectClass *oc = G_OBJECT_GET_CLASS(el);
        GParamSpec *ps = g_param_spec_uint("bogus", "bogus", "bogus", 0, 10, 0, G_PARAM_READWRITE);
        GValue gv = G_VALUE_INIT;
        g_value_init(&gv, G_TYPE_UINT);
        oc->set_property(G_OBJECT(el), 9999, &gv, ps);
        oc->get_property(G_OBJECT(el), 9999, &gv, ps);
        g_value_unset(&gv);
        g_param_spec_unref(ps);

        /* transform_ip before start() (self->conv == NULL, line 475). */
        GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);
        GstBuffer *tmp = gst_buffer_new();
        CHECK(btc->transform_ip(GST_BASE_TRANSFORM(el), tmp) == GST_FLOW_OK,
              "transform_ip before start returns OK (475)");
        gst_buffer_unref(tmp);

        /* start() with PLUGIN_SO (no nvds_msg2p_* symbols) hits dlsym fail (97-100). */
        CHECK(!btc->start(GST_BASE_TRANSFORM(el)), "start fails when msg2p-lib lacks symbols");

        /* start() with debug-payload-dir failing W_OK (509, 513). */
        g_object_set(el, "msg2p-lib", NULL, "debug-payload-dir", "/tmp", NULL);
        g_fail_w_ok = 1;
        CHECK(!btc->start(GST_BASE_TRANSFORM(el)), "start fails when debug-payload-dir not W_OK");
        gst_object_unref(el);
    }

    /* 2. attach_dummy_without_batch: ret_null (457), ret_empty (459-460), add_nvds_meta fail (468),
     *    and copy/free callbacks (136, 140-141, 210-219, 223-227). */
    {
        const char *cfgs[2] = {"ret_null", "ret_empty"};
        for (int i = 0; i < 2; i++) {
            GstElement *el = gst_element_factory_make("nvmsgconv", NULL);
            g_object_set(el, "msg2p-lib", CUSTOM_MSG2P_LIB, "config", cfgs[i], "dummy-payload",
                         TRUE, NULL);
            GstHarness *h = gst_harness_new_with_element(el, "sink", "src");
            gst_object_unref(el);
            gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8",
                                     "video/x-raw,format=RGBA,width=8,height=8");
            GstBuffer *out = gst_harness_push_and_pull(h, gst_buffer_new_allocate(NULL, 16, NULL));
            CHECK(out != NULL && gst_buffer_get_nvds_meta(out) == NULL,
                  "dummy without batch handles NULL/empty payload (457, 459-460)");
            if (out)
                gst_buffer_unref(out);
            gst_harness_teardown(h);
        }

        GstElement *el2 = gst_element_factory_make("nvmsgconv", NULL);
        g_object_set(el2, "msg2p-lib", CUSTOM_MSG2P_LIB, "dummy-payload", TRUE, NULL);
        GstHarness *h = gst_harness_new_with_element(el2, "sink", "src");
        gst_object_unref(el2);
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8",
                                 "video/x-raw,format=RGBA,width=8,height=8");
        g_fail_add_nvds_meta = 1;
        GstBuffer *out = gst_harness_push_and_pull(h, gst_buffer_new_allocate(NULL, 16, NULL));
        CHECK(out != NULL && gst_buffer_get_nvds_meta(out) == NULL,
              "dummy without batch add_nvds_meta fail frees payload (468)");
        if (out)
            gst_buffer_unref(out);

        /* Happy dummy without batch -> exercise copy_payload / free_payload & payload_dup
         * (136, 140-141, 210-219, 223-227)! */
        out = gst_harness_push_and_pull(h, gst_buffer_new_allocate(NULL, 16, NULL));
        CHECK(out != NULL, "dummy without batch happy");
        NvDsMeta *meta = out ? gst_buffer_get_nvds_meta(out) : NULL;
        CHECK(meta != NULL, "dummy NvDsMeta attached");
        if (meta) {
            CHECK(meta->copyfunc(NULL, NULL) == NULL, "copy_payload(NULL, NULL) (212-213)");
            gpointer dup = meta->copyfunc(meta->meta_data, meta->user_data);
            CHECK(dup != NULL, "copy_payload(p, c) (214-219, 223-227)");
            meta->freefunc(dup, meta->user_data);

            /* free_payload with NULL payload (136) and NULL MsgConv (140-141). */
            meta->freefunc(NULL, NULL);
            NvDsPayload *standalone = g_new0(NvDsPayload, 1);
            standalone->payload = g_strdup("abc");
            standalone->payloadSize = 3;
            meta->freefunc(standalone, NULL);
        }
        if (out)
            gst_buffer_unref(out);
        gst_harness_teardown(h);
    }

    /* 3. Batch paths:
     *    - NULL payload from converter in attach_payloads (316-318)
     *    - dump_payload fopen fail (300, 303)
     *    - copy_user_payload NULL & non-NULL (238, 240-244)
     *    - multiple-payloads + acquire_user_meta fail on 1st -> 2nd skips (321-322, 327-330)
     *    - NULL obj_meta node (395) and NULL frame_meta node (486). */
    {
        /* 3a: ret_null on batch hits attach_payloads invalid payload warning (316-318). */
        GstElement *el3a = gst_element_factory_make("nvmsgconv", NULL);
        g_object_set(el3a, "msg2p-lib", CUSTOM_MSG2P_LIB, "config", "ret_null", "dummy-payload",
                     TRUE, NULL);
        GstHarness *h = gst_harness_new_with_element(el3a, "sink", "src");
        gst_object_unref(el3a);
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8",
                                 "video/x-raw,format=RGBA,width=8,height=8");
        GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        /* Non-zero ntp_timestamp hits ts_rfc3339(ntp_ns) (269-270), and a non-event user meta
         * hits convert_frame_events skip (410)! */
        fm->ntp_timestamp = 1700000000ULL * GST_SECOND + 123000000ULL;
        NvDsUserMeta *other_um = nvds_acquire_user_meta_from_pool(bm);
        other_um->base_meta.meta_type = NVDS_USER_META;
        other_um->user_meta_data = NULL;
        nvds_add_user_meta_to_frame(fm, other_um);
        nvds_add_frame_meta_to_batch(bm, fm);
        gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
        GstBuffer *out = gst_harness_push_and_pull(h, b);
        CHECK(out != NULL, "batch ret_null hits attach_payloads invalid (316-318)");
        if (out)
            gst_buffer_unref(out);
        gst_harness_teardown(h);

        /* 3b: dump_payload fopen fail (300, 303), copy_user_payload (238-244), NULL obj/frame
         *     nodes (395, 486), and multiple-payloads pool exhaustion (321-322, 327-330). */
        GstElement *el3b = gst_element_factory_make("nvmsgconv", NULL);
        g_object_set(el3b, "msg2p-lib", CUSTOM_MSG2P_LIB, "msg2p-newapi", TRUE, "payload-type",
                     NVDS_PAYLOAD_DEEPSTREAM, "frame-interval", 1u, "debug-payload-dir", "/tmp",
                     NULL);
        h = gst_harness_new_with_element(el3b, "sink", "src");
        gst_object_unref(el3b);
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=8,height=8",
                                 "video/x-raw,format=RGBA,width=8,height=8");

        b = gst_buffer_new_allocate(NULL, 16, NULL);
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->frame_num = 0;
        NvDsObjectMeta *om = nvds_acquire_obj_meta_from_pool(bm);
        om->object_id = 42;
        nvds_add_obj_meta_to_frame(fm, om, NULL);
        fm->obj_meta_list = g_list_prepend(fm->obj_meta_list, NULL);
        nvds_add_frame_meta_to_batch(bm, fm);
        bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, NULL);
        gst_buffer_add_nvds_meta(b, bm, NULL, NULL, NULL);

        g_fail_fopen = 1;
        out = gst_harness_push_and_pull(h, b);
        CHECK(out != NULL, "newapi with NULL frame/obj nodes & fopen fail (300, 303, 395, 486)");
        if (fm->frame_user_meta_list) {
            NvDsUserMeta *um = (NvDsUserMeta *)fm->frame_user_meta_list->data;
            CHECK(um->base_meta.copy_func(NULL, NULL) == NULL, "copy_user_payload(NULL, NULL)");
            gpointer udup = um->base_meta.copy_func(um, NULL);
            CHECK(udup != NULL, "copy_user_payload(um, NULL) (238-244)");
            NvDsUserMeta tmp_um = *um;
            tmp_um.user_meta_data = udup;
            um->base_meta.release_func(&tmp_um, NULL);
        }
        /* Strip synthetic NULL nodes before destroying batch meta! */
        fm->obj_meta_list = g_list_remove_all(fm->obj_meta_list, NULL);
        bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, NULL);
        nvds_destroy_batch_meta(bm);
        if (out)
            gst_buffer_unref(out);

        /* multiple-payloads + acquire_user_meta fail on 1st payload -> 2nd & 3rd hit a->failed! */
        g_object_set(h->element, "multiple-payloads", TRUE, "payload-type",
                     NVDS_PAYLOAD_DEEPSTREAM_MINIMAL, NULL);
        b = gst_buffer_new_allocate(NULL, 16, NULL);
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->frame_num = 0;
        nvds_add_frame_meta_to_batch(bm, fm);
        gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
        g_fail_acq_um = 1;
        CHECK(gst_harness_push(h, b) == GST_FLOW_ERROR,
              "multiple-payloads user meta pool fail hits 327-330 & 321-322");
        gst_harness_teardown(h);
    }

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("gst_nvmsgconv faults ok\n");
    return 0;
}
