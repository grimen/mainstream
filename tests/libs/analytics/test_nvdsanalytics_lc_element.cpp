/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsanalytics element, line crossing / direction end to end.
 *
 *   videotestsrc -> nvstreammux -> [probe: add moving tracked objects]
 *     -> nvdsanalytics config-file=<LC+DIR cfg> unique-id=5 -> [probe: read meta] -> fakesink
 *
 * Contract (public DS element + includes/nvds_analytics_meta.h, Apache sample
 * config / sample app deepstream_nvdsanalytics_meta.cpp):
 *  - "config-file" property takes the key-file config.
 *  - Each frame carries one NVDS_USER_FRAME_META_NVDSANALYTICS user meta
 *    (NvDsAnalyticsFrameMeta) with unique_id; objLCCumCnt / objLCCurrCnt
 *    hold every enabled line.
 *  - Objects with an analytics status carry NVDS_USER_OBJ_META_NVDSANALYTICS
 *    (NvDsAnalyticsObjInfo) with lcStatus / dirStatus.
 *  - A config file that cannot be parsed makes the element fail to start.
 * SKIP when the plugins are not built.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>

#include "gstnvdsmeta.h"
#include "nvds_analytics_meta.h"
#include "nvdsmeta.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

#define W 640
#define H 480
#define NFRAMES 90

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int try_load(const char *dir, const char *so)
{
    char path[768];
    snprintf(path, sizeof path, "%s/%s", dir, so);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    if (!pl) {
        g_clear_error(&err);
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
    int ok = 0;
    for (gchar **p = dirs; p && *p && !ok; p++)
        ok = try_load(*p, so);
    g_strfreev(dirs);
    return ok;
}

/* Two lines in one group (extended=0): "Exit" is on the object path, "Far" is
 * on the same y but off to the right, so only its infinite extension is hit.
 * class-id=0: the class-2 object on the same path must never count. */
static const char *CFG = "[property]\n"
                         "enable=1\n"
                         "config-width=640\n"
                         "config-height=480\n"
                         "osd-mode=2\n"
                         "\n"
                         "[line-crossing-stream-0]\n"
                         "enable=1\n"
                         "line-crossing-Exit=320;100;320;400;100;240;400;240\n"
                         "line-crossing-Far=320;100;320;400;500;240;630;240\n"
                         "class-id=0\n"
                         "extended=0\n"
                         "mode=balanced\n"
                         "\n"
                         "[direction-detection-stream-0]\n"
                         "enable=1\n"
                         "direction-South=320;100;320;400;\n"
                         "direction-North=320;400;320;100;\n"
                         "class-id=0\n";

/* ---- upstream probe: two tracked objects moving down 8 px/frame ---- */
static GstPadProbeReturn add_objects(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    if (!bm)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        int f = (int)fm->frame_num;
        struct {
            guint64 id;
            gint cls;
            float left;
        } objs[2] = {{1, 0, 300.f}, {2, 2, 200.f}};
        for (int i = 0; i < 2; i++) {
            NvDsObjectMeta *om = nvds_acquire_obj_meta_from_pool(bm);
            om->unique_component_id = 1;
            om->class_id = objs[i].cls;
            om->object_id = objs[i].id;
            om->confidence = 0.9f;
            om->rect_params.left = objs[i].left;
            om->rect_params.top = 20.f + 4.f * (float)f;
            om->rect_params.width = 40.f;
            om->rect_params.height = 40.f;
            nvds_add_obj_meta_to_frame(fm, om, NULL);
        }
    }
    return GST_PAD_PROBE_OK;
}

/* ---- downstream probe: collect nvdsanalytics meta ---- */
typedef struct {
    int frames;
    int frames_with_meta;
    int frames_bad_uid;
    int frames_multi_meta;
    int exit_key_frames; /* frames whose frame meta has an "Exit" key */
    int far_key_frames;
    guint64 exit_curr_sum;
    guint64 exit_cum_last;
    guint64 far_cum_last;
    int obj1_lc_frames; /* frames where obj 1 lcStatus has Exit */
    int obj2_lc_frames; /* the class-2 object: must stay 0 */
    int obj1_south;
    int obj1_north;
    int obj_meta_bad_uid;
} Seen;

static GstPadProbeReturn read_meta(GstPad *, GstPadProbeInfo *info, gpointer ud)
{
    Seen *s = (Seen *)ud;
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!bm)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        s->frames++;
        int n = 0;
        for (NvDsMetaList *u = fm->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)u->data;
            if (um->base_meta.meta_type != NVDS_USER_FRAME_META_NVDSANALYTICS)
                continue;
            n++;
            NvDsAnalyticsFrameMeta *am = (NvDsAnalyticsFrameMeta *)um->user_meta_data;
            if (!am)
                continue;
            if (am->unique_id != 5)
                s->frames_bad_uid++;
            if (am->objLCCumCnt.count("Exit") && am->objLCCurrCnt.count("Exit")) {
                s->exit_key_frames++;
                s->exit_curr_sum += am->objLCCurrCnt["Exit"];
                s->exit_cum_last = am->objLCCumCnt["Exit"];
            }
            if (am->objLCCumCnt.count("Far")) {
                s->far_key_frames++;
                s->far_cum_last = am->objLCCumCnt["Far"];
            }
        }
        if (n >= 1)
            s->frames_with_meta++;
        if (n > 1)
            s->frames_multi_meta++;
        for (NvDsMetaList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *om = (NvDsObjectMeta *)o->data;
            for (NvDsMetaList *u = om->obj_user_meta_list; u; u = u->next) {
                NvDsUserMeta *um = (NvDsUserMeta *)u->data;
                if (um->base_meta.meta_type != NVDS_USER_OBJ_META_NVDSANALYTICS)
                    continue;
                NvDsAnalyticsObjInfo *oi = (NvDsAnalyticsObjInfo *)um->user_meta_data;
                if (!oi)
                    continue;
                if (oi->unique_id != 5)
                    s->obj_meta_bad_uid++;
                bool has_exit = false;
                for (auto &lbl : oi->lcStatus)
                    if (lbl == "Exit")
                        has_exit = true;
                if (om->object_id == 1) {
                    s->obj1_lc_frames += has_exit;
                    if (oi->dirStatus.find("South") != std::string::npos)
                        s->obj1_south++;
                    if (oi->dirStatus.find("North") != std::string::npos)
                        s->obj1_north++;
                }
                else if (om->object_id == 2) {
                    s->obj2_lc_frames += has_exit;
                }
            }
        }
    }
    return GST_PAD_PROBE_OK;
}

static GstElement *build(const char *cfg_path, Seen *seen)
{
    char *desc = g_strdup_printf(
        "videotestsrc num-buffers=%d pattern=black ! "
        "video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1 ! "
        "nvstreammux name=mux batch-size=1 width=%d height=%d batched-push-timeout=40000 ! "
        "identity name=inject ! nvdsanalytics name=analytics ! fakesink name=sink sync=false",
        NFRAMES, W, H, W, H);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return NULL;
    }
    GstElement *a = gst_bin_get_by_name(GST_BIN(pipe), "analytics");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(a), "config-file") != NULL,
          "nvdsanalytics has a config-file property");
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(a), "config-file"))
        g_object_set(a, "config-file", cfg_path, NULL);
    g_object_set(a, "unique-id", 5u, NULL);
    gst_object_unref(a);

    GstElement *inj = gst_bin_get_by_name(GST_BIN(pipe), "inject");
    GstPad *p = gst_element_get_static_pad(inj, "src");
    gst_pad_add_probe(p, GST_PAD_PROBE_TYPE_BUFFER, add_objects, NULL, NULL);
    gst_object_unref(p);
    gst_object_unref(inj);

    if (seen) {
        GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
        GstPad *sp = gst_element_get_static_pad(sink, "sink");
        gst_pad_add_probe(sp, GST_PAD_PROBE_TYPE_BUFFER, read_meta, seen, NULL);
        gst_object_unref(sp);
        gst_object_unref(sink);
    }
    return pipe;
}

/* Returns 1 on EOS, 0 on ERROR / start failure / timeout. */
static int run(GstElement *pipe)
{
    int eos = 0;
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBus *bus = gst_element_get_bus(pipe);
    if (sr != GST_STATE_CHANGE_FAILURE) {
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 30 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg) {
            eos = GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
            if (!eos) {
                GError *e = NULL;
                gst_message_parse_error(msg, &e, NULL);
                fprintf(stderr, "  (pipeline error: %s)\n", e ? e->message : "?");
                g_clear_error(&e);
            }
            gst_message_unref(msg);
        }
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    return eos;
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write cfg");
    if (!f)
        return;
    fputs(text, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!load_plugin("gstnvdsanalytics.so") || !load_plugin("gstnvmultistream.so")) {
        printf("SKIP missing gstnvdsanalytics.so / gstnvmultistream.so\n");
        return 0;
    }
    char tmpl[] = "/tmp/analytics-lc-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char cfg[256], bad[256];
    snprintf(cfg, sizeof cfg, "%s/lc.txt", dir);
    snprintf(bad, sizeof bad, "%s/bad.txt", dir);
    write_file(cfg, CFG);
    /* line-crossing group without any line-crossing-<label> key */
    write_file(bad, "[property]\nenable=1\nconfig-width=640\nconfig-height=480\n"
                    "[line-crossing-stream-0]\nenable=1\nclass-id=0\n");

    /* 1. LC / DIR end to end */
    Seen seen;
    memset(&seen, 0, sizeof seen);
    GstElement *pipe = build(cfg, &seen);
    CHECK(pipe != NULL, "build pipeline");
    if (pipe) {
        CHECK(run(pipe), "EOS with LC/DIR config");
        gst_object_unref(pipe);
    }
    printf("frames=%d meta=%d exit_keys=%d curr_sum=%" G_GUINT64_FORMAT " cum=%" G_GUINT64_FORMAT
           " far_keys=%d far_cum=%" G_GUINT64_FORMAT " obj1_lc=%d obj2_lc=%d south=%d north=%d\n",
           seen.frames, seen.frames_with_meta, seen.exit_key_frames, seen.exit_curr_sum,
           seen.exit_cum_last, seen.far_key_frames, seen.far_cum_last, seen.obj1_lc_frames,
           seen.obj2_lc_frames, seen.obj1_south, seen.obj1_north);
    /* the mux may fold the final input buffer into EOS; the crossing is at frame ~45 */
    CHECK(seen.frames >= NFRAMES - 2, "frames reached the sink");
    CHECK(seen.frames_with_meta == seen.frames, "every frame has NvDsAnalyticsFrameMeta");
    CHECK(seen.frames_multi_meta == 0, "one analytics frame meta per frame");
    CHECK(seen.frames_bad_uid == 0, "frame meta unique_id = element unique-id");
    CHECK(seen.exit_key_frames == seen.frames, "Exit in objLCCumCnt/objLCCurrCnt on every frame");
    CHECK(seen.far_key_frames == seen.frames, "never-crossed enabled line still listed");
    CHECK(seen.far_cum_last == 0, "extended=0: off-segment line not counted");
    CHECK(seen.exit_curr_sum == 1, "exactly one Exit crossing reported per-frame");
    CHECK(seen.exit_cum_last == 1, "cumulative Exit count 1 (class-2 object filtered)");
    CHECK(seen.obj1_lc_frames == 1, "object 1 lcStatus has Exit on the crossing frame");
    CHECK(seen.obj2_lc_frames == 0, "class-2 object never crosses (class-id=0)");
    CHECK(seen.obj1_south > 0, "object 1 dirStatus South");
    CHECK(seen.obj1_north == 0, "object 1 never North");
    CHECK(seen.obj_meta_bad_uid == 0, "obj meta unique_id = element unique-id");

    /* 2. unparsable config: the element refuses to start */
    GstElement *bp = build(bad, NULL);
    CHECK(bp != NULL, "build bad-config pipeline");
    if (bp) {
        CHECK(!run(bp), "bad config-file: no EOS (start fails)");
        gst_object_unref(bp);
    }

    (void)unlink(cfg);
    (void)unlink(bad);
    (void)rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsanalytics LC/DIR element: ok\n");
    return 0;
}
