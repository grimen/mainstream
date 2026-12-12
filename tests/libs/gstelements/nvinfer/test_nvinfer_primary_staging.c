/* SPDX-License-Identifier: Apache-2.0 */
/* Primary output staging: bounded readback, exact outputs, isolation and failure cleanup. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_test_parse_expect.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif
#ifdef MAINSTREAM_TEST_WRAP_HIP
static int failures;
#define CHECK(condition, message)                                                                  \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "FAIL staging:%d: %s\n", __LINE__, message);                           \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#include <dlfcn.h>
static void *pins[32], *streams[32];
static size_t pin_bytes[32];
static unsigned pin_live, pin_allocs, pin_frees, stream_live, stream_allocs, stream_frees;
static unsigned copies, waits, direct_downloads;
static size_t completed_bytes, pending_bytes[32];
static size_t copy_budget;
static int fail_alloc, fail_copy, fail_wait;
static gboolean watching, limit_copy;

static unsigned stream_index(void *stream)
{
    for (unsigned i = 0; i < 32; i++)
        if (streams[i] == stream)
            return i;
    return 32;
}

int __real_hipHostMalloc(void **, size_t, unsigned);
int __real_hipHostFree(void *);
int __real_hipMemcpy(void *, const void *, size_t, int);
int __real_hipMemcpyAsync(void *, const void *, size_t, int, void *);
int __real_hipStreamCreateWithFlags(void **, unsigned);
int __real_hipStreamDestroy(void *);
int __real_hipStreamSynchronize(void *);

static gboolean contains(void *const *items, void *value)
{
    for (unsigned i = 0; i < 32; i++)
        if (value && items[i] == value)
            return TRUE;
    return FALSE;
}
/* One retained allocation holds every staged output at its own aligned
 * offset, so a destination counts when it lies inside a live pinned region. */
static gboolean inside_pin(const void *ptr, size_t bytes)
{
    for (unsigned i = 0; i < 32; i++)
        if (ptr && pins[i] && (const uint8_t *)ptr >= (const uint8_t *)pins[i] &&
            bytes <= pin_bytes[i] &&
            (size_t)((const uint8_t *)ptr - (const uint8_t *)pins[i]) <= pin_bytes[i] - bytes)
            return TRUE;
    return FALSE;
}
static unsigned remember(void **items, void *value)
{
    for (unsigned i = 0; i < 32; i++)
        if (!items[i]) {
            items[i] = value;
            return i;
        }
    CHECK(FALSE, "observer capacity exceeded");
    return 32;
}
static void forget(void **items, void *value)
{
    for (unsigned i = 0; i < 32; i++)
        if (items[i] == value) {
            items[i] = NULL;
            return;
        }
    CHECK(FALSE, "owned resource is freed exactly once");
}
int __wrap_hipHostMalloc(void **ptr, size_t bytes, unsigned flags)
{
    if (fail_alloc) {
        fail_alloc = 0;
        *ptr = NULL;
        return 2;
    }
    int rc = __real_hipHostMalloc(ptr, bytes, flags);
    if (!rc) {
        unsigned slot = remember(pins, *ptr);
        if (slot < 32)
            pin_bytes[slot] = bytes;
        pin_allocs++;
        pin_live++;
    }
    return rc;
}
int __wrap_hipHostFree(void *ptr)
{
    int rc = __real_hipHostFree(ptr);
    if (!rc && ptr) {
        forget(pins, ptr);
        pin_frees++;
        pin_live--;
    }
    return rc;
}
int __wrap_hipStreamCreateWithFlags(void **stream, unsigned flags)
{
    int rc = __real_hipStreamCreateWithFlags(stream, flags);
    if (!rc) {
        CHECK(flags & 1u, "private copy stream is nonblocking");
        remember(streams, *stream);
        stream_allocs++;
        stream_live++;
    }
    return rc;
}
int __wrap_hipStreamDestroy(void *stream)
{
    int rc = __real_hipStreamDestroy(stream);
    if (!rc && stream) {
        forget(streams, stream);
        stream_frees++;
        stream_live--;
    }
    return rc;
}
int __wrap_hipMemcpyAsync(void *dst, const void *src, size_t bytes, int kind, void *stream)
{
    if (watching && kind == 2) {
        copies++;
        CHECK(inside_pin(dst, bytes), "D2H destination is retained pinned storage");
        CHECK(contains(streams, stream), "D2H uses an owned private copy stream");
        if (fail_copy) {
            fail_copy = 0;
            return 1;
        }
        if (limit_copy && bytes > copy_budget)
            return 1;
    }
    int rc = __real_hipMemcpyAsync(dst, src, bytes, kind, stream);
    if (!rc && watching && kind == 2) {
        if (limit_copy)
            copy_budget -= bytes;
        unsigned index = stream_index(stream);
        if (index < 32)
            pending_bytes[index] += bytes;
    }
    return rc;
}
/* A synchronous download moves sample bytes as surely as a staged one, so it
 * counts against the same once-per-sample byte budget. */
int __wrap_hipMemcpy(void *dst, const void *src, size_t bytes, int kind)
{
    int rc = __real_hipMemcpy(dst, src, bytes, kind);
    if (!rc && watching && kind == 2) {
        direct_downloads++;
        completed_bytes += bytes;
    }
    return rc;
}
int __wrap_hipStreamSynchronize(void *stream)
{
    if (watching && contains(streams, stream)) {
        waits++;
        if (fail_wait) {
            fail_wait--;
            return 1;
        }
    }
    int rc = __real_hipStreamSynchronize(stream);
    unsigned index = stream_index(stream);
    if (!rc && index < 32) {
        completed_bytes += pending_bytes[index];
        pending_bytes[index] = 0;
    }
    return rc;
}

static NvDsInferTensorMeta *tensor_meta(NvDsFrameMeta *frame)
{
    for (NvDsUserMetaList *l = frame->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *user = l->data;
        if (user && user->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
            return user->user_meta_data;
    }
    return NULL;
}
static NvDsBatchMeta *batch_new(unsigned count)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(4);
    for (unsigned i = 0; i < count; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = count - i - 1;
        frame->source_id = i;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    return batch;
}
/* The fixture model has one output. Selecting it twice by name gives the
 * engine two selected outputs, enough to tell which of them a path reads back. */
static char *output_name;
static NvInferEngine *engine_open_with(unsigned capacity, gboolean prepare, gboolean custom_parser,
                                       gboolean tensor_meta, unsigned selected_outputs)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "%s/tests/models/tiny_conv.onnx",
             NVINFER_REPO_ROOT);
    if (custom_parser) {
        g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
        g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
                  sizeof cfg.parse_bbox_func_name);
    }
    else
        cfg.postcluster = -G_MAXFLOAT; /* the built-in classifier keeps every score */
    cfg.network_type = custom_parser ? 0 : 1;
    for (unsigned i = 0; i < selected_outputs; i++)
        g_strlcpy(cfg.output_blob_names[i], output_name, sizeof cfg.output_blob_names[i]);
    cfg.n_output_blob_names = selected_outputs;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.process_mode = 1;
    cfg.batch_size = capacity;
    cfg.infer_c = 3;
    cfg.infer_h = cfg.infer_w = 64;
    cfg.net_scale = 1;
    cfg.output_tensor_meta = tensor_meta;
    NvInferEngine *engine = nvinfer_engine_open(&cfg);
    CHECK(engine && nvinfer_engine_ready(engine), "real independent engine opens");
    if (engine && prepare)
        CHECK(nvinfer_engine_prepare_primary(engine, TRUE), "prepare before concurrent work");
    return engine;
}
static NvInferEngine *engine_new(unsigned capacity, gboolean prepare)
{
    return engine_open_with(capacity, prepare, TRUE, TRUE, 0);
}

static float *expected[4];
static NvDsInferDims expected_dims;
static unsigned expected_elements, expected_order[4], hook_calls;
static const void *hook_first;
static void output_hook(const void *data, int dtype, size_t elements)
{
    CHECK(dtype == FLOAT && elements == expected_elements,
          "parser receives original dtype and dimensions");
    CHECK(hook_calls < 4, "exactly one callback per eligible sample");
    if (!hook_calls)
        hook_first = data;
    if (data && dtype == FLOAT && elements == expected_elements && hook_calls < 4) {
        const float *values = data;
        const float *reference = expected[expected_order[hook_calls]];
        for (size_t i = 0; i < elements; i++)
            CHECK(isfinite(values[i]) &&
                      fabsf(values[i] - reference[i]) <= 1e-4f * fmaxf(1.f, fabsf(reference[i])),
                  "parser input equals independent B1 numerical reference");
    }
    hook_calls++;
}
static void references(NvInferEngine *engine, NvBufSurface *surface)
{
    for (unsigned i = 0; i < 4; i++) {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = i;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(batch, frame);
        nvinfer_engine_bind_surface(engine, surface, i);
        CHECK(nvinfer_engine_infer_frame(engine, NULL, frame, batch),
              "independent legacy reference runs");
        NvDsInferTensorMeta *tensor = tensor_meta(frame);
        CHECK(tensor && tensor->num_output_layers == 1 && tensor->out_buf_ptrs_host[0],
              "reference owns one host output");
        if (tensor && tensor->num_output_layers == 1 && tensor->out_buf_ptrs_host[0]) {
            expected_elements = tensor->output_layers_info[0].inferDims.numElements;
            expected_dims = tensor->output_layers_info[0].inferDims;
            if (!output_name)
                output_name = g_strdup(tensor->output_layers_info[0].layerName);
            g_free(expected[i]);
            expected[i] =
                g_memdup2(tensor->out_buf_ptrs_host[0], expected_elements * sizeof(float));
        }
        nvds_destroy_batch_meta(batch);
    }
    nvinfer_engine_bind_surface(engine, NULL, 0);
}
static void check_batch(NvDsBatchMeta *batch)
{
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        CHECK(g_list_length(frame->obj_meta_list) == 1, "one detection per actual frame");
        if (frame->obj_meta_list) {
            NvDsObjectMeta *object = frame->obj_meta_list->data;
            CHECK(object->class_id == 7 && fabsf(object->confidence - .91f) < .001f,
                  "fixture detection is preserved");
        }
        NvDsInferTensorMeta *tensor = tensor_meta(frame);
        CHECK(tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0],
              "tensor metadata owns its output");
        /* NvDsInferLayerInfo.inferDims excludes the batch axis (nvdsinfer.h);
         * a batched run reports the same per-frame dimensions as one frame. */
        if (tensor && tensor->output_layers_info) {
            const NvDsInferDims *dims = &tensor->output_layers_info[0].inferDims;
            gboolean same = dims->numDims == expected_dims.numDims &&
                            dims->numElements == expected_dims.numElements;
            for (unsigned d = 0; same && d < dims->numDims; d++)
                same = dims->d[d] == expected_dims.d[d];
            CHECK(same, "tensor metadata dimensions exclude the batch axis");
        }
        if (tensor && tensor->out_buf_ptrs_host && tensor->out_buf_ptrs_host[0]) {
            float *data = tensor->out_buf_ptrs_host[0];
            for (unsigned i = 0; i < expected_elements; i++)
                CHECK(isfinite(data[i]) &&
                          fabsf(data[i] - expected[frame->batch_id][i]) <=
                              1e-4f * fmaxf(1.f, fabsf(expected[frame->batch_id][i])),
                      "tensor metadata retains original numerical output");
        }
    }
}
/* DS attach_metadata_classifier on a full frame: one object covering the
 * frame, class_id -1, carrying one classifier meta. parseAttributesFromSoftmaxLayers
 * makes every output layer one attribute whose value is its best class above
 * classifier-threshold (default 0) and above 0. Both selected outputs here are
 * the same tensor, so both attributes report the frame's own top score. Ties
 * make the index ambiguous, so the class is checked through the score it
 * points at. */
static void check_classified(NvDsBatchMeta *batch, unsigned layers)
{
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        const float *reference = expected[frame->batch_id];
        if (!reference || !expected_elements)
            continue;
        float top = 0.f;
        for (unsigned i = 0; i < expected_elements; i++)
            top = fmaxf(top, reference[i]);
        if (top <= 0.f) {
            CHECK(!frame->obj_meta_list, "no class above the threshold attaches nothing");
            continue;
        }
        CHECK(g_list_length(frame->obj_meta_list) == 1, "one classification per actual frame");
        if (!frame->obj_meta_list)
            continue;
        float tolerance = 1e-4f * fmaxf(1.f, fabsf(top));
        NvDsObjectMeta *object = frame->obj_meta_list->data;
        CHECK(object->class_id == -1, "a full-frame classification is not a detection");
        CHECK(object->rect_params.width == 32.f && object->rect_params.height == 32.f,
              "built-in classification covers the frame");
        CHECK(g_list_length(object->classifier_meta_list) == 1, "one classifier meta per frame");
        if (!object->classifier_meta_list)
            continue;
        NvDsClassifierMeta *cm = object->classifier_meta_list->data;
        CHECK(g_list_length(cm->label_info_list) == layers, "one attribute per output layer");
        unsigned layer = 0;
        for (GList *li = cm->label_info_list; li; li = li->next, layer++) {
            NvDsLabelInfo *info = li->data;
            CHECK(info->label_id == layer, "the attribute names its output layer");
            CHECK(info->num_classes == expected_elements, "the attribute counts the layer classes");
            CHECK(isfinite(info->result_prob) && fabsf(info->result_prob - top) <= tolerance,
                  "built-in parsing reports the top score of the frame's own reference output");
            CHECK(info->result_class_id < expected_elements &&
                      fabsf(reference[info->result_class_id] - top) <= tolerance,
                  "built-in parsing reports a class holding that top score");
        }
    }
}
static void no_metadata(NvDsBatchMeta *batch)
{
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        CHECK(!frame->obj_meta_list && !frame->frame_user_meta_list,
              "failed staging attaches no stale metadata");
    }
}
#endif

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
#ifndef MAINSTREAM_TEST_WRAP_HIP
    puts("SKIP primary staging requires HIP");
    return 0;
#else
    if (!nvinfer_engine_hip_available()) {
        puts("SKIP no HIP device");
        return 0;
    }
    char model[512];
    snprintf(model, sizeof model, "%s/tests/models/tiny_conv.onnx", NVINFER_REPO_ROOT);
    if (access(model, R_OK)) {
        puts("SKIP tiny_conv.onnx missing");
        return 0;
    }
    void *module = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    void (*set_hook)(void (*)(const void *, int, size_t)) =
        module ? dlsym(module, "NvDsInferTestOutputHook") : NULL;
    CHECK(set_hook != NULL, "numerical parser observer is available");
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 32;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 4, &params) == 0 && surface, "create device batch");
    if (!set_hook || !surface)
        return 1;
    surface->numFilled = 4;
    for (unsigned i = 0; i < 4; i++) {
        CHECK(NvBufSurfaceMemSet(surface, i, 0, 20 + i * 10) == 0, "distinct luma");
        CHECK(NvBufSurfaceMemSet(surface, i, 1, 128) == 0, "neutral chroma");
    }
    NvInferEngine *reference = engine_new(1, TRUE),
                  *engines[2] = {engine_new(4, TRUE), engine_new(4, TRUE)};
    if (!reference || !engines[0] || !engines[1])
        return 1;
    references(reference, surface);
    /* Per-frame inference on a batch-size-4 context (not prepared for the
     * batched path) reports the same per-frame dimensions: inferDims never
     * carries the batch axis. */
    NvInferEngine *per_frame = engine_open_with(4, FALSE, TRUE, TRUE, 0);
    if (per_frame) {
        NvDsBatchMeta *one = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(one);
        frame->batch_id = 0;
        frame->source_frame_width = frame->source_frame_height = 32;
        nvds_add_frame_meta_to_batch(one, frame);
        nvinfer_engine_bind_surface(per_frame, surface, 0);
        CHECK(nvinfer_engine_infer_frame(per_frame, NULL, frame, one),
              "per-frame inference on a batch-size-4 context");
        nvinfer_engine_bind_surface(per_frame, NULL, 0);
        NvDsInferTensorMeta *tensor = tensor_meta(frame);
        CHECK(tensor && tensor->num_output_layers >= 1, "per-frame tensor metadata");
        if (tensor && tensor->num_output_layers >= 1) {
            const NvDsInferDims *dims = &tensor->output_layers_info[0].inferDims;
            gboolean same = dims->numDims == expected_dims.numDims;
            for (unsigned d = 0; same && d < dims->numDims; d++)
                same = dims->d[d] == expected_dims.d[d];
            CHECK(same, "per-frame tensor metadata dimensions exclude the batch axis");
        }
        nvds_destroy_batch_meta(one);
        nvinfer_engine_close(per_frame);
    }
    const void *addresses[2] = {0};
    unsigned initial_allocs = pin_allocs;
    NvDsBatchMeta *retained = NULL;
    const unsigned counts[] = {4, 2, 1, 4, 3, 4};
    for (unsigned iteration = 0; iteration < G_N_ELEMENTS(counts); iteration++) {
        unsigned n = counts[iteration], context = iteration % 2;
        NvDsBatchMeta *batch = batch_new(n);
        for (unsigned i = 0; i < n; i++)
            expected_order[i] = n - i - 1;
        hook_calls = 0;
        hook_first = NULL;
        unsigned before_copies = copies, before_waits = waits, before_allocs = pin_allocs;
        unsigned before_direct = direct_downloads;
        size_t before_bytes = completed_bytes;
        uint64_t before_calls = nvinfer_engine_provider_call_count();
        watching = TRUE;
        set_hook(output_hook);
        CHECK(nvinfer_engine_process_primary_batch(engines[context], batch, surface) ==
                  NVINFER_PRIMARY_SUCCEEDED,
              "primary full and partial batches succeed");
        set_hook(NULL);
        watching = FALSE;
        CHECK(hook_calls == n, "one parser invocation for each eligible sample");
        CHECK(copies > before_copies && copies <= before_copies + n && waits > before_waits,
              "bounded asynchronous selected-output transfers complete before parsing");
        CHECK(completed_bytes - before_bytes == n * expected_elements * sizeof(float),
              "readback transfers actual sample bytes once, excluding padded output rows");
        CHECK(direct_downloads == before_direct,
              "tensor metadata and parsing reuse the staged bytes without another download");
        CHECK(nvinfer_engine_provider_call_count() == before_calls + 1,
              "sample readback does not split the provider execution");
        if (iteration < 2) {
            addresses[context] = hook_first;
            CHECK(pin_allocs <= before_allocs + 1,
                  "first batch needs at most one output allocation, including startup reservation");
        }
        else {
            CHECK(pin_allocs == before_allocs, "fixed and partial shapes reuse retained capacity");
            CHECK(hook_first == addresses[context], "same context reuses its output base");
        }
        check_batch(batch);
        if (retained && iteration % 2 == 0) {
            check_batch(retained);
            nvds_destroy_batch_meta(retained);
            retained = NULL;
        }
        if (iteration == 2)
            retained = batch;
        else
            nvds_destroy_batch_meta(batch);
    }
    CHECK(addresses[0] && addresses[1] && addresses[0] != addresses[1],
          "independent contexts never alias host staging");
    CHECK(pin_allocs <= initial_allocs + 2 && pin_live <= 3,
          "steady state retains bounded capacity for the three independent engines");
    /* Only outputs the active path reads on the host are read back. The
     * built-in classifier makes one attribute of every output layer, and a
     * custom parser and tensor metadata host copies read every selected
     * output, so each path here stages both. */
    static const struct {
        gboolean custom_parser, tensor_meta;
        unsigned staged_outputs;
        const char *message;
    } paths[] = {
        {FALSE, FALSE, 2, "the built-in classifier reads back every output layer once"},
        {FALSE, TRUE, 2, "tensor metadata reads back every selected output once"},
        {TRUE, FALSE, 2, "a custom parser reads back every selected output once"},
    };
    CHECK(output_name != NULL, "reference names the model output");
    for (unsigned path = 0; output_name && path < G_N_ELEMENTS(paths); path++) {
        NvInferEngine *engine =
            engine_open_with(4, TRUE, paths[path].custom_parser, paths[path].tensor_meta, 2);
        if (!engine)
            continue;
        NvDsBatchMeta *batch = batch_new(4);
        size_t before_bytes = completed_bytes;
        unsigned before_direct = direct_downloads;
        watching = TRUE;
        CHECK(nvinfer_engine_process_primary_batch(engine, batch, surface) ==
                  NVINFER_PRIMARY_SUCCEEDED,
              "two selected outputs are processed on every parsing path");
        watching = FALSE;
        CHECK(completed_bytes - before_bytes ==
                  paths[path].staged_outputs * 4 * expected_elements * sizeof(float),
              paths[path].message);
        CHECK(direct_downloads == before_direct, "no path downloads outside the staged readback");
        for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
            NvDsInferTensorMeta *tensor = tensor_meta(l->data);
            CHECK(paths[path].tensor_meta ? tensor && tensor->num_output_layers == 2 : !tensor,
                  "tensor metadata carries every selected output only when enabled");
        }
        if (!paths[path].custom_parser)
            check_classified(batch, 2);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(engine);
    }
    NvDsBatchMeta *partial_failure = batch_new(4);
    for (unsigned i = 0; i < 4; i++)
        expected_order[i] = 3 - i;
    hook_calls = 0;
    copy_budget = expected_elements * sizeof(float);
    limit_copy = watching = TRUE;
    set_hook(output_hook);
    CHECK(nvinfer_engine_process_primary_batch(engines[0], partial_failure, surface) ==
              NVINFER_PRIMARY_FAILED,
          "a readback failure after completed samples rejects the whole batch");
    set_hook(NULL);
    limit_copy = watching = FALSE;
    CHECK(hook_calls == 1, "one completed sample is parsed before the later readback fails");
    NvDsFrameMeta *completed_frame = partial_failure->frame_meta_list->data;
    CHECK(tensor_meta(completed_frame) && g_list_length(completed_frame->obj_meta_list) == 1,
          "the completed sample has its own valid metadata");
    for (NvDsFrameMetaList *l = partial_failure->frame_meta_list->next; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        CHECK(!frame->obj_meta_list && !frame->frame_user_meta_list,
              "failed and later samples never consume stale staging storage");
    }
    nvds_destroy_batch_meta(partial_failure);
    for (unsigned kind = 0; kind < 2; kind++) {
        NvDsBatchMeta *batch = batch_new(4);
        fail_copy = kind == 0;
        fail_wait = kind == 1;
        watching = TRUE;
        CHECK(nvinfer_engine_process_primary_batch(engines[0], batch, surface) ==
                  NVINFER_PRIMARY_UNSUPPORTED,
              "a drained copy or wait error before any metadata permits per-frame retry");
        CHECK(nvinfer_engine_fail_reason(engines[0])[0] != '\0',
              "the drained staging error still reports why");
        watching = FALSE;
        fail_copy = fail_wait = 0;
        no_metadata(batch);
        nvds_destroy_batch_meta(batch);
        batch = batch_new(4);
        for (unsigned i = 0; i < 4; i++)
            expected_order[i] = 3 - i;
        hook_calls = 0;
        watching = TRUE;
        set_hook(output_hook);
        CHECK(nvinfer_engine_process_primary_batch(engines[0], batch, surface) ==
                  NVINFER_PRIMARY_SUCCEEDED,
              "a staging error permits a clean retry with fresh outputs");
        set_hook(NULL);
        watching = FALSE;
        CHECK(hook_calls == 4, "retry parses every actual sample");
        check_batch(batch);
        nvds_destroy_batch_meta(batch);
    }
    NvInferEngine *failing = engine_new(4, FALSE);
    if (failing) {
        NvDsBatchMeta *batch = batch_new(4);
        fail_alloc = 1;
        watching = TRUE;
        gboolean prepared = nvinfer_engine_prepare_primary(failing, TRUE);
        if (prepared)
            CHECK(nvinfer_engine_process_primary_batch(failing, batch, surface) ==
                      NVINFER_PRIMARY_UNSUPPORTED,
                  "pinned allocation failure on lazy reservation permits per-frame retry");
        CHECK(!fail_alloc,
              "initial pinned allocation failure was exercised during preparation or first use");
        watching = FALSE;
        fail_alloc = 0;
        no_metadata(batch);
        nvds_destroy_batch_meta(batch);
        batch = batch_new(4);
        CHECK(nvinfer_engine_prepare_primary(failing, TRUE),
              "failed eager reservation permits preparation retry");
        CHECK(nvinfer_engine_process_primary_batch(failing, batch, surface) ==
                  NVINFER_PRIMARY_SUCCEEDED,
              "failed first allocation permits clean retry");
        check_batch(batch);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(failing);
    }
    /* Repeated fence failures cannot authorize another provider execution
     * while a previous output download may still own its buffers. */
    NvInferEngine *undrained = engine_new(4, TRUE);
    if (undrained) {
        NvDsBatchMeta *batch = batch_new(4);
        fail_wait = 2;
        watching = TRUE;
        CHECK(nvinfer_engine_process_primary_batch(undrained, batch, surface) ==
                  NVINFER_PRIMARY_FAILED,
              "unconfirmed output completion stops processing without metadata");
        CHECK(nvinfer_engine_fail_reason(undrained)[0] != '\0', "the failed readback reports why");
        watching = FALSE;
        no_metadata(batch);
        nvds_destroy_batch_meta(batch);
        fail_wait = 0;
        uint64_t before_calls = nvinfer_engine_provider_call_count();
        batch = batch_new(4);
        CHECK(nvinfer_engine_process_primary_batch(undrained, batch, surface) ==
                  NVINFER_PRIMARY_FAILED,
              "a context with unconfirmed completion cannot overwrite pending outputs");
        CHECK(nvinfer_engine_provider_call_count() == before_calls,
              "pending output lifetime prevents another provider execution");
        CHECK(nvinfer_engine_fail_reason(undrained)[0] != '\0',
              "every batch rejected by a stopped context still reports why");
        no_metadata(batch);
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(undrained);
    }
    /* A stream that still cannot retire at close may reference the pinned
     * region and the provider outputs. Close has to leave both alone. */
    unsigned held_pins = 0, held_streams = 0;
    unsigned others_pins = pin_live, others_streams = stream_live;
    NvInferEngine *unretired = engine_new(4, TRUE);
    if (unretired) {
        NvDsBatchMeta *batch = batch_new(4);
        fail_wait = G_MAXINT;
        watching = TRUE;
        CHECK(nvinfer_engine_process_primary_batch(unretired, batch, surface) ==
                  NVINFER_PRIMARY_FAILED,
              "a stream that never confirms completion fails the batch");
        no_metadata(batch);
        nvds_destroy_batch_meta(batch);
        unsigned before_waits = waits, before_pin_frees = pin_frees;
        unsigned before_stream_frees = stream_frees;
        nvinfer_engine_close(unretired);
        watching = FALSE;
        fail_wait = 0;
        CHECK(waits > before_waits, "close retries retirement of the pending stream");
        CHECK(pin_frees == before_pin_frees,
              "close frees no pinned memory a pending copy may still write");
        CHECK(stream_frees == before_stream_frees, "close keeps a stream it could not retire");
        held_pins = pin_live - others_pins;
        held_streams = stream_live - others_streams;
        CHECK(held_pins == 1 && held_streams == 1,
              "the unretired context retains exactly its own staging resources");
    }
    nvinfer_engine_close(engines[0]);
    nvinfer_engine_close(engines[1]);
    nvinfer_engine_close(reference);
    CHECK(pin_allocs - pin_frees == held_pins && pin_live == held_pins,
          "all pinned capacity of retired contexts is released exactly once");
    CHECK(stream_allocs - stream_frees == held_streams && stream_live == held_streams,
          "all copy streams that could retire are destroyed exactly once");
    NvBufSurfaceDestroy(surface);
    for (unsigned i = 0; i < 4; i++)
        g_free(expected[i]);
    g_free(output_name);
    dlclose(module);
    printf("primary staging failures=%d\n", failures);
    return failures ? 1 : 0;
#endif
}
