/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer — clean-room GstBaseTransform matching the DS 9.1 gst-nvinfer
 * element/property names so deepstream-test1 can instantiate it.
 *
 * Backend: A4 MIGraphX provider (HIP device tensors when preproc ran). Dummy in-place when
 * libmigraphx_c or the ONNX is absent (CPU CI). process-mode=2 crops
 * NvDsObjectMeta ROIs on CPU and attaches NvDsClassifierMeta. No TensorRT,
 * no libnvdsgst_inferbase, no invented config keys.
 *
 * Environment: MAINSTREAM_MIGRAPHX_GRAPH=1 (opt-in, default off) captures a
 * HIP graph for the primary model while the element starts (READY->PAUSED)
 * and replays it while streaming. Capture is only safe while no other HIP
 * work runs in the process, and the element cannot check that. The
 * application must start every nvinfer before any pipeline in the process
 * streams, and must not restart one nvinfer, add another, or start a second
 * pipeline while other elements are doing HIP work. A model reloaded while
 * streaming is never captured and runs without graph replay.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvinfer.h"

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_overlap.h"
#include "preprocess_meta_bridge.h"

#include "gst-nvdscustomevent.h"
#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "../mux/mux_surface_meta.h"

#include <gst/video/video.h>
#include <string.h>

#define PROCESS_MODEL_FULL_FRAME 1
#define PROCESS_MODEL_OBJECTS 2
#define DEFAULT_UNIQUE_ID 15
#define DEFAULT_PROCESS_MODE PROCESS_MODEL_FULL_FRAME
#define DEFAULT_BATCH_SIZE 1
#define DEFAULT_INTERVAL 0
#define DEFAULT_OPERATE_ON_GIE_ID -1
#define DEFAULT_GPU_DEVICE_ID 0
#define NVDSINFER_MAX_BATCH_SIZE 1024

#define FORMATS "NV12, RGBA"

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

enum {
    PROP_0,
    PROP_UNIQUE_ID,
    PROP_PROCESS_MODE,
    PROP_CONFIG_FILE_PATH,
    PROP_OPERATE_ON_GIE_ID,
    PROP_OPERATE_ON_CLASS_IDS,
    PROP_FILTER_OUT_CLASS_IDS,
    PROP_MODEL_ENGINEFILE,
    PROP_BATCH_SIZE,
    PROP_INTERVAL,
    PROP_GPU_DEVICE_ID,
    PROP_OUTPUT_WRITE_TO_FILE,
    PROP_OUTPUT_CALLBACK,
    PROP_OUTPUT_CALLBACK_USERDATA,
    PROP_OUTPUT_TENSOR_META,
    PROP_OUTPUT_INSTANCE_MASK,
    PROP_INPUT_TENSOR_META,
    PROP_CLIP_OBJECT_OUTSIDE_ROI,
    PROP_CROP_OBJECTS_TO_ROI_BOUNDARY,
    PROP_STRONGLY_TYPED,
    PROP_DYNAMIC_PROPERTIES
};

enum { SIGNAL_MODEL_UPDATED, LAST_SIGNAL };
static guint gst_nvinfer_signals[LAST_SIGNAL];

struct _GstNvInfer {
    GstBaseTransform parent;
    NvInferCfg cfg;
    NvInferEngine *engine;
    /* Engines of overlap slots 1.., slot 0 uses engine. */
    NvInferEngine *overlap_engines[NVINFER_OVERLAP_SLOTS - 1];
    NvInferOverlap *primary_overlap;
    gboolean overlap_tried;    /* overlap engines attempted for the current engine */
    gpointer overlap_pending;  /* PrimaryJob prepared by transform_ip for this buffer */
    gint overlap_error_posted; /* atomic: one element error per overlap run */
    GstVideoInfo vinfo;
    gboolean have_vinfo;
    gchar *config_path;
    gchar *operate_on_class_ids;
    gchar *filter_out_class_ids;
    gchar *model_engine;
    gchar *dynamic_properties;
    gint operate_on_gie_id;
    gboolean raw_output_file_write;
    gpointer raw_cb;
    gpointer raw_cb_ud;
    gboolean input_tensor_meta;
    gboolean clip_outside_roi;
    gboolean crop_to_roi;
    gboolean strongly_typed;
    guint skip_left;
    guint64 buffer_index;
    gboolean dummy_warned;
    GHashTable *object_history; /* source/GIE/tracker id -> previous result */
    GHashTable *source_epochs;  /* source id -> generation, invalidated on removal/EOS */
    GAsyncQueue *async_tasks;
    GAsyncQueue *async_results;
    GThread *async_worker;
    guint async_outstanding; /* admitted tasks plus uncollected results */
    GRecMutex process_lock;  /* serializes streaming inference vs live model swap */
};

typedef struct {
    gint64 last_inferred_frame;
    guint64 last_seen_buffer;
    guint source_id;
    gfloat inferred_width, inferred_height;
    gboolean inferred;
    gint component_id;
    gchar *classifier_type;
    GPtrArray *labels; /* owned NvDsLabelInfo snapshots */
    gboolean pending;
} ObjectHistory;

typedef struct {
    gboolean stop;
    GstBuffer *buffer;
    GstVideoInfo vinfo;
    gboolean have_vinfo;
    guint batch_id, source_id, source_width, source_height;
    gint component_id, class_id;
    guint64 object_id, generation;
    gint64 frame_num;
    gfloat left, top, width, height;
    gchar *key;
} AsyncTask;

typedef struct {
    gchar *key;
    guint source_id;
    guint64 generation;
    gint64 frame_num;
    gboolean success;
    NvDsBatchMeta *batch;
    NvDsObjectMeta *obj;
} AsyncResult;

typedef struct {
    GstBuffer *buffer;
    NvDsBatchMeta *batch;
    NvBufSurface *surface;
    gboolean published;
} PrimaryJob;

static gboolean process_primary_job(gpointer data, guint slot, gpointer user_data)
{
    PrimaryJob *job = data;
    GstNvInfer *self = user_data;
    NvInferEngine *engine = slot == 0 ? self->engine : self->overlap_engines[slot - 1];
    NvInferPrimaryResult result =
        nvinfer_engine_process_primary_batch(engine, job->batch, job->surface);
    if (result == NVINFER_PRIMARY_SUCCEEDED)
        return TRUE;
    if (result == NVINFER_PRIMARY_FAILED) {
        /* Same rule as the synchronous path: metadata may already be attached,
         * so a per-frame retry would infer completed frames twice. */
        if (g_atomic_int_compare_and_exchange(&self->overlap_error_posted, 0, 1)) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("primary batch inference failed"),
                              ("slot %u: %s", slot, nvinfer_engine_fail_reason(engine)));
        }
        return FALSE;
    }
    /* Same recovery as the synchronous path: a batch the batched path does
     * not take is inferred frame by frame on this slot's own engine. */
    GST_WARNING_OBJECT(self,
                       "slot %u: batched primary inference unavailable (%s); "
                       "using per-frame fallback",
                       slot, nvinfer_engine_fail_reason(engine));
    NvBufSurface *surf = job->surface;
    gboolean ok = TRUE;
    for (NvDsFrameMetaList *fl = job->batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        if (!fm)
            continue;
        if (!surf->surfaceList || fm->batch_id >= surf->numFilled ||
            fm->batch_id >= surf->batchSize) {
            ok = FALSE;
            break;
        }
        nvinfer_engine_bind_surface(engine, surf, fm->batch_id);
        if (!nvinfer_engine_infer_frame(engine, NULL, fm, job->batch))
            ok = FALSE;
    }
    nvinfer_engine_bind_surface(engine, NULL, 0);
    if (!ok && g_atomic_int_compare_and_exchange(&self->overlap_error_posted, 0, 1)) {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("primary inference failed"),
                          ("slot %u: %s", slot, nvinfer_engine_fail_reason(engine)));
    }
    return ok;
}

static GstFlowReturn publish_primary_job(gpointer data, gpointer user_data)
{
    PrimaryJob *job = data;
    GstNvInfer *self = user_data;
    job->published = TRUE;
    return gst_pad_push(GST_BASE_TRANSFORM_SRC_PAD(self), job->buffer);
}

static void free_primary_job(gpointer data, gpointer user_data)
{
    (void)user_data;
    PrimaryJob *job = data;
    if (!job->published)
        gst_buffer_unref(job->buffer);
    g_free(job);
}

static void close_overlap_engines(GstNvInfer *self)
{
    for (guint i = 0; i < G_N_ELEMENTS(self->overlap_engines); i++) {
        nvinfer_engine_close(self->overlap_engines[i]);
        self->overlap_engines[i] = NULL;
    }
}

static void stop_primary_overlap(GstNvInfer *self)
{
    if (self->primary_overlap) {
        nvinfer_overlap_free(self->primary_overlap);
        self->primary_overlap = NULL;
    }
    close_overlap_engines(self);
    self->overlap_tried = FALSE;
    g_clear_pointer(&self->overlap_pending, g_free);
}

/* Without graph capture this runs for the first device-resident buffer, not at
 * start(): a pipeline that only ever delivers host memory never opens or warms
 * the overlap engines. Graph capture needs quiescent startup, so with
 * MAINSTREAM_MIGRAPHX_GRAPH=1 start() calls it with capture_startup TRUE. */
static void start_primary_overlap(GstNvInfer *self, gboolean capture_startup)
{
    /* Keep a diagnostic control for comparisons with the same model/batch and
     * the synchronous primary path, without changing output metadata work. */
    const gchar *control = g_getenv("MAINSTREAM_NVINFER_OVERLAP");
    if (g_strcmp0(control, "0") == 0)
        return;
    if (self->primary_overlap || self->cfg.process_mode != PROCESS_MODEL_FULL_FRAME ||
        nvinfer_engine_primary_capacity(self->engine) > 8 ||
        (self->cfg.batch_size >= 8 && g_strcmp0(control, "1") != 0) ||
        (self->cfg.output_tensor_meta && self->cfg.tensor_meta_pool_size > 0) ||
        !nvinfer_engine_ready(self->engine))
        return;
    g_atomic_int_set(&self->overlap_error_posted, 0);
    if (!nvinfer_engine_prepare_primary(self->engine, capture_startup))
        return;
    for (guint i = 0; i < G_N_ELEMENTS(self->overlap_engines); i++) {
        self->overlap_engines[i] = nvinfer_engine_open(&self->cfg);
        if (!nvinfer_engine_ready(self->overlap_engines[i]) ||
            !nvinfer_engine_prepare_primary(self->overlap_engines[i], capture_startup)) {
            close_overlap_engines(self);
            return;
        }
    }
    self->primary_overlap =
        nvinfer_overlap_new(process_primary_job, publish_primary_job, free_primary_job, self);
    if (!self->primary_overlap || !nvinfer_overlap_start(self->primary_overlap))
        stop_primary_overlap(self);
}

#define MAX_ASYNC_OUTSTANDING 8u
#define REINFER_AREA_FACTOR 1.2f

static void free_async_task(AsyncTask *task)
{
    if (task->buffer)
        gst_buffer_unref(task->buffer);
    g_free(task->key);
    g_free(task);
}

static void free_async_result(AsyncResult *result)
{
    if (result->batch)
        nvds_destroy_batch_meta(result->batch);
    g_free(result->key);
    g_free(result);
}

static void free_label_snapshot(gpointer data)
{
    NvDsLabelInfo *li = data;
    if (li) {
        g_free(li->pResult_label);
        g_free(li);
    }
}

static void free_object_history(gpointer data)
{
    ObjectHistory *h = data;
    g_free(h->classifier_type);
    if (h->labels)
        g_ptr_array_unref(h->labels);
    g_free(h);
}

static void clear_object_history(GstNvInfer *self)
{
    if (self->object_history)
        g_hash_table_remove_all(self->object_history);
    if (self->source_epochs)
        g_hash_table_remove_all(self->source_epochs);
}

static void remember_classifier(ObjectHistory *h, const NvDsObjectMeta *obj, guint gie_id)
{
    g_free(h->classifier_type);
    h->classifier_type = NULL;
    g_ptr_array_set_size(h->labels, 0);
    h->component_id = (gint)gie_id;
    for (NvDsMetaList *cl = obj->classifier_meta_list; cl; cl = cl->next) {
        NvDsClassifierMeta *cm = cl->data;
        if (!cm || cm->unique_component_id != (gint)gie_id)
            continue;
        g_free(h->classifier_type);
        h->classifier_type = g_strdup(cm->classifier_type);
        g_ptr_array_set_size(h->labels, 0);
        for (NvDsMetaList *ll = cm->label_info_list; ll; ll = ll->next) {
            NvDsLabelInfo *li = ll->data;
            if (!li)
                continue;
            NvDsLabelInfo *copy = g_new0(NvDsLabelInfo, 1);
            *copy = *li;
            copy->pResult_label = g_strdup(li->pResult_label);
            g_ptr_array_add(h->labels, copy);
        }
    }
}

static void restore_classifier(const ObjectHistory *h, NvDsObjectMeta *obj, NvDsBatchMeta *batch)
{
    if (!h->labels || h->labels->len == 0)
        return;
    NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(batch);
    if (!cm)
        return;
    cm->unique_component_id = h->component_id;
    if (h->classifier_type)
        cm->classifier_type = g_intern_string(h->classifier_type);
    for (guint i = 0; i < h->labels->len; i++) {
        NvDsLabelInfo *dst = nvds_acquire_label_info_meta_from_pool(batch);
        if (!dst)
            continue;
        nvds_copy_label_info_meta(g_ptr_array_index(h->labels, i), dst);
        nvds_add_label_info_meta_to_classifier(cm, dst);
    }
    nvds_add_classifier_meta_to_object(obj, cm);
}

static gboolean history_is_stale(gpointer key, gpointer value, gpointer user)
{
    (void)key;
    ObjectHistory *h = value;
    guint64 now = *(guint64 *)user;
    return now > h->last_seen_buffer && now - h->last_seen_buffer > 1024;
}

static gboolean history_is_source(gpointer key, gpointer value, gpointer user)
{
    (void)key;
    return ((ObjectHistory *)value)->source_id == *(guint *)user;
}

static guint64 source_epoch(GstNvInfer *self, guint source_id)
{
    guint64 *epoch = g_hash_table_lookup(self->source_epochs, GUINT_TO_POINTER(source_id));
    return epoch ? *epoch : 0;
}

static void invalidate_source(GstNvInfer *self, guint source_id)
{
    guint64 *epoch = g_hash_table_lookup(self->source_epochs, GUINT_TO_POINTER(source_id));
    if (!epoch) {
        epoch = g_new0(guint64, 1);
        g_hash_table_insert(self->source_epochs, GUINT_TO_POINTER(source_id), epoch);
    }
    ++*epoch;
    g_hash_table_foreach_remove(self->object_history, history_is_source, &source_id);

    if (!self->async_tasks)
        return;
    /* Drop queued work for the removed source immediately. A task already in
     * flight is rejected by its generation when its result is collected. */
    GQueue keep = G_QUEUE_INIT;
    GQueue cancelled = G_QUEUE_INIT;
    g_async_queue_lock(self->async_tasks);
    AsyncTask *task;
    while ((task = g_async_queue_try_pop_unlocked(self->async_tasks))) {
        if (!task->stop && task->source_id == source_id) {
            g_queue_push_tail(&cancelled, task);
            self->async_outstanding--;
        }
        else
            g_queue_push_tail(&keep, task);
    }
    while ((task = g_queue_pop_head(&keep)))
        g_async_queue_push_unlocked(self->async_tasks, task);
    g_async_queue_unlock(self->async_tasks);
    while ((task = g_queue_pop_head(&cancelled)))
        free_async_task(task);
}

static gboolean should_reinfer(const GstNvInfer *self, const ObjectHistory *h,
                               const NvDsObjectMeta *obj, gint64 frame_num)
{
    if (!h || !h->inferred)
        return TRUE;
    if (h->pending)
        return FALSE;
    gint64 elapsed = frame_num - h->last_inferred_frame;
    if (elapsed < 0) /* source frame clock reset without a stream event */
        return TRUE;
    if (self->cfg.network_type == 1) {
        gfloat previous_area = h->inferred_width * h->inferred_height;
        gfloat current_area = obj->rect_params.width * obj->rect_params.height;
        if (current_area > previous_area * REINFER_AREA_FACTOR)
            return TRUE;
        return elapsed > (gint64)self->cfg.secondary_reinfer_interval;
    }
    return self->cfg.secondary_reinfer_interval == G_MAXINT ||
           elapsed > (gint64)self->cfg.secondary_reinfer_interval;
}

static void mark_inferred(ObjectHistory *h, const NvDsObjectMeta *obj, gint64 frame_num,
                          guint64 buffer_index)
{
    h->inferred = TRUE;
    h->last_inferred_frame = frame_num;
    h->last_seen_buffer = buffer_index;
    h->inferred_width = obj->rect_params.width;
    h->inferred_height = obj->rect_params.height;
}

static gpointer async_classifier_worker(gpointer data)
{
    GstNvInfer *self = data;
    for (;;) {
        AsyncTask *task = g_async_queue_pop(self->async_tasks);
        if (task->stop) {
            free_async_task(task);
            break;
        }
        AsyncResult *result = g_new0(AsyncResult, 1);
        result->key = g_strdup(task->key);
        result->source_id = task->source_id;
        result->generation = task->generation;
        result->frame_num = task->frame_num;
        result->batch = nvds_create_batch_meta(1);
        if (result->batch) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(result->batch);
            result->obj = nvds_acquire_obj_meta_from_pool(result->batch);
            if (frame && result->obj) {
                frame->source_id = task->source_id;
                frame->source_frame_width = task->source_width;
                frame->source_frame_height = task->source_height;
                nvds_add_frame_meta_to_batch(result->batch, frame);
                result->obj->unique_component_id = task->component_id;
                result->obj->class_id = task->class_id;
                result->obj->object_id = task->object_id;
                result->obj->rect_params.left = task->left;
                result->obj->rect_params.top = task->top;
                result->obj->rect_params.width = task->width;
                result->obj->rect_params.height = task->height;
                nvds_add_obj_meta_to_frame(frame, result->obj, NULL);
                NvBufSurface *surface = gst_nv_mux_surface_meta_peek(task->buffer);
                if (!surface)
                    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(task->buffer),
                                                        g_quark_from_static_string("nvbufsurface"));
                GstVideoFrame vf;
                gboolean mapped = FALSE;
                if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE &&
                    task->batch_id < surface->numFilled) {
                    nvinfer_engine_bind_surface(self->engine, surface, task->batch_id);
                    result->success = nvinfer_engine_infer_object(self->engine, NULL, frame,
                                                                  result->batch, result->obj);
                    nvinfer_engine_bind_surface(self->engine, NULL, 0);
                }
                else if (task->have_vinfo &&
                         gst_video_frame_map(&vf, &task->vinfo, task->buffer, GST_MAP_READ)) {
                    mapped = TRUE;
                    result->success = nvinfer_engine_infer_object(self->engine, &vf, frame,
                                                                  result->batch, result->obj);
                }
                if (mapped)
                    gst_video_frame_unmap(&vf);
            }
        }
        g_async_queue_push(self->async_results, result);
        free_async_task(task);
    }
    return NULL;
}

static void stop_async_worker(GstNvInfer *self)
{
    if (!self->async_worker)
        return;
    /* Cancel work that has not started; only the task already in flight may
     * delay teardown. All referenced buffers are released here. */
    AsyncTask *task;
    while ((task = g_async_queue_try_pop(self->async_tasks)))
        free_async_task(task);
    AsyncTask *stop = g_new0(AsyncTask, 1);
    stop->stop = TRUE;
    g_async_queue_push(self->async_tasks, stop);
    g_thread_join(self->async_worker);
    self->async_worker = NULL;
    AsyncResult *result;
    while ((result = g_async_queue_try_pop(self->async_results)))
        free_async_result(result);
    g_async_queue_unref(self->async_tasks);
    g_async_queue_unref(self->async_results);
    self->async_tasks = self->async_results = NULL;
    self->async_outstanding = 0;
}

static void start_async_worker(GstNvInfer *self)
{
    if (self->async_worker || !self->cfg.classifier_async_mode ||
        self->cfg.process_mode != PROCESS_MODEL_OBJECTS || self->cfg.network_type != 1 ||
        self->cfg.output_tensor_meta || !nvinfer_engine_ready(self->engine))
        return;
    self->async_tasks = g_async_queue_new();
    self->async_results = g_async_queue_new();
    self->async_outstanding = 0;
    self->async_worker = g_thread_new("nvinfer-sgie", async_classifier_worker, self);
}

static void collect_async_results(GstNvInfer *self)
{
    if (!self->async_results)
        return;
    AsyncResult *result;
    while ((result = g_async_queue_try_pop(self->async_results))) {
        if (self->async_outstanding)
            self->async_outstanding--;
        ObjectHistory *history = g_hash_table_lookup(self->object_history, result->key);
        if (history && history->inferred && history->last_inferred_frame == result->frame_num &&
            source_epoch(self, result->source_id) == result->generation) {
            history->pending = FALSE;
            if (result->success && result->obj)
                remember_classifier(history, result->obj, self->cfg.unique_id);
            else
                history->inferred = FALSE; /* retry on a later buffer */
        }
        free_async_result(result);
    }
}

G_DEFINE_TYPE(GstNvInfer, gst_nvinfer, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvinfer_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvinfer_debug);

static void log_compile_backend(GstNvInfer *self)
{
    const char *backend;
    const char *target;
    if (!self || !self->engine)
        return;
    backend = nvinfer_engine_backend(self->engine);
    target = nvinfer_engine_migraphx_target(self->engine);
    GST_INFO_OBJECT(self, "onnx compiled backend=%s target=%s",
                    backend && backend[0] ? backend : "dummy",
                    target && target[0] ? target : "none");
}

static GType gst_nvinfer_process_mode_get_type(void)
{
    static gsize t = 0;
    static const GEnumValue vals[] = {
        {PROCESS_MODEL_FULL_FRAME, "Primary (Full Frame)", "primary"},
        {PROCESS_MODEL_OBJECTS, "Secondary (Objects)", "secondary"},
        {0, NULL, NULL},
    };
    if (g_once_init_enter(&t)) {
        GType tmp = g_enum_register_static("GstNvInferProcessModeType", vals);
        g_once_init_leave(&t, tmp);
    }
    return (GType)t;
}

static gboolean is_portable_model_path(const gchar *path)
{
    if (!path || !path[0])
        return FALSE;
    size_t n = strlen(path);
    return (n > 5 && strcmp(path + n - 5, ".onnx") == 0) ||
           (n > 4 && strcmp(path + n - 4, ".mxr") == 0);
}

static void reopen_engine(GstNvInfer *self)
{
    g_rec_mutex_lock(&self->process_lock);
    stop_primary_overlap(self);
    stop_async_worker(self);
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    if (GST_STATE(GST_ELEMENT(self)) < GST_STATE_READY) {
        g_rec_mutex_unlock(&self->process_lock);
        return;
    }
    self->engine = nvinfer_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(
            self, "MIGraphX backend not ready (no libmigraphx_c / onnx); dummy passthrough");
        self->dummy_warned = TRUE;
    }
    log_compile_backend(self);
    if (GST_STATE(GST_ELEMENT(self)) >= GST_STATE_PAUSED) {
        if (self->engine && g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0)
            GST_INFO_OBJECT(self, "model reloaded while streaming: graph capture is admitted "
                                  "only at element start, so MAINSTREAM_MIGRAPHX_GRAPH replay "
                                  "is off for this model until the element restarts");
        start_async_worker(self);
    }
    g_rec_mutex_unlock(&self->process_lock);
}

static void update_model_engine_file(GstNvInfer *self, const gchar *path)
{
    const gchar *safe_path = path ? path : "";
    if (GST_STATE(GST_ELEMENT(self)) < GST_STATE_READY) {
        g_free(self->model_engine);
        self->model_engine = g_strdup(safe_path);
        if (is_portable_model_path(self->model_engine) && !self->cfg.onnx_file[0])
            g_strlcpy(self->cfg.onnx_file, self->model_engine, sizeof self->cfg.onnx_file);
        return;
    }

    if (!is_portable_model_path(safe_path)) {
        GST_WARNING_OBJECT(self, "on-the-fly model update rejected non-portable path: %s",
                           safe_path);
        g_signal_emit(self, gst_nvinfer_signals[SIGNAL_MODEL_UPDATED], 0, -1, safe_path);
        return;
    }

    NvInferCfg next_cfg;
    g_rec_mutex_lock(&self->process_lock);
    next_cfg = self->cfg;
    g_rec_mutex_unlock(&self->process_lock);
    g_strlcpy(next_cfg.onnx_file, safe_path, sizeof next_cfg.onnx_file);
    g_strlcpy(next_cfg.engine_file, safe_path, sizeof next_cfg.engine_file);

    NvInferEngine *next_engine = nvinfer_engine_open(&next_cfg);
    if (!next_engine) {
        GST_WARNING_OBJECT(self, "on-the-fly model update failed to open: %s", safe_path);
        g_signal_emit(self, gst_nvinfer_signals[SIGNAL_MODEL_UPDATED], 0, -1, safe_path);
        return;
    }

    g_rec_mutex_lock(&self->process_lock);
    stop_primary_overlap(self);
    stop_async_worker(self);
    nvinfer_engine_close(self->engine);
    self->engine = next_engine;
    g_strlcpy(self->cfg.onnx_file, safe_path, sizeof self->cfg.onnx_file);
    g_strlcpy(self->cfg.engine_file, safe_path, sizeof self->cfg.engine_file);
    g_free(self->model_engine);
    self->model_engine = g_strdup(safe_path);
    clear_object_history(self);
    log_compile_backend(self);
    if (GST_STATE(GST_ELEMENT(self)) >= GST_STATE_PAUSED) {
        if (g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0)
            GST_INFO_OBJECT(self, "model reloaded while streaming: graph capture is admitted "
                                  "only at element start, so MAINSTREAM_MIGRAPHX_GRAPH replay "
                                  "is off for this model until the element restarts");
        start_async_worker(self);
    }
    g_rec_mutex_unlock(&self->process_lock);

    g_signal_emit(self, gst_nvinfer_signals[SIGNAL_MODEL_UPDATED], 0, 0, safe_path);
}

static void gst_nvinfer_set_property(GObject *obj, guint prop_id, const GValue *value,
                                     GParamSpec *pspec)
{
    GstNvInfer *self = GST_NVINFER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->cfg.unique_id = g_value_get_uint(value);
            break;
        case PROP_PROCESS_MODE:
            self->cfg.process_mode = (guint)g_value_get_enum(value);
            break;
        case PROP_CONFIG_FILE_PATH: {
            const gchar *p = g_value_get_string(value);
            if (p && p[0]) {
                GError *err = NULL;
                if (!nvinfer_cfg_parse_ini(&self->cfg, p, &err)) {
                    GST_WARNING_OBJECT(self, "config parse failed: %s",
                                       err ? err->message : "unknown");
                    g_clear_error(&err);
                    break;
                }
                GString *ids = g_string_new(NULL);
                self->operate_on_gie_id = self->cfg.operate_on_gie_id;
                for (guint i = 0; i < self->cfg.n_operate_on_class_ids; i++) {
                    if (i)
                        g_string_append_c(ids, ':');
                    g_string_append_printf(ids, "%d", self->cfg.operate_on_class_ids[i]);
                }
                g_free(self->operate_on_class_ids);
                self->operate_on_class_ids = g_string_free(ids, FALSE);
                GString *filtered = g_string_new(NULL);
                for (guint i = 0; i < self->cfg.n_filter_out_class_ids; i++) {
                    if (i)
                        g_string_append_c(filtered, ':');
                    g_string_append_printf(filtered, "%d", self->cfg.filter_out_class_ids[i]);
                }
                g_free(self->filter_out_class_ids);
                self->filter_out_class_ids = g_string_free(filtered, FALSE);
                g_free(self->config_path);
                self->config_path = g_strdup(p);
                self->raw_output_file_write = self->cfg.raw_output_file_write;
                self->input_tensor_meta = self->cfg.input_tensor_meta;
                self->buffer_index = 0;
                self->skip_left = 0;
                self->clip_outside_roi = self->cfg.clip_object_outside_roi;
                self->crop_to_roi = self->cfg.crop_objects_to_roi_boundary;
                clear_object_history(self);
                reopen_engine(self);
            }
            else {
                g_free(self->config_path);
                self->config_path = g_strdup("");
            }
            break;
        }
        case PROP_OPERATE_ON_GIE_ID:
            self->operate_on_gie_id = g_value_get_int(value);
            self->cfg.operate_on_gie_id = self->operate_on_gie_id;
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_free(self->operate_on_class_ids);
            self->operate_on_class_ids = g_value_dup_string(value);
            nvinfer_cfg_parse_class_ids(&self->cfg, self->operate_on_class_ids);
            break;
        case PROP_FILTER_OUT_CLASS_IDS:
            g_free(self->filter_out_class_ids);
            self->filter_out_class_ids = g_value_dup_string(value);
            nvinfer_cfg_parse_filter_ids(&self->cfg, self->filter_out_class_ids);
            reopen_engine(self);
            break;
        case PROP_MODEL_ENGINEFILE:
            update_model_engine_file(self, g_value_get_string(value));
            break;
        case PROP_BATCH_SIZE:
            self->cfg.batch_size = g_value_get_uint(value);
            break;
        case PROP_INTERVAL:
            self->cfg.interval = g_value_get_uint(value);
            break;
        case PROP_GPU_DEVICE_ID:
            self->cfg.gpu_id = g_value_get_uint(value);
            break;
        case PROP_OUTPUT_WRITE_TO_FILE:
            self->raw_output_file_write = g_value_get_boolean(value);
            self->cfg.raw_output_file_write = self->raw_output_file_write;
            reopen_engine(self);
            break;
        case PROP_OUTPUT_CALLBACK:
            self->raw_cb = g_value_get_pointer(value);
            self->cfg.raw_output_cb = self->raw_cb;
            nvinfer_engine_set_raw_output_callback(self->engine, self->raw_cb, self->raw_cb_ud);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            self->raw_cb_ud = g_value_get_pointer(value);
            self->cfg.raw_output_cb_ud = self->raw_cb_ud;
            nvinfer_engine_set_raw_output_callback(self->engine, self->raw_cb, self->raw_cb_ud);
            break;
        case PROP_OUTPUT_TENSOR_META:
            self->cfg.output_tensor_meta = g_value_get_boolean(value);
            reopen_engine(self);
            break;
        case PROP_OUTPUT_INSTANCE_MASK:
            self->cfg.output_instance_mask = g_value_get_boolean(value);
            break;
        case PROP_INPUT_TENSOR_META:
            self->input_tensor_meta = g_value_get_boolean(value);
            self->cfg.input_tensor_meta = self->input_tensor_meta;
            break;
        case PROP_CLIP_OBJECT_OUTSIDE_ROI:
            self->clip_outside_roi = g_value_get_boolean(value);
            self->cfg.clip_object_outside_roi = self->clip_outside_roi;
            break;
        case PROP_CROP_OBJECTS_TO_ROI_BOUNDARY:
            self->crop_to_roi = g_value_get_boolean(value);
            self->cfg.crop_objects_to_roi_boundary = self->crop_to_roi;
            break;
        case PROP_STRONGLY_TYPED:
            self->strongly_typed = g_value_get_boolean(value);
            break;
        case PROP_DYNAMIC_PROPERTIES:
            g_free(self->dynamic_properties);
            self->dynamic_properties = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nvinfer_get_property(GObject *obj, guint prop_id, GValue *value, GParamSpec *pspec)
{
    GstNvInfer *self = GST_NVINFER(obj);
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->cfg.unique_id);
            break;
        case PROP_PROCESS_MODE:
            g_value_set_enum(value, (gint)self->cfg.process_mode);
            break;
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, self->config_path ? self->config_path : "");
            break;
        case PROP_OPERATE_ON_GIE_ID:
            g_value_set_int(value, self->operate_on_gie_id);
            break;
        case PROP_OPERATE_ON_CLASS_IDS:
            g_value_set_string(value, self->operate_on_class_ids ? self->operate_on_class_ids : "");
            break;
        case PROP_FILTER_OUT_CLASS_IDS:
            g_value_set_string(value, self->filter_out_class_ids ? self->filter_out_class_ids : "");
            break;
        case PROP_MODEL_ENGINEFILE:
            g_value_set_string(value, self->model_engine ? self->model_engine : "");
            break;
        case PROP_BATCH_SIZE:
            g_value_set_uint(value, self->cfg.batch_size);
            break;
        case PROP_INTERVAL:
            g_value_set_uint(value, self->cfg.interval);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->cfg.gpu_id);
            break;
        case PROP_OUTPUT_WRITE_TO_FILE:
            g_value_set_boolean(value, self->raw_output_file_write);
            break;
        case PROP_OUTPUT_CALLBACK:
            g_value_set_pointer(value, self->raw_cb);
            break;
        case PROP_OUTPUT_CALLBACK_USERDATA:
            g_value_set_pointer(value, self->raw_cb_ud);
            break;
        case PROP_OUTPUT_TENSOR_META:
            g_value_set_boolean(value, self->cfg.output_tensor_meta);
            break;
        case PROP_OUTPUT_INSTANCE_MASK:
            g_value_set_boolean(value, self->cfg.output_instance_mask);
            break;
        case PROP_INPUT_TENSOR_META:
            g_value_set_boolean(value, self->input_tensor_meta);
            break;
        case PROP_CLIP_OBJECT_OUTSIDE_ROI:
            g_value_set_boolean(value, self->clip_outside_roi);
            break;
        case PROP_CROP_OBJECTS_TO_ROI_BOUNDARY:
            g_value_set_boolean(value, self->crop_to_roi);
            break;
        case PROP_STRONGLY_TYPED:
            g_value_set_boolean(value, self->strongly_typed);
            break;
        case PROP_DYNAMIC_PROPERTIES:
            g_value_set_string(value, self->dynamic_properties ? self->dynamic_properties : "");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvinfer_start(GstBaseTransform *trans)
{
    GstNvInfer *self = GST_NVINFER(trans);
    g_rec_mutex_lock(&self->process_lock);
    if (!self->engine)
        self->engine = nvinfer_engine_open(&self->cfg);
    if (!self->engine && !self->dummy_warned) {
        GST_WARNING_OBJECT(self, "dummy passthrough (no MIGraphX program)");
        self->dummy_warned = TRUE;
    }
    log_compile_backend(self);
    self->skip_left = 0;
    self->buffer_index = 0;
    clear_object_history(self);
    /* Every start is treated as quiescent and nothing here verifies it; see
     * the MAINSTREAM_MIGRAPHX_GRAPH note at the top of this file. */
    if (g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0 && self->engine)
        (void)nvinfer_engine_prepare_primary(self->engine, TRUE);
    start_async_worker(self);
    /* Graph capture is an explicit opt-in and must happen before streaming
     * admits other HIP work, so that mode opens both contexts here. */
    if (g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0)
        start_primary_overlap(self, TRUE);
    g_rec_mutex_unlock(&self->process_lock);
    return TRUE;
}

static gboolean gst_nvinfer_stop(GstBaseTransform *trans)
{
    GstNvInfer *self = GST_NVINFER(trans);
    g_rec_mutex_lock(&self->process_lock);
    stop_primary_overlap(self);
    stop_async_worker(self);
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    clear_object_history(self);
    g_rec_mutex_unlock(&self->process_lock);
    return TRUE;
}

static gboolean gst_nvinfer_set_caps(GstBaseTransform *trans, GstCaps *incaps, GstCaps *outcaps)
{
    GstNvInfer *self = GST_NVINFER(trans);
    (void)outcaps;
    self->have_vinfo = gst_video_info_from_caps(&self->vinfo, incaps);
    return TRUE;
}

static NvDsBatchMeta *ensure_batch(GstBuffer *buf, gint w, gint h, guint frame_num)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        return batch;
    batch = nvds_create_batch_meta(1);
    if (!batch)
        return NULL;
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = w;
    fm->source_frame_height = h;
    fm->pipeline_width = (guint)w;
    fm->pipeline_height = (guint)h;
    /* A raw gst-launch buffer has no muxer. Leave frame 0 as 0 and number
     * the buffers we create after that, or every frame collapses into one. */
    fm->frame_num = frame_num;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    return batch;
}

static NvBufSurface *gst_nvinfer_peek_surface(GstBuffer *buf)
{
    NvBufSurface *surface;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"));
    if (surface)
        return surface;
    surface = gst_nv_mux_surface_meta_peek(buf);
    /* The copied meta already owns the surface lease. Qdata is an alias for
     * downstream consumers on this same GstBuffer, not another owner. */
    if (surface && gst_buffer_is_writable(buf))
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), surface, NULL);
    return surface;
}

typedef struct {
    GstNvInfer *self;
    NvDsBatchMeta *batch;
} TensorMetaInfer;

static gboolean infer_tensor_unit(const NvInferPreprocessUnit *unit, gpointer data)
{
    TensorMetaInfer *ctx = (TensorMetaInfer *)data;
    GstNvInfer *self = ctx->self;
    gboolean ok = FALSE;
    if (unit->gpu_id != self->cfg.gpu_id ||
        (self->cfg.infer_c > 0 && unit->channels != self->cfg.infer_c) ||
        (self->cfg.infer_h > 0 && unit->height != self->cfg.infer_h) ||
        (self->cfg.infer_w > 0 && unit->width != self->cfg.infer_w) ||
        (self->cfg.process_mode == PROCESS_MODEL_OBJECTS && !unit->object) ||
        (self->cfg.process_mode != PROCESS_MODEL_OBJECTS && unit->object)) {
        nvinfer_engine_set_fail_reason(self->engine, "preprocess unit does not match infer config");
        return FALSE;
    }
    nvinfer_engine_bind_tensor(self->engine, unit->tensor, unit->device, unit->channels,
                               unit->height, unit->width, (int)unit->roi.roi.left,
                               (int)unit->roi.roi.top, (int)unit->roi.roi.width,
                               (int)unit->roi.roi.height);
    nvinfer_engine_bind_sequence(self->engine, unit->sequence);
    nvinfer_engine_bind_classifier_roi(self->engine, unit->sequence > 0 ? unit->roi_live : NULL);
    nvinfer_engine_bind_tensor_transform(self->engine, (float)unit->roi.scale_ratio_x,
                                         (float)unit->roi.scale_ratio_y,
                                         (float)unit->roi.offset_left, (float)unit->roi.offset_top);
    if (g_getenv("MAINSTREAM_643_EVIDENCE"))
        nvinfer_evidence_arm_boxes(TRUE);
    if (unit->object)
        ok = nvinfer_engine_infer_object(self->engine, NULL, unit->frame, ctx->batch, unit->object);
    else
        ok = nvinfer_engine_infer_frame(self->engine, NULL, unit->frame, ctx->batch);
    if (ok && unit->frame && g_getenv("MAINSTREAM_643_EVIDENCE"))
        nvinfer_engine_note_preprocess_consumption(
            unit->tensor, unit->device, unit->channels, unit->height, unit->width,
            unit->tensor_name, unit->shape, unit->shape_len, unit->frame->source_id,
            (guint)unit->frame->frame_num, unit->frame->buf_pts, unit->roi.roi.left,
            unit->roi.roi.top, unit->roi.roi.width, unit->roi.roi.height, self->cfg.unique_id,
            self->input_tensor_meta);
    nvinfer_evidence_arm_boxes(FALSE);
    nvinfer_engine_bind_tensor(self->engine, NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    return ok;
}

static GstFlowReturn gst_nvinfer_transform_ip_locked(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvInfer *self = GST_NVINFER(trans);
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    NvBufSurface *surf;
    int w = 0, h = 0;
    gboolean mapped = FALSE;
    gboolean host_mapped = FALSE;
    GstFlowReturn flow = GST_FLOW_OK;

    if (self->have_vinfo) {
        w = GST_VIDEO_INFO_WIDTH(&self->vinfo);
        h = GST_VIDEO_INFO_HEIGHT(&self->vinfo);
    }
    /* GstBuffer copies drop qdata. Restore the leased device surface before
     * any inference skip so downstream HIP elements still receive it. */
    surf = gst_nvinfer_peek_surface(buf);
    if (!self->primary_overlap && !self->overlap_tried && surf &&
        surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        start_primary_overlap(self, FALSE);
        self->overlap_tried = TRUE;
    }
    /* buf is already writable here: this element is in-place and not
     * passthrough, so GstBaseTransform copied a shared input before the call.
     * It must not be replaced: the base class keeps its own pointer to it. */
    batch = ensure_batch(buf, w, h, self->buffer_index);
    if (!batch) {
        if (self->primary_overlap)
            return nvinfer_overlap_drain(self->primary_overlap);
        return GST_FLOW_OK;
    }
    /* Only a batch the batched path can take is overlapped. Any other buffer
     * (more frames than batch-size, no frames, a frame outside the filled
     * surface entries) keeps the synchronous path and its per-frame fallback. */
    gboolean overlap_candidate =
        self->primary_overlap && nvinfer_engine_primary_batch_eligible(self->engine, batch, surf);

    ++self->buffer_index;
    collect_async_results(self);
    if (!nvinfer_cfg_buffer_stabilized(&self->cfg, self->buffer_index)) {
        if (self->primary_overlap)
            return nvinfer_overlap_drain(self->primary_overlap);
        return GST_FLOW_OK;
    }

    gboolean skip_batch = FALSE;
    if (self->cfg.interval > 0) {
        if (self->skip_left > 0) {
            self->skip_left--;
            skip_batch = TRUE;
        }
        else
            self->skip_left = self->cfg.interval;
    }
    if (skip_batch && self->cfg.process_mode != PROCESS_MODEL_OBJECTS) {
        if (self->primary_overlap)
            return nvinfer_overlap_drain(self->primary_overlap);
        return GST_FLOW_OK;
    }

    if (overlap_candidate) {
        /* generate_output submits this once it holds the only reference to
         * buf, so the publisher never pushes a buffer the base class shares. */
        PrimaryJob *job = g_new0(PrimaryJob, 1);
        job->batch = batch;
        job->surface = surf;
        g_free(self->overlap_pending);
        self->overlap_pending = job;
        return GST_BASE_TRANSFORM_FLOW_DROPPED;
    }
    /* Older overlapped buffers go downstream first; this also reports a flow
     * their publication latched after the last submission. */
    if (self->primary_overlap) {
        GstFlowReturn drained = nvinfer_overlap_drain(self->primary_overlap);
        if (drained != GST_FLOW_OK)
            return drained;
    }

    /* Same qdata quark as mux wrap / convert peek. Dummy still reads device. */
    if (!self->async_worker && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        if (nvinfer_engine_note_device_surface(surf, 0))
            GST_WARNING_OBJECT(self, "nvinfer read CUDA_DEVICE NvBufSurface");
        nvinfer_engine_bind_surface(self->engine, surf, 0);
    }

    if (!nvinfer_engine_ready(self->engine)) {
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
        if (self->input_tensor_meta || self->cfg.output_tensor_meta) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND,
                              ("nvinfer model backend unavailable for tensor metadata"),
                              ("configure a loadable model before requesting tensor metadata"));
            return GST_FLOW_ERROR;
        }
        return GST_FLOW_OK;
    }

    if (self->input_tensor_meta) {
        gchar *error = NULL;
        TensorMetaInfer ctx = {self, batch};
        int consumed = self->async_worker
                           ? -1
                           : nvinfer_preprocess_meta_foreach(batch, self->cfg.unique_id,
                                                             self->cfg.network_input_order,
                                                             infer_tensor_unit, &ctx, &error);
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
        /* Full-frame sequence models emit no tensor until the window is full.
         * A present but invalid meta (consumed < 0) is still an error. */
        if (consumed >= 0)
            return GST_FLOW_OK;
        const char *why = nvinfer_engine_fail_reason(self->engine);
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("preprocess tensor metadata inference failed"),
                          ("%s%s%s",
                           error ? error
                           : consumed == 0
                               ? "no matching preprocess tensor metadata"
                               : "asynchronous tensor metadata inference is unsupported",
                           why && why[0] ? ": " : "", why && why[0] ? why : ""));
        g_free(error);
        return GST_FLOW_ERROR;
    }

    if (self->async_worker)
        mapped = TRUE;
    else if ((!surf || surf->memType != NVBUF_MEM_CUDA_DEVICE) && self->have_vinfo &&
             gst_video_frame_map(&vf, &self->vinfo, buf, GST_MAP_READ)) {
        mapped = TRUE;
        host_mapped = TRUE;
    }
    if (!mapped && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE)
        mapped = TRUE;
    if (!mapped) {
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
        return GST_FLOW_OK;
    }

    if (!host_mapped && !self->async_worker &&
        nvinfer_engine_primary_batch_supported(self->engine, surf)) {
        NvInferPrimaryResult result =
            nvinfer_engine_process_primary_batch(self->engine, batch, surf);
        if (result == NVINFER_PRIMARY_SUCCEEDED) {
            nvinfer_engine_bind_surface(self->engine, NULL, 0);
            return GST_FLOW_OK;
        }
        if (result == NVINFER_PRIMARY_FAILED) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("primary batch inference failed"),
                              ("%s", nvinfer_engine_fail_reason(self->engine)));
            nvinfer_engine_bind_surface(self->engine, NULL, 0);
            return GST_FLOW_ERROR;
        }
        GST_WARNING_OBJECT(self, "batched primary inference unavailable; using per-frame fallback");
    }

    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        GstVideoFrame *vfptr = host_mapped ? &vf : NULL;
        if (!fm)
            continue;
        if (!self->async_worker && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE) {
            if (!surf->surfaceList || fm->batch_id >= surf->numFilled ||
                fm->batch_id >= surf->batchSize) {
                flow = GST_FLOW_ERROR;
                break;
            }
            nvinfer_engine_bind_surface(self->engine, surf, fm->batch_id);
        }
        if (self->cfg.process_mode == PROCESS_MODEL_OBJECTS) {
            /* A secondary detector may append children to obj_meta_list. Only
             * objects present on entry are candidates for this GIE pass. */
            GPtrArray *candidates = g_ptr_array_new();
            for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next)
                if (ol->data)
                    g_ptr_array_add(candidates, ol->data);
            for (guint i = 0; i < candidates->len; i++) {
                NvDsObjectMeta *obj = g_ptr_array_index(candidates, i);
                GST_LOG_OBJECT(self, "secondary candidate uid=%d class=%d rect=%.1fx%.1f",
                               obj->unique_component_id, obj->class_id, obj->rect_params.width,
                               obj->rect_params.height);
                gboolean selected =
                    nvinfer_cfg_select_object(&self->cfg, obj->unique_component_id, obj->class_id,
                                              obj->rect_params.width, obj->rect_params.height);
                GST_LOG_OBJECT(
                    self, "select secondary uid=%d class=%d cfg-uid=%d cfg-classes=%u result=%d",
                    obj->unique_component_id, obj->class_id, self->cfg.operate_on_gie_id,
                    self->cfg.n_operate_on_class_ids, selected);
                if (!selected)
                    continue;
                GST_LOG_OBJECT(self, "selected secondary uid=%d class=%d async=%d",
                               obj->unique_component_id, obj->class_id, self->async_worker != NULL);
                gchar *key = NULL;
                ObjectHistory *history = NULL;
                if (obj->object_id != UNTRACKED_OBJECT_ID) {
                    key = g_strdup_printf("%u:%d:%" G_GUINT64_FORMAT, fm->source_id,
                                          obj->unique_component_id, obj->object_id);
                    history = g_hash_table_lookup(self->object_history, key);
                }
                if (self->async_worker) {
                    if (!key) /* asynchronous attachment requires a tracker ID */
                        continue;
                    if (history)
                        restore_classifier(history, obj, batch);
                    if (skip_batch) {
                        if (history)
                            history->last_seen_buffer = self->buffer_index;
                        g_free(key);
                        continue;
                    }
                    if (!should_reinfer(self, history, obj, fm->frame_num)) {
                        history->last_seen_buffer = self->buffer_index;
                        g_free(key);
                        continue;
                    }
                    if (self->async_outstanding >= MAX_ASYNC_OUTSTANDING) {
                        if (history)
                            history->last_seen_buffer = self->buffer_index;
                        g_free(key);
                        continue;
                    }
                    if (!history) {
                        history = g_new0(ObjectHistory, 1);
                        history->source_id = fm->source_id;
                        history->labels = g_ptr_array_new_with_free_func(free_label_snapshot);
                        g_hash_table_insert(self->object_history, key, history);
                    }
                    else
                        g_free(key);
                    mark_inferred(history, obj, fm->frame_num, self->buffer_index);
                    history->pending = TRUE;
                    AsyncTask *task = g_new0(AsyncTask, 1);
                    task->buffer = gst_buffer_ref(buf);
                    task->vinfo = self->vinfo;
                    task->have_vinfo = self->have_vinfo;
                    task->batch_id = fm->batch_id;
                    task->source_id = fm->source_id;
                    task->source_width = fm->source_frame_width
                                             ? fm->source_frame_width
                                             : (guint)GST_VIDEO_INFO_WIDTH(&self->vinfo);
                    task->source_height = fm->source_frame_height
                                              ? fm->source_frame_height
                                              : (guint)GST_VIDEO_INFO_HEIGHT(&self->vinfo);
                    task->component_id = obj->unique_component_id;
                    task->class_id = obj->class_id;
                    task->object_id = obj->object_id;
                    task->frame_num = fm->frame_num;
                    task->generation = source_epoch(self, fm->source_id);
                    task->left = obj->rect_params.left;
                    task->top = obj->rect_params.top;
                    task->width = obj->rect_params.width;
                    task->height = obj->rect_params.height;
                    task->key = g_strdup_printf("%u:%d:%" G_GUINT64_FORMAT, fm->source_id,
                                                obj->unique_component_id, obj->object_id);
                    self->async_outstanding++;
                    g_async_queue_push(self->async_tasks, task);
                    continue;
                }
                GST_LOG_OBJECT(self,
                               "sync secondary uid=%d class=%d object=%" G_GUINT64_FORMAT
                               " skip=%d history=%d interval=%u",
                               obj->unique_component_id, obj->class_id, obj->object_id, skip_batch,
                               history != NULL, self->cfg.secondary_reinfer_interval);
                if (skip_batch) {
                    if (history)
                        history->last_seen_buffer = self->buffer_index;
                    if (history && self->cfg.network_type == 1)
                        restore_classifier(history, obj, batch);
                    g_free(key);
                    continue;
                }
                if (history && !should_reinfer(self, history, obj, fm->frame_num)) {
                    history->last_seen_buffer = self->buffer_index;
                    if (self->cfg.network_type == 1)
                        restore_classifier(history, obj, batch);
                    g_free(key);
                    continue;
                }
                GST_LOG_OBJECT(self, "calling infer object uid=%d class=%d",
                               obj->unique_component_id, obj->class_id);
                if (!nvinfer_engine_infer_object(self->engine, vfptr, fm, batch, obj)) {
                    flow = GST_FLOW_ERROR;
                    g_free(key);
                    break;
                }
                if (key) {
                    if (!history) {
                        history = g_new0(ObjectHistory, 1);
                        history->source_id = fm->source_id;
                        history->labels = g_ptr_array_new_with_free_func(free_label_snapshot);
                        g_hash_table_insert(self->object_history, key, history);
                    }
                    else
                        g_free(key);
                    mark_inferred(history, obj, fm->frame_num, self->buffer_index);
                    if (self->cfg.network_type == 1)
                        remember_classifier(history, obj, self->cfg.unique_id);
                }
            }
            g_ptr_array_unref(candidates);
        }
        else {
            if (!nvinfer_engine_infer_frame(self->engine, vfptr, fm, batch))
                flow = GST_FLOW_ERROR;
        }
    }
    if (self->buffer_index % 256 == 0)
        g_hash_table_foreach_remove(self->object_history, history_is_stale, &self->buffer_index);
    if (host_mapped)
        gst_video_frame_unmap(&vf);
    if (!self->async_worker)
        nvinfer_engine_bind_surface(self->engine, NULL, 0);
    return flow;
}

/* transform_ip only prepares an overlapped buffer. The hand-off happens here,
 * where the base class has released its input reference: the job takes the
 * remaining one, so the buffer is writable for whoever receives it even when
 * the publisher pushes it before this call returns. Reporting "no output now"
 * instead of FLOW_DROPPED also keeps GstBaseTransform from counting a drop and
 * marking the next buffer it pushes itself as DISCONT. */
static GstFlowReturn gst_nvinfer_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvInfer *self = GST_NVINFER(trans);
    g_rec_mutex_lock(&self->process_lock);
    GstFlowReturn ret = gst_nvinfer_transform_ip_locked(trans, buf);
    g_rec_mutex_unlock(&self->process_lock);
    return ret;
}

static GstFlowReturn gst_nvinfer_generate_output(GstBaseTransform *trans, GstBuffer **outbuf)
{
    GstNvInfer *self = GST_NVINFER(trans);
    g_clear_pointer(&self->overlap_pending, g_free);
    GstFlowReturn flow =
        GST_BASE_TRANSFORM_CLASS(gst_nvinfer_parent_class)->generate_output(trans, outbuf);
    PrimaryJob *job = self->overlap_pending;
    self->overlap_pending = NULL;
    if (!job)
        return flow;
    job->buffer = *outbuf;
    *outbuf = NULL;
    return nvinfer_overlap_submit(self->primary_overlap, job);
}

/* REST /api/v1/infer/set-interval: DS gst_nvinfer_sink_event sets the
 * element interval from GST_NVEVENT_INFER_INTERVAL_UPDATE, whatever stream
 * sent it. Serialized, so this runs between buffers on the streaming thread. */
static gboolean gst_nvinfer_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvInfer *self = GST_NVINFER(trans);

    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_INFER_INTERVAL_UPDATE) {
        gchar *stream_id = NULL;
        guint interval = self->cfg.interval;

        gst_nvevent_parse_infer_interval_update(event, &stream_id, &interval);
        GST_INFO_OBJECT(self, "infer-interval-update stream %s: interval %u -> %u",
                        stream_id ? stream_id : "?", self->cfg.interval, interval);
        self->cfg.interval = interval;
        if (self->skip_left > interval)
            self->skip_left = interval;
        g_free(stream_id);
    }
    else if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_STREAM_EOS ||
             (guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_PAD_DELETED) {
        guint source_id = 0;
        const GstStructure *s = gst_event_get_structure(event);
        if (s && gst_structure_get_uint(s, "source-id", &source_id))
            invalidate_source(self, source_id);
    }
    if (self->primary_overlap) {
        GstEventType type = GST_EVENT_TYPE(event);
        if (type == GST_EVENT_FLUSH_START) {
            nvinfer_overlap_flush(self->primary_overlap);
        }
        else if (type == GST_EVENT_FLUSH_STOP) {
            nvinfer_overlap_stop(self->primary_overlap);
            g_atomic_int_set(&self->overlap_error_posted, 0);
            nvinfer_overlap_start(self->primary_overlap);
        }
        else if (GST_EVENT_IS_SERIALIZED(event)) {
            GstFlowReturn drained = nvinfer_overlap_drain(self->primary_overlap);
            /* The drain reports the flow latched by any earlier push, so only
             * a fatal one stops the event: downstream EOS or flushing is not
             * an error and the event still has to travel. */
            if (drained == GST_FLOW_NOT_LINKED || drained < GST_FLOW_EOS) {
                /* One error per failure: a failed slot already posted its own. */
                if (g_atomic_int_compare_and_exchange(&self->overlap_error_posted, 0, 1)) {
                    GST_ELEMENT_ERROR(self, STREAM, FAILED, ("failed to drain primary inference"),
                                      ("%s: buffer/event ordering could not be preserved",
                                       gst_flow_get_name(drained)));
                }
                gst_event_unref(event);
                return FALSE;
            }
        }
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nvinfer_parent_class)->sink_event(trans, event);
}

static void gst_nvinfer_finalize(GObject *obj)
{
    GstNvInfer *self = GST_NVINFER(obj);
    stop_primary_overlap(self);
    stop_async_worker(self);
    nvinfer_engine_close(self->engine);
    self->engine = NULL;
    nvinfer_cfg_clear(&self->cfg);
    g_free(self->config_path);
    g_free(self->operate_on_class_ids);
    g_free(self->filter_out_class_ids);
    g_free(self->model_engine);
    g_free(self->dynamic_properties);
    if (self->object_history)
        g_hash_table_destroy(self->object_history);
    if (self->source_epochs)
        g_hash_table_destroy(self->source_epochs);
    g_rec_mutex_clear(&self->process_lock);
    G_OBJECT_CLASS(gst_nvinfer_parent_class)->finalize(obj);
}

static void gst_nvinfer_class_init(GstNvInferClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *gstelement_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvinfer_debug, "nvinfer", 0, "nvinfer (MIGraphX)");

    gobject_class->set_property = gst_nvinfer_set_property;
    gobject_class->get_property = gst_nvinfer_get_property;
    gobject_class->finalize = gst_nvinfer_finalize;

    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID", "Unique ID for the element", 0, G_MAXUINT,
                          DEFAULT_UNIQUE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_PROCESS_MODE,
        g_param_spec_enum("process-mode", "Process Mode", "Infer processing mode",
                          gst_nvinfer_process_mode_get_type(), DEFAULT_PROCESS_MODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE_PATH,
        g_param_spec_string("config-file-path", "Config File Path",
                            "Path to the configuration file for this instance of nvinfer", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_BATCH_SIZE,
                                    g_param_spec_uint("batch-size", "Batch Size",
                                                      "Maximum batch size for inference", 1,
                                                      NVDSINFER_MAX_BATCH_SIZE, DEFAULT_BATCH_SIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("interval", "Interval",
                          "Specifies number of consecutive batches to be skipped for inference", 0,
                          G_MAXINT, DEFAULT_INTERVAL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_GIE_ID,
        g_param_spec_int("infer-on-gie-id", "Infer on Gie ID",
                         "Infer on metadata generated by GIE with this unique ID", -1, G_MAXINT,
                         DEFAULT_OPERATE_ON_GIE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OPERATE_ON_CLASS_IDS,
        g_param_spec_string("infer-on-class-ids", "Operate on Class ids",
                            "Operate on objects with specified class ids", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_FILTER_OUT_CLASS_IDS,
        g_param_spec_string("filter-out-class-ids", "Ignore metadata for class ids",
                            "Ignore metadata for objects of specified class ids", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MODEL_ENGINEFILE,
        g_param_spec_string("model-engine-file", "Model Engine File",
                            "Absolute path to the serialized engine / ONNX / .mxr", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS |
                                GST_PARAM_MUTABLE_PLAYING));
    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint("gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT,
                          DEFAULT_GPU_DEVICE_ID, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_WRITE_TO_FILE,
        g_param_spec_boolean("raw-output-file-write", "Raw Output File Write",
                             "Write raw inference output to file", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK,
        g_param_spec_pointer("raw-output-generated-callback", "Raw Output Generated Callback",
                             "Pointer to the raw output generated callback function",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_CALLBACK_USERDATA,
        g_param_spec_pointer("raw-output-generated-userdata", "Raw Output Generated UserData",
                             "Pointer to the userdata for the raw output callback",
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_TENSOR_META,
        g_param_spec_boolean("output-tensor-meta", "Output Tensor Meta",
                             "Attach inference tensor outputs as buffer metadata", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_OUTPUT_INSTANCE_MASK,
        g_param_spec_boolean("output-instance-mask", "Output Instance Mask",
                             "Instance mask expected in network output", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_INPUT_TENSOR_META,
        g_param_spec_boolean("input-tensor-meta", "Input Tensor Meta",
                             "Use preprocessed input tensors attached as metadata", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CLIP_OBJECT_OUTSIDE_ROI,
        g_param_spec_boolean("clip-object-outside-roi", "Clip Object Outside Roi",
                             "Clip the object bounding-box which lies outside the roi", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_CROP_OBJECTS_TO_ROI_BOUNDARY,
        g_param_spec_boolean("crop-objects-to-roi-boundary", "Crop Object to Roi Boundary",
                             "Clip the object bounding-box which lies outside the roi boundary",
                             FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_STRONGLY_TYPED,
        g_param_spec_boolean("strongly-typed", "Strongly Typed",
                             "Accepted TensorRT flag; no-op on MIGraphX", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_DYNAMIC_PROPERTIES,
        g_param_spec_string("dynamic-properties", "Dynamic Properties",
                            "Accepted TensorRT/trtexec key=value pairs; no-op on MIGraphX", "",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

    gst_nvinfer_signals[SIGNAL_MODEL_UPDATED] =
        g_signal_new("model-updated", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                     NULL, G_TYPE_NONE, 2, G_TYPE_INT, G_TYPE_STRING);

    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&sink_tmpl));
    gst_element_class_add_pad_template(gstelement_class, gst_static_pad_template_get(&src_tmpl));
    gst_element_class_set_static_metadata(gstelement_class, "NvInfer plugin", "Filter/Video",
                                          "DeepStream-compatible nvinfer (MIGraphX backend)",
                                          "mainstream contributors");

    bt->start = gst_nvinfer_start;
    bt->stop = gst_nvinfer_stop;
    bt->set_caps = gst_nvinfer_set_caps;
    bt->transform_ip = gst_nvinfer_transform_ip;
    bt->generate_output = gst_nvinfer_generate_output;
    bt->sink_event = gst_nvinfer_sink_event;
}

static void gst_nvinfer_init(GstNvInfer *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
    nvinfer_cfg_init(&self->cfg);
    self->config_path = g_strdup("");
    self->operate_on_class_ids = g_strdup("");
    self->filter_out_class_ids = g_strdup("");
    self->model_engine = g_strdup("");
    self->dynamic_properties = g_strdup("");
    self->operate_on_gie_id = DEFAULT_OPERATE_ON_GIE_ID;
    self->clip_outside_roi = TRUE;
    self->object_history =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_object_history);
    self->source_epochs = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    g_rec_mutex_init(&self->process_lock);
}

gboolean gst_nvinfer_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvinfer", GST_RANK_PRIMARY, GST_TYPE_NVINFER);
}
