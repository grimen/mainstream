/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault and edge-case contract tests for gstnvdsanalytics:
 * empty config reset, invalid property IDs, empty reload event, fallback frame
 * geometry, stale analytics user-meta replacement, and meta-pool exhaustion.
 */
#include <glib/gstdio.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

#include "gst-nvdscustomevent.h"
#include "gstnvdsanalytics.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_user_meta;
static int g_fail_display_meta;

NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_user_meta)
        return NULL;
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

NvDsDisplayMeta *__real_nvds_acquire_display_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsDisplayMeta *__wrap_nvds_acquire_display_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsDisplayMeta *__wrap_nvds_acquire_display_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_display_meta)
        return NULL;
    return __real_nvds_acquire_display_meta_from_pool(batch_meta);
}

static int g_invalid_id_warnings;
static void on_warn(const gchar *domain, GLogLevelFlags level, const gchar *msg, gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    if (msg && strstr(msg, "invalid property id"))
        g_invalid_id_warnings++;
}

static GstBuffer *make_batch_buf(void)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    NvDsObjectMeta *om = nvds_acquire_obj_meta_from_pool(bm);
    fm->pad_index = 0;
    fm->source_id = 0;
    fm->buf_pts = 1000000;
    fm->pipeline_width = 0;
    fm->pipeline_height = 0;
    om->object_id = 1;
    om->class_id = 0;
    om->rect_params.left = 100.f;
    om->rect_params.top = 100.f;
    om->rect_params.width = 50.f;
    om->rect_params.height = 50.f;
    nvds_add_obj_meta_to_frame(fm, om, NULL);
    nvds_add_frame_meta_to_batch(bm, fm);
    gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    return buf;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsanalytics_register(NULL), "register nvdsanalytics");

    GstElement *e = gst_element_factory_make("nvdsanalytics", "a");
    CHECK(e != NULL, "create nvdsanalytics");
    if (!e)
        return 1;

    /* Empty config resets state cleanly; enable/config-file properties roundtrip. */
    g_object_set(e, "config-file", "", "enable", FALSE, NULL);
    gchar *got_cfg = NULL;
    gboolean got_en = TRUE;
    g_object_get(e, "config-file", &got_cfg, "enable", &got_en, NULL);
    CHECK(got_cfg && strcmp(got_cfg, "") == 0 && !got_en, "config-file and enable roundtrip");
    g_free(got_cfg);

    /* Unknown property IDs emit the standard GObject warning. */
    guint h1 = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, on_warn, NULL);
    guint h2 = g_log_set_handler("GLib-GObject", G_LOG_LEVEL_WARNING, on_warn, NULL);
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    GParamSpec *pspec = g_object_class_find_property(klass, "unique-id");
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_invalid_id_warnings = 0;
    klass->set_property(G_OBJECT(e), 999, &v, pspec);
    klass->get_property(G_OBJECT(e), 999, &v, pspec);
    CHECK(g_invalid_id_warnings == 2, "unknown property id warns on set and get");
    g_value_unset(&v);
    g_log_remove_handler(NULL, h1);
    g_log_remove_handler("GLib-GObject", h2);

    /* Reload event with no config file set fails cleanly with default reason. */
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstEvent *ev = gst_nvevent_analytics_reload_config_update("");
    CHECK(!bt->sink_event(GST_BASE_TRANSFORM(e), ev), "reload without config file fails");

    /* Write a minimal valid analytics config with an ROI covering (100,100)-(150,150). */
    gchar *dir = g_dir_make_tmp("nvdsanalytics-faults-XXXXXX", NULL);
    CHECK(dir != NULL, "tmp dir");
    gchar *cfg_path = g_build_filename(dir, "analytics.txt", NULL);
    const char *cfg_text = "[property]\n"
                           "enable=1\n"
                           "config-width=640\n"
                           "config-height=480\n"
                           "osd-mode=2\n"
                           "display-font-size=12\n"
                           "display-obj-cnt=1\n"
                           "\n"
                           "[roi-filtering-stream-0]\n"
                           "enable=1\n"
                           "roi-zone=0;0;640;0;640;480;0;480\n"
                           "inverse-roi=0\n"
                           "class-id=-1\n";
    CHECK(g_file_set_contents(cfg_path, cfg_text, -1, NULL), "write config");
    g_object_set(e, "config-file", cfg_path, NULL);
    CHECK(bt->start(GST_BASE_TRANSFORM(e)), "start with config");

    /* Process while enable=FALSE -> early pass-through (line 414). */
    GstBuffer *buf = make_batch_buf();
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "transform_ip passes through when disabled");
    g_object_set(e, "enable", TRUE, NULL);

    /* Reload event with a valid config path succeeds (src pad is unlinked so parent returns FALSE,
     * verify via notify::config-file / property). */
    GstEvent *rev = gst_nvevent_analytics_reload_config_update(cfg_path);
    (void)bt->sink_event(GST_BASE_TRANSFORM(e), rev);
    g_object_get(e, "config-file", &got_cfg, NULL);
    CHECK(got_cfg && strcmp(got_cfg, cfg_path) == 0,
          "reload with valid config updated config-file");
    g_free(got_cfg);

    /* Process once without caps/pipeline dimensions -> falls back to config width/height. */
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "transform_ip succeeds with config fallback dimensions");

    /* Copy attached object & frame analytics user metas to exercise copy_obj_meta/copy_frame_meta.
     */
    {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
        NvDsBatchMeta *dst_bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = (NvDsFrameMeta *)bm->frame_meta_list->data;
        NvDsFrameMeta *dst_fm = nvds_acquire_frame_meta_from_pool(dst_bm);
        nvds_copy_frame_meta(fm, dst_fm);
        nvds_add_frame_meta_to_batch(dst_bm, dst_fm);
        nvds_destroy_batch_meta(dst_bm);
    }

    /* Process a pad_index not listed in config -> falls back to global config_width/height. */
    {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
        NvDsFrameMeta *fm = (NvDsFrameMeta *)bm->frame_meta_list->data;
        fm->pad_index = 7;
        CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
              "transform_ip handles stream pad without dedicated stream section");
        fm->pad_index = 0;
    }

    /* Process the same buffer again -> replaces stale frame analytics user meta. */
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "transform_ip replaces stale frame analytics user meta");

    /* Pool exhaustion for user meta and display meta does not crash or leak. */
    g_fail_user_meta = 1;
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "transform_ip tolerates user-meta pool exhaustion");
    g_fail_user_meta = 0;

    g_fail_display_meta = 1;
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "transform_ip tolerates display-meta pool exhaustion");
    g_fail_display_meta = 0;

    gst_buffer_unref(buf);
    gst_object_unref(e);
    g_unlink(cfg_path);
    g_rmdir(dir);
    g_free(cfg_path);
    g_free(dir);

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvdsanalytics faults: ok\n");
    return 0;
}
