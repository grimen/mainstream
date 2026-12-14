/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for src/libs/gstelements/dynamicsrcbin.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdynamicsrcbin.h"

/* ---- Linker --wrap hooks ---- */

static int g_hide_nvurisrcbin = 0;
static int g_hide_uridecodebin = 0;
static int g_hide_filesrc = 0;
static int g_fail_make_queue = 0;
static int g_fail_make_identity = 0;
static int g_fail_add_nvds_meta = 0;
static int g_fail_get_qsink = 0;
static int g_fail_pad_link = 0;
static int g_fail_elem_reg = 0;

static NvDsMetaCopyFunc g_captured_copy_func = NULL;
static GstPadProbeCallback g_captured_probe_cb = NULL;
static gpointer g_captured_probe_user = NULL;
static GstPad *g_captured_probe_pad = NULL;
static void (*g_captured_pad_added)(GstElement *, GstPad *, gpointer) = NULL;
static gpointer g_captured_pad_added_user = NULL;

static void reset_hooks(void)
{
    g_hide_nvurisrcbin = 0;
    g_hide_uridecodebin = 0;
    g_hide_filesrc = 0;
    g_fail_make_queue = 0;
    g_fail_make_identity = 0;
    g_fail_add_nvds_meta = 0;
    g_fail_get_qsink = 0;
    g_fail_pad_link = 0;
    g_fail_elem_reg = 0;
}

extern GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    if (name) {
        if (g_hide_nvurisrcbin && strcmp(name, "nvurisrcbin") == 0)
            return NULL;
        if (g_hide_uridecodebin && strcmp(name, "uridecodebin") == 0)
            return NULL;
        if (g_hide_filesrc && strcmp(name, "filesrc") == 0)
            return NULL;
    }
    return __real_gst_element_factory_find(name);
}

extern GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);
GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    if (factoryname) {
        if (g_fail_make_queue && strcmp(factoryname, "queue") == 0)
            return NULL;
        if (g_fail_make_identity && strcmp(factoryname, "identity") == 0)
            return NULL;
    }
    return __real_gst_element_factory_make(factoryname, name);
}

extern NvDsMeta *__real_gst_buffer_add_nvds_meta(GstBuffer *buffer, gpointer meta_data,
                                                 gpointer user_data, NvDsMetaCopyFunc copy_func,
                                                 NvDsMetaReleaseFunc release_func);
NvDsMeta *__wrap_gst_buffer_add_nvds_meta(GstBuffer *buffer, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func)
{
    if (copy_func)
        g_captured_copy_func = copy_func;
    if (g_fail_add_nvds_meta > 0 && --g_fail_add_nvds_meta == 0)
        return NULL;
    return __real_gst_buffer_add_nvds_meta(buffer, meta_data, user_data, copy_func, release_func);
}

extern gulong __real_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask,
                                       GstPadProbeCallback callback, gpointer user_data,
                                       GDestroyNotify destroy_data);
gulong __wrap_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback callback,
                                gpointer user_data, GDestroyNotify destroy_data)
{
    if (callback && (mask & GST_PAD_PROBE_TYPE_BUFFER_LIST)) {
        g_captured_probe_cb = callback;
        g_captured_probe_user = user_data;
        g_captured_probe_pad = pad;
    }
    return __real_gst_pad_add_probe(pad, mask, callback, user_data, destroy_data);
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

extern GstPad *__real_gst_element_get_static_pad(GstElement *element, const gchar *name);
GstPad *__wrap_gst_element_get_static_pad(GstElement *element, const gchar *name)
{
    if (g_fail_get_qsink > 0 && name && strcmp(name, "sink") == 0 && --g_fail_get_qsink == 0)
        return NULL;
    return __real_gst_element_get_static_pad(element, name);
}

extern GstPadLinkReturn __real_gst_pad_link(GstPad *srcpad, GstPad *sinkpad);
GstPadLinkReturn __wrap_gst_pad_link(GstPad *srcpad, GstPad *sinkpad)
{
    if (g_fail_pad_link > 0 && --g_fail_pad_link == 0)
        return GST_PAD_LINK_REFUSED;
    return __real_gst_pad_link(srcpad, sinkpad);
}

extern gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank,
                                            GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_elem_reg > 0 && --g_fail_elem_reg == 0)
        return FALSE;
    return __real_gst_element_register(plugin, name, rank, type);
}

/* ---- Helpers ---- */

typedef struct {
    GstElement *bin;
    gint target_id;
    int fired;
} ReenterCtx;

static GstPadProbeReturn reenter_remove_probe(GstPad *pad, GstPadProbeInfo *info, gpointer udata)
{
    ReenterCtx *ctx = udata;
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    (void)pad;
    if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_CUSTOM_DOWNSTREAM && !ctx->fired) {
        ctx->fired = 1;
        /* Re-enter remove-source on the same id while src->removing == TRUE (hits 601-603) */
        g_signal_emit_by_name(ctx->bin, "remove-source", ctx->target_id);
    }
    return GST_PAD_PROBE_OK;
}

/* ---- Tests ---- */

static void test_plugin_so_load(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(DYNSRC_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen(%s) failed: %s\n", DYNSRC_PLUGIN_SO, dlerror());
            exit(2);
        }
        typedef const GstPluginDesc *(*GetDescFn)(void);
        typedef void (*RegFn)(void);
        GetDescFn get_desc = (GetDescFn)dlsym(h, "gst_plugin_nvdynamicsrcbin_get_desc");
        RegFn reg_fn = (RegFn)dlsym(h, "gst_plugin_nvdynamicsrcbin_register");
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

static void test_init_and_register_faults(void)
{
    reset_hooks();
    /* register failure (815) */
    g_fail_elem_reg = 1;
    assert(!gst_nv_dynamic_src_bin_register(NULL));
    assert(gst_nv_dynamic_src_bin_register(NULL));

    /* init fallback to identity (791) */
    g_fail_make_queue = 1;
    GstElement *b1 = gst_element_factory_make("nvdynamicsrcbin", "dyn_id");
    assert(b1 != NULL);
    gst_object_unref(b1);

    /* init fallback to ghost_pad_new_no_target when both queue and identity fail (802) */
    g_fail_make_identity = 1;
    GstElement *b2 = gst_element_factory_make("nvdynamicsrcbin", "dyn_noq");
    assert(b2 != NULL);
    gst_object_unref(b2);
    reset_hooks();
}

static void test_uri_child_probe_and_lifecycle_faults(void)
{
    reset_hooks();
    GstElement *bin = gst_element_factory_make("nvdynamicsrcbin", "dyn_f");
    assert(bin != NULL);

    /* Invalid property ID default branches (650-652, 687-689) */
    GObjectClass *oc = G_OBJECT_GET_CLASS(bin);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    GParamSpec *ps = g_param_spec_uint("dummy", "d", "d", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(bin), 9999, &v, ps);
    oc->get_property(G_OBJECT(bin), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* uri_allowed edges: NULL/empty (147), file:// nonexistent (154-156 -> FALSE), rtsp:// (154-156
     * -> TRUE) */
    g_signal_emit_by_name(bin, "add-source", NULL, 1);
    g_signal_emit_by_name(bin, "add-source", "", 2);
    g_signal_emit_by_name(bin, "add-source", "file:///nonexistent_dynsrc_file.mp4", 3);

    /* make_child failure (all factories hidden -> 476-477) + remove when active==NULL but head of
     * order (609) */
    g_hide_nvurisrcbin = 1;
    g_hide_uridecodebin = 1;
    g_hide_filesrc = 1;
    g_signal_emit_by_name(bin, "add-source", "rtsp://127.0.0.1/s", 10);
    g_signal_emit_by_name(bin, "remove-source", 10); /* hits 609 */

    /* make_child filesrc path (456-461) */
    g_hide_filesrc = 0;
    char tmpf[] = "/tmp/dynsrc_f_XXXXXX";
    int fd = mkstemp(tmpf);
    assert(fd >= 0);
    close(fd);
    g_signal_emit_by_name(bin, "add-source", tmpf, 11);
    g_signal_emit_by_name(bin, "remove-source", 11);

    /* uri_for_decode fallback (169): add 12 (videotestsrc, active), queue 13 (tmpf), unlink tmpf,
     * hide nvurisrcbin so uridecodebin calls uri_for_decode on missing path -> 169! */
    g_hide_nvurisrcbin = 1;
    g_hide_uridecodebin = 0;
    g_signal_emit_by_name(bin, "add-source", "videotestsrc", 12);
    g_signal_emit_by_name(bin, "add-source", tmpf, 13);
    unlink(tmpf);
    g_signal_emit_by_name(bin, "remove-source", 12); /* starts 13 -> uri_for_decode -> 169 */
    g_signal_emit_by_name(bin, "remove-source", 13);
    reset_hooks();

    /* gpu-id property propagation onto active child with gpu-id prop (648) if nvurisrcbin exists;
     * otherwise check if nvurisrcbin is registered */
    {
        /* Use videotestsrc (no gpu-id) + also test with real nvurisrcbin if available via plugin */
        GstElement *b3 = gst_element_factory_make("nvdynamicsrcbin", "dyn_gpu");
        assert(b3 != NULL);
        g_signal_emit_by_name(b3, "add-source", "videotestsrc", 20);
        /* Invoke captured child_src_probe directly for BUFFER_LIST (250-255, 336-341), NULL user
         * (324), non-event (344), NULL event (347), add_nvds_meta fail (242-243), copy(NULL) (205)
         */
        assert(g_captured_probe_cb && g_captured_probe_pad && g_captured_probe_user);
        GstPadProbeInfo info;
        memset(&info, 0, sizeof(info));
        /* user == NULL (324) */
        assert(g_captured_probe_cb(g_captured_probe_pad, &info, NULL) == GST_PAD_PROBE_OK);
        /* non-event (344) */
        info.type = GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM;
        assert(g_captured_probe_cb(g_captured_probe_pad, &info, g_captured_probe_user) ==
               GST_PAD_PROBE_OK);
        /* event downstream with NULL event (347) */
        info.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
        info.data = NULL;
        assert(g_captured_probe_cb(g_captured_probe_pad, &info, g_captured_probe_user) ==
               GST_PAD_PROBE_OK);
        /* BUFFER_LIST (250-255, 336-341) */
        GstBufferList *bl = gst_buffer_list_new();
        gst_buffer_list_add(bl, gst_buffer_new_allocate(NULL, 16, NULL));
        info.type = GST_PAD_PROBE_TYPE_BUFFER_LIST;
        info.data = bl;
        assert(g_captured_probe_cb(g_captured_probe_pad, &info, g_captured_probe_user) ==
               GST_PAD_PROBE_OK);
        gst_buffer_list_unref((GstBufferList *)info.data);
        /* source_meta_copy(NULL, NULL) (205) */
        assert(g_captured_copy_func != NULL);
        assert(g_captured_copy_func(NULL, NULL) == NULL);
        /* attach_source_meta when gst_buffer_add_nvds_meta returns NULL (242-243) */
        g_fail_add_nvds_meta = 1;
        GstBuffer *fb = gst_buffer_new_allocate(NULL, 16, NULL);
        info.type = GST_PAD_PROBE_TYPE_BUFFER;
        info.data = fb;
        assert(g_captured_probe_cb(g_captured_probe_pad, &info, g_captured_probe_user) ==
               GST_PAD_PROBE_OK);
        gst_buffer_unref((GstBuffer *)info.data);

        /* on_pad_added edge paths (407, 410, 418-419) & attach_src_pad already linked (371) */
        assert(g_captured_pad_added && g_captured_pad_added_user);
        g_captured_pad_added(NULL, NULL, g_captured_pad_added_user); /* 407 */
        GstPad *apad = gst_pad_new("asrc_0", GST_PAD_SRC);
        g_captured_pad_added(NULL, apad, g_captured_pad_added_user); /* 410 */
        gst_object_unref(apad);
        GstStaticPadTemplate at = GST_STATIC_PAD_TEMPLATE("src_a", GST_PAD_SRC, GST_PAD_ALWAYS,
                                                          GST_STATIC_CAPS("audio/x-raw"));
        GstPad *acpad = gst_pad_new_from_static_template(&at, "vpad_audio");
        g_captured_pad_added(NULL, acpad, g_captured_pad_added_user); /* 418-419 */
        gst_object_unref(acpad);
        GstStaticPadTemplate vt = GST_STATIC_PAD_TEMPLATE("src_v", GST_PAD_SRC, GST_PAD_ALWAYS,
                                                          GST_STATIC_CAPS("video/x-raw"));
        GstPad *vpad = gst_pad_new_from_static_template(&vt, "vpad_vid");
        g_captured_pad_added(NULL, vpad, g_captured_pad_added_user); /* src->linked -> 371 */
        gst_object_unref(vpad);

        /* Re-enter remove-source while src->removing == TRUE (601-603): hook custom-eos-event on
         * queue sink pad, then remove-source 20 (src->start_sent is already TRUE from BUFFER_LIST)
         */
        GstElement *q = gst_bin_get_by_name(GST_BIN(b3), "dyn-queue");
        assert(q != NULL);
        GstPad *qsink = gst_element_get_static_pad(q, "sink");
        gst_pad_set_active(qsink, TRUE);
        ReenterCtx rctx = {b3, 20, 0};
        gulong rpid = gst_pad_add_probe(qsink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                        reenter_remove_probe, &rctx, NULL);
        g_signal_emit_by_name(b3, "remove-source", 20);
        assert(rctx.fired == 1);
        gst_pad_remove_probe(qsink, rpid);

        /* attach_src_pad: qsink NULL (374), qsink already linked (376-377), gst_pad_link fail
         * (391-393) */
        g_fail_get_qsink = 1;
        g_signal_emit_by_name(b3, "add-source", "videotestsrc", 21); /* 374 */
        g_signal_emit_by_name(b3, "remove-source", 21);

        GstPad *dummy_src = gst_pad_new("dsrc", GST_PAD_SRC);
        assert(gst_pad_link(dummy_src, qsink) == GST_PAD_LINK_OK);
        g_signal_emit_by_name(b3, "add-source", "videotestsrc", 22); /* 376-377 */
        gst_pad_unlink(dummy_src, qsink);
        gst_object_unref(dummy_src);
        g_signal_emit_by_name(b3, "remove-source", 22);

        g_fail_pad_link = 1;
        g_signal_emit_by_name(b3, "add-source", "videotestsrc", 23); /* 391-393 */
        /* Leave source 23 in b3 when unreffing b3 so dispose loop runs (697, 704-706)! */
        gst_object_unref(qsink);
        gst_object_unref(q);
        gst_object_unref(b3);
    }

    /* gpu-id propagation onto active element that has a gpu-id property (648) via nvurisrcbin
     * plugin (loaded if present via GST_PLUGIN_PATH) */
    {
        GstElement *b4 = gst_element_factory_make("nvdynamicsrcbin", "dyn_g4");
        assert(b4 != NULL);
        if (gst_element_factory_find("nvurisrcbin")) {
            g_signal_emit_by_name(b4, "add-source", "rtsp://127.0.0.1/test", 30);
            g_object_set(b4, "gpu-id", 1u, NULL); /* hits 648 */
            g_signal_emit_by_name(b4, "remove-source", 30);
        }
        gst_object_unref(b4);
    }

    gst_object_unref(bin);
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_so_load();

    gst_init(&argc, &argv);
    test_init_and_register_faults();
    test_uri_child_probe_and_lifecycle_faults();

    printf("test_nvdynamicsrcbin_faults: ALL PASS\n");
    return 0;
}
