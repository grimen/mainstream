/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer backend: A4 MIGraphX provider. HIP NV12 preprocess keeps the
 * CxHxW float tensor on device (ProviderTensor.device==1, offload_copy=0).
 * Host tensors remain the fallback when HIP is absent. ORT-MIGraphX EP is
 * dlopen-only fallback when native compile fails. Never links libmigraphx_c
 * or TensorRT.
 *
 * Custom bbox: custom-lib-path + parse-bbox-func-name dlopen NvDsInferParseCustomFunc
 * (CPU parse of host output tensors; D2H of outputs is OK). When those keys are
 * set on a detector (network-type=0), built-in YOLO decode is not used.
 * Missing lib/symbol → GST_ERROR, skip. Parser boxes are network-input pixels:
 * pre-cluster filter, cluster, then map to frame pixels (DS attach path).
 *
 * IPlugin stand-in: same custom-lib-path, optional NvDsInferPluginFactoryRuntimeGet
 * (HIP vtable, not TensorRT) / NvDsInferHipPluginEnqueue / InitializeInputLayers.
 *
 * mainstream patch (patches/classifier-display-text.md): propagate classifier labels to object display text.
 * Rebase record: patches/classifier-display-text.md.
 */
#include "nvinfer_engine.h"

#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_roi_meta.h"
#ifdef MAINSTREAM_HAVE_VA
#include "nvbufsurface_priv.h"
#endif
#include "nvds_roi_gather.h"
#include "nvdsinfer.h"
#include "nvinfer_cluster.h"
#include "nvinfer_custom_parser.h"
#include "nvinfer_plugin.h"
#include "nvinfer_preproc_hip.h"
#include "nvinfer_yolo_gpu.h"
#include "int8_calib.h"
#include "provider.h"
#include "mgx_api.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>

#include "../nvdspreprocess/custom_preprocess.h"

#include <gst/gst.h>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

typedef enum {
    PRIMARY_PREPROC,
    PRIMARY_PREPROC_WAIT,
    PRIMARY_PROVIDER,
    PRIMARY_METADATA,
    PRIMARY_RELEASE,
    PRIMARY_STAGE_COUNT
} PrimaryStage;

struct NvInferEngine {
    NvInferCfg cfg;
    ProviderCtx *ctx;
    ProviderProgram *prog;
    int64_t shape[8];
    int32_t shape_len;
    int npar;
    /* input-tensor-meta with no infer-dims: compile the first bound tensor's
     * HxW instead of the 640 default, which would reject the preprocess tensor. */
    int compile_on_tensor;
    int n_in; /* 0 unknown; 1 or 2 after first successful run */
    char fail_reason[192];
    gchar in_name[64];
    gchar backend[32];
    gchar migraphx_target[8];
    int warmup_done;
    gboolean primary_prepared;
    gboolean primary_timing;
    guint64 primary_calls, primary_samples, primary_failures;
    gint64 primary_us[PRIMARY_STAGE_COUNT];
    NvInferTensorPool *tensor_pool;
    NvBufSurface *preproc_surf;
    guint preproc_idx;
    const float *bound_tensor;
    int bound_device, bound_c, bound_h, bound_w, bound_seq;
    NvDsRoiMeta *classifier_roi;
    int bound_x, bound_y, bound_roi_w, bound_roi_h;
    float bound_scale_x, bound_scale_y, bound_pad_x, bound_pad_y;
    NvDsObjectMeta *active_parent; /* set only while parsing one secondary crop */
    int crop_x, crop_y, crop_w, crop_h, frame_w, frame_h;
    void *hip_in;
    size_t hip_in_cap;
    void *hip_batch;
    size_t hip_batch_cap;
#ifdef MAINSTREAM_HAVE_HIP
    void *primary_output_host;
    size_t primary_output_cap;
    hipStream_t primary_output_stream;
    gboolean primary_output_pending, primary_output_broken;
    ProviderTensor *primary_output_held;
#endif
    void *custom_lib;
    void *parse_bbox_func;
    gboolean yolo_gpu_enabled;
    NvInferYoloGpu *yolo_gpu;
    float *yolo_thresholds;
    guint64 yolo_gpu_calls, yolo_gpu_samples, yolo_gpu_fallbacks;
    int custom_parse_wanted; /* both custom-lib-path and parse-bbox-func-name */
    void *classifier_lib;
    void *parse_classifier_func;
    int custom_classifier_wanted;
    void *seg_lib;
    void *parse_seg_func;
    int custom_seg_wanted;
    void *mask_lib;
    void *parse_mask_func;
    int custom_mask_wanted;
    NvInferPlugin *plugin;
    FILE *overwrite_input_file;
    FILE *overwrite_output_files[NVINFER_CFG_MAX_OUTPUT_NAMES];
    guint64 file_write_batch_num;
    GstBuffer *cur_inbuf; /* input buffer of the inference in progress */
    /* batch-size as configured. cfg.batch_size becomes the compiled program
     * capacity, which can be smaller (four above eight, or a static model's
     * batch); frames up to this count run as capacity-sized chunks. */
    guint configured_batch;
};

gboolean nvinfer_engine_tensor_file_io(const void *tensor, size_t bytes, gboolean device,
                                       FILE *file, gboolean read_file)
{
    if (!tensor || !file || !bytes)
        return FALSE;
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        void *host = g_malloc(bytes);
        gboolean ok = FALSE;
        if (read_file) {
            ok = fread(host, 1, bytes, file) == bytes &&
                 hipMemcpy((void *)tensor, host, bytes, hipMemcpyHostToDevice) == hipSuccess;
        }
        else {
            ok = hipMemcpy(host, tensor, bytes, hipMemcpyDeviceToHost) == hipSuccess &&
                 fwrite(host, 1, bytes, file) == bytes;
        }
        g_free(host);
        return ok;
    }
#else
    if (device)
        return FALSE;
#endif
    if (read_file) {
        void *host = g_malloc(bytes);
        gboolean ok = fread(host, 1, bytes, file) == bytes;
        if (ok)
            memcpy((void *)tensor, host, bytes);
        g_free(host);
        return ok;
    }
    return fwrite(tensor, 1, bytes, file) == bytes;
}

static size_t tensor_data_type_size(int data_type)
{
    switch (data_type) {
        case FLOAT:
        case INT32:
            return sizeof(float);
        case HALF:
            return sizeof(uint16_t);
        case INT8:
        case UINT8:
            return sizeof(uint8_t);
        case INT64:
            return sizeof(int64_t);
        default:
            return 0;
    }
}

static size_t output_bytes(const ProviderTensor *tensor)
{
    size_t elements = 1;
    if (!tensor || !tensor->ptr || tensor->shape_len <= 0 || !tensor->shape)
        return 0;
    for (int32_t i = 0; i < tensor->shape_len; i++) {
        if (tensor->shape[i] <= 0 || (size_t)tensor->shape[i] > SIZE_MAX / elements)
            return 0;
        elements *= (size_t)tensor->shape[i];
    }
    size_t item_size = tensor_data_type_size(tensor->data_type);
    return item_size && elements <= SIZE_MAX / item_size ? elements * item_size : 0;
}

static void tensor_meta_buffers_free(NvDsInferTensorMeta *tensor)
{
    if (!tensor || !tensor->output_layers_info)
        return;
    for (guint i = 0; i < tensor->num_output_layers; i++) {
        void *host = tensor->out_buf_ptrs_host ? tensor->out_buf_ptrs_host[i] : NULL;
        void *dev = tensor->out_buf_ptrs_dev ? tensor->out_buf_ptrs_dev[i] : NULL;
        g_free((gpointer)tensor->output_layers_info[i].layerName);
        tensor->output_layers_info[i].layerName = NULL;
        g_free(host);
        if (tensor->out_buf_ptrs_host)
            tensor->out_buf_ptrs_host[i] = NULL;
#ifdef MAINSTREAM_HAVE_HIP
        if (dev)
            (void)hipFree(dev);
#else
        (void)dev;
#endif
        if (tensor->out_buf_ptrs_dev)
            tensor->out_buf_ptrs_dev[i] = NULL;
    }
    g_free(tensor->output_layers_info);
    g_free(tensor->out_buf_ptrs_host);
    g_free(tensor->out_buf_ptrs_dev);
    tensor->output_layers_info = NULL;
    tensor->out_buf_ptrs_host = NULL;
    tensor->out_buf_ptrs_dev = NULL;
    tensor->num_output_layers = 0;
}

static void tensor_meta_free(NvDsInferTensorMeta *tensor)
{
    if (!tensor)
        return;
    tensor_meta_buffers_free(tensor);
    g_free(tensor);
}

struct NvInferTensorPool {
    NvDsInferTensorMeta **slot;
    guint *free_idx;
    guint cap;
    guint nfree;
    gboolean auto_inc;
};

NvInferTensorPool *nvinfer_tensor_pool_new(guint size, gboolean auto_inc)
{
    NvInferTensorPool *pool;
    guint i;
    if (size == 0)
        return NULL;
    pool = g_new0(NvInferTensorPool, 1);
    pool->cap = size;
    pool->auto_inc = auto_inc;
    pool->slot = g_new0(NvDsInferTensorMeta *, size);
    pool->free_idx = g_new(guint, size);
    for (i = 0; i < size; i++) {
        pool->slot[i] = g_new0(NvDsInferTensorMeta, 1);
        pool->slot[i]->priv_data = pool;
        pool->free_idx[i] = i;
    }
    pool->nfree = size;
    return pool;
}

NvDsInferTensorMeta *nvinfer_tensor_pool_acquire(NvInferTensorPool *pool)
{
    guint idx;
    NvDsInferTensorMeta *meta;
    void *priv;
    if (!pool)
        return g_new0(NvDsInferTensorMeta, 1);
    if (pool->nfree == 0) {
        guint n;
        if (!pool->auto_inc)
            return NULL;
        n = pool->cap + 1;
        pool->slot = g_renew(NvDsInferTensorMeta *, pool->slot, n);
        pool->free_idx = g_renew(guint, pool->free_idx, n);
        pool->slot[pool->cap] = g_new0(NvDsInferTensorMeta, 1);
        pool->slot[pool->cap]->priv_data = pool;
        pool->free_idx[pool->nfree++] = pool->cap;
        pool->cap = n;
    }
    idx = pool->free_idx[--pool->nfree];
    meta = pool->slot[idx];
    priv = meta->priv_data;
    tensor_meta_buffers_free(meta);
    memset(meta, 0, sizeof *meta);
    meta->priv_data = priv;
    return meta;
}

void nvinfer_tensor_pool_release(NvInferTensorPool *pool, NvDsInferTensorMeta *meta)
{
    guint i;
    void *priv;
    if (!meta)
        return;
    if (!pool || meta->priv_data != pool) {
        tensor_meta_free(meta);
        return;
    }
    for (i = 0; i < pool->nfree; i++)
        if (pool->slot[pool->free_idx[i]] == meta)
            return;
    priv = meta->priv_data;
    tensor_meta_buffers_free(meta);
    memset(meta, 0, sizeof *meta);
    meta->priv_data = priv;
    for (i = 0; i < pool->cap; i++) {
        if (pool->slot[i] == meta) {
            pool->free_idx[pool->nfree++] = i;
            return;
        }
    }
}

void nvinfer_tensor_pool_free(NvInferTensorPool *pool)
{
    guint i;
    char *is_free;
    if (!pool)
        return;
    /* Checked-out shells stay with their user meta. Clearing priv_data makes
     * release free them. Only the free list is freed here. */
    is_free = (char *)g_malloc0(pool->cap);
    for (i = 0; i < pool->nfree; i++) {
        if (pool->free_idx[i] < pool->cap)
            is_free[pool->free_idx[i]] = 1;
    }
    for (i = 0; i < pool->cap; i++) {
        if (!pool->slot[i])
            continue;
        pool->slot[i]->priv_data = NULL;
        if (is_free[i])
            tensor_meta_free(pool->slot[i]);
    }
    g_free(is_free);
    g_free(pool->slot);
    g_free(pool->free_idx);
    g_free(pool);
}

#ifdef MAINSTREAM_HAVE_HIP
static gboolean gpu_bytes_allowed(const NvInferCfg *cfg, size_t bytes)
{
    if (!cfg || cfg->max_gpu_mem_per <= 0.f)
        return TRUE;
    size_t free_b = 0, total = 0;
    if (hipMemGetInfo(&free_b, &total) != hipSuccess || total == 0)
        return FALSE;
    return (double)bytes <= ((double)cfg->max_gpu_mem_per / 100.0) * (double)total;
}
#endif

gboolean nvinfer_preproc_subtract_mean_file(float *dst, int device, int C, int H, int W, int nhwc,
                                            const char *path)
{
    size_t n, i;
    float *mean;
    FILE *fp;
    if (!dst || !path || !path[0] || C <= 0 || H <= 0 || W <= 0)
        return FALSE;
    n = (size_t)C * (size_t)H * (size_t)W;
    mean = (float *)g_malloc(n * sizeof(float));
    fp = fopen(path, "rb");
    if (!mean || !fp || fread(mean, sizeof(float), n, fp) != n) {
        if (fp)
            fclose(fp);
        g_free(mean);
        return FALSE;
    }
    fclose(fp);
    if (device) {
#ifdef MAINSTREAM_HAVE_HIP
        int rc = nvinfer_preproc_hip_subtract_mean(dst, mean, C, H, W, nhwc);
        g_free(mean);
        return rc == 0;
#else
        g_free(mean);
        return FALSE;
#endif
    }
    if (!nhwc) {
        for (i = 0; i < n; i++)
            dst[i] -= mean[i];
    }
    else {
        int c, y, x;
        for (c = 0; c < C; c++) {
            for (y = 0; y < H; y++) {
                for (x = 0; x < W; x++)
                    dst[((size_t)y * (size_t)W + (size_t)x) * (size_t)C + (size_t)c] -=
                        mean[((size_t)c * (size_t)H + (size_t)y) * (size_t)W + (size_t)x];
            }
        }
    }
    g_free(mean);
    return TRUE;
}

/* device=1 keeps the buffer (engine-owned HIP input). Host buffers are freed
 * when subtraction fails. */
static float *finish_preproc(NvInferEngine *e, float *dst, int device, int C, int H, int W)
{
    if (!dst)
        return NULL;
    if (!e->cfg.mean_file[0])
        return dst;
    if (!nvinfer_preproc_subtract_mean_file(dst, device, C, H, W, e->cfg.network_input_order == 1,
                                            e->cfg.mean_file)) {
        if (!device)
            g_free(dst);
        return NULL;
    }
    return dst;
}

static void tensor_meta_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    NvDsInferTensorMeta *tensor = user ? user->user_meta_data : NULL;
    if (tensor && tensor->priv_data)
        nvinfer_tensor_pool_release(tensor->priv_data, tensor);
    else
        tensor_meta_free(tensor);
    if (user)
        user->user_meta_data = NULL;
}

static gpointer tensor_meta_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    NvDsInferTensorMeta *src = user ? user->user_meta_data : NULL;
    if (!src)
        return NULL;
    NvDsInferTensorMeta *dst = g_new0(NvDsInferTensorMeta, 1);
    *dst = *src;
    dst->output_layers_info = g_new0(NvDsInferLayerInfo, src->num_output_layers);
    dst->out_buf_ptrs_host = g_new0(void *, src->num_output_layers);
    dst->out_buf_ptrs_dev = g_new0(void *, src->num_output_layers);
    dst->priv_data = NULL;
    for (guint i = 0; i < src->num_output_layers; i++) {
        dst->output_layers_info[i] = src->output_layers_info[i];
        dst->output_layers_info[i].layerName = g_strdup(src->output_layers_info[i].layerName);
        dst->output_layers_info[i].buffer = NULL;
        size_t bytes = (size_t)src->output_layers_info[i].inferDims.numElements *
                       tensor_data_type_size(src->output_layers_info[i].dataType);
        if (src->out_buf_ptrs_host[i])
            dst->out_buf_ptrs_host[i] = g_memdup2(src->out_buf_ptrs_host[i], bytes);
#ifdef MAINSTREAM_HAVE_HIP
        if (src->out_buf_ptrs_dev[i] && bytes > 0) {
            void *dev = NULL;
            if (hipMalloc(&dev, bytes) == hipSuccess &&
                hipMemcpy(dev, src->out_buf_ptrs_dev[i], bytes, hipMemcpyDeviceToDevice) ==
                    hipSuccess)
                dst->out_buf_ptrs_dev[i] = dev;
            else if (dev)
                (void)hipFree(dev);
        }
#endif
    }
    return dst;
}

static gboolean tensor_dims_from_shape(const NvInferCfg *cfg, const ProviderTensor *out,
                                       NvDsInferLayerInfo *layer, size_t bytes)
{
    guint batch = cfg && cfg->batch_size ? cfg->batch_size : 1;
    int leading_batch;
    guint num_dims;
    if (!out->shape || out->shape_len < 1 || out->shape_len > NVDSINFER_MAX_DIMS + 1)
        return FALSE;
    /* NvDsInferLayerInfo.inferDims excludes the batch axis. A one-frame
     * output (the overlap slot's per-frame fallback at batch-size 4) leads
     * with a batch axis of 1, not the configured batch-size. A squeezed B1
     * output has no batch axis and keeps its first dimension. */
    leading_batch = out->shape[0] == (int64_t)batch || (out->shape_len > 1 && out->shape[0] == 1);
    num_dims = leading_batch ? (out->shape_len > 1 ? (guint)out->shape_len - 1 : 1)
                             : (guint)out->shape_len;
    if (num_dims == 0 || num_dims > NVDSINFER_MAX_DIMS)
        return FALSE;
    layer->inferDims.numDims = num_dims;
    if (leading_batch && out->shape_len == 1)
        layer->inferDims.d[0] = 1;
    else if (leading_batch) {
        for (int32_t d = 1; d < out->shape_len; d++)
            layer->inferDims.d[d - 1] = (guint)out->shape[d];
    }
    else {
        for (int32_t d = 0; d < out->shape_len; d++)
            layer->inferDims.d[d] = (guint)out->shape[d];
    }
    size_t item_size = tensor_data_type_size(layer->dataType);
    if (!item_size)
        return FALSE;
    layer->inferDims.numElements = (guint)(bytes / item_size);
    return TRUE;
}

/* staged, when set, parallels outputs: an entry that is already a host view of
 * the same device output supplies the host copy, so those bytes are not
 * downloaded a second time. The metadata still owns its own buffers. */
static gboolean tensor_meta_fill_staged(const NvInferCfg *cfg, NvInferTensorPool *pool,
                                        const ProviderTensor *outputs, const ProviderTensor *staged,
                                        int32_t count, NvDsInferTensorMeta **out)
{
    NvDsInferTensorMeta *tensor;
    if (out)
        *out = NULL;
    if (!cfg || !out || !outputs || count <= 0)
        return FALSE;
    tensor = nvinfer_tensor_pool_acquire(pool);
    if (!tensor) {
        GST_ERROR("nvinfer: tensor meta pool exhausted (auto-inc-mem is off)");
        return FALSE;
    }
    tensor->unique_id = cfg->unique_id;
    tensor->num_output_layers = (guint)count;
    tensor->output_layers_info = g_new0(NvDsInferLayerInfo, count);
    tensor->out_buf_ptrs_host = g_new0(void *, count);
    tensor->out_buf_ptrs_dev = g_new0(void *, count);
    tensor->gpu_id = (gint)cfg->gpu_id;
    tensor->maintain_aspect_ratio = cfg->maintain_aspect;
    tensor->symmetric_padding = cfg->symmetric_padding;
    for (int32_t i = 0; i < count; i++) {
        const ProviderTensor *layer_out = &outputs[i];
        size_t bytes = output_bytes(layer_out);
        NvDsInferLayerInfo *layer = &tensor->output_layers_info[i];
        layer->dataType = (NvDsInferDataType)layer_out->data_type;
        if (!bytes || bytes / sizeof(float) > G_MAXUINT ||
            !tensor_dims_from_shape(cfg, layer_out, layer, bytes)) {
            if (tensor->priv_data)
                nvinfer_tensor_pool_release(tensor->priv_data, tensor);
            else
                tensor_meta_free(tensor);
            return FALSE;
        }
        layer->bindingIndex = i;
        layer->layerName =
            g_strdup(layer_out->name && layer_out->name[0] ? layer_out->name : "output");
        if (layer_out->device) {
#ifdef MAINSTREAM_HAVE_HIP
            void *dev = NULL;
            if (!gpu_bytes_allowed(cfg, bytes) || hipMalloc(&dev, bytes) != hipSuccess ||
                hipMemcpy(dev, layer_out->ptr, bytes, hipMemcpyDeviceToDevice) != hipSuccess) {
                if (dev)
                    (void)hipFree(dev);
                if (tensor->priv_data)
                    nvinfer_tensor_pool_release(tensor->priv_data, tensor);
                else
                    tensor_meta_free(tensor);
                return FALSE;
            }
            tensor->out_buf_ptrs_dev[i] = dev;
#else
            if (tensor->priv_data)
                nvinfer_tensor_pool_release(tensor->priv_data, tensor);
            else
                tensor_meta_free(tensor);
            return FALSE;
#endif
        }
        if (!layer_out->device || !cfg->disable_output_host_copy) {
            tensor->out_buf_ptrs_host[i] = g_try_malloc(bytes);
            if (!tensor->out_buf_ptrs_host[i]) {
                if (tensor->priv_data)
                    nvinfer_tensor_pool_release(tensor->priv_data, tensor);
                else
                    tensor_meta_free(tensor);
                return FALSE;
            }
            const void *host_bytes = !layer_out->device            ? layer_out->ptr
                                     : staged && !staged[i].device ? staged[i].ptr
                                                                   : NULL;
            if (!host_bytes) {
#ifdef MAINSTREAM_HAVE_HIP
                if (hipMemcpy(tensor->out_buf_ptrs_host[i], layer_out->ptr, bytes,
                              hipMemcpyDeviceToHost) != hipSuccess) {
                    if (tensor->priv_data)
                        nvinfer_tensor_pool_release(tensor->priv_data, tensor);
                    else
                        tensor_meta_free(tensor);
                    return FALSE;
                }
#else
                if (tensor->priv_data)
                    nvinfer_tensor_pool_release(tensor->priv_data, tensor);
                else
                    tensor_meta_free(tensor);
                return FALSE;
#endif
            }
            else
                memcpy(tensor->out_buf_ptrs_host[i], host_bytes, bytes);
        }
    }
    *out = tensor;
    return TRUE;
}

gboolean nvinfer_tensor_meta_fill(const NvInferCfg *cfg, NvInferTensorPool *pool,
                                  const ProviderTensor *outputs, int32_t count,
                                  NvDsInferTensorMeta **out)
{
    return tensor_meta_fill_staged(cfg, pool, outputs, NULL, count, out);
}

static gboolean attach_tensor_meta(NvInferEngine *e, const ProviderTensor *outputs,
                                   const ProviderTensor *staged, int32_t count, guint c, guint h,
                                   guint w, NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                   NvDsObjectMeta *obj, gboolean sample_view)
{
    if (!e->cfg.output_tensor_meta)
        return TRUE;
    if (!outputs || count <= 0 || !batch || !frame)
        return FALSE;
    NvDsInferTensorMeta *tensor = NULL;
    NvInferCfg fill_cfg = e->cfg;
    if (sample_view)
        fill_cfg.batch_size = 1;
    if (!tensor_meta_fill_staged(&fill_cfg, e->tensor_pool, outputs, staged, count, &tensor)) {
        nvinfer_engine_set_fail_reason(e, "tensor meta fill failed");
        return FALSE;
    }
    tensor->network_info = (NvDsInferNetworkInfo){.width = w, .height = h, .channels = c};
    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    if (!user) {
        if (tensor->priv_data)
            nvinfer_tensor_pool_release(tensor->priv_data, tensor);
        else
            tensor_meta_free(tensor);
        nvinfer_engine_set_fail_reason(e, "user meta pool acquire failed");
        return FALSE;
    }
    user->base_meta.meta_type = NVDSINFER_TENSOR_OUTPUT_META;
    user->base_meta.copy_func = tensor_meta_copy;
    user->base_meta.release_func = tensor_meta_release;
    user->user_meta_data = tensor;
    if (obj)
        nvds_add_user_meta_to_obj(obj, user);
    else
        nvds_add_user_meta_to_frame(frame, user);
    return TRUE;
}

static gboolean raw_output_layer(NvInferEngine *e, const ProviderTensor *tensor, size_t bytes)
{
    gchar file_name[256];
    const char *name = tensor->name ? tensor->name : "output";
    g_snprintf(file_name, sizeof file_name,
               "gstnvdsinfer_uid-%02u_layer-%s_batch-%010" G_GUINT64_FORMAT "_batchsize-01.bin",
               e->cfg.unique_id, name, e->file_write_batch_num);
    for (gchar *p = file_name; *p; p++)
        if (*p == '/' || *p == '\\')
            *p = '_';
    FILE *file = fopen(file_name, "wb");
    gboolean ok = nvinfer_engine_tensor_file_io(tensor->ptr, bytes, tensor->device, file, FALSE);
    if (file)
        fclose(file);
    return ok;
}

static const void *host_out_raw(const ProviderTensor *tensor, size_t *bytes, void **hold);

typedef void (*RawOutputCallback)(GstBuffer *buf, NvDsInferNetworkInfo *network_info,
                                  NvDsInferLayerInfo *layers_info, guint num_layers,
                                  guint batch_size, gpointer user_data);

/* gstnvinfer.cpp calls raw-output-generated-callback after each inferred
 * batch with the input buffer, the network info, every output layer in host
 * memory and the batch size. This path infers one frame or object at a time,
 * so the batch size is 1 and each layer's dims are per sample. */
static gboolean raw_output_callback(NvInferEngine *e, const ProviderTensor *outputs, int32_t count,
                                    int C, int H, int W)
{
    NvDsInferLayerInfo *layers = g_new0(NvDsInferLayerInfo, (guint)MAX(count, 1));
    void **holds = g_new0(void *, (guint)MAX(count, 1));
    gboolean ok = TRUE;
    for (int32_t i = 0; i < count && ok; i++) {
        const ProviderTensor *t = &outputs[i];
        size_t bytes = 0;
        NvDsInferLayerInfo *layer = &layers[i];
        layer->dataType = (NvDsInferDataType)t->data_type;
        layer->bindingIndex = i;
        layer->layerName = t->name;
        layer->buffer = (void *)host_out_raw(t, &bytes, &holds[i]);
        size_t item = tensor_data_type_size(t->data_type);
        ok = layer->buffer && item && t->shape && t->shape_len > 0;
        int32_t first = t->shape_len > 1 ? 1 : 0;
        for (int32_t d = first; ok && d < t->shape_len && d - first < NVDSINFER_MAX_DIMS; d++)
            layer->inferDims.d[layer->inferDims.numDims++] = (unsigned int)t->shape[d];
        if (ok)
            layer->inferDims.numElements = (unsigned int)(bytes / item);
    }
    if (ok) {
        NvDsInferNetworkInfo net = {
            .width = (unsigned)W, .height = (unsigned)H, .channels = (unsigned)C};
        ((RawOutputCallback)e->cfg.raw_output_cb)(e->cur_inbuf, &net, layers, (guint)count, 1,
                                                  e->cfg.raw_output_cb_ud);
    }
    for (int32_t i = 0; i < count; i++)
        g_free(holds[i]);
    g_free(holds);
    g_free(layers);
    return ok;
}

static gboolean raw_output_batch(NvInferEngine *e, const ProviderTensor *outputs, int32_t count,
                                 int C, int H, int W)
{
    if (e->cfg.raw_output_file_write) {
        for (int32_t i = 0; i < count; i++)
            if (!raw_output_layer(e, &outputs[i], output_bytes(&outputs[i])))
                return FALSE;
        e->file_write_batch_num++;
    }
    return !e->cfg.raw_output_cb || raw_output_callback(e, outputs, count, C, H, W);
}

static gboolean input_tensor_io(NvInferEngine *e, float *tensor, gboolean device, size_t bytes)
{
    if (e->cfg.dump_input_tensor) {
        FILE *file = fopen("ip_tensor_dump.bin", "ab");
        gboolean ok = nvinfer_engine_tensor_file_io(tensor, bytes, device, file, FALSE);
        if (file)
            fclose(file);
        if (!ok)
            return FALSE;
    }
    if (e->cfg.overwrite_input_tensor) {
        if (!e->overwrite_input_file)
            e->overwrite_input_file = fopen(e->cfg.ip_tensor_file, "rb");
        if (!nvinfer_engine_tensor_file_io(tensor, bytes, device, e->overwrite_input_file, TRUE))
            return FALSE;
    }
    return TRUE;
}

static gboolean output_tensor_io(NvInferEngine *e, ProviderTensor *outputs, int32_t count)
{
    if (!e->cfg.dump_output_tensor && !e->cfg.overwrite_output_tensor)
        return TRUE;
    if (e->cfg.overwrite_output_tensor && (guint)count != e->cfg.n_op_tensor_files)
        return FALSE;
    for (int32_t i = 0; i < count; i++) {
        size_t bytes = output_bytes(&outputs[i]);
        if (!bytes)
            return FALSE;
        if (e->cfg.dump_output_tensor) {
            gchar *name = g_strdup(outputs[i].name ? outputs[i].name : "output");
            for (char *p = name; *p; p++)
                if (*p == '/' || *p == '\\')
                    *p = '-';
            gchar *path = g_strdup_printf("%s_op_tensor.bin", name);
            FILE *file = fopen(path, "ab");
            gboolean ok = nvinfer_engine_tensor_file_io(outputs[i].ptr, bytes, outputs[i].device,
                                                        file, FALSE);
            if (file)
                fclose(file);
            g_free(path);
            g_free(name);
            if (!ok)
                return FALSE;
        }
        if (e->cfg.overwrite_output_tensor) {
            if (!e->overwrite_output_files[i])
                e->overwrite_output_files[i] = fopen(e->cfg.op_tensor_files[i], "rb");
            if (!nvinfer_engine_tensor_file_io(outputs[i].ptr, bytes, outputs[i].device,
                                               e->overwrite_output_files[i], TRUE))
                return FALSE;
        }
    }
    return TRUE;
}

static int g_roi_hip_hits;
static int g_preproc_hip_hits;
static int g_device_surface_reads;
static int g_last_input_device;
static uint64_t g_preprocess_provider_runs;
static uint64_t g_provider_calls;
static int g_last_provider_batch;

uint64_t nvinfer_engine_provider_call_count(void)
{
    return __atomic_load_n(&g_provider_calls, __ATOMIC_RELAXED);
}

int nvinfer_engine_last_provider_batch(void)
{
    return __atomic_load_n(&g_last_provider_batch, __ATOMIC_RELAXED);
}

int nvinfer_engine_roi_hip_hits(void)
{
    return __atomic_load_n(&g_roi_hip_hits, __ATOMIC_RELAXED);
}

int nvinfer_engine_preproc_hip_hits(void)
{
    return __atomic_load_n(&g_preproc_hip_hits, __ATOMIC_RELAXED);
}

int nvinfer_engine_hip_available(void)
{
#ifdef MAINSTREAM_HAVE_HIP
    return nvinfer_preproc_hip_available();
#else
    return 0;
#endif
}

int nvinfer_engine_device_surface_reads(void)
{
    return __atomic_load_n(&g_device_surface_reads, __ATOMIC_RELAXED);
}

int nvinfer_engine_last_input_device(void)
{
    return __atomic_load_n(&g_last_input_device, __ATOMIC_RELAXED);
}

void nvinfer_engine_set_fail_reason(NvInferEngine *e, const char *msg)
{
    if (!e)
        return;
    g_strlcpy(e->fail_reason, msg ? msg : "", sizeof e->fail_reason);
}

const char *nvinfer_engine_fail_reason(const NvInferEngine *e)
{
    return e ? e->fail_reason : "";
}

uint64_t nvinfer_engine_preprocess_provider_runs(void)
{
    return __atomic_load_n(&g_preprocess_provider_runs, __ATOMIC_RELAXED);
}

uint64_t nvinfer_engine_input_tensor_d2h_count(void)
{
#ifdef MAINSTREAM_HAVE_HIP
    return nvinfer_preproc_hip_tensor_d2h_count();
#else
    return 0;
#endif
}

int nvinfer_engine_note_device_surface(NvBufSurface *surf, guint idx)
{
    NvBufSurfaceParams *sp;
    int ok = 0;
    if (!surf || surf->memType != NVBUF_MEM_CUDA_DEVICE || !surf->surfaceList)
        return 0;
    if (idx >= surf->batchSize)
        return 0;
    sp = &surf->surfaceList[idx];
    if (NvBufSurfaceMapCudaBuffer(surf, (int)idx) == 0) {
        ok = sp->mappedAddr.cudaPtr != NULL;
        NvBufSurfaceUnMapCudaBuffer(surf, (int)idx);
    }
    if (ok)
        __atomic_fetch_add(&g_device_surface_reads, 1, __ATOMIC_RELAXED);
    return ok;
}

void nvinfer_engine_bind_surface(NvInferEngine *e, NvBufSurface *surf, guint idx)
{
    if (!e)
        return;
    e->preproc_surf = surf;
    e->preproc_idx = idx;
}

void nvinfer_engine_bind_tensor(NvInferEngine *e, const float *tensor, int device, int channels,
                                int height, int width, int x, int y, int roi_width, int roi_height)
{
    if (!e)
        return;
    e->bound_tensor = tensor;
    e->bound_device = device;
    e->bound_c = channels;
    e->bound_h = height;
    e->bound_w = width;
    e->bound_x = x;
    e->bound_y = y;
    e->bound_roi_w = roi_width;
    e->bound_roi_h = roi_height;
    e->bound_scale_x = 1.f;
    e->bound_scale_y = 1.f;
    e->bound_pad_x = 0.f;
    e->bound_pad_y = 0.f;
    e->bound_seq = 0;
    e->classifier_roi = NULL;
}

void nvinfer_engine_bind_sequence(NvInferEngine *e, int sequence)
{
    if (!e)
        return;
    e->bound_seq = sequence > 0 ? sequence : 0;
}

void nvinfer_engine_set_raw_output_callback(NvInferEngine *e, gpointer callback, gpointer user_data)
{
    if (!e)
        return;
    e->cfg.raw_output_cb = callback;
    e->cfg.raw_output_cb_ud = user_data;
}

void nvinfer_engine_bind_classifier_roi(NvInferEngine *e, void *roi)
{
    if (!e)
        return;
    e->classifier_roi = (NvDsRoiMeta *)roi;
}

void nvinfer_engine_bind_tensor_transform(NvInferEngine *e, float scale_x, float scale_y,
                                          float pad_x, float pad_y)
{
    if (!e)
        return;
    e->bound_scale_x = scale_x;
    e->bound_scale_y = scale_y;
    e->bound_pad_x = pad_x;
    e->bound_pad_y = pad_y;
}

static int ev_arm;
static GString *ev_boxes;
/* Engines attach detections from independent threads, so the shared diagnostic
 * box list has its own lock. It is taken only while evidence is armed. */
static GMutex ev_lock;

void nvinfer_evidence_arm_boxes(gboolean on)
{
    g_mutex_lock(&ev_lock);
    g_atomic_int_set(&ev_arm, on ? 1 : 0);
    if (on) {
        if (!ev_boxes)
            ev_boxes = g_string_new("");
        else
            g_string_truncate(ev_boxes, 0);
    }
    g_mutex_unlock(&ev_lock);
}

static void evidence_line(const char *line)
{
    const char *path = getenv("MAINSTREAM_643_EVIDENCE");
    FILE *f;
    if (!path || !path[0] || !line)
        return;
    f = fopen(path, "a");
    if (!f)
        return;
    if (flock(fileno(f), LOCK_EX) == 0) {
        fputs(line, f);
        fputc('\n', f);
        fflush(f);
        flock(fileno(f), LOCK_UN);
    }
    fclose(f);
}

void nvinfer_engine_note_preprocess_consumption(const float *tensor, int device, int channels,
                                                int height, int width, const char *tensor_name,
                                                const int *shape, int shape_len, guint source_id,
                                                guint frame_num, guint64 pts, float roi_left,
                                                float roi_top, float roi_width, float roi_height,
                                                guint gie_id, gboolean input_tensor_meta)
{
    size_t nfloat;
    void *hold = NULL;
    const float *hp;
    uint64_t hash = 0;
    char shape_s[96];
    char line[2048];
    int i;
    const char *boxes;
    if (!getenv("MAINSTREAM_643_EVIDENCE"))
        return;
    nfloat = (size_t)channels * (size_t)height * (size_t)width;
    hp = tensor;
    if (device && tensor && nfloat) {
#ifdef MAINSTREAM_HAVE_HIP
        hold = g_malloc(nfloat * sizeof(float));
        if (!hold ||
            hipMemcpy(hold, tensor, nfloat * sizeof(float), hipMemcpyDeviceToHost) != hipSuccess) {
            g_free(hold);
            hold = NULL;
            hp = NULL;
        }
        else
            hp = (const float *)hold;
#else
        hp = NULL;
#endif
    }
    if (hp && nfloat)
        hash = nvdspreprocess_fnv64(hp, nfloat * sizeof(float));
    g_free(hold);
    shape_s[0] = 0;
    for (i = 0; i < shape_len && i < 8; i++) {
        char piece[16];
        snprintf(piece, sizeof piece, "%s%d", i ? ";" : "", shape[i]);
        g_strlcat(shape_s, piece, sizeof shape_s);
    }
    g_mutex_lock(&ev_lock);
    boxes = ev_boxes && ev_boxes->len ? ev_boxes->str : "";
    snprintf(line, sizeof line,
             "{\"kind\":\"consumed\",\"gie_id\":%u,\"input_tensor_meta\":%d,\"tensor_name\":\"%s\","
             "\"shape\":\"%s\",\"source_id\":%u,\"frame_num\":%u,\"pts\":%" G_GUINT64_FORMAT ","
             "\"roi\":[%.2f,%.2f,%.2f,%.2f],\"slice_hash\":\"%016llx\",\"boxes\":[%s]}",
             gie_id, input_tensor_meta ? 1 : 0, tensor_name ? tensor_name : "", shape_s, source_id,
             frame_num, pts, roi_left, roi_top, roi_width, roi_height, (unsigned long long)hash,
             boxes);
    g_mutex_unlock(&ev_lock);
    evidence_line(line);
}

#ifndef MAINSTREAM_HAVE_HIP
int nvinfer_preproc_hip_available(void)
{
    return 0;
}

int nvinfer_preproc_hip_pointer_device(const void *ptr, int *gpu_id)
{
    (void)gpu_id;
    return ptr ? 0 : -1;
}

int nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *job)
{
    (void)job;
    return -1;
}

uint64_t nvinfer_preproc_hip_tensor_d2h_count(void)
{
    return 0;
}
#endif

static int clampi(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static guint8 clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (guint8)v;
}

static void yuv_to_rgb(int y, int u, int v, guint8 *r, guint8 *g, guint8 *b)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

static void sample_rgb(const GstVideoFrame *f, int x, int y, guint8 *r, guint8 *g, guint8 *b)
{
    int w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
        int ypitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        int uvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
        int Y = yp[y * ypitch + x];
        int uvx = x & ~1;
        int U = uv[(y / 2) * uvpitch + uvx];
        int V = uv[(y / 2) * uvpitch + uvx + 1];
        yuv_to_rgb(Y, U, V, r, g, b);
        return;
    }
    if (fmt == GST_VIDEO_FORMAT_RGBA || fmt == GST_VIDEO_FORMAT_RGBx ||
        fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_BGRx) {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        int pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
        guint8 *px = p + y * pitch + x * 4;
        if (fmt == GST_VIDEO_FORMAT_BGRA || fmt == GST_VIDEO_FORMAT_BGRx) {
            *b = px[0];
            *g = px[1];
            *r = px[2];
        }
        else {
            *r = px[0];
            *g = px[1];
            *b = px[2];
        }
        return;
    }
    *r = *g = *b = 0;
}

static void sample_rgb_bilinear(const GstVideoFrame *f, float fx, float fy, guint8 *r, guint8 *g,
                                guint8 *b)
{
    int x0 = (int)floorf(fx);
    int y0 = (int)floorf(fy);
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    guint8 r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
    float rf, gf, bf;
    sample_rgb(f, x0, y0, &r00, &g00, &b00);
    sample_rgb(f, x0 + 1, y0, &r10, &g10, &b10);
    sample_rgb(f, x0, y0 + 1, &r01, &g01, &b01);
    sample_rgb(f, x0 + 1, y0 + 1, &r11, &g11, &b11);
    rf = (1.f - tx) * (1.f - ty) * (float)r00 + tx * (1.f - ty) * (float)r10 +
         (1.f - tx) * ty * (float)r01 + tx * ty * (float)r11;
    gf = (1.f - tx) * (1.f - ty) * (float)g00 + tx * (1.f - ty) * (float)g10 +
         (1.f - tx) * ty * (float)g01 + tx * ty * (float)g11;
    bf = (1.f - tx) * (1.f - ty) * (float)b00 + tx * (1.f - ty) * (float)b10 +
         (1.f - tx) * ty * (float)b01 + tx * ty * (float)b11;
    *r = (guint8)rf;
    *g = (guint8)gf;
    *b = (guint8)bf;
}

/* model-color-format=2: DS converts the frame to NVBUF_COLOR_FORMAT_GRAY8
 * (gstnvinfer.cpp) and normalizes that one channel. For NV12 the gray
 * value is the luma plane itself; RGB input is reduced to BT.601 luma. */
static guint8 rgb_luma(guint8 r, guint8 g, guint8 b)
{
    return (guint8)((77 * (int)r + 150 * (int)g + 29 * (int)b + 128) >> 8);
}

static guint8 sample_gray(const GstVideoFrame *f, int x, int y)
{
    guint8 r, g, b;
    if (GST_VIDEO_FRAME_FORMAT(f) == GST_VIDEO_FORMAT_NV12) {
        x = clampi(x, 0, (int)GST_VIDEO_FRAME_WIDTH(f) - 1);
        y = clampi(y, 0, (int)GST_VIDEO_FRAME_HEIGHT(f) - 1);
        const guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
        return yp[y * (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0) + x];
    }
    sample_rgb(f, x, y, &r, &g, &b);
    return rgb_luma(r, g, b);
}

static guint8 sample_gray_bilinear(const GstVideoFrame *f, float fx, float fy)
{
    int x0 = (int)floorf(fx);
    int y0 = (int)floorf(fy);
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    float v = (1.f - tx) * (1.f - ty) * (float)sample_gray(f, x0, y0) +
              tx * (1.f - ty) * (float)sample_gray(f, x0 + 1, y0) +
              (1.f - tx) * ty * (float)sample_gray(f, x0, y0 + 1) +
              tx * ty * (float)sample_gray(f, x0 + 1, y0 + 1);
    return (guint8)v;
}

static float *floats_from_rgba_surface(const NvInferEngine *e, NvBufSurface *s, uint32_t idx, int C,
                                       int H, int W)
{
    if (NvBufSurfaceMap(s, (int)idx, 0, NVBUF_MAP_READ) != 0)
        return NULL;
    uint8_t *p = (uint8_t *)s->surfaceList[idx].mappedAddr.addr[0];
    uint32_t pitch = s->surfaceList[idx].planeParams.pitch[0];
    float *dst = g_malloc(sizeof(float) * (size_t)C * (size_t)H * (size_t)W);
    if (!dst) {
        NvBufSurfaceUnMap(s, (int)idx, 0);
        return NULL;
    }
    float scale = e->cfg.net_scale != 0.f ? e->cfg.net_scale : 1.f;
    float off[3] = {0, 0, 0};
    if (e->cfg.n_offsets > 0)
        off[0] = e->cfg.offsets[0];
    if (e->cfg.n_offsets > 1)
        off[1] = e->cfg.offsets[1];
    if (e->cfg.n_offsets > 2)
        off[2] = e->cfg.offsets[2];
    int bgr = e->cfg.color_format == 1;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            float ch[3];
            if (bgr) {
                ch[0] = (float)px[2];
                ch[1] = (float)px[1];
                ch[2] = (float)px[0];
            }
            else {
                ch[0] = (float)px[0];
                ch[1] = (float)px[1];
                ch[2] = (float)px[2];
            }
            if (C == 1)
                dst[y * W + x] = ((float)rgb_luma(px[0], px[1], px[2]) - off[0]) * scale;
            else if (e->cfg.network_input_order == 1) {
                for (int c = 0; c < C && c < 3; c++)
                    dst[(y * W + x) * C + c] = (ch[c] - off[c]) * scale;
            }
            else {
                for (int c = 0; c < C && c < 3; c++)
                    dst[(c * H + y) * W + x] = (ch[c] - off[c]) * scale;
            }
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, 0);
    return dst;
}

static float *try_roi_gather(const NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y,
                             int roi_w, int roi_h, int C, int H, int W)
{
    if (GST_VIDEO_FRAME_FORMAT(f) != GST_VIDEO_FORMAT_RGBA)
        return NULL;
    int fw = (int)GST_VIDEO_FRAME_WIDTH(f);
    int fh = (int)GST_VIDEO_FRAME_HEIGHT(f);
    NvBufSurface *src = NULL, *dst = NULL;
    NvBufSurfaceCreateParams cp;
    memset(&cp, 0, sizeof(cp));
    cp.width = (uint32_t)fw;
    cp.height = (uint32_t)fh;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&src, 1, &cp) != 0)
        return NULL;
    cp.width = (uint32_t)W;
    cp.height = (uint32_t)H;
    if (NvBufSurfaceCreate(&dst, 1, &cp) != 0) {
        NvBufSurfaceDestroy(src);
        return NULL;
    }
    if (NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_WRITE) != 0) {
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return NULL;
    }
    uint8_t *sp = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint32_t spitch = src->surfaceList[0].planeParams.pitch[0];
    uint8_t *gp = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    gint gpitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    for (int y = 0; y < fh; y++)
        memcpy(sp + y * spitch, gp + y * gpitch, (size_t)fw * 4);
    NvBufSurfaceUnMap(src, 0, 0);
    NvDsRoiBox box;
    memset(&box, 0, sizeof box);
    box.left = (uint32_t)roi_x;
    box.top = (uint32_t)roi_y;
    box.width = (uint32_t)roi_w;
    box.height = (uint32_t)roi_h;
    /* scaling-filter picks the interpolation here as on every other scaling
     * path (1 bilinear, otherwise nearest). */
    if (nvds_roi_gather(src, 0, &box, 1, dst, e->cfg.scaling_filter == 1) != 0) {
        NvBufSurfaceDestroy(src);
        NvBufSurfaceDestroy(dst);
        return NULL;
    }
    __atomic_fetch_add(&g_roi_hip_hits, 1, __ATOMIC_RELAXED);
    float *out = floats_from_rgba_surface(e, dst, 0, C, H, W);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    return out;
}

static int preproc_hip_dst(NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y,
                           int roi_w, int roi_h, int C, int H, int W, int src_device, float *dst,
                           int async)
{
    NvInferPreprocHipJob job;
    memset(&job, 0, sizeof job);
    job.y = GST_VIDEO_FRAME_PLANE_DATA(f, 0);
    job.y_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 0);
    job.uv = GST_VIDEO_FRAME_PLANE_DATA(f, 1);
    job.uv_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(f, 1);
    job.uv_h = (int)GST_VIDEO_FRAME_COMP_HEIGHT(f, 1);
    job.src_w = (int)GST_VIDEO_FRAME_WIDTH(f);
    job.src_h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    job.roi_x = roi_x;
    job.roi_y = roi_y;
    job.roi_w = roi_w;
    job.roi_h = roi_h;
    job.dst = dst;
    job.dst_device = 1;
    job.src_device = src_device;
    job.src_format = GST_VIDEO_FRAME_FORMAT(f) == GST_VIDEO_FORMAT_RGBA ? 1 : 0;
    job.C = C;
    job.H = H;
    job.W = W;
    job.maintain_aspect = e->cfg.maintain_aspect ? 1 : 0;
    job.symmetric_padding = e->cfg.symmetric_padding ? 1 : 0;
    job.scale = e->cfg.net_scale != 0.f ? e->cfg.net_scale : 1.f;
    if (e->cfg.n_offsets > 0)
        job.off[0] = e->cfg.offsets[0];
    if (e->cfg.n_offsets > 1)
        job.off[1] = e->cfg.offsets[1];
    if (e->cfg.n_offsets > 2)
        job.off[2] = e->cfg.offsets[2];
    job.bgr = e->cfg.color_format == 1;
    job.gray = C == 1;
    job.nhwc = e->cfg.network_input_order == 1;
    job.filter = (int)e->cfg.scaling_filter;
#ifdef MAINSTREAM_HAVE_HIP
    if (async)
        return nvinfer_preproc_nv12_hip_async(&job);
#else
    (void)async;
#endif
    return nvinfer_preproc_nv12_hip(&job);
}

static float *try_frame_hip(NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y,
                            int roi_w, int roi_h, int C, int H, int W, int *out_device,
                            int src_device)
{
    float *dst;
    size_t bytes;
    if (out_device)
        *out_device = 0;
    if (!e || !f)
        return NULL;
    GstVideoFormat fmt = GST_VIDEO_FRAME_FORMAT(f);
    if (fmt != GST_VIDEO_FORMAT_NV12 && !(src_device && fmt == GST_VIDEO_FORMAT_RGBA))
        return NULL;
    if (!nvinfer_preproc_hip_available())
        return NULL;
    bytes = sizeof(float) * (size_t)C * (size_t)H * (size_t)W;
#ifdef MAINSTREAM_HAVE_HIP
    if (bytes > e->hip_in_cap) {
        if (e->hip_in_cap > 0 && !e->cfg.auto_inc_mem)
            return NULL;
        if (!gpu_bytes_allowed(&e->cfg, bytes))
            return NULL;
        if (e->hip_in)
            (void)hipFree(e->hip_in);
        e->hip_in = NULL;
        e->hip_in_cap = 0;
        if (hipMalloc(&e->hip_in, bytes) != hipSuccess)
            return NULL;
        e->hip_in_cap = bytes;
    }
    dst = (float *)e->hip_in;
#else
    (void)bytes;
    return NULL;
#endif
    if (preproc_hip_dst(e, f, roi_x, roi_y, roi_w, roi_h, C, H, W, src_device, dst, 0) != 0)
        return NULL;
    __atomic_fetch_add(&g_preproc_hip_hits, 1, __ATOMIC_RELAXED);
    if (out_device)
        *out_device = 1;
    return dst;
}

static GstVideoFormat nv_color_to_gst(NvBufSurfaceColorFormat fmt)
{
    switch (fmt) {
        case NVBUF_COLOR_FORMAT_NV12:
            return GST_VIDEO_FORMAT_NV12;
        case NVBUF_COLOR_FORMAT_YUV420:
            return GST_VIDEO_FORMAT_I420;
        case NVBUF_COLOR_FORMAT_RGBA:
            return GST_VIDEO_FORMAT_RGBA;
        default:
            return GST_VIDEO_FORMAT_UNKNOWN;
    }
}

/* A layout view of device pointers, never a mapped host GstVideoFrame. */
static int fill_device_frame_view(GstVideoFrame *vf, NvBufSurface *s, guint idx)
{
    NvBufSurfaceParams *sp;
    GstVideoFormat fmt;
    guint i;
    if (!vf || !s || !s->surfaceList || idx >= s->batchSize)
        return 0;
    sp = &s->surfaceList[idx];
    fmt = nv_color_to_gst(sp->colorFormat);
    if (fmt == GST_VIDEO_FORMAT_UNKNOWN || NvBufSurfaceMapCudaBuffer(s, (int)idx) != 0)
        return 0;
    memset(vf, 0, sizeof(*vf));
    gst_video_info_set_format(&vf->info, fmt, (gint)sp->width, (gint)sp->height);
    for (i = 0; i < sp->planeParams.num_planes && i < GST_VIDEO_MAX_PLANES; i++) {
#ifdef MAINSTREAM_HAVE_VA
        NvBufBatch *b = nvbuf_batch_from_pub(s);
        if (b && idx < b->nitem && b->items[idx].va) {
            if (nv_va_surface_hip_acquire(b->items[idx].va, &vf->data[i], i) != NV_VA_OK)
                goto fail;
        }
        else
#endif
        {
            if (!sp->mappedAddr.cudaPtr)
                goto fail;
            vf->data[i] = (char *)sp->mappedAddr.cudaPtr + sp->planeParams.offset[i];
        }
        vf->info.stride[i] = (gint)sp->planeParams.pitch[i];
        if (!vf->data[i])
            goto fail;
    }

    return 1;
fail:
    NvBufSurfaceUnMapCudaBuffer(s, (int)idx);
    return 0;
}

static float *preproc_roi_frame(NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y,
                                int roi_w, int roi_h, int *out_c, int *out_h, int *out_w,
                                int *out_device, int src_device);

static float *preproc_roi(NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y, int roi_w,
                          int roi_h, int *out_c, int *out_h, int *out_w, int *out_device)
{
    GstVideoFrame surf_vf;
    if (out_device)
        *out_device = 0;
    if (e && e->preproc_surf && e->preproc_surf->memType == NVBUF_MEM_CUDA_DEVICE) {
        if (!fill_device_frame_view(&surf_vf, e->preproc_surf, e->preproc_idx))
            return NULL;
        float *out = preproc_roi_frame(e, &surf_vf, roi_x, roi_y, roi_w, roi_h, out_c, out_h, out_w,
                                       out_device, 1);
        NvBufSurfaceUnMapCudaBuffer(e->preproc_surf, (int)e->preproc_idx);
        return out;
    }
    if (!f)
        return NULL;
    return preproc_roi_frame(e, f, roi_x, roi_y, roi_w, roi_h, out_c, out_h, out_w, out_device, 0);
}

static float *preproc_roi_frame(NvInferEngine *e, const GstVideoFrame *f, int roi_x, int roi_y,
                                int roi_w, int roi_h, int *out_c, int *out_h, int *out_w,
                                int *out_device, int src_device)
{
    int frame_w = (int)GST_VIDEO_FRAME_WIDTH(f);
    int frame_h = (int)GST_VIDEO_FRAME_HEIGHT(f);
    int src_w, src_h;
    int C, H, W;
    if (frame_w < 1)
        frame_w = 1;
    if (frame_h < 1)
        frame_h = 1;
    if (roi_w <= 0 || roi_h <= 0) {
        roi_x = 0;
        roi_y = 0;
        roi_w = frame_w;
        roi_h = frame_h;
    }
    if (roi_x < 0) {
        roi_w += roi_x;
        roi_x = 0;
    }
    if (roi_y < 0) {
        roi_h += roi_y;
        roi_y = 0;
    }
    if (roi_x >= frame_w)
        roi_x = frame_w - 1;
    if (roi_y >= frame_h)
        roi_y = frame_h - 1;
    if (roi_x + roi_w > frame_w)
        roi_w = frame_w - roi_x;
    if (roi_y + roi_h > frame_h)
        roi_h = frame_h - roi_y;
    if (roi_w < 1)
        roi_w = 1;
    if (roi_h < 1)
        roi_h = 1;
    src_w = roi_w;
    src_h = roi_h;
    C = e->cfg.infer_c > 0 ? e->cfg.infer_c : 3;
    H = e->cfg.infer_h > 0 ? e->cfg.infer_h : src_h;
    W = e->cfg.infer_w > 0 ? e->cfg.infer_w : src_w;
    if (C <= 0)
        C = 3;
    if (H <= 0)
        H = 1;
    if (W <= 0)
        W = 1;
    if (e->cfg.color_format == 2)
        C = 1;
    if (out_device)
        *out_device = 0;
    if (e->cfg.scaling_compute_hw != 2) {
        /* The ROI gather only stretches; maintain-aspect-ratio needs the
         * letterboxing paths below. */
        float *hip = src_device || e->cfg.maintain_aspect
                         ? NULL
                         : try_roi_gather(e, f, roi_x, roi_y, roi_w, roi_h, C, H, W);
        if (hip) {
            hip = finish_preproc(e, hip, 0, C, H, W);
            if (!hip)
                return NULL;
            *out_c = C;
            *out_h = H;
            *out_w = W;
            return hip;
        }
        hip = try_frame_hip(e, f, roi_x, roi_y, roi_w, roi_h, C, H, W, out_device, src_device);
        if (hip) {
            hip = finish_preproc(e, hip, 1, C, H, W);
            if (!hip)
                return NULL;
            *out_c = C;
            *out_h = H;
            *out_w = W;
            return hip;
        }
        /* hw=1 is HIP-only: a failed device scale does not fall back to CPU. */
        if (e->cfg.scaling_compute_hw == 1)
            return NULL;
    }
    if (src_device)
        return NULL; /* Never dereference a device plane in the CPU fallback. */
    float *dst = g_malloc(sizeof(float) * (size_t)C * (size_t)H * (size_t)W);
    if (!dst)
        return NULL;
    float scale = e->cfg.net_scale != 0.f ? e->cfg.net_scale : 1.f;
    float off[3] = {0, 0, 0};
    if (e->cfg.n_offsets > 0)
        off[0] = e->cfg.offsets[0];
    if (e->cfg.n_offsets > 1)
        off[1] = e->cfg.offsets[1];
    if (e->cfg.n_offsets > 2)
        off[2] = e->cfg.offsets[2];

    float letter = 1.f, pad_x = 0.f, pad_y = 0.f;
    if (e->cfg.maintain_aspect && src_w > 0 && src_h > 0) {
        letter = fminf((float)W / (float)src_w, (float)H / (float)src_h);
        float nw = (float)src_w * letter;
        float nh = (float)src_h * letter;
        if (e->cfg.symmetric_padding) {
            pad_x = ((float)W - nw) * 0.5f;
            pad_y = ((float)H - nh) * 0.5f;
        }
        else {
            pad_x = 0.f;
            pad_y = 0.f;
        }
    }

    int bgr = e->cfg.color_format == 1;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int sx, sy;
            if (e->cfg.maintain_aspect && letter > 0.f) {
                float fx = ((float)x - pad_x) / letter;
                float fy = ((float)y - pad_y) / letter;
                if (fx < 0 || fy < 0 || fx >= src_w || fy >= src_h) {
                    /* DS pads with black pixels before normalization, so
                     * padding is net-scale-factor * (0 - offset). */
                    if (C == 1)
                        dst[y * W + x] = -off[0] * scale;
                    else if (e->cfg.network_input_order == 1) {
                        for (int c = 0; c < C; c++)
                            dst[(y * W + x) * C + c] = c < 3 ? -off[c] * scale : 0.f;
                    }
                    else {
                        for (int c = 0; c < C; c++)
                            dst[(c * H + y) * W + x] = c < 3 ? -off[c] * scale : 0.f;
                    }
                    continue;
                }
                sx = (int)fx;
                sy = (int)fy;
            }
            else {
                sx = src_w > 0 ? x * src_w / W : 0;
                sy = src_h > 0 ? y * src_h / H : 0;
            }
            guint8 r, g, b;
            if (C == 1) {
                guint8 v;
                if (!e->cfg.maintain_aspect && e->cfg.scaling_filter == 1) {
                    float fx = W > 0 ? ((float)x + 0.5f) * (float)src_w / (float)W - 0.5f : 0.f;
                    float fy = H > 0 ? ((float)y + 0.5f) * (float)src_h / (float)H - 0.5f : 0.f;
                    v = sample_gray_bilinear(f, (float)roi_x + fx, (float)roi_y + fy);
                }
                else
                    v = sample_gray(f, roi_x + sx, roi_y + sy);
                dst[y * W + x] = ((float)v - off[0]) * scale;
                continue;
            }
            if (!e->cfg.maintain_aspect && e->cfg.scaling_filter == 1) {
                float fx = W > 0 ? ((float)x + 0.5f) * (float)src_w / (float)W - 0.5f : 0.f;
                float fy = H > 0 ? ((float)y + 0.5f) * (float)src_h / (float)H - 0.5f : 0.f;
                sample_rgb_bilinear(f, (float)roi_x + fx, (float)roi_y + fy, &r, &g, &b);
            }
            else
                sample_rgb(f, roi_x + sx, roi_y + sy, &r, &g, &b);
            float ch[3];
            if (bgr) {
                ch[0] = (float)b;
                ch[1] = (float)g;
                ch[2] = (float)r;
            }
            else {
                ch[0] = (float)r;
                ch[1] = (float)g;
                ch[2] = (float)b;
            }
            if (e->cfg.network_input_order == 1) {
                /* NHWC */
                for (int c = 0; c < C && c < 3; c++)
                    dst[(y * W + x) * C + c] = (ch[c] - off[c]) * scale;
            }
            else {
                for (int c = 0; c < C && c < 3; c++)
                    dst[(c * H + y) * W + x] = (ch[c] - off[c]) * scale;
            }
        }
    }
    dst = finish_preproc(e, dst, 0, C, H, W);
    if (!dst)
        return NULL;
    *out_c = C;
    *out_h = H;
    *out_w = W;
    return dst;
}

static float *preproc(NvInferEngine *e, const GstVideoFrame *f, int *out_c, int *out_h, int *out_w,
                      int *out_device)
{
    int fw = 0, fh = 0;
    if (f) {
        fw = (int)GST_VIDEO_FRAME_WIDTH(f);
        fh = (int)GST_VIDEO_FRAME_HEIGHT(f);
    }
    else if (e && e->preproc_surf && e->preproc_surf->surfaceList &&
             e->preproc_idx < e->preproc_surf->batchSize) {
        fw = (int)e->preproc_surf->surfaceList[e->preproc_idx].width;
        fh = (int)e->preproc_surf->surfaceList[e->preproc_idx].height;
    }
    return preproc_roi(e, f, 0, 0, fw, fh, out_c, out_h, out_w, out_device);
}

typedef struct Det {
    int cls;
    float conf;
    float left, top, width, height;
    float rot_rad; /* OBB angle, radians (NvDsInferObjectDetectionInfo) */
} Det;

static const void *host_out_raw(const ProviderTensor *tensor, size_t *bytes, void **hold);

/* DS attach_metadata_detector: frame-space box, left/top clamped to 0,
 * OBB angle radians → degrees, detector box kept in detector_bbox_info. */
static NvDsObjectMeta *attach_det(NvInferEngine *e, NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                                  const Det *in)
{
    Det d = *in;
    NvDsObjectMeta *obj;
    if (!isfinite(d.left) || !isfinite(d.top) || !isfinite(d.width) || !isfinite(d.height) ||
        !isfinite(d.conf))
        return NULL;
    const NvInferClassAttrs *roi_attrs =
        d.cls >= 0 && d.cls < NVINFER_CFG_MAX_CLASS_IDS ? &e->cfg.class_attrs[d.cls] : NULL;
    guint top_offset = roi_attrs && (roi_attrs->mask & NVINFER_CLASS_ROI_TOP)
                           ? roi_attrs->roi_top_offset
                           : e->cfg.roi_top_offset;
    guint bottom_offset = roi_attrs && (roi_attrs->mask & NVINFER_CLASS_ROI_BOTTOM)
                              ? roi_attrs->roi_bottom_offset
                              : e->cfg.roi_bottom_offset;
    float frame_w = (float)e->frame_w;
    float frame_h = (float)e->frame_h;
    float scale_x = 1.f, scale_y = 1.f;
    if (e->active_parent || e->bound_tensor) {
        d.left += (float)e->crop_x;
        d.top += (float)e->crop_y;
    }
    if (e->active_parent && frame->source_frame_width > 0 && frame->source_frame_height > 0) {
        scale_x = (float)frame->source_frame_width / frame_w;
        scale_y = (float)frame->source_frame_height / frame_h;
        d.left *= scale_x;
        d.top *= scale_y;
        d.width *= scale_x;
        d.height *= scale_y;
        frame_w = (float)frame->source_frame_width;
        frame_h = (float)frame->source_frame_height;
    }
    float roi_top = (float)top_offset;
    float roi_bottom = frame_h - (float)bottom_offset;
    if (frame_h > 0 && roi_top >= roi_bottom)
        return NULL;
    if (frame_h > 0 && !e->cfg.crop_objects_to_roi_boundary &&
        ((top_offset > 0 && d.top < roi_top) || d.top + d.height > roi_bottom))
        return NULL;
    if (frame_h > 0 && (d.top + d.height <= roi_top || d.top >= roi_bottom))
        return NULL;
    if (e->bound_tensor && e->cfg.clip_object_outside_roi) {
        /* DS attach_metadata_detector: with input-tensor-from-meta, clip to
         * the nvdspreprocess ROI the tensor was made from. */
        float roi_l = (float)e->crop_x * scale_x, roi_t = (float)e->crop_y * scale_y;
        float right = fminf(d.left + d.width, roi_l + (float)e->crop_w * scale_x);
        float bottom = fminf(d.top + d.height, roi_t + (float)e->crop_h * scale_y);
        d.left = fmaxf(d.left, roi_l);
        d.top = fmaxf(d.top, roi_t);
        d.width = fmaxf(right - d.left, 0.f);
        d.height = fmaxf(bottom - d.top, 0.f);
    }
    /* A secondary detector's boxes are only offset by the parent's position;
     * DS does not clip them to the parent rectangle. */
    if (e->cfg.crop_objects_to_roi_boundary && frame_w > 0 && frame_h > 0) {
        float right = fminf(d.left + d.width, frame_w);
        float bottom = fminf(d.top + d.height, roi_bottom);
        d.left = fmaxf(d.left, 0.f);
        d.top = fmaxf(d.top, roi_top);
        d.width = right - d.left;
        d.height = bottom - d.top;
    }
    if (!nvinfer_cfg_keep_detection(&e->cfg, d.cls, d.conf, d.width, d.height))
        return NULL;
    if (d.left < 0.f)
        d.left = 0.f;
    if (d.top < 0.f)
        d.top = 0.f;
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = (gint)e->cfg.unique_id;
    obj->class_id = d.cls;
    obj->confidence = d.conf;
    obj->rect_params.left = d.left;
    obj->rect_params.top = d.top;
    obj->rect_params.width = d.width;
    obj->rect_params.height = d.height;
    obj->rect_params.rotation_angle = d.rot_rad * 57.2957795f;
    obj->detector_bbox_info.org_bbox_coords.left = d.left;
    obj->detector_bbox_info.org_bbox_coords.top = d.top;
    obj->detector_bbox_info.org_bbox_coords.width = d.width;
    obj->detector_bbox_info.org_bbox_coords.height = d.height;
    obj->rect_params.border_width = 2;
    const NvInferClassAttrs *attrs =
        d.cls >= 0 && d.cls < NVINFER_CFG_MAX_CLASS_IDS ? &e->cfg.class_attrs[d.cls] : NULL;
    const gfloat *border = attrs && (attrs->mask & NVINFER_CLASS_BORDER) ? attrs->border_rgba
                           : e->cfg.has_border_color                     ? e->cfg.border_rgba
                                                                         : NULL;
    obj->rect_params.border_color.red = border ? border[0] : 0;
    obj->rect_params.border_color.green = border ? border[1] : 1;
    obj->rect_params.border_color.blue = border ? border[2] : 0;
    obj->rect_params.border_color.alpha = border ? border[3] : 1;
    const gfloat *bg = attrs && (attrs->mask & NVINFER_CLASS_BG) ? attrs->bg_rgba
                       : e->cfg.has_bg_color                     ? e->cfg.bg_rgba
                                                                 : NULL;
    if (bg) {
        obj->rect_params.has_bg_color = 1;
        obj->rect_params.bg_color.red = bg[0];
        obj->rect_params.bg_color.green = bg[1];
        obj->rect_params.bg_color.blue = bg[2];
        obj->rect_params.bg_color.alpha = bg[3];
    }
    if ((guint)d.cls < e->cfg.n_labels && e->cfg.labels[d.cls]) {
        g_strlcpy(obj->obj_label, e->cfg.labels[d.cls], MAX_LABEL_SIZE);
        obj->text_params.display_text = g_strdup(e->cfg.labels[d.cls]);
    }
    else {
        gchar buf[32];
        g_snprintf(buf, sizeof buf, "%d", d.cls);
        g_strlcpy(obj->obj_label, buf, MAX_LABEL_SIZE);
        obj->text_params.display_text = g_strdup(buf);
    }
    obj->text_params.x_offset = (guint)d.left;
    obj->text_params.y_offset = (guint)(d.top > 12 ? d.top - 12 : 0);
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 10;
    obj->text_params.font_params.font_color.red = 1;
    obj->text_params.font_params.font_color.green = 1;
    obj->text_params.font_params.font_color.blue = 1;
    obj->text_params.font_params.font_color.alpha = 1;
    nvds_add_obj_meta_to_frame(frame, obj, e->active_parent);
    if (g_atomic_int_get(&ev_arm) && frame) {
        g_mutex_lock(&ev_lock);
        if (ev_arm && ev_boxes) {
            if (ev_boxes->len)
                g_string_append_c(ev_boxes, ',');
            g_string_append_printf(ev_boxes,
                                   "{\"source_id\":%u,\"class_id\":%d,\"confidence\":%.4f,"
                                   "\"left\":%.2f,\"top\":%.2f,\"width\":%.2f,\"height\":%.2f}",
                                   frame->source_id, d.cls, d.conf, d.left, d.top, d.width,
                                   d.height);
        }
        g_mutex_unlock(&ev_lock);
    }
    return obj;
}

static void net_to_frame(const NvInferEngine *e, int frame_w, int frame_h, float *sx, float *sy,
                         float *ox, float *oy);

static void parse_yolo(NvInferEngine *e, const float *out, const int64_t *osh, int32_t nd,
                       int frame_w, int frame_h, NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    int64_t d0 = nd > 0 ? osh[0] : 1;
    int64_t d1 = nd > 1 ? osh[1] : 1;
    int64_t d2 = nd > 2 ? osh[2] : 1;
    (void)d0;
    int nc = e->cfg.num_classes > 0 ? (int)e->cfg.num_classes : 80;
    int layout_cn = 0; /* [B,C,N] */
    int C, N;
    if (d1 == 4 + nc || d1 == 5 + nc) {
        layout_cn = 1;
        C = (int)d1;
        N = (int)d2;
    }
    else if (d2 == 4 + nc || d2 == 5 + nc) {
        C = (int)d2;
        N = (int)d1;
    }
    else if (d1 > 4 && d2 > 4 && d1 < d2) {
        layout_cn = 1;
        C = (int)d1;
        N = (int)d2;
        nc = C - 4;
        if (nc < 1)
            return;
    }
    else if (d2 > 4) {
        C = (int)d2;
        N = (int)d1;
        nc = C - 4;
        if (nc < 1)
            return;
    }
    else {
        return;
    }
    int has_obj = (C == 5 + nc);
    int box0 = 0;
    Det *dets = g_new0(Det, (guint)N);
    int ndet = 0;
    for (int i = 0; i < N; i++) {
        float cx, cy, bw, bh, obj = 1.f;
        if (layout_cn) {
            cx = out[(box0 + 0) * N + i];
            cy = out[(box0 + 1) * N + i];
            bw = out[(box0 + 2) * N + i];
            bh = out[(box0 + 3) * N + i];
            if (has_obj)
                obj = out[(box0 + 4) * N + i];
        }
        else {
            const float *row = out + i * C;
            cx = row[0];
            cy = row[1];
            bw = row[2];
            bh = row[3];
            if (has_obj)
                obj = row[4];
        }
        int best = 0;
        float bests = 0.f;
        int score0 = has_obj ? 5 : 4;
        for (int c = 0; c < nc; c++) {
            float s;
            if (layout_cn)
                s = out[(score0 + c) * N + i];
            else
                s = out[i * C + score0 + c];
            if (s > bests) {
                bests = s;
                best = c;
            }
        }
        float conf = bests * obj;
        if (conf < nvinfer_cfg_precluster_for_class(&e->cfg, best))
            continue;
        float left = cx - bw * 0.5f;
        float top = cy - bh * 0.5f;
        /* pixel space of infer dims → frame */
        float sx, sy, ox, oy;
        net_to_frame(e, frame_w, frame_h, &sx, &sy, &ox, &oy);
        dets[ndet].cls = best;
        dets[ndet].conf = conf;
        dets[ndet].left = (left - ox) / sx;
        dets[ndet].top = (top - oy) / sy;
        dets[ndet].width = bw / sx;
        dets[ndet].height = bh / sy;
        ndet++;
    }
    NvDsInferObjectDetectionInfo *objs = g_new0(NvDsInferObjectDetectionInfo, (guint)ndet);
    for (int i = 0; i < ndet; i++) {
        objs[i].classId = (unsigned int)dets[i].cls;
        objs[i].left = dets[i].left;
        objs[i].top = dets[i].top;
        objs[i].width = dets[i].width;
        objs[i].height = dets[i].height;
        objs[i].detectionConfidence = dets[i].conf;
    }
    int keep_n = nvinfer_cluster_objects(&e->cfg, objs, ndet);
    for (int i = 0; i < keep_n; i++) {
        Det d = {.cls = (int)objs[i].classId,
                 .conf = objs[i].detectionConfidence,
                 .left = objs[i].left,
                 .top = objs[i].top,
                 .width = objs[i].width,
                 .height = objs[i].height};
        attach_det(e, frame, batch, &d);
    }
    g_free(objs);
    g_free(dets);
}

guint nvinfer_resnet_channel_offset(const ProviderTensor *tensor)
{
    return tensor && tensor->shape_len == 4 ? 1 : 0;
}

/* mainstream change: decode the public ResNet coverage/bbox grid pair
 * using the same contract as nvdspostprocess/postprocess_parse.cpp. */
static gboolean parse_resnet_pair(NvInferEngine *e, const ProviderTensor *selected,
                                  int32_t n_selected, int frame_w, int frame_h,
                                  NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    const ProviderTensor *cov_layer = NULL, *box_layer = NULL;
    for (int32_t i = 0; i < n_selected; i++) {
        if (strstr(selected[i].name, "output_cov"))
            cov_layer = &selected[i];
        else if (strstr(selected[i].name, "output_bbox"))
            box_layer = &selected[i];
    }
    if (!cov_layer || !box_layer)
        return FALSE;
    GST_LOG("nvinfer: ResNet ranks cov=%d/%" G_GINT64_FORMAT " box=%d/%" G_GINT64_FORMAT,
            cov_layer->shape_len, cov_layer->shape_len > 0 ? cov_layer->shape[0] : -1,
            box_layer->shape_len, box_layer->shape_len > 0 ? box_layer->shape[0] : -1);
    guint co = nvinfer_resnet_channel_offset(cov_layer);
    guint bo = nvinfer_resnet_channel_offset(box_layer);
    if ((cov_layer->shape_len != 3 && co != 1) || (box_layer->shape_len != 3 && bo != 1))
        return FALSE;
    guint classes = (guint)cov_layer->shape[co];
    guint gh = (guint)cov_layer->shape[co + 1];
    guint gw = (guint)cov_layer->shape[co + 2];
    if (!classes || !gh || !gw || (guint)box_layer->shape[bo] < classes * 4 ||
        (guint)box_layer->shape[bo + 1] != gh || (guint)box_layer->shape[bo + 2] != gw)
        return FALSE;
    GST_LOG("nvinfer: ResNet dims cov=%dx%dx%d box=%dx%dx%d", (int)cov_layer->shape[co],
            (int)cov_layer->shape[co + 1], (int)cov_layer->shape[co + 2], (int)box_layer->shape[bo],
            (int)box_layer->shape[bo + 1], (int)box_layer->shape[bo + 2]);
    size_t cov_count = 0, box_count = 0;
    void *cov_hold = NULL, *box_hold = NULL;
    const float *cov = nvinfer_host_output_floats(cov_layer, &cov_count, &cov_hold);
    const float *box = nvinfer_host_output_floats(box_layer, &box_count, &box_hold);
    size_t grid = (size_t)gh * gw;
    GST_LOG("nvinfer: ResNet buffers cov=%zu box=%zu ptr=%d/%d", cov_count, box_count, cov != NULL,
            box != NULL);
    if (!cov || !box || cov_count < (size_t)classes * grid ||
        box_count < (size_t)classes * 4 * grid) {
        g_free(cov_hold);
        g_free(box_hold);
        return TRUE;
    }
    guint used = e->cfg.num_classes > 0 ? MIN(classes, e->cfg.num_classes) : classes;
    guint stride_x = ((guint)e->cfg.infer_w + gw - 1) / gw;
    guint stride_y = ((guint)e->cfg.infer_h + gh - 1) / gh;
    float sx, sy, ox, oy;
    net_to_frame(e, frame_w, frame_h, &sx, &sy, &ox, &oy);
    if (sx == 0.f)
        sx = 1.f;
    if (sy == 0.f)
        sy = 1.f;
    NvDsInferObjectDetectionInfo *objs = NULL;
    guint count = 0, attached = 0;
    float max_confidence = 0.f;
    for (guint cls = 0; cls < used; cls++) {
        const float *corners = box + (size_t)cls * 4 * grid;
        for (guint y = 0; y < gh; y++) {
            for (guint x = 0; x < gw; x++) {
                size_t index = (size_t)y * gw + x;
                float confidence = cov[(size_t)cls * grid + index];
                if (isfinite(confidence) && confidence > max_confidence)
                    max_confidence = confidence;
                if (!isfinite(confidence) ||
                    confidence < nvinfer_cfg_precluster_for_class(&e->cfg, (gint)cls))
                    continue;
                float center_x = ((float)x * stride_x + .5f) / 35.f;
                float center_y = ((float)y * stride_y + .5f) / 35.f;
                float x1 = (corners[index] - center_x) * -35.f;
                float y1 = (corners[grid + index] - center_y) * -35.f;
                float x2 = (corners[2 * grid + index] + center_x) * 35.f;
                float y2 = (corners[3 * grid + index] + center_y) * 35.f;
                if (!isfinite(x1) || !isfinite(y1) || !isfinite(x2) || !isfinite(y2))
                    continue;
                x1 = CLAMP(x1, 0.f, (float)e->cfg.infer_w - 1.f);
                y1 = CLAMP(y1, 0.f, (float)e->cfg.infer_h - 1.f);
                x2 = CLAMP(x2, 0.f, (float)e->cfg.infer_w - 1.f);
                y2 = CLAMP(y2, 0.f, (float)e->cfg.infer_h - 1.f);
                float left = (x1 - ox) / sx;
                float top = (y1 - oy) / sy;
                float right = (x2 + 1.f - ox) / sx;
                float bottom = (y2 + 1.f - oy) / sy;
                if (right <= left || bottom <= top)
                    continue;
                objs = g_renew(NvDsInferObjectDetectionInfo, objs, count + 1);
                objs[count++] = (NvDsInferObjectDetectionInfo){
                    .classId = cls,
                    .left = left,
                    .top = top,
                    .width = right - left,
                    .height = bottom - top,
                    .detectionConfidence = confidence,
                };
            }
        }
    }
    int kept = nvinfer_cluster_objects(&e->cfg, objs, (int)count);
    for (int i = 0; i < kept; i++) {
        Det d = {.cls = (int)objs[i].classId,
                 .conf = objs[i].detectionConfidence,
                 .left = objs[i].left,
                 .top = objs[i].top,
                 .width = objs[i].width,
                 .height = objs[i].height};
        if (attach_det(e, frame, batch, &d))
            attached++;
    }
    GST_LOG("nvinfer: ResNet pair classes=%u grid=%ux%u max=%f candidates=%u kept=%d attached=%u",
            classes, gw, gh, max_confidence, count, kept, attached);
    g_free(objs);
    g_free(cov_hold);
    g_free(box_hold);
    return TRUE;
}

/* DS preClusteringThreshold, run on the raw parser output: drop objects
 * with classId >= num-detected-classes or below pre-cluster-threshold. */
static int preclustering_threshold(const NvInferCfg *cfg, NvDsInferObjectDetectionInfo *objs, int n)
{
    int keep = 0;
    for (int i = 0; i < n; i++) {
        if (objs[i].classId >= cfg->num_classes)
            continue;
        if (objs[i].detectionConfidence <
            nvinfer_cfg_precluster_for_class(cfg, (gint)objs[i].classId))
            continue;
        if (keep != i)
            objs[keep] = objs[i];
        keep++;
    }
    return keep;
}

/* Inverse of the preprocess geometry (preproc_roi_frame): network-input
 * pixels → frame pixels, DS (x - offset) / scale_ratio. Unknown frame size
 * leaves boxes in network pixels. */
static void net_to_frame(const NvInferEngine *e, int frame_w, int frame_h, float *sx, float *sy,
                         float *ox, float *oy)
{
    if (e->bound_tensor) {
        *sx = e->bound_scale_x;
        *sy = e->bound_scale_y;
        *ox = e->bound_pad_x;
        *oy = e->bound_pad_y;
        return;
    }
    float W = (float)e->cfg.infer_w;
    float H = (float)e->cfg.infer_h;
    *sx = 1.f;
    *sy = 1.f;
    *ox = 0.f;
    *oy = 0.f;
    if (frame_w <= 0 || frame_h <= 0 || W <= 0.f || H <= 0.f)
        return;
    if (e->cfg.maintain_aspect) {
        float letter = fminf(W / (float)frame_w, H / (float)frame_h);
        *sx = letter;
        *sy = letter;
        if (e->cfg.symmetric_padding) {
            *ox = (W - (float)frame_w * letter) * 0.5f;
            *oy = (H - (float)frame_h * letter) * 0.5f;
        }
    }
    else {
        *sx = W / (float)frame_w;
        *sy = H / (float)frame_h;
    }
}

static void attach_custom_boxes(NvInferEngine *e, NvDsInferObjectDetectionInfo *objs, int nobj,
                                int frame_w, int frame_h, NvDsFrameMeta *frame,
                                NvDsBatchMeta *batch)
{
    float sx, sy, ox, oy;
    int keep = preclustering_threshold(&e->cfg, objs, nobj);
    keep = nvinfer_cluster_objects(&e->cfg, objs, keep);
    net_to_frame(e, frame_w, frame_h, &sx, &sy, &ox, &oy);
    for (int i = 0; i < keep; i++) {
        Det d = {.cls = (int)objs[i].classId,
                 .conf = objs[i].detectionConfidence,
                 .left = (objs[i].left - ox) / sx,
                 .top = (objs[i].top - oy) / sy,
                 .width = objs[i].width / sx,
                 .height = objs[i].height / sy,
                 .rot_rad = objs[i].rotation_angle};
        attach_det(e, frame, batch, &d);
    }
}

/* Custom parser output → pre-cluster filter → cluster (network pixels) →
 * frame pixels → attach. When custom-lib is set this replaces built-in YOLO
 * decode (never silent fallback). Missing symbol is GST_ERROR + skip attach. */
static void parse_custom(NvInferEngine *e, const ProviderTensor *outs, int32_t n_out, int frame_w,
                         int frame_h, NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    NvInferHostLayer *layers = NULL;
    void **holds = NULL;
    int n_layers = 0;
    NvDsInferObjectDetectionInfo *objs = NULL;
    int nobj = 0;
    unsigned net_w, net_h, net_c;
    int i;

    if (!e->parse_bbox_func) {
        GST_ERROR("nvinfer: custom-lib-path/parse-bbox-func-name set but parser not loaded; "
                  "skip bbox decode (no built-in fallback)");
        return;
    }
    if (outs && n_out > 0) {
        layers = g_new0(NvInferHostLayer, (guint)n_out);
        holds = g_new0(void *, (guint)n_out);
        for (i = 0; i < n_out; i++) {
            size_t bytes = 0;
            const void *data = host_out_raw(&outs[i], &bytes, &holds[i]);
            if (!data)
                continue;
            layers[n_layers].name = outs[i].name;
            layers[n_layers].data = data;
            layers[n_layers].data_type = outs[i].data_type;
            layers[n_layers].shape = outs[i].shape;
            layers[n_layers].shape_len = outs[i].shape_len;
            n_layers++;
        }
    }
    net_w = e->cfg.infer_w > 0 ? (unsigned)e->cfg.infer_w : (unsigned)(frame_w > 0 ? frame_w : 0);
    net_h = e->cfg.infer_h > 0 ? (unsigned)e->cfg.infer_h : (unsigned)(frame_h > 0 ? frame_h : 0);
    net_c = e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3;
    gboolean parsed = nvinfer_custom_parse_bbox(e->parse_bbox_func, layers, n_layers, &e->cfg,
                                                net_w, net_h, net_c, &objs, &nobj);
    if (!parsed) {
        GST_ERROR("nvinfer: custom bbox parse failed; skip bbox decode (no built-in fallback)");
    }
    else
        attach_custom_boxes(e, objs, nobj, frame_w, frame_h, frame, batch);
    g_free(objs);
    if (holds) {
        for (i = 0; i < n_out; i++)
            g_free(holds[i]);
    }
    g_free(holds);
    g_free(layers);
}

typedef struct {
    guint layer;       /* output layer index: NvDsLabelInfo.label_id */
    guint value;       /* best class in that layer */
    guint num_classes; /* classes in that layer */
    float prob;
} ClassifierAttr;

/* DS ClassifyPostprocessor::parseAttributesFromSoftmaxLayers: every output
 * layer is one attribute. Its value is the class with the highest
 * probability that is greater than classifier-threshold; the running
 * maximum starts at 0, so a probability must also be greater than 0. A
 * layer with no such class adds no attribute. attrs has room for n_out. */
static guint classifier_attributes(const NvInferEngine *e, const ProviderTensor *outs,
                                   int32_t n_out, ClassifierAttr *attrs)
{
    guint found = 0;
    for (int32_t l = 0; l < n_out; l++) {
        void *hold = NULL;
        size_t n = 0;
        const float *p = nvinfer_host_output_floats(&outs[l], &n, &hold);
        float max_prob = 0.f;
        gboolean have = FALSE;
        guint best = 0;
        for (size_t c = 0; p && c < n; c++) {
            if (p[c] > e->cfg.classifier_threshold && p[c] > max_prob) {
                max_prob = p[c];
                best = (guint)c;
                have = TRUE;
            }
        }
        g_free(hold);
        if (have)
            attrs[found++] = (ClassifierAttr){
                .layer = (guint)l, .value = best, .num_classes = (guint)n, .prob = max_prob};
    }
    return found;
}

/* DS labels: line l of the labels file holds layer l's classes
 * (parseLabelsFile splits each line at ';'). A single-layer classifier
 * also accepts one label per line. Without a label the class index is the
 * label, so the object still shows its result. */
static void classifier_label(const NvInferCfg *cfg, guint layer, guint value, guint n_layers,
                             gchar out[MAX_LABEL_SIZE])
{
    const gchar *label = NULL;
    if (layer < cfg->n_label_rows) {
        guint start = cfg->label_rows[layer];
        guint end = layer + 1 < cfg->n_label_rows ? cfg->label_rows[layer + 1] : cfg->n_labels;
        if (value < end - start)
            label = cfg->labels[start + value];
    }
    if (!label && n_layers == 1 && value < cfg->n_labels)
        label = cfg->labels[value];
    if (label)
        g_strlcpy(out, label, MAX_LABEL_SIZE);
    else
        g_snprintf(out, MAX_LABEL_SIZE, "%u", value);
}

/* Returns a classifier meta and its labels, not yet attached, to their
 * pools. */
static void classifier_meta_give_back(NvDsBatchMeta *batch, NvDsClassifierMeta *cm)
{
    nvds_clear_label_info_meta_list(cm, cm->label_info_list);
    cm->num_labels = 0;
    g_list_free(nvds_clear_meta_list(batch, g_list_prepend(NULL, cm), batch->classifier_meta_pool));
}

/* nvdsmeta.h does not promise that a pool acquire succeeds: on an empty
 * pool everything acquired here goes back and NULL is returned. */
static NvDsClassifierMeta *classifier_meta(NvInferEngine *e, NvDsBatchMeta *batch,
                                           const ClassifierAttr *attrs, guint n_attrs,
                                           guint n_layers)
{
    NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(batch);
    if (!cm)
        return NULL;
    cm->unique_component_id = (gint)e->cfg.unique_id;
    if (e->cfg.classifier_type[0])
        cm->classifier_type = g_intern_string(e->cfg.classifier_type);
    for (guint i = 0; i < n_attrs; i++) {
        NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(batch);
        if (!li) {
            classifier_meta_give_back(batch, cm);
            return NULL;
        }
        li->num_classes = attrs[i].num_classes;
        li->label_id = attrs[i].layer;
        li->result_class_id = attrs[i].value;
        li->result_prob = attrs[i].prob;
        li->pResult_label = NULL;
        classifier_label(&e->cfg, attrs[i].layer, attrs[i].value, n_layers, li->result_label);
        nvds_add_label_info_meta_to_classifier(cm, li);
    }
    return cm;
}

/* Labels the object with the classifier meta. The labels, space separated,
 * become the object's text (patches/classifier-display-text.md). */
static void classifier_meta_to_obj(NvDsObjectMeta *obj, NvDsClassifierMeta *cm)
{
    GString *text = g_string_new(NULL);
    nvds_add_classifier_meta_to_object(obj, cm);
    for (GList *l = cm->label_info_list; l; l = l->next) {
        const NvDsLabelInfo *li = l->data;
        if (text->len)
            g_string_append_c(text, ' ');
        g_string_append(text, li->result_label);
    }
    if (cm->label_info_list)
        g_strlcpy(obj->obj_label, ((NvDsLabelInfo *)cm->label_info_list->data)->result_label,
                  MAX_LABEL_SIZE);
    g_free(obj->text_params.display_text);
    obj->text_params.display_text = g_string_free(text, FALSE);
}

/* Secondary classifier on one object. */
static void attach_classifier_to_obj(NvInferEngine *e, NvDsObjectMeta *obj, NvDsBatchMeta *batch,
                                     const ProviderTensor *outs, int32_t n_out)
{
    ClassifierAttr *attrs = g_new0(ClassifierAttr, (guint)n_out);
    guint n = classifier_attributes(e, outs, n_out, attrs);
    NvDsClassifierMeta *cm = n ? classifier_meta(e, batch, attrs, n, (guint)n_out) : NULL;
    if (cm)
        classifier_meta_to_obj(obj, cm);
    g_free(attrs);
}

/* Primary classifier. DS attach_metadata_classifier: with no attribute
 * nothing is attached. On a full frame a new object covering the frame
 * carries the result; it is not a detection, so its class_id is -1 and no
 * detection filter applies. With an nvdspreprocess ROI the result goes to
 * the ROI meta and no object is made. */
static void parse_classifier(NvInferEngine *e, const ProviderTensor *outs, int32_t n_out,
                             NvDsFrameMeta *frame, NvDsBatchMeta *batch, int frame_w, int frame_h)
{
    ClassifierAttr *attrs = g_new0(ClassifierAttr, (guint)n_out);
    guint n = classifier_attributes(e, outs, n_out, attrs);
    NvDsClassifierMeta *cm = n ? classifier_meta(e, batch, attrs, n, (guint)n_out) : NULL;
    g_free(attrs);
    if (!cm)
        return;
    if (e->classifier_roi) {
        nvds_add_classifier_meta_to_roi(e->classifier_roi, cm);
        return;
    }
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj) {
        classifier_meta_give_back(batch, cm);
        return;
    }
    obj->unique_component_id = (gint)e->cfg.unique_id;
    obj->object_id = UNTRACKED_OBJECT_ID;
    obj->class_id = -1;
    obj->rect_params.left = 0;
    obj->rect_params.top = 0;
    obj->rect_params.width = (float)frame_w;
    obj->rect_params.height = (float)frame_h;
    obj->rect_params.has_bg_color = 0;
    obj->rect_params.bg_color = (NvOSD_ColorParams){1, 1, 0, 0.4};
    obj->rect_params.border_width = 6;
    obj->rect_params.border_color = (NvOSD_ColorParams){1, 0, 0, 1};
    obj->text_params.x_offset = 0;
    obj->text_params.y_offset = 0;
    obj->text_params.set_bg_clr = 1;
    obj->text_params.text_bg_clr = (NvOSD_ColorParams){0, 0, 0, 1};
    obj->text_params.font_params.font_name = (char *)"Serif";
    obj->text_params.font_params.font_size = 11;
    obj->text_params.font_params.font_color = (NvOSD_ColorParams){1, 1, 1, 1};
    classifier_meta_to_obj(obj, cm);
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
}

static float nvinfer_half_to_float(uint16_t bits)
{
    float sign = bits & 0x8000u ? -1.f : 1.f;
    guint exponent = (bits >> 10) & 31u;
    guint mantissa = bits & 1023u;
    if (exponent == 0)
        return sign * ldexpf((float)mantissa, -24);
    if (exponent == 31)
        return mantissa ? NAN : sign * INFINITY;
    return sign * ldexpf(1.f + (float)mantissa / 1024.f, (int)exponent - 15);
}

const float *nvinfer_host_output_floats(const ProviderTensor *tensor, size_t *nelem, void **hold)
{
    size_t bytes = 0;
    void *raw_hold = NULL;
    const void *raw;
    float *converted;
    *hold = NULL;
    *nelem = 0;
    if (!tensor)
        return NULL;
    raw = host_out_raw(tensor, &bytes, &raw_hold);
    if (!raw)
        return NULL;
    size_t item_size = tensor_data_type_size(tensor->data_type);
    if (!item_size || bytes % item_size) {
        g_free(raw_hold);
        return NULL;
    }
    *nelem = bytes / item_size;
    if (tensor->data_type == NV_PROV_FLOAT) {
        *hold = raw_hold;
        return raw;
    }
    converted = g_new(float, *nelem);
    if (!converted) {
        g_free(raw_hold);
        return NULL;
    }
    for (size_t i = 0; i < *nelem; i++) {
        const uint8_t *item = (const uint8_t *)raw + i * item_size;
        switch (tensor->data_type) {
            case NV_PROV_HALF: {
                uint16_t value;
                memcpy(&value, item, sizeof value);
                converted[i] = nvinfer_half_to_float(value);
                break;
            }
            case NV_PROV_DATA_INT8:
                converted[i] = (float)*(const int8_t *)item;
                break;
            case NV_PROV_UINT8:
                converted[i] = (float)*item;
                break;
            case NV_PROV_INT32: {
                int32_t value;
                memcpy(&value, item, sizeof value);
                converted[i] = (float)value;
                break;
            }
            case NV_PROV_INT64: {
                int64_t value;
                memcpy(&value, item, sizeof value);
                converted[i] = (float)value;
                break;
            }
            default:
                g_free(converted);
                g_free(raw_hold);
                return NULL;
        }
    }
    g_free(raw_hold);
    *hold = converted;
    return converted;
}

static const void *host_out_raw(const ProviderTensor *tensor, size_t *bytes, void **hold)
{
    *hold = NULL;
    *bytes = output_bytes(tensor);
    if (!*bytes)
        return NULL;
    if (!tensor->device)
        return tensor->ptr;
#ifdef MAINSTREAM_HAVE_HIP
    *hold = g_malloc(*bytes);
    if (!*hold)
        return NULL;
    if (hipMemcpy(*hold, tensor->ptr, *bytes, hipMemcpyDeviceToHost) != hipSuccess) {
        g_free(*hold);
        *hold = NULL;
        return NULL;
    }
    return *hold;
#else
    return NULL;
#endif
}

static void release_inbuf(float *inbuf, int in_device)
{
    if (!inbuf || in_device)
        return;
    g_free(inbuf);
}

static void parse_custom_classifier(NvInferEngine *e, const ProviderTensor *outs, int32_t n_out,
                                    NvDsFrameMeta *frame, NvDsBatchMeta *batch,
                                    NvDsObjectMeta *target, int frame_w, int frame_h)
{
    if (!e->parse_classifier_func) {
        GST_ERROR("nvinfer: custom classifier parser not loaded; skip classifier output");
        return;
    }
    NvInferHostLayer *layers = n_out > 0 ? g_new0(NvInferHostLayer, (guint)n_out) : NULL;
    void **holds = n_out > 0 ? g_new0(void *, (guint)n_out) : NULL;
    int n_layers = 0;
    for (int32_t i = 0; i < n_out; i++) {
        size_t bytes = 0;
        const void *data = host_out_raw(&outs[i], &bytes, &holds[i]);
        if (!data)
            continue;
        layers[n_layers].name = outs[i].name;
        layers[n_layers].data = data;
        layers[n_layers].data_type = outs[i].data_type;
        layers[n_layers].shape = outs[i].shape;
        layers[n_layers].shape_len = outs[i].shape_len;
        n_layers++;
    }
    NvInferClassifierAttr *attrs = NULL;
    int n_attrs = 0;
    if (nvinfer_custom_parse_classifier(e->parse_classifier_func, layers, n_layers, &e->cfg,
                                        (unsigned)e->cfg.infer_w, (unsigned)e->cfg.infer_h,
                                        (unsigned)e->cfg.infer_c, &attrs, &n_attrs)) {
        if (target && n_attrs > 0) {
            NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(batch);
            if (cm) {
                cm->unique_component_id = (gint)e->cfg.unique_id;
                if (e->cfg.classifier_type[0])
                    cm->classifier_type = g_intern_string(e->cfg.classifier_type);
                for (int i = 0; i < n_attrs; i++) {
                    NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(batch);
                    if (!li)
                        continue;
                    li->label_id = attrs[i].index;
                    li->result_class_id = attrs[i].value;
                    li->result_prob = attrs[i].confidence;
                    li->num_classes = e->cfg.num_classes;
                    g_strlcpy(li->result_label, attrs[i].label, MAX_LABEL_SIZE);
                    nvds_add_label_info_meta_to_classifier(cm, li);
                }
                nvds_add_classifier_meta_to_object(target, cm);
                if (attrs[0].label[0]) {
                    g_strlcpy(target->obj_label, attrs[0].label, MAX_LABEL_SIZE);
                    g_free(target->text_params.display_text);
                    target->text_params.display_text = g_strdup(attrs[0].label);
                }
            }
        }
        else if (frame) {
            for (int i = 0; i < n_attrs; i++) {
                Det d = {.cls = (int)attrs[i].value,
                         .conf = attrs[i].confidence,
                         .width = (float)frame_w,
                         .height = (float)frame_h};
                NvDsObjectMeta *obj = attach_det(e, frame, batch, &d);
                if (obj && attrs[i].label[0]) {
                    g_strlcpy(obj->obj_label, attrs[i].label, MAX_LABEL_SIZE);
                    g_free(obj->text_params.display_text);
                    obj->text_params.display_text = g_strdup(attrs[i].label);
                }
            }
        }
    }
    else
        GST_ERROR("nvinfer: custom classifier parser failed; skip classifier output");
    g_free(attrs);
    for (int32_t i = 0; i < n_out; i++)
        g_free(holds[i]);
    g_free(holds);
    g_free(layers);
}

static gboolean provider_run_failed(NvInferEngine *e)
{
    const char *why = e && e->ctx ? provider_error_string(e->ctx) : "no provider";
    nvinfer_engine_set_fail_reason(e, why && why[0] ? why : "provider_run failed");
    GST_ERROR("nvinfer: provider_run failed: %s", why ? why : "");
    return FALSE;
}

static ProviderStatus provider_run_counted(ProviderCtx *ctx, ProviderProgram *prog,
                                           const ProviderTensor *inputs, int32_t n_inputs,
                                           ProviderTensor **outputs, int32_t *n_outputs)
{
    __atomic_fetch_add(&g_provider_calls, 1, __ATOMIC_RELAXED);
    int batch = inputs && n_inputs > 0 && inputs[0].shape && inputs[0].shape_len > 0
                    ? (int)inputs[0].shape[0]
                    : 0;
    __atomic_store_n(&g_last_provider_batch, batch, __ATOMIC_RELAXED);
    return provider_run(ctx, prog, inputs, n_inputs, outputs, n_outputs);
}

/* mainstream change: bind image_shape with the image and do not cache
 * n_in. The 1-input path would leave image_shape uninitialized, and the A/B
 * path names the second input "B". */
static gboolean run_image_shape(NvInferEngine *e, ProviderTensor *ins, int in_device,
                                const char **names, ProviderTensor **outs, int32_t *n_out)
{
    float host[2];
#ifdef MAINSTREAM_HAVE_HIP
    float *dev = NULL;
#endif
    int64_t shape_sh[2];
    int i;
    static const char *first = "input_1";
    if (!nvinfer_plugin_copy_image_shape(e->plugin, host))
        return FALSE;
    shape_sh[0] = 1;
    shape_sh[1] = 2;
    ins[1].name = "image_shape";
    ins[1].ptr = host;
    ins[1].shape = shape_sh;
    ins[1].shape_len = 2;
    ins[1].strides = NULL;
    ins[1].device = 0;
    if (in_device) {
#ifdef MAINSTREAM_HAVE_HIP
        if (hipMalloc((void **)&dev, sizeof host) != hipSuccess || !dev ||
            hipMemcpy(dev, host, sizeof host, hipMemcpyHostToDevice) != hipSuccess) {
            if (dev)
                (void)hipFree(dev);
            nvinfer_engine_set_fail_reason(e, "image_shape device copy failed");
            return FALSE;
        }
        ins[1].ptr = dev;
        ins[1].device = 1;
#else
        nvinfer_engine_set_fail_reason(e, "image_shape device copy needs HIP");
        return FALSE;
#endif
    }
    ins[0].name = e->in_name[0] ? e->in_name : first;
    if (provider_run_counted(e->ctx, e->prog, ins, 2, outs, n_out) == NV_PROV_OK) {
        if (!e->in_name[0])
            g_strlcpy(e->in_name, first, sizeof e->in_name);
        goto ok;
    }
    for (i = 0; names[i]; i++) {
        if (strcmp(names[i], ins[0].name) == 0)
            continue;
        ins[0].name = names[i];
        if (provider_run_counted(e->ctx, e->prog, ins, 2, outs, n_out) == NV_PROV_OK) {
            g_strlcpy(e->in_name, names[i], sizeof e->in_name);
            goto ok;
        }
    }
#ifdef MAINSTREAM_HAVE_HIP
    if (dev)
        (void)hipFree(dev);
#endif
    return FALSE;
ok:
#ifdef MAINSTREAM_HAVE_HIP
    if (dev)
        (void)hipFree(dev);
#endif
    return TRUE;
}

static gboolean run_preprocessed_n(NvInferEngine *e, float *inbuf, int in_device, int C, int H,
                                   int W, int batch, ProviderTensor **outs, int32_t *n_out)
{
    ProviderTensor ins[2];
    int64_t sh[8];
    const int S = e->bound_seq;
    static const char *names4[] = {"images",  "data",      "input", "input.1",
                                   "input_1", "input_1:0", "A",     NULL};
    static const char *names5[] = {"input_rgb", "images",    "data", "input", "input.1",
                                   "input_1",   "input_1:0", "A",    NULL};
    const char **names = S > 0 ? names5 : names4;
    size_t elems;

    memset(sh, 0, sizeof sh);
    if (S > 0) {
        sh[0] = batch;
        sh[1] = C;
        sh[2] = S;
        sh[3] = H;
        sh[4] = W;
        elems = (size_t)batch * (size_t)C * (size_t)S * (size_t)H * (size_t)W;
    }
    else if (e->cfg.network_input_order == 1) {
        sh[0] = batch;
        sh[1] = H;
        sh[2] = W;
        sh[3] = C;
        elems = (size_t)batch * (size_t)C * (size_t)H * (size_t)W;
    }
    else {
        sh[0] = batch;
        sh[1] = C;
        sh[2] = H;
        sh[3] = W;
        elems = (size_t)batch * (size_t)C * (size_t)H * (size_t)W;
    }
    memset(ins, 0, sizeof ins);
    ins[0].ptr = inbuf;
    ins[0].shape = sh;
    ins[0].shape_len = S > 0 ? 5 : 4;
    ins[0].device = in_device ? 1 : 0;
    ins[1] = ins[0];
    __atomic_store_n(&g_last_input_device, ins[0].device, __ATOMIC_RELAXED);
    *outs = NULL;
    *n_out = 0;
    if ((e->cfg.dump_input_tensor || e->cfg.overwrite_input_tensor) &&
        !input_tensor_io(e, inbuf, in_device, elems * sizeof(float))) {
        GST_ERROR("nvinfer: input tensor dump/overwrite failed");
        return FALSE;
    }

    {
        float probe[2];
        if (nvinfer_plugin_copy_image_shape(e->plugin, probe)) {
            if (!run_image_shape(e, ins, in_device, names, outs, n_out))
                return provider_run_failed(e);
            goto write_raw_input;
        }
    }

    if (e->n_in == 2) {
        ins[0].name = e->in_name[0] ? e->in_name : "A";
        ins[1].name = "B";
        if (provider_run_counted(e->ctx, e->prog, ins, 2, outs, n_out) == NV_PROV_OK)
            goto write_raw_input;
        return provider_run_failed(e);
    }
    if (e->n_in == 1 && e->in_name[0]) {
        ins[0].name = e->in_name;
        if (provider_run_counted(e->ctx, e->prog, ins, 1, outs, n_out) == NV_PROV_OK)
            goto write_raw_input;
        return provider_run_failed(e);
    }
    for (int i = 0; names[i]; i++) {
        ins[0].name = names[i];
        if (provider_run_counted(e->ctx, e->prog, ins, 1, outs, n_out) == NV_PROV_OK) {
            g_strlcpy(e->in_name, names[i], sizeof e->in_name);
            e->n_in = 1;
            goto write_raw_input;
        }
    }
    ins[0].name = "A";
    ins[1].name = "B";
    if (provider_run_counted(e->ctx, e->prog, ins, 2, outs, n_out) == NV_PROV_OK) {
        g_strlcpy(e->in_name, "A", sizeof e->in_name);
        e->n_in = 2;
        goto write_raw_input;
    }
    return provider_run_failed(e);

write_raw_input:
    if (e->cfg.input_tensor_meta)
        __atomic_fetch_add(&g_preprocess_provider_runs, 1, __ATOMIC_RELAXED);
    if (e->cfg.raw_output_file_write && !raw_output_layer(e, &ins[0], elems * sizeof(float))) {
        if (*outs)
            provider_outputs_release(e->ctx, *outs);
        *outs = NULL;
        *n_out = 0;
        GST_ERROR("nvinfer: raw input tensor file write failed");
        return FALSE;
    }
    return TRUE;
}

static gboolean run_preprocessed(NvInferEngine *e, float *inbuf, int in_device, int C, int H, int W,
                                 ProviderTensor **outs, int32_t *n_out)
{
    return run_preprocessed_n(e, inbuf, in_device, C, H, W, 1, outs, n_out);
}

static int try_ort_migraphx(const char *onnx)
{
    /* Fallback only: dlopen ORT, require MIGraphX EP symbol. No link. */
    void *h = dlopen("libonnxruntime.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!h)
        h = dlopen("libonnxruntime.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h)
        return 0;
    void *sym = dlsym(h, "OrtSessionOptionsAppendExecutionProvider_MIGraphX");
    if (!sym)
        sym = dlsym(h, "OrtSessionOptionsAppendExecutionProvider_MIGraphXV2");
    dlclose(h);
    (void)onnx;
    return sym != NULL;
}

/* mainstream change: model-engine-file is absent until MIGraphX accepts
 * the ONNX. The written bytes are that ONNX, so the digest is fixed by the
 * model pin and not by a later GPU log. */
static int nvinfer_write_engine_file(const NvInferEngine *e)
{
    gchar *data = NULL;
    gsize n = 0;
    gboolean ok;
    if (!e || !e->cfg.engine_file[0])
        return 1;
    if (!e->cfg.onnx_file[0] || !g_file_get_contents(e->cfg.onnx_file, &data, &n, NULL))
        return 0;
    ok = g_file_set_contents(e->cfg.engine_file, data, (gssize)n, NULL);
    g_free(data);
    return ok ? 1 : 0;
}

static NvInferEngine *engine_finish_open(NvInferEngine *e, int C, int H, int W)
{
    if (e->cfg.tensor_meta_pool_size > 0)
        e->tensor_pool = nvinfer_tensor_pool_new(e->cfg.tensor_meta_pool_size, e->cfg.auto_inc_mem);
    if (e->ctx && e->prog) {
        const char *tgt = provider_compile_target();
        if (tgt && tgt[0])
            g_strlcpy(e->migraphx_target, tgt, sizeof e->migraphx_target);
    }
    if (e->cfg.warmup_engine) {
        size_t n = (size_t)C * (size_t)H * (size_t)W;
        float *zeros;
        ProviderTensor *wouts = NULL;
        int32_t wn = 0;
        gboolean ok;
        if (!e->ctx || !e->prog) {
            GST_ERROR("nvinfer: warmup-engine requested but no compiled program");
            nvinfer_engine_close(e);
            return NULL;
        }
        zeros = g_new0(float, n);
        ok = zeros && run_preprocessed(e, zeros, 0, C, H, W, &wouts, &wn);
        if (wouts && e->ctx)
            provider_outputs_release(e->ctx, wouts);
        g_free(zeros);
        if (!ok) {
            GST_ERROR("nvinfer: warmup-engine requested but inference did not run");
            nvinfer_engine_close(e);
            return NULL;
        }
        e->warmup_done = 1;
    }
    return e;
}

static int pb_varint(const guint8 *p, size_t n, size_t *i, uint64_t *out)
{
    uint64_t v = 0;
    int shift = 0;
    while (*i < n && shift <= 63) {
        guint8 b = p[(*i)++];
        v |= (uint64_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) {
            *out = v;
            return 1;
        }
        shift += 7;
    }
    return 0;
}

static int pb_take(const guint8 *p, size_t n, size_t *i, uint32_t *field, int *wire,
                   const guint8 **payload, size_t *plen, uint64_t *varint)
{
    uint64_t key = 0, len = 0;
    if (!pb_varint(p, n, i, &key))
        return 0;
    *field = (uint32_t)(key >> 3);
    *wire = (int)(key & 7);
    *payload = NULL;
    *plen = 0;
    *varint = 0;
    if (*wire == 0)
        return pb_varint(p, n, i, varint);
    if (*wire == 1) {
        if (*i + 8 > n)
            return 0;
        *i += 8;
        return 1;
    }
    if (*wire == 5) {
        if (*i + 4 > n)
            return 0;
        *i += 4;
        return 1;
    }
    if (*wire != 2 || !pb_varint(p, n, i, &len) || len > n - *i)
        return 0;
    *payload = p + *i;
    *plen = (size_t)len;
    *i += (size_t)len;
    return 1;
}

static int pb_message(const guint8 *p, size_t n, uint32_t want, int index, const guint8 **out,
                      size_t *out_n)
{
    size_t i = 0;
    int seen = 0;
    while (i < n) {
        uint32_t field = 0;
        int wire = 0;
        const guint8 *payload = NULL;
        size_t plen = 0;
        uint64_t varint = 0;
        if (!pb_take(p, n, &i, &field, &wire, &payload, &plen, &varint))
            return 0;
        if (field == want && wire == 2) {
            if (seen == index) {
                *out = payload;
                *out_n = plen;
                return 1;
            }
            seen++;
        }
    }
    return 0;
}

/* Symbolic ONNX dims stay 0. Static dim_value is field 1 of TensorShapeProto.Dimension. */
static int onnx_dim_value(const guint8 *p, size_t n, int64_t *value)
{
    size_t i = 0;
    *value = 0;
    while (i < n) {
        uint32_t field = 0;
        int wire = 0;
        const guint8 *payload = NULL;
        size_t plen = 0;
        uint64_t varint = 0;
        if (!pb_take(p, n, &i, &field, &wire, &payload, &plen, &varint))
            return 0;
        if (field == 1 && wire == 0)
            *value = (int64_t)varint;
    }
    return 1;
}

static int onnx_first_input_dims(const char *path, int64_t *dims, int *rank)
{
    gchar *text = NULL;
    gsize n = 0;
    const guint8 *graph = NULL, *input = NULL, *type = NULL, *tensor = NULL, *shape = NULL;
    size_t graph_n = 0, input_n = 0, type_n = 0, tensor_n = 0, shape_n = 0, i = 0;
    int nd = 0;
    *rank = 0;
    if (!path || !g_file_get_contents(path, &text, &n, NULL) || !text)
        return 0;
    /* GraphProto.input is field 11. Field 1 is the node list. */
    if (!pb_message((const guint8 *)text, n, 7, 0, &graph, &graph_n) ||
        !pb_message(graph, graph_n, 11, 0, &input, &input_n) ||
        !pb_message(input, input_n, 2, 0, &type, &type_n) ||
        !pb_message(type, type_n, 1, 0, &tensor, &tensor_n) ||
        !pb_message(tensor, tensor_n, 2, 0, &shape, &shape_n)) {
        g_free(text);
        return 0;
    }
    while (i < shape_n && nd < 8) {
        uint32_t field = 0;
        int wire = 0;
        const guint8 *payload = NULL;
        size_t plen = 0;
        uint64_t varint = 0;
        int64_t value = 0;
        if (!pb_take(shape, shape_n, &i, &field, &wire, &payload, &plen, &varint))
            break;
        if (field == 1 && wire == 2 && onnx_dim_value(payload, plen, &value))
            dims[nd++] = value;
    }
    g_free(text);
    *rank = nd;
    return nd > 0;
}

/* The model's static batch for a rank-4 first input, or 0. */
static int onnx_static_batch(const char *path, int input_tensor_meta)
{
    int64_t dims[8] = {0};
    int rank = 0;
    return !input_tensor_meta && onnx_first_input_dims(path, dims, &rank) && rank == 4 &&
                   dims[0] > 0 && dims[0] <= G_MAXINT
               ? (int)dims[0]
               : 0;
}

/* A MIGraphX program is compiled: write model-engine-file and finish. */
static NvInferEngine *migraphx_opened(NvInferEngine *e, int C, int H, int W)
{
    if (!nvinfer_write_engine_file(e)) {
        GST_ERROR("nvinfer: could not write model-engine-file %s", e->cfg.engine_file);
        provider_destroy(e->ctx);
        e->ctx = NULL;
        nvinfer_engine_close(e);
        return NULL;
    }
    g_strlcpy(e->backend, "migraphx", sizeof e->backend);
    e->npar = 1;
    return engine_finish_open(e, C, H, W);
}

/* Compiles the chunk program of batch B on a fresh provider context. */
static gboolean chunk_program_open(NvInferEngine *e, const ProviderConfig *pc, int B)
{
    return provider_create(pc, NV_PROV_MIGRAPHX, &e->ctx) == NV_PROV_OK && e->ctx &&
           (!e->cfg.int8_calib_file[0] || e->cfg.network_mode != 1 ||
            provider_set_int8_calibration(e->ctx, e->cfg.int8_calib_file) == NV_PROV_OK) &&
           provider_program_get(e->ctx, e->shape, e->shape_len, B, &e->prog) == NV_PROV_OK;
}

NvInferEngine *nvinfer_engine_open(const NvInferCfg *cfg)
{
    NvInferEngine *e;
    const char *model;
    int C, H, W, B;
    if (!cfg)
        return NULL;

    e = g_new0(NvInferEngine, 1);
    e->primary_timing = g_strcmp0(g_getenv("MAINSTREAM_NVINFER_TIMING"), "1") == 0;
    e->cfg = *cfg;
    e->configured_batch = cfg->batch_size ? cfg->batch_size : 1;
    e->cfg.labels = NULL;
    e->cfg.n_labels = 0;
    e->cfg.label_rows =
        cfg->n_label_rows ? g_memdup2(cfg->label_rows, cfg->n_label_rows * sizeof(guint)) : NULL;
    e->cfg.n_label_rows = e->cfg.label_rows ? cfg->n_label_rows : 0;
    e->cfg.op_tensor_files = g_strdupv(cfg->op_tensor_files);
    /* Deep-copy labels so cfg clear doesn't free ours. */
    if (cfg->n_labels && cfg->labels) {
        e->cfg.labels = g_new0(gchar *, cfg->n_labels);
        e->cfg.n_labels = cfg->n_labels;
        for (guint i = 0; i < cfg->n_labels; i++)
            e->cfg.labels[i] = g_strdup(cfg->labels[i]);
    }

    /* DS resolves parse-bbox-func-name only in the detector postprocessor. */
    e->custom_parse_wanted =
        cfg->network_type == 0 && cfg->custom_lib_path[0] && cfg->parse_bbox_func_name[0];
    e->custom_classifier_wanted =
        cfg->network_type == 1 && cfg->custom_lib_path[0] && cfg->parse_classifier_func_name[0];
    e->custom_seg_wanted =
        cfg->network_type == 2 && cfg->custom_lib_path[0] && cfg->parse_segmentation_func_name[0];
    e->custom_mask_wanted = (cfg->network_type == 3 || cfg->output_instance_mask) &&
                            cfg->custom_lib_path[0] && cfg->parse_bbox_instance_mask_func_name[0];
    if (cfg->network_type != 0 && cfg->custom_lib_path[0] && cfg->parse_bbox_func_name[0])
        GST_INFO("nvinfer: parse-bbox-func-name=%s ignored for network-type=%u (detector only)",
                 cfg->parse_bbox_func_name, cfg->network_type);
    if (cfg->custom_lib_path[0]) {
        /* PluginFactory / HipPluginEnqueue / InitializeInputLayers are optional. */
        if (!nvinfer_plugin_open(cfg->custom_lib_path, &e->plugin))
            GST_ERROR("nvinfer: custom-lib-path=%s dlopen failed (plugin symbols optional)",
                      cfg->custom_lib_path);
    }
    if (e->custom_parse_wanted) {
        if (!nvinfer_custom_parser_open(cfg->custom_lib_path, cfg->parse_bbox_func_name,
                                        &e->custom_lib, &e->parse_bbox_func)) {
            GST_ERROR("nvinfer: custom parser not loaded (%s / %s); skip custom bbox decode "
                      "(no built-in fallback while those keys are set)",
                      cfg->custom_lib_path, cfg->parse_bbox_func_name);
        }
        /* custom_parse_wanted implies network-type 0, so the decoder never
         * replaces the fixed six-value detection attach of network-type 100. */
        e->yolo_gpu_enabled = !cfg->output_tensor_meta && cfg->num_classes > 0 &&
                              g_strcmp0(g_getenv("MAINSTREAM_NVINFER_YOLO_GPU"), "0") != 0 &&
                              nvinfer_custom_parser_yolo_gpu(e->custom_lib, e->parse_bbox_func);
        if (e->yolo_gpu_enabled) {
            e->yolo_thresholds = g_new(float, cfg->num_classes);
            for (guint c = 0; c < cfg->num_classes; c++)
                e->yolo_thresholds[c] = nvinfer_cfg_precluster_for_class(cfg, (gint)c);
        }
    }
    else if (cfg->parse_bbox_func_name[0] && !cfg->custom_lib_path[0]) {
        GST_ERROR("nvinfer: parse-bbox-func-name=%s without custom-lib-path",
                  cfg->parse_bbox_func_name);
    }
    if (e->custom_classifier_wanted &&
        !nvinfer_custom_parser_open(cfg->custom_lib_path, cfg->parse_classifier_func_name,
                                    &e->classifier_lib, &e->parse_classifier_func)) {
        GST_ERROR("nvinfer: custom classifier parser not loaded (%s / %s)", cfg->custom_lib_path,
                  cfg->parse_classifier_func_name);
    }
    else if (cfg->parse_classifier_func_name[0] && !cfg->custom_lib_path[0])
        GST_ERROR("nvinfer: parse-classifier-func-name=%s without custom-lib-path",
                  cfg->parse_classifier_func_name);
    if (e->custom_seg_wanted &&
        !nvinfer_custom_parser_open(cfg->custom_lib_path, cfg->parse_segmentation_func_name,
                                    &e->seg_lib, &e->parse_seg_func))
        GST_ERROR("nvinfer: segmentation parser not loaded (%s / %s)", cfg->custom_lib_path,
                  cfg->parse_segmentation_func_name);
    if (e->custom_mask_wanted &&
        !nvinfer_custom_parser_open(cfg->custom_lib_path, cfg->parse_bbox_instance_mask_func_name,
                                    &e->mask_lib, &e->parse_mask_func))
        GST_ERROR("nvinfer: instance-mask parser not loaded (%s / %s)", cfg->custom_lib_path,
                  cfg->parse_bbox_instance_mask_func_name);

    model = cfg->onnx_file[0] ? cfg->onnx_file : NULL;
    /* Captured before the 640 default. A static ONNX replaces that default. */
    const int infer_hw_unset = e->cfg.infer_h <= 0 && e->cfg.infer_w <= 0;
    C = e->cfg.infer_c > 0 ? e->cfg.infer_c : 3;
    H = e->cfg.infer_h > 0 ? e->cfg.infer_h : 640;
    W = e->cfg.infer_w > 0 ? e->cfg.infer_w : 640;
    /* Tensor metadata is consumed one ROI at a time, so the provider must
     * compile the matching per-unit input shape. A rank-5 ONNX input such as
     * input_rgb[batch,3,32,224,224] must not be rewritten to 640x640. */
    B = e->cfg.input_tensor_meta
            ? 1
            : (e->cfg.batch_size > 8 ? 4 : (e->cfg.batch_size > 0 ? (int)e->cfg.batch_size : 1));
    e->cfg.batch_size = (guint)B;
    int64_t onnx_dims[8];
    int onnx_rank = 0;
    int sequence_input = 0;
    memset(onnx_dims, 0, sizeof onnx_dims);
    if (model && e->cfg.input_tensor_meta && e->cfg.infer_h <= 0 && e->cfg.infer_w <= 0 &&
        onnx_first_input_dims(model, onnx_dims, &onnx_rank) && onnx_rank == 5 && onnx_dims[1] > 0 &&
        onnx_dims[2] > 0 && onnx_dims[3] > 0 && onnx_dims[4] > 0) {
        C = (int)onnx_dims[1];
        H = (int)onnx_dims[3];
        W = (int)onnx_dims[4];
        sequence_input = 1;
        e->shape[0] = 1;
        e->shape[1] = C;
        e->shape[2] = onnx_dims[2];
        e->shape[3] = H;
        e->shape[4] = W;
        e->shape_len = 5;
        GST_INFO("nvinfer: ONNX sequence input rank 5 shape 1x%dx%dx%dx%d", C, (int)onnx_dims[2], H,
                 W);
    }
    /* mainstream change: unset infer dims compile the ONNX static C, H and W
     * instead of 640. Rank-5 sequence inputs stay above. The batch stays
     * batch-size, as in DS: with no infer-dims, DS builds every input with
     * an optimization profile of batch 1..batch-size and marks the model's
     * batch dimension dynamic (nvdsinfer_model_builder.cpp:793-810 and
     * 1247-1273), so a static ONNX batch
     * does not limit the engine. The provider sets that batch on every model
     * input; outputs then lead with batch-size, which tensor meta drops. */
    else if (model && infer_hw_unset && !e->cfg.input_tensor_meta &&
             onnx_first_input_dims(model, onnx_dims, &onnx_rank) && onnx_rank == 4 &&
             onnx_dims[0] > 0 && onnx_dims[1] > 0 && onnx_dims[2] > 0 && onnx_dims[3] > 0) {
        C = (int)onnx_dims[1];
        H = (int)onnx_dims[2];
        W = (int)onnx_dims[3];
        if (e->cfg.network_input_order == 1) {
            e->shape[0] = B;
            e->shape[1] = H;
            e->shape[2] = W;
            e->shape[3] = C;
        }
        else {
            e->shape[0] = B;
            e->shape[1] = C;
            e->shape[2] = H;
            e->shape[3] = W;
        }
        e->shape_len = 4;
        GST_INFO("nvinfer: ONNX static input %dx%dx%dx%d", B, C, H, W);
    }
    else if (e->cfg.network_input_order == 1) {
        e->shape[0] = B;
        e->shape[1] = H;
        e->shape[2] = W;
        e->shape[3] = C;
        e->shape_len = 4;
    }
    else {
        e->shape[0] = B;
        e->shape[1] = C;
        e->shape[2] = H;
        e->shape[3] = W;
        e->shape_len = 4;
    }
    (void)sequence_input;
    /* Shipped preprocess configs omit infer-dims. Filling 640 here makes
     * input-tensor-meta reject the tensor (544x960 on the preprocess sample).
     * Leave H/W unset and compile that tensor's shape on first use.
     * mainstream change: a rank-5 sequence input already has its
     * compile shape. Deferring it lands in the 4D first-tensor path and the
     * 5D run fails. Rebase record: patches/nvinfer-sequence-compile.patch */
    int defer_hw =
        e->cfg.input_tensor_meta && e->cfg.infer_h <= 0 && e->cfg.infer_w <= 0 && e->shape_len != 5;
    if (e->cfg.infer_c <= 0)
        e->cfg.infer_c = C;
    if (!defer_hw) {
        if (e->cfg.infer_h <= 0)
            e->cfg.infer_h = H;
        if (e->cfg.infer_w <= 0)
            e->cfg.infer_w = W;
    }

    if (model) {
        ProviderConfig pc;
        nvinfer_cfg_to_provider(&e->cfg, &pc);
        /* run_preprocessed binds one frame. Cap the compiled program at the
         * verified MIGraphX capacity; larger mux batches run as ordered
         * chunks of that capacity. */
        pc.batch_mode = 1;
        pc.batch_fixed = B > 8 ? 4 : (B > 0 ? B : 1);
        /* mainstream change: YOLOv3 frame boxes are float32 constants
         * compared with net_to_frame outside the network. network-mode=2
         * would quantize that twin. Compile this parser's graph in FP32. */
        if (strcmp(e->cfg.parse_bbox_func_name, "NvDsInferParseCustomYoloOriginal") == 0)
            pc.precision = NV_PROV_FP32;
        pc.cache_dir = getenv("MAINSTREAM_MXR_CACHE");
        /* The FP32 retry below rewrites pc.precision; chunks start again from
         * the precision the config asked for. */
        const ProviderPrecision want_precision = pc.precision;
        if (provider_create(&pc, NV_PROV_MIGRAPHX, &e->ctx) == NV_PROV_OK && e->ctx) {
            if (e->cfg.int8_calib_file[0] && e->cfg.network_mode == 1) {
                if (provider_set_int8_calibration(e->ctx, e->cfg.int8_calib_file) != NV_PROV_OK) {
                    GST_ERROR("nvinfer: INT8 calibration rejected (%s)",
                              provider_error_string(e->ctx));
                    provider_destroy(e->ctx);
                    e->ctx = NULL;
                    nvinfer_engine_close(e);
                    return NULL;
                }
            }
            else if (e->cfg.int8_calib_file[0]) {
                GST_WARNING("nvinfer: int8-calib-file set but network-mode is not INT8; ignored");
            }
            if (defer_hw) {
                e->compile_on_tensor = 1;
                g_strlcpy(e->backend, "migraphx", sizeof e->backend);
                return engine_finish_open(e, C, H, W);
            }
            if (provider_program_get(e->ctx, e->shape, e->shape_len, B, &e->prog) == NV_PROV_OK) {
                return migraphx_opened(e, C, H, W);
            }
            /* mainstream change: network-mode=2 asks for FP16. A failed
             * FP16 compile is retried in FP32 on a fresh program. The provider
             * must not compile the same parsed program twice. */
            if (pc.precision == NV_PROV_FP16) {
                GST_WARNING("nvinfer: FP16 compile failed (%s); retrying FP32",
                            provider_error_string(e->ctx));
                provider_destroy(e->ctx);
                e->ctx = NULL;
                e->prog = NULL;
                pc.precision = NV_PROV_FP32;
                if (provider_create(&pc, NV_PROV_MIGRAPHX, &e->ctx) == NV_PROV_OK && e->ctx &&
                    provider_program_get(e->ctx, e->shape, e->shape_len, B, &e->prog) ==
                        NV_PROV_OK) {
                    return migraphx_opened(e, C, H, W);
                }
            }
            /* mainstream change: DS refuses at engine build when batch-size
             * exceeds the engine's max batch (nvdsinfer_context_impl.cpp:2120-2124,
             * checkBackendParams). The provider recompiles a static ONNX at
             * batch-size, because one batched MIGraphX run is faster. Only
             * when that compile fails (a batch baked into the graph) does
             * the engine take the model's static batch as its capacity and
             * run capacity-sized chunks on MIGraphX; ORT is the last resort. */
            int static_batch = onnx_static_batch(model, e->cfg.input_tensor_meta);
            if (static_batch > 0 && static_batch < B) {
                GST_WARNING("nvinfer: batch %d compile failed (%s); running chunks of the "
                            "model's batch %d",
                            B, e->ctx ? provider_error_string(e->ctx) : "no context", static_batch);
                provider_destroy(e->ctx);
                e->ctx = NULL;
                e->prog = NULL;
                B = static_batch;
                e->shape[0] = B;
                e->cfg.batch_size = (guint)B;
                pc.batch_fixed = B;
                /* The chunk program compiles in the requested precision,
                 * with the same FP32 retry when FP16 fails. */
                pc.precision = want_precision;
                if (chunk_program_open(e, &pc, B))
                    return migraphx_opened(e, C, H, W);
                if (pc.precision == NV_PROV_FP16) {
                    GST_WARNING("nvinfer: FP16 chunk compile failed (%s); retrying FP32",
                                e->ctx ? provider_error_string(e->ctx) : "no context");
                    provider_destroy(e->ctx);
                    e->ctx = NULL;
                    e->prog = NULL;
                    pc.precision = NV_PROV_FP32;
                    if (chunk_program_open(e, &pc, B))
                        return migraphx_opened(e, C, H, W);
                }
            }
            GST_WARNING("nvinfer: MIGraphX compile failed (%s); trying ORT-MIGraphX EP",
                        e->ctx ? provider_error_string(e->ctx) : "no context");
            if (try_ort_migraphx(e->cfg.onnx_file)) {
                /* Symbol presence is not a session. Do not record a backend. */
                GST_WARNING("nvinfer: ORT MIGraphX EP symbol is present; "
                            "symbol presence is not a session");
            }
            provider_destroy(e->ctx);
            e->ctx = NULL;
            e->prog = NULL;
        }
        else {
            e->ctx = NULL;
            e->prog = NULL;
        }
    }
    /* Dummy engine is valid when a custom bbox parser or HIP plugin loaded.
     * Missing plugin symbols are OK; missing lib does not crash. */
    if (e->parse_bbox_func || e->parse_classifier_func || e->parse_seg_func || e->parse_mask_func ||
        nvinfer_plugin_loaded(e->plugin)) {
        if (!e->backend[0])
            g_strlcpy(e->backend, "dummy", sizeof e->backend);
        return engine_finish_open(e, C, H, W);
    }
    nvinfer_engine_close(e);
    return NULL;
}

void nvinfer_engine_close(NvInferEngine *e)
{
    if (!e)
        return;
    /* Diagnostic summaries are opt-in: MAINSTREAM_NVINFER_TIMING=1. */
    if (e->primary_timing && (e->yolo_gpu_calls || e->yolo_gpu_fallbacks))
        g_printerr("mainstream-nvinfer-yolo-gpu: calls=%" G_GUINT64_FORMAT
                   " samples=%" G_GUINT64_FORMAT " fallbacks=%" G_GUINT64_FORMAT "\n",
                   e->yolo_gpu_calls, e->yolo_gpu_samples, e->yolo_gpu_fallbacks);
    if (e->primary_timing && e->primary_calls) {
        g_printerr("mainstream-nvinfer-primary: batch=%u calls=%" G_GUINT64_FORMAT
                   " samples=%" G_GUINT64_FORMAT " failures=%" G_GUINT64_FORMAT
                   " preproc-us=%" G_GINT64_FORMAT " preproc-wait-us=%" G_GINT64_FORMAT
                   " provider-us=%" G_GINT64_FORMAT " metadata-us=%" G_GINT64_FORMAT
                   " release-us=%" G_GINT64_FORMAT "\n",
                   e->cfg.batch_size, e->primary_calls, e->primary_samples, e->primary_failures,
                   e->primary_us[PRIMARY_PREPROC], e->primary_us[PRIMARY_PREPROC_WAIT],
                   e->primary_us[PRIMARY_PROVIDER], e->primary_us[PRIMARY_METADATA],
                   e->primary_us[PRIMARY_RELEASE]);
    }
#ifdef MAINSTREAM_HAVE_HIP
    if (nvinfer_yolo_gpu_destroy(e->yolo_gpu) != 0) {
        GST_ERROR("nvinfer: YOLO stream cannot retire; retaining its referenced context");
        return;
    }
    e->yolo_gpu = NULL;
    if (e->primary_output_stream) {
        /* Never release provider storage or pinned destinations while a failed
         * copy may still reference them. A poisoned context cannot run again. */
        if (e->primary_output_pending &&
            hipStreamSynchronize(e->primary_output_stream) != hipSuccess) {
            GST_ERROR("nvinfer: output stream cannot retire; retaining its referenced context");
            return;
        }
        (void)hipStreamDestroy(e->primary_output_stream);
    }
    if (e->primary_output_host)
        (void)hipHostFree(e->primary_output_host);
    if (e->primary_output_held)
        provider_outputs_release(e->ctx, e->primary_output_held);
#endif
    g_free(e->yolo_thresholds);
    if (e->ctx)
        provider_destroy(e->ctx);
#ifdef MAINSTREAM_HAVE_HIP
    if (e->hip_in)
        (void)hipFree(e->hip_in);
    if (e->hip_batch)
        (void)hipFree(e->hip_batch);
#endif
    nvinfer_tensor_pool_free(e->tensor_pool);
    e->tensor_pool = NULL;
    nvinfer_plugin_close(e->plugin);
    e->plugin = NULL;
    nvinfer_custom_parser_close(e->custom_lib);
    e->custom_lib = NULL;
    e->parse_bbox_func = NULL;
    nvinfer_custom_parser_close(e->classifier_lib);
    e->classifier_lib = NULL;
    e->parse_classifier_func = NULL;
    nvinfer_custom_parser_close(e->seg_lib);
    e->seg_lib = NULL;
    e->parse_seg_func = NULL;
    nvinfer_custom_parser_close(e->mask_lib);
    e->mask_lib = NULL;
    e->parse_mask_func = NULL;
    if (e->overwrite_input_file)
        fclose(e->overwrite_input_file);
    for (guint i = 0; i < NVINFER_CFG_MAX_OUTPUT_NAMES; i++)
        if (e->overwrite_output_files[i])
            fclose(e->overwrite_output_files[i]);
    nvinfer_cfg_clear(&e->cfg);
    g_free(e);
}

gboolean nvinfer_engine_ready(const NvInferEngine *e)
{
    if (!e)
        return FALSE;
    if (e->ctx && e->prog)
        return TRUE;
    if (e->compile_on_tensor && e->ctx)
        return TRUE;
    /* Dummy + loaded custom parser: CPU parse with empty/host layers. */
    if (e->parse_bbox_func)
        return TRUE;
    if (e->parse_classifier_func)
        return TRUE;
    if (e->parse_seg_func || e->parse_mask_func)
        return TRUE;
    if (nvinfer_plugin_loaded(e->plugin))
        return TRUE;
    return FALSE;
}

const char *nvinfer_engine_migraphx_target(const NvInferEngine *e)
{
    return e && e->migraphx_target[0] ? e->migraphx_target : "";
}

gboolean nvinfer_engine_warmup_done(const NvInferEngine *e)
{
    return e && e->warmup_done ? TRUE : FALSE;
}

const char *nvinfer_engine_backend(const NvInferEngine *e)
{
    return e && e->backend[0] ? e->backend : "dummy";
}

static void seg_meta_free(NvDsInferSegmentationMeta *meta)
{
    if (!meta)
        return;
    g_free(meta->class_map);
    g_free(meta->class_probabilities_map);
    g_free(meta);
}

static void seg_meta_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    seg_meta_free(user ? user->user_meta_data : NULL);
    if (user)
        user->user_meta_data = NULL;
}

static gpointer seg_meta_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    NvDsInferSegmentationMeta *src = user ? user->user_meta_data : NULL;
    NvDsInferSegmentationMeta *dst;
    size_t n;
    if (!src)
        return NULL;
    dst = g_new0(NvDsInferSegmentationMeta, 1);
    *dst = *src;
    n = (size_t)src->width * (size_t)src->height;
    if (src->class_map)
        dst->class_map = g_memdup2(src->class_map, n * sizeof(gint));
    if (src->class_probabilities_map)
        dst->class_probabilities_map =
            g_memdup2(src->class_probabilities_map, n * (size_t)src->classes * sizeof(gfloat));
    dst->priv_data = NULL;
    return dst;
}

static int collect_host_layers(const ProviderTensor *outs, int32_t n_out, NvInferHostLayer **layers,
                               void ***holds)
{
    int n = 0;
    *layers = NULL;
    *holds = NULL;
    if (!outs || n_out <= 0)
        return 0;
    *layers = g_new0(NvInferHostLayer, (guint)n_out);
    *holds = g_new0(void *, (guint)n_out);
    for (int i = 0; i < n_out; i++) {
        size_t nelem = 0;
        const float *hp = nvinfer_host_output_floats(&outs[i], &nelem, &(*holds)[i]);
        if (!hp)
            continue;
        (*layers)[n].name = outs[i].name;
        (*layers)[n].data = hp;
        (*layers)[n].shape = outs[i].shape;
        (*layers)[n].shape_len = outs[i].shape_len;
        n++;
    }
    return n;
}

static void free_host_layers(NvInferHostLayer *layers, void **holds, int32_t n_out)
{
    if (holds) {
        for (int i = 0; i < n_out; i++)
            g_free(holds[i]);
    }
    g_free(holds);
    g_free(layers);
}

static void parse_segmentation(NvInferEngine *e, const ProviderTensor *outs, int32_t n_out,
                               NvDsFrameMeta *frame, NvDsBatchMeta *batch, NvDsObjectMeta *obj)
{
    NvInferHostLayer *layers = NULL;
    void **holds = NULL;
    int n_layers;
    int *cmap = NULL;
    float *pmap = NULL;
    unsigned classes = 0, width = 0, height = 0;
    unsigned net_w, net_h, net_c;
    NvDsInferSegmentationMeta *meta;
    NvDsUserMeta *user;
    if (!e->parse_seg_func) {
        GST_ERROR("nvinfer: segmentation parser not loaded; skip segmentation output");
        return;
    }
    n_layers = collect_host_layers(outs, n_out, &layers, &holds);
    net_w = e->cfg.infer_w > 0 ? (unsigned)e->cfg.infer_w : 0;
    net_h = e->cfg.infer_h > 0 ? (unsigned)e->cfg.infer_h : 0;
    net_c = e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3;
    if (!nvinfer_custom_parse_segmentation(e->parse_seg_func, layers, n_layers, &e->cfg, net_w,
                                           net_h, net_c, &cmap, &pmap, &classes, &width, &height)) {
        GST_ERROR("nvinfer: custom segmentation parse failed");
        free_host_layers(layers, holds, n_out);
        return;
    }
    meta = g_new0(NvDsInferSegmentationMeta, 1);
    meta->classes = classes;
    meta->width = width;
    meta->height = height;
    meta->class_map = cmap;
    meta->class_probabilities_map = pmap;
    meta->unique_id = (gint)e->cfg.unique_id;
    user = (batch && (frame || obj)) ? nvds_acquire_user_meta_from_pool(batch) : NULL;
    if (!user) {
        seg_meta_free(meta);
        free_host_layers(layers, holds, n_out);
        return;
    }
    user->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    user->base_meta.copy_func = seg_meta_copy;
    user->base_meta.release_func = seg_meta_release;
    user->user_meta_data = meta;
    if (obj)
        nvds_add_user_meta_to_obj(obj, user);
    else
        nvds_add_user_meta_to_frame(frame, user);
    free_host_layers(layers, holds, n_out);
}

static void parse_instance_masks(NvInferEngine *e, const ProviderTensor *outs, int32_t n_out,
                                 int frame_w, int frame_h, NvDsFrameMeta *frame,
                                 NvDsBatchMeta *batch)
{
    NvInferHostLayer *layers = NULL;
    void **holds = NULL;
    int n_layers;
    NvDsInferInstanceMaskInfo *objs = NULL;
    int nobj = 0;
    unsigned net_w, net_h, net_c;
    float sx, sy, ox, oy;
    int i;
    if (!e->parse_mask_func) {
        GST_ERROR("nvinfer: instance-mask parser not loaded; skip mask output");
        return;
    }
    n_layers = collect_host_layers(outs, n_out, &layers, &holds);
    net_w = e->cfg.infer_w > 0 ? (unsigned)e->cfg.infer_w : (unsigned)(frame_w > 0 ? frame_w : 0);
    net_h = e->cfg.infer_h > 0 ? (unsigned)e->cfg.infer_h : (unsigned)(frame_h > 0 ? frame_h : 0);
    net_c = e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3;
    if (!nvinfer_custom_parse_instance_mask(e->parse_mask_func, layers, n_layers, &e->cfg, net_w,
                                            net_h, net_c, &objs, &nobj)) {
        GST_ERROR("nvinfer: custom instance-mask parse failed");
        free_host_layers(layers, holds, n_out);
        return;
    }
    net_to_frame(e, frame_w, frame_h, &sx, &sy, &ox, &oy);
    if (sx == 0.f)
        sx = 1.f;
    if (sy == 0.f)
        sy = 1.f;
    for (i = 0; i < nobj; i++) {
        NvDsObjectMeta *obj;
        Det d;
        if (e->cfg.num_classes && objs[i].classId >= e->cfg.num_classes)
            continue;
        if (objs[i].detectionConfidence <
            nvinfer_cfg_precluster_for_class(&e->cfg, (gint)objs[i].classId))
            continue;
        d = (Det){.cls = (int)objs[i].classId,
                  .conf = objs[i].detectionConfidence,
                  .left = (objs[i].left - ox) / sx,
                  .top = (objs[i].top - oy) / sy,
                  .width = objs[i].width / sx,
                  .height = objs[i].height / sy};
        obj = attach_det(e, frame, batch, &d);
        if (obj && objs[i].mask && objs[i].mask_size &&
            (e->cfg.output_instance_mask || e->cfg.network_type == 3)) {
            obj->mask_params.data = g_memdup2(objs[i].mask, objs[i].mask_size);
            obj->mask_params.size = objs[i].mask_size;
            obj->mask_params.width = objs[i].mask_width;
            obj->mask_params.height = objs[i].mask_height;
            obj->mask_params.threshold = e->cfg.segmentation_threshold;
        }
    }
    for (i = 0; i < nobj; i++)
        free(objs[i].mask);
    g_free(objs);
    free_host_layers(layers, holds, n_out);
}

/* mainstream change: network-type 100 keeps tensor outputs for the
 * unmodified pose probe. A 6-float output is left, top, width, height, score,
 * class in frame pixels. The MIGraphX provider renames outputs, so the gate
 * is the element count. Other type-100 models without that output are unchanged. */
static void attach_type100_detections(NvInferEngine *e, const ProviderTensor *outs, int32_t n,
                                      NvDsFrameMeta *frame, NvDsBatchMeta *batch)
{
    int i;
    if (!e || e->cfg.network_type != 100 || !outs || n <= 0 || !frame || !batch)
        return;
    for (i = 0; i < n; i++) {
        size_t nelem = 0;
        void *hold = NULL;
        const float *hp = nvinfer_host_output_floats(&outs[i], &nelem, &hold);
        Det d;
        if (!hp || nelem != 6) {
            g_free(hold);
            continue;
        }
        d.cls = (int)hp[5];
        d.conf = hp[4];
        d.left = hp[0];
        d.top = hp[1];
        d.width = hp[2];
        d.height = hp[3];
        d.rot_rad = 0.f;
        attach_det(e, frame, batch, &d);
        g_free(hold);
        return;
    }
}

/* Independent primary slots may run together. Legacy frame/object work stays
 * exclusive, including callbacks that may share state with a primary parser. */
static GRWLock g_infer_run_lock;

static gboolean infer_frame_locked(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                   NvDsBatchMeta *batch)
{
    int C = 0, H = 0, W = 0;
    int in_dev = 0;
    float *inbuf = NULL;
    ProviderTensor *outs = NULL;
    int32_t n_out = 0;
    ProviderTensor *selected = NULL;
    int32_t n_selected = 0;
    int fw = 0, fh = 0;
    int have_prog;
    const float *plugin_input = NULL;
    int64_t plugin_shape[4];

    if (!e || !frame || !batch)
        return FALSE;
    e->cur_inbuf = vf ? vf->buffer : NULL;
    e->fail_reason[0] = '\0';
    have_prog = e->ctx && e->prog;
    if (!have_prog && !(e->compile_on_tensor && e->ctx) && !e->custom_parse_wanted &&
        !e->custom_classifier_wanted && !e->custom_seg_wanted && !e->custom_mask_wanted &&
        !nvinfer_plugin_loaded(e->plugin)) {
        nvinfer_engine_set_fail_reason(e, "no compiled program");
        return FALSE;
    }

    if (vf) {
        fw = (int)GST_VIDEO_FRAME_WIDTH(vf);
        fh = (int)GST_VIDEO_FRAME_HEIGHT(vf);
    }
    else if (e->preproc_surf && e->preproc_surf->surfaceList &&
             e->preproc_idx < e->preproc_surf->batchSize) {
        fw = (int)e->preproc_surf->surfaceList[e->preproc_idx].width;
        fh = (int)e->preproc_surf->surfaceList[e->preproc_idx].height;
    }
    else if (e->bound_tensor) {
        fw = (int)(frame->pipeline_width ? frame->pipeline_width : frame->source_frame_width);
        fh = (int)(frame->pipeline_height ? frame->pipeline_height : frame->source_frame_height);
    }
    e->active_parent = NULL;
    e->crop_x = e->bound_tensor ? e->bound_x : 0;
    e->crop_y = e->bound_tensor ? e->bound_y : 0;
    e->crop_w = e->bound_tensor && e->bound_roi_w > 0 ? e->bound_roi_w : fw;
    e->crop_h = e->bound_tensor && e->bound_roi_h > 0 ? e->bound_roi_h : fh;
    e->frame_w = fw;
    e->frame_h = fh;
    if (e->bound_tensor && e->bound_roi_w > 0 && e->bound_roi_h > 0) {
        fw = e->bound_roi_w;
        fh = e->bound_roi_h;
    }

    if (e->compile_on_tensor && e->ctx && !e->prog && e->bound_tensor && e->bound_c > 0 &&
        e->bound_h > 0 && e->bound_w > 0) {
        int64_t sh[4];
        const char *tgt;
        if (e->cfg.network_input_order == 1) {
            sh[0] = 1;
            sh[1] = e->bound_h;
            sh[2] = e->bound_w;
            sh[3] = e->bound_c;
        }
        else {
            sh[0] = 1;
            sh[1] = e->bound_c;
            sh[2] = e->bound_h;
            sh[3] = e->bound_w;
        }
        if (provider_program_get(e->ctx, sh, 4, 1, &e->prog) != NV_PROV_OK) {
            GST_ERROR("nvinfer: MIGraphX compile of preprocess tensor failed (%s)",
                      provider_error_string(e->ctx));
            return FALSE;
        }
        memcpy(e->shape, sh, sizeof sh);
        e->shape_len = 4;
        e->npar = 1;
        have_prog = 1;
        tgt = provider_compile_target();
        if (tgt && tgt[0])
            g_strlcpy(e->migraphx_target, tgt, sizeof e->migraphx_target);
    }

    if (have_prog) {
        if (!e->bound_tensor && !vf &&
            !(e->preproc_surf && e->preproc_surf->memType == NVBUF_MEM_CUDA_DEVICE)) {
            nvinfer_engine_set_fail_reason(e, "no tensor, video frame, or device surface");
            return FALSE;
        }
        if (e->bound_tensor) {
            inbuf = (float *)e->bound_tensor;
            in_dev = e->bound_device;
            C = e->bound_c;
            H = e->bound_h;
            W = e->bound_w;
        }
        else
            inbuf = preproc(e, vf, &C, &H, &W, &in_dev);
        if (!inbuf) {
            nvinfer_engine_set_fail_reason(e, "preprocess produced no input tensor");
            return FALSE;
        }
        if (e->plugin) {
            gboolean init_ok;
            plugin_shape[0] = 1;
            if (e->cfg.network_input_order == 1) {
                plugin_shape[1] = H;
                plugin_shape[2] = W;
                plugin_shape[3] = C;
            }
            else {
                plugin_shape[1] = C;
                plugin_shape[2] = H;
                plugin_shape[3] = W;
            }
            /* mainstream change: fill image_shape even when the .so
             * exports no enqueue symbol. A false return fails the infer only
             * for a loaded enqueue plugin. */
            init_ok =
                nvinfer_plugin_init_inputs(e->plugin, e->cfg.batch_size ? e->cfg.batch_size : 1u,
                                           (unsigned)W, (unsigned)H, (unsigned)C);
            if (nvinfer_plugin_loaded(e->plugin) &&
                (!init_ok || !nvinfer_plugin_process_tensor(e->plugin, inbuf, in_dev, plugin_shape,
                                                            4, &plugin_input))) {
                if (!e->bound_tensor)
                    release_inbuf(inbuf, in_dev);
                nvinfer_engine_set_fail_reason(e, "input plugin rejected the tensor");
                return FALSE;
            }
        }
        if (!run_preprocessed(e, (float *)(plugin_input ? plugin_input : inbuf), in_dev, C, H, W,
                              &outs, &n_out)) {
            if (!e->bound_tensor)
                release_inbuf(inbuf, in_dev);
            if (!e->fail_reason[0])
                nvinfer_engine_set_fail_reason(e, "preprocessed inference failed");
            return FALSE;
        }
        if (!raw_output_batch(e, outs, n_out, C, H, W)) {
            nvinfer_engine_set_fail_reason(e, "raw output tensor file write failed");
            GST_ERROR("nvinfer: raw output tensor file write failed");
            if (outs && e->ctx)
                provider_outputs_release(e->ctx, outs);
            if (!e->bound_tensor)
                release_inbuf(inbuf, in_dev);
            return FALSE;
        }
        if (!nvinfer_cfg_select_outputs(&e->cfg, outs, n_out, &selected, &n_selected)) {
            nvinfer_engine_set_fail_reason(
                e, "configured output-blob-names missing from model outputs");
            GST_ERROR("nvinfer: configured output-blob-names missing from model outputs");
            if (outs && e->ctx)
                provider_outputs_release(e->ctx, outs);
            if (!e->bound_tensor)
                release_inbuf(inbuf, in_dev);
            return FALSE;
        }
        if (!output_tensor_io(e, selected, n_selected)) {
            nvinfer_engine_set_fail_reason(e, "output tensor dump/overwrite failed");
            GST_ERROR("nvinfer: output tensor dump/overwrite failed");
            g_free(selected);
            if (outs && e->ctx)
                provider_outputs_release(e->ctx, outs);
            if (!e->bound_tensor)
                release_inbuf(inbuf, in_dev);
            return FALSE;
        }
    }

    if (!have_prog && nvinfer_plugin_loaded(e->plugin)) {
        unsigned net_w =
            e->cfg.infer_w > 0 ? (unsigned)e->cfg.infer_w : (unsigned)(fw > 0 ? fw : 0);
        unsigned net_h =
            e->cfg.infer_h > 0 ? (unsigned)e->cfg.infer_h : (unsigned)(fh > 0 ? fh : 0);
        unsigned net_c = e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3u;
        if (!nvinfer_plugin_init_inputs(e->plugin, e->cfg.batch_size ? e->cfg.batch_size : 1u,
                                        net_w, net_h, net_c))
            return FALSE;
        /* Scratch enqueue — does not mutate model input (YOLO path unchanged). */
        if (!nvinfer_plugin_enqueue(e->plugin, nvinfer_engine_hip_available()))
            return FALSE;
    }

    if (e->custom_seg_wanted)
        parse_segmentation(e, selected, n_selected, frame, batch, NULL);
    else if (e->custom_mask_wanted)
        parse_instance_masks(e, selected, n_selected, fw, fh, frame, batch);
    else if (e->custom_classifier_wanted)
        parse_custom_classifier(e, selected, n_selected, frame, batch, NULL, fw, fh);
    else if (e->custom_parse_wanted) {
        /* Replace built-in bbox decode. Output tensors are D2H'd for CPU parse
         *. Dummy: empty layer list. */
        parse_custom(e, selected, n_selected, fw, fh, frame, batch);
    }
    else if (selected && n_selected > 0 && selected[0].ptr) {
        if (e->cfg.network_type == 1)
            parse_classifier(e, selected, n_selected, frame, batch, fw, fh);
        else if (e->cfg.network_type == 0 &&
                 parse_resnet_pair(e, selected, n_selected, fw, fh, frame, batch)) {
        }
        else if (e->cfg.network_type == 0) {
            void *hold = NULL;
            size_t nelem = 0;
            const float *hp = nvinfer_host_output_floats(&selected[0], &nelem, &hold);
            if (hp)
                parse_yolo(e, hp, selected[0].shape, selected[0].shape_len, fw, fh, frame, batch);
            g_free(hold);
        }
        /* Other / seg: pixels unchanged; output tensors can be consumed downstream. */
    }
    attach_type100_detections(e, selected, n_selected, frame, batch);
    gboolean meta_ok = attach_tensor_meta(e, selected, NULL, n_selected, (guint)C, (guint)H,
                                          (guint)W, batch, frame, NULL, FALSE);
    if (!meta_ok) {
        if (!e->fail_reason[0])
            nvinfer_engine_set_fail_reason(e, "output tensor metadata attachment failed");
        GST_ERROR("nvinfer: output tensor metadata attachment failed for frame");
    }
    g_free(selected);
    if (outs && e->ctx)
        provider_outputs_release(e->ctx, outs);
    if (!e->bound_tensor)
        release_inbuf(inbuf, in_dev);
    return meta_ok;
}

gboolean nvinfer_engine_infer_frame(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                    NvDsBatchMeta *batch)
{
    g_rw_lock_writer_lock(&g_infer_run_lock);
    gboolean ok = infer_frame_locked(e, vf, frame, batch);
    g_rw_lock_writer_unlock(&g_infer_run_lock);
    return ok;
}

static gboolean primary_config_supported(NvInferEngine *e)
{
    if (!e || !e->ctx || !e->prog)
        return FALSE;
    if (e->cfg.batch_size > 8)
        return FALSE;
    if (e->cfg.process_mode != 1 || e->cfg.input_tensor_meta || e->bound_tensor ||
        e->bound_seq > 0 || nvinfer_plugin_loaded(e->plugin) || e->custom_seg_wanted ||
        e->custom_mask_wanted || e->custom_classifier_wanted || e->cfg.mean_file[0])
        return FALSE;
    if (e->cfg.dump_input_tensor || e->cfg.overwrite_input_tensor || e->cfg.dump_output_tensor ||
        e->cfg.overwrite_output_tensor || e->cfg.raw_output_file_write)
        return FALSE;
    /* raw-output-generated-callback reads host copies of each frame's
     * outputs, which the batched path does not make; DS also copies to host
     * for it. Only a configured callback leaves the batched path. */
    if (e->cfg.raw_output_cb)
        return FALSE;
    return TRUE;
}

gboolean nvinfer_engine_primary_batch_supported(NvInferEngine *e, NvBufSurface *surf)
{
    return primary_config_supported(e) && surf && surf->memType == NVBUF_MEM_CUDA_DEVICE;
}

guint nvinfer_engine_primary_capacity(const NvInferEngine *e)
{
    return e ? (e->cfg.batch_size ? e->cfg.batch_size : 1) : 0;
}

#ifdef MAINSTREAM_HAVE_HIP
static void primary_timing_add(NvInferEngine *e, PrimaryStage stage, gint64 *last)
{
    if (e->primary_timing) {
        gint64 now = g_get_monotonic_time();
        e->primary_us[stage] += now - *last;
        *last = now;
    }
}

/* Provider execution is synchronous. Borrow retained host views only through
 * parsing and the tensor metadata fill, which copies them into buffers the
 * attached metadata owns independently. */
static gboolean stage_primary_outputs(NvInferEngine *e, const ProviderTensor *outputs,
                                      int32_t count, ProviderTensor *host)
{
    if (e->primary_output_broken)
        return FALSE;
    size_t total = 0;
    for (int32_t i = 0; i < count; i++) {
        host[i] = outputs[i];
        if (!outputs[i].device)
            continue;
        size_t bytes = output_bytes(&outputs[i]);
        size_t padding = (64 - (total & 63)) & 63;
        if (!bytes || total > SIZE_MAX - padding || bytes > SIZE_MAX - total - padding)
            return FALSE;
        total += padding + bytes;
    }
    if (!total)
        return TRUE;
    if (total > e->primary_output_cap) {
        void *storage = NULL;
        if (hipHostMalloc(&storage, total, hipHostMallocDefault) != hipSuccess)
            return FALSE;
        if (e->primary_output_host && hipHostFree(e->primary_output_host) != hipSuccess) {
            (void)hipHostFree(storage);
            e->primary_output_broken = TRUE;
            return FALSE;
        }
        e->primary_output_host = storage;
        e->primary_output_cap = total;
    }
    if (!e->primary_output_stream &&
        hipStreamCreateWithFlags(&e->primary_output_stream, hipStreamNonBlocking) != hipSuccess)
        return FALSE;
    size_t offset = 0;
    for (int32_t i = 0; i < count; i++) {
        if (!outputs[i].device)
            continue;
        offset += (64 - (offset & 63)) & 63;
        size_t bytes = output_bytes(&outputs[i]);
        host[i].ptr = (uint8_t *)e->primary_output_host + offset;
        host[i].device = 0;
        e->primary_output_pending = TRUE;
        if (hipMemcpyAsync((void *)host[i].ptr, outputs[i].ptr, bytes, hipMemcpyDeviceToHost,
                           e->primary_output_stream) != hipSuccess)
            goto failed;
        offset += bytes;
    }
    if (hipStreamSynchronize(e->primary_output_stream) != hipSuccess)
        goto failed;
    e->primary_output_pending = FALSE;
    return TRUE;
failed:
    /* A rejected copy or wait must not expose stale bytes. Drain any earlier
     * copies before releasing provider outputs or permitting a clean retry. */
    if (hipStreamSynchronize(e->primary_output_stream) == hipSuccess)
        e->primary_output_pending = FALSE;
    else
        e->primary_output_broken = TRUE;
    return FALSE;
}

static gboolean ensure_primary_input(NvInferEngine *e, size_t bytes)
{
    if (bytes <= e->hip_batch_cap)
        return TRUE;
    if ((e->hip_batch_cap > 0 && !e->cfg.auto_inc_mem) || !gpu_bytes_allowed(&e->cfg, bytes))
        return FALSE;
    if (e->hip_batch)
        (void)hipFree(e->hip_batch);
    e->hip_batch = NULL;
    e->hip_batch_cap = 0;
    if (hipMalloc(&e->hip_batch, bytes) != hipSuccess)
        return FALSE;
    e->hip_batch_cap = bytes;
    return TRUE;
}

static gboolean primary_yolo_layout(NvInferEngine *e, const ProviderTensor *selected, int32_t count,
                                    guint actual, NvInferYoloGpuSpec *spec)
{
    return e->yolo_gpu_enabled && count == 1 &&
           nvinfer_yolo_gpu_layout(selected, actual, e->cfg.num_classes, e->cfg.infer_w,
                                   e->cfg.infer_h, spec);
}

/* The decoder is an optional accelerator. Losing its scratch allocation queues
 * no work, so this engine keeps the unchanged CPU callback from then on. Only
 * a decoder poisoned by a failed decode, whose stream may still reference the
 * provider outputs, stays fatal. */
static int primary_yolo_prepare(NvInferEngine *e, const NvInferYoloGpuSpec *spec)
{
    int ready = nvinfer_yolo_gpu_prepare(&e->yolo_gpu, spec, e->yolo_thresholds);
    if (ready >= 0 || e->primary_output_broken || nvinfer_yolo_gpu_pending(e->yolo_gpu))
        return ready;
    GST_WARNING("nvinfer: GPU YOLO decode storage unavailable; using the CPU parser callback");
    e->yolo_gpu_enabled = FALSE;
    if (nvinfer_yolo_gpu_destroy(e->yolo_gpu) == 0)
        e->yolo_gpu = NULL;
    return 0;
}
#endif

gboolean nvinfer_engine_prepare_primary(NvInferEngine *e, gboolean capture_startup)
{
    if (!primary_config_supported(e))
        return FALSE;
    if (e->primary_prepared)
        return TRUE;
#ifdef MAINSTREAM_HAVE_HIP
    int C = e->cfg.infer_c, H = e->cfg.infer_h, W = e->cfg.infer_w;
    int batch = e->cfg.batch_size ? (int)e->cfg.batch_size : 1;
    if (C <= 0 || H <= 0 || W <= 0)
        return FALSE;
    size_t bytes = (size_t)batch * C * H * W * sizeof(float);
    if (!ensure_primary_input(e, bytes) || hipMemset(e->hip_batch, 0, bytes) != hipSuccess)
        return FALSE;
    gboolean graph = g_strcmp0(g_getenv("MAINSTREAM_MIGRAPHX_GRAPH"), "1") == 0;
    gboolean admitted =
        graph && capture_startup && mgx_graph_capture_scope(e->ctx, 1) == NV_PROV_OK;
    gboolean ok = TRUE;
    NvInferYoloGpuSpec gpu_spec = {0};
    gboolean prepare_yolo = FALSE;
    /* The provider captures on the run after its warm runs, so one run fewer
     * would seal the scope with no graph and leave the context ordinary. */
    const guint runs = admitted ? MGX_GRAPH_WARM_RUNS + 1u : 1u;
    for (guint warm = 0; warm < runs; warm++) {
        ProviderTensor *outputs = NULL;
        int32_t count = 0;
        ok = run_preprocessed_n(e, e->hip_batch, 1, C, H, W, batch, &outputs, &count);
        if (ok && e->yolo_gpu_enabled) {
            ProviderTensor *selected = NULL;
            int32_t selected_count = 0;
            if (nvinfer_cfg_select_outputs(&e->cfg, outputs, count, &selected, &selected_count))
                prepare_yolo = primary_yolo_layout(e, selected, selected_count, batch, &gpu_spec);
            g_free(selected);
        }
        if (outputs)
            provider_outputs_release(e->ctx, outputs);
        if (!ok)
            break;
    }
    if (graph)
        (void)mgx_graph_capture_scope(e->ctx, 0);
    /* No HIP allocation/copy on another stream while provider graph capture is admitted. */
    if (ok && prepare_yolo)
        ok = primary_yolo_prepare(e, &gpu_spec) >= 0;
    e->primary_prepared = ok;
    return ok;
#else
    (void)capture_startup;
    return FALSE;
#endif
}

gboolean nvinfer_engine_primary_batch_eligible(NvInferEngine *e, NvDsBatchMeta *batch,
                                               NvBufSurface *surf)
{
    if (!nvinfer_engine_primary_batch_supported(e, surf) || !batch || !batch->frame_meta_list)
        return FALSE;
    if (e->cfg.infer_c <= 0 || e->cfg.infer_h <= 0 || e->cfg.infer_w <= 0)
        return FALSE;
    /* Compared with the configured batch-size, not the program capacity: the
     * overlap slots chunk a larger batch exactly as the synchronous path does,
     * so N16 at capacity four keeps both contexts busy. */
    guint configured = e->configured_batch;
    guint n = 0;
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next, n++) {
        NvDsFrameMeta *fm = l->data;
        if (n >= configured || !fm || fm->batch_id >= surf->numFilled)
            return FALSE;
    }
    return n <= surf->numFilled;
}

/* Sets *attached before the first parser or tensor-meta call that can add
 * metadata to a frame; it is never cleared, so it accumulates over chunks. */
static NvInferPrimaryResult infer_primary_chunk(NvInferEngine *e, NvDsBatchMeta *batch,
                                                NvBufSurface *surf, NvDsFrameMetaList *first,
                                                guint n, gboolean *attached)
{
    guint configured = nvinfer_engine_primary_capacity(e);
    int C = e->cfg.infer_c;
    int H = e->cfg.infer_h;
    int W = e->cfg.infer_w;
    if (C <= 0 || H <= 0 || W <= 0)
        return NVINFER_PRIMARY_FAILED;
#ifdef MAINSTREAM_HAVE_HIP
    const char *stage = "batch allocation";
    size_t sample_bytes = (size_t)C * (size_t)H * (size_t)W * sizeof(float);
    size_t bytes = sample_bytes * (size_t)configured;
    NvInferPrimaryResult result = NVINFER_PRIMARY_FAILED;
    gboolean preproc_done = FALSE;
    if (e->primary_output_broken) {
        /* The first failure named its stage; later buffers must not reach the
         * element with an empty reason. */
        nvinfer_engine_set_fail_reason(e, "primary output readback unconfirmed; context stopped");
        return NVINFER_PRIMARY_FAILED;
    }
    if (!ensure_primary_input(e, bytes)) {
        nvinfer_engine_set_fail_reason(e, stage);
        return NVINFER_PRIMARY_FAILED;
    }
    gint64 last = e->primary_timing ? g_get_monotonic_time() : 0;
    PrimaryStage active_stage = PRIMARY_PREPROC;
    gboolean *mapped = g_new0(gboolean, n);
    ProviderTensor *outs = NULL;
    ProviderTensor *selected = NULL;
    ProviderTensor *host = NULL;
    int32_t n_out = 0;
    int32_t n_selected = 0;
    stage = "batch preprocessing";
    guint slot = 0;
    for (NvDsFrameMetaList *l = first; slot < n; l = l->next, slot++) {
        NvDsFrameMeta *fm = l->data;
        if (!fm || fm->batch_id >= surf->numFilled)
            goto done;
        nvinfer_engine_bind_surface(e, surf, fm->batch_id);
        GstVideoFrame vf;
        if (!fill_device_frame_view(&vf, surf, fm->batch_id))
            goto done;
        mapped[slot] = TRUE;
        int rc = preproc_hip_dst(e, &vf, 0, 0, 0, 0, C, H, W, 1,
                                 (float *)e->hip_batch + (size_t)slot * C * H * W, 1);
        if (rc != 0)
            goto done;
    }
    primary_timing_add(e, active_stage, &last);
    active_stage = PRIMARY_PREPROC_WAIT;
    stage = "batch preprocessing synchronization";
    /* This waits for the whole device, not only this batch's kernels: with a
     * second context active the wait (and its timing counter) can include
     * that context's provider execution. */
    if (nvinfer_preproc_hip_synchronize() != 0)
        goto done;
    preproc_done = TRUE;
    primary_timing_add(e, active_stage, &last);
    active_stage = PRIMARY_PROVIDER;
    stage = "batch provider execution";
    if (!run_preprocessed_n(e, (float *)e->hip_batch, 1, C, H, W, (int)n, &outs, &n_out))
        goto done;
    primary_timing_add(e, active_stage, &last);
    active_stage = PRIMARY_METADATA;
    if (!nvinfer_cfg_select_outputs(&e->cfg, outs, n_out, &selected, &n_selected))
        goto done;
    stage = "batch output processing";
    /* Reject unsliceable model outputs before attaching any metadata. The
     * per-sample loop below relies on this validation. */
    for (int32_t i = 0; i < n_selected; i++) {
        const ProviderTensor *out = &selected[i];
        gboolean squeezed = configured == 1 && n == 1 && out->shape && out->shape_len > 0 &&
                            out->shape[0] != (int64_t)n && out->shape[0] != (int64_t)configured;
        size_t total = output_bytes(out);
        if (!out->ptr || !out->shape || out->shape_len <= 0 || !total ||
            (!squeezed && (out->shape[0] <= 0 ||
                           (out->shape[0] != (int64_t)n && out->shape[0] != (int64_t)configured) ||
                           total % (size_t)out->shape[0] != 0))) {
            result = NVINFER_PRIMARY_UNSUPPORTED;
            goto done;
        }
    }
    NvInferYoloGpuSpec gpu_spec;
    if (primary_yolo_layout(e, selected, n_selected, n, &gpu_spec)) {
        const NvInferYoloGpuBox *boxes = NULL;
        const uint32_t *counts = NULL;
        int decoded = primary_yolo_prepare(e, &gpu_spec);
        if (decoded == 1)
            decoded =
                nvinfer_yolo_gpu_decode(e->yolo_gpu, selected[0].ptr, &gpu_spec, &boxes, &counts);
        if (decoded < 0) {
            e->primary_output_broken = TRUE;
            stage = "GPU YOLO output processing";
            goto done;
        }
        if (decoded == 1) {
            e->yolo_gpu_calls++;
            e->yolo_gpu_samples += n;
            slot = 0;
            for (NvDsFrameMetaList *l = first; slot < n; l = l->next, slot++) {
                NvDsFrameMeta *fm = l->data;
                int fw = (int)surf->surfaceList[fm->batch_id].width;
                int fh = (int)surf->surfaceList[fm->batch_id].height;
                e->crop_x = e->crop_y = 0;
                e->crop_w = e->frame_w = fw;
                e->crop_h = e->frame_h = fh;
                guint count = counts[slot];
                NvDsInferObjectDetectionInfo *objs = g_new0(NvDsInferObjectDetectionInfo, count);
                for (guint i = 0; i < count; i++) {
                    const NvInferYoloGpuBox *box = &boxes[(size_t)slot * gpu_spec.anchors + i];
                    objs[i] = (NvDsInferObjectDetectionInfo){.classId = box->class_id,
                                                             .detectionConfidence = box->confidence,
                                                             .left = box->left,
                                                             .top = box->top,
                                                             .width = box->width,
                                                             .height = box->height};
                }
                attach_custom_boxes(e, objs, (int)count, fw, fh, fm, batch);
                g_free(objs);
            }
            result = NVINFER_PRIMARY_SUCCEEDED;
            goto done;
        }
        e->yolo_gpu_fallbacks++;
    }
    host = g_try_new0(ProviderTensor, n_selected);
    if (!host)
        goto done;
    /* Read back only what this configuration consumes on the host. A custom
     * parser, the type-100 scan and tensor metadata host copies read every
     * selected output; the built-in parsers read the first one only. */
    /* A classifier reads every output layer (one attribute each), so all are
     * staged through the pinned region rather than copied one by one. */
    int32_t n_staged = e->custom_parse_wanted || e->cfg.network_type == 100 ||
                               e->cfg.network_type == 1 ||
                               (e->cfg.output_tensor_meta && !e->cfg.disable_output_host_copy)
                           ? n_selected
                           : MIN(n_selected, 1);
    stage = "batch output processing";
    slot = 0;
    for (NvDsFrameMetaList *l = first; slot < n; l = l->next, slot++) {
        NvDsFrameMeta *fm = l->data;
        ProviderTensor *sample = g_new0(ProviderTensor, n_selected);
        int64_t **shapes = g_new0(int64_t *, n_selected);
        gboolean sample_ok = sample && shapes;
        for (int32_t i = 0; sample_ok && i < n_selected; i++) {
            const ProviderTensor *out = &selected[i];
            /* A padded fixed-B output still has its batch axis when only one
             * sample is eligible. Slice that axis; squeeze only B1 programs. */
            gboolean squeezed = configured == 1 && n == 1 && out->shape[0] != (int64_t)n &&
                                out->shape[0] != (int64_t)configured;
            size_t total = output_bytes(out);
            size_t stride = squeezed ? total : total / (size_t)out->shape[0];
            shapes[i] = g_new0(int64_t, out->shape_len);
            if (!shapes[i]) {
                sample_ok = FALSE;
                break;
            }
            for (int32_t d = 0; d < out->shape_len; d++)
                shapes[i][d] = out->shape[d];
            if (!squeezed)
                shapes[i][0] = 1;
            sample[i] = *out;
            sample[i].ptr = (const uint8_t *)out->ptr + (size_t)slot * stride;
            sample[i].shape = shapes[i];
        }
        /* Read back only this actual sample. Reusing the retained host region
         * lets independent engines interleave downloads with CPU parsing, and
         * never transfers padded rows from a fixed-capacity provider output. */
        if (sample_ok) {
            stage = "sample output staging";
            sample_ok = stage_primary_outputs(e, sample, n_staged, host);
            /* Outputs left on the device keep their device view, so nothing
             * can mistake an unstaged entry for host bytes. */
            for (int32_t i = n_staged; i < n_selected; i++)
                host[i] = sample[i];
        }
        if (sample_ok) {
            stage = "batch output processing";
            *attached = TRUE;
            int fw = (int)surf->surfaceList[fm->batch_id].width;
            int fh = (int)surf->surfaceList[fm->batch_id].height;
            e->crop_x = 0;
            e->crop_y = 0;
            e->crop_w = fw;
            e->crop_h = fh;
            e->frame_w = fw;
            e->frame_h = fh;
            if (e->custom_parse_wanted)
                parse_custom(e, host, n_selected, fw, fh, fm, batch);
            else if (n_selected > 0 && sample[0].ptr && e->cfg.network_type == 1)
                parse_classifier(e, host, n_selected, fm, batch, fw, fh);
            else if (n_selected > 0 && sample[0].ptr && e->cfg.network_type == 0) {
                size_t nelem = 0;
                void *hold = NULL;
                const float *hp = nvinfer_host_output_floats(&host[0], &nelem, &hold);
                if (hp)
                    parse_yolo(e, hp, sample[0].shape, sample[0].shape_len, fw, fh, fm, batch);
                g_free(hold);
            }
            attach_type100_detections(e, host, n_selected, fm, batch);
            /* The device view still feeds the metadata's device copy; its
             * host copy comes from the bytes staged above. */
            sample_ok =
                attach_tensor_meta(e, sample, host, n_selected, C, H, W, batch, fm, NULL, TRUE);
        }
        for (int32_t i = 0; i < n_selected; i++)
            g_free(shapes ? shapes[i] : NULL);
        g_free(shapes);
        g_free(sample);
        if (!sample_ok)
            goto done;
    }
    result = NVINFER_PRIMARY_SUCCEEDED;
done:
    primary_timing_add(e, active_stage, &last);
    if (!preproc_done)
        (void)nvinfer_preproc_hip_synchronize();
    slot = 0;
    for (NvDsFrameMetaList *l = first; slot < n; l = l->next, slot++) {
        NvDsFrameMeta *fm = l->data;
        if (mapped[slot] && fm)
            NvBufSurfaceUnMapCudaBuffer(surf, fm->batch_id);
    }
    g_free(mapped);
    if (result != NVINFER_PRIMARY_SUCCEEDED && !e->fail_reason[0])
        nvinfer_engine_set_fail_reason(e, stage);
    g_free(host);
    g_free(selected);
    if (outs) {
        if (e->primary_output_pending || nvinfer_yolo_gpu_pending(e->yolo_gpu))
            e->primary_output_held = outs;
        else
            provider_outputs_release(e->ctx, outs);
    }
    nvinfer_engine_bind_surface(e, NULL, 0);
    primary_timing_add(e, PRIMARY_RELEASE, &last);
    if (e->primary_timing) {
        e->primary_calls++;
        e->primary_samples += n;
        e->primary_failures += result != NVINFER_PRIMARY_SUCCEEDED;
    }
    return result;
#else
    (void)batch;
    (void)surf;
    (void)first;
    (void)n;
    (void)configured;
    (void)attached;
    return NVINFER_PRIMARY_UNSUPPORTED;
#endif
}

static NvInferPrimaryResult infer_primary_batch(NvInferEngine *e, NvDsBatchMeta *batch,
                                                NvBufSurface *surf)
{
    /* A refusal must not report the reason of an earlier call. */
    if (e)
        e->fail_reason[0] = '\0';
    if (!nvinfer_engine_primary_batch_supported(e, surf)) {
        if (e)
            nvinfer_engine_set_fail_reason(e, "batch is not eligible for batched inference");
        return NVINFER_PRIMARY_UNSUPPORTED;
    }
    if (!batch || !surf->surfaceList || surf->numFilled > surf->batchSize) {
        nvinfer_engine_set_fail_reason(e, "invalid primary batch surface");
        return NVINFER_PRIMARY_FAILED;
    }
    guint count = g_list_length(batch->frame_meta_list);
    if (count > surf->numFilled) {
        nvinfer_engine_set_fail_reason(e, "primary frame count exceeds filled surfaces");
        return NVINFER_PRIMARY_FAILED;
    }
    /* Validate the complete selection before any provider or metadata work. */
    for (NvDsFrameMetaList *l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        if (!frame || frame->batch_id >= surf->numFilled) {
            nvinfer_engine_set_fail_reason(e, "invalid primary frame surface index");
            return NVINFER_PRIMARY_FAILED;
        }
    }
    guint capacity = nvinfer_engine_primary_capacity(e);
    guint done = 0;
    gboolean attached = FALSE;
    NvDsFrameMetaList *first = batch->frame_meta_list;
    while (done < count) {
        guint n = MIN(capacity, count - done);
        NvInferPrimaryResult result = infer_primary_chunk(e, batch, surf, first, n, &attached);
        /* Until some frame may own metadata from this call, any chunk failure
         * leaves the buffer untouched and the caller may retry it per frame.
         * After that a retry would infer completed frames twice. A context
         * whose output readback is unconfirmed is stopped: pending device work
         * may still own its outputs, so it never permits a retry. */
        if (result != NVINFER_PRIMARY_SUCCEEDED) {
#ifdef MAINSTREAM_HAVE_HIP
            if (e->primary_output_broken)
                return NVINFER_PRIMARY_FAILED;
#endif
            return attached ? NVINFER_PRIMARY_FAILED : NVINFER_PRIMARY_UNSUPPORTED;
        }
        for (guint i = 0; i < n; i++)
            first = first->next;
        done += n;
    }
    return NVINFER_PRIMARY_SUCCEEDED;
}

NvInferPrimaryResult nvinfer_engine_process_primary_batch(NvInferEngine *e, NvDsBatchMeta *batch,
                                                          NvBufSurface *surf)
{
    /* Each overlap slot owns this context and all its scratch/output state.
     * Shared custom parser entry points keep their own serialization. */
    g_rw_lock_reader_lock(&g_infer_run_lock);
    NvInferPrimaryResult result = infer_primary_batch(e, batch, surf);
    g_rw_lock_reader_unlock(&g_infer_run_lock);
    return result;
}

gboolean nvinfer_engine_infer_primary_batch(NvInferEngine *e, NvDsBatchMeta *batch,
                                            NvBufSurface *surf)
{
    return nvinfer_engine_process_primary_batch(e, batch, surf) == NVINFER_PRIMARY_SUCCEEDED;
}

static gboolean infer_object_locked(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                    NvDsBatchMeta *batch, NvDsObjectMeta *obj)
{
    int C = 0, H = 0, W = 0;
    int in_dev = 0;
    int rx, ry, rw, rh, fw, fh;
    float *inbuf;
    ProviderTensor *outs = NULL;
    int32_t n_out = 0;
    ProviderTensor *selected = NULL;
    int32_t n_selected = 0;
    const float *plugin_input = NULL;
    int64_t plugin_shape[4];

    GST_LOG("nvinfer: infer object enter ready=%d", nvinfer_engine_ready(e));
    if (!nvinfer_engine_ready(e) || !frame || !batch || !obj)
        return FALSE;
    e->cur_inbuf = vf ? vf->buffer : NULL;
    GST_LOG("nvinfer: infer object uid=%d class=%d", obj->unique_component_id, obj->class_id);
    e->active_parent = NULL;
    if ((!e->ctx || !e->prog) && e->custom_classifier_wanted) {
        parse_custom_classifier(e, NULL, 0, frame, batch, obj, 0, 0);
        return TRUE;
    }
    fw = vf                                         ? (int)GST_VIDEO_FRAME_WIDTH(vf)
         : e->bound_tensor && frame->pipeline_width ? (int)frame->pipeline_width
                                                    : (int)frame->source_frame_width;
    fh = vf                                          ? (int)GST_VIDEO_FRAME_HEIGHT(vf)
         : e->bound_tensor && frame->pipeline_height ? (int)frame->pipeline_height
                                                     : (int)frame->source_frame_height;
    if (e->preproc_surf && e->preproc_surf->surfaceList &&
        e->preproc_idx < e->preproc_surf->batchSize) {
        fw = (int)e->preproc_surf->surfaceList[e->preproc_idx].width;
        fh = (int)e->preproc_surf->surfaceList[e->preproc_idx].height;
    }
    if (fw <= 0 || fh <= 0)
        return FALSE;
    if (e->bound_tensor) {
        rx = e->bound_x;
        ry = e->bound_y;
        rw = e->bound_roi_w;
        rh = e->bound_roi_h;
        if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0 || rx > fw || ry > fh || rw > fw - rx ||
            rh > fh - ry)
            return FALSE;
    }
    else {
        if (!isfinite(obj->rect_params.left) || !isfinite(obj->rect_params.top) ||
            !isfinite(obj->rect_params.width) || !isfinite(obj->rect_params.height))
            return TRUE; /* malformed/outside candidates do not fail the pipeline */
        double scale_x =
            frame->source_frame_width > 0 ? (double)fw / (double)frame->source_frame_width : 1.0;
        double scale_y =
            frame->source_frame_height > 0 ? (double)fh / (double)frame->source_frame_height : 1.0;
        double x0 = fmax(0.0, (double)obj->rect_params.left * scale_x);
        double y0 = fmax(0.0, (double)obj->rect_params.top * scale_y);
        double x1 = fmin(
            (double)fw, ((double)obj->rect_params.left + (double)obj->rect_params.width) * scale_x);
        double y1 = fmin(
            (double)fh, ((double)obj->rect_params.top + (double)obj->rect_params.height) * scale_y);
        if (x1 <= x0 || y1 <= y0)
            return TRUE;
        rx = (int)x0;
        ry = (int)y0;
        rw = (int)ceil(x1) - rx;
        rh = (int)ceil(y1) - ry;
    }
    e->crop_x = rx;
    e->crop_y = ry;
    e->crop_w = rw;
    e->crop_h = rh;
    e->frame_w = fw;
    e->frame_h = fh;
    if (!e->ctx || !e->prog) {
        if (e->custom_parse_wanted) {
            e->active_parent = obj;
            parse_custom(e, NULL, 0, rw, rh, frame, batch);
            e->active_parent = NULL;
            return TRUE;
        }
        if (nvinfer_plugin_loaded(e->plugin)) {
            if (!nvinfer_plugin_init_inputs(e->plugin, e->cfg.batch_size ? e->cfg.batch_size : 1u,
                                            (unsigned)rw, (unsigned)rh,
                                            e->cfg.infer_c > 0 ? (unsigned)e->cfg.infer_c : 3u))
                return FALSE;
            return nvinfer_plugin_enqueue(e->plugin, nvinfer_engine_hip_available());
        }
        return FALSE;
    }
    if (!e->bound_tensor && !vf &&
        !(e->preproc_surf && e->preproc_surf->memType == NVBUF_MEM_CUDA_DEVICE))
        return FALSE;
    if (e->bound_tensor) {
        inbuf = (float *)e->bound_tensor;
        in_dev = e->bound_device;
        C = e->bound_c;
        H = e->bound_h;
        W = e->bound_w;
    }
    else
        inbuf = preproc_roi(e, vf, rx, ry, rw, rh, &C, &H, &W, &in_dev);
    if (!inbuf)
        return FALSE;
    if (e->plugin) {
        gboolean init_ok;
        plugin_shape[0] = 1;
        if (e->cfg.network_input_order == 1) {
            plugin_shape[1] = H;
            plugin_shape[2] = W;
            plugin_shape[3] = C;
        }
        else {
            plugin_shape[1] = C;
            plugin_shape[2] = H;
            plugin_shape[3] = W;
        }
        init_ok = nvinfer_plugin_init_inputs(e->plugin, e->cfg.batch_size ? e->cfg.batch_size : 1u,
                                             (unsigned)W, (unsigned)H, (unsigned)C);
        if (nvinfer_plugin_loaded(e->plugin) &&
            (!init_ok || !nvinfer_plugin_process_tensor(e->plugin, inbuf, in_dev, plugin_shape, 4,
                                                        &plugin_input))) {
            if (!e->bound_tensor)
                release_inbuf(inbuf, in_dev);
            return FALSE;
        }
    }
    if (!run_preprocessed(e, (float *)(plugin_input ? plugin_input : inbuf), in_dev, C, H, W, &outs,
                          &n_out)) {
        if (!e->bound_tensor)
            release_inbuf(inbuf, in_dev);
        return FALSE;
    }
    GST_LOG("nvinfer: secondary run produced %d outputs", n_out);
    if (!raw_output_batch(e, outs, n_out, C, H, W)) {
        GST_ERROR("nvinfer: raw output tensor file write failed");
        if (outs && e->ctx)
            provider_outputs_release(e->ctx, outs);
        if (!e->bound_tensor)
            release_inbuf(inbuf, in_dev);
        return FALSE;
    }
    if (!nvinfer_cfg_select_outputs(&e->cfg, outs, n_out, &selected, &n_selected)) {
        GST_ERROR("nvinfer: configured output-blob-names missing from model outputs");
        if (outs && e->ctx)
            provider_outputs_release(e->ctx, outs);
        if (!e->bound_tensor)
            release_inbuf(inbuf, in_dev);
        return FALSE;
    }
    if (!output_tensor_io(e, selected, n_selected)) {
        GST_ERROR("nvinfer: output tensor dump/overwrite failed");
        g_free(selected);
        if (outs && e->ctx)
            provider_outputs_release(e->ctx, outs);
        if (!e->bound_tensor)
            release_inbuf(inbuf, in_dev);
        return FALSE;
    }
    GST_LOG("nvinfer: secondary outputs network=%d selected=%d first=%s custom=%d/%d/%d/%d/%d",
            e->cfg.network_type, n_selected,
            n_selected > 0 && selected[0].name ? selected[0].name : "<none>", e->custom_seg_wanted,
            e->custom_mask_wanted, e->custom_classifier_wanted, e->custom_parse_wanted,
            selected && n_selected > 0 && selected[0].ptr != NULL);
    if (e->custom_seg_wanted)
        parse_segmentation(e, selected, n_selected, frame, batch, obj);
    else if (e->custom_mask_wanted)
        parse_instance_masks(e, selected, n_selected, rw, rh, frame, batch);
    else if (e->custom_classifier_wanted)
        parse_custom_classifier(e, selected, n_selected, frame, batch, obj, 0, 0);
    else if (e->custom_parse_wanted) {
        e->active_parent = obj;
        parse_custom(e, selected, n_selected, rw, rh, frame, batch);
    }
    else if (selected && n_selected > 0 && selected[0].ptr) {
        e->active_parent = obj;
        if (e->cfg.network_type == 1)
            attach_classifier_to_obj(e, obj, batch, selected, n_selected);
        else if (e->cfg.network_type == 0 &&
                 parse_resnet_pair(e, selected, n_selected, rw, rh, frame, batch)) {
        }
        else if (e->cfg.network_type == 0) {
            void *hold = NULL;
            size_t nelem = 0;
            const float *hp = nvinfer_host_output_floats(&selected[0], &nelem, &hold);
            if (hp)
                parse_yolo(e, hp, selected[0].shape, selected[0].shape_len, rw, rh, frame, batch);
            g_free(hold);
        }
    }
    gboolean meta_ok = attach_tensor_meta(e, selected, NULL, n_selected, (guint)C, (guint)H,
                                          (guint)W, batch, frame, obj, FALSE);
    if (!meta_ok)
        GST_ERROR("nvinfer: output tensor metadata attachment failed for object");
    g_free(selected);
    provider_outputs_release(e->ctx, outs);
    if (!e->bound_tensor)
        release_inbuf(inbuf, in_dev);
    e->active_parent = NULL;
    return meta_ok;
}

gboolean nvinfer_engine_infer_object(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                     NvDsBatchMeta *batch, NvDsObjectMeta *obj)
{
    g_rw_lock_writer_lock(&g_infer_run_lock);
    gboolean ok = infer_object_locked(e, vf, frame, batch, obj);
    g_rw_lock_writer_unlock(&g_infer_run_lock);
    return ok;
}

gboolean nvinfer_engine_infer_objects(NvInferEngine *e, GstVideoFrame *vf, NvDsFrameMeta *frame,
                                      NvDsBatchMeta *batch)
{
    if (!nvinfer_engine_ready(e) || !frame || !batch ||
        (!vf && !(e->preproc_surf && e->preproc_surf->memType == NVBUF_MEM_CUDA_DEVICE) &&
         !e->custom_parse_wanted && !e->custom_classifier_wanted && !e->custom_seg_wanted &&
         !e->custom_mask_wanted && !nvinfer_plugin_loaded(e->plugin)))
        return FALSE;
    GPtrArray *candidates = g_ptr_array_new();
    for (NvDsMetaList *ol = frame->obj_meta_list; ol; ol = ol->next)
        if (ol->data)
            g_ptr_array_add(candidates, ol->data);
    gboolean ok = TRUE;
    for (guint i = 0; i < candidates->len; i++) {
        NvDsObjectMeta *obj = g_ptr_array_index(candidates, i);
        if (!obj)
            continue;
        if (!nvinfer_cfg_select_object(&e->cfg, obj->unique_component_id, obj->class_id,
                                       obj->rect_params.width, obj->rect_params.height))
            continue;
        if (!nvinfer_engine_infer_object(e, vf, frame, batch, obj)) {
            ok = FALSE;
            break;
        }
    }
    g_ptr_array_unref(candidates);
    return ok;
}
