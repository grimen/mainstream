/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * C++ caller for DeepStream NvDsInferParseCustomFunc (extern "C" + std::vector).
 * nvinfer is mostly C; this TU constructs the frozen prototype and dlsym-calls
 * it. Missing lib/symbol → GST_ERROR, skip custom parse, never crash, never
 * silently fall back to the built-in YOLO decode (engine.c gates that).
 */
#include "nvinfer_custom_parser.h"

#include "nvinfer_custom_parse_abi.h"
#include "mainstream_yolo_gpu_abi.h"

#include <dlfcn.h>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string.h>

#include <gst/gst.h>

#include <vector>

/* External callbacks may use shared parser state. Layer construction, output
 * staging and metadata processing remain independently owned by each engine. */
static std::mutex bbox_callback_mutex;

gboolean nvinfer_custom_parser_open(const char *lib_path, const char *func_name, void **handle,
                                    void **func)
{
    void *h;
    void *sym;
    const char *err;

    if (handle)
        *handle = NULL;
    if (func)
        *func = NULL;
    if (!lib_path || !lib_path[0] || !func_name || !func_name[0] || !handle || !func)
        return FALSE;

    h = dlopen(lib_path, RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        GST_ERROR("nvinfer: dlopen(%s) failed: %s", lib_path, dlerror());
        return FALSE;
    }
    dlerror();
    sym = dlsym(h, func_name);
    err = dlerror();
    if (!sym || err) {
        GST_ERROR("nvinfer: dlsym(%s) in %s failed: %s", func_name, lib_path,
                  err ? err : "null symbol");
        dlclose(h);
        return FALSE;
    }
    *handle = h;
    *func = sym;
    return TRUE;
}

void nvinfer_custom_parser_close(void *handle)
{
    if (handle)
        dlclose(handle);
}

gboolean nvinfer_custom_parser_yolo_gpu(void *handle, void *func)
{
    if (!handle || !func)
        return FALSE;
    auto query = reinterpret_cast<MainstreamYoloGpuAbiQuery>(
        dlsym(handle, "mainstream_yolo_gpu_decode_abi"));
    if (!query)
        return FALSE;
    try {
        return query(func) == MAINSTREAM_YOLO_GPU_CHANNEL_MAJOR_V1;
    }
    catch (...) {
        return FALSE;
    }
}

gboolean nvinfer_custom_parse_bbox(void *func, const NvInferHostLayer *host, int n_layers,
                                   const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                   unsigned net_c, NvDsInferObjectDetectionInfo **out_objs,
                                   int *out_n)
{
    NvDsInferParseCustomFunc parse;
    std::vector<NvDsInferLayerInfo> layers;
    std::vector<NvDsInferObjectDetectionInfo> objs;
    NvDsInferNetworkInfo net{};
    NvDsInferParseDetectionParams det;
    unsigned ncls;
    bool ok = false;

    if (out_objs)
        *out_objs = NULL;
    if (out_n)
        *out_n = 0;
    if (!func || !out_objs || !out_n)
        return FALSE;

    parse = reinterpret_cast<NvDsInferParseCustomFunc>(func);
    if (n_layers < 0)
        n_layers = 0;
    layers.resize((size_t)n_layers);
    for (int i = 0; i < n_layers; i++) {
        NvDsInferLayerInfo &info = layers[(size_t)i];
        int nd;
        unsigned nelem = 1;
        memset(&info, 0, sizeof info);
        info.dataType = host ? (NvDsInferDataType)host[i].data_type : FLOAT;
        nd = host ? host[i].shape_len : 0;
        if (nd < 0)
            nd = 0;
        /* DS SplitFullDims: full shape [batch, ...] → per-sample inferDims.
         * d[0] is the batch; a 1-D output becomes {1}. */
        if (nd == 1) {
            info.inferDims.numDims = 1;
            info.inferDims.d[0] = 1;
        }
        else if (nd > 1) {
            int nsample = nd - 1;
            if (nsample > (int)NVDSINFER_MAX_DIMS)
                nsample = (int)NVDSINFER_MAX_DIMS;
            info.inferDims.numDims = (unsigned)nsample;
            for (int d = 0; d < nsample; d++) {
                unsigned v = 1;
                if (host[i].shape && host[i].shape[d + 1] > 0)
                    v = (unsigned)host[i].shape[d + 1];
                info.inferDims.d[d] = v;
                nelem *= v;
            }
        }
        info.inferDims.numElements = nd > 0 ? nelem : 0;
        info.bindingIndex = i;
        info.layerName = (host && host[i].name && host[i].name[0]) ? host[i].name : "output";
        info.buffer = host ? const_cast<void *>(host[i].data) : NULL;
        info.isInput = 0;
    }

    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;

    ncls = cfg && cfg->num_classes ? cfg->num_classes : 0;
    det.numClassesConfigured = ncls;
    det.perClassPreclusterThreshold.resize(ncls);
    for (unsigned c = 0; c < ncls; c++)
        det.perClassPreclusterThreshold[c] = nvinfer_cfg_precluster_for_class(cfg, (gint)c);
    det.perClassPostclusterThreshold.assign(ncls, 0.f);

    try {
        std::lock_guard<std::mutex> callback_lock(bbox_callback_mutex);
        ok = parse(layers, net, det, objs);
    }
    catch (...) {
        GST_ERROR("nvinfer: custom bbox parser threw; skip bbox decode");
        return FALSE;
    }
    if (!ok) {
        GST_ERROR("nvinfer: custom bbox parser returned false; skip bbox decode");
        return FALSE;
    }
    if (!objs.empty()) {
        *out_objs = g_new0(NvDsInferObjectDetectionInfo, (guint)objs.size());
        memcpy(*out_objs, objs.data(), objs.size() * sizeof(NvDsInferObjectDetectionInfo));
        *out_n = (int)objs.size();
    }
    return TRUE;
}

static gboolean classifier_integer_layer_name(const char *name)
{
    static const char *const names[] = {"idx",   "index",  "indices",   "token",    "tokens",
                                        "label", "labels", "outputstr", "output_id"};
    if (!name)
        return FALSE;
    for (const char *candidate : names) {
        if (g_ascii_strcasecmp(name, candidate) == 0)
            return TRUE;
    }
    return FALSE;
}

gboolean nvinfer_custom_parse_classifier(void *func, const NvInferHostLayer *host, int n_layers,
                                         const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                         unsigned net_c, NvInferClassifierAttr **out_attrs,
                                         int *out_n)
{
    if (out_attrs)
        *out_attrs = NULL;
    if (out_n)
        *out_n = 0;
    if (!func || !out_attrs || !out_n || n_layers < 0)
        return FALSE;

    std::vector<NvDsInferLayerInfo> layers((size_t)n_layers);
    std::vector<std::vector<int>> integer_layers((size_t)n_layers);
    for (int i = 0; i < n_layers; i++) {
        NvDsInferLayerInfo &info = layers[(size_t)i];
        memset(&info, 0, sizeof info);
        info.dataType = host ? (NvDsInferDataType)host[i].data_type : FLOAT;
        int nd = host ? host[i].shape_len : 0;
        unsigned nelem = 1;
        if (nd == 1) {
            info.inferDims.numDims = 1;
            info.inferDims.d[0] = 1;
        }
        else if (nd > 1) {
            int nsample = nd - 1;
            if (nsample > (int)NVDSINFER_MAX_DIMS)
                nsample = (int)NVDSINFER_MAX_DIMS;
            info.inferDims.numDims = (unsigned)nsample;
            for (int d = 0; d < nsample; d++) {
                unsigned v =
                    host[i].shape && host[i].shape[d + 1] > 0 ? (unsigned)host[i].shape[d + 1] : 1;
                info.inferDims.d[d] = v;
                nelem *= v;
            }
        }
        info.inferDims.numElements = nd > 0 ? nelem : 0;
        info.bindingIndex = i;
        info.layerName = host && host[i].name ? host[i].name : "output";
        info.buffer = host ? const_cast<void *>(host[i].data) : NULL;

        if (info.buffer && nelem >= 3 && info.dataType == FLOAT) {
            const float *values = static_cast<const float *>(info.buffer);
            bool discrete = false;
            bool integral = true;
            for (unsigned j = 0; j < nelem; j++) {
                if (!std::isfinite(values[j]) ||
                    std::fabs(values[j] - std::round(values[j])) > 1e-3f) {
                    integral = false;
                    break;
                }
                if (values[j] < 0.f || values[j] > 1.f)
                    discrete = true;
            }
            if (integral && discrete && classifier_integer_layer_name(info.layerName)) {
                integer_layers[(size_t)i].resize(nelem);
                for (unsigned j = 0; j < nelem; j++)
                    integer_layers[(size_t)i][j] = (int)std::lround(values[j]);
                info.dataType = INT32;
                info.buffer = integer_layers[(size_t)i].data();
            }
        }
    }
    NvDsInferNetworkInfo net{};
    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;
    std::vector<NvDsInferAttribute> attrs;
    std::string description;
    bool ok = false;
    try {
        ok = reinterpret_cast<NvDsInferClassiferParseCustomFunc>(func)(
            layers, net, cfg ? cfg->classifier_threshold : 0.f, attrs, description);
    }
    catch (...) {
        GST_ERROR("nvinfer: custom classifier parser threw");
    }
    if (!ok) {
        for (auto &attr : attrs)
            std::free(attr.attributeLabel);
        return FALSE;
    }
    if (!attrs.empty()) {
        *out_attrs = g_new0(NvInferClassifierAttr, attrs.size());
        *out_n = (int)attrs.size();
        for (size_t i = 0; i < attrs.size(); i++) {
            (*out_attrs)[i].index = attrs[i].attributeIndex;
            (*out_attrs)[i].value = attrs[i].attributeValue;
            (*out_attrs)[i].confidence = attrs[i].attributeConfidence;
            if (attrs[i].attributeLabel)
                g_strlcpy((*out_attrs)[i].label, attrs[i].attributeLabel, MAX_LABEL_SIZE);
            std::free(attrs[i].attributeLabel);
        }
    }
    return TRUE;
}

static void fill_one_layer(NvDsInferLayerInfo &info, const NvInferHostLayer *host, int index)
{
    int nd;
    unsigned nelem = 1;
    memset(&info, 0, sizeof info);
    info.dataType = host ? (NvDsInferDataType)host->data_type : FLOAT;
    nd = host ? host->shape_len : 0;
    if (nd < 0)
        nd = 0;
    if (nd == 1) {
        info.inferDims.numDims = 1;
        info.inferDims.d[0] = 1;
    }
    else if (nd > 1) {
        int nsample = nd - 1;
        if (nsample > (int)NVDSINFER_MAX_DIMS)
            nsample = (int)NVDSINFER_MAX_DIMS;
        info.inferDims.numDims = (unsigned)nsample;
        for (int d = 0; d < nsample; d++) {
            unsigned v = 1;
            if (host->shape && host->shape[d + 1] > 0)
                v = (unsigned)host->shape[d + 1];
            info.inferDims.d[d] = v;
            nelem *= v;
        }
    }
    info.inferDims.numElements = nd > 0 ? nelem : 0;
    info.bindingIndex = index;
    info.layerName = (host && host->name && host->name[0]) ? host->name : "output";
    info.buffer = host ? const_cast<void *>(host->data) : NULL;
    info.isInput = 0;
}

/* NHWC [N,H,W,C] or [H,W,C] → NCHW [N,C,H,W] so the .so always sees NCHW. */
static bool transpose_nhwc(const NvInferHostLayer *in, std::vector<float> *data,
                           std::vector<int64_t> *shape)
{
    int64_t N, H, W, C;
    const float *src;
    if (!in || !in->data || !in->shape || (in->shape_len != 3 && in->shape_len != 4))
        return false;
    if (in->shape_len == 4) {
        N = in->shape[0];
        H = in->shape[1];
        W = in->shape[2];
        C = in->shape[3];
    }
    else {
        N = 1;
        H = in->shape[0];
        W = in->shape[1];
        C = in->shape[2];
    }
    if (N <= 0 || H <= 0 || W <= 0 || C <= 0)
        return false;
    data->assign((size_t)N * (size_t)C * (size_t)H * (size_t)W, 0.f);
    src = static_cast<const float *>(in->data);
    for (int64_t n = 0; n < N; n++) {
        for (int64_t h = 0; h < H; h++) {
            for (int64_t w = 0; w < W; w++) {
                for (int64_t c = 0; c < C; c++) {
                    size_t sidx = in->shape_len == 4 ? (size_t)(((n * H + h) * W + w) * C + c)
                                                     : (size_t)((h * W + w) * C + c);
                    size_t didx = (size_t)(((n * C + c) * H + h) * W + w);
                    (*data)[didx] = src[sidx];
                }
            }
        }
    }
    shape->clear();
    shape->push_back(N);
    shape->push_back(C);
    shape->push_back(H);
    shape->push_back(W);
    return true;
}

gboolean nvinfer_custom_parse_segmentation(void *func, const NvInferHostLayer *host, int n_layers,
                                           const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                           unsigned net_c, int **class_map, float **prob_map,
                                           unsigned *out_classes, unsigned *out_width,
                                           unsigned *out_height)
{
    NvDsInferSemSegmentationParseCustomFunc parse;
    std::vector<NvDsInferLayerInfo> layers;
    std::vector<std::vector<float>> transposed;
    std::vector<std::vector<int64_t>> shapes;
    std::vector<NvInferHostLayer> viewed;
    NvDsInferNetworkInfo net{};
    unsigned classes;
    int *cmap = NULL;
    float *pmap = NULL;
    float *pmap_owned = NULL;
    bool ok = false;
    size_t map_n;

    if (class_map)
        *class_map = NULL;
    if (prob_map)
        *prob_map = NULL;
    if (out_classes)
        *out_classes = 0;
    if (out_width)
        *out_width = 0;
    if (out_height)
        *out_height = 0;
    if (!func || !class_map || !prob_map || !cfg || net_w == 0 || net_h == 0)
        return FALSE;

    parse = reinterpret_cast<NvDsInferSemSegmentationParseCustomFunc>(func);
    if (n_layers < 0)
        n_layers = 0;
    viewed.resize((size_t)n_layers);
    transposed.resize((size_t)n_layers);
    shapes.resize((size_t)n_layers);
    for (int i = 0; i < n_layers; i++) {
        viewed[(size_t)i] = host[i];
        if (cfg->segmentation_output_order == 1) {
            if (!transpose_nhwc(&host[i], &transposed[(size_t)i], &shapes[(size_t)i])) {
                GST_ERROR("nvinfer: segmentation-output-order=1 layer %d is not NHWC", i);
                return FALSE;
            }
            viewed[(size_t)i].data = transposed[(size_t)i].data();
            viewed[(size_t)i].shape = shapes[(size_t)i].data();
            viewed[(size_t)i].shape_len = 4;
        }
    }
    layers.resize((size_t)n_layers);
    for (int i = 0; i < n_layers; i++)
        fill_one_layer(layers[(size_t)i], &viewed[(size_t)i], i);

    classes = cfg->num_classes ? cfg->num_classes : 1;
    map_n = (size_t)net_w * (size_t)net_h;
    cmap = g_new0(int, map_n);
    pmap = g_new0(float, map_n *(size_t)classes);
    pmap_owned = pmap;
    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;
    try {
        ok = parse(layers, net, cfg->segmentation_threshold, classes, cmap, pmap);
    }
    catch (...) {
        GST_ERROR("nvinfer: custom segmentation parser threw");
        ok = false;
    }
    if (pmap != pmap_owned)
        g_free(pmap_owned);
    if (!ok) {
        g_free(cmap);
        g_free(pmap);
        return FALSE;
    }
    *class_map = cmap;
    *prob_map = pmap;
    if (out_classes)
        *out_classes = classes;
    if (out_width)
        *out_width = net_w;
    if (out_height)
        *out_height = net_h;
    return TRUE;
}

gboolean nvinfer_custom_parse_instance_mask(void *func, const NvInferHostLayer *host, int n_layers,
                                            const NvInferCfg *cfg, unsigned net_w, unsigned net_h,
                                            unsigned net_c, NvDsInferInstanceMaskInfo **out_objs,
                                            int *out_n)
{
    NvDsInferInstanceMaskParseCustomFunc parse;
    std::vector<NvDsInferLayerInfo> layers;
    std::vector<NvDsInferInstanceMaskInfo> objs;
    NvDsInferNetworkInfo net{};
    NvDsInferParseDetectionParams det;
    unsigned ncls;
    bool ok = false;

    if (out_objs)
        *out_objs = NULL;
    if (out_n)
        *out_n = 0;
    if (!func || !out_objs || !out_n)
        return FALSE;

    parse = reinterpret_cast<NvDsInferInstanceMaskParseCustomFunc>(func);
    if (n_layers < 0)
        n_layers = 0;
    layers.resize((size_t)n_layers);
    for (int i = 0; i < n_layers; i++)
        fill_one_layer(layers[(size_t)i], host ? &host[i] : NULL, i);

    net.width = net_w;
    net.height = net_h;
    net.channels = net_c;
    ncls = cfg && cfg->num_classes ? cfg->num_classes : 0;
    det.numClassesConfigured = ncls;
    det.perClassPreclusterThreshold.resize(ncls);
    for (unsigned c = 0; c < ncls; c++)
        det.perClassPreclusterThreshold[c] = nvinfer_cfg_precluster_for_class(cfg, (gint)c);
    det.perClassPostclusterThreshold.assign(ncls, 0.f);
    try {
        ok = parse(layers, net, det, objs);
    }
    catch (...) {
        GST_ERROR("nvinfer: custom instance-mask parser threw");
        return FALSE;
    }
    if (!ok) {
        for (auto &o : objs)
            std::free(o.mask);
        return FALSE;
    }
    if (!objs.empty()) {
        *out_objs = g_new0(NvDsInferInstanceMaskInfo, objs.size());
        memcpy(*out_objs, objs.data(), objs.size() * sizeof(NvDsInferInstanceMaskInfo));
        *out_n = (int)objs.size();
    }
    return TRUE;
}
