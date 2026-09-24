/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsanalytics element, display meta and object count end to end (#317).
 *
 *   videotestsrc -> nvstreammux -> [probe: add moving tracked objects]
 *     -> nvdsanalytics config-file=<LC+DIR cfg> -> [probe: read meta] -> fakesink
 *
 * Contract (public DS nvdsanalytics docs, includes/nvds_analytics_meta.h,
 * Apache sample config_nvdsanalytics.txt and deepstream_nvdsanalytics_meta.cpp,
 * Apache gstnvdsanalytics.cpp):
 *  - NvDsAnalyticsFrameMeta.objCnt holds the object count per class id.
 *  - osd-mode=2: every frame carries NvDsDisplayMeta with one label per
 *    enabled line / direction ("<label>=<cumulative count>" for lines, the
 *    label for directions), a "Count for ClassId<N>=<M> ..." label when
 *    display-obj-cnt=1, and the lines: per line-crossing entry the direction
 *    arrow (shaft + two head strokes) and the line, per direction the arrow.
 *    Labels use display-font-size.
 *  - osd-mode=2: objects with an analytics status get it in
 *    NvDsObjectMeta.text_params.display_text.
 *  - osd-mode=0 and display-obj-cnt=0: no display meta, object text untouched.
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

#define LC_DIR_GROUPS                                                                              \
    "[line-crossing-stream-0]\n"                                                                   \
    "enable=1\n"                                                                                   \
    "line-crossing-Exit=320;100;320;400;100;240;400;240\n"                                         \
    "line-crossing-Far=320;100;320;400;500;240;630;240\n"                                          \
    "class-id=0\n"                                                                                 \
    "extended=0\n"                                                                                 \
    "mode=balanced\n"                                                                              \
    "\n"                                                                                           \
    "[direction-detection-stream-0]\n"                                                             \
    "enable=1\n"                                                                                   \
    "direction-South=320;100;320;400;\n"                                                           \
    "direction-North=320;400;320;100;\n"                                                           \
    "class-id=0\n"

static const char *CFG_OSD2 = "[property]\n"
                              "enable=1\n"
                              "config-width=640\n"
                              "config-height=480\n"
                              "osd-mode=2\n"
                              "display-font-size=15\n"
                              "display-obj-cnt=1\n"
                              "\n" LC_DIR_GROUPS;

static const char *CFG_OSD0 = "[property]\n"
                              "enable=1\n"
                              "config-width=640\n"
                              "config-height=480\n"
                              "osd-mode=0\n"
                              "display-obj-cnt=0\n"
                              "\n" LC_DIR_GROUPS;

/* ---- upstream probe: object 1 (class 0) and 2 (class 2) moving down 4 px/frame ---- */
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

/* ---- downstream probe ---- */
typedef struct {
    int frames;
    int frames_objcnt_ok;   /* objCnt == {0:1, 2:1} */
    int frames_display;     /* frames with any NvDsDisplayMeta */
    int frames_labels_ok;   /* 5 labels */
    int frames_lines_ok;    /* 14 lines */
    int frames_count_label; /* "Count for ClassId0=1 ClassId2=1" */
    int frames_exit_label;  /* "Exit=<n>" */
    int frames_far_label;   /* "Far=0" */
    int frames_dir_labels;  /* "South" and "North" */
    int bad_font;           /* labels not at display-font-size */
    int last_exit_cum;      /* <n> of the last "Exit=<n>" */
    int obj1_lc_text;       /* frames where object 1 text has LC:Exit */
    int obj1_dir_text;      /* frames where object 1 text has DIR:South */
    int obj2_text;          /* frames where object 2 has any analytics text */
    int obj_text_any;       /* frames where any object has display_text */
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
        for (NvDsMetaList *u = fm->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)u->data;
            if (um->base_meta.meta_type != NVDS_USER_FRAME_META_NVDSANALYTICS)
                continue;
            NvDsAnalyticsFrameMeta *am = (NvDsAnalyticsFrameMeta *)um->user_meta_data;
            if (am && am->objCnt.size() == 2 && am->objCnt.count(0) && am->objCnt.at(0) == 1 &&
                am->objCnt.count(2) && am->objCnt.at(2) == 1)
                s->frames_objcnt_ok++;
        }
        guint labels = 0, lines = 0;
        bool count = false, exit_l = false, far_l = false, south = false, north = false;
        for (NvDsMetaList *d = fm->display_meta_list; d; d = d->next) {
            NvDsDisplayMeta *dm = (NvDsDisplayMeta *)d->data;
            labels += dm->num_labels;
            lines += dm->num_lines;
            for (guint i = 0; i < dm->num_labels && i < MAX_ELEMENTS_IN_DISPLAY_META; i++) {
                const NvOSD_TextParams &t = dm->text_params[i];
                if (!t.display_text)
                    continue;
                std::string txt = t.display_text;
                if (t.font_params.font_size != 15)
                    s->bad_font++;
                if (txt == "Count for ClassId0=1 ClassId2=1")
                    count = true;
                if (txt.compare(0, 5, "Exit=") == 0) {
                    exit_l = true;
                    s->last_exit_cum = atoi(txt.c_str() + 5);
                }
                if (txt == "Far=0")
                    far_l = true;
                if (txt == "South")
                    south = true;
                if (txt == "North")
                    north = true;
            }
        }
        if (fm->display_meta_list)
            s->frames_display++;
        s->frames_labels_ok += labels == 5;
        s->frames_lines_ok += lines == 14;
        s->frames_count_label += count;
        s->frames_exit_label += exit_l;
        s->frames_far_label += far_l;
        s->frames_dir_labels += south && north;

        bool any_text = false;
        for (NvDsMetaList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *om = (NvDsObjectMeta *)o->data;
            const char *txt = om->text_params.display_text;
            if (!txt)
                continue;
            any_text = true;
            if (om->object_id == 1) {
                s->obj1_lc_text += strstr(txt, "LC:Exit") != NULL;
                s->obj1_dir_text += strstr(txt, "DIR:South") != NULL;
            }
            else if (om->object_id == 2 && (strstr(txt, "LC:") || strstr(txt, "DIR:"))) {
                s->obj2_text++;
            }
        }
        s->obj_text_any += any_text;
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
    g_object_set(a, "config-file", cfg_path, NULL);
    gst_object_unref(a);

    GstElement *inj = gst_bin_get_by_name(GST_BIN(pipe), "inject");
    GstPad *p = gst_element_get_static_pad(inj, "src");
    gst_pad_add_probe(p, GST_PAD_PROBE_TYPE_BUFFER, add_objects, NULL, NULL);
    gst_object_unref(p);
    gst_object_unref(inj);

    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    GstPad *sp = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(sp, GST_PAD_PROBE_TYPE_BUFFER, read_meta, seen, NULL);
    gst_object_unref(sp);
    gst_object_unref(sink);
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

static int run_cfg(const char *path, Seen *seen)
{
    memset(seen, 0, sizeof *seen);
    GstElement *pipe = build(path, seen);
    CHECK(pipe != NULL, "build pipeline");
    if (!pipe)
        return 0;
    int ok = run(pipe);
    gst_object_unref(pipe);
    return ok;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!load_plugin("gstnvdsanalytics.so") || !load_plugin("gstnvmultistream.so")) {
        printf("SKIP missing gstnvdsanalytics.so / gstnvmultistream.so\n");
        return 0;
    }
    char tmpl[] = "/tmp/analytics-osd-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char cfg2[256], cfg0[256];
    snprintf(cfg2, sizeof cfg2, "%s/osd2.txt", dir);
    snprintf(cfg0, sizeof cfg0, "%s/osd0.txt", dir);
    write_file(cfg2, CFG_OSD2);
    write_file(cfg0, CFG_OSD0);

    /* 1. osd-mode=2, display-obj-cnt=1, display-font-size=15 */
    Seen s;
    CHECK(run_cfg(cfg2, &s), "EOS with osd-mode=2");
    printf("osd2: frames=%d objcnt=%d display=%d labels5=%d lines14=%d count=%d exit=%d "
           "far=%d dirs=%d bad_font=%d exit_cum=%d obj1_lc=%d obj1_dir=%d obj2=%d\n",
           s.frames, s.frames_objcnt_ok, s.frames_display, s.frames_labels_ok, s.frames_lines_ok,
           s.frames_count_label, s.frames_exit_label, s.frames_far_label, s.frames_dir_labels,
           s.bad_font, s.last_exit_cum, s.obj1_lc_text, s.obj1_dir_text, s.obj2_text);
    CHECK(s.frames >= NFRAMES - 2, "frames reached the sink");
    CHECK(s.frames_objcnt_ok == s.frames, "objCnt = one object per class on every frame");
    CHECK(s.frames_display == s.frames, "every frame has NvDsDisplayMeta");
    CHECK(s.frames_labels_ok == s.frames, "5 labels per frame (count, 2 lines, 2 directions)");
    CHECK(s.frames_lines_ok == s.frames, "14 lines per frame (2 x LC 4, 2 x DIR 3)");
    CHECK(s.frames_count_label == s.frames, "object count label on every frame");
    CHECK(s.frames_exit_label == s.frames, "Exit=<cumulative> label on every frame");
    CHECK(s.frames_far_label == s.frames, "never-crossed line label reads 0");
    CHECK(s.frames_dir_labels == s.frames, "direction labels on every frame");
    CHECK(s.bad_font == 0, "labels use display-font-size");
    CHECK(s.last_exit_cum == 1, "Exit label shows the cumulative count after the crossing");
    CHECK(s.obj1_lc_text == 1, "object 1 text shows LC:Exit on the crossing frame");
    CHECK(s.obj1_dir_text > 0, "object 1 text shows DIR:South");
    CHECK(s.obj2_text == 0, "class-2 object gets no LC/DIR text");

    /* 2. osd-mode=0, display-obj-cnt=0: nothing drawn, meta still there */
    Seen z;
    CHECK(run_cfg(cfg0, &z), "EOS with osd-mode=0");
    printf("osd0: frames=%d objcnt=%d display=%d obj_text=%d\n", z.frames, z.frames_objcnt_ok,
           z.frames_display, z.obj_text_any);
    CHECK(z.frames >= NFRAMES - 2, "osd-mode=0 frames reached the sink");
    CHECK(z.frames_objcnt_ok == z.frames, "osd-mode=0 still fills objCnt");
    CHECK(z.frames_display == 0, "osd-mode=0: no display meta");
    CHECK(z.obj_text_any == 0, "osd-mode=0: object text untouched");

    (void)unlink(cfg2);
    (void)unlink(cfg0);
    (void)rmdir(dir);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvdsanalytics display meta element: ok\n");
    return 0;
}
