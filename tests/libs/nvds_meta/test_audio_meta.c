/* SPDX-License-Identifier: Apache-2.0 */
/* Audio deep-copy ownership, callback balance, and reset-on-reacquire contract. */
#include "nvds_audio_meta.h"
#include <assert.h>
#include <string.h>
static unsigned copies, releases;
static gpointer clone_payload(gpointer data, gpointer context)
{
    assert(context == &copies);
    NvDsUserMeta *m = data;
    ++copies;
    return g_strdup(m->user_meta_data);
}
static void release(gpointer data, gpointer context)
{
    assert(context == &copies);
    NvDsUserMeta *m = data;
    ++releases;
    g_free(m->user_meta_data);
}
int main(void)
{
    for (unsigned run = 0; run < 128; run++) {
        NvDsBatchMeta *b = nvds_create_audio_batch_meta(2);
        NvDsAudioFrameMeta *f = nvds_acquire_audio_frame_meta_from_pool(b);
        f->sample_rate = 48000;
        f->num_channels = 2;
        f->frame_num = 42;
        strcpy(f->class_label, "speech");
        nvds_add_audio_frame_meta_to_audio_batch(b, f);
        NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
        c->unique_component_id = 7;
        nvds_add_classifier_meta_to_audio_frame(f, c);
        NvDsLabelInfo *l = nvds_acquire_label_info_meta_from_pool(b);
        l->pResult_label = g_strdup("long audio label");
        nvds_add_label_info_meta_to_classifier(c, l);
        NvDsUserMeta *u = nvds_acquire_user_meta_from_pool(b);
        u->user_meta_data = g_strdup("audio-payload");
        u->base_meta.copy_func = clone_payload;
        u->base_meta.release_func = release;
        u->base_meta.uContext = &copies;
        nvds_add_user_meta_to_audio_frame(f, u);
        NvDsBatchMeta *d = nvds_audio_batch_meta_copy_func(b, NULL);
        assert(d && d->num_frames_in_batch == 1);
        NvDsAudioFrameMeta *df = d->frame_meta_list->data;
        assert(df != f && df->sample_rate == 48000 && df->num_channels == 2 &&
               !strcmp(df->class_label, "speech"));
        NvDsClassifierMeta *dc = df->classifier_meta_list->data;
        NvDsLabelInfo *dl = dc->label_info_list->data;
        NvDsUserMeta *du = df->frame_user_meta_list->data;
        assert(dc != c && dc->unique_component_id == 7 && dl != l &&
               dl->pResult_label != l->pResult_label &&
               !strcmp(dl->pResult_label, l->pResult_label));
        assert(du != u && du->user_meta_data != u->user_meta_data &&
               !strcmp(du->user_meta_data, "audio-payload"));
        nvds_destroy_audio_batch_meta(b);
        assert(!strcmp(du->user_meta_data, "audio-payload"));
        nvds_destroy_audio_batch_meta(d);
        b = nvds_create_audio_batch_meta(1);
        f = nvds_acquire_audio_frame_meta_from_pool(b);
        f->sample_rate = 44100;
        f->reserved[0] = 99;
        strcpy(f->class_label, "stale");
        nvds_add_audio_frame_meta_to_audio_batch(b, f);
        nvds_remove_audio_frame_meta_from_audio_batch(b, f);
        f = nvds_acquire_audio_frame_meta_from_pool(b);
        assert(f->base_meta.batch_meta == b && f->base_meta.meta_type == NVDS_AUDIO_FRAME_META &&
               f->sample_rate == 0 && f->reserved[0] == 0 && !f->class_label[0] &&
               !f->classifier_meta_list && !f->frame_user_meta_list);
        nvds_destroy_audio_batch_meta(b);
    }
    assert(copies == 128 && releases == 256);
    return 0;
}
