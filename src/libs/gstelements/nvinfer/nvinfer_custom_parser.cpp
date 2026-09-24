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

#include <dlfcn.h>
#include <string.h>

#include <gst/gst.h>

#include <vector>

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
        info.dataType = FLOAT;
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
    det.perClassPreclusterThreshold.assign(ncls, cfg ? cfg->precluster : 0.f);
    det.perClassPostclusterThreshold.assign(ncls, 0.f);

    try {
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
