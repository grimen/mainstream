/* SPDX-License-Identifier: Apache-2.0 */
/* Public behavior guards for #1013; timing thresholds live in the paired gate. */
#include "nvdsmeta.h"
#include "nvds_audio_meta.h"
#include "gst-nvquery.h"
#include "gst-nvevent.h"
#include "nvbufsurftransform.h"
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

static void metadata(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(4);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    nvds_add_frame_meta_to_batch(b, f);
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
    d->num_rects = 1;
    d->rect_params[0].left = 123;
    d->misc_osd_data[0] = 77;
    for (unsigned i = 0; i < MAX_ELEMENTS_IN_DISPLAY_META; ++i)
        d->text_params[i].display_text = g_strdup("owned display text");
    nvds_add_display_meta_to_frame(f, d);
    nvds_remove_display_meta_from_frame(f, d);
    d = nvds_acquire_display_meta_from_pool(b);
    assert(!d->num_rects && !d->rect_params[0].left && !d->misc_osd_data[0]);
    for (unsigned i = 0; i < MAX_ELEMENTS_IN_DISPLAY_META; ++i)
        assert(!d->text_params[i].display_text);
    nvds_add_display_meta_to_frame(f, d);
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(b);
    NvDsObjectMeta *child = nvds_acquire_obj_meta_from_pool(b);
    parent->object_id = 42;
    child->object_id = 43;
    nvds_add_obj_meta_to_frame(f, parent, NULL);
    nvds_add_obj_meta_to_frame(f, child, parent);
    NvDsBatchMeta *dest = nvds_create_batch_meta(4);
    nvds_copy_frame_meta_list(b->frame_meta_list, dest);
    NvDsFrameMeta *df = dest->frame_meta_list->data;
    NvDsObjectMeta *dp = df->obj_meta_list->data, *dc = df->obj_meta_list->next->data;
    assert(dp != parent && dc != child && dc->parent == dp && dp->object_id == 42);
    assert(df->display_meta_list->data != d);
    nvds_destroy_batch_meta(b);
    assert(dc->parent == dp && dp->object_id == 42);
    nvds_destroy_batch_meta(dest);
}
static void display_copy_ownership(void)
{
    NvDsBatchMeta *src = nvds_create_batch_meta(1), *dst = nvds_create_batch_meta(1);
    NvDsFrameMeta *sf = nvds_acquire_frame_meta_from_pool(src);
    NvDsFrameMeta *df = nvds_acquire_frame_meta_from_pool(dst);
    nvds_add_frame_meta_to_batch(src, sf);
    nvds_add_frame_meta_to_batch(dst, df);
    NvDsDisplayMeta *a = nvds_acquire_display_meta_from_pool(src);
    NvDsDisplayMeta *b = nvds_acquire_display_meta_from_pool(dst);
    a->num_labels = 1;
    a->text_params[0].display_text = g_strdup("copied display");
    nvds_add_display_meta_to_frame(sf, a);
    nvds_add_display_meta_to_frame(df, b);
    nvds_copy_display_meta(a, b);
    nvds_destroy_batch_meta(src);
    assert(!strcmp(b->text_params[0].display_text, "copied display"));
    nvds_remove_display_meta_from_frame(df, b);
    assert(dst->display_meta_pool->num_full_elements == 0);
    NvDsDisplayMeta *records[20];
    for (unsigned i = 0; i < 20; ++i) {
        records[i] = nvds_acquire_display_meta_from_pool(dst);
        assert(!records[i]->num_labels && !records[i]->text_params[0].display_text);
        nvds_add_display_meta_to_frame(df, records[i]);
    }
    for (unsigned i = 0; i < 20; ++i)
        nvds_remove_display_meta_from_frame(df, records[i]);
    assert(!df->display_meta_list && dst->display_meta_pool->num_full_elements == 0);
    nvds_destroy_batch_meta(dst);
}

static void query(void)
{
    GstQuery *q = gst_nvquery_batch_size_new();
    guint n = 0;
    assert(!gst_nvquery_batch_size_parse(q, &n));
    gst_nvquery_batch_size_set(q, 9);
    assert(gst_nvquery_batch_size_parse(q, &n) && n == 9);
    assert(!gst_nvquery_batch_size_parse(q, NULL));
    gst_query_unref(q);
    q = gst_query_new_position(GST_FORMAT_TIME);
    gst_nvquery_batch_size_set(q, 7);
    assert(!gst_nvquery_batch_size_parse(q, &n));
    gst_query_unref(q);
    /* Header: set "fails if the query is not a batch size query". Another
     * element's custom query is left untouched, even when it is shared
     * (not writable) or carries no structure. Criticals are fatal here. */
    q = gst_query_new_custom(GST_QUERY_CUSTOM, gst_structure_new_empty("other-query"));
    gst_query_ref(q);
    gst_nvquery_batch_size_set(q, 5);
    assert(!gst_structure_has_field(gst_query_get_structure(q), "batch-size"));
    gst_query_unref(q);
    gst_query_unref(q);
    q = gst_query_new_custom(GST_QUERY_CUSTOM, NULL);
    gst_nvquery_batch_size_set(q, 5);
    assert(!gst_query_get_structure(q));
    assert(!gst_nvquery_batch_size_parse(q, &n));
    gst_query_unref(q);
}
static void *event_reader(void *unused)
{
    (void)unused;
    void (*parsers[])(GstEvent *,
                      guint *) = {gst_nvevent_parse_pad_added, gst_nvevent_parse_pad_deleted,
                                  gst_nvevent_parse_stream_reset, gst_nvevent_parse_stream_eos};
    GstEvent *events[] = {gst_nvevent_new_pad_added(7), gst_nvevent_new_pad_deleted(7),
                          gst_nvevent_new_stream_reset(7), gst_nvevent_new_stream_eos(7)};
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 1000; ++j) {
            guint source = 0;
            parsers[i](events[i], &source);
            assert(source == 7);
        }
        parsers[i](events[i], NULL);
        gst_structure_set(gst_event_writable_structure(events[i]), "source-id", G_TYPE_STRING,
                          "wrong-type", NULL);
        guint source = 99;
        parsers[i](events[i], &source);
        assert(source == 99);
        gst_event_unref(events[i]);
    }
    return NULL;
}
static void events(void)
{
    pthread_t threads[16];
    for (unsigned i = 0; i < 16; ++i)
        assert(!pthread_create(threads + i, NULL, event_reader, NULL));
    for (unsigned i = 0; i < 16; ++i)
        assert(!pthread_join(threads[i], NULL));
}
static void frame_lookup(void)
{
    NvDsFrameMeta video[3] = {0};
    NvDsAudioFrameMeta audio[3] = {0};
    GList *videos = NULL, *audios = NULL;
    for (unsigned i = 0; i < 3; ++i) {
        videos = g_list_append(videos, video + i);
        audios = g_list_append(audios, audio + i);
    }
    for (unsigned i = 0; i < 3; ++i) {
        assert(nvds_get_nth_frame_meta(videos, i) == video + i);
        assert(nvds_get_nth_audio_frame_meta(audios, i) == audio + i);
    }
    assert(!nvds_get_nth_frame_meta(videos, 3));
    assert(!nvds_get_nth_audio_frame_meta(audios, G_MAXUINT));
    assert(!nvds_get_nth_frame_meta(NULL, 0));
    assert(!nvds_get_nth_audio_frame_meta(NULL, 1));
    g_list_free(videos);
    g_list_free(audios);
}
static void *session_writer(void *unused)
{
    (void)unused;
    NvBufSurfTransformConfigParams initial;
    assert(!NvBufSurfTransformGetSessionParams(&initial));
    assert(initial.compute_mode == NvBufSurfTransformCompute_Default && initial.gpu_id == 0 &&
           !initial.cuda_stream);
    for (unsigned i = 0; i < 100000; ++i) {
        NvBufSurfTransformConfigParams c = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                            .gpu_id = 7,
                                            .cuda_stream = (void *)(uintptr_t)0x7777};
        assert(!NvBufSurfTransformSetSessionParams(&c));
        assert(!NvBufSurfTransformSetDefaultSession());
    }
    return NULL;
}
static void session(void)
{
    NvBufSurfTransformConfigParams mine = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                           .gpu_id = 9,
                                           .cuda_stream = (void *)(uintptr_t)0x9999};
    assert(!NvBufSurfTransformSetSessionParams(&mine));
    pthread_t writer;
    assert(!pthread_create(&writer, NULL, session_writer, NULL));
    for (unsigned i = 0; i < 100000; ++i) {
        NvBufSurfTransformConfigParams c;
        assert(!NvBufSurfTransformGetSessionParams(&c));
        assert(c.compute_mode == mine.compute_mode && c.gpu_id == mine.gpu_id &&
               c.cuda_stream == mine.cuda_stream);
    }
    assert(!pthread_join(writer, NULL));
    assert(NvBufSurfTransformGetSessionParams(NULL) == NvBufSurfTransformError_Invalid_Params);
}
int main(void)
{
    gst_init(NULL, NULL);
    g_log_set_always_fatal(G_LOG_LEVEL_CRITICAL | G_LOG_LEVEL_WARNING);
    events();
    frame_lookup();
    metadata();
    display_copy_ownership();
    query();
    session();
}
