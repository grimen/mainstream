/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live mux → nvdsanalytics (ROI / overcrowd) EOS.
 *
 * Contract (GREEN gst element properties, not a mirror of this file):
 *   videotestsrc → nvstreammux → nvdsanalytics → fakesink
 *   PLAYING → EOS. SKIP if gstnvdsanalytics.so is missing.
 *   Configure ROI/overcrowd via properties the element already exposes
 *   (unique-id, enable; config-file when present). Do not invent properties.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

#define FRAME_W 160
#define FRAME_H 120

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static guint g_analytics_frames;
static guint g_bad_analytics_frames;

static GstPadProbeReturn count_analytics_meta(GstPad *, GstPadProbeInfo *info, gpointer)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(info->data);
    for (NvDsMetaList *frame = batch ? batch->frame_meta_list : NULL; frame; frame = frame->next) {
        NvDsFrameMeta *fm = frame->data;
        guint count = 0;
        for (NvDsMetaList *item = fm->frame_user_meta_list; item; item = item->next) {
            NvDsUserMeta *um = item->data;
            if (um && um->base_meta.meta_type == NVDS_FRAME_META_NVDSANALYTICS)
                count++;
        }
        g_analytics_frames++;
        NvDsUserMeta *first = fm->frame_user_meta_list ? fm->frame_user_meta_list->data : NULL;
        if (count != 1 || !first || first->base_meta.meta_type != NVDS_FRAME_META_NVDSANALYTICS)
            g_bad_analytics_frames++;
    }
    return GST_PAD_PROBE_OK;
}

static int try_load(const char *dir, const char *so)
{
    char path[768];
    snprintf(path, sizeof path, "%s/%s", dir, so);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    if (!pl) {
        if (err)
            g_error_free(err);
        return 0;
    }
    gst_object_unref(pl);
    return 1;
}

static int load_plugin(const char *so)
{
    if (try_load(GST_PLUGIN_DIR, so))
        return 1;
    const char *env = getenv("GST_PLUGIN_PATH");
    if (!env || !env[0])
        return 0;
    gchar **dirs = g_strsplit(env, ":", -1);
    for (gchar **p = dirs; p && *p; p++) {
        if (try_load(*p, so)) {
            g_strfreev(dirs);
            return 1;
        }
    }
    g_strfreev(dirs);
    return 0;
}

static void write_roi_oc_cfg(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "roi/overcrowd cfg");
    if (!f)
        return;
    /* Apache sample shape (deepstream-nvdsanalytics-test); stream-0 ROI + OC. */
    fprintf(f,
            "[property]\n"
            "enable=1\n"
            "config-width=%d\n"
            "config-height=%d\n"
            "osd-mode=0\n"
            "\n"
            "[roi-filtering-stream-0]\n"
            "enable=1\n"
            "roi-RF=0;0;%d;0;%d;%d;0;%d\n"
            "inverse-roi=0\n"
            "class-id=-1\n"
            "\n"
            "[overcrowding-stream-0]\n"
            "enable=1\n"
            "roi-OC=0;0;%d;0;%d;%d;0;%d\n"
            "object-threshold=3\n"
            "class-id=-1\n",
            FRAME_W, FRAME_H, FRAME_W, FRAME_W, FRAME_H, FRAME_H, FRAME_W, FRAME_W, FRAME_H,
            FRAME_H);
    fclose(f);
}

static void configure_analytics(GstElement *pipe, const char *cfg)
{
    GstElement *el = gst_bin_get_by_name(GST_BIN(pipe), "analytics");
    CHECK(el != NULL, "nvdsanalytics in bin");
    if (!el)
        return;
    /* unique-id / enable are installed on the GREEN element. */
    g_object_set(el, "unique-id", 3u, "enable", TRUE, NULL);
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(el), "config-file")) {
        write_roi_oc_cfg(cfg);
        g_object_set(el, "config-file", cfg, NULL);
    }
    gst_object_unref(el);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!load_plugin("gstnvdsanalytics.so")) {
        printf("SKIP missing gstnvdsanalytics.so\n");
        return 0;
    }
    if (!load_plugin("gstnvmultistream.so")) {
        fprintf(stderr, "FAIL missing gstnvmultistream.so (mux required for live pipeline)\n");
        return 1;
    }

    char tmpl[] = "/tmp/analytics-live-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/config_nvdsanalytics.txt", dir);

    char *desc = g_strdup_printf(
        "videotestsrc num-buffers=4 pattern=ball ! "
        "video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
        "nvstreammux name=mux batch-size=1 width=%d height=%d batched-push-timeout=40000 ! "
        "nvdsanalytics name=analytics unique-id=3 enable=true ! "
        "fakesink sync=false",
        FRAME_W, FRAME_H, FRAME_W, FRAME_H);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse mux→nvdsanalytics");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    configure_analytics(pipe, cfg);
    GstElement *analytics = gst_bin_get_by_name(GST_BIN(pipe), "analytics");
    GstPad *src = analytics ? gst_element_get_static_pad(analytics, "src") : NULL;
    if (src) {
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_analytics_meta, NULL, NULL);
        gst_object_unref(src);
    }
    if (analytics)
        gst_object_unref(analytics);

    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr != GST_STATE_CHANGE_FAILURE) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg != NULL, "bus message");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "ERROR: %s %s\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "pipeline ERROR");
        }
        else {
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        }
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(bus);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    (void)unlink(cfg);
    (void)rmdir(dir);

    CHECK(g_analytics_frames == 4, "four analytics frame results");
    CHECK(g_bad_analytics_frames == 0, "exactly one current analytics user meta per frame");

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("analytics live mux→nvdsanalytics: ok\n");
    return 0;
}
