/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cpu_warm.h"
#include "sampling.h"
#include "memory_probe.h"
#include "nvdsmeta.h"
#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvds_version.h"
#include "loaded_modules.h"
struct fixture {
    NvDsBatchMeta *b, *dst, *out;
    NvDsFrameMeta *frame, *df, *nf;
    NvDsObjectMeta *obj, *dobj, *no;
    NvDsClassifierMeta *cls, *dc, *nc, *rc;
    NvDsLabelInfo *label, *dl, *nl;
    NvDsDisplayMeta *display, *dd, *nd;
    NvDsUserMeta *ub, *uf, *uo, *ur, *nu;
    NvDsRoiMeta roi;
    unsigned major, minor;
    int locked;
    void *acquired;
    NvDsMetaType user_type;
};
/* ROI identifiers are immutable shared application data; callbacks do not own it. */
static unsigned roi_identifier = 7;
static unsigned char roi_pixels[32 * 24 * 4];
static NvBufSurfaceParams roi_surface;
static gpointer roi_copy(gpointer p, gpointer u)
{
    (void)p;
    (void)u;
    return &roi_identifier;
}
static void roi_release(gpointer p, gpointer u)
{
    (void)p;
    (void)u;
}
static unsigned char immutable_payload[64];
static unsigned payload_copies;
static gpointer payload_copy(gpointer p, gpointer unused)
{
    (void)p;
    (void)unused;
    ++payload_copies;
    return immutable_payload;
}
static void payload_free(gpointer p, gpointer unused)
{
    (void)p;
    (void)unused;
}
static NvDsUserMeta *user(NvDsBatchMeta *b)
{
    NvDsUserMeta *u = nvds_acquire_user_meta_from_pool(b);
    assert(u);
    u->base_meta.meta_type = nvds_get_user_meta_type("MAINSTREAM.PERF.CPU");
    u->user_meta_data = immutable_payload;
    u->base_meta.copy_func = payload_copy;
    u->base_meta.release_func = payload_free;
    return u;
}
static void setup(struct fixture *f, const char *name)
{
    memset(f, 0, sizeof(*f));
    f->b = nvds_create_batch_meta(4);
    f->dst = nvds_create_batch_meta(4);
    assert(f->b && f->dst);
    /* Set capacity explicitly; no fixture depends on factory field values. */
    f->b->max_frames_in_batch = 4;
    f->dst->max_frames_in_batch = 4;
    f->frame = nvds_acquire_frame_meta_from_pool(f->b);
    f->frame->num_surfaces_per_frame = 1;
    f->frame->source_frame_width = 32;
    f->frame->source_frame_height = 24;
    nvds_add_frame_meta_to_batch(f->b, f->frame);
    f->obj = nvds_acquire_obj_meta_from_pool(f->b);
    nvds_add_obj_meta_to_frame(f->frame, f->obj, NULL);
    f->obj->rect_params.width = 32;
    f->obj->rect_params.height = 24;
    f->cls = nvds_acquire_classifier_meta_from_pool(f->b);
    f->cls->unique_component_id = 1;
    nvds_add_classifier_meta_to_object(f->obj, f->cls);
    f->label = nvds_acquire_label_info_meta_from_pool(f->b);
    g_strlcpy(f->label->result_label, "person", MAX_LABEL_SIZE);
    f->label->label_id = 3;
    nvds_add_label_info_meta_to_classifier(f->cls, f->label);
    f->display = nvds_acquire_display_meta_from_pool(f->b);
    f->display->num_rects = 1;
    f->display->rect_params[0].left = 5;
    nvds_add_display_meta_to_frame(f->frame, f->display);
    f->nf = nvds_acquire_frame_meta_from_pool(f->b);
    assert(f->nf);
    f->roi.frame_meta = f->frame;
    f->roi.object_meta = f->obj;
    roi_surface.width = 32;
    roi_surface.height = 24;
    roi_surface.pitch = 128;
    roi_surface.dataPtr = roi_pixels;
    roi_surface.dataSize = sizeof(roi_pixels);
    roi_surface.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    roi_surface.layout = NVBUF_LAYOUT_PITCH;
    f->roi.converted_buffer = &roi_surface;
    f->roi.roi.width = 32;
    f->roi.roi.height = 24;
    f->roi.scale_ratio_x = 1;
    f->roi.scale_ratio_y = 1;
    f->ub = user(f->b);
    nvds_add_user_meta_to_batch(f->b, f->ub);
    f->uf = user(f->b);
    nvds_add_user_meta_to_frame(f->frame, f->uf);
    f->uo = user(f->b);
    nvds_add_user_meta_to_obj(f->obj, f->uo);
    if (strstr(name, "_roi") && strstr(name, "user_meta")) {
        f->ur = nvds_acquire_user_meta_from_pool(f->b);
        assert(f->ur);
        f->ur->base_meta.meta_type = nvds_get_user_meta_type("MAINSTREAM.PERF.CPU");
        f->ur->user_meta_data = &roi_identifier;
        f->ur->base_meta.copy_func = roi_copy;
        f->ur->base_meta.release_func = roi_release;
        nvds_add_user_meta_to_roi(&f->roi, f->ur);
    }
    if (strstr(name, "_roi") && strstr(name, "classifier_meta")) {
        f->rc = nvds_acquire_classifier_meta_from_pool(f->b);
        f->rc->unique_component_id = 3;
        nvds_add_classifier_meta_to_roi(&f->roi, f->rc);
    }
    f->no = nvds_acquire_obj_meta_from_pool(f->b);
    f->nc = nvds_acquire_classifier_meta_from_pool(f->b);
    f->nc->unique_component_id = 2;
    f->nl = nvds_acquire_label_info_meta_from_pool(f->b);
    f->nd = nvds_acquire_display_meta_from_pool(f->b);
    f->nu = user(f->b);
    if (!strcmp(name, "nvds_add_user_meta_to_roi")) {
        f->nu->user_meta_data = &roi_identifier;
        f->nu->base_meta.copy_func = roi_copy;
        f->nu->base_meta.release_func = roi_release;
    }
    f->df = nvds_acquire_frame_meta_from_pool(f->dst);
    nvds_add_frame_meta_to_batch(f->dst, f->df);
    f->dobj = nvds_acquire_obj_meta_from_pool(f->dst);
    f->dc = nvds_acquire_classifier_meta_from_pool(f->dst);
    f->dl = nvds_acquire_label_info_meta_from_pool(f->dst);
    f->dd = nvds_acquire_display_meta_from_pool(f->dst);
    /* Attach destinations whose copied child lists need normal batch ownership. */
    if (!strcmp(name, "nvds_copy_classification_list") || !strcmp(name, "nvds_copy_obj_meta") ||
        !strcmp(name, "nvds_copy_obj_user_meta_list") ||
        !strcmp(name, "nvds_copy_classifier_meta") || !strcmp(name, "nvds_copy_label_info_list"))
        nvds_add_obj_meta_to_frame(f->df, f->dobj, NULL);
    if (!strcmp(name, "nvds_copy_classifier_meta") || !strcmp(name, "nvds_copy_label_info_list"))
        nvds_add_classifier_meta_to_object(f->dobj, f->dc);
    if (!strcmp(name, "nvds_clear_meta_list")) {
        /* Generic pool-list removal has no frame-specific recursive contract. */
        nvds_clear_obj_meta_list(f->frame, f->frame->obj_meta_list);
        nvds_clear_display_meta_list(f->frame, f->frame->display_meta_list);
        nvds_clear_frame_user_meta_list(f->frame, f->frame->frame_user_meta_list);
    }
    /* Steady-state acquisition: recycle one spare through the public lifecycle.
     * This avoids treating first-use pool growth as every sustained invocation. */
    if (!strcmp(name, "nvds_acquire_frame_meta_from_pool")) {
        NvDsFrameMeta *m = nvds_acquire_frame_meta_from_pool(f->b);
        assert(m);
        nvds_add_frame_meta_to_batch(f->b, m);
        nvds_remove_frame_meta_from_batch(f->b, m);
    }
    if (!strcmp(name, "nvds_acquire_obj_meta_from_pool")) {
        NvDsObjectMeta *m = nvds_acquire_obj_meta_from_pool(f->b);
        assert(m);
        nvds_add_obj_meta_to_frame(f->frame, m, NULL);
        nvds_remove_obj_meta_from_frame(f->frame, m);
    }
    if (!strcmp(name, "nvds_acquire_classifier_meta_from_pool")) {
        NvDsClassifierMeta *m = nvds_acquire_classifier_meta_from_pool(f->b);
        assert(m);
        nvds_add_classifier_meta_to_object(f->obj, m);
        nvds_remove_classifier_meta_from_obj(f->obj, m);
    }
    if (!strcmp(name, "nvds_acquire_label_info_meta_from_pool")) {
        NvDsLabelInfo *m = nvds_acquire_label_info_meta_from_pool(f->b);
        assert(m);
        nvds_add_label_info_meta_to_classifier(f->cls, m);
        nvds_remove_label_info_meta_from_classifier(f->cls, m);
    }
    if (!strcmp(name, "nvds_acquire_display_meta_from_pool")) {
        NvDsDisplayMeta *m = nvds_acquire_display_meta_from_pool(f->b);
        assert(m);
        nvds_add_display_meta_to_frame(f->frame, m);
        nvds_remove_display_meta_from_frame(f->frame, m);
    }
    if (!strcmp(name, "nvds_acquire_user_meta_from_pool")) {
        NvDsUserMeta *m = user(f->b);
        nvds_add_user_meta_to_batch(f->b, m);
        nvds_remove_user_meta_from_batch(f->b, m);
    }
    if (!strcmp(name, "nvds_release_meta_lock")) {
        nvds_acquire_meta_lock(f->b);
        f->locked = 1;
    }
    if (!strcmp(name, "nvds_destroy_batch_meta") || !strcmp(name, "nvds_batch_meta_release_func")) {
        g_list_free(f->roi.classifier_meta_list);
        f->roi.classifier_meta_list = NULL;
        g_list_free(f->roi.roi_user_meta_list);
        f->roi.roi_user_meta_list = NULL;
    }
}
/* nvdsmeta.h documents the nvds_copy_* functions as deep copies: each copied
 * child is a distinct record with equal contents, and user metadata is
 * copied through its copy_func. A shallow or partial copy fails here. */
static void *only(GList *list)
{
    assert(g_list_length(list) == 1);
    return list->data;
}
static void check_user_copy(GList *list, NvDsUserMeta *source)
{
    NvDsUserMeta *u = only(list);
    assert(u && u != source);
    assert(u->base_meta.meta_type == source->base_meta.meta_type);
    assert(payload_copies > 0 && u->user_meta_data == immutable_payload);
}
static void check_label_copy(NvDsLabelInfo *l, NvDsLabelInfo *source)
{
    assert(l && l != source && l->label_id == 3 && !strcmp(l->result_label, "person"));
}
static void check_classifier_copy(NvDsClassifierMeta *c, struct fixture *f)
{
    assert(c && c != f->cls && c->unique_component_id == 1 && c->num_labels == 1);
    check_label_copy(only(c->label_info_list), f->label);
}
static void check_display_copy(NvDsDisplayMeta *d, NvDsDisplayMeta *source)
{
    assert(d && d != source && d->num_rects == 1 && d->rect_params[0].left == 5);
}
static void check_obj_copy(NvDsObjectMeta *o, NvDsObjectMeta *source)
{
    assert(o && o != source);
    assert(o->rect_params.width == 32 && o->rect_params.height == 24);
}
static void check_frame_copy(NvDsFrameMeta *c, struct fixture *f)
{
    assert(c && c != f->frame && c->num_surfaces_per_frame == 1);
    assert(c->source_frame_width == 32 && c->source_frame_height == 24);
    assert(c->num_obj_meta == 1);
    check_obj_copy(only(c->obj_meta_list), f->obj);
}
static void validate(struct fixture *f, const char *name)
{
    if (strstr(name, "_from_pool"))
        assert(f->acquired);
    if (!strcmp(name, "nvds_add_classifier_meta_to_object")) {
        assert(g_list_length(f->obj->classifier_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_classifier_meta_to_roi")) {
        assert(g_list_length(f->roi.classifier_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_display_meta_to_frame")) {
        assert(g_list_length(f->frame->display_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_frame_meta_to_batch")) {
        assert(f->b->num_frames_in_batch == 2 && g_list_length(f->b->frame_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_label_info_meta_to_classifier")) {
        assert(f->cls->num_labels == 2 && g_list_length(f->cls->label_info_list) == 2);
    }
    if (!strcmp(name, "nvds_add_obj_meta_to_frame")) {
        assert(f->frame->num_obj_meta == 2 && g_list_length(f->frame->obj_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_user_meta_to_batch")) {
        assert(g_list_length(f->b->batch_user_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_user_meta_to_frame")) {
        assert(g_list_length(f->frame->frame_user_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_user_meta_to_obj")) {
        assert(g_list_length(f->obj->obj_user_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_add_user_meta_to_roi")) {
        assert(g_list_length(f->roi.roi_user_meta_list) == 2);
    }
    if (!strcmp(name, "nvds_batch_meta_copy_func")) {
        assert(f->out && f->out != f->b && f->out->num_frames_in_batch == 1);
        check_frame_copy(only(f->out->frame_meta_list), f);
    }
    if (!strcmp(name, "nvds_clear_batch_user_meta_list")) {
        assert(!f->b->batch_user_meta_list);
    }
    if (!strcmp(name, "nvds_clear_classifier_meta_list")) {
        assert(!f->obj->classifier_meta_list);
    }
    if (!strcmp(name, "nvds_clear_display_meta_list")) {
        assert(!f->frame->display_meta_list);
    }
    if (!strcmp(name, "nvds_clear_frame_meta_list")) {
        assert(!f->b->frame_meta_list);
    }
    if (!strcmp(name, "nvds_clear_frame_user_meta_list")) {
        assert(!f->frame->frame_user_meta_list);
    }
    if (!strcmp(name, "nvds_clear_label_info_meta_list")) {
        assert(!f->cls->label_info_list);
    }
    if (!strcmp(name, "nvds_clear_meta_list")) {
        assert(!f->b->frame_meta_list);
    }
    if (!strcmp(name, "nvds_clear_obj_meta_list")) {
        assert(!f->frame->obj_meta_list);
    }
    if (!strcmp(name, "nvds_clear_obj_user_meta_list")) {
        assert(!f->obj->obj_user_meta_list);
    }
    if (!strcmp(name, "nvds_copy_batch_user_meta_list")) {
        check_user_copy(f->dst->batch_user_meta_list, f->ub);
    }
    if (!strcmp(name, "nvds_copy_classification_list")) {
        check_classifier_copy(only(f->dobj->classifier_meta_list), f);
    }
    if (!strcmp(name, "nvds_copy_classifier_meta")) {
        assert(f->dc->unique_component_id == 1 && f->dc->num_labels == 1);
        check_label_copy(only(f->dc->label_info_list), f->label);
    }
    if (!strcmp(name, "nvds_copy_display_meta")) {
        check_display_copy(f->dd, f->display);
    }
    if (!strcmp(name, "nvds_copy_display_meta_list")) {
        check_display_copy(only(f->df->display_meta_list), f->display);
    }
    if (!strcmp(name, "nvds_copy_frame_meta")) {
        check_frame_copy(f->df, f);
        check_user_copy(f->df->frame_user_meta_list, f->uf);
    }
    if (!strcmp(name, "nvds_copy_frame_meta_list")) {
        assert(f->dst->num_frames_in_batch == 2 && g_list_length(f->dst->frame_meta_list) == 2);
        NvDsFrameMeta *copy = f->dst->frame_meta_list->data == f->df
                                  ? f->dst->frame_meta_list->next->data
                                  : f->dst->frame_meta_list->data;
        check_frame_copy(copy, f);
    }
    if (!strcmp(name, "nvds_copy_frame_user_meta_list")) {
        check_user_copy(f->df->frame_user_meta_list, f->uf);
    }
    if (!strcmp(name, "nvds_copy_label_info_list")) {
        assert(f->dc->num_labels == 1);
        check_label_copy(only(f->dc->label_info_list), f->label);
    }
    if (!strcmp(name, "nvds_copy_label_info_meta")) {
        check_label_copy(f->dl, f->label);
    }
    if (!strcmp(name, "nvds_copy_obj_meta")) {
        check_obj_copy(f->dobj, f->obj);
        check_classifier_copy(only(f->dobj->classifier_meta_list), f);
        check_user_copy(f->dobj->obj_user_meta_list, f->uo);
    }
    if (!strcmp(name, "nvds_copy_obj_meta_list")) {
        assert(f->df->num_obj_meta == 1);
        check_obj_copy(only(f->df->obj_meta_list), f->obj);
    }
    if (!strcmp(name, "nvds_copy_obj_user_meta_list")) {
        check_user_copy(f->dobj->obj_user_meta_list, f->uo);
    }
    if (!strcmp(name, "nvds_create_batch_meta")) {
        assert(f->out && f->out->frame_meta_pool);
        f->out->max_frames_in_batch = 2;
        assert(nvds_acquire_frame_meta_from_pool(f->out));
        assert(nvds_acquire_frame_meta_from_pool(f->out));
    }
    if (!strcmp(name, "nvds_get_nth_frame_meta")) {
        assert(f->acquired == f->frame);
    }
    if (!strcmp(name, "nvds_get_user_meta_type")) {
        assert(f->user_type >= NVDS_START_USER_META);
    }
    if (!strcmp(name, "nvds_remove_classifier_meta_from_obj")) {
        assert(!f->obj->classifier_meta_list);
    }
    if (!strcmp(name, "nvds_remove_classifier_meta_from_roi")) {
        assert(!f->roi.classifier_meta_list);
    }
    if (!strcmp(name, "nvds_remove_display_meta_from_frame")) {
        assert(!f->frame->display_meta_list);
    }
    if (!strcmp(name, "nvds_remove_frame_meta_from_batch")) {
        assert(!f->b->frame_meta_list);
    }
    if (!strcmp(name, "nvds_remove_label_info_meta_from_classifier")) {
        assert(!f->cls->label_info_list);
    }
    if (!strcmp(name, "nvds_remove_obj_meta_from_frame")) {
        assert(!f->frame->obj_meta_list);
    }
    if (!strcmp(name, "nvds_remove_user_meta_from_batch")) {
        assert(!f->b->batch_user_meta_list);
    }
    if (!strcmp(name, "nvds_remove_user_meta_from_frame")) {
        assert(!f->frame->frame_user_meta_list);
    }
    if (!strcmp(name, "nvds_remove_user_meta_from_object")) {
        assert(!f->obj->obj_user_meta_list);
    }
    if (!strcmp(name, "nvds_remove_user_meta_from_roi")) {
        assert(!f->roi.roi_user_meta_list);
    }
    if (!strcmp(name, "nvds_version")) {
        assert(f->major == NVDS_VERSION_MAJOR && f->minor == NVDS_VERSION_MINOR);
    }
}
static void cleanup(struct fixture *f)
{
    while (f->roi.classifier_meta_list)
        nvds_remove_classifier_meta_from_roi(&f->roi, f->roi.classifier_meta_list->data);
    /* The fixture owns the external ROI list nodes; metadata stays batch-pool-owned. */
    g_list_free(f->roi.roi_user_meta_list);
    f->roi.roi_user_meta_list = NULL;
    if (f->locked)
        nvds_release_meta_lock(f->b);

    if (f->out)
        nvds_batch_meta_release_func(f->out, NULL);
    if (f->b)
        nvds_destroy_batch_meta(f->b);
    nvds_destroy_batch_meta(f->dst);
}
static void run_nvds_acquire_classifier_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_classifier_meta_from_pool(f->b);
}
static void run_nvds_acquire_display_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_display_meta_from_pool(f->b);
}
static void run_nvds_acquire_frame_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_frame_meta_from_pool(f->b);
}
static void run_nvds_acquire_label_info_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_label_info_meta_from_pool(f->b);
}
static void run_nvds_acquire_meta_lock(struct fixture *f)
{
    (void)f;
    nvds_acquire_meta_lock(f->b);
    f->locked = 1;
}
static void run_nvds_acquire_obj_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_obj_meta_from_pool(f->b);
}
static void run_nvds_acquire_user_meta_from_pool(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_acquire_user_meta_from_pool(f->b);
}
static void run_nvds_add_classifier_meta_to_object(struct fixture *f)
{
    (void)f;
    nvds_add_classifier_meta_to_object(f->obj, f->nc);
}
static void run_nvds_add_classifier_meta_to_roi(struct fixture *f)
{
    (void)f;
    nvds_add_classifier_meta_to_roi(&f->roi, f->nc);
}
static void run_nvds_add_display_meta_to_frame(struct fixture *f)
{
    (void)f;
    nvds_add_display_meta_to_frame(f->frame, f->nd);
}
static void run_nvds_add_frame_meta_to_batch(struct fixture *f)
{
    (void)f;
    nvds_add_frame_meta_to_batch(f->b, f->nf);
}
static void run_nvds_add_label_info_meta_to_classifier(struct fixture *f)
{
    (void)f;
    nvds_add_label_info_meta_to_classifier(f->cls, f->nl);
}
static void run_nvds_add_obj_meta_to_frame(struct fixture *f)
{
    (void)f;
    nvds_add_obj_meta_to_frame(f->frame, f->no, NULL);
}
static void run_nvds_add_user_meta_to_batch(struct fixture *f)
{
    (void)f;
    nvds_add_user_meta_to_batch(f->b, f->nu);
}
static void run_nvds_add_user_meta_to_frame(struct fixture *f)
{
    (void)f;
    nvds_add_user_meta_to_frame(f->frame, f->nu);
}
static void run_nvds_add_user_meta_to_obj(struct fixture *f)
{
    (void)f;
    nvds_add_user_meta_to_obj(f->obj, f->nu);
}
static void run_nvds_add_user_meta_to_roi(struct fixture *f)
{
    (void)f;
    nvds_add_user_meta_to_roi(&f->roi, f->nu);
}
static void run_nvds_batch_meta_copy_func(struct fixture *f)
{
    (void)f;
    f->out = nvds_batch_meta_copy_func(f->b, NULL);
}
static void run_nvds_batch_meta_release_func(struct fixture *f)
{
    (void)f;
    nvds_batch_meta_release_func(f->b, NULL);
    f->b = NULL;
}
static void run_nvds_clear_batch_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_batch_user_meta_list(f->b, f->b->batch_user_meta_list);
}
static void run_nvds_clear_classifier_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_classifier_meta_list(f->obj, f->obj->classifier_meta_list);
}
static void run_nvds_clear_display_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_display_meta_list(f->frame, f->frame->display_meta_list);
}
static void run_nvds_clear_frame_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_frame_meta_list(f->b, f->b->frame_meta_list);
}
static void run_nvds_clear_frame_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_frame_user_meta_list(f->frame, f->frame->frame_user_meta_list);
}
static void run_nvds_clear_label_info_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_label_info_meta_list(f->cls, f->cls->label_info_list);
}
static void run_nvds_clear_meta_list(struct fixture *f)
{
    (void)f;
    f->b->frame_meta_list =
        nvds_clear_meta_list(f->b, f->b->frame_meta_list, f->b->frame_meta_pool);
}
static void run_nvds_clear_obj_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_obj_meta_list(f->frame, f->frame->obj_meta_list);
}
static void run_nvds_clear_obj_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_clear_obj_user_meta_list(f->obj, f->obj->obj_user_meta_list);
}
static void run_nvds_copy_batch_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_batch_user_meta_list(f->b->batch_user_meta_list, f->dst);
}
static void run_nvds_copy_classification_list(struct fixture *f)
{
    (void)f;
    nvds_copy_classification_list(f->obj->classifier_meta_list, f->dobj);
}
static void run_nvds_copy_classifier_meta(struct fixture *f)
{
    (void)f;
    nvds_copy_classifier_meta(f->cls, f->dc);
}
static void run_nvds_copy_display_meta(struct fixture *f)
{
    (void)f;
    nvds_copy_display_meta(f->display, f->dd);
}
static void run_nvds_copy_display_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_display_meta_list(f->frame->display_meta_list, f->df);
}
static void run_nvds_copy_frame_meta(struct fixture *f)
{
    (void)f;
    nvds_copy_frame_meta(f->frame, f->df);
}
static void run_nvds_copy_frame_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_frame_meta_list(f->b->frame_meta_list, f->dst);
}
static void run_nvds_copy_frame_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_frame_user_meta_list(f->frame->frame_user_meta_list, f->df);
}
static void run_nvds_copy_label_info_list(struct fixture *f)
{
    (void)f;
    nvds_copy_label_info_list(f->cls->label_info_list, f->dc);
}
static void run_nvds_copy_label_info_meta(struct fixture *f)
{
    (void)f;
    nvds_copy_label_info_meta(f->label, f->dl);
}
static void run_nvds_copy_obj_meta(struct fixture *f)
{
    (void)f;
    nvds_copy_obj_meta(f->obj, f->dobj);
}
static void run_nvds_copy_obj_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_obj_meta_list(f->frame->obj_meta_list, f->df);
}
static void run_nvds_copy_obj_user_meta_list(struct fixture *f)
{
    (void)f;
    nvds_copy_obj_user_meta_list(f->obj->obj_user_meta_list, f->dobj);
}
static void run_nvds_create_batch_meta(struct fixture *f)
{
    (void)f;
    f->out = nvds_create_batch_meta(2);
}
static void run_nvds_dependencies_version_print(struct fixture *f)
{
    (void)f;
    nvds_dependencies_version_print();
}
static void run_nvds_destroy_batch_meta(struct fixture *f)
{
    (void)f;
    assert(nvds_destroy_batch_meta(f->b));
    f->b = NULL;
}
static void run_nvds_get_current_metadata_info(struct fixture *f)
{
    (void)f;
    assert(nvds_get_current_metadata_info(f->b));
}
static void run_nvds_get_nth_frame_meta(struct fixture *f)
{
    (void)f;
    f->acquired = nvds_get_nth_frame_meta(f->b->frame_meta_list, 0);
}
static void run_nvds_get_user_meta_type(struct fixture *f)
{
    (void)f;
    f->user_type = nvds_get_user_meta_type("MAINSTREAM.PERF.CPU");
}
static void run_nvds_release_meta_lock(struct fixture *f)
{
    (void)f;
    nvds_release_meta_lock(f->b);
    f->locked = 0;
}
static void run_nvds_remove_classifier_meta_from_obj(struct fixture *f)
{
    (void)f;
    nvds_remove_classifier_meta_from_obj(f->obj, f->cls);
}
static void run_nvds_remove_classifier_meta_from_roi(struct fixture *f)
{
    (void)f;
    nvds_remove_classifier_meta_from_roi(&f->roi, f->rc);
}
static void run_nvds_remove_display_meta_from_frame(struct fixture *f)
{
    (void)f;
    nvds_remove_display_meta_from_frame(f->frame, f->display);
}
static void run_nvds_remove_frame_meta_from_batch(struct fixture *f)
{
    (void)f;
    nvds_remove_frame_meta_from_batch(f->b, f->frame);
}
static void run_nvds_remove_label_info_meta_from_classifier(struct fixture *f)
{
    (void)f;
    nvds_remove_label_info_meta_from_classifier(f->cls, f->label);
}
static void run_nvds_remove_obj_meta_from_frame(struct fixture *f)
{
    (void)f;
    nvds_remove_obj_meta_from_frame(f->frame, f->obj);
}
static void run_nvds_remove_user_meta_from_batch(struct fixture *f)
{
    (void)f;
    nvds_remove_user_meta_from_batch(f->b, f->ub);
}
static void run_nvds_remove_user_meta_from_frame(struct fixture *f)
{
    (void)f;
    nvds_remove_user_meta_from_frame(f->frame, f->uf);
}
static void run_nvds_remove_user_meta_from_object(struct fixture *f)
{
    (void)f;
    nvds_remove_user_meta_from_object(f->obj, f->uo);
}
static void run_nvds_remove_user_meta_from_roi(struct fixture *f)
{
    (void)f;
    nvds_remove_user_meta_from_roi(&f->roi, f->ur);
}
static void run_nvds_version(struct fixture *f)
{
    (void)f;
    nvds_version(&f->major, &f->minor);
}
static void run_nvds_version_print(struct fixture *f)
{
    (void)f;
    nvds_version_print();
}
static uint64_t now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC_RAW, &t));
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}
struct entry {
    const char *name;
    void (*run)(struct fixture *);
};
static const struct entry entries[] = {
    {"nvds_acquire_classifier_meta_from_pool", run_nvds_acquire_classifier_meta_from_pool},
    {"nvds_acquire_display_meta_from_pool", run_nvds_acquire_display_meta_from_pool},
    {"nvds_acquire_frame_meta_from_pool", run_nvds_acquire_frame_meta_from_pool},
    {"nvds_acquire_label_info_meta_from_pool", run_nvds_acquire_label_info_meta_from_pool},
    {"nvds_acquire_meta_lock", run_nvds_acquire_meta_lock},
    {"nvds_acquire_obj_meta_from_pool", run_nvds_acquire_obj_meta_from_pool},
    {"nvds_acquire_user_meta_from_pool", run_nvds_acquire_user_meta_from_pool},
    {"nvds_add_classifier_meta_to_object", run_nvds_add_classifier_meta_to_object},
    {"nvds_add_classifier_meta_to_roi", run_nvds_add_classifier_meta_to_roi},
    {"nvds_add_display_meta_to_frame", run_nvds_add_display_meta_to_frame},
    {"nvds_add_frame_meta_to_batch", run_nvds_add_frame_meta_to_batch},
    {"nvds_add_label_info_meta_to_classifier", run_nvds_add_label_info_meta_to_classifier},
    {"nvds_add_obj_meta_to_frame", run_nvds_add_obj_meta_to_frame},
    {"nvds_add_user_meta_to_batch", run_nvds_add_user_meta_to_batch},
    {"nvds_add_user_meta_to_frame", run_nvds_add_user_meta_to_frame},
    {"nvds_add_user_meta_to_obj", run_nvds_add_user_meta_to_obj},
    {"nvds_add_user_meta_to_roi", run_nvds_add_user_meta_to_roi},
    {"nvds_batch_meta_copy_func", run_nvds_batch_meta_copy_func},
    {"nvds_batch_meta_release_func", run_nvds_batch_meta_release_func},
    {"nvds_clear_batch_user_meta_list", run_nvds_clear_batch_user_meta_list},
    {"nvds_clear_classifier_meta_list", run_nvds_clear_classifier_meta_list},
    {"nvds_clear_display_meta_list", run_nvds_clear_display_meta_list},
    {"nvds_clear_frame_meta_list", run_nvds_clear_frame_meta_list},
    {"nvds_clear_frame_user_meta_list", run_nvds_clear_frame_user_meta_list},
    {"nvds_clear_label_info_meta_list", run_nvds_clear_label_info_meta_list},
    {"nvds_clear_meta_list", run_nvds_clear_meta_list},
    {"nvds_clear_obj_meta_list", run_nvds_clear_obj_meta_list},
    {"nvds_clear_obj_user_meta_list", run_nvds_clear_obj_user_meta_list},
    {"nvds_copy_batch_user_meta_list", run_nvds_copy_batch_user_meta_list},
    {"nvds_copy_classification_list", run_nvds_copy_classification_list},
    {"nvds_copy_classifier_meta", run_nvds_copy_classifier_meta},
    {"nvds_copy_display_meta", run_nvds_copy_display_meta},
    {"nvds_copy_display_meta_list", run_nvds_copy_display_meta_list},
    {"nvds_copy_frame_meta", run_nvds_copy_frame_meta},
    {"nvds_copy_frame_meta_list", run_nvds_copy_frame_meta_list},
    {"nvds_copy_frame_user_meta_list", run_nvds_copy_frame_user_meta_list},
    {"nvds_copy_label_info_list", run_nvds_copy_label_info_list},
    {"nvds_copy_label_info_meta", run_nvds_copy_label_info_meta},
    {"nvds_copy_obj_meta", run_nvds_copy_obj_meta},
    {"nvds_copy_obj_meta_list", run_nvds_copy_obj_meta_list},
    {"nvds_copy_obj_user_meta_list", run_nvds_copy_obj_user_meta_list},
    {"nvds_create_batch_meta", run_nvds_create_batch_meta},
    {"nvds_dependencies_version_print", run_nvds_dependencies_version_print},
    {"nvds_destroy_batch_meta", run_nvds_destroy_batch_meta},
    {"nvds_get_current_metadata_info", run_nvds_get_current_metadata_info},
    {"nvds_get_nth_frame_meta", run_nvds_get_nth_frame_meta},
    {"nvds_get_user_meta_type", run_nvds_get_user_meta_type},
    {"nvds_release_meta_lock", run_nvds_release_meta_lock},
    {"nvds_remove_classifier_meta_from_obj", run_nvds_remove_classifier_meta_from_obj},
    {"nvds_remove_classifier_meta_from_roi", run_nvds_remove_classifier_meta_from_roi},
    {"nvds_remove_display_meta_from_frame", run_nvds_remove_display_meta_from_frame},
    {"nvds_remove_frame_meta_from_batch", run_nvds_remove_frame_meta_from_batch},
    {"nvds_remove_label_info_meta_from_classifier",
     run_nvds_remove_label_info_meta_from_classifier},
    {"nvds_remove_obj_meta_from_frame", run_nvds_remove_obj_meta_from_frame},
    {"nvds_remove_user_meta_from_batch", run_nvds_remove_user_meta_from_batch},
    {"nvds_remove_user_meta_from_frame", run_nvds_remove_user_meta_from_frame},
    {"nvds_remove_user_meta_from_object", run_nvds_remove_user_meta_from_object},
    {"nvds_remove_user_meta_from_roi", run_nvds_remove_user_meta_from_roi},
    {"nvds_version", run_nvds_version},
    {"nvds_version_print", run_nvds_version_print},
};
int main(int argc, char **argv)
{
    gst_init(NULL, NULL);
    if (argc == 2 && !strcmp(argv[1], "--list")) {
        for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); ++i)
            puts(entries[i].name);
        return 0;
    }
    if (argc != 3 && !perf_memory_requested(argc, argv))
        return 2;
    char *end;
    unsigned long n = strtoul(argv[2], &end, 10);
    if (*end || n < 1 || n > 4096)
        return 2;
    const struct entry *e = NULL;
    for (size_t i = 0; i < sizeof(entries) / sizeof(*entries); ++i)
        if (!strcmp(argv[1], entries[i].name))
            e = entries + i;
    if (!e)
        return 2;
    if (perf_memory_requested(argc, argv)) {
        PERF_MEMORY_PROFILE(e->name, n, dlsym(RTLD_DEFAULT, e->name), {
            struct fixture fixture;
            setup(&fixture, e->name);
            e->run(&fixture);
            validate(&fixture, e->name);
            cleanup(&fixture);
        });
        return 0;
    }
    struct fixture warm;
    setup(&warm, e->name);
    e->run(&warm);
    validate(&warm, e->name);
    cleanup(&warm);
    unsigned long repeats = perf_sampling_repeats(e->name);
    struct fixture *f = calloc(n, sizeof(*f));
    assert(f);
    for (size_t i = 0; i < n; ++i)
        setup(f + i, e->name);
    /* Batch timing uses one clock pair per window, so no overhead is
     * subtracted here; only the equal CPU warm-up is recorded. */
    const uint64_t warmed_ns = cpu_warm();
    uint64_t start = now();
    if (repeats > 1) {
        if (!strcmp(e->name, "nvds_version")) {
            for (size_t i = 0; i < n; ++i)
                for (unsigned long r = 0; r < repeats; ++r)
                    nvds_version(&f[i].major, &f[i].minor);
        }
        else {
            assert(!strcmp(e->name, "nvds_get_nth_frame_meta"));
            for (size_t i = 0; i < n; ++i)
                for (unsigned long r = 0; r < repeats; ++r)
                    f[i].acquired = nvds_get_nth_frame_meta(f[i].b->frame_meta_list, 0);
        }
    }
    else {
        for (size_t i = 0; i < n; ++i)
            e->run(f + i);
    }
    uint64_t elapsed = now() - start;
    for (size_t i = 0; i < n; ++i) {
        validate(f + i, e->name);
        cleanup(f + i);
    }
    free(f);
    Dl_info binding = {0};
    dladdr(dlsym(RTLD_DEFAULT, e->name), &binding);
    printf("BENCHMARK_JSON "
           "{\"symbol\":\"%s\",\"operations\":%lu,\"elapsed_ns\":%llu,\"valid\":true,\"module\":\"%"
           "s\",\"serial\":false,\"cpu_warmup_ns\":%llu",
           e->name, n * repeats, (unsigned long long)elapsed,
           binding.dli_fname ? binding.dli_fname : "", (unsigned long long)warmed_ns);
    perf_print_loaded_modules();
    puts("}");
    return 0;
}
