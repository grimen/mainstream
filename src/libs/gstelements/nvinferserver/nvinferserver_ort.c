/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Optional ONNX Runtime backend. Compiled only when pkg-config finds
 * libonnxruntime / onnxruntime. Never TensorRT.
 */
#include "nvinferserver_ort.h"

#ifndef MAINSTREAM_HAVE_ORT

gboolean nvinferserver_ort_available(void)
{
    return FALSE;
}

NvInferServerOrt *nvinferserver_ort_open(const char *onnx)
{
    (void)onnx;
    return NULL;
}

void nvinferserver_ort_close(NvInferServerOrt *s)
{
    (void)s;
}

gboolean nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                               int32_t shape_len, const char *in_name, float **out, int64_t *oshape,
                               int32_t *oshape_len, size_t *nelem)
{
    (void)s;
    (void)in;
    (void)shape;
    (void)shape_len;
    (void)in_name;
    (void)out;
    (void)oshape;
    (void)oshape_len;
    (void)nelem;
    return FALSE;
}

#else

#include <onnxruntime_c_api.h>
#include <string.h>

struct NvInferServerOrt {
    const OrtApi *api;
    OrtEnv *env;
    OrtSessionOptions *opts;
    OrtSession *sess;
    OrtAllocator *alloc;
};

gboolean nvinferserver_ort_available(void)
{
    return TRUE;
}

static void ort_fail(NvInferServerOrt *s)
{
    nvinferserver_ort_close(s);
}

NvInferServerOrt *nvinferserver_ort_open(const char *onnx)
{
    NvInferServerOrt *s;
    const OrtApiBase *base;
    if (!onnx || !onnx[0])
        return NULL;
    base = OrtGetApiBase();
    if (!base || !base->GetApi)
        return NULL;
    s = g_new0(NvInferServerOrt, 1);
    s->api = base->GetApi(ORT_API_VERSION);
    if (!s->api)
        goto fail;
    if (s->api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "nvinferserver", &s->env) != NULL)
        goto fail;
    if (s->api->CreateSessionOptions(&s->opts) != NULL)
        goto fail;
    if (s->api->CreateSession(s->env, onnx, s->opts, &s->sess) != NULL)
        goto fail;
    if (s->api->GetAllocatorWithDefaultOptions(&s->alloc) != NULL)
        goto fail;
    return s;
fail:
    ort_fail(s);
    return NULL;
}

void nvinferserver_ort_close(NvInferServerOrt *s)
{
    if (!s)
        return;
    if (s->api) {
        if (s->sess)
            s->api->ReleaseSession(s->sess);
        if (s->opts)
            s->api->ReleaseSessionOptions(s->opts);
        if (s->env)
            s->api->ReleaseEnv(s->env);
    }
    g_free(s);
}

gboolean nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                               int32_t shape_len, const char *in_name, float **out, int64_t *oshape,
                               int32_t *oshape_len, size_t *nelem)
{
    OrtMemoryInfo *mi = NULL;
    OrtValue *input = NULL;
    OrtValue *output = NULL;
    size_t n = 1;
    int i;
    float *dst;
    const float *src = NULL;
    OrtStatus *st;
    if (!s || !s->api || !in || !shape || !out || !nelem)
        return FALSE;
    *out = NULL;
    *nelem = 0;
    if (oshape_len)
        *oshape_len = 0;
    for (i = 0; i < shape_len; i++)
        n *= shape[i] > 0 ? (size_t)shape[i] : 1;
    if (s->api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &mi) != NULL)
        return FALSE;
    st = s->api->CreateTensorWithDataAsOrtValue(mi, (void *)in, n * sizeof(float), shape, shape_len,
                                                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input);
    s->api->ReleaseMemoryInfo(mi);
    if (st) {
        s->api->ReleaseStatus(st);
        return FALSE;
    }
    {
        const char *in_names[1] = {in_name && in_name[0] ? in_name : "A"};
        const char *out_names[1] = {NULL};
        char *oname = NULL;
        if (s->api->SessionGetOutputName(s->sess, 0, s->alloc, &oname) == NULL && oname)
            out_names[0] = oname;
        else
            out_names[0] = "C";
        st = s->api->Run(s->sess, NULL, in_names, (const OrtValue *const *)&input, 1, out_names, 1,
                         &output);
        if (oname)
            s->alloc->Free(s->alloc, oname);
    }
    s->api->ReleaseValue(input);
    if (st) {
        s->api->ReleaseStatus(st);
        return FALSE;
    }
    if (s->api->GetTensorMutableData(output, (void **)&src) != NULL || !src) {
        s->api->ReleaseValue(output);
        return FALSE;
    }
    {
        OrtTensorTypeAndShapeInfo *info = NULL;
        size_t nd = 0;
        if (s->api->GetTensorTypeAndShape(output, &info) == NULL && info) {
            s->api->GetDimensionsCount(info, &nd);
            if (oshape && oshape_len && nd > 0) {
                int64_t dims[8];
                if (nd > 8)
                    nd = 8;
                s->api->GetDimensions(info, dims, nd);
                *oshape_len = (int32_t)nd;
                n = 1;
                for (i = 0; i < (int)nd; i++) {
                    oshape[i] = dims[i];
                    n *= dims[i] > 0 ? (size_t)dims[i] : 1;
                }
            }
            s->api->ReleaseTensorTypeAndShapeInfo(info);
        }
    }
    dst = g_malloc(n * sizeof(float));
    if (!dst) {
        s->api->ReleaseValue(output);
        return FALSE;
    }
    memcpy(dst, src, n * sizeof(float));
    s->api->ReleaseValue(output);
    *out = dst;
    *nelem = n;
    return TRUE;
}

#endif
