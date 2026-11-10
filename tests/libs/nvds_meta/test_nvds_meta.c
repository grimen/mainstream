/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Conformance tests for libnvds_meta (packet A1).
 * Derived from the frozen contract includes/nvdsmeta.h + docs/research/contracts/META-MODEL.md
 * BEFORE implementation — these are the executable spec. No framework: zero deps beyond glib. */
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>
#include "nvdsmeta.h"
#include "nvds_version.h"

static int g_fail = 0;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- ABI invariants (compile-time; layout truth = the header itself) ---- */
_Static_assert(offsetof(NvDsBatchMeta, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsFrameMeta, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsObjectMeta, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsClassifierMeta, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsLabelInfo, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsDisplayMeta, base_meta) == 0, "base_meta first");
_Static_assert(offsetof(NvDsUserMeta, base_meta) == 0, "base_meta first");
_Static_assert(MAX_LABEL_SIZE == 128, "label size is ABI");
_Static_assert(MAX_ELEMENTS_IN_DISPLAY_META == 16, "display array size is ABI");
_Static_assert(MAX_USER_FIELDS == 4 && MAX_RESERVED_FIELDS == 4, "field arrays are ABI");
_Static_assert(offsetof(NvDsUserMeta, user_meta_data) > 0, "user data after base");

/* Apache convention: copy/release receive NvDsUserMeta *; copy returns payload. */
static int g_copy_calls = 0, g_release_calls = 0;
static int g_copy_saw_user_meta = 0, g_release_saw_user_meta = 0;
static gpointer track_copy(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    g_copy_calls++;
    if (um && um->user_meta_data)
        g_copy_saw_user_meta++;
    if (!um || !um->user_meta_data)
        return NULL;
    return g_strdup((const gchar *)um->user_meta_data);
}
static void track_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    g_release_calls++;
    if (um)
        g_release_saw_user_meta++;
    if (!um)
        return;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

/* ---- T1 batch lifecycle ---- */
static void test_batch_create_destroy(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(4);
    CHECK(b != NULL, "batch created");
    CHECK(b->max_frames_in_batch == 4, "max_frames_in_batch set");
    CHECK(b->num_frames_in_batch == 0, "empty batch");
    CHECK(b->frame_meta_pool && b->obj_meta_pool && b->classifier_meta_pool &&
              b->display_meta_pool && b->user_meta_pool && b->label_info_meta_pool,
          "all six pools initialized");
    CHECK(b->frame_meta_list == NULL && b->batch_user_meta_list == NULL, "lists empty");
    CHECK(nvds_destroy_batch_meta(b) == TRUE, "destroy clean batch");
}

/* ---- T2 acquire: zeroed + documented defaults ---- */
static void test_acquire_defaults(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(2);
    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    CHECK(o != NULL, "obj acquired");
    CHECK(o->object_id == UNTRACKED_OBJECT_ID, "object_id defaults UNTRACKED (header doc)");
    CHECK(o->unique_component_id == 0 && o->class_id == 0, "zeroed on acquire");
    CHECK(o->classifier_meta_list == NULL && o->obj_user_meta_list == NULL, "lists zeroed");
    CHECK(o->obj_label[0] == '\0', "label zeroed");
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
    CHECK(d && d->num_rects == 0 && d->num_labels == 0, "display counts zeroed");
    NvDsLabelInfo *l = nvds_acquire_label_info_meta_from_pool(b);
    CHECK(l && l->pResult_label == NULL, "pResult_label NULL");
    nvds_destroy_batch_meta(b);
}

/* ---- T3 pool growth + T4 release-reuse ---- */
static void test_pool_growth_and_reuse(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    CHECK(f != NULL, "first frame acquire");
    /* grow: acquire beyond max_batch_size must not fail (META-MODEL §2.1) */
    NvDsFrameMeta *f2 = nvds_acquire_frame_meta_from_pool(b);
    CHECK(f2 != NULL && f2 != f, "pool grows beyond max_batch_size");
    nvds_add_frame_meta_to_batch(b, f);
    nvds_remove_frame_meta_from_batch(b, f);
    NvDsFrameMeta *f3 = nvds_acquire_frame_meta_from_pool(b);
    CHECK(f3 == f, "released element is reused from pool");
    nvds_destroy_batch_meta(b);
}

/* ---- T5 graph add/remove + counters ---- */
static NvDsBatchMeta *build_graph(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(2);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    f->source_id = 7;
    f->frame_num = 42;
    nvds_add_frame_meta_to_batch(b, f);
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(b);
    nvds_add_obj_meta_to_frame(f, parent, NULL);
    NvDsObjectMeta *child = nvds_acquire_obj_meta_from_pool(b);
    nvds_add_obj_meta_to_frame(f, child, parent);
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    c->unique_component_id = 5;
    nvds_add_classifier_meta_to_object(parent, c);
    NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(b);
    g_strlcpy(li->result_label, "person", MAX_LABEL_SIZE);
    li->result_prob = 0.91f;
    nvds_add_label_info_meta_to_classifier(c, li);
    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
    d->num_rects = 1;
    nvds_add_display_meta_to_frame(f, d);
    return b;
}
static void test_graph(void)
{
    NvDsBatchMeta *b = build_graph();
    NvDsFrameMeta *f = nvds_get_nth_frame_meta(b->frame_meta_list, 0);
    CHECK(f && f->source_id == 7, "nth frame meta ordered");
    CHECK(b->num_frames_in_batch == 1, "num_frames_in_batch tracked");
    CHECK(f->num_obj_meta == 2, "num_obj_meta tracked");
    NvDsObjectMeta *parent = (NvDsObjectMeta *)f->obj_meta_list->data;
    NvDsObjectMeta *child = (NvDsObjectMeta *)f->obj_meta_list->next->data;
    CHECK(child->parent == parent, "parent linked on add");
    NvDsClassifierMeta *c = (NvDsClassifierMeta *)parent->classifier_meta_list->data;
    NvDsLabelInfo *li = (NvDsLabelInfo *)c->label_info_list->data;
    CHECK(g_strcmp0(li->result_label, "person") == 0, "label content");
    CHECK(c->num_labels == 1, "classifier num_labels tracked");
    /* remove leaf, counters drop */
    nvds_remove_label_info_meta_from_classifier(c, li);
    CHECK(c->num_labels == 0 && c->label_info_list == NULL, "label removed");
    nvds_remove_obj_meta_from_frame(f, child);
    CHECK(f->num_obj_meta == 1, "num_obj_meta decremented");
    nvds_destroy_batch_meta(b);
}

/* ---- T6 deep copy: frame meta w/ parent remap + user copy-func ---- */
static void test_copy_frame_meta(void)
{
    NvDsBatchMeta *src = build_graph();
    NvDsFrameMeta *sf = nvds_get_nth_frame_meta(src->frame_meta_list, 0);
    /* user meta with registered copy/release funcs */
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(src);
    um->user_meta_data = (void *)g_strdup("payload");
    um->base_meta.copy_func = track_copy;
    um->base_meta.release_func = track_release;
    nvds_add_user_meta_to_frame(sf, um);

    NvDsBatchMeta *dst = nvds_create_batch_meta(2);
    NvDsFrameMeta *df = nvds_acquire_frame_meta_from_pool(dst);
    nvds_add_frame_meta_to_batch(dst, df);
    nvds_copy_frame_meta(sf, df);

    CHECK(df->source_id == 7 && df->frame_num == 42, "scalars copied");
    CHECK(df->num_obj_meta == 2, "obj list deep-copied");
    NvDsObjectMeta *dparent = (NvDsObjectMeta *)df->obj_meta_list->data;
    NvDsObjectMeta *dchild = (NvDsObjectMeta *)df->obj_meta_list->next->data;
    CHECK(dparent != (NvDsObjectMeta *)sf->obj_meta_list->data, "objects are NEW instances");
    CHECK(dchild->parent == dparent, "parent remapped to copied object (META-MODEL §2.4)");
    NvDsClassifierMeta *dc = (NvDsClassifierMeta *)dparent->classifier_meta_list->data;
    NvDsLabelInfo *dli = (NvDsLabelInfo *)dc->label_info_list->data;
    CHECK(dli != (NvDsLabelInfo *)((NvDsClassifierMeta *)((NvDsObjectMeta *)sf->obj_meta_list->data)
                                       ->classifier_meta_list->data)
                     ->label_info_list->data,
          "labels are NEW instances");
    CHECK(dli->result_prob == 0.91f, "label content copied");
    NvDsUserMeta *dum = (NvDsUserMeta *)df->frame_user_meta_list->data;
    CHECK(dum && g_strcmp0((gchar *)dum->user_meta_data, "payload") == 0,
          "user meta data copied via registered copy_func");
    CHECK(g_copy_calls == 1, "copy_func invoked exactly once");
    CHECK(g_copy_saw_user_meta == 1, "copy_func received NvDsUserMeta * (Apache convention)");
    dum->base_meta.release_func = track_release; /* dst owns its copy now */
    nvds_destroy_batch_meta(dst);
    CHECK(g_release_calls == 1, "dst copy released via registered release_func");
    nvds_destroy_batch_meta(src);
}

/* ---- T7 batch copy/release entry points ---- */
static void test_batch_copy_func(void)
{
    NvDsBatchMeta *src = build_graph();
    NvDsBatchMeta *dst = (NvDsBatchMeta *)nvds_batch_meta_copy_func((gpointer)src, NULL);
    CHECK(dst && dst->num_frames_in_batch == 1, "batch deep-copied");
    NvDsFrameMeta *df = nvds_get_nth_frame_meta(dst->frame_meta_list, 0);
    CHECK(df->source_id == 7 && df->num_obj_meta == 2, "frame graph deep-copied");
    nvds_batch_meta_release_func((gpointer)dst, NULL);
    nvds_destroy_batch_meta(src);
}

/* A user payload without copy_func is shared by copied batch metadata.  The
 * release callback must run once, after the final reference has retired. */
static gpointer g_shared_payload;
static int g_shared_release_calls;
static void release_shared_payload(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user_data;
    CHECK(um->user_meta_data == g_shared_payload, "shared release receives original payload");
    g_shared_release_calls++;
    g_free(um->user_meta_data);
    um->user_meta_data = NULL;
}

static void test_shared_user_payload_lifetime(void)
{
    NvDsBatchMeta *src = nvds_create_batch_meta(1);
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(src);
    g_shared_payload = g_strdup("shared-payload");
    g_shared_release_calls = 0;
    um->user_meta_data = g_shared_payload;
    um->base_meta.copy_func = NULL;
    um->base_meta.release_func = release_shared_payload;
    nvds_add_user_meta_to_batch(src, um);

    NvDsBatchMeta *copy1 = nvds_batch_meta_copy_func(src, NULL);
    NvDsBatchMeta *copy2 = nvds_batch_meta_copy_func(copy1, NULL);
    NvDsUserMeta *copy2_um = (NvDsUserMeta *)copy2->batch_user_meta_list->data;
    CHECK(copy2_um->user_meta_data == g_shared_payload, "copies retain shallow payload pointer");

    nvds_destroy_batch_meta(src);
    CHECK(g_shared_release_calls == 0, "source retirement does not free shared payload");
    CHECK(g_strcmp0(copy2_um->user_meta_data, "shared-payload") == 0,
          "payload remains readable after source retirement");
    nvds_destroy_batch_meta(copy1);
    CHECK(g_shared_release_calls == 0, "middle copy retirement does not free shared payload");
    nvds_destroy_batch_meta(copy2);
    CHECK(g_shared_release_calls == 1, "last copy releases shared payload exactly once");

    src = nvds_create_batch_meta(1);
    um = nvds_acquire_user_meta_from_pool(src);
    g_shared_payload = g_strdup("shared-payload");
    g_shared_release_calls = 0;
    um->user_meta_data = g_shared_payload;
    um->base_meta.release_func = release_shared_payload;
    nvds_add_user_meta_to_batch(src, um);
    copy1 = nvds_batch_meta_copy_func(src, NULL);
    nvds_destroy_batch_meta(copy1);
    CHECK(g_shared_release_calls == 0, "copy-first retirement preserves source payload");
    nvds_destroy_batch_meta(src);
    CHECK(g_shared_release_calls == 1, "source releases payload after copy-first retirement");
}

/* ---- T8 user meta type registry ---- */
static void test_user_meta_type(void)
{
    NvDsMetaType a = nvds_get_user_meta_type((gchar *)"ACME.TOOL.A");
    NvDsMetaType a2 = nvds_get_user_meta_type((gchar *)"ACME.TOOL.A");
    NvDsMetaType b2 = nvds_get_user_meta_type((gchar *)"ACME.TOOL.B");
    CHECK(a >= NVDS_START_USER_META, "user types start at NVDS_START_USER_META");
    CHECK(a == a2, "same descriptor -> same type");
    CHECK(a != b2, "different descriptor -> unique type");
}

/* ---- T9 clear families return to pools ---- */
static void test_clear_lists(void)
{
    NvDsBatchMeta *b = build_graph();
    NvDsFrameMeta *f = nvds_get_nth_frame_meta(b->frame_meta_list, 0);
    guint empty_before = b->obj_meta_pool->num_empty_elements;
    guint full_before = b->obj_meta_pool->num_full_elements;
    nvds_clear_obj_meta_list(f, f->obj_meta_list);
    CHECK(f->obj_meta_list == NULL && f->num_obj_meta == 0, "obj list cleared");
    CHECK(b->obj_meta_pool->num_empty_elements == empty_before + 2, "2 objs returned to pool");
    CHECK(b->obj_meta_pool->num_full_elements + 2 <= full_before + 2, "full count dropped");
    nvds_destroy_batch_meta(b);
}

/* ---- T10 lock: recursive + contended smoke ---- */
static NvDsBatchMeta *g_hb;
static void *hammer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 2000; i++) {
        nvds_acquire_meta_lock(g_hb);
        NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(g_hb);
        nvds_add_frame_meta_to_batch(g_hb, f);
        nvds_remove_frame_meta_from_batch(g_hb, f);
        nvds_release_meta_lock(g_hb);
    }
    return NULL;
}
static void test_locks(void)
{
    g_hb = nvds_create_batch_meta(4);
    nvds_acquire_meta_lock(g_hb);
    nvds_acquire_meta_lock(g_hb); /* GRecMutex: recursive acquire must not deadlock */
    nvds_release_meta_lock(g_hb);
    nvds_release_meta_lock(g_hb);
    pthread_t t1, t2;
    pthread_create(&t1, NULL, hammer, NULL);
    pthread_create(&t2, NULL, hammer, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    CHECK(g_hb->num_frames_in_batch == 0, "contended add/remove balanced");
    CHECK(g_hb->frame_meta_pool->num_full_elements == 0, "no leaked full elements");
    nvds_destroy_batch_meta(g_hb);
}

/* ---- T11 user-meta removal invokes release_func ---- */
static void test_user_release_on_remove(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(b);
    um->user_meta_data = (void *)g_strdup("x");
    um->base_meta.release_func = track_release;
    nvds_add_user_meta_to_batch(b, um);
    g_release_calls = 0;
    g_release_saw_user_meta = 0;
    nvds_remove_user_meta_from_batch(b, um);
    CHECK(g_release_calls == 1, "release_func called on remove");
    CHECK(g_release_saw_user_meta == 1, "release_func received NvDsUserMeta *");
    nvds_destroy_batch_meta(b);
}

/* ---- T12 nested heap freed on pool return (display_text / mask / pResult_label) ---- */
static void test_nested_heap_on_retire(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    nvds_add_frame_meta_to_batch(b, f);

    NvDsObjectMeta *o = nvds_acquire_obj_meta_from_pool(b);
    o->text_params.display_text = g_strdup("hello");
    o->mask_params.size = 16;
    o->mask_params.data = g_malloc0(16);
    nvds_add_obj_meta_to_frame(f, o, NULL);

    NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
    d->text_params[0].display_text = g_strdup("osd");
    nvds_add_display_meta_to_frame(f, d);

    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    nvds_add_classifier_meta_to_object(o, c);
    NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(b);
    li->pResult_label = g_strdup("heap-label");
    nvds_add_label_info_meta_to_classifier(c, li);

    nvds_remove_obj_meta_from_frame(f, o);
    nvds_remove_display_meta_from_frame(f, d);
    NvDsObjectMeta *o2 = nvds_acquire_obj_meta_from_pool(b);
    CHECK(o2 == o, "obj reused from pool");
    CHECK(o2->text_params.display_text == NULL, "display_text freed on retire");
    CHECK(o2->mask_params.data == NULL, "mask data freed on retire");
    NvDsDisplayMeta *d2 = nvds_acquire_display_meta_from_pool(b);
    CHECK(d2 == d, "display reused");
    CHECK(d2->text_params[0].display_text == NULL, "display text slot freed");
    nvds_destroy_batch_meta(b);
}

/* ---- T13 list-level obj copy is deep (classifier/label/user/parent) ---- */
static void test_copy_obj_meta_list_deep(void)
{
    NvDsBatchMeta *srcb = build_graph();
    NvDsFrameMeta *sf = nvds_get_nth_frame_meta(srcb->frame_meta_list, 0);
    NvDsObjectMeta *sparent = (NvDsObjectMeta *)sf->obj_meta_list->data;
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(srcb);
    um->user_meta_data = (void *)g_strdup("obj-payload");
    um->base_meta.copy_func = track_copy;
    um->base_meta.release_func = track_release;
    nvds_add_user_meta_to_obj(sparent, um);

    NvDsBatchMeta *dstb = nvds_create_batch_meta(2);
    NvDsFrameMeta *df = nvds_acquire_frame_meta_from_pool(dstb);
    nvds_add_frame_meta_to_batch(dstb, df);
    g_copy_calls = 0;
    g_copy_saw_user_meta = 0;
    nvds_copy_obj_meta_list(sf->obj_meta_list, df);

    CHECK(df->num_obj_meta == 2, "obj list copy count");
    NvDsObjectMeta *dparent = (NvDsObjectMeta *)df->obj_meta_list->data;
    NvDsObjectMeta *dchild = (NvDsObjectMeta *)df->obj_meta_list->next->data;
    CHECK(dparent != sparent, "copied objects are new instances");
    CHECK(dchild->parent == dparent, "list copy remaps parent");
    CHECK(dparent->classifier_meta_list != NULL, "classifier chain copied");
    NvDsClassifierMeta *dc = (NvDsClassifierMeta *)dparent->classifier_meta_list->data;
    CHECK(dc->num_labels == 1 && dc->label_info_list != NULL, "labels copied with classifier");
    NvDsLabelInfo *dli = (NvDsLabelInfo *)dc->label_info_list->data;
    CHECK(g_strcmp0(dli->result_label, "person") == 0, "label content on list copy");
    CHECK(g_copy_saw_user_meta == 1, "obj user-meta copy used NvDsUserMeta *");
    NvDsUserMeta *dum = (NvDsUserMeta *)dparent->obj_user_meta_list->data;
    CHECK(dum && g_strcmp0((gchar *)dum->user_meta_data, "obj-payload") == 0,
          "obj user-meta payload copied");
    nvds_destroy_batch_meta(dstb);
    nvds_destroy_batch_meta(srcb);
}

/* ---- T14 classification list copy includes labels ---- */
static void test_copy_classification_list(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    nvds_add_frame_meta_to_batch(b, f);
    NvDsObjectMeta *src = nvds_acquire_obj_meta_from_pool(b);
    nvds_add_obj_meta_to_frame(f, src, NULL);
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    c->unique_component_id = 9;
    nvds_add_classifier_meta_to_object(src, c);
    NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(b);
    g_strlcpy(li->result_label, "car", MAX_LABEL_SIZE);
    nvds_add_label_info_meta_to_classifier(c, li);

    NvDsObjectMeta *dst = nvds_acquire_obj_meta_from_pool(b);
    nvds_add_obj_meta_to_frame(f, dst, NULL);
    nvds_copy_classification_list(src->classifier_meta_list, dst);
    CHECK(dst->classifier_meta_list != NULL, "classifier list copied");
    NvDsClassifierMeta *dc = (NvDsClassifierMeta *)dst->classifier_meta_list->data;
    CHECK(dc != c && dc->unique_component_id == 9, "classifier new instance");
    CHECK(dc->num_labels == 1 && dc->label_info_list != NULL, "labels not dropped");
    NvDsLabelInfo *dli = (NvDsLabelInfo *)dc->label_info_list->data;
    CHECK(dli != li && g_strcmp0(dli->result_label, "car") == 0, "label content");
    nvds_destroy_batch_meta(b);
}

/* ---- T15 ROI remove returns to pool, never g_free ---- */
static void test_roi_remove_uses_pool(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(1);
    NvDsRoiMeta roi;
    memset(&roi, 0, sizeof(roi));
    /* frame_meta NULL: old impl g_free'd the pool element */
    NvDsClassifierMeta *c = nvds_acquire_classifier_meta_from_pool(b);
    guint full = b->classifier_meta_pool->num_full_elements;
    nvds_add_classifier_meta_to_roi(&roi, c);
    nvds_remove_classifier_meta_from_roi(&roi, c);
    CHECK(roi.classifier_meta_list == NULL, "roi classifier list empty");
    CHECK(b->classifier_meta_pool->num_full_elements == full - 1, "classifier back in pool");
    NvDsClassifierMeta *c2 = nvds_acquire_classifier_meta_from_pool(b);
    CHECK(c2 == c, "same pool element reused (not g_free'd)");

    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(b);
    um->user_meta_data = (void *)g_strdup("roi");
    um->base_meta.release_func = track_release;
    g_release_calls = 0;
    g_release_saw_user_meta = 0;
    nvds_add_user_meta_to_roi(&roi, um);
    nvds_remove_user_meta_from_roi(&roi, um);
    CHECK(g_release_calls == 1 && g_release_saw_user_meta == 1, "roi user-meta retired via pool");
    nvds_destroy_batch_meta(b);
}

static void test_version(void)
{
    unsigned int major = 0, minor = 0;
    nvds_version(&major, &minor);
    CHECK(major == NVDS_VERSION_MAJOR && minor == NVDS_VERSION_MINOR, "public version API");
}

int main(void)
{
    test_version();
    test_batch_create_destroy();
    test_acquire_defaults();
    test_pool_growth_and_reuse();
    test_graph();
    test_copy_frame_meta();
    test_batch_copy_func();
    test_shared_user_payload_lifetime();
    test_user_meta_type();
    test_clear_lists();
    test_locks();
    test_user_release_on_remove();
    test_nested_heap_on_retire();
    test_copy_obj_meta_list_deep();
    test_copy_classification_list();
    test_roi_remove_uses_pool();
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all nvds_meta conformance tests passed\n");
    return 0;
}
