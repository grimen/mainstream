/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_meta — clean-room implementation of the NvDs metadata engine.
 * Contract: includes/nvdsmeta.h (frozen, NVIDIA Apache-2.0). Behavior model:
 * docs/research/contracts/META-MODEL.md. Permitted inputs only: that header,
 * Apache-2.0 call sites, public docs. Nothing derived from EULA binaries.
 *
 * Design notes (call-site derived semantics):
 *  - One NvDsMetaPool per meta type, owned by the batch. empty_list holds
 *    idle elements; full_list mirrors in-use elements. Counters track both.
 *  - acquire: reuse idle element (memset; display metas are cleared on
 *    release instead, for speed) or g_new0 (pool grows unbounded —
 *    META-MODEL §2.1 "never fails after batch creation").
 *  - base_meta.batch_meta is set at acquire: removal APIs resolve the owning
 *    pool through it (e.g. nvds_remove_obj_meta_from_frame gets no batch arg).
 *  - Defaults on acquire: memset(0) + object_id=UNTRACKED_OBJECT_ID for object
 *    metas (header: "UNTRACKED_OBJECT_ID indicates not tracked").
 *  - User metas: copy_func/release_func are invoked with the NvDsUserMeta *
 *    (Apache plugins: nvinfer, nvdsanalytics, nvtracker, metautils). copy_func
 *    returns a new *payload* assigned to dst->user_meta_data. Without copy_func
 *    the data pointer is shared; its release callback runs once after the
 *    last copied user meta retires.
 *  - nvds_copy_frame_meta deep-copies object/classifier/label/display/user
 *    lists, acquiring from the DESTINATION batch pools, remapping obj->parent
 *    to the copied instances (META-MODEL §2.4).
 *  - Nested heap on object/display/label (display_text, mask data,
 *    pResult_label) is g_free'd on pool return. font_name is not (literals).
 *  - ROI list APIs: always return the element to its batch pool via
 *    base_meta.batch_meta. Never g_free a pool meta.
 */
#include <string.h>
#include "nvdsmeta.h"

/* Large metadata blocks use libc's CPU-dispatched bulk operations. GCC's
 * baseline rep-stos/movs expansion is substantially slower for these blocks.
 * The volatile dispatch preserves libc selection without requiring ISA flags. */
static void *(*volatile meta_clear)(void *, int, size_t) = memset;
static void *(*volatile meta_copy)(void *, const void *, size_t) = memcpy;

/* ---------------------------------------------------------------- pools -- */

static NvDsMetaPool *pool_new(NvDsMetaType type, guint prealloc, guint element_size)
{
    NvDsMetaPool *p = g_new0(NvDsMetaPool, 1);
    p->meta_type = type;
    p->element_size = element_size;
    p->max_elements_in_pool = prealloc;
    for (guint i = 0; i < prealloc; i++) {
        gpointer el = g_malloc0(element_size);
        p->empty_list = g_list_prepend(p->empty_list, el);
        p->num_empty_elements++;
    }
    return p;
}

static void pool_free(NvDsMetaPool *p)
{
    for (GList *l = p->empty_list; l; l = l->next)
        g_free(l->data);
    for (GList *l = p->full_list; l; l = l->next)
        g_free(l->data);
    g_list_free(p->empty_list);
    g_list_free(p->full_list);
    g_free(p);
}

/* Acquire an element of `size`, typed via offsetof(base_field) trick avoided:
 * caller passes the pool and sizeof; meta_type/batch set by typed wrappers. */
static gpointer pool_acquire(NvDsMetaPool *pool, guint element_size)
{
    gpointer el;
    if (pool->empty_list) {
        el = pool->empty_list->data;
        GList *node = pool->empty_list;
        pool->empty_list = g_list_remove_link(pool->empty_list, node);
        node->next = pool->full_list;
        if (node->next)
            node->next->prev = node;
        pool->full_list = node;
        g_assert(pool->num_empty_elements > 0);
        pool->num_empty_elements--;
        /* Display records are fully reset on return, when their storage is
         * already hot from text cleanup. All other pools reset on acquire. */
        if (pool->meta_type != NVDS_DISPLAY_META)
            memset(el, 0, element_size);
    }
    else {
        el = g_malloc0(element_size);
        if (pool->max_elements_in_pool < G_MAXUINT)
            pool->max_elements_in_pool++; /* grew beyond initial */
        pool->full_list = g_list_prepend(pool->full_list, el);
    }
    pool->num_full_elements++;
    return el;
}

/* Return element to pool (unlink from full tracking). */
static void pool_release(NvDsMetaPool *pool, gpointer el)
{
    GList *node = g_list_find(pool->full_list, el);
    if (!node)
        return;
    if (pool->meta_type == NVDS_DISPLAY_META)
        meta_clear(el, 0, pool->element_size);
    pool->full_list = g_list_remove_link(pool->full_list, node);
    pool->num_full_elements--;
    node->next = pool->empty_list;
    if (node->next)
        node->next->prev = node;
    pool->empty_list = node;
    pool->num_empty_elements++;
}

/* A copy callback creates a separately owned payload.  Without one, copies
 * retain the same pointer, so track those meta instances outside the frozen
 * NvDsUserMeta ABI.  The last retiring instance invokes the callback once. */
typedef struct {
    guint refs;
    gpointer payload;
    NvDsMetaReleaseFunc release_func;
    gpointer user_data;
} SharedUserPayload;

G_LOCK_DEFINE_STATIC(shared_user_payloads);
static GHashTable *shared_user_payloads;

static void shared_user_payload_add(NvDsUserMeta *src, NvDsUserMeta *dst)
{
    G_LOCK(shared_user_payloads);
    if (!shared_user_payloads)
        shared_user_payloads = g_hash_table_new(g_direct_hash, g_direct_equal);
    SharedUserPayload *shared = g_hash_table_lookup(shared_user_payloads, src);
    if (!shared) {
        shared = g_new0(SharedUserPayload, 1);
        shared->refs = 1; /* original metadata */
        shared->payload = src->user_meta_data;
        shared->release_func = src->base_meta.release_func;
        shared->user_data = src->base_meta.uContext;
        g_hash_table_insert(shared_user_payloads, src, shared);
    }
    shared->refs++;
    g_hash_table_insert(shared_user_payloads, dst, shared);
    G_UNLOCK(shared_user_payloads);
}

static gboolean shared_user_payload_retire(NvDsUserMeta *um)
{
    SharedUserPayload *shared;
    gboolean last = FALSE;
    G_LOCK(shared_user_payloads);
    shared = shared_user_payloads ? g_hash_table_lookup(shared_user_payloads, um) : NULL;
    if (shared) {
        g_hash_table_remove(shared_user_payloads, um);
        last = --shared->refs == 0;
        if (g_hash_table_size(shared_user_payloads) == 0) {
            g_hash_table_destroy(shared_user_payloads);
            shared_user_payloads = NULL;
        }
    }
    G_UNLOCK(shared_user_payloads);
    if (!shared)
        return FALSE;
    if (last) {
        /* The callback receives a live NvDsUserMeta and the shared payload. */
        um->user_meta_data = shared->payload;
        shared->release_func(um, shared->user_data);
        g_free(shared);
    }
    return TRUE;
}

/* Apache plugins (nvdsanalytics, nvtracker, metautils) cast `data` to
 * NvDsUserMeta * and return/free the payload via user_meta_data. */
static void user_meta_retire(NvDsBatchMeta *b, NvDsUserMeta *um)
{
    if (!b)
        return;
    if (!shared_user_payload_retire(um) && um->base_meta.release_func)
        um->base_meta.release_func(um, um->base_meta.uContext);
    um->user_meta_data = NULL;
    pool_release(b->user_meta_pool, um);
}

static void obj_meta_retire(NvDsBatchMeta *b, NvDsObjectMeta *o)
{
    g_free(o->text_params.display_text);
    o->text_params.display_text = NULL;
    g_free(o->mask_params.data);
    o->mask_params.data = NULL;
    o->mask_params.size = 0;
    pool_release(b->obj_meta_pool, o);
}

static void display_meta_retire(NvDsBatchMeta *b, NvDsDisplayMeta *d)
{
    for (guint i = 0; i < MAX_ELEMENTS_IN_DISPLAY_META; i++) {
        g_free(d->text_params[i].display_text);
        d->text_params[i].display_text = NULL;
    }
    pool_release(b->display_meta_pool, d);
}

static void label_info_retire(NvDsBatchMeta *b, NvDsLabelInfo *li)
{
    g_free(li->pResult_label);
    li->pResult_label = NULL;
    pool_release(b->label_info_meta_pool, li);
}

/* ------------------------------------------------------- batch lifecycle -- */

NvDsBatchMeta *nvds_create_batch_meta(guint max_batch_size)
{
    NvDsBatchMeta *b = g_new0(NvDsBatchMeta, 1);
    b->base_meta.meta_type = NVDS_BATCH_META;
    b->max_frames_in_batch = max_batch_size;
    b->frame_meta_pool = pool_new(NVDS_FRAME_META, max_batch_size, sizeof(NvDsFrameMeta));
    b->obj_meta_pool = pool_new(NVDS_OBJ_META, 0, sizeof(NvDsObjectMeta));
    b->classifier_meta_pool = pool_new(NVDS_CLASSIFIER_META, 0, sizeof(NvDsClassifierMeta));
    b->display_meta_pool = pool_new(NVDS_DISPLAY_META, MIN(max_batch_size, G_MAXUINT / 2) * 2,
                                    sizeof(NvDsDisplayMeta));
    b->user_meta_pool = pool_new(NVDS_USER_META, 0, sizeof(NvDsUserMeta));
    b->label_info_meta_pool = pool_new(NVDS_LABEL_INFO_META, 0, sizeof(NvDsLabelInfo));
    g_rec_mutex_init(&b->meta_mutex);
    return b;
}

gboolean nvds_destroy_batch_meta(NvDsBatchMeta *batch_meta)
{
    if (!batch_meta)
        return FALSE;
    /* clear everything in use (invokes user release funcs) */
    nvds_clear_frame_meta_list(batch_meta, batch_meta->frame_meta_list);
    batch_meta->frame_meta_list = NULL;
    nvds_clear_batch_user_meta_list(batch_meta, batch_meta->batch_user_meta_list);
    batch_meta->batch_user_meta_list = NULL;
    pool_free(batch_meta->frame_meta_pool);
    pool_free(batch_meta->obj_meta_pool);
    pool_free(batch_meta->classifier_meta_pool);
    pool_free(batch_meta->display_meta_pool);
    pool_free(batch_meta->user_meta_pool);
    pool_free(batch_meta->label_info_meta_pool);
    g_rec_mutex_clear(&batch_meta->meta_mutex);
    g_free(batch_meta);
    return TRUE;
}

void nvds_acquire_meta_lock(NvDsBatchMeta *batch_meta)
{
    g_rec_mutex_lock(&batch_meta->meta_mutex);
}

void nvds_release_meta_lock(NvDsBatchMeta *batch_meta)
{
    g_rec_mutex_unlock(&batch_meta->meta_mutex);
}

/* ------------------------------------------------------------ acquire API */

NvDsFrameMeta *nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsFrameMeta *m = pool_acquire(batch_meta->frame_meta_pool, sizeof(NvDsFrameMeta));
    m->base_meta.meta_type = NVDS_FRAME_META;
    m->base_meta.batch_meta = batch_meta;
    return m;
}

NvDsObjectMeta *nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsObjectMeta *m = pool_acquire(batch_meta->obj_meta_pool, sizeof(NvDsObjectMeta));
    m->base_meta.meta_type = NVDS_OBJ_META;
    m->base_meta.batch_meta = batch_meta;
    m->object_id = UNTRACKED_OBJECT_ID;
    return m;
}

NvDsClassifierMeta *nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsClassifierMeta *m =
        pool_acquire(batch_meta->classifier_meta_pool, sizeof(NvDsClassifierMeta));
    m->base_meta.meta_type = NVDS_CLASSIFIER_META;
    m->base_meta.batch_meta = batch_meta;
    return m;
}

NvDsDisplayMeta *nvds_acquire_display_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsDisplayMeta *m = pool_acquire(batch_meta->display_meta_pool, sizeof(NvDsDisplayMeta));
    m->base_meta.meta_type = NVDS_DISPLAY_META;
    m->base_meta.batch_meta = batch_meta;
    return m;
}

NvDsUserMeta *nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsUserMeta *m = pool_acquire(batch_meta->user_meta_pool, sizeof(NvDsUserMeta));
    m->base_meta.meta_type = NVDS_USER_META;
    m->base_meta.batch_meta = batch_meta;
    return m;
}

NvDsLabelInfo *nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    NvDsLabelInfo *m = pool_acquire(batch_meta->label_info_meta_pool, sizeof(NvDsLabelInfo));
    m->base_meta.meta_type = NVDS_LABEL_INFO_META;
    m->base_meta.batch_meta = batch_meta;
    return m;
}

/* ---------------------------------------------------------- add/remove API */

void nvds_add_frame_meta_to_batch(NvDsBatchMeta *batch_meta, NvDsFrameMeta *frame_meta)
{
    batch_meta->frame_meta_list = g_list_append(batch_meta->frame_meta_list, frame_meta);
    batch_meta->num_frames_in_batch++;
}

void nvds_remove_frame_meta_from_batch(NvDsBatchMeta *batch_meta, NvDsFrameMeta *frame_meta)
{
    /* releasing a frame releases its subtree back to the pools */
    nvds_clear_obj_meta_list(frame_meta, frame_meta->obj_meta_list);
    frame_meta->obj_meta_list = NULL;
    nvds_clear_display_meta_list(frame_meta, frame_meta->display_meta_list);
    frame_meta->display_meta_list = NULL;
    nvds_clear_frame_user_meta_list(frame_meta, frame_meta->frame_user_meta_list);
    frame_meta->frame_user_meta_list = NULL;
    batch_meta->frame_meta_list = g_list_remove(batch_meta->frame_meta_list, frame_meta);
    if (batch_meta->num_frames_in_batch > 0)
        batch_meta->num_frames_in_batch--;
    pool_release(batch_meta->frame_meta_pool, frame_meta);
}

void nvds_add_obj_meta_to_frame(NvDsFrameMeta *frame_meta, NvDsObjectMeta *obj_meta,
                                NvDsObjectMeta *obj_parent)
{
    obj_meta->parent = obj_parent;
    frame_meta->obj_meta_list = g_list_append(frame_meta->obj_meta_list, obj_meta);
    frame_meta->num_obj_meta++;
}

void nvds_remove_obj_meta_from_frame(NvDsFrameMeta *frame_meta, NvDsObjectMeta *obj_meta)
{
    NvDsBatchMeta *b = frame_meta->base_meta.batch_meta;
    nvds_clear_classifier_meta_list(obj_meta, obj_meta->classifier_meta_list);
    obj_meta->classifier_meta_list = NULL;
    nvds_clear_obj_user_meta_list(obj_meta, obj_meta->obj_user_meta_list);
    obj_meta->obj_user_meta_list = NULL;
    frame_meta->obj_meta_list = g_list_remove(frame_meta->obj_meta_list, obj_meta);
    if (frame_meta->num_obj_meta > 0)
        frame_meta->num_obj_meta--;
    obj_meta_retire(b, obj_meta);
}

void nvds_add_classifier_meta_to_object(NvDsObjectMeta *obj_meta,
                                        NvDsClassifierMeta *classifier_meta)
{
    obj_meta->classifier_meta_list = g_list_append(obj_meta->classifier_meta_list, classifier_meta);
}

void nvds_remove_classifier_meta_from_obj(NvDsObjectMeta *obj_meta,
                                          NvDsClassifierMeta *classifier_meta)
{
    NvDsBatchMeta *b = obj_meta->base_meta.batch_meta;
    nvds_clear_label_info_meta_list(classifier_meta, classifier_meta->label_info_list);
    classifier_meta->label_info_list = NULL;
    obj_meta->classifier_meta_list = g_list_remove(obj_meta->classifier_meta_list, classifier_meta);
    pool_release(b->classifier_meta_pool, classifier_meta);
}

void nvds_add_classifier_meta_to_roi(NvDsRoiMeta *roi_meta, NvDsClassifierMeta *classifier_meta)
{
    roi_meta->classifier_meta_list = g_list_append(roi_meta->classifier_meta_list, classifier_meta);
}

void nvds_remove_classifier_meta_from_roi(NvDsRoiMeta *roi_meta,
                                          NvDsClassifierMeta *classifier_meta)
{
    nvds_clear_label_info_meta_list(classifier_meta, classifier_meta->label_info_list);
    classifier_meta->label_info_list = NULL;
    roi_meta->classifier_meta_list = g_list_remove(roi_meta->classifier_meta_list, classifier_meta);
    if (classifier_meta->base_meta.batch_meta)
        pool_release(classifier_meta->base_meta.batch_meta->classifier_meta_pool, classifier_meta);
}

void nvds_add_display_meta_to_frame(NvDsFrameMeta *frame_meta, NvDsDisplayMeta *display_meta)
{
    frame_meta->display_meta_list = g_list_append(frame_meta->display_meta_list, display_meta);
}

void nvds_remove_display_meta_from_frame(NvDsFrameMeta *frame_meta, NvDsDisplayMeta *display_meta)
{
    NvDsBatchMeta *b = frame_meta->base_meta.batch_meta;
    frame_meta->display_meta_list = g_list_remove(frame_meta->display_meta_list, display_meta);
    display_meta_retire(b, display_meta);
}

void nvds_add_label_info_meta_to_classifier(NvDsClassifierMeta *classifier_meta,
                                            NvDsLabelInfo *label_info_meta)
{
    classifier_meta->label_info_list =
        g_list_append(classifier_meta->label_info_list, label_info_meta);
    classifier_meta->num_labels++;
}

void nvds_remove_label_info_meta_from_classifier(NvDsClassifierMeta *classifier_meta,
                                                 NvDsLabelInfo *label_info_meta)
{
    NvDsBatchMeta *b = classifier_meta->base_meta.batch_meta;
    classifier_meta->label_info_list =
        g_list_remove(classifier_meta->label_info_list, label_info_meta);
    if (classifier_meta->num_labels > 0)
        classifier_meta->num_labels--;
    label_info_retire(b, label_info_meta);
}

void nvds_add_user_meta_to_batch(NvDsBatchMeta *batch_meta, NvDsUserMeta *user_meta)
{
    batch_meta->batch_user_meta_list = g_list_append(batch_meta->batch_user_meta_list, user_meta);
}
void nvds_remove_user_meta_from_batch(NvDsBatchMeta *batch_meta, NvDsUserMeta *user_meta)
{
    batch_meta->batch_user_meta_list = g_list_remove(batch_meta->batch_user_meta_list, user_meta);
    user_meta_retire(batch_meta, user_meta);
}

void nvds_add_user_meta_to_frame(NvDsFrameMeta *frame_meta, NvDsUserMeta *user_meta)
{
    frame_meta->frame_user_meta_list = g_list_append(frame_meta->frame_user_meta_list, user_meta);
}
void nvds_remove_user_meta_from_frame(NvDsFrameMeta *frame_meta, NvDsUserMeta *user_meta)
{
    frame_meta->frame_user_meta_list = g_list_remove(frame_meta->frame_user_meta_list, user_meta);
    user_meta_retire(frame_meta->base_meta.batch_meta, user_meta);
}

void nvds_add_user_meta_to_obj(NvDsObjectMeta *obj_meta, NvDsUserMeta *user_meta)
{
    obj_meta->obj_user_meta_list = g_list_append(obj_meta->obj_user_meta_list, user_meta);
}
void nvds_remove_user_meta_from_object(NvDsObjectMeta *obj_meta, NvDsUserMeta *user_meta)
{
    obj_meta->obj_user_meta_list = g_list_remove(obj_meta->obj_user_meta_list, user_meta);
    user_meta_retire(obj_meta->base_meta.batch_meta, user_meta);
}

void nvds_add_user_meta_to_roi(NvDsRoiMeta *roi_meta, NvDsUserMeta *user_meta)
{
    roi_meta->roi_user_meta_list = g_list_append(roi_meta->roi_user_meta_list, user_meta);
}
void nvds_remove_user_meta_from_roi(NvDsRoiMeta *roi_meta, NvDsUserMeta *user_meta)
{
    roi_meta->roi_user_meta_list = g_list_remove(roi_meta->roi_user_meta_list, user_meta);
    user_meta_retire(user_meta->base_meta.batch_meta, user_meta);
}

/* ------------------------------------------------------------ clear API -- */

static NvDsMetaList *clear_list_to_pool(GList *list, NvDsMetaPool *pool)
{
    for (GList *l = list; l; l = l->next)
        pool_release(pool, l->data);
    g_list_free(list);
    return NULL;
}

NvDsMetaList *nvds_clear_meta_list(NvDsBatchMeta *batch_meta, NvDsMetaList *meta_list,
                                   NvDsMetaPool *meta_pool)
{
    (void)batch_meta;
    return clear_list_to_pool(meta_list, meta_pool);
}

void nvds_clear_frame_meta_list(NvDsBatchMeta *batch_meta, NvDsFrameMetaList *meta_list)
{
    if (batch_meta && batch_meta->frame_meta_list == (GList *)meta_list)
        batch_meta->frame_meta_list = NULL;
    for (GList *l = meta_list; l; l = l->next) {
        NvDsFrameMeta *f = l->data;
        nvds_clear_obj_meta_list(f, f->obj_meta_list);
        f->obj_meta_list = NULL;
        nvds_clear_display_meta_list(f, f->display_meta_list);
        f->display_meta_list = NULL;
        nvds_clear_frame_user_meta_list(f, f->frame_user_meta_list);
        f->frame_user_meta_list = NULL;
        pool_release(batch_meta->frame_meta_pool, f);
        if (batch_meta->num_frames_in_batch > 0)
            batch_meta->num_frames_in_batch--;
    }
    g_list_free(meta_list);
}

void nvds_clear_obj_meta_list(NvDsFrameMeta *frame_meta, NvDsObjectMetaList *meta_list)
{
    if (frame_meta->obj_meta_list == (GList *)meta_list)
        frame_meta->obj_meta_list = NULL;
    NvDsBatchMeta *b = frame_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next) {
        NvDsObjectMeta *o = l->data;
        nvds_clear_classifier_meta_list(o, o->classifier_meta_list);
        o->classifier_meta_list = NULL;
        nvds_clear_obj_user_meta_list(o, o->obj_user_meta_list);
        o->obj_user_meta_list = NULL;
        obj_meta_retire(b, o);
        if (frame_meta->num_obj_meta > 0)
            frame_meta->num_obj_meta--;
    }
    g_list_free(meta_list);
}

void nvds_clear_classifier_meta_list(NvDsObjectMeta *obj_meta, NvDsClassifierMetaList *meta_list)
{
    if (obj_meta->classifier_meta_list == (GList *)meta_list)
        obj_meta->classifier_meta_list = NULL;
    NvDsBatchMeta *b = obj_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next) {
        NvDsClassifierMeta *c = l->data;
        nvds_clear_label_info_meta_list(c, c->label_info_list);
        c->label_info_list = NULL;
        pool_release(b->classifier_meta_pool, c);
    }
    g_list_free(meta_list);
}

void nvds_clear_label_info_meta_list(NvDsClassifierMeta *classifier_meta,
                                     NvDsLabelInfoList *meta_list)
{
    if (classifier_meta->label_info_list == (GList *)meta_list)
        classifier_meta->label_info_list = NULL;
    NvDsBatchMeta *b = classifier_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next)
        label_info_retire(b, l->data);
    g_list_free(meta_list);
}

void nvds_clear_display_meta_list(NvDsFrameMeta *frame_meta, NvDisplayMetaList *meta_list)
{
    if (frame_meta->display_meta_list == (GList *)meta_list)
        frame_meta->display_meta_list = NULL;
    NvDsBatchMeta *b = frame_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next)
        display_meta_retire(b, l->data);
    g_list_free(meta_list);
}

void nvds_clear_batch_user_meta_list(NvDsBatchMeta *batch_meta, NvDsUserMetaList *meta_list)
{
    if (batch_meta->batch_user_meta_list == (GList *)meta_list)
        batch_meta->batch_user_meta_list = NULL;
    for (GList *l = meta_list; l; l = l->next)
        user_meta_retire(batch_meta, l->data);
    g_list_free(meta_list);
}

void nvds_clear_frame_user_meta_list(NvDsFrameMeta *frame_meta, NvDsUserMetaList *meta_list)
{
    if (frame_meta->frame_user_meta_list == (GList *)meta_list)
        frame_meta->frame_user_meta_list = NULL;
    NvDsBatchMeta *b = frame_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next)
        user_meta_retire(b, l->data);
    g_list_free(meta_list);
}

void nvds_clear_obj_user_meta_list(NvDsObjectMeta *object_meta, NvDsUserMetaList *meta_list)
{
    if (object_meta->obj_user_meta_list == (GList *)meta_list)
        object_meta->obj_user_meta_list = NULL;
    NvDsBatchMeta *b = object_meta->base_meta.batch_meta;
    for (GList *l = meta_list; l; l = l->next)
        user_meta_retire(b, l->data);
    g_list_free(meta_list);
}

/* ------------------------------------------------------------- copy API -- */

static void copy_text_params(NvOSD_TextParams *dst, const NvOSD_TextParams *src, guint n)
{
    for (guint i = 0; i < n; i++) {
        if (src[i].display_text)
            dst[i].display_text = g_strdup(src[i].display_text);
    }
}

static void copy_mask_params(NvOSD_MaskParams *dst, const NvOSD_MaskParams *src)
{
    if (src->data && src->size > 0) {
        dst->data = g_malloc(src->size);
        memcpy(dst->data, src->data, src->size);
    }
}

static NvDsUserMeta *copy_user_meta(NvDsUserMeta *src, NvDsBatchMeta *dst_batch)
{
    NvDsUserMeta *d = nvds_acquire_user_meta_from_pool(dst_batch);
    d->base_meta.copy_func = src->base_meta.copy_func;
    d->base_meta.release_func = src->base_meta.release_func;
    d->base_meta.uContext = src->base_meta.uContext;
    d->base_meta.meta_type = src->base_meta.meta_type;
    if (src->base_meta.copy_func)
        d->user_meta_data = src->base_meta.copy_func(src, src->base_meta.uContext);
    else {
        d->user_meta_data = src->user_meta_data;
        if (src->base_meta.release_func && src->user_meta_data)
            shared_user_payload_add(src, d);
    }
    return d;
}

void nvds_copy_label_info_meta(NvDsLabelInfo *src, NvDsLabelInfo *dst)
{
    NvDsBaseMeta db = dst->base_meta;
    *dst = *src;
    dst->base_meta = db;
    if (src->pResult_label)
        dst->pResult_label = g_strdup(src->pResult_label);
}

void nvds_copy_classifier_meta(NvDsClassifierMeta *src, NvDsClassifierMeta *dst)
{
    NvDsBaseMeta db = dst->base_meta;
    NvDsLabelInfoList *dl = dst->label_info_list;
    *dst = *src;
    dst->base_meta = db;
    dst->label_info_list = dl; /* lists copied by list-level APIs */
}

void nvds_copy_display_meta(NvDsDisplayMeta *src, NvDsDisplayMeta *dst)
{
    NvDsBaseMeta db = dst->base_meta;
    meta_copy(dst, src, sizeof(*dst));
    dst->base_meta = db;
    copy_text_params(dst->text_params, src->text_params, MAX_ELEMENTS_IN_DISPLAY_META);
}

void nvds_copy_obj_meta(NvDsObjectMeta *src, NvDsObjectMeta *dst)
{
    NvDsBaseMeta db = dst->base_meta;
    NvDsClassifierMetaList *cl = dst->classifier_meta_list;
    NvDsUserMetaList *ul = dst->obj_user_meta_list;
    *dst = *src; /* scalars + embedded POD structs + src->parent */
    dst->base_meta = db;
    dst->classifier_meta_list = cl; /* lists copied separately (list-level APIs) */
    dst->obj_user_meta_list = ul;
    /* parent: src pointer retained; frame-level copy remaps it to the copied instance */
    copy_text_params(&dst->text_params, &src->text_params, 1);
    copy_mask_params(&dst->mask_params, &src->mask_params);
}

void nvds_copy_frame_meta(NvDsFrameMeta *src, NvDsFrameMeta *dst)
{
    NvDsBaseMeta db = dst->base_meta;
    NvDsObjectMetaList *ol = dst->obj_meta_list;
    NvDisplayMetaList *dl = dst->display_meta_list;
    NvDsUserMetaList *ul = dst->frame_user_meta_list;
    *dst = *src;
    dst->base_meta = db;
    dst->obj_meta_list = ol;
    dst->display_meta_list = dl;
    dst->frame_user_meta_list = ul;

    NvDsBatchMeta *b = dst->base_meta.batch_meta;

    /* objects: copy all first (keep old->new map), then remap parents */
    gboolean has_parents = FALSE;
    for (GList *l = src->obj_meta_list; l; l = l->next)
        if (((NvDsObjectMeta *)l->data)->parent) {
            has_parents = TRUE;
            break;
        }
    GHashTable *map = has_parents ? g_hash_table_new(NULL, NULL) : NULL;
    for (GList *l = src->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *so = l->data;
        NvDsObjectMeta *do_ = nvds_acquire_obj_meta_from_pool(b);
        nvds_copy_obj_meta(so, do_);
        do_->obj_user_meta_list = NULL;
        do_->classifier_meta_list = NULL;
        dst->obj_meta_list = g_list_append(dst->obj_meta_list, do_);
        if (map)
            g_hash_table_insert(map, so, do_);
        /* classifier chain */
        for (GList *cl = so->classifier_meta_list; cl; cl = cl->next) {
            NvDsClassifierMeta *sc = cl->data;
            NvDsClassifierMeta *dc = nvds_acquire_classifier_meta_from_pool(b);
            nvds_copy_classifier_meta(sc, dc);
            dc->label_info_list = NULL;
            do_->classifier_meta_list = g_list_append(do_->classifier_meta_list, dc);
            for (GList *ll = sc->label_info_list; ll; ll = ll->next) {
                NvDsLabelInfo *sl = ll->data;
                NvDsLabelInfo *dli = nvds_acquire_label_info_meta_from_pool(b);
                nvds_copy_label_info_meta(sl, dli);
                dc->label_info_list = g_list_append(dc->label_info_list, dli);
            }
        }
        /* object user metas */
        for (GList *ul2 = so->obj_user_meta_list; ul2; ul2 = ul2->next)
            do_->obj_user_meta_list =
                g_list_append(do_->obj_user_meta_list, copy_user_meta(ul2->data, b));
    }
    for (GList *l = dst->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = l->data;
        if (o->parent && map)
            o->parent = g_hash_table_lookup(map, o->parent);
    }
    if (map)
        g_hash_table_destroy(map);

    /* display metas */
    for (GList *l = src->display_meta_list; l; l = l->next) {
        NvDsDisplayMeta *sd = l->data;
        NvDsDisplayMeta *dd = nvds_acquire_display_meta_from_pool(b);
        nvds_copy_display_meta(sd, dd);
        dst->display_meta_list = g_list_append(dst->display_meta_list, dd);
    }
    /* frame user metas */
    for (GList *l = src->frame_user_meta_list; l; l = l->next)
        dst->frame_user_meta_list =
            g_list_append(dst->frame_user_meta_list, copy_user_meta(l->data, b));
}

/* list-level copies into destination containers */
void nvds_copy_batch_user_meta_list(NvDsUserMetaList *src, NvDsBatchMeta *dst_batch)
{
    for (GList *l = src; l; l = l->next)
        dst_batch->batch_user_meta_list =
            g_list_append(dst_batch->batch_user_meta_list, copy_user_meta(l->data, dst_batch));
}
void nvds_copy_frame_user_meta_list(NvDsUserMetaList *src, NvDsFrameMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    for (GList *l = src; l; l = l->next)
        dst->frame_user_meta_list =
            g_list_append(dst->frame_user_meta_list, copy_user_meta(l->data, b));
}
void nvds_copy_obj_user_meta_list(NvDsUserMetaList *src, NvDsObjectMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    for (GList *l = src; l; l = l->next)
        dst->obj_user_meta_list =
            g_list_append(dst->obj_user_meta_list, copy_user_meta(l->data, b));
}
void nvds_copy_display_meta_list(NvDisplayMetaList *src, NvDsFrameMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    for (GList *l = src; l; l = l->next) {
        NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
        nvds_copy_display_meta(l->data, d);
        dst->display_meta_list = g_list_append(dst->display_meta_list, d);
    }
}
void nvds_copy_frame_meta_list(NvDsFrameMetaList *src, NvDsBatchMeta *dst_batch)
{
    for (GList *l = src; l; l = l->next) {
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(dst_batch);
        nvds_add_frame_meta_to_batch(dst_batch, f);
        nvds_copy_frame_meta(l->data, f);
    }
}
void nvds_copy_obj_meta_list(NvDsObjectMetaList *src, NvDsFrameMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    gboolean has_parents = FALSE;
    for (GList *l = src; l; l = l->next)
        if (((NvDsObjectMeta *)l->data)->parent) {
            has_parents = TRUE;
            break;
        }
    GHashTable *map = has_parents ? g_hash_table_new(NULL, NULL) : NULL;
    GList *copied = NULL;
    for (GList *l = src; l; l = l->next) {
        NvDsObjectMeta *so = l->data;
        NvDsObjectMeta *do_ = nvds_acquire_obj_meta_from_pool(b);
        nvds_copy_obj_meta(so, do_);
        do_->obj_user_meta_list = NULL;
        do_->classifier_meta_list = NULL;
        dst->obj_meta_list = g_list_append(dst->obj_meta_list, do_);
        dst->num_obj_meta++;
        if (map)
            g_hash_table_insert(map, so, do_);
        copied = g_list_prepend(copied, do_);
        for (GList *cl = so->classifier_meta_list; cl; cl = cl->next) {
            NvDsClassifierMeta *sc = cl->data;
            NvDsClassifierMeta *dc = nvds_acquire_classifier_meta_from_pool(b);
            nvds_copy_classifier_meta(sc, dc);
            dc->label_info_list = NULL;
            do_->classifier_meta_list = g_list_append(do_->classifier_meta_list, dc);
            nvds_copy_label_info_list(sc->label_info_list, dc);
        }
        for (GList *ul = so->obj_user_meta_list; ul; ul = ul->next)
            do_->obj_user_meta_list =
                g_list_append(do_->obj_user_meta_list, copy_user_meta(ul->data, b));
    }
    for (GList *l = copied; l; l = l->next) {
        NvDsObjectMeta *o = l->data;
        if (o->parent && map)
            o->parent = g_hash_table_lookup(map, o->parent);
    }
    g_list_free(copied);
    if (map)
        g_hash_table_destroy(map);
}
void nvds_copy_classification_list(NvDsClassifierMetaList *src, NvDsObjectMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    for (GList *l = src; l; l = l->next) {
        NvDsClassifierMeta *sc = l->data;
        NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
        nvds_copy_classifier_meta(sc, c);
        c->label_info_list = NULL;
        dst->classifier_meta_list = g_list_append(dst->classifier_meta_list, c);
        nvds_copy_label_info_list(sc->label_info_list, c);
    }
}
void nvds_copy_label_info_list(NvDsLabelInfoList *src, NvDsClassifierMeta *dst)
{
    NvDsBatchMeta *b = dst->base_meta.batch_meta;
    guint n = 0;
    for (GList *l = src; l; l = l->next) {
        NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(b);
        nvds_copy_label_info_meta(l->data, li);
        dst->label_info_list = g_list_append(dst->label_info_list, li);
        n++;
    }
    dst->num_labels = n;
}

/* ------------------------------------------------- batch copy entry pts -- */

gpointer nvds_batch_meta_copy_func(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsBatchMeta *src = data;
    NvDsBatchMeta *dst = nvds_create_batch_meta(src->max_frames_in_batch);
    memcpy(dst->misc_batch_info, src->misc_batch_info, sizeof(src->misc_batch_info));
    nvds_copy_frame_meta_list(src->frame_meta_list, dst);
    nvds_copy_batch_user_meta_list(src->batch_user_meta_list, dst);
    return dst;
}

void nvds_batch_meta_release_func(gpointer data, gpointer user_data)
{
    (void)user_data;
    nvds_destroy_batch_meta(data);
}

/* ------------------------------------------------------------ misc API --- */

NvDsFrameMeta *nvds_get_nth_frame_meta(NvDsFrameMetaList *frame_meta_list, guint index)
{
    return (NvDsFrameMeta *)g_list_nth_data(frame_meta_list, index);
}

NvDsMetaType nvds_get_user_meta_type(gchar *meta_descriptor)
{
    static GRecMutex reg_lock;
    static GHashTable *registry = NULL;
    static NvDsMetaType next_type = NVDS_START_USER_META;
    static gboolean reg_init = FALSE;
    g_rec_mutex_lock(&reg_lock);
    if (!reg_init) {
        registry = g_hash_table_new(g_str_hash, g_str_equal);
        reg_init = TRUE;
    }
    gpointer val = g_hash_table_lookup(registry, meta_descriptor);
    NvDsMetaType t;
    if (val == NULL) {
        t = next_type++;
        g_hash_table_insert(registry, g_strdup(meta_descriptor), GINT_TO_POINTER(t));
    }
    else {
        t = (NvDsMetaType)GPOINTER_TO_INT(val);
    }
    g_rec_mutex_unlock(&reg_lock);
    return t;
}

gboolean nvds_get_current_metadata_info(NvDsBatchMeta *batch_meta)
{
    if (!batch_meta)
        return FALSE;
    g_print("BatchMeta: frames=%u/%u\n", batch_meta->num_frames_in_batch,
            batch_meta->max_frames_in_batch);
    for (GList *l = batch_meta->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = l->data;
        g_print("  FrameMeta source=%u frame=%d objs=%u\n", f->source_id, f->frame_num,
                f->num_obj_meta);
    }
    return TRUE;
}
