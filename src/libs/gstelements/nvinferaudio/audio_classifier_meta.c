/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "audio_classifier_meta.h"
#include <math.h>
void audio_classifier_attach(NvDsBatchMeta *batch, NvDsAudioFrameMeta *frame, guint unique_id,
                             gfloat threshold, gchar *const *labels, guint n_labels,
                             const gfloat *scores, gsize n)
{
    if (!batch || !frame || !scores || !n)
        return;
    frame->bInferDone = TRUE;
    gsize best = G_MAXSIZE;
    for (gsize i = 0; i < n; ++i)
        if (isfinite(scores[i]) && (best == G_MAXSIZE || scores[i] > scores[best]))
            best = i;
    if (best == G_MAXSIZE || scores[best] <= threshold)
        return;
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(batch);
    NvDsLabelInfo *l = nvds_acquire_label_info_meta_from_pool(batch);
    if (!c || !l) {
        /* Give back whichever one the pool did hand out. */
        if (c)
            g_list_free(
                nvds_clear_meta_list(batch, g_list_prepend(NULL, c), batch->classifier_meta_pool));
        if (l)
            g_list_free(
                nvds_clear_meta_list(batch, g_list_prepend(NULL, l), batch->label_info_meta_pool));
        return;
    }
    c->unique_component_id = unique_id;
    l->result_class_id = (guint)best;
    l->num_classes = (guint)MIN(n, G_MAXUINT);
    l->result_prob = scores[best];
    const gchar *name = best < n_labels ? labels[best] : NULL;
    g_strlcpy(l->result_label, name ? name : "unknown", sizeof l->result_label);
    nvds_add_label_info_meta_to_classifier(c, l);
    frame->classifier_meta_list = g_list_append(frame->classifier_meta_list, c);
    frame->bInferDone = TRUE;
    frame->class_id = (gint)best;
    frame->confidence = scores[best];
    g_strlcpy(frame->class_label, l->result_label, sizeof frame->class_label);
}
