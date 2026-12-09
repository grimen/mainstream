/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <dlfcn.h>
#include <gst/gst.h>
#include <stddef.h>
#include <string.h>
#include "gstnvdsmeta.h"
static const char *perf_names[] = {
    "nvds_meta_api_get_type",           "nvds_meta_get_info",
    "nvds_copy_gst_meta_to_frame_meta", "nvds_copy_gst_meta_to_audio_frame_meta",
    "gst_buffer_add_nvds_meta",         "gst_buffer_get_nvds_meta",
    "gst_buffer_get_nvds_batch_meta"};
static const int perf_serial = 0;
static const char decoder_payload[] = "cpu-decoder-metadata";
static gpointer decoder_copy(gpointer p, gpointer u)
{
    (void)p;
    (void)u;
    return (gpointer)decoder_payload;
}
static void decoder_release(gpointer p, gpointer u)
{
    (void)p;
    (void)u;
}
struct perf_fixture {
    GstBuffer *buffer;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsAudioFrameMeta *audio;
    GType type;
    const GstMetaInfo *info;
    NvDsMeta *latest, *gst_result;
    NvDsBatchMeta *batch_result;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    memset(f, 0, sizeof(*f));
    if (which < 2)
        return;
    f->buffer = gst_buffer_new();
    assert(f->buffer);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(f->buffer, (gpointer)decoder_payload, NULL,
                                              decoder_copy, decoder_release);
    assert(meta);
    meta->meta_type = NVDS_DECODER_GST_META;
    meta->gst_to_nvds_meta_transform_func = decoder_copy;
    meta->gst_to_nvds_meta_release_func = decoder_release;
    if (which == 3) {
        NvDsBatchMeta *(*create)(guint) = dlsym(RTLD_DEFAULT, "nvds_create_audio_batch_meta");
        NvDsAudioFrameMeta *(*acquire)(NvDsBatchMeta *) =
            dlsym(RTLD_DEFAULT, "nvds_acquire_audio_frame_meta_from_pool");
        void (*add)(NvDsBatchMeta *, NvDsAudioFrameMeta *) =
            dlsym(RTLD_DEFAULT, "nvds_add_audio_frame_meta_to_audio_batch");
        assert(create && acquire && add && "missing public audio metadata API");
        f->batch = create(1);
        assert(f->batch);
        f->batch->max_frames_in_batch = 1;
        f->audio = acquire(f->batch);
        assert(f->audio);
        add(f->batch, f->audio);
        f->audio->num_channels = 1;
        f->audio->sample_rate = 16000;
        f->audio->num_samples_per_frame = 160;
        f->audio->format = NVBUF_AUDIO_S16LE;
        f->audio->layout = NVBUF_AUDIO_INTERLEAVED;
    }
    else {
        f->batch = nvds_create_batch_meta(1);
        assert(f->batch);
        f->batch->max_frames_in_batch = 1;
        f->frame = nvds_acquire_frame_meta_from_pool(f->batch);
        assert(f->frame);
        nvds_add_frame_meta_to_batch(f->batch, f->frame);
    }
    if (which == 5)
        f->latest = meta;
    if (which == 6) {
        NvDsMeta *batch = gst_buffer_add_nvds_meta(f->buffer, f->batch, NULL,
                                                   nvds_batch_meta_copy_func, decoder_release);
        assert(batch);
        batch->meta_type = NVDS_BATCH_GST_META;
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->type = nvds_meta_api_get_type();
            break;
        case 1:
            f->info = nvds_meta_get_info();
            break;
        case 2:
            nvds_copy_gst_meta_to_frame_meta(f->buffer, f->batch, f->frame);
            break;
        case 3:
            nvds_copy_gst_meta_to_audio_frame_meta(f->buffer, f->batch, f->audio);
            break;
        case 4:
            f->gst_result = gst_buffer_add_nvds_meta(f->buffer, (gpointer)decoder_payload, NULL,
                                                     decoder_copy, decoder_release);
            break;
        case 5:
            f->gst_result = gst_buffer_get_nvds_meta(f->buffer);
            break;
        case 6:
            f->batch_result = gst_buffer_get_nvds_batch_meta(f->buffer);
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    if (which == 0)
        assert(f->type);
    if (which == 1)
        assert(f->info);
    GList *list = which == 2   ? f->frame->frame_user_meta_list
                  : which == 3 ? f->audio->frame_user_meta_list
                               : NULL;
    if (which == 4) {
        assert(f->gst_result && f->gst_result->meta_data == decoder_payload);
        assert(gst_buffer_get_n_meta(f->buffer, NVDS_META_API_TYPE) == 2);
    }
    if (which == 5)
        assert(f->gst_result == f->latest);
    if (which == 6)
        assert(f->batch_result == f->batch);
    if (which == 2 || which == 3) {
        assert(g_list_length(list) == 1);
        NvDsUserMeta *meta = list->data;
        assert((unsigned)meta->base_meta.meta_type == NVDS_DECODER_GST_META);
        assert(meta->user_meta_data == decoder_payload);
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    if (which < 2)
        return;
    gst_buffer_unref(f->buffer);
    if (which == 3) {
        gboolean (*destroy)(NvDsBatchMeta *) = dlsym(RTLD_DEFAULT, "nvds_destroy_audio_batch_meta");
        assert(destroy);
        assert(destroy(f->batch));
    }
    else
        assert(nvds_destroy_batch_meta(f->batch));
}
static void perf_repeat_invoke(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    assert(which < 2);
    if (which == 0) {
        for (unsigned long j = 0; j < repeats; ++j)
            f->type = nvds_meta_api_get_type();
    }
    else {
        for (unsigned long j = 0; j < repeats; ++j)
            f->info = nvds_meta_get_info();
    }
}
#define PERF_REPEAT_INVOKE perf_repeat_invoke
#include "bench_driver.h"
