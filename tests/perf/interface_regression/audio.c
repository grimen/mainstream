/* SPDX-License-Identifier: Apache-2.0 */
/* Public audio metadata contracts. Missing implementations fail before timing. */
#include "nvds_audio_meta.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static const char *perf_names[] = {"nvds_create_audio_batch_meta",
                                   "nvds_destroy_audio_batch_meta",
                                   "nvds_acquire_audio_frame_meta_from_pool",
                                   "nvds_add_audio_frame_meta_to_audio_batch",
                                   "nvds_remove_audio_frame_meta_from_audio_batch",
                                   "nvds_add_classifier_meta_to_audio_frame",
                                   "nvds_remove_classifier_meta_from_audio_frame",
                                   "nvds_add_user_meta_to_audio_batch",
                                   "nvds_add_user_meta_to_audio_frame",
                                   "nvds_remove_user_meta_from_audio_batch",
                                   "nvds_remove_user_meta_from_audio_frame",
                                   "nvds_audio_batch_meta_copy_func",
                                   "nvds_audio_batch_meta_release_func",
                                   "nvds_get_nth_audio_frame_meta",
                                   "nvds_clear_audio_frame_meta_list",
                                   "nvds_clear_audio_classifier_meta_list",
                                   "nvds_clear_audio_batch_user_meta_list",
                                   "nvds_clear_audio_frame_user_meta_list",
                                   "nvds_copy_audio_batch_user_meta_list",
                                   "nvds_copy_audio_frame_meta",
                                   "nvds_copy_audio_frame_user_meta_list",
                                   "nvds_copy_audio_frame_meta_list",
                                   "nvds_copy_audio_classification_list"};
static const int perf_serial = 0;
#define F(name) p_##name
static __typeof__(&nvds_acquire_audio_frame_meta_from_pool)
    p_nvds_acquire_audio_frame_meta_from_pool;
static __typeof__(&nvds_add_audio_frame_meta_to_audio_batch)
    p_nvds_add_audio_frame_meta_to_audio_batch;
static __typeof__(&nvds_add_classifier_meta_to_audio_frame)
    p_nvds_add_classifier_meta_to_audio_frame;
static __typeof__(&nvds_add_user_meta_to_audio_batch) p_nvds_add_user_meta_to_audio_batch;
static __typeof__(&nvds_add_user_meta_to_audio_frame) p_nvds_add_user_meta_to_audio_frame;
static __typeof__(&nvds_audio_batch_meta_copy_func) p_nvds_audio_batch_meta_copy_func;
static __typeof__(&nvds_audio_batch_meta_release_func) p_nvds_audio_batch_meta_release_func;
static __typeof__(&nvds_clear_audio_batch_user_meta_list) p_nvds_clear_audio_batch_user_meta_list;
static __typeof__(&nvds_clear_audio_classifier_meta_list) p_nvds_clear_audio_classifier_meta_list;
static __typeof__(&nvds_clear_audio_frame_meta_list) p_nvds_clear_audio_frame_meta_list;
static __typeof__(&nvds_clear_audio_frame_user_meta_list) p_nvds_clear_audio_frame_user_meta_list;
static __typeof__(&nvds_copy_audio_batch_user_meta_list) p_nvds_copy_audio_batch_user_meta_list;
static __typeof__(&nvds_copy_audio_classification_list) p_nvds_copy_audio_classification_list;
static __typeof__(&nvds_copy_audio_frame_meta) p_nvds_copy_audio_frame_meta;
static __typeof__(&nvds_copy_audio_frame_meta_list) p_nvds_copy_audio_frame_meta_list;
static __typeof__(&nvds_copy_audio_frame_user_meta_list) p_nvds_copy_audio_frame_user_meta_list;
static __typeof__(&nvds_create_audio_batch_meta) p_nvds_create_audio_batch_meta;
static __typeof__(&nvds_destroy_audio_batch_meta) p_nvds_destroy_audio_batch_meta;
static __typeof__(&nvds_get_nth_audio_frame_meta) p_nvds_get_nth_audio_frame_meta;
static __typeof__(&nvds_remove_audio_frame_meta_from_audio_batch)
    p_nvds_remove_audio_frame_meta_from_audio_batch;
static __typeof__(&nvds_remove_classifier_meta_from_audio_frame)
    p_nvds_remove_classifier_meta_from_audio_frame;
static __typeof__(&nvds_remove_user_meta_from_audio_batch) p_nvds_remove_user_meta_from_audio_batch;
static __typeof__(&nvds_remove_user_meta_from_audio_frame) p_nvds_remove_user_meta_from_audio_frame;
struct perf_fixture {
    NvDsBatchMeta *src, *dst, *out;
    NvDsAudioFrameMeta *frame, *dest, *spare, *acquired;
    NvDsClassifierMeta *classifier, *spare_class;
    NvDsUserMeta *batch_user, *frame_user, *spare_user;
    gboolean ok;
};
static const char payload[] = "immutable-audio-user-payload";
static gpointer copy_payload(gpointer data, gpointer user)
{
    (void)data;
    (void)user;
    return (gpointer)payload;
}
static void release_payload(gpointer data, gpointer user)
{
    (void)data;
    (void)user;
}
static void *required(const char *name)
{
    void *p = dlsym(RTLD_DEFAULT, name);
    if (!p)
        g_printerr("missing public audio API: %s\n", name);
    assert(p);
    return p;
}
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    p_nvds_acquire_audio_frame_meta_from_pool =
        dlsym(RTLD_DEFAULT, "nvds_acquire_audio_frame_meta_from_pool");
    p_nvds_add_audio_frame_meta_to_audio_batch =
        dlsym(RTLD_DEFAULT, "nvds_add_audio_frame_meta_to_audio_batch");
    p_nvds_add_classifier_meta_to_audio_frame =
        dlsym(RTLD_DEFAULT, "nvds_add_classifier_meta_to_audio_frame");
    p_nvds_add_user_meta_to_audio_batch = dlsym(RTLD_DEFAULT, "nvds_add_user_meta_to_audio_batch");
    p_nvds_add_user_meta_to_audio_frame = dlsym(RTLD_DEFAULT, "nvds_add_user_meta_to_audio_frame");
    p_nvds_audio_batch_meta_copy_func = dlsym(RTLD_DEFAULT, "nvds_audio_batch_meta_copy_func");
    p_nvds_audio_batch_meta_release_func =
        dlsym(RTLD_DEFAULT, "nvds_audio_batch_meta_release_func");
    p_nvds_clear_audio_batch_user_meta_list =
        dlsym(RTLD_DEFAULT, "nvds_clear_audio_batch_user_meta_list");
    p_nvds_clear_audio_classifier_meta_list =
        dlsym(RTLD_DEFAULT, "nvds_clear_audio_classifier_meta_list");
    p_nvds_clear_audio_frame_meta_list = dlsym(RTLD_DEFAULT, "nvds_clear_audio_frame_meta_list");
    p_nvds_clear_audio_frame_user_meta_list =
        dlsym(RTLD_DEFAULT, "nvds_clear_audio_frame_user_meta_list");
    p_nvds_copy_audio_batch_user_meta_list =
        dlsym(RTLD_DEFAULT, "nvds_copy_audio_batch_user_meta_list");
    p_nvds_copy_audio_classification_list =
        dlsym(RTLD_DEFAULT, "nvds_copy_audio_classification_list");
    p_nvds_copy_audio_frame_meta = dlsym(RTLD_DEFAULT, "nvds_copy_audio_frame_meta");
    p_nvds_copy_audio_frame_meta_list = dlsym(RTLD_DEFAULT, "nvds_copy_audio_frame_meta_list");
    p_nvds_copy_audio_frame_user_meta_list =
        dlsym(RTLD_DEFAULT, "nvds_copy_audio_frame_user_meta_list");
    p_nvds_create_audio_batch_meta = dlsym(RTLD_DEFAULT, "nvds_create_audio_batch_meta");
    p_nvds_destroy_audio_batch_meta = dlsym(RTLD_DEFAULT, "nvds_destroy_audio_batch_meta");
    p_nvds_get_nth_audio_frame_meta = dlsym(RTLD_DEFAULT, "nvds_get_nth_audio_frame_meta");
    p_nvds_remove_audio_frame_meta_from_audio_batch =
        dlsym(RTLD_DEFAULT, "nvds_remove_audio_frame_meta_from_audio_batch");
    p_nvds_remove_classifier_meta_from_audio_frame =
        dlsym(RTLD_DEFAULT, "nvds_remove_classifier_meta_from_audio_frame");
    p_nvds_remove_user_meta_from_audio_batch =
        dlsym(RTLD_DEFAULT, "nvds_remove_user_meta_from_audio_batch");
    p_nvds_remove_user_meta_from_audio_frame =
        dlsym(RTLD_DEFAULT, "nvds_remove_user_meta_from_audio_frame");
}
static NvDsUserMeta *user_meta(NvDsBatchMeta *batch)
{
    NvDsUserMeta *m = nvds_acquire_user_meta_from_pool(batch);
    assert(m);
    m->base_meta.meta_type = nvds_get_user_meta_type("mainstream.cpu.audio-user");
    m->base_meta.copy_func = copy_payload;
    m->base_meta.release_func = release_payload;
    m->user_meta_data = (gpointer)payload;
    return m;
}
static NvDsBatchMeta *batch(void)
{
    NvDsBatchMeta *b = F(nvds_create_audio_batch_meta)(4);
    assert(b);
    b->max_frames_in_batch = 4;
    return b;
}
static void perf_setup(struct perf_fixture *f, size_t which)
{
    required(perf_names[which]);
    required("nvds_create_audio_batch_meta");
    memset(f, 0, sizeof(*f));
    f->src = batch();
    f->dst = batch();
    f->frame = F(nvds_acquire_audio_frame_meta_from_pool)(f->src);
    f->spare = F(nvds_acquire_audio_frame_meta_from_pool)(f->src);
    f->dest = F(nvds_acquire_audio_frame_meta_from_pool)(f->dst);
    assert(f->frame && f->spare && f->dest);
    F(nvds_add_audio_frame_meta_to_audio_batch)(f->src, f->frame);
    F(nvds_add_audio_frame_meta_to_audio_batch)(f->dst, f->dest);
    f->frame->source_id = 7;
    f->frame->frame_num = 42;
    f->frame->num_channels = 1;
    f->frame->sample_rate = 16000;
    f->frame->num_samples_per_frame = 160;
    f->frame->format = NVBUF_AUDIO_S16LE;
    f->frame->layout = NVBUF_AUDIO_INTERLEAVED;
    f->frame->class_id = 3;
    strcpy(f->frame->class_label, "speech");
    f->classifier = nvds_acquire_classifier_meta_from_pool(f->src);
    f->spare_class = nvds_acquire_classifier_meta_from_pool(f->src);
    assert(f->classifier && f->spare_class);
    f->classifier->unique_component_id = 17;
    NvDsLabelInfo *label = nvds_acquire_label_info_meta_from_pool(f->src);
    assert(label);
    strcpy(label->result_label, "speech");
    label->result_prob = 0.9f;
    nvds_add_label_info_meta_to_classifier(f->classifier, label);
    F(nvds_add_classifier_meta_to_audio_frame)(f->frame, f->classifier);
    f->batch_user = user_meta(f->src);
    f->frame_user = user_meta(f->src);
    f->spare_user = user_meta(f->src);
    F(nvds_add_user_meta_to_audio_batch)(f->src, f->batch_user);
    F(nvds_add_user_meta_to_audio_frame)(f->frame, f->frame_user);
    if (which == 2) {
        NvDsAudioFrameMeta *warm = F(nvds_acquire_audio_frame_meta_from_pool)(f->src);
        assert(warm);
        F(nvds_add_audio_frame_meta_to_audio_batch)(f->src, warm);
        F(nvds_remove_audio_frame_meta_from_audio_batch)(f->src, warm);
    }
}
static void perf_invoke(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            f->out = F(nvds_create_audio_batch_meta)(4);
            break;
        case 1:
            f->ok = F(nvds_destroy_audio_batch_meta)(f->src);
            f->src = NULL;
            break;
        case 2:
            f->acquired = F(nvds_acquire_audio_frame_meta_from_pool)(f->src);
            break;
        case 3:
            F(nvds_add_audio_frame_meta_to_audio_batch)(f->src, f->spare);
            break;
        case 4:
            F(nvds_remove_audio_frame_meta_from_audio_batch)(f->src, f->frame);
            break;
        case 5:
            F(nvds_add_classifier_meta_to_audio_frame)(f->frame, f->spare_class);
            break;
        case 6:
            F(nvds_remove_classifier_meta_from_audio_frame)(f->frame, f->classifier);
            break;
        case 7:
            F(nvds_add_user_meta_to_audio_batch)(f->src, f->spare_user);
            break;
        case 8:
            F(nvds_add_user_meta_to_audio_frame)(f->frame, f->spare_user);
            break;
        case 9:
            F(nvds_remove_user_meta_from_audio_batch)(f->src, f->batch_user);
            break;
        case 10:
            F(nvds_remove_user_meta_from_audio_frame)(f->frame, f->frame_user);
            break;
        case 11:
            f->out = F(nvds_audio_batch_meta_copy_func)(f->src, NULL);
            break;
        case 12:
            F(nvds_audio_batch_meta_release_func)(f->src, NULL);
            f->src = NULL;
            break;
        case 13:
            f->acquired = F(nvds_get_nth_audio_frame_meta)(f->src->frame_meta_list, 0);
            break;
        case 14:
            F(nvds_clear_audio_frame_meta_list)(f->src, f->src->frame_meta_list);
            break;
        case 15:
            F(nvds_clear_audio_classifier_meta_list)(f->frame, f->frame->classifier_meta_list);
            break;
        case 16:
            F(nvds_clear_audio_batch_user_meta_list)(f->src, f->src->batch_user_meta_list);
            break;
        case 17:
            F(nvds_clear_audio_frame_user_meta_list)(f->frame, f->frame->frame_user_meta_list);
            break;
        case 18:
            F(nvds_copy_audio_batch_user_meta_list)(f->src->batch_user_meta_list, f->dst);
            break;
        case 19:
            F(nvds_copy_audio_frame_meta)(f->frame, f->dest);
            break;
        case 20:
            F(nvds_copy_audio_frame_user_meta_list)(f->frame->frame_user_meta_list, f->dest);
            break;
        case 21:
            F(nvds_copy_audio_frame_meta_list)(f->src->frame_meta_list, f->dst);
            break;
        case 22:
            F(nvds_copy_audio_classification_list)(f->frame->classifier_meta_list, f->dest);
            break;
    }
}
static void check_users(GList *list)
{
    assert(g_list_length(list) == 1);
    assert(((NvDsUserMeta *)list->data)->user_meta_data == payload);
}
static void check_classifiers(GList *list)
{
    assert(g_list_length(list) == 1);
    NvDsClassifierMeta *c = list->data;
    assert(c->unique_component_id == 17 && c->num_labels == 1);
    assert(g_list_length(c->label_info_list) == 1);
    assert(!strcmp(((NvDsLabelInfo *)c->label_info_list->data)->result_label, "speech"));
}
static void check_frame(NvDsAudioFrameMeta *frame)
{
    assert(frame->source_id == 7 && frame->frame_num == 42);
    assert(frame->num_channels == 1 && frame->sample_rate == 16000);
    assert(frame->format == NVBUF_AUDIO_S16LE && frame->layout == NVBUF_AUDIO_INTERLEAVED);
    assert(frame->num_samples_per_frame == 160 && frame->class_id == 3);
    assert(!strcmp(frame->class_label, "speech"));
    check_users(frame->frame_user_meta_list);
    check_classifiers(frame->classifier_meta_list);
}
static void perf_check(struct perf_fixture *f, size_t which)
{
    switch (which) {
        case 0:
            assert(f->out && f->out->frame_meta_pool);
            f->out->max_frames_in_batch = 4;
            break;
        case 1:
            assert(f->ok);
            break;
        case 2:
            assert(f->acquired && f->acquired != f->frame && f->acquired != f->spare);
            break;
        case 3:
            assert(f->src->num_frames_in_batch == 2 && g_list_length(f->src->frame_meta_list) == 2);
            break;
        case 4:
        case 14:
            assert(f->src->num_frames_in_batch == 0 && !f->src->frame_meta_list);
            break;
        case 5:
            assert(g_list_length(f->frame->classifier_meta_list) == 2);
            break;
        case 6:
        case 15:
            assert(!f->frame->classifier_meta_list);
            break;
        case 7:
            assert(g_list_length(f->src->batch_user_meta_list) == 2);
            break;
        case 8:
            assert(g_list_length(f->frame->frame_user_meta_list) == 2);
            break;
        case 9:
        case 16:
            assert(!f->src->batch_user_meta_list);
            break;
        case 10:
        case 17:
            assert(!f->frame->frame_user_meta_list);
            break;
        case 11:
            assert(f->out && f->out != f->src && f->out->num_frames_in_batch == 1);
            check_frame(f->out->frame_meta_list->data);
            check_users(f->out->batch_user_meta_list);
            break;
        case 12:
            break;
        case 13:
            assert(f->acquired == f->frame);
            break;
        case 18:
            check_users(f->dst->batch_user_meta_list);
            break;
        case 19:
            check_frame(f->dest);
            break;
        case 20:
            check_users(f->dest->frame_user_meta_list);
            break;
        case 21:
            assert(f->dst->num_frames_in_batch == 2 && g_list_length(f->dst->frame_meta_list) == 2);
            check_frame(f->dst->frame_meta_list->next->data);
            break;
        case 22:
            check_classifiers(f->dest->classifier_meta_list);
            break;
    }
}
static void perf_cleanup(struct perf_fixture *f, size_t which)
{
    (void)which;
    if (f->out)
        F(nvds_destroy_audio_batch_meta)(f->out);
    if (f->src)
        F(nvds_destroy_audio_batch_meta)(f->src);
    if (f->dst)
        F(nvds_destroy_audio_batch_meta)(f->dst);
}
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    assert(!strcmp(perf_names[which], "nvds_get_nth_audio_frame_meta"));
    for (unsigned long r = 0; r < repeats; ++r)
        f->acquired = F(nvds_get_nth_audio_frame_meta)(f->src->frame_meta_list, 0);
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
