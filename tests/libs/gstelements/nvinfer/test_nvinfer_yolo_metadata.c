/* SPDX-License-Identifier: Apache-2.0 */
/* YOLO GPU decode: primary integration, partial source mapping, clustering and tensor fallback. */
#include "nvinfer_engine.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
static ProviderTensor fixture;
static gboolean mock, watching, provider_ran, starve;
static size_t readback;
static unsigned runs, releases, starved;
ProviderStatus __real_provider_run(ProviderCtx *, ProviderProgram *, const ProviderTensor *,
                                   int32_t, ProviderTensor **, int32_t *);
ProviderStatus __real_provider_outputs_release(ProviderCtx *, ProviderTensor *);
hipError_t __real_hipMemcpyAsync(void *, const void *, size_t, hipMemcpyKind, hipStream_t);
hipError_t __real_hipMalloc(void **, size_t);
ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *in, int32_t n, ProviderTensor **out,
                                   int32_t *count)
{
    if (!mock)
        return __real_provider_run(ctx, prog, in, n, out, count);
    assert(n == 1 && in[0].device && in[0].shape[0] >= 1 && in[0].shape[0] <= 4);
    *out = &fixture;
    *count = 1;
    runs++;
    provider_ran = TRUE;
    return NV_PROV_OK;
}
ProviderStatus __wrap_provider_outputs_release(ProviderCtx *ctx, ProviderTensor *out)
{
    if (out != &fixture)
        return __real_provider_outputs_release(ctx, out);
    releases++;
    return NV_PROV_OK;
}
hipError_t __wrap_hipMemcpyAsync(void *d, const void *s, size_t n, hipMemcpyKind kind,
                                 hipStream_t stream)
{
    if (watching && kind == hipMemcpyDeviceToHost)
        readback += n;
    return __real_hipMemcpyAsync(d, s, n, kind, stream);
}
/* Starves only device allocations requested once the provider has produced
 * its outputs: the decoder's storage, never the engine's input tensor. */
hipError_t __wrap_hipMalloc(void **p, size_t bytes)
{
    if (starve && provider_ran) {
        starved++;
        return hipErrorOutOfMemory;
    }
    return __real_hipMalloc(p, bytes);
}

/* control: "0" forces the CPU callback, "1" asks for the decoder, NULL leaves
 * the variable unset. */
static NvInferEngine *engine_open(const char *control, gboolean tensors, unsigned clustering)
{
    if (control)
        g_setenv("MAINSTREAM_NVINFER_YOLO_GPU", control, TRUE);
    else
        g_unsetenv("MAINSTREAM_NVINFER_YOLO_GPU");
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "%s/tests/models/tiny_conv.onnx",
             NVINFER_REPO_ROOT);
    g_strlcpy(cfg.custom_lib_path, NVINFER_YOLO_REFERENCE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, "NvDsInferParseYoloV11", sizeof cfg.parse_bbox_func_name);
    cfg.num_classes = 3;
    cfg.network_type = 0;
    cfg.process_mode = 1;
    cfg.batch_size = 4;
    cfg.infer_c = 3;
    cfg.infer_w = cfg.infer_h = 64;
    cfg.maintain_aspect = TRUE;
    cfg.symmetric_padding = TRUE;
    cfg.precluster = .5f;
    cfg.cluster_mode = clustering;
    cfg.output_tensor_meta = tensors;
    NvInferEngine *result = nvinfer_engine_open(&cfg);
    assert(result && nvinfer_engine_ready(result));
    nvinfer_cfg_clear(&cfg);
    return result;
}

static NvInferEngine *engine(gboolean gpu, gboolean tensors, unsigned clustering)
{
    NvInferEngine *result = engine_open(gpu ? "1" : "0", tensors, clustering);
    assert(nvinfer_engine_prepare_primary(result, FALSE));
    return result;
}

static NvDsBatchMeta *batch_new(unsigned n)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(4);
    for (unsigned i = 0; i < n; ++i) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = n - i - 1;
        frame->source_id = i;
        frame->source_frame_width = 32;
        frame->source_frame_height = 24;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    return batch;
}

static void compare(NvDsBatchMeta *a, NvDsBatchMeta *b, unsigned clustering, gboolean tensors)
{
    assert(a->num_frames_in_batch == b->num_frames_in_batch);
    NvDsFrameMetaList *lb = b->frame_meta_list;
    for (NvDsFrameMetaList *la = a->frame_meta_list; la; la = la->next, lb = lb->next) {
        NvDsFrameMeta *fa = la->data, *fb = lb->data;
        assert(fa->source_id == fb->source_id && fa->batch_id == fb->batch_id);
        assert(g_list_length(fa->obj_meta_list) == (clustering == 4 ? 4 : 3));
        assert(g_list_length(fa->obj_meta_list) == g_list_length(fb->obj_meta_list));
        NvDsObjectMetaList *ob = fb->obj_meta_list;
        for (NvDsObjectMetaList *oa = fa->obj_meta_list; oa; oa = oa->next, ob = ob->next) {
            NvDsObjectMeta *x = oa->data, *y = ob->data;
            assert(x->class_id == y->class_id && x->confidence == y->confidence);
            assert(x->rect_params.left == y->rect_params.left &&
                   x->rect_params.top == y->rect_params.top);
            assert(x->rect_params.width == y->rect_params.width &&
                   x->rect_params.height == y->rect_params.height);
            assert(x->unique_component_id == y->unique_component_id);
        }
        if (tensors) {
            gboolean found = FALSE;
            for (NvDsUserMetaList *l = fb->frame_user_meta_list; l; l = l->next) {
                NvDsUserMeta *user = l->data;
                if (user->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META) {
                    NvDsInferTensorMeta *tensor = user->user_meta_data;
                    assert(tensor->num_output_layers == 1 && tensor->out_buf_ptrs_host[0]);
                    const float *values = tensor->out_buf_ptrs_host[0];
                    assert(values[0] == 18.f + (float)fa->source_id);
                    found = TRUE;
                }
            }
            assert(found);
        }
    }
}
#endif

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
#ifndef MAINSTREAM_HAVE_HIP
    puts("SKIP: no HIP build");
#else
    if (!nvinfer_engine_hip_available()) {
        puts("SKIP: no HIP device");
        return 0;
    }
    enum { B = 4, C = 3, A = 256, F = 4 + C };
    float data[B * F * A];
    memset(data, 0, sizeof data);
    for (unsigned b = 0; b < B; ++b) {
        const float fields[4][F] = {{18 + b, 20, 20, 14, .5f, 0, 0},
                                    {18.1f + b, 20.1f, 20, 14, .75f, 0, 0},
                                    {0, 10, 10, 10, 0, .9f, 0},
                                    {45 + b, 44, 8, 8, 0, 0, .8f}};
        for (unsigned a = 0; a < 4; ++a)
            for (unsigned f = 0; f < F; ++f)
                data[(b * F + f) * A + a] = fields[a][f];
    }
    void *device = NULL;
    assert(hipMalloc(&device, sizeof data) == hipSuccess);
    int64_t dims[] = {B, F, A};
    fixture = (ProviderTensor){.ptr = device, .device = 1, .shape = dims, .shape_len = 3};
    NvBufSurfaceCreateParams params = {0};
    params.width = 32;
    params.height = 24;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surface = NULL;
    assert(!NvBufSurfaceCreate(&surface, B, &params) && surface);
    surface->numFilled = B;
    for (unsigned i = 0; i < B; ++i) {
        assert(!NvBufSurfaceMemSet(surface, i, 0, 64));
        assert(!NvBufSurfaceMemSet(surface, i, 1, 128));
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        unsigned clustering = mode == 0 ? 4 : 2;
        gboolean tensors = mode == 2;
        mock = FALSE;
        NvInferEngine *cpu = engine(FALSE, tensors, clustering),
                      *gpu = engine(TRUE, tensors, clustering);
        mock = TRUE;
        for (unsigned iteration = 0; iteration < 4; ++iteration) {
            unsigned actual = B - iteration;
            /* The last iteration forces whole-batch CPU fallback for a NaN score. */
            if (iteration == 3)
                data[4 * A + 20] = NAN;
            else
                data[4 * A + 20] = 0;
            assert(hipMemcpy(device, data, sizeof data, hipMemcpyHostToDevice) == hipSuccess);
            NvDsBatchMeta *a = batch_new(actual), *b = batch_new(actual);
            watching = TRUE;
            readback = 0;
            assert(nvinfer_engine_process_primary_batch(cpu, a, surface) ==
                   NVINFER_PRIMARY_SUCCEEDED);
            assert(readback >= actual * F * A * sizeof(float));
            readback = 0;
            assert(nvinfer_engine_process_primary_batch(gpu, b, surface) ==
                   NVINFER_PRIMARY_SUCCEEDED);
            if (!tensors && iteration != 3)
                assert(readback < actual * F * A * sizeof(float) / 2);
            else
                assert(readback >= actual * F * A * sizeof(float));
            watching = FALSE;
            compare(a, b, clustering, tensors);
            nvds_destroy_batch_meta(a);
            nvds_destroy_batch_meta(b);
        }
        mock = FALSE;
        nvinfer_engine_close(cpu);
        nvinfer_engine_close(gpu);
    }
    assert(releases == 24);

    /* The decoder is on unless the variable is exactly "0". An engine that
     * cannot allocate decoder storage, at startup or when a larger batch must
     * replace it, keeps producing the CPU callback's metadata and does not
     * return to the decoder. */
    const size_t dense = F * A * sizeof(float);
    data[4 * A + 20] = 0;
    assert(hipMemcpy(device, data, sizeof data, hipMemcpyHostToDevice) == hipSuccess);
    mock = FALSE;
    NvInferEngine *cpu = engine(FALSE, FALSE, 4), *unset = engine_open(NULL, FALSE, 4),
                  *grown = engine(TRUE, FALSE, 4), *unprepared = engine_open("1", FALSE, 4);
    assert(nvinfer_engine_prepare_primary(unset, FALSE));
    mock = watching = TRUE;
    provider_ran = FALSE;
    starve = TRUE;
    assert(nvinfer_engine_prepare_primary(unprepared, FALSE));
    starve = FALSE;
    assert(starved > 0);
    for (unsigned step = 0; step < 3; ++step) {
        /* grown: one sample on the decoder, then a starved larger batch, then
         * the same batch with memory available again. */
        unsigned actual = step ? B : 1;
        NvDsBatchMeta *want = batch_new(actual);
        assert(nvinfer_engine_process_primary_batch(cpu, want, surface) ==
               NVINFER_PRIMARY_SUCCEEDED);
        NvInferEngine *engines[] = {unset, grown, unprepared};
        for (unsigned i = 0; i < G_N_ELEMENTS(engines); ++i) {
            NvDsBatchMeta *got = batch_new(actual);
            unsigned before = starved;
            readback = 0;
            provider_ran = FALSE;
            starve = engines[i] == grown && step == 1;
            assert(nvinfer_engine_process_primary_batch(engines[i], got, surface) ==
                   NVINFER_PRIMARY_SUCCEEDED);
            assert((starved > before) == starve);
            starve = FALSE;
            if (engines[i] == unset || (engines[i] == grown && step == 0))
                assert(readback < actual * dense / 2);
            else
                assert(readback >= actual * dense);
            compare(want, got, 4, FALSE);
            nvds_destroy_batch_meta(got);
        }
        nvds_destroy_batch_meta(want);
    }
    mock = watching = FALSE;
    nvinfer_engine_close(cpu);
    nvinfer_engine_close(unset);
    nvinfer_engine_close(grown);
    nvinfer_engine_close(unprepared);
    assert(releases == runs);
    assert(hipFree(device) == hipSuccess);
    assert(!NvBufSurfaceDestroy(surface));
#endif
    return 0;
}
