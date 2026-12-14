/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdsmetautils / gstnvdsseimeta:
 * plugin module registration, invalid property IDs, missing/empty custom libraries
 * with start-again & finalize cleanup, truncated/bad-version SEI deserialization,
 * gst_buffer_add_meta failure, non-copy sei_transform, NULL buffer guards, and
 * GstMeta API/info registration race & fatal error paths via ELF interposition.
 */
#define _GNU_SOURCE
#include "gstnvdsmeta.h"
#include "gstnvdsmetautils.h"
#include "gstnvdsseimeta.h"
#include "meta_serialize.h"
#include "nvdsmeta.h"

#include <dlfcn.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <signal.h>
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

/* ELF interposition controls for libgstnvdsseimeta.so */
static int g_fail_add_meta = 0;
static int g_race_api = 0;  /* 1=fail register then let 2nd g_type_from_name win, 2=fatal */
static int g_race_info = 0; /* 1=fail register then let 2nd gst_meta_get_info win, 2=fatal */
static int g_api_lookup_n = 0;
static int g_info_lookup_n = 0;

static void fatal_sig_exit(int sig)
{
    exit(128 + sig);
}

GstMeta *gst_buffer_add_meta(GstBuffer *buffer, const GstMetaInfo *info, gpointer params)
{
    typedef GstMeta *(*Fn)(GstBuffer *, const GstMetaInfo *, gpointer);
    static Fn real_fn = NULL;
    if (!real_fn)
        real_fn = (Fn)dlsym(RTLD_NEXT, "gst_buffer_add_meta");
    if (g_fail_add_meta) {
        g_fail_add_meta = 0;
        return NULL;
    }
    return real_fn(buffer, info, params);
}

GType g_type_from_name(const gchar *name)
{
    typedef GType (*Fn)(const gchar *);
    static Fn real_fn = NULL;
    if (!real_fn)
        real_fn = (Fn)dlsym(RTLD_NEXT, "g_type_from_name");
    if (g_race_api && name && strcmp(name, "GstVideoSEIMetaAPI") == 0) {
        g_api_lookup_n++;
        if (g_race_api == 1) {
            if (g_api_lookup_n == 1)
                return 0;
            /* 2nd lookup simulates peer thread having registered it. */
            typedef GType (*RegFn)(const gchar *, const gchar **);
            RegFn real_reg = (RegFn)dlsym(RTLD_NEXT, "gst_meta_api_type_register");
            static const gchar *tags[] = {NULL};
            GType t = real_fn(name);
            return t ? t : real_reg(name, tags);
        }
        return 0; /* g_race_api == 2 -> fatal */
    }
    return real_fn(name);
}

GType gst_meta_api_type_register(const gchar *api, const gchar **tags)
{
    typedef GType (*Fn)(const gchar *, const gchar **);
    static Fn real_fn = NULL;
    if (!real_fn)
        real_fn = (Fn)dlsym(RTLD_NEXT, "gst_meta_api_type_register");
    if (g_race_api && api && strcmp(api, "GstVideoSEIMetaAPI") == 0)
        return 0;
    return real_fn(api, tags);
}

const GstMetaInfo *gst_meta_get_info(const gchar *impl)
{
    typedef const GstMetaInfo *(*Fn)(const gchar *);
    static Fn real_fn = NULL;
    if (!real_fn)
        real_fn = (Fn)dlsym(RTLD_NEXT, "gst_meta_get_info");
    if (g_race_info && impl && strcmp(impl, "GstVideoSEIMeta") == 0) {
        g_info_lookup_n++;
        if (g_race_info == 1) {
            if (g_info_lookup_n == 1)
                return NULL;
            /* Return non-NULL info on 2nd lookup (race winner). */
            static GstMetaInfo dummy_info;
            return &dummy_info;
        }
        return NULL; /* g_race_info == 2 -> fatal */
    }
    return real_fn(impl);
}

const GstMetaInfo *gst_meta_register(GType api, const gchar *impl, gsize size,
                                     GstMetaInitFunction init_func, GstMetaFreeFunction free_func,
                                     GstMetaTransformFunction transform_func)
{
    typedef const GstMetaInfo *(*Fn)(GType, const gchar *, gsize, GstMetaInitFunction,
                                     GstMetaFreeFunction, GstMetaTransformFunction);
    static Fn real_fn = NULL;
    if (!real_fn)
        real_fn = (Fn)dlsym(RTLD_NEXT, "gst_meta_register");
    if (g_race_info && impl && strcmp(impl, "GstVideoSEIMeta") == 0)
        return NULL;
    return real_fn(api, impl, size, init_func, free_func, transform_func);
}

static void run_child_expect(void (*fn)(void), int expect_signal, const char *label)
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork");
    if (pid == 0) {
        if (expect_signal) {
            signal(SIGTRAP, fatal_sig_exit);
            signal(SIGABRT, fatal_sig_exit);
        }
        fn();
        exit(0);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st), label);
    if (expect_signal)
        CHECK(WEXITSTATUS(st) > 128, label);
    else
        CHECK(WEXITSTATUS(st) == 0, label);
}

static void child_plugin_register(void)
{
    void *dl = dlopen(PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
    if (!dl)
        exit(2);
    const void *(*get_desc)(void) =
        (const void *(*)(void))dlsym(dl, "gst_plugin_nvdsmetautils_get_desc");
    void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsmetautils_register");
    int rc = (get_desc && get_desc() && reg) ? 0 : 3;
    if (rc == 0)
        reg();
    dlclose(dl);
    exit(rc);
}

static void child_api_race_win(void)
{
    g_race_api = 1;
    if (gst_video_sei_meta_api_get_type() == 0)
        exit(4);
}

static void child_api_fatal(void)
{
    g_race_api = 2;
    (void)gst_video_sei_meta_api_get_type();
}

static void child_info_race_win(void)
{
    g_race_info = 1;
    if (gst_video_sei_meta_get_info() == NULL)
        exit(5);
}

static void child_info_fatal(void)
{
    g_race_info = 2;
    (void)gst_video_sei_meta_get_info();
}

static void test_sei_and_serialize_faults(void)
{
    /* NULL buffer guards (gstnvdsseimeta.c 102, 109; meta_serialize.c 84). */
    CHECK(gst_buffer_add_video_sei_meta(NULL) == NULL, "add_video_sei_meta(NULL)");
    CHECK(gst_buffer_get_video_sei_meta(NULL) == NULL, "get_video_sei_meta(NULL)");
    nvds_meta_serialize_builtin(NULL);

    /* sei_transform non-copy (61) and add_video_sei_meta fail (64). */
    GstBuffer *src = gst_buffer_new_allocate(NULL, 16, NULL);
    GstBuffer *dst = gst_buffer_new_allocate(NULL, 16, NULL);
    GstVideoSEIMeta *m = gst_buffer_add_video_sei_meta(src);
    CHECK(m != NULL, "attach SEI meta");
    const GstMetaInfo *info = gst_video_sei_meta_get_info();
    CHECK(info->transform_func(dst, (GstMeta *)m, src, g_quark_from_static_string("other"), NULL),
          "sei_transform non-copy returns TRUE (61)");
    g_fail_add_meta = 1;
    CHECK(
        !info->transform_func(dst, (GstMeta *)m, src, g_quark_from_static_string("gst-copy"), NULL),
        "sei_transform add_meta fail returns FALSE (64)");
    gst_buffer_unref(dst);
    gst_buffer_unref(src);

    /* meta_serialize.c: gst_buffer_add_video_sei_meta fail (125-126). */
    GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    nvds_add_frame_meta_to_batch(bm, fm);
    gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func, nvds_batch_meta_release_func);
    g_fail_add_meta = 1;
    nvds_meta_serialize_builtin(b);
    CHECK(gst_buffer_get_video_sei_meta(b) == NULL, "serialize add_meta fail frees byte array");
    gst_buffer_unref(b);

    /* meta_serialize.c deserialize error branches:
     * 1) Wrong version (154)
     * 2) Truncated in take_u32 (48)
     * 3) Truncated in take_u64 (59)
     * 4) Truncated in take_f32 (70) */
    const guint8 bad_magic[12] = {'B', 'A', 'D', '!', 1, 0, 0, 0, 0, 0, 0, 0};
    const guint8 bad_ver[12] = {'N', 'D', 'S', 'M', 2, 0, 0, 0, 0, 0, 0, 0};
    const guint8 empty_ok[12] = {'N', 'D', 'S', 'M', 1, 0, 0, 0, 0, 0, 0, 0};
    const guint8 trunc_u32[14] = {'N', 'D', 'S', 'M', 1, 0, 0, 0, 1, 0, 0, 0, 0, 0};
    const guint8 trunc_u64[24] = {'N', 'D', 'S', 'M', 1, 0, 0, 0, 1, 0, 0, 0,
                                  0,   0,   0,   0,   1, 0, 0, 0, 0, 0, 0, 0};
    guint8 trunc_f32[42];
    memset(trunc_f32, 0, sizeof trunc_f32);
    memcpy(trunc_f32, "NDSM", 4);
    trunc_f32[4] = 1;  /* version=1 */
    trunc_f32[8] = 1;  /* n_frames=1 */
    trunc_f32[28] = 1; /* n_obj=1 (frame header is 20 bytes: 4+4+8+4 -> offsets 12..31) */
    /* After offset 32: uid(4) + cid(4) = 8 bytes -> offset 40, leaving 2 bytes for f32 conf! */

    const struct {
        const guint8 *data;
        gsize len;
    } cases[5] = {
        {bad_magic, sizeof bad_magic}, {bad_ver, sizeof bad_ver},     {trunc_u32, sizeof trunc_u32},
        {trunc_u64, sizeof trunc_u64}, {trunc_f32, sizeof trunc_f32},
    };
    for (int i = 0; i < 5; i++) {
        GstBuffer *tb = gst_buffer_new_allocate(NULL, 16, NULL);
        GstVideoSEIMeta *tm = gst_buffer_add_video_sei_meta(tb);
        tm->sei_metadata_size = (guint)cases[i].len;
        tm->sei_metadata_ptr = g_memdup2(cases[i].data, cases[i].len);
        nvds_meta_deserialize_builtin(tb);
        gst_buffer_unref(tb);
    }

    /* Deserialize onto buffer with existing NvDsMeta removes old meta (158). */
    {
        GstBuffer *tb = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *old_bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *old_fm = nvds_acquire_frame_meta_from_pool(old_bm);
        nvds_add_frame_meta_to_batch(old_bm, old_fm);
        gst_buffer_add_nvds_meta(tb, old_bm, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
        GstVideoSEIMeta *tm = gst_buffer_add_video_sei_meta(tb);
        tm->sei_metadata_size = sizeof empty_ok;
        tm->sei_metadata_ptr = g_memdup2(empty_ok, sizeof empty_ok);
        nvds_meta_deserialize_builtin(tb);
        NvDsBatchMeta *new_bm = gst_buffer_get_nvds_batch_meta(tb);
        CHECK(new_bm != NULL && new_bm->num_frames_in_batch == 0,
              "replaced existing NvDsMeta (158)");
        gst_buffer_unref(tb);
    }
}

static void test_element_faults(const char *factory, const char *prop_name)
{
    GstElement *el = gst_element_factory_make(factory, NULL);
    CHECK(el != NULL, factory);

    /* Invalid property ID on set_property / get_property (69-71, 83-85). */
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GParamSpec *ps = g_param_spec_string("bogus", "bogus", "bogus", NULL, G_PARAM_READWRITE);
    GValue gv = G_VALUE_INIT;
    g_value_init(&gv, G_TYPE_STRING);
    g_value_set_string(&gv, "x");
    oc->set_property(G_OBJECT(el), 9999, &gv, ps);
    oc->get_property(G_OBJECT(el), 9999, &gv, ps);
    g_value_unset(&gv);
    g_param_spec_unref(ps);

    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    /* Nonexistent library -> dlopen fails (102-103). */
    g_object_set(el, prop_name, "/nonexistent/lib_missing_metautils.so", NULL);
    CHECK(!btc->start(GST_BASE_TRANSFORM(el)), "start fails for missing lib");

    /* EMPTY_SERLIB -> dlopen succeeds, dlsym fails leaving lib_handle set (107-108).
     * Calling start() again closes the stale lib_handle (94-95) and opens again;
     * unreffing without stop() closes lib_handle in finalize() (139)! */
    g_object_set(el, prop_name, EMPTY_SERLIB, NULL);
    CHECK(!btc->start(GST_BASE_TRANSFORM(el)), "start fails for missing symbol (107-108)");
    CHECK(!btc->start(GST_BASE_TRANSFORM(el)), "second start closes previous handle (94-95)");

    gst_object_unref(el); /* finalize closes lib_handle (139) */
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    /* Fork plugin & GstMeta registration race/fatal children BEFORE parent touches GstVideoSEIMeta
     * or registers metautils! */
    run_child_expect(child_plugin_register, 0, "plugin .so register");
    run_child_expect(child_api_race_win, 0, "sei api race winner (23)");
    run_child_expect(child_api_fatal, 1, "sei api fatal g_error (27)");
    run_child_expect(child_info_race_win, 0, "sei info race winner (91)");
    run_child_expect(child_info_fatal, 1, "sei info fatal g_error (93)");

    CHECK(gst_nvdsmetautils_register(NULL), "register nvdsmetautils");
    test_sei_and_serialize_faults();
    test_element_faults("nvdsmetainsert", "serialize-lib");
    test_element_faults("nvdsmetaextract", "deserialize-lib");

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdsmetautils faults ok\n");
    return 0;
}
