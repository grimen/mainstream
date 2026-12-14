/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Conformance tests for libnvdsgst_meta (packet A9). Contract: gstnvdsmeta.h. */
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/video/gstvideometa.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#include "gstnvdsmeta.h"

static void on_fatal_sig(int sig)
{
    exit(128 + sig);
}

static int g_fail_add_meta = 0;
static int g_api_reg_mode = 0;  /* 1=register then return 0 (race), 2=return 0 (fatal) */
static int g_meta_reg_mode = 0; /* 1=register then return 0 (race), 2=return 0 (fatal) */

GstMeta *__real_gst_buffer_add_meta(GstBuffer *buf, const GstMetaInfo *info, gpointer params);
GstMeta *__wrap_gst_buffer_add_meta(GstBuffer *buf, const GstMetaInfo *info, gpointer params)
{
    if (g_fail_add_meta) {
        g_fail_add_meta = 0;
        return NULL;
    }
    return __real_gst_buffer_add_meta(buf, info, params);
}

GType __real_gst_meta_api_type_register(const gchar *api, const gchar **tags);
GType __wrap_gst_meta_api_type_register(const gchar *api, const gchar **tags)
{
    if (g_api_reg_mode == 1 && api && strcmp(api, "NvDsMetaApi") == 0) {
        (void)__real_gst_meta_api_type_register(api, tags);
        return 0;
    }
    if (g_api_reg_mode == 2 && api && strcmp(api, "NvDsMetaApi") == 0)
        return 0;
    return __real_gst_meta_api_type_register(api, tags);
}

const GstMetaInfo *__real_gst_meta_register(GType api, const gchar *impl, gsize size,
                                            GstMetaInitFunction init_func,
                                            GstMetaFreeFunction free_func,
                                            GstMetaTransformFunction transform_func);
const GstMetaInfo *__wrap_gst_meta_register(GType api, const gchar *impl, gsize size,
                                            GstMetaInitFunction init_func,
                                            GstMetaFreeFunction free_func,
                                            GstMetaTransformFunction transform_func)
{
    if (g_meta_reg_mode == 1 && impl && strcmp(impl, "NvDsMeta") == 0) {
        (void)__real_gst_meta_register(api, impl, size, init_func, free_func, transform_func);
        return NULL;
    }
    if (g_meta_reg_mode == 2 && impl && strcmp(impl, "NvDsMeta") == 0)
        return NULL;
    return __real_gst_meta_register(api, impl, size, init_func, free_func, transform_func);
}

typedef struct {
    GstMeta meta;
} PlainNoTransformMeta;

static GType plain_no_xf_api_type(void)
{
    static GType t = 0;
    if (!t) {
        const gchar *tags[] = {NULL};
        t = __real_gst_meta_api_type_register("TestNoTransformApi", tags);
    }
    return t;
}

static const GstMetaInfo *plain_no_xf_info(void)
{
    static const GstMetaInfo *info = NULL;
    if (!info)
        info = __real_gst_meta_register(plain_no_xf_api_type(), "TestNoTransformMeta",
                                        sizeof(PlainNoTransformMeta), NULL, NULL, NULL);
    return info;
}

static int run_reg_child(int api_mode, int meta_mode)
{
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTRAP, on_fatal_sig);
        signal(SIGABRT, on_fatal_sig);
        g_api_reg_mode = api_mode;
        g_meta_reg_mode = meta_mode;
        const GstMetaInfo *info = nvds_meta_get_info();
        exit(info != NULL ? 0 : 1);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) != pid)
        return -1;
    if (WIFEXITED(st))
        return WEXITSTATUS(st);
    return 128 + WTERMSIG(st);
}

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, (m));                                       \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_copy_calls = 0, g_free_calls = 0;
static int g_xf_calls = 0, g_xf_rel_calls = 0;
static gpointer c_copy(gpointer d, gpointer u)
{
    (void)u;
    g_copy_calls++;
    return g_strdup((gchar *)d);
}
static void c_free(gpointer d, gpointer u)
{
    (void)u;
    g_free_calls++;
    g_free(d);
}
/* Apache gst_to_nvds pair: data is NvDsUserMeta * */
static gpointer xf_copy(gpointer d, gpointer u)
{
    NvDsUserMeta *um = (NvDsUserMeta *)d;
    (void)u;
    g_xf_calls++;
    if (!um || !um->user_meta_data)
        return NULL;
    return g_strdup((gchar *)um->user_meta_data);
}
static void xf_rel(gpointer d, gpointer u)
{
    NvDsUserMeta *um = (NvDsUserMeta *)d;
    (void)u;
    g_xf_rel_calls++;
    if (!um)
        return;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    /* Fork before parent registers NvDsMetaApi/NvDsMeta so child exercises race & fatal paths. */
    CHECK(run_reg_child(1, 1) == 0, "concurrent registration race recovers via lookup");
    CHECK(run_reg_child(2, 0) >= 128, "API registration failure aborts via g_error");
    CHECK(run_reg_child(0, 2) >= 128, "meta registration failure aborts via g_error");

    /* T1 registration */
    CHECK(nvds_meta_get_info() != NULL, "GstMetaInfo registered");
    CHECK(NVDS_META_API_TYPE != 0, "api type valid");

    /* T2 attach/get roundtrip with a real batch */
    NvDsBatchMeta *b = nvds_create_batch_meta(2);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    nvds_add_frame_meta_to_batch(b, f);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 16, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, b, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach");
    CHECK(m->meta_type == NVDS_BATCH_GST_META, "default type = batch");
    CHECK(gst_buffer_get_nvds_meta(buf) == m, "get_nvds_meta roundtrip");
    CHECK(gst_buffer_get_nvds_batch_meta(buf) == b, "batch extract roundtrip");

    /* T2b gstnvdsmeta.h: "Multiple groups of metadata may be attached by
     * different elements. gst_buffer_get_nvds_meta() gets the last added
     * NvDsMeta." */
    {
        GstBuffer *two = gst_buffer_new();
        NvDsMeta *first =
            gst_buffer_add_nvds_meta(two, (gpointer)g_strdup("first"), NULL, c_copy, c_free);
        NvDsMeta *last =
            gst_buffer_add_nvds_meta(two, (gpointer)g_strdup("last"), NULL, c_copy, c_free);
        CHECK(first && last && first != last, "attach two NvDsMeta groups");
        CHECK(gst_buffer_get_nvds_meta(two) == last, "get_nvds_meta returns the last added");
        NvDsMeta *third =
            gst_buffer_add_nvds_meta(two, (gpointer)g_strdup("third"), NULL, c_copy, c_free);
        CHECK(gst_buffer_get_nvds_meta(two) == third, "a later attach becomes the last added");
        gst_buffer_unref(two);
    }

    /* T3 buffer copy invokes transform -> copied batch via copy_func chain */
    GstBuffer *buf2 = gst_buffer_copy_region(buf, GST_BUFFER_COPY_ALL, 0, 16);
    NvDsBatchMeta *b2 = gst_buffer_get_nvds_batch_meta(buf2);
    CHECK(b2 != NULL && b2 != b, "transform created a copied batch on copy");
    CHECK(b2->num_frames_in_batch == 1, "copied batch graph intact");
    gst_buffer_unref(buf2); /* frees copied batch via release_func chain */

    /* T4 free func on unref */
    GstBuffer *u = gst_buffer_new();
    gst_buffer_add_nvds_meta(u, (gpointer)g_strdup("x"), NULL, c_copy, c_free);
    g_free_calls = 0;
    gst_buffer_unref(u); /* finalize -> freefunc */
    CHECK(g_free_calls == 1, "release_func on buffer finalize");

    /* T5 upstream decoder/user metas -> frame user metas */
    NvDsBatchMeta *b3 = nvds_create_batch_meta(1);
    NvDsFrameMeta *f3 = nvds_acquire_frame_meta_from_pool(b3);
    nvds_add_frame_meta_to_batch(b3, f3);
    GstBuffer *ub = gst_buffer_new();
    NvDsMeta *dm =
        gst_buffer_add_nvds_meta(ub, (gpointer)g_strdup("decoder-meta"), NULL, c_copy, c_free);
    dm->meta_type = NVDS_DECODER_GST_META;
    nvds_copy_gst_meta_to_frame_meta(ub, b3, f3);
    CHECK(f3->frame_user_meta_list != NULL, "decoder meta attached as frame user meta");
    NvDsUserMeta *um = (NvDsUserMeta *)f3->frame_user_meta_list->data;
    CHECK(um->base_meta.meta_type == (NvDsMetaType)NVDS_DECODER_GST_META, "user meta typed");
    CHECK(g_strcmp0((gchar *)um->user_meta_data, "decoder-meta") == 0, "payload carried");
    nvds_destroy_batch_meta(b3);
    gst_buffer_unref(ub);

    /* T6 both callback pairs: buffer unref uses freefunc, not gst_to_nvds */
    g_free_calls = 0;
    g_xf_rel_calls = 0;
    GstBuffer *both = gst_buffer_new();
    NvDsMeta *bm = gst_buffer_add_nvds_meta(both, (gpointer)g_strdup("both"), NULL, c_copy, c_free);
    bm->gst_to_nvds_meta_transform_func = xf_copy;
    bm->gst_to_nvds_meta_release_func = xf_rel;
    gst_buffer_unref(both);
    CHECK(g_free_calls == 1, "GstMeta free uses freefunc");
    CHECK(g_xf_rel_calls == 0, "gst_to_nvds release not used on buffer finalize");

    /* T7 copy_region uses copyfunc; dest without copyfunc does not double-free */
    g_copy_calls = 0;
    g_free_calls = 0;
    GstBuffer *srcp = gst_buffer_new_allocate(NULL, 8, NULL);
    gst_buffer_add_nvds_meta(srcp, (gpointer)g_strdup("cpy"), NULL, c_copy, c_free);
    GstBuffer *dstp = gst_buffer_copy_region(srcp, GST_BUFFER_COPY_META, 0, 8);
    CHECK(g_copy_calls == 1, "copy_region invoked copyfunc");
    gst_buffer_unref(srcp);
    gst_buffer_unref(dstp);
    CHECK(g_free_calls == 2, "src and dest each free their payload");

    g_free_calls = 0;
    GstBuffer *share = gst_buffer_new_allocate(NULL, 8, NULL);
    gchar *shared = g_strdup("share");
    gst_buffer_add_nvds_meta(share, shared, NULL, NULL, c_free);
    GstBuffer *share2 = gst_buffer_copy_region(share, GST_BUFFER_COPY_META, 0, 8);
    gst_buffer_unref(share);
    CHECK(g_free_calls == 1, "src free; dest did not inherit freefunc");
    gst_buffer_unref(share2); /* dest shared pointer, no free */

    /* T8 gst_to_nvds transform path (dewarper / sample-app convention) */
    g_xf_calls = 0;
    g_xf_rel_calls = 0;
    NvDsBatchMeta *b4 = nvds_create_batch_meta(1);
    NvDsFrameMeta *f4 = nvds_acquire_frame_meta_from_pool(b4);
    nvds_add_frame_meta_to_batch(b4, f4);
    GstBuffer *dew = gst_buffer_new();
    NvDsMeta *dw =
        gst_buffer_add_nvds_meta(dew, (gpointer)g_strdup("dewarped"), NULL, c_copy, c_free);
    dw->meta_type = NVDS_DEWARPER_GST_META;
    dw->gst_to_nvds_meta_transform_func = xf_copy;
    dw->gst_to_nvds_meta_release_func = xf_rel;
    nvds_copy_gst_meta_to_frame_meta(dew, b4, f4);
    CHECK(g_xf_calls == 1, "gst_to_nvds transform used");
    NvDsUserMeta *umd = (NvDsUserMeta *)f4->frame_user_meta_list->data;
    CHECK(umd->base_meta.meta_type == (NvDsMetaType)NVDS_DEWARPER_GST_META, "dewarper type kept");
    CHECK(g_strcmp0((gchar *)umd->user_meta_data, "dewarped") == 0, "transformed payload");
    nvds_destroy_batch_meta(b4);
    CHECK(g_xf_rel_calls == 1, "gst_to_nvds release on user-meta retire");
    gst_buffer_unref(dew);

    /* T9 plain GstVideoMeta wrapped for demux */
    NvDsBatchMeta *b5 = nvds_create_batch_meta(1);
    NvDsFrameMeta *f5 = nvds_acquire_frame_meta_from_pool(b5);
    nvds_add_frame_meta_to_batch(b5, f5);
    GstBuffer *vid = gst_buffer_new_allocate(NULL, 64, NULL);
    gst_buffer_add_video_meta(vid, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 8, 8);
    nvds_copy_gst_meta_to_frame_meta(vid, b5, f5);
    CHECK(f5->frame_user_meta_list != NULL, "plain GstMeta became frame user meta");
    NvDsUserMeta *umv = (NvDsUserMeta *)f5->frame_user_meta_list->data;
    CHECK(umv->base_meta.meta_type == (NvDsMetaType)NVDS_BUFFER_GST_AS_FRAME_USER_META,
          "wrapper type demux expects");
    CHECK(GST_IS_BUFFER(umv->user_meta_data), "payload is a GstBuffer");
    GstBuffer *wrap = (GstBuffer *)umv->user_meta_data;
    CHECK(gst_buffer_get_video_meta(wrap) != NULL, "video meta copied onto wrapper");
    /* copy_wrapped_gst_buffer NULL guard (172) and valid copy path (173). */
    CHECK(umv->base_meta.copy_func(NULL, NULL) == NULL, "copy_wrapped_gst_buffer(NULL) -> NULL");
    GstBuffer *wrap_copy = (GstBuffer *)umv->base_meta.copy_func(umv, NULL);
    CHECK(wrap_copy == wrap, "copy_wrapped_gst_buffer refs wrapper GstBuffer");
    if (wrap_copy)
        gst_buffer_unref(wrap_copy);
    /* nvds_copy_gst_meta_to_audio_frame_meta (257-263). */
    NvDsAudioFrameMeta af;
    memset(&af, 0, sizeof af);
    nvds_copy_gst_meta_to_audio_frame_meta(vid, b5, &af);
    CHECK(af.frame_user_meta_list != NULL, "audio frame user meta received wrapped GstMeta");
    nvds_clear_batch_user_meta_list(b5, af.frame_user_meta_list);
    nvds_destroy_batch_meta(b5);
    gst_buffer_unref(vid);

    /* Non-copy transform quark (line 70), add_meta failure in direct add (118) & transform (82),
     * shared NvDsMeta without copyfunc/transform_func (220-221), and plain GstMeta without
     * transform_func (231). */
    {
        GstBuffer *bsrc = gst_buffer_new_allocate(NULL, 16, NULL);
        GstBuffer *bdst = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsMeta *m0 = gst_buffer_add_nvds_meta(bsrc, (gpointer)0x1234, NULL, NULL, NULL);
        CHECK(m0 != NULL, "attach shared NvDsMeta without copy/transform");
        m0->meta_type = (NvDsMetaType)NVDS_GST_CUSTOM_META;
        CHECK(nvds_meta_get_info()->transform_func(
                  bdst, (GstMeta *)m0, bsrc, g_quark_from_static_string("gst-scale"), NULL) == TRUE,
              "non-copy transform returns TRUE");
        g_fail_add_meta = 1;
        CHECK(gst_buffer_add_nvds_meta(bdst, (gpointer)0x1, NULL, NULL, NULL) == NULL,
              "gst_buffer_add_nvds_meta returns NULL when gst_buffer_add_meta fails");
        g_fail_add_meta = 1;
        GstMetaTransformCopy cp = {FALSE, 0, (gsize)-1};
        CHECK(nvds_meta_get_info()->transform_func(
                  bdst, (GstMeta *)m0, bsrc, g_quark_from_static_string("gst-copy"), &cp) == FALSE,
              "transform returns FALSE when gst_buffer_add_nvds_meta fails");

        /* Attach a plain GstMeta with NULL transform_func alongside shared NvDsMeta. */
        __real_gst_buffer_add_meta(bsrc, plain_no_xf_info(), NULL);
        NvDsBatchMeta *b6 = nvds_create_batch_meta(1);
        NvDsFrameMeta *f6 = nvds_acquire_frame_meta_from_pool(b6);
        nvds_add_frame_meta_to_batch(b6, f6);
        nvds_copy_gst_meta_to_frame_meta(bsrc, b6, f6);
        CHECK(f6->frame_user_meta_list != NULL, "shared NvDsMeta copied and no-transform skipped");
        nvds_destroy_batch_meta(b6);
        gst_buffer_unref(bsrc);
        gst_buffer_unref(bdst);
    }

    gst_buffer_unref(buf);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all nvdsgst_meta conformance tests passed\n");
    return 0;
}
