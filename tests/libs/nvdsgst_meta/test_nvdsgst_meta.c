/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Conformance tests for libnvdsgst_meta (packet A9). Contract: gstnvdsmeta.h. */
#include <gst/gst.h>
#include <string.h>
#include <stdio.h>
#include "gstnvdsmeta.h"

static int g_fail = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, (m));                                       \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_copy_calls = 0, g_free_calls = 0;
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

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

    gst_buffer_unref(buf);
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all nvdsgst_meta conformance tests passed\n");
    return 0;
}
