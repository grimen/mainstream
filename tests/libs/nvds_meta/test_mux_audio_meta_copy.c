/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Audio mux batch-meta copy: every classifier label and user payload of the
 * source is present exactly once in the copy and is owned by the copy.
 * Derived from mux_audio_meta.h ("copies fields, classifier and user meta
 * lists") and the nvdsmeta.h deep-copy contract. Run under LeakSanitizer to
 * see records or strings that a copy acquired and then dropped. */
#include <stdio.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "mux_audio_meta.h"

static int g_fail = 0;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_copies, g_releases;
static gpointer clone_payload(gpointer data, gpointer context)
{
    NvDsUserMeta *m = data;
    (void)context;
    g_copies++;
    return g_strdup(m->user_meta_data);
}
static void release_payload(gpointer data, gpointer context)
{
    NvDsUserMeta *m = data;
    (void)context;
    g_releases++;
    g_free(m->user_meta_data);
    m->user_meta_data = NULL;
}

#define N_LABELS 3
static const gchar *const k_labels[N_LABELS] = {"speech", "music",
                                                "a label that does not fit a short buffer"};

static NvDsBatchMeta *build_batch(void)
{
    NvDsBatchMeta *b = gst_nv_mux_audio_batch_meta_new(2);
    NvDsAudioFrameMeta *f = gst_nv_mux_audio_frame_meta_acquire(b);
    f->sample_rate = 48000;
    f->num_channels = 2;
    f->frame_num = 42;
    gst_nv_mux_audio_frame_meta_add(b, f);
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    c->unique_component_id = 7;
    for (guint i = 0; i < N_LABELS; i++) {
        NvDsLabelInfo *l = nvds_acquire_label_info_meta_from_pool(b);
        l->label_id = i;
        g_strlcpy(l->result_label, k_labels[i], MAX_LABEL_SIZE);
        l->pResult_label = g_strdup(k_labels[i]);
        nvds_add_label_info_meta_to_classifier(c, l);
    }
    f->classifier_meta_list = g_list_append(f->classifier_meta_list, c);
    NvDsUserMeta *u = nvds_acquire_user_meta_from_pool(b);
    u->user_meta_data = g_strdup("audio-payload");
    u->base_meta.copy_func = clone_payload;
    u->base_meta.release_func = release_payload;
    f->frame_user_meta_list = g_list_append(f->frame_user_meta_list, u);
    return b;
}

static void check_copy(NvDsBatchMeta *src, NvDsBatchMeta *dst, gboolean src_alive)
{
    CHECK(dst && dst != src && dst->num_frames_in_batch == 1, "one frame copied");
    NvDsAudioFrameMeta *df = dst->frame_meta_list->data;
    CHECK(df->sample_rate == 48000 && df->num_channels == 2 && df->frame_num == 42,
          "frame fields copied");
    CHECK(df->base_meta.batch_meta == dst, "copied frame belongs to the copy");
    CHECK(g_list_length(df->classifier_meta_list) == 1, "classifier copied exactly once");
    CHECK(dst->classifier_meta_pool->num_full_elements == 1,
          "no classifier record acquired beyond the copied list");
    NvDsClassifierMeta *dc = df->classifier_meta_list->data;
    CHECK(dc->unique_component_id == 7 && dc->num_labels == N_LABELS, "classifier fields copied");
    CHECK(g_list_length(dc->label_info_list) == N_LABELS, "each label copied exactly once");
    /* A label record that was acquired and then dropped from the list would
     * still be counted as in use by the pool of the copy. */
    CHECK(dst->label_info_meta_pool->num_full_elements == N_LABELS,
          "no label record acquired beyond the copied list");
    guint i = 0;
    for (GList *l = dc->label_info_list; l && i < N_LABELS; l = l->next, i++) {
        NvDsLabelInfo *dl = l->data;
        CHECK(dl->label_id == i && !strcmp(dl->result_label, k_labels[i]), "label order kept");
        CHECK(dl->pResult_label && !strcmp(dl->pResult_label, k_labels[i]), "label string copied");
        if (src_alive) {
            NvDsAudioFrameMeta *sf = src->frame_meta_list->data;
            NvDsClassifierMeta *sc = sf->classifier_meta_list->data;
            NvDsLabelInfo *sl = g_list_nth_data(sc->label_info_list, i);
            CHECK(dl != sl && dl->pResult_label != sl->pResult_label,
                  "label and its string independently owned");
        }
    }
    CHECK(g_list_length(df->frame_user_meta_list) == 1, "user meta copied exactly once");
    CHECK(dst->user_meta_pool->num_full_elements == 1,
          "no user record acquired beyond the copied list");
    NvDsUserMeta *du = df->frame_user_meta_list->data;
    CHECK(du->user_meta_data && !strcmp(du->user_meta_data, "audio-payload"),
          "user payload copied");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);

    /* direct copy function */
    NvDsBatchMeta *src = build_batch();
    NvDsBatchMeta *dst = gst_nv_mux_audio_batch_meta_copy(src, NULL);
    CHECK(g_copies == 1, "user copy callback ran exactly once");
    check_copy(src, dst, TRUE);
    gst_nv_mux_audio_batch_meta_release(src, NULL);
    CHECK(g_releases == 1, "source payload released once");
    check_copy(NULL, dst, FALSE); /* the copy outlives its source */
    gst_nv_mux_audio_batch_meta_release(dst, NULL);
    CHECK(g_releases == 2, "copied payload released once");

    /* the same path as a downstream buffer copy takes it */
    g_copies = g_releases = 0;
    src = build_batch();
    GstBuffer *buf = gst_buffer_new();
    CHECK(gst_nv_mux_audio_batch_meta_attach(buf, src), "attach to buffer");
    GstBuffer *copy = gst_buffer_copy(buf);
    CHECK(g_copies == 1, "buffer copy ran the user copy callback once");
    gst_buffer_unref(buf);
    CHECK(g_releases == 1, "source buffer released its payload once");
    NvDsBatchMeta *cb = gst_buffer_get_nvds_batch_meta(copy);
    CHECK(cb != NULL, "copied buffer carries a batch meta");
    if (cb)
        check_copy(NULL, cb, FALSE);
    gst_buffer_unref(copy);
    CHECK(g_releases == 2, "copied buffer released its payload once");

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("audio mux batch-meta copy tests passed\n");
    return 0;
}
