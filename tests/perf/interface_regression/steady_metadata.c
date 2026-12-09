/* SPDX-License-Identifier: Apache-2.0 */
/* Bounded metadata graph reuse: the two batches survive every sampled epoch. */
#include "nvdsmeta.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <gst/gst.h>
#include "memory_probe.h"
static guint64 copies, releases, cycles;
static gpointer clone_payload(gpointer data, gpointer context)
{
    (void)context;
    NvDsUserMeta *user = data;
    ++copies;
    return g_strdup(user->user_meta_data);
}
static void free_payload(gpointer data, gpointer context)
{
    (void)context;
    NvDsUserMeta *user = data;
    ++releases;
    g_free(user->user_meta_data);
    user->user_meta_data = NULL;
}
static NvDsBatchMeta *make_batch(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    assert(b);
    b->max_frames_in_batch = 1;
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    assert(f);
    f->source_id = 7;
    f->num_surfaces_per_frame = 1;
    f->source_frame_width = 32;
    f->source_frame_height = 24;
    nvds_add_frame_meta_to_batch(b, f);
    return b;
}
static void lifecycle(NvDsBatchMeta *src, NvDsBatchMeta *dst)
{
    NvDsFrameMeta *sf = src->frame_meta_list->data, *df = dst->frame_meta_list->data;
    NvDsObjectMeta *object = nvds_acquire_obj_meta_from_pool(src);
    object->class_id = 1;
    object->rect_params.width = 32;
    object->rect_params.height = 24;
    nvds_add_obj_meta_to_frame(sf, object, NULL);
    NvDsClassifierMeta *classifier = nvds_acquire_classifier_meta_from_pool(src);
    classifier->unique_component_id = 7;
    nvds_add_classifier_meta_to_object(object, classifier);
    NvDsLabelInfo *label = nvds_acquire_label_info_meta_from_pool(src);
    g_strlcpy(label->result_label, "person", MAX_LABEL_SIZE);
    nvds_add_label_info_meta_to_classifier(classifier, label);
    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(src);
    user->base_meta.meta_type = nvds_get_user_meta_type("MAINSTREAM.STEADY.METADATA");
    user->base_meta.copy_func = clone_payload;
    user->base_meta.release_func = free_payload;
    user->user_meta_data = g_strdup("bounded callback payload");
    nvds_add_user_meta_to_obj(object, user);
    NvDsDisplayMeta *display = nvds_acquire_display_meta_from_pool(src);
    display->num_rects = 1;
    display->rect_params[0].width = 32;
    display->rect_params[0].height = 24;
    nvds_add_display_meta_to_frame(sf, display);
    NvDsObjectMeta *copy = nvds_acquire_obj_meta_from_pool(dst);
    nvds_copy_obj_meta(object, copy);
    nvds_add_obj_meta_to_frame(df, copy, NULL);
    assert(copy->class_id == 1 && g_list_length(copy->classifier_meta_list) == 1);
    NvDsClassifierMeta *dc = copy->classifier_meta_list->data;
    assert(dc != classifier && dc->unique_component_id == 7 &&
           g_list_length(dc->label_info_list) == 1);
    assert(!strcmp(((NvDsLabelInfo *)dc->label_info_list->data)->result_label, "person"));
    assert(g_list_length(copy->obj_user_meta_list) == 1);
    NvDsUserMeta *du = copy->obj_user_meta_list->data;
    assert(du != user && du->user_meta_data != user->user_meta_data);
    nvds_clear_obj_meta_list(sf, sf->obj_meta_list);
    assert(!strcmp(du->user_meta_data, "bounded callback payload"));
    nvds_clear_obj_meta_list(df, df->obj_meta_list);
    nvds_clear_display_meta_list(sf, sf->display_meta_list);
    assert(!sf->obj_meta_list && !df->obj_meta_list && !sf->display_meta_list);
    assert(sf->num_obj_meta == 0 && df->num_obj_meta == 0);
    ++sf->frame_num;
    df->frame_num = sf->frame_num;
    ++cycles;
}
int main(int argc, char **argv)
{
    if (!perf_memory_requested(argc, argv) || strcmp(argv[1], "nvds_copy_obj_meta"))
        return 2;
    char *end;
    unsigned long n = strtoul(argv[2], &end, 10);
    if (*end || n < 1 || n > 4096)
        return 2;
    gst_init(NULL, NULL);
    NvDsBatchMeta *src = make_batch(), *dst = make_batch();
    PERF_MEMORY_PROFILE("nvds_copy_obj_meta", n, dlsym(RTLD_DEFAULT, "nvds_copy_obj_meta"),
                        { lifecycle(src, dst); });
    nvds_destroy_batch_meta(src);
    nvds_destroy_batch_meta(dst);
    assert(copies >= cycles && releases == copies + cycles);
    return 0;
}
