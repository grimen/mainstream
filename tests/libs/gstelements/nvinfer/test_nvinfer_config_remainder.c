/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Remainder: portable keys that used to be atomic rejections, per-class
 * threshold/minBoxes, tensor-meta batch/squeeze/pool, mean-file, scaling
 * filter, segmentation transpose, and instance-mask attachment.
 * Calls the shipped parser, cluster, tensor fill, and HIP preprocess.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>
#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

#include "nvinfer_gst_infer.h"
#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_cluster.h"
#include "nvinfer_custom_parser.h"
#include "nvinfer_engine.h"
#include "nvinfer_preproc_hip.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif
#ifndef NVINFER_TEST_REMAINDER_LIB
#define NVINFER_TEST_REMAINDER_LIB ""
#endif

static int g_fail;
static int g_skipped;

/* The HIP parts need an AMD GPU. Without one they are skipped (exit 77,
 * after every CPU part ran) unless NVINFER_STRICT_HARDWARE asks for it. */
static int have_gpu(const char *part)
{
    if (nvinfer_preproc_hip_available())
        return 1;
    if (getenv("NVINFER_STRICT_HARDWARE")) {
        fprintf(stderr, "FAIL: %s needs a HIP device\n", part);
        g_fail++;
        return 0;
    }
    printf("SKIP: %s needs a HIP device\n", part);
    g_skipped++;
    return 0;
}
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *write_temp(const char *body)
{
    gchar *path = NULL;
    gint fd = g_file_open_tmp("nvinfer-remainder-XXXXXX", &path, NULL);
    if (fd < 0)
        return NULL;
    if (write(fd, body, strlen(body)) != (ssize_t)strlen(body)) {
        close(fd);
        g_free(path);
        return NULL;
    }
    close(fd);
    return path;
}

static void test_portable_keys_and_rejections(void)
{
    NvInferCfg defaults;
    const char *fixed = "[property]\nauto-inc-mem=0\ntensor-meta-pool-size=1\n";
    const char *good = "[property]\n"
                       "batch-size=2\n"
                       "auto-inc-mem=1\n"
                       "disable-output-host-copy=1\n"
                       "warmup-engine=1\n"
                       "max-gpu-mem-per=12.5\n"
                       "tensor-meta-pool-size=3\n"
                       "mean-file=mean.bin\n"
                       "scaling-compute-hw=2\n"
                       "scaling-filter=1\n"
                       "segmentation-output-order=1\n"
                       "segmentation-threshold=0.25\n"
                       "parse-segmentation-func-name=NvDsInferParseSemSegRemainder\n"
                       "output-instance-mask=1\n"
                       "minBoxes=0\n"
                       "network-type=2\n"
                       "\n"
                       "[class-attrs-0]\n"
                       "threshold=0.4\n"
                       "minBoxes=3\n";
    const char *bad_loader = "[property]\nuff-file=model.uff\n";
    const char *bad_trt = "[property]\noutput-io-formats=fp32:chw\n";
    gchar *path;
    NvInferCfg cfg;
    GError *err = NULL;

    nvinfer_cfg_init(&defaults);
    CHECK(defaults.auto_inc_mem, "auto-inc-mem defaults on");
    path = write_temp(fixed);
    CHECK(path != NULL, "fixed-pool ini");
    if (path) {
        nvinfer_cfg_init(&cfg);
        CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "auto-inc-mem=0 parses");
        g_clear_error(&err);
        CHECK(!cfg.auto_inc_mem, "auto-inc-mem=0 keeps a fixed pool");
        CHECK(cfg.tensor_meta_pool_size == 1, "tensor-meta-pool-size 1");
        nvinfer_cfg_clear(&cfg);
        unlink(path);
        g_free(path);
    }

    path = write_temp(good);
    CHECK(path != NULL, "temp ini");
    if (!path)
        return;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "portable remainder ini parses");
    if (err) {
        fprintf(stderr, "parse err: %s\n", err->message);
        g_clear_error(&err);
    }
    CHECK(cfg.batch_size == 2, "batch-size");
    CHECK(cfg.auto_inc_mem, "auto-inc-mem");
    CHECK(cfg.disable_output_host_copy, "disable-output-host-copy");
    CHECK(cfg.warmup_engine, "warmup-engine");
    CHECK(cfg.max_gpu_mem_per == 12.5f, "max-gpu-mem-per");
    CHECK(cfg.tensor_meta_pool_size == 3, "tensor-meta-pool-size");
    CHECK(g_str_has_suffix(cfg.mean_file, "mean.bin"), "mean-file");
    CHECK(cfg.scaling_compute_hw == 2, "scaling-compute-hw");
    CHECK(cfg.scaling_filter == 1, "scaling-filter");
    CHECK(cfg.segmentation_output_order == 1, "segmentation-output-order");
    CHECK(cfg.segmentation_threshold == 0.25f, "segmentation-threshold");
    CHECK(strcmp(cfg.parse_segmentation_func_name, "NvDsInferParseSemSegRemainder") == 0,
          "parse-segmentation-func-name");
    CHECK(cfg.output_instance_mask, "output-instance-mask true");
    CHECK(cfg.min_boxes == 0, "property minBoxes 0 is explicit");
    CHECK(cfg.network_type == 2, "network-type segmentation");
    CHECK(nvinfer_cfg_precluster_for_class(&cfg, 0) == 0.4f, "class threshold alias");
    CHECK(cfg.class_attrs[0].min_boxes == 3, "class minBoxes");
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    g_free(path);

    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 9;
    path = write_temp(bad_loader);
    CHECK(path && !nvinfer_cfg_parse_ini(&cfg, path, &err), "uff-file rejected");
    g_clear_error(&err);
    CHECK(cfg.batch_size == 9, "rejected loader does not replace config");
    if (path)
        unlink(path);
    g_free(path);

    path = write_temp(bad_trt);
    CHECK(path && !nvinfer_cfg_parse_ini(&cfg, path, &err), "output-io-formats rejected");
    g_clear_error(&err);
    CHECK(cfg.batch_size == 9, "rejected tensor format does not replace config");
    if (path)
        unlink(path);
    g_free(path);
    nvinfer_cfg_clear(&cfg);
}

static void test_min_boxes_cluster(void)
{
    const char *body = "[property]\n"
                       "cluster-mode=1\n"
                       "num-detected-classes=1\n"
                       "eps=0.01\n"
                       "minBoxes=1\n"
                       "\n"
                       "[class-attrs-0]\n"
                       "minBoxes=2\n";
    gchar *path = write_temp(body);
    NvInferCfg cfg;
    NvDsInferObjectDetectionInfo obj;
    GError *err = NULL;
    int n;
    CHECK(path != NULL, "cluster ini");
    if (!path)
        return;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "minBoxes ini");
    g_clear_error(&err);
    memset(&obj, 0, sizeof obj);
    obj.classId = 0;
    obj.detectionConfidence = 0.9f;
    obj.left = 0;
    obj.top = 0;
    obj.width = 10;
    obj.height = 10;
    n = 1;
    n = nvinfer_cluster_objects(&cfg, &obj, n);
    CHECK(n == 0, "per-class minBoxes=2 drops an isolated box");

    cfg.class_attrs[0].mask &= ~NVINFER_CLASS_MIN_BOXES;
    cfg.min_boxes = 1;
    obj.detectionConfidence = 0.9f;
    n = nvinfer_cluster_objects(&cfg, &obj, 1);
    CHECK(n == 1, "minBoxes=1 keeps an isolated box");
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    g_free(path);
}

static void test_tensor_batch_squeeze_and_pool(void)
{
    NvInferCfg cfg;
    float batched[24];
    float squeezed[6];
    int64_t bshape[3] = {4, 2, 3};
    int64_t sshape[2] = {2, 3};
    ProviderTensor layer;
    NvDsInferTensorMeta *meta = NULL;
    NvInferTensorPool *pool;
    NvDsInferTensorMeta *a, *b;
    guint i;
    nvinfer_cfg_init(&cfg);
    cfg.batch_size = 4;
    for (i = 0; i < 24; i++)
        batched[i] = (float)i;
    memset(&layer, 0, sizeof layer);
    layer.name = "out";
    layer.ptr = batched;
    layer.shape = bshape;
    layer.shape_len = 3;
    CHECK(nvinfer_tensor_meta_fill(&cfg, NULL, &layer, 1, &meta), "batch-4 tensor fill");
    CHECK(meta && meta->output_layers_info, "batch meta");
    if (meta && meta->output_layers_info) {
        CHECK(meta->output_layers_info[0].inferDims.numDims == 2, "batch dim dropped");
        CHECK(meta->output_layers_info[0].inferDims.d[0] == 2, "batch spatial d0");
        CHECK(meta->output_layers_info[0].inferDims.d[1] == 3, "batch spatial d1");
        CHECK(meta->output_layers_info[0].inferDims.numElements == 24, "full float count");
        CHECK(meta->out_buf_ptrs_host && meta->out_buf_ptrs_host[0] &&
                  ((float *)meta->out_buf_ptrs_host[0])[23] == 23.f,
              "host copy of batch");
        g_free(meta->out_buf_ptrs_host[0]);
        g_free((gpointer)meta->output_layers_info[0].layerName);
        g_free(meta->output_layers_info);
        g_free(meta->out_buf_ptrs_host);
        g_free(meta->out_buf_ptrs_dev);
        g_free(meta);
    }
    for (i = 0; i < 6; i++)
        squeezed[i] = (float)i + 1.f;
    layer.ptr = squeezed;
    layer.shape = sshape;
    layer.shape_len = 2;
    meta = NULL;
    CHECK(nvinfer_tensor_meta_fill(&cfg, NULL, &layer, 1, &meta), "squeezed fill");
    CHECK(meta && meta->output_layers_info && meta->output_layers_info[0].inferDims.numDims == 2,
          "squeezed keeps both dims");
    CHECK(meta && meta->output_layers_info[0].inferDims.d[0] == 2 &&
              meta->output_layers_info[0].inferDims.d[1] == 3,
          "squeezed values");
    CHECK(meta && meta->output_layers_info[0].inferDims.numElements == 6, "squeezed count");
    if (meta) {
        g_free(meta->out_buf_ptrs_host[0]);
        g_free((gpointer)meta->output_layers_info[0].layerName);
        g_free(meta->output_layers_info);
        g_free(meta->out_buf_ptrs_host);
        g_free(meta->out_buf_ptrs_dev);
        g_free(meta);
    }

    int64_t ids[6] = {2, 4, 6, 8, 10, 12};
    layer.ptr = ids;
    layer.data_type = NV_PROV_INT64;
    meta = NULL;
    CHECK(nvinfer_tensor_meta_fill(&cfg, NULL, &layer, 1, &meta), "INT64 tensor fill");
    CHECK(meta && meta->output_layers_info[0].dataType == INT64 &&
              meta->output_layers_info[0].inferDims.numElements == 6,
          "INT64 type and element count retained");
    CHECK(meta && meta->out_buf_ptrs_host && meta->out_buf_ptrs_host[0] &&
              ((int64_t *)meta->out_buf_ptrs_host[0])[5] == 12,
          "INT64 host copy preserves every value");
    if (meta) {
        g_free(meta->out_buf_ptrs_host[0]);
        g_free((gpointer)meta->output_layers_info[0].layerName);
        g_free(meta->output_layers_info);
        g_free(meta->out_buf_ptrs_host);
        g_free(meta->out_buf_ptrs_dev);
        g_free(meta);
    }

#ifdef MAINSTREAM_HAVE_HIP
    layer.data_type = NV_PROV_FLOAT;
    void *device = NULL;
    if (have_gpu("device tensor meta"))
        CHECK(hipMalloc(&device, sizeof squeezed) == hipSuccess, "allocate device tensor");
    if (device) {
        float copied[6] = {0};
        CHECK(hipMemcpy(device, squeezed, sizeof squeezed, hipMemcpyHostToDevice) == hipSuccess,
              "upload device tensor");
        layer.ptr = device;
        layer.device = 1;
        meta = NULL;
        CHECK(nvinfer_tensor_meta_fill(&cfg, NULL, &layer, 1, &meta),
              "device tensor with host copies enabled");
        CHECK(meta && meta->out_buf_ptrs_host && meta->out_buf_ptrs_host[0] &&
                  meta->out_buf_ptrs_dev && meta->out_buf_ptrs_dev[0],
              "NumPy and CuPy converters both receive output buffers");
        if (meta && meta->out_buf_ptrs_dev && meta->out_buf_ptrs_dev[0]) {
            CHECK(hipMemcpy(copied, meta->out_buf_ptrs_dev[0], sizeof copied,
                            hipMemcpyDeviceToHost) == hipSuccess,
                  "read owned device copy");
            CHECK(copied[5] == 6.f, "device copy preserves tensor values");
            hipFree(meta->out_buf_ptrs_dev[0]);
        }
        if (meta) {
            g_free(meta->out_buf_ptrs_host[0]);
            g_free((gpointer)meta->output_layers_info[0].layerName);
            g_free(meta->output_layers_info);
            g_free(meta->out_buf_ptrs_host);
            g_free(meta->out_buf_ptrs_dev);
            g_free(meta);
        }
    }
    hipFree(device);
#endif

    pool = nvinfer_tensor_pool_new(1, FALSE);
    a = nvinfer_tensor_pool_acquire(pool);
    b = nvinfer_tensor_pool_acquire(pool);
    CHECK(a && !b, "pool size 1 does not grow without auto-inc");
    nvinfer_tensor_pool_release(pool, a);
    b = nvinfer_tensor_pool_acquire(pool);
    CHECK(b != NULL, "released shell is reused");
    nvinfer_tensor_pool_release(pool, b);
    nvinfer_tensor_pool_free(pool);

    pool = nvinfer_tensor_pool_new(1, TRUE);
    a = nvinfer_tensor_pool_acquire(pool);
    b = nvinfer_tensor_pool_acquire(pool);
    CHECK(a && b && a != b, "auto-inc-mem grows the pool");
    nvinfer_tensor_pool_release(pool, a);
    nvinfer_tensor_pool_release(pool, b);
    nvinfer_tensor_pool_free(pool);
    nvinfer_cfg_clear(&cfg);
}

static void test_mean_file(void)
{
    float mean[8];
    float dst[8];
    gchar *path;
    guint i;
    FILE *fp;
    for (i = 0; i < 8; i++)
        mean[i] = 1.f;
    path = write_temp("");
    CHECK(path != NULL, "mean path");
    if (!path)
        return;
    fp = fopen(path, "wb");
    CHECK(fp && fwrite(mean, sizeof(float), 8, fp) == 8, "write mean");
    if (fp)
        fclose(fp);
    for (i = 0; i < 8; i++)
        dst[i] = 3.f;
    CHECK(nvinfer_preproc_subtract_mean_file(dst, 0, 2, 2, 2, 0, path), "host NCHW mean");
    for (i = 0; i < 8; i++)
        CHECK(dst[i] == 2.f, "NCHW subtracted");
    for (i = 0; i < 8; i++)
        dst[i] = 5.f;
    CHECK(nvinfer_preproc_subtract_mean_file(dst, 0, 2, 2, 2, 1, path), "host NHWC mean");
    /* NCHW mean[c=1,y=0,x=0] is index 4 (value 1) and lands at NHWC (y0,x0,c1) = index 1. */
    CHECK(dst[1] == 4.f, "NHWC channel remap");
    unlink(path);
    g_free(path);
}

static GstBuffer *map_nv12(GstVideoInfo *info, GstVideoFrame *vf, int w, int h)
{
    gst_video_info_set_format(info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info->size, NULL);
    if (!buf)
        return NULL;
    if (!gst_video_frame_map(vf, info, buf, GST_MAP_READWRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    return buf;
}

static void test_scaling_filter(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf;
    NvInferPreprocHipJob nearest, bilinear;
    float a[3 * 1 * 2], b[3 * 1 * 2], u[3 * 1 * 2], v[3 * 1 * 2];
    int y, x;
    int differ = 0;
    if (!have_gpu("scaling-filter on HIP"))
        return;
    buf = map_nv12(&info, &vf, 4, 2);
    CHECK(buf != NULL, "nv12 map");
    if (!buf)
        return;
    {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&vf, 1);
        int ypitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
        int uvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1);
        int uvh = (int)GST_VIDEO_FRAME_COMP_HEIGHT(&vf, 1);
        guint8 pattern[4] = {16, 235, 16, 235};
        for (y = 0; y < 2; y++)
            memcpy(yp + y * ypitch, pattern, 4);
        for (y = 0; y < uvh; y++)
            memset(uv + y * uvpitch, 128, 4);
        memset(&nearest, 0, sizeof nearest);
        nearest.y = yp;
        nearest.y_pitch = ypitch;
        nearest.uv = uv;
        nearest.uv_pitch = uvpitch;
        nearest.uv_h = uvh;
        nearest.src_w = 4;
        nearest.src_h = 2;
        nearest.roi_w = 4;
        nearest.roi_h = 2;
        nearest.dst = a;
        nearest.C = 3;
        nearest.H = 1;
        nearest.W = 2;
        nearest.scale = 1.f;
        nearest.filter = 0;
        bilinear = nearest;
        bilinear.dst = b;
        bilinear.filter = 1;
        CHECK(nvinfer_preproc_nv12_hip(&nearest) == 0, "nearest filter");
        CHECK(nvinfer_preproc_nv12_hip(&bilinear) == 0, "bilinear filter");
        for (x = 0; x < 6; x++)
            if (a[x] != b[x])
                differ = 1;
        CHECK(differ, "mixed image: bilinear differs from nearest");

        for (y = 0; y < 2; y++)
            memset(yp + y * ypitch, 128, 4);
        nearest.dst = u;
        bilinear.dst = v;
        CHECK(nvinfer_preproc_nv12_hip(&nearest) == 0 && nvinfer_preproc_nv12_hip(&bilinear) == 0,
              "uniform filter runs");
        differ = 0;
        for (x = 0; x < 6; x++)
            if (fabsf(u[x] - v[x]) > 1e-4f)
                differ = 1;
        CHECK(!differ, "uniform image: filters match");
    }
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void *open_remainder(void)
{
    void *h = dlopen(NVINFER_TEST_REMAINDER_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(h != NULL, "dlopen remainder parser");
    if (!h)
        fprintf(stderr, "dlopen: %s\n", dlerror());
    return h;
}

static void test_segmentation_transpose_and_meta(void *so)
{
    void *func;
    int *seen_ndims;
    unsigned *d0, *d1, *d2;
    float *b1, *thr;
    NvInferCfg cfg;
    float nhwc[12];
    int64_t shape[4] = {1, 2, 2, 3};
    NvInferHostLayer layer;
    int *cmap = NULL;
    float *pmap = NULL;
    unsigned classes = 0, width = 0, height = 0;
    int h, w, c;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    NvDsUserMeta *user = NULL;
    NvDsInferSegmentationMeta *sm;
    gchar *libcopy;

    func = dlsym(so, "NvDsInferParseSemSegRemainder");
    seen_ndims = (int *)dlsym(so, "seg_seen_ndims");
    d0 = (unsigned *)dlsym(so, "seg_seen_d0");
    d1 = (unsigned *)dlsym(so, "seg_seen_d1");
    d2 = (unsigned *)dlsym(so, "seg_seen_d2");
    b1 = (float *)dlsym(so, "seg_seen_b1");
    thr = (float *)dlsym(so, "seg_seen_threshold");
    CHECK(func && seen_ndims && d0 && d1 && d2 && b1 && thr, "seg symbols");
    if (!func)
        return;
    for (h = 0; h < 2; h++)
        for (w = 0; w < 2; w++)
            for (c = 0; c < 3; c++)
                nhwc[(h * 2 + w) * 3 + c] = (float)(100 * h + 10 * w + c);
    nvinfer_cfg_init(&cfg);
    cfg.segmentation_output_order = 1;
    cfg.segmentation_threshold = 0.25f;
    cfg.num_classes = 1;
    cfg.infer_w = 2;
    cfg.infer_h = 2;
    memset(&layer, 0, sizeof layer);
    layer.name = "seg";
    layer.data = nhwc;
    layer.shape = shape;
    layer.shape_len = 4;
    CHECK(nvinfer_custom_parse_segmentation(func, &layer, 1, &cfg, 2, 2, 3, &cmap, &pmap, &classes,
                                            &width, &height),
          "segmentation parse");
    CHECK(classes == 1 && width == 2 && height == 2, "seg map size");
    CHECK(cmap && cmap[0] == 7 && cmap[3] == 3, "class map written");
    CHECK(pmap && pmap[0] == 0.25f, "probability map gets threshold");
    CHECK(*seen_ndims == 3 && *d0 == 3 && *d1 == 2 && *d2 == 2, "NHWC presented as NCHW dims");
    CHECK(*b1 == 10.f, "NCHW buffer[1] is source pixel x=1 channel 0");
    CHECK(*thr == 0.25f, "threshold passed through");
    g_free(cmap);
    g_free(pmap);

    libcopy = g_strdup(NVINFER_TEST_REMAINDER_LIB);
    g_strlcpy(cfg.custom_lib_path, libcopy, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_segmentation_func_name, "NvDsInferParseSemSegRemainder",
              sizeof cfg.parse_segmentation_func_name);
    cfg.network_type = 2;
    cfg.infer_w = 4;
    cfg.infer_h = 4;
    cfg.infer_c = 3;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "segmentation dummy engine");
    if (eng) {
        batch = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_frame_width = 4;
        fm->source_frame_height = 4;
        nvds_add_frame_meta_to_batch(batch, fm);
        CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "seg infer");
        for (NvDsMetaList *l = fm->frame_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = l->data;
            if (um && um->base_meta.meta_type == NVDSINFER_SEGMENTATION_META)
                user = um;
        }
        sm = user ? user->user_meta_data : NULL;
        CHECK(sm && sm->class_map && sm->class_map[0] == 7, "segmentation meta attached");
        CHECK(sm && sm->width == 4 && sm->height == 4, "meta uses network size");
        CHECK(sm && sm->class_probabilities_map && sm->class_probabilities_map[0] == 0.25f,
              "meta probability");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
    g_free(libcopy);
    nvinfer_cfg_clear(&cfg);
}

static void test_instance_mask(void)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    NvDsObjectMeta *obj = NULL;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_REMAINDER_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_instance_mask_func_name, "NvDsInferParseMaskRemainder",
              sizeof cfg.parse_bbox_instance_mask_func_name);
    cfg.output_instance_mask = TRUE;
    cfg.network_type = 0;
    cfg.num_classes = 4;
    cfg.segmentation_threshold = 0.25f;
    cfg.infer_w = 8;
    cfg.infer_h = 8;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "mask dummy engine");
    if (!eng) {
        nvinfer_cfg_clear(&cfg);
        return;
    }
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 8;
    fm->source_frame_height = 8;
    nvds_add_frame_meta_to_batch(batch, fm);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "mask infer");
    if (fm->obj_meta_list)
        obj = fm->obj_meta_list->data;
    CHECK(obj != NULL, "mask object attached");
    CHECK(obj && obj->mask_params.data && obj->mask_params.size == 2 * sizeof(float), "mask bytes");
    CHECK(obj && obj->mask_params.data && obj->mask_params.data[0] == 0.2f &&
              obj->mask_params.data[1] == 0.9f,
          "mask values copied");
    CHECK(obj && obj->mask_params.width == 2 && obj->mask_params.height == 1, "mask geometry");
    CHECK(obj && obj->mask_params.threshold == 0.25f, "mask threshold");
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    nvinfer_cfg_clear(&cfg);
}

static NvInferEngine *open_tiny(const NvInferCfg *extra)
{
    char onnx[512];
    NvInferCfg cfg;
    snprintf(onnx, sizeof onnx, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    nvinfer_cfg_init(&cfg);
    if (extra)
        cfg = *extra;
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    cfg.net_scale = 1.f;
    if (!cfg.network_type)
        cfg.network_type = 100;
    return nvinfer_engine_open(&cfg);
}

static void test_warmup_target_and_mem_cap(void)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    const char *tgt;
    if (!have_gpu("warmup on MIGraphX"))
        return;
    nvinfer_cfg_init(&cfg);
    cfg.warmup_engine = TRUE;
    cfg.network_type = 100;
    eng = open_tiny(&cfg);
    CHECK(eng != NULL, "warmup open");
    if (eng) {
        tgt = nvinfer_engine_migraphx_target(eng);
        printf("migraphx_target=%s\n", tgt ? tgt : "");
        CHECK(tgt && strcmp(tgt, "gpu") == 0, "migraphx_target=gpu");
        CHECK(nvinfer_engine_warmup_done(eng), "warmup ran");
        nvinfer_engine_close(eng);
    }
    nvinfer_cfg_clear(&cfg);

    nvinfer_cfg_init(&cfg);
    cfg.network_type = 100;
    cfg.scaling_compute_hw = 1;
    cfg.max_gpu_mem_per = 1e-6f;
    eng = open_tiny(&cfg);
    CHECK(eng != NULL, "cap engine open");
    if (!eng) {
        nvinfer_cfg_clear(&cfg);
        return;
    }
    buf = map_nv12(&info, &vf, 16, 16);
    CHECK(buf != NULL, "cap frame");
    if (buf) {
        batch = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_frame_width = 16;
        fm->source_frame_height = 16;
        nvds_add_frame_meta_to_batch(batch, fm);
        CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == FALSE,
              "max-gpu-mem-per refuses HIP alloc and hw=1 does not fall back");
        nvds_destroy_batch_meta(batch);
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(buf);
    }
    nvinfer_engine_close(eng);
    nvinfer_cfg_clear(&cfg);
}

int main(int argc, char **argv)
{
    void *so;
    gst_init(&argc, &argv);
    test_portable_keys_and_rejections();
    test_min_boxes_cluster();
    test_tensor_batch_squeeze_and_pool();
    test_mean_file();
    test_scaling_filter();
    so = open_remainder();
    if (so) {
        test_segmentation_transpose_and_meta(so);
        dlclose(so);
    }
    test_instance_mask();
    test_warmup_target_and_mem_cap();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    if (g_skipped)
        return 77;
    printf("nvinfer config remainder: ok\n");
    return 0;
}
