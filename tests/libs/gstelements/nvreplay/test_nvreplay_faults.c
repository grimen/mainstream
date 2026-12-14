/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for src/libs/gstelements/nvreplay:
 * plugin.c, gstnvreplay.c, and gstnvreplaysrc.c.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvreplay.h"

/* ---- Linker --wrap hooks ---- */

static int g_fail_acq_obj_meta = 0;
static int g_fail_elem_reg = 0;
static int g_hide_nvurisrcbin = 0;
static int g_hide_filesrc = 0;
static int g_hide_decodebin = 0;
static int g_fail_bin_add_at = 0;
static int g_fail_elem_link = 0;
static int g_fail_ghost_target = 0;
static int g_iter_resync_once = 0;
static int g_fail_seek_all = 0;
static int g_fail_set_state_ready_at = 0;

static void (*g_captured_pad_added)(GstElement *, GstPad *, gpointer) = NULL;
static gpointer g_captured_pad_added_user = NULL;
static GstPadProbeCallback g_captured_eos_probe = NULL;
static gpointer g_captured_eos_user = NULL;
static GstPad *g_captured_eos_pad = NULL;

static void reset_hooks(void)
{
    g_fail_acq_obj_meta = 0;
    g_fail_elem_reg = 0;
    g_hide_nvurisrcbin = 0;
    g_hide_filesrc = 0;
    g_hide_decodebin = 0;
    g_fail_bin_add_at = 0;
    g_fail_elem_link = 0;
    g_fail_ghost_target = 0;
    g_iter_resync_once = 0;
    g_fail_seek_all = 0;
    g_fail_set_state_ready_at = 0;
}

extern NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_obj_meta > 0 && --g_fail_acq_obj_meta == 0)
        return NULL;
    return __real_nvds_acquire_obj_meta_from_pool(batch_meta);
}

extern gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank,
                                            GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_elem_reg > 0 && --g_fail_elem_reg == 0)
        return FALSE;
    return __real_gst_element_register(plugin, name, rank, type);
}

extern GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (name) {
        if (g_hide_nvurisrcbin && strcmp(name, "nvurisrcbin") == 0)
            return NULL;
        if (g_hide_filesrc && strcmp(name, "filesrc") == 0)
            return NULL;
        if (g_hide_decodebin && strcmp(name, "decodebin") == 0)
            return NULL;
    }
    return __real_gst_element_factory_find(name);
}

extern gboolean __real_gst_bin_add(GstBin *bin, GstElement *element);
gboolean __wrap_gst_bin_add(GstBin *bin, GstElement *element)
{
    if (g_fail_bin_add_at > 0 && --g_fail_bin_add_at == 0)
        return FALSE;
    return __real_gst_bin_add(bin, element);
}

extern gboolean __real_gst_element_link(GstElement *src, GstElement *dest);
gboolean __wrap_gst_element_link(GstElement *src, GstElement *dest)
{
    if (g_fail_elem_link > 0 && --g_fail_elem_link == 0)
        return FALSE;
    return __real_gst_element_link(src, dest);
}

extern gboolean __real_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget);
gboolean __wrap_gst_ghost_pad_set_target(GstGhostPad *gpad, GstPad *newtarget)
{
    if (newtarget && g_fail_ghost_target > 0 && --g_fail_ghost_target == 0)
        return FALSE;
    return __real_gst_ghost_pad_set_target(gpad, newtarget);
}

extern GstIteratorResult __real_gst_iterator_next(GstIterator *it, GValue *elem);
GstIteratorResult __wrap_gst_iterator_next(GstIterator *it, GValue *elem)
{
    if (g_iter_resync_once > 0 && --g_iter_resync_once == 0)
        return GST_ITERATOR_RESYNC;
    return __real_gst_iterator_next(it, elem);
}

extern gboolean __real_gst_element_seek_simple(GstElement *element, GstFormat format,
                                               GstSeekFlags seek_flags, gint64 seek_pos);
gboolean __wrap_gst_element_seek_simple(GstElement *element, GstFormat format,
                                        GstSeekFlags seek_flags, gint64 seek_pos)
{
    if (g_fail_seek_all)
        return FALSE;
    return __real_gst_element_seek_simple(element, format, seek_flags, seek_pos);
}

extern GstStateChangeReturn __real_gst_element_set_state(GstElement *element, GstState state);
GstStateChangeReturn __wrap_gst_element_set_state(GstElement *element, GstState state)
{
    if (state == GST_STATE_READY && g_fail_set_state_ready_at > 0 &&
        --g_fail_set_state_ready_at == 0)
        return GST_STATE_CHANGE_FAILURE;
    return __real_gst_element_set_state(element, state);
}

extern gulong __real_g_signal_connect_data(gpointer instance, const gchar *detailed_signal,
                                           GCallback c_handler, gpointer data,
                                           GClosureNotify destroy_data, GConnectFlags flags);
gulong __wrap_g_signal_connect_data(gpointer instance, const gchar *detailed_signal,
                                    GCallback c_handler, gpointer data, GClosureNotify destroy_data,
                                    GConnectFlags flags)
{
    if (detailed_signal && strcmp(detailed_signal, "pad-added") == 0 && c_handler) {
        g_captured_pad_added = (void (*)(GstElement *, GstPad *, gpointer))c_handler;
        g_captured_pad_added_user = data;
    }
    return __real_g_signal_connect_data(instance, detailed_signal, c_handler, data, destroy_data,
                                        flags);
}

extern gulong __real_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask,
                                       GstPadProbeCallback callback, gpointer user_data,
                                       GDestroyNotify destroy_data);
gulong __wrap_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback callback,
                                gpointer user_data, GDestroyNotify destroy_data)
{
    if (callback && mask == GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        g_captured_eos_probe = callback;
        g_captured_eos_user = user_data;
        g_captured_eos_pad = pad;
    }
    return __real_gst_pad_add_probe(pad, mask, callback, user_data, destroy_data);
}

/* ---- 1. plugin.c ---- */

static void test_plugin_so_load(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(NVREPLAY_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen(%s) failed: %s\n", NVREPLAY_PLUGIN_SO, dlerror());
            exit(2);
        }
        typedef const GstPluginDesc *(*GetDescFn)(void);
        typedef void (*RegFn)(void);
        GetDescFn get_desc = (GetDescFn)dlsym(h, "gst_plugin_nvreplay_get_desc");
        RegFn reg_fn = (RegFn)dlsym(h, "gst_plugin_nvreplay_register");
        assert(get_desc && get_desc()->name);
        assert(reg_fn);
        reg_fn();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ---- 2. gstnvreplay.c faults ---- */

static void write_file(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");
    assert(f != NULL);
    fputs(content, f);
    fclose(f);
}

static void test_nvreplay_faults(void)
{
    reset_hooks();
    /* register failure (583) */
    g_fail_elem_reg = 1;
    assert(!gst_nv_replay_register(NULL));
    assert(gst_nv_replay_register(NULL));

    char dir[] = "/tmp/nvreplay_f_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    gchar *dir_slash = g_strconcat(dir, "/", NULL);
    gchar *sub = g_strconcat(dir_slash, "subdir", NULL);
    assert(mkdir(sub, 0755) == 0);
    gchar *bad_int = g_strconcat(dir_slash, "bad_int.txt", NULL);
    gchar *bad_flt = g_strconcat(dir_slash, "bad_flt.txt", NULL);
    gchar *good = g_strconcat(dir_slash, "good.txt", NULL);
    write_file(bad_int, "abc,0,1,2,3,4,0.9\n");
    write_file(bad_flt, "1,0,notfloat,2,3,4,0.9\n");
    write_file(good, "1,0,10,20,30,40,0.9\n");

    GstElement *rep = gst_element_factory_make("nvreplay", "rep_f");
    assert(rep != NULL);

    /* Invalid property ID default branches (463-465, 493-495) */
    GObjectClass *oc = G_OBJECT_GET_CLASS(rep);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    GParamSpec *ps = g_param_spec_uint("dummy", "d", "d", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(rep), 9999, &v, ps);
    oc->get_property(G_OBJECT(rep), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* 1. g_file_get_contents fail on existing directory (183, 185-186) */
    g_object_set(rep, "label-dir", dir_slash, "file-names", "subdir", NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(rep, GST_STATE_NULL);

    /* 2. parse_leading_int fail (142) */
    g_object_set(rep, "file-names", "bad_int.txt", NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(rep, GST_STATE_NULL);

    /* 3. parse_leading_float fail (154, 214, 217-218) */
    g_object_set(rep, "file-names", "bad_flt.txt", NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(rep, GST_STATE_NULL);

    /* 4. empty file-names (272, 274) */
    g_object_set(rep, "file-names", "", NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(rep, GST_STATE_NULL);

    /* 5. trailing semicolon (256) + invalid max-frame-nums (286, 288-290) */
    g_object_set(rep, "file-names", "good.txt;", "max-frame-nums", "notnum", NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(rep, GST_STATE_NULL);

    /* 6. valid load, then transform_ip without set_caps -> frame_size fallback (355-356) AND
     * nvds_acquire_obj_meta_from_pool NULL (316) */
    g_object_set(rep, "file-names", "good.txt;", "max-frame-nums", "", "interval", 0u, NULL);
    assert(gst_element_set_state(rep, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);

    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->pad_index = 0;
    fm->frame_num = 0;
    fm->pipeline_width = 0;
    fm->pipeline_height = 0;
    fm->source_frame_width = 640;
    fm->source_frame_height = 480;
    nvds_add_frame_meta_to_batch(bm, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;

    g_fail_acq_obj_meta = 1;
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(rep);
    assert(btc->transform_ip(GST_BASE_TRANSFORM(rep), buf) == GST_FLOW_OK);
    gst_buffer_unref(buf);

    gst_element_set_state(rep, GST_STATE_NULL);
    gst_object_unref(rep);
    unlink(bad_int);
    unlink(bad_flt);
    unlink(good);
    rmdir(sub);
    rmdir(dir);
    g_free(dir_slash);
    g_free(sub);
    g_free(bad_int);
    g_free(bad_flt);
    g_free(good);
    reset_hooks();
}

/* ---- 3. gstnvreplaysrc.c faults ---- */

static void test_nvreplaysrc_faults(void)
{
    reset_hooks();

    /* A. Hide both nvurisrcbin & filesrc -> make_inner fails (271-272), apply_props !inner (238),
     * change_state NULL->READY fails (312, 314) */
    g_hide_nvurisrcbin = 1;
    g_hide_filesrc = 1;
    GstElement *s_none = gst_element_factory_make("nvreplaysrc", "rs_none");
    assert(s_none != NULL);
    /* Invalid property ID default branches (342-344, 360-362) */
    GObjectClass *oc = G_OBJECT_GET_CLASS(s_none);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_BOOLEAN);
    GParamSpec *ps = g_param_spec_boolean("dummy", "d", "d", FALSE, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(s_none), 9999, &v, ps);
    oc->get_property(G_OBJECT(s_none), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);
    g_object_set(s_none, "uri", "/tmp/x", NULL); /* 238 */
    assert(gst_element_set_state(s_none, GST_STATE_READY) ==
           GST_STATE_CHANGE_FAILURE); /* 312,314 */
    gst_object_unref(s_none);

    /* B. gst_bin_add fails on inner (275-278) */
    g_hide_filesrc = 0;
    g_fail_bin_add_at = 1;
    GstElement *s_b1 = gst_element_factory_make("nvreplaysrc", "rs_b1");
    assert(s_b1 != NULL);
    gst_object_unref(s_b1);

    /* C. filesrc + decodebin: gst_bin_add fails on decodebin (289-291), then gst_element_link
     * fails (286) */
    g_fail_bin_add_at = 2; /* 1st=filesrc succeeds, 2nd=decodebin fails */
    GstElement *s_b2 = gst_element_factory_make("nvreplaysrc", "rs_b2");
    assert(s_b2 != NULL);
    gst_object_unref(s_b2);

    g_fail_elem_link = 1;
    GstElement *s_lk = gst_element_factory_make("nvreplaysrc", "rs_lk");
    assert(s_lk != NULL);
    /* READY->PAUSED with empty URI (319-320) */
    assert(gst_element_set_state(s_lk, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(s_lk, GST_STATE_NULL);
    gst_object_unref(s_lk);

    /* D. filesrc WITHOUT decodebin -> ghost_existing_src_pads hits GST_ITERATOR_OK (147-152) and
     * GST_ITERATOR_RESYNC (154-156); uri_to_location non-file (87) & bad file URI (90-91) */
    g_hide_decodebin = 1;
    g_iter_resync_once = 1;
    GstElement *s_fs = gst_element_factory_make("nvreplaysrc", "rs_fs");
    assert(s_fs != NULL);
    g_object_set(s_fs, "uri", "/tmp/plain_path.h264", NULL); /* 87 */
    g_object_set(s_fs, "uri", "file://bad\x01uri", NULL);    /* 90-91 */
    gst_object_unref(s_fs);

    /* E. filesrc + decodebin: on_pad_added edges (118, 131, 133, 135), on_eos_probe edges (221,
     * 227-232), idle_loop + restart_inner (165-211) including inner/decoder READY failure */
    g_hide_decodebin = 0;
    GstElement *s_dec = gst_element_factory_make("nvreplaysrc", "rs_dec");
    assert(s_dec != NULL);
    assert(g_captured_pad_added && g_captured_pad_added_user);
    assert(g_captured_eos_probe && g_captured_eos_user && g_captured_eos_pad);

    /* on_pad_added: sink pad (131), audio pad (118, 133), ghost_src_to fail (135) */
    GstPad *sinkp = gst_pad_new("sink", GST_PAD_SINK);
    g_captured_pad_added(NULL, sinkp, g_captured_pad_added_user); /* 131 */
    gst_object_unref(sinkp);

    GstStaticPadTemplate at = GST_STATIC_PAD_TEMPLATE("src_a", GST_PAD_SRC, GST_PAD_ALWAYS,
                                                      GST_STATIC_CAPS("audio/x-raw"));
    GstPad *ap = gst_pad_new_from_static_template(&at, "asrc_0");
    g_captured_pad_added(NULL, ap, g_captured_pad_added_user); /* 118, 133 */
    gst_object_unref(ap);

    GstStaticPadTemplate vt = GST_STATIC_PAD_TEMPLATE("src_v", GST_PAD_SRC, GST_PAD_ALWAYS,
                                                      GST_STATIC_CAPS("video/x-raw"));
    GstPad *vp = gst_pad_new_from_static_template(&vt, "vsrc_0");
    g_fail_ghost_target = 1;
    g_captured_pad_added(NULL, vp, g_captured_pad_added_user); /* 135 */
    gst_object_unref(vp);

    /* on_eos_probe: non-event (221), then file-loop=TRUE + EOS (229-232) + duplicate EOS (227-228)
     */
    GstPadProbeInfo info;
    memset(&info, 0, sizeof(info));
    info.type = GST_PAD_PROBE_TYPE_BUFFER;
    assert(g_captured_eos_probe(g_captured_eos_pad, &info, g_captured_eos_user) ==
           GST_PAD_PROBE_OK);

    g_object_set(s_dec, "uri", "/tmp/nonexistent_replay.h264", "file-loop", TRUE, NULL);
    GstEvent *eos1 = gst_event_new_eos();
    info.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
    info.data = eos1;
    assert(g_captured_eos_probe(g_captured_eos_pad, &info, g_captured_eos_user) ==
           GST_PAD_PROBE_DROP);
    /* Second EOS while seek_pending == TRUE -> hits 227-228 */
    assert(g_captured_eos_probe(g_captured_eos_pad, &info, g_captured_eos_user) ==
           GST_PAD_PROBE_DROP);

    /* Run idle_loop with all seeks failing -> hits 194-206 and restart_inner success (165-184)! */
    g_fail_seek_all = 1;
    while (g_main_context_iteration(NULL, FALSE))
        ;

    /* Run idle_loop again with inner set_state(READY) failing -> 173-174, 207-208 */
    assert(g_captured_eos_probe(g_captured_eos_pad, &info, g_captured_eos_user) ==
           GST_PAD_PROBE_DROP);
    g_fail_set_state_ready_at = 1;
    while (g_main_context_iteration(NULL, FALSE))
        ;

    /* Run idle_loop again with decoder set_state(READY) failing -> 175-177, 207-208 */
    assert(g_captured_eos_probe(g_captured_eos_pad, &info, g_captured_eos_user) ==
           GST_PAD_PROBE_DROP);
    g_fail_set_state_ready_at = 2;
    while (g_main_context_iteration(NULL, FALSE))
        ;

    gst_event_unref(eos1);
    g_fail_seek_all = 0;
    gst_element_set_state(s_dec, GST_STATE_NULL);
    gst_object_unref(s_dec);

    /* F. Trigger idle_loop -> restart_inner with self->inner == NULL (169-170):
     * Use s_dec's captured eos_probe on an instance whose make_inner failed! */
    g_hide_nvurisrcbin = 1;
    g_hide_filesrc = 1;
    GstElement *s_empty = gst_element_factory_make("nvreplaysrc", "rs_emp");
    assert(s_empty != NULL);
    g_object_set(s_empty, "file-loop", TRUE, NULL);
    GstEvent *eos2 = gst_event_new_eos();
    info.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
    info.data = eos2;
    g_fail_seek_all = 1;
    assert(g_captured_eos_probe(NULL, &info, s_empty) == GST_PAD_PROBE_DROP);
    while (g_main_context_iteration(NULL, FALSE))
        ;
    gst_event_unref(eos2);
    gst_object_unref(s_empty);

    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_so_load();

    gst_init(&argc, &argv);
    test_nvreplay_faults();
    test_nvreplaysrc_faults();

    printf("test_nvreplay_faults: ALL PASS\n");
    return 0;
}
