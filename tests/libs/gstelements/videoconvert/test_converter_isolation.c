/* SPDX-License-Identifier: Apache-2.0 */
/* Converter instances own their VA import cache, copy context and HIP scratch.
 *
 * - Independent instances make progress at the same time: one blocked
 *   conversion must not hold up another instance.
 * - Within one instance the import-to-release section stays serialized.
 * - A private scratch that could not be allocated is retried; until then the
 *   device path uses the helper's locked shared scratch, and the host frame
 *   path never touches the unlocked shared one.
 * - Output surfaces released by downstream threads are reused safely.
 * - Without a downstream pool, outputs are recycled through a pool of ours.
 * - Same-size VA NV12 input is written into a device output by the VA stage
 *   itself, with recycled outputs; when that output cannot be allocated, the
 *   VA stage refuses (from then on), or MAINSTREAM_CONVERT_VA_TARGET=0, the
 *   import path converts instead.
 *
 * Public allocation and pixel storage are real; only the hardware stages are
 * replaced with -Wl,--wrap so the contract runs without a GPU. */
#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>
#include "convert.h"
#include "gstnvvideoconvert.h"
#include "../../../../src/libs/surface/nvbufsurface_priv.h"

typedef struct {
    guint index;
} Cache;
static GMutex lock;
static GCond cond;
static guint next_cache, active[8], peak[8], total, peak_total;
static gboolean pair, timed_out, fail_import, fail_convert, fail_scratch;
static GstNvHipScratch *last_scratch;
static guint frame_hip_calls, frame_hip_scratch_calls;
static GstNvHipScratch *last_frame_scratch;
static guint output_allocations;
static _Thread_local guint current_cache;
static _Thread_local gboolean importing;

static gboolean fail_pool_config;
static gboolean target_ok, fail_target_alloc;
static guint target_calls, import_calls;

static gboolean fail_descriptor_ref, fail_descriptor_wrap;

int __real_NvBufSurfaceCreate(NvBufSurface **, uint32_t, NvBufSurfaceCreateParams *);
int __real_nvbuf_surface_ref_internal(NvBufSurface *);
GstMemory *__real_gst_memory_new_wrapped(GstMemoryFlags, gpointer, gsize, gsize, gsize, gpointer,
                                         GDestroyNotify);

/* The converter's own surface references and wrapped memories can be refused. */
int __wrap_nvbuf_surface_ref_internal(NvBufSurface *surface)
{
    return fail_descriptor_ref ? -1 : __real_nvbuf_surface_ref_internal(surface);
}

GstMemory *__wrap_gst_memory_new_wrapped(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                         gsize offset, gsize size, gpointer user_data,
                                         GDestroyNotify notify)
{
    if (fail_descriptor_wrap)
        return NULL;
    return __real_gst_memory_new_wrapped(flags, data, maxsize, offset, size, user_data, notify);
}
gboolean __real_gst_buffer_pool_set_config(GstBufferPool *, GstStructure *);

gboolean __wrap_gst_buffer_pool_set_config(GstBufferPool *pool, GstStructure *config)
{
    if (fail_pool_config) {
        gst_structure_free(config);
        return FALSE;
    }
    return __real_gst_buffer_pool_set_config(pool, config);
}

GstNvHipScratch *__wrap_gst_nv_hip_scratch_new(void)
{
    return fail_scratch ? NULL : (GstNvHipScratch *)g_malloc0(1);
}

void __wrap_gst_nv_hip_scratch_free(GstNvHipScratch *scratch)
{
    g_free(scratch);
}

/* Device surfaces are host storage labelled as device memory. */
int __wrap_NvBufSurfaceCreate(NvBufSurface **out, uint32_t n, NvBufSurfaceCreateParams *params)
{
    /* The VA target output is the only non-contiguous device request. */
    if (fail_target_alloc && !importing && params->memType == NVBUF_MEM_CUDA_DEVICE &&
        !params->isContiguous)
        return -1;
    NvBufSurfaceCreateParams cpu = *params;
    cpu.memType = NVBUF_MEM_SYSTEM;
    int rc = __real_NvBufSurfaceCreate(out, n, &cpu);
    if (!rc) {
        (*out)->memType = params->memType;
        if (!importing)
            __atomic_fetch_add(&output_allocations, 1, __ATOMIC_RELAXED);
    }
    return rc;
}

/* The stand-in's device storage is the host storage: nothing to flush. */
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surface, int index, int plane)
{
    (void)index;
    (void)plane;
    return surface ? 0 : -1;
}

GstNvConvertVaCache *__wrap_gst_nv_convert_va_cache_new(void)
{
    Cache *cache = g_new0(Cache, 1);
    cache->index = __atomic_fetch_add(&next_cache, 1, __ATOMIC_RELAXED) % G_N_ELEMENTS(active);
    return (GstNvConvertVaCache *)cache;
}

void __wrap_gst_nv_convert_va_cache_free(GstNvConvertVaCache *cache)
{
    g_free(cache);
}

NvBufSurface *__wrap_gst_nv_convert_import_va_buffer_ready(GstNvConvertVaCache *cache,
                                                           GstBuffer *input,
                                                           const GstVideoInfo *info, guint gpu,
                                                           gboolean *ready)
{
    *ready = FALSE;
    import_calls++;
    if (fail_import)
        return NULL;
    current_cache = ((Cache *)cache)->index;
    NvBufSurfaceCreateParams params = {0};
    params.width = GST_VIDEO_INFO_WIDTH(info);
    params.height = GST_VIDEO_INFO_HEIGHT(info);
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    params.gpuId = gpu;
    NvBufSurface *surface = NULL;
    importing = TRUE;
    g_assert_cmpint(__wrap_NvBufSurfaceCreate(&surface, 1, &params), ==, 0);
    importing = FALSE;
    surface->numFilled = 1;
    guint8 marker = 0;
    g_assert_cmpuint(gst_buffer_extract(input, 0, &marker, 1), ==, 1);
    memset(surface->surfaceList[0].dataPtr, marker, surface->surfaceList[0].dataSize);
    *ready = TRUE;
    return surface;
}

gboolean __wrap_gst_nv_convert_va_ready_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *input,
                                                    guint input_index, NvBufSurface *output,
                                                    guint output_index, const GstNvCrop *src,
                                                    const GstNvCrop *dst, gint interpolation,
                                                    gint flip, gboolean allow_odd)
{
    (void)src;
    (void)dst;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    g_mutex_lock(&lock);
    last_scratch = scratch;
    active[current_cache]++;
    peak[current_cache] = MAX(peak[current_cache], active[current_cache]);
    total++;
    peak_total = MAX(peak_total, total);
    g_cond_broadcast(&cond);
    if (pair) {
        gint64 deadline = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
        while (peak_total < 2 && g_cond_wait_until(&cond, &lock, deadline))
            ;
        timed_out |= peak_total < 2;
    }
    g_mutex_unlock(&lock);
    /* A real synchronous conversion owns its scratch until completion. */
    if (pair)
        g_usleep(20000);
    g_assert_cmpuint(input->surfaceList[input_index].dataSize, ==,
                     output->surfaceList[output_index].dataSize);
    memcpy(output->surfaceList[output_index].dataPtr, input->surfaceList[input_index].dataPtr,
           input->surfaceList[input_index].dataSize);
    g_mutex_lock(&lock);
    active[current_cache]--;
    total--;
    g_mutex_unlock(&lock);
    return !fail_convert;
}

/* The VA stage writing a device output: the input's marker fills it. Off by
 * default, so the cases above keep converting through the import path. */
gboolean __wrap_gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache, GstBuffer *input,
                                                    const GstVideoInfo *info, NvBufSurface *output,
                                                    guint output_index)
{
    (void)cache;
    (void)info;
    if (!target_ok)
        return FALSE;
    target_calls++;
    guint8 marker = 0;
    g_assert_cmpuint(gst_buffer_extract(input, 0, &marker, 1), ==, 1);
    memset(output->surfaceList[output_index].dataPtr, marker,
           output->surfaceList[output_index].dataSize);
    return TRUE;
}

/* Host frame path: the HIP stages report "not handled", so the element falls
 * back to its CPU conversion. Only the calls are recorded. */
gboolean __wrap_gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                         const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                         gint interpolation, gint flip, gboolean allow_odd)
{
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    frame_hip_calls++;
    return FALSE;
}

gboolean __wrap_gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                                 GstVideoFrame *out, const GstNvCrop *src_crop,
                                                 const GstNvCrop *dst_crop, gint interpolation,
                                                 gint flip, gboolean allow_odd, gboolean in_nvmm,
                                                 gboolean out_nvmm)
{
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    (void)in_nvmm;
    (void)out_nvmm;
    frame_hip_scratch_calls++;
    last_frame_scratch = scratch;
    return FALSE;
}

/* Device-to-device conversion: same-size copy of the input surface's bytes. */
gboolean __wrap_gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                                   guint in_idx, NvBufSurface *out, guint out_idx,
                                                   const GstNvCrop *src, const GstNvCrop *dst,
                                                   gint interpolation, gint flip,
                                                   gboolean allow_odd)
{
    (void)scratch;
    (void)src;
    (void)dst;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    if (in->surfaceList[in_idx].dataSize != out->surfaceList[out_idx].dataSize)
        return FALSE;
    memcpy(out->surfaceList[out_idx].dataPtr, in->surfaceList[in_idx].dataPtr,
           in->surfaceList[in_idx].dataSize);
    return TRUE;
}

gboolean __wrap_gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                         const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                         gint interpolation, gint flip, gboolean allow_odd)
{
    (void)in;
    (void)out;
    (void)src_crop;
    (void)dst_crop;
    (void)interpolation;
    (void)flip;
    (void)allow_odd;
    return FALSE;
}

typedef struct {
    GstElement *element;
    guint8 marker;
    GstFlowReturn flow;
} Job;

static gpointer convert(gpointer data)
{
    Job *job = data;
    GstBuffer *input = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    GstBuffer *output = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    gst_buffer_memset(input, 0, job->marker, gst_buffer_get_size(input));
    job->flow = GST_BASE_TRANSFORM_GET_CLASS(job->element)
                    ->transform(GST_BASE_TRANSFORM(job->element), input, output);
    if (job->flow == GST_FLOW_OK) {
        NvBufSurface *surface = gst_nv_convert_peek_surface(output);
        g_assert_nonnull(surface);
        const guint8 *bytes = surface->surfaceList[0].dataPtr;
        for (guint i = 0; i < surface->surfaceList[0].dataSize; i++)
            g_assert_cmpuint(bytes[i], ==, job->marker);
    }
    gst_buffer_unref(input);
    gst_buffer_unref(output);
    return NULL;
}

static gpointer convert_repeated(gpointer data)
{
    for (guint i = 0; i < 32; i++) {
        convert(data);
        g_assert_cmpint(((Job *)data)->flow, ==, GST_FLOW_OK);
    }
    return NULL;
}

static GstElement *make_converter(const char *in_caps, const char *out_caps)
{
    GstElement *element = g_object_new(GST_TYPE_NVVIDEOCONVERT, NULL);
    GstCaps *input = gst_caps_from_string(in_caps);
    GstCaps *output = gst_caps_from_string(out_caps);
    g_assert_true(GST_BASE_TRANSFORM_GET_CLASS(element)->set_caps(GST_BASE_TRANSFORM(element),
                                                                  input, output));
    gst_caps_unref(input);
    gst_caps_unref(output);
    return element;
}

static GstElement *converter(void)
{
    return make_converter(
        "video/x-raw(memory:VAMemory),format=NV12,width=16,height=16,framerate=30/1",
        "video/x-raw(memory:NVMM),format=NV12,width=16,height=16,framerate=30/1");
}

/* Downstream threads drop their output references while the streaming thread
 * converts the next frame and looks for a reusable output surface. */
typedef struct {
    GAsyncQueue *queue;
    guint released;
} Releaser;

static gpointer release_outputs(gpointer data)
{
    Releaser *releaser = data;
    for (;;) {
        GstBuffer *buffer = g_async_queue_pop(releaser->queue);
        if (GST_IS_EVENT(buffer)) {
            gst_event_unref(GST_EVENT(buffer));
            return NULL;
        }
        g_usleep(g_random_int_range(0, 200));
        gst_buffer_unref(buffer);
        releaser->released++;
    }
}

static void concurrent_release_case(void)
{
    GstElement *element = converter();
    Releaser releaser = {g_async_queue_new(), 0};
    GThread *thread = g_thread_new("downstream-release", release_outputs, &releaser);
    for (guint i = 0; i < 256; i++) {
        GstBuffer *input = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
        GstBuffer *output = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
        gst_buffer_memset(input, 0, (guint8)i, gst_buffer_get_size(input));
        GstFlowReturn flow = GST_BASE_TRANSFORM_GET_CLASS(element)->transform(
            GST_BASE_TRANSFORM(element), input, output);
        g_assert_cmpint(flow, ==, GST_FLOW_OK);
        NvBufSurface *surface = gst_nv_convert_peek_surface(output);
        g_assert_nonnull(surface);
        g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, (guint8)i);
        gst_buffer_unref(input);
        g_async_queue_push(releaser.queue, output);
    }
    g_async_queue_push(releaser.queue, gst_event_new_eos());
    g_thread_join(thread);
    g_assert_cmpuint(releaser.released, ==, 256);
    g_async_queue_unref(releaser.queue);
    gst_object_unref(element);
}

static void host_frame_case(void)
{
    const char *raw = "video/x-raw,format=NV12,width=16,height=16,framerate=30/1";
    Job job = {NULL, 41, GST_FLOW_ERROR};
    /* No private scratch yet: the host path must not borrow the unlocked
     * process-wide scratch; it falls back to the CPU conversion. */
    fail_scratch = TRUE;
    job.element = make_converter(raw, raw);
    frame_hip_calls = frame_hip_scratch_calls = 0;
    GstBuffer *input = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    GstBuffer *output = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
    /* Luma 41 over neutral chroma: the colour round trip keeps the luma. */
    gst_buffer_memset(input, 0, job.marker, 16 * 16);
    gst_buffer_memset(input, 16 * 16, 128, 16 * 16 / 2);
    job.flow = GST_BASE_TRANSFORM_GET_CLASS(job.element)
                   ->transform(GST_BASE_TRANSFORM(job.element), input, output);
    g_assert_cmpint(job.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(frame_hip_calls, ==, 0);
    g_assert_cmpuint(frame_hip_scratch_calls, ==, 0);
    /* Once allocation succeeds, the instance uses its own scratch. */
    fail_scratch = FALSE;
    job.flow = GST_BASE_TRANSFORM_GET_CLASS(job.element)
                   ->transform(GST_BASE_TRANSFORM(job.element), input, output);
    g_assert_cmpint(job.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(frame_hip_calls, ==, 0);
    g_assert_cmpuint(frame_hip_scratch_calls, ==, 1);
    g_assert_nonnull(last_frame_scratch);
    GstMapInfo map;
    g_assert_true(gst_buffer_map(output, &map, GST_MAP_READ));
    g_assert_cmpint(ABS((gint)map.data[0] - job.marker), <=, 1);
    gst_buffer_unmap(output, &map);
    gst_buffer_unref(input);
    gst_buffer_unref(output);
    gst_object_unref(job.element);
}

/* DeepStream contract for memory:NVMM buffers: the buffer's one GstMemory maps
 * as the NvBufSurface describing the frame (the stock sample apps read it with
 * gst_buffer_map, src/apps/sample_apps/deepstream-test4/deepstream_test4_app.c,
 * and gst-nvimage/gstnvimagedec.cpp sizes its NVMM output to
 * sizeof(NvBufSurface)). Returns that surface, or NULL. */
static NvBufSurface *mapped_descriptor(GstBuffer *buffer)
{
    GstMapInfo map;
    NvBufSurface *surface = NULL;
    if (gst_buffer_n_memory(buffer) != 1 || !gst_buffer_map(buffer, &map, GST_MAP_READ))
        return NULL;
    if (map.size == sizeof(NvBufSurface))
        surface = (NvBufSurface *)map.data;
    gst_buffer_unmap(buffer, &map);
    return surface;
}

static NvBufSurface *memory_descriptor(GstMemory *memory)
{
    GstMapInfo map;
    NvBufSurface *surface = NULL;
    if (!gst_memory_map(memory, &map, GST_MAP_READ))
        return NULL;
    if (map.size == sizeof(NvBufSurface))
        surface = (NvBufSurface *)map.data;
    gst_memory_unmap(memory, &map);
    return surface;
}

/* The mapped descriptor describes the negotiated output frame and holds the
 * converted pixels; in-tree consumers that read qdata see the same surface. */
static NvBufSurface *assert_descriptor(GstBuffer *buffer, guint8 marker)
{
    NvBufSurface *surface = mapped_descriptor(buffer);
    g_assert_nonnull(surface);
    g_assert_true(surface == gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                                       g_quark_from_static_string("nvbufsurface")));
    g_assert_true(surface == gst_nv_convert_peek_surface(buffer));
    g_assert_cmpuint(surface->batchSize, >=, 1);
    g_assert_cmpuint(surface->numFilled, ==, 1);
    g_assert_cmpint(surface->memType, ==, NVBUF_MEM_CUDA_DEVICE);
    g_assert_nonnull(surface->surfaceList);
    g_assert_cmpuint(surface->surfaceList[0].width, ==, 16);
    g_assert_cmpuint(surface->surfaceList[0].height, ==, 16);
    g_assert_cmpint(surface->surfaceList[0].colorFormat, ==, NVBUF_COLOR_FORMAT_NV12);
    g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, marker);
    return surface;
}

typedef struct {
    GMutex mutex;
    GCond cond;
    GstBuffer *held[16];
    guint count;
} OutputPoolState;

static GstPadProbeReturn hold_output(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    OutputPoolState *state = data;
    g_mutex_lock(&state->mutex);
    g_assert_cmpuint(state->count, <, G_N_ELEMENTS(state->held));
    state->held[state->count++] = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    g_cond_broadcast(&state->cond);
    g_mutex_unlock(&state->mutex);
    return GST_PAD_PROBE_OK;
}

/* Sixteen outputs are held at a time, through four waves. After the first wave
 * every output must come from a recycled buffer and its surface. */
static int output_pool_case(void)
{
    guint initial = nvbuf_surface_live_count();
    g_assert_true(
        gst_element_register(NULL, "nvvideoconvert", GST_RANK_NONE, GST_TYPE_NVVIDEOCONVERT));
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(
        "appsrc name=src format=time caps=\"video/x-raw(memory:VAMemory),format=NV12,"
        "width=16,height=16,framerate=30/1\" ! nvvideoconvert nvbuf-memory-type=2 ! "
        "video/x-raw(memory:NVMM),format=NV12 ! fakesink name=sink sync=false async=false "
        "enable-last-sample=false",
        &error);
    g_assert_no_error(error);
    g_assert_nonnull(pipeline);
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    GstPad *pad = gst_element_get_static_pad(sink, "sink");
    OutputPoolState state = {0};
    g_mutex_init(&state.mutex);
    g_cond_init(&state.cond);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, hold_output, &state, NULL);
    g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);
    guint warm_allocations = 0;
    for (guint wave = 0; wave < 4; wave++) {
        for (guint i = 0; i < G_N_ELEMENTS(state.held); i++) {
            GstBuffer *input = gst_buffer_new_allocate(NULL, 384, NULL);
            gst_buffer_memset(input, 0, (guint8)(wave * 16 + i), 384);
            GST_BUFFER_PTS(input) = (wave * 16 + i) * GST_SECOND / 30;
            GstFlowReturn flow;
            g_signal_emit_by_name(source, "push-buffer", input, &flow);
            gst_buffer_unref(input);
            g_assert_cmpint(flow, ==, GST_FLOW_OK);
        }
        g_mutex_lock(&state.mutex);
        gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        gboolean idle = FALSE;
        while (!idle && g_get_monotonic_time() < deadline) {
            idle = state.count == G_N_ELEMENTS(state.held);
            for (guint i = 0; i < state.count; i++)
                idle &= GST_MINI_OBJECT_REFCOUNT_VALUE(state.held[i]) == 1;
            if (!idle)
                g_cond_wait_until(&state.cond, &state.mutex,
                                  MIN(deadline, g_get_monotonic_time() + 1000));
        }
        g_assert_true(idle);
        guint allocations = __atomic_load_n(&output_allocations, __ATOMIC_RELAXED);
        if (!wave)
            warm_allocations = allocations;
        else
            g_assert_cmpuint(allocations, ==, warm_allocations);
        for (guint i = 0; i < state.count; i++) {
            NvBufSurface *surface = gst_nv_convert_peek_surface(state.held[i]);
            g_assert_nonnull(surface);
            g_assert_true(mapped_descriptor(state.held[i]) == surface);
            g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, wave * 16 + i);
            gst_buffer_unref(state.held[i]);
        }
        state.count = 0;
        g_mutex_unlock(&state.mutex);
    }
    GstFlowReturn flow;
    g_signal_emit_by_name(source, "end-of-stream", &flow);
    g_assert_cmpint(flow, ==, GST_FLOW_OK);
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *message =
        gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_assert_nonnull(message);
    g_assert_cmpint(GST_MESSAGE_TYPE(message), ==, GST_MESSAGE_EOS);
    gst_message_unref(message);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(source);
    gst_object_unref(pipeline);
    g_cond_clear(&state.cond);
    g_mutex_clear(&state.mutex);

    /* A pool supplied by downstream stays selected. */
    GstElement *element = converter();
    GstCaps *caps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=NV12,width=16,height=16,framerate=30/1");
    GstQuery *query = gst_query_new_allocation(caps, TRUE);
    GstBufferPool *provided = gst_buffer_pool_new();
    GstStructure *config = gst_buffer_pool_get_config(provided);
    gst_buffer_pool_config_set_params(config, caps, 384, 1, 16);
    g_assert_true(gst_buffer_pool_set_config(provided, config));
    gst_query_add_allocation_pool(query, provided, 384, 1, 16);
    g_assert_true(GST_BASE_TRANSFORM_GET_CLASS(element)->decide_allocation(
        GST_BASE_TRANSFORM(element), query));
    GstBufferPool *selected = NULL;
    gst_query_parse_nth_allocation_pool(query, 0, &selected, NULL, NULL, NULL);
    g_assert_true(selected == provided);
    gst_object_unref(selected);
    gst_query_unref(query);
    /* An entry without a pool gets ours in its place. */
    query = gst_query_new_allocation(caps, TRUE);
    gst_query_add_allocation_pool(query, NULL, 384, 0, 0);
    g_assert_true(GST_BASE_TRANSFORM_GET_CLASS(element)->decide_allocation(
        GST_BASE_TRANSFORM(element), query));
    g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, 1);
    gst_query_parse_nth_allocation_pool(query, 0, &selected, NULL, NULL, NULL);
    g_assert_nonnull(selected);
    gst_object_unref(selected);
    gst_query_unref(query);
    /* A pool that rejects its configuration fails the allocation decision. */
    fail_pool_config = TRUE;
    query = gst_query_new_allocation(caps, TRUE);
    g_assert_false(GST_BASE_TRANSFORM_GET_CLASS(element)->decide_allocation(
        GST_BASE_TRANSFORM(element), query));
    gst_query_unref(query);
    fail_pool_config = FALSE;
    /* Without caps there is nothing to size a pool for. */
    query = gst_query_new_allocation(NULL, TRUE);
    g_assert_false(GST_BASE_TRANSFORM_GET_CLASS(element)->decide_allocation(
        GST_BASE_TRANSFORM(element), query));
    gst_query_unref(query);
    gst_caps_unref(caps);
    gst_object_unref(provided);
    gst_object_unref(element);
    g_assert_cmpuint(nvbuf_surface_live_count(), ==, initial);
    g_print("four waves preserve held pixels and reuse %u output allocations\n", warm_allocations);
    return 0;
}

/* Pushes one frame and returns the output buffer once only the probe holds it. */
static GstBuffer *push_and_take(GstElement *source, OutputPoolState *state, guint8 marker)
{
    GstBuffer *input = gst_buffer_new_allocate(NULL, 384, NULL);
    gst_buffer_memset(input, 0, marker, 384);
    GstFlowReturn flow;
    g_signal_emit_by_name(source, "push-buffer", input, &flow);
    gst_buffer_unref(input);
    g_assert_cmpint(flow, ==, GST_FLOW_OK);
    g_mutex_lock(&state->mutex);
    gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!(state->count == 1 && GST_MINI_OBJECT_REFCOUNT_VALUE(state->held[0]) == 1) &&
           g_get_monotonic_time() < deadline)
        g_cond_wait_until(&state->cond, &state->mutex,
                          MIN(deadline, g_get_monotonic_time() + 1000));
    g_assert_cmpuint(state->count, ==, 1);
    g_assert_cmpint(GST_MINI_OBJECT_REFCOUNT_VALUE(state->held[0]), ==, 1);
    GstBuffer *buffer = state->held[0];
    state->count = 0;
    g_mutex_unlock(&state->mutex);
    return buffer;
}

/* Pooled outputs: a shallow copy keeps the pooled buffer leased and its
 * surface untouched; once the last reference drops, both are recycled. */
static int descriptor_lease_case(void)
{
    guint initial = nvbuf_surface_live_count();
    g_assert_true(
        gst_element_register(NULL, "nvvideoconvert", GST_RANK_NONE, GST_TYPE_NVVIDEOCONVERT));
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(
        "appsrc name=src format=time caps=\"video/x-raw(memory:VAMemory),format=NV12,"
        "width=16,height=16,framerate=30/1\" ! nvvideoconvert nvbuf-memory-type=2 ! "
        "video/x-raw(memory:NVMM),format=NV12 ! fakesink name=sink sync=false async=false "
        "enable-last-sample=false",
        &error);
    g_assert_no_error(error);
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    GstPad *pad = gst_element_get_static_pad(sink, "sink");
    OutputPoolState state = {0};
    g_mutex_init(&state.mutex);
    g_cond_init(&state.cond);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, hold_output, &state, NULL);
    g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);

    GstBuffer *first = push_and_take(source, &state, 5);
    NvBufSurface *surface = assert_descriptor(first, 5);
    GstBuffer *copy = gst_buffer_copy(first);
    gst_buffer_unref(first);
    g_assert_true(mapped_descriptor(copy) == surface);
    for (guint i = 0; i < 8; i++) {
        GstBuffer *next = push_and_take(source, &state, (guint8)(20 + i));
        g_assert_true(next != first);
        g_assert_true(assert_descriptor(next, (guint8)(20 + i)) != surface);
        gst_buffer_unref(next);
    }
    g_assert_true(mapped_descriptor(copy) == surface);
    g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, 5);
    gst_buffer_unref(copy);

    /* Every lease is back: further frames reuse buffers and surfaces. */
    gst_buffer_unref(push_and_take(source, &state, 40));
    guint allocations = __atomic_load_n(&output_allocations, __ATOMIC_RELAXED);
    for (guint i = 0; i < 8; i++) {
        GstBuffer *next = push_and_take(source, &state, (guint8)(41 + i));
        assert_descriptor(next, (guint8)(41 + i));
        gst_buffer_unref(next);
    }
    g_assert_cmpuint(__atomic_load_n(&output_allocations, __ATOMIC_RELAXED), ==, allocations);

    GstFlowReturn flow;
    g_signal_emit_by_name(source, "end-of-stream", &flow);
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *message =
        gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_assert_nonnull(message);
    g_assert_cmpint(GST_MESSAGE_TYPE(message), ==, GST_MESSAGE_EOS);
    gst_message_unref(message);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(source);
    gst_object_unref(pipeline);
    g_cond_clear(&state.cond);
    g_mutex_clear(&state.mutex);
    g_assert_cmpuint(nvbuf_surface_live_count(), ==, initial);
    g_print("a shallow copy keeps the pooled output leased; released outputs are recycled\n");
    return 0;
}

static void va_target_case(void)
{
    target_ok = TRUE;
    Job a = {converter(), 23, GST_FLOW_ERROR};
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(target_calls, ==, 1);
    g_assert_cmpuint(import_calls, ==, 0);
    guint allocated = output_allocations;
    a.marker = 41;
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(target_calls, ==, 2);
    g_assert_cmpuint(output_allocations, ==, allocated);
    gst_object_unref(a.element);

    /* No VA target output: the frame still converts, through the import. */
    fail_target_alloc = TRUE;
    Job b = {converter(), 31, GST_FLOW_ERROR};
    convert(&b);
    fail_target_alloc = FALSE;
    g_assert_cmpint(b.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(target_calls, ==, 2);
    g_assert_cmpuint(import_calls, ==, 1);
    gst_object_unref(b.element);

    g_setenv("MAINSTREAM_CONVERT_VA_TARGET", "0", TRUE);
    Job c = {converter(), 47, GST_FLOW_ERROR};
    g_unsetenv("MAINSTREAM_CONVERT_VA_TARGET");
    convert(&c);
    g_assert_cmpint(c.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(target_calls, ==, 2);
    g_assert_cmpuint(import_calls, ==, 2);
    gst_object_unref(c.element);

    /* A VA stage that refuses the first frame is not asked again: later
     * frames neither allocate a target output nor retry it. */
    target_ok = FALSE;
    Job d = {converter(), 53, GST_FLOW_ERROR};
    convert(&d);
    g_assert_cmpint(d.flow, ==, GST_FLOW_OK);
    guint before = output_allocations;
    convert(&d);
    g_assert_cmpint(d.flow, ==, GST_FLOW_OK);
    g_assert_cmpuint(import_calls, ==, 4);
    g_assert_cmpuint(output_allocations, ==, before);
    gst_object_unref(d.element);
}

static GstFlowReturn transform(GstElement *element, GstBuffer *input, GstBuffer *output)
{
    return GST_BASE_TRANSFORM_GET_CLASS(element)->transform(GST_BASE_TRANSFORM(element), input,
                                                            output);
}

static void destroy_surface(gpointer surface)
{
    NvBufSurfaceDestroy(surface);
}

/* A memory:NVMM input whose memory is the descriptor of a device surface. */
static GstBuffer *nvmm_input(guint8 marker)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surface = NULL;
    importing = TRUE;
    g_assert_cmpint(__wrap_NvBufSurfaceCreate(&surface, 1, &params), ==, 0);
    importing = FALSE;
    surface->numFilled = 1;
    memset(surface->surfaceList[0].dataPtr, marker, surface->surfaceList[0].dataSize);
    return gst_buffer_new_wrapped_full(0, surface, sizeof(*surface), 0, sizeof(*surface), surface,
                                       destroy_surface);
}

/* An NV12 frame: luma marker over neutral chroma, which the host colour
 * conversion carries through unchanged. */
static GstBuffer *raw_input(guint8 marker)
{
    GstBuffer *input = gst_buffer_new_allocate(NULL, 384, NULL);
    gst_buffer_memset(input, 0, marker, 256);
    gst_buffer_memset(input, 256, 128, 128);
    return input;
}

static void descriptor_case(void)
{
    guint initial = nvbuf_surface_live_count();
    const char *nvmm = "video/x-raw(memory:NVMM),format=NV12,width=16,height=16,framerate=30/1";
    const char *raw = "video/x-raw,format=NV12,width=16,height=16,framerate=30/1";

    /* VA input written into the device output by the VA stage. */
    target_ok = TRUE;
    GstElement *element = converter();
    for (guint i = 0; i < 2; i++) {
        GstBuffer *input = gst_buffer_new_allocate(NULL, 384, NULL);
        GstBuffer *output = gst_buffer_new_allocate(NULL, 384, NULL);
        gst_buffer_memset(input, 0, (guint8)(60 + i), 384);
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        assert_descriptor(output, (guint8)(60 + i));
        gst_buffer_unref(input);
        gst_buffer_unref(output);
    }
    gst_object_unref(element);

    /* VA input through the import path. */
    target_ok = FALSE;
    element = converter();
    for (guint i = 0; i < 2; i++) {
        GstBuffer *input = gst_buffer_new_allocate(NULL, 384, NULL);
        GstBuffer *output = gst_buffer_new_allocate(NULL, 384, NULL);
        gst_buffer_memset(input, 0, (guint8)(70 + i), 384);
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        assert_descriptor(output, (guint8)(70 + i));
        gst_buffer_unref(input);
        gst_buffer_unref(output);
    }
    gst_object_unref(element);

    /* NVMM input to NVMM output. */
    element = make_converter(nvmm, nvmm);
    for (guint i = 0; i < 2; i++) {
        GstBuffer *input = nvmm_input((guint8)(80 + i));
        GstBuffer *output = gst_buffer_new_allocate(NULL, 384, NULL);
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        NvBufSurface *surface = assert_descriptor(output, (guint8)(80 + i));
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        g_assert_true(assert_descriptor(output, (guint8)(80 + i)) == surface);

        GstMemory *memory = gst_buffer_get_memory(output, 0);
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        g_assert_true(assert_descriptor(output, (guint8)(80 + i)) != surface);
        g_assert_true(memory_descriptor(memory) == surface);
        gst_memory_unref(memory);
        gst_buffer_unref(input);
        gst_buffer_unref(output);
    }
    gst_object_unref(element);

    /* System memory to NVMM: the host conversion is uploaded into the device
     * output (device memory here is the host stand-in). */
    element = make_converter(raw, nvmm);
    for (guint i = 0; i < 2; i++) {
        GstBuffer *input = raw_input((guint8)(90 + i));
        GstBuffer *output = gst_buffer_new_allocate(NULL, 384, NULL);
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
        assert_descriptor(output, (guint8)(90 + i));
        gst_buffer_unref(input);
        gst_buffer_unref(output);
    }

    /* A shallow copy shares the descriptor memory, which keeps the surface
     * alive and unchanged after the original buffer is gone. */
    GstBuffer *input = raw_input(99);
    GstBuffer *output = gst_buffer_new_allocate(NULL, 384, NULL);
    g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
    NvBufSurface *surface = assert_descriptor(output, 99);
    GstBuffer *copy = gst_buffer_copy(output);
    gst_buffer_unref(output);
    g_assert_true(mapped_descriptor(copy) == surface);
    g_assert_true(gst_nv_convert_peek_surface(copy) == surface);
    /* The converter must not hand that surface out again while the copy
     * still refers to it. */
    for (guint i = 0; i < 4; i++) {
        GstBuffer *next = gst_buffer_new_allocate(NULL, 384, NULL);
        gst_buffer_memset(input, 0, (guint8)(110 + i), 256);
        g_assert_cmpint(transform(element, input, next), ==, GST_FLOW_OK);
        g_assert_true(assert_descriptor(next, (guint8)(110 + i)) != surface);
        gst_buffer_unref(next);
    }
    g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, 99);
    /* The memory alone keeps it too. */
    GstMemory *memory = gst_buffer_get_memory(copy, 0);
    gst_buffer_unref(copy);
    g_assert_true(memory_descriptor(memory) == surface);
    for (guint i = 0; i < 4; i++) {
        GstBuffer *next = gst_buffer_new_allocate(NULL, 384, NULL);
        gst_buffer_memset(input, 0, (guint8)(120 + i), 256);
        g_assert_cmpint(transform(element, input, next), ==, GST_FLOW_OK);
        g_assert_true(assert_descriptor(next, (guint8)(120 + i)) != surface);
        gst_buffer_unref(next);
    }
    g_assert_cmpuint(*(guint8 *)surface->surfaceList[0].dataPtr, ==, 99);
    gst_memory_unref(memory);
    gst_buffer_unref(input);
    gst_object_unref(element);

    /* An output buffer whose memory already is the descriptor of the surface
     * it is converted into (a DeepStream-style downstream pool) keeps it. */
    element = make_converter(nvmm, nvmm);
    input = nvmm_input(33);
    output = nvmm_input(0);
    GstMemory *own = gst_buffer_peek_memory(output, 0);
    NvBufSurface *own_surface = mapped_descriptor(output);
    g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_OK);
    g_assert_true(gst_buffer_peek_memory(output, 0) == own);
    g_assert_true(assert_descriptor(output, 33) == own_surface);
    gst_buffer_unref(input);
    gst_buffer_unref(output);
    gst_object_unref(element);

    /* A descriptor that cannot be made fails the frame and leaks nothing. */
    for (guint i = 0; i < 2; i++) {
        target_ok = TRUE;
        element = converter();
        input = gst_buffer_new_allocate(NULL, 384, NULL);
        output = gst_buffer_new_allocate(NULL, 384, NULL);
        gst_buffer_memset(input, 0, 7, 384);
        fail_descriptor_ref = i == 0;
        fail_descriptor_wrap = i == 1;
        g_assert_cmpint(transform(element, input, output), ==, GST_FLOW_ERROR);
        fail_descriptor_ref = fail_descriptor_wrap = FALSE;
        gst_buffer_unref(input);
        gst_buffer_unref(output);
        gst_object_unref(element);
    }
    target_ok = FALSE;
    g_assert_cmpuint(nvbuf_surface_live_count(), ==, initial);
    g_print("NVMM output memory maps as the NvBufSurface for VA, NVMM and system input\n");
}

static void scratch_retry_case(void)
{
    Job a = {NULL, 17, GST_FLOW_ERROR};
    /* No private scratch at creation. While allocation keeps failing, the
     * device path still converts through the helper's shared scratch (NULL);
     * as soon as it succeeds the instance owns one. */
    fail_scratch = TRUE;
    a.element = converter();
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    g_assert_null(last_scratch);
    fail_scratch = FALSE;
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    g_assert_nonnull(last_scratch);
    GstNvHipScratch *owned = last_scratch;
    convert(&a);
    g_assert_true(last_scratch == owned);
    gst_object_unref(a.element);
}

int main(int argc, char **argv)
{
    g_setenv("MAINSTREAM_545_HARDWARE", "1", TRUE);
    g_setenv("MAINSTREAM_CONVERT_VA_READY", "1", TRUE);
    gst_init(&argc, &argv);
    if (argc == 2 && !strcmp(argv[1], "--output-pool"))
        return output_pool_case();
    if (argc == 2 && !strcmp(argv[1], "--scratch")) {
        host_frame_case();
        scratch_retry_case();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--descriptor")) {
        descriptor_case();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--descriptor-lease"))
        return descriptor_lease_case();
    if (argc == 2 && !strcmp(argv[1], "--va-target")) {
        va_target_case();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--concurrent-release")) {
        concurrent_release_case();
        return 0;
    }
    guint baseline = nvbuf_surface_live_count();

    /* Two instances: both must be inside their conversion at the same time. */
    GstElement *first = converter(), *second = converter();
    Job a = {first, 17, GST_FLOW_ERROR}, b = {second, 29, GST_FLOW_ERROR};
    pair = TRUE;
    GThread *one = g_thread_new("first-converter", convert, &a);
    GThread *two = g_thread_new("second-converter", convert, &b);
    g_thread_join(one);
    g_thread_join(two);
    pair = FALSE;
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    g_assert_cmpint(b.flow, ==, GST_FLOW_OK);
    g_assert_false(timed_out);
    g_assert_cmpuint(peak_total, ==, 2);

    /* One instance from two threads: its section stays serialized. */
    memset(peak, 0, sizeof peak);
    b.element = first;
    one = g_thread_new("same-converter-a", convert_repeated, &a);
    two = g_thread_new("same-converter-b", convert_repeated, &b);
    g_thread_join(one);
    g_thread_join(two);
    for (guint i = 0; i < G_N_ELEMENTS(peak); i++)
        g_assert_cmpuint(peak[i], <=, 1);

    fail_import = TRUE;
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_ERROR);
    fail_import = FALSE;
    fail_convert = TRUE;
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_ERROR);
    fail_convert = FALSE;
    convert(&a);
    g_assert_cmpint(a.flow, ==, GST_FLOW_OK);
    gst_object_unref(first);
    gst_object_unref(second);

    scratch_retry_case();
    host_frame_case();
    concurrent_release_case();
    g_assert_cmpuint(nvbuf_surface_live_count(), ==, baseline);
    g_cond_clear(&cond);
    g_mutex_clear(&lock);
    g_print("independent converter progress, serialized instance use, scratch retry, "
            "concurrent release and retirement pass\n");
    return 0;
}
