/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Runs tests/models/tiny_add.onnx through the shipped ORT MIGraphX EP.
 * HIP device 0 is selected with HIP_VISIBLE_DEVICES=0. Reference is host
 * A+B within abs tol 1e-4. Skip only when ORT or the EP cannot be loaded,
 * unless MAINSTREAM_REQUIRE_ORT_EP=1.
 */
#include "nvinferserver_ort.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>

#define NEL 192
#define TOL 1e-4

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s\n", msg);                                                     \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int require_ep(void)
{
    const char *r = getenv("MAINSTREAM_REQUIRE_ORT_EP");
    return r && strcmp(r, "1") == 0;
}

static void skip_or_fail(const char *why)
{
    if (require_ep()) {
        fprintf(stderr, "FAIL ORT MIGraphX EP required but unavailable: %s\n", why ? why : "");
        exit(1);
    }
    printf("SKIP ORT or MIGraphX EP unavailable: %s\n", why ? why : "");
    exit(0);
}

static void prepend_rocm_lib(void)
{
    const char *old = getenv("LD_LIBRARY_PATH");
    const char *rocm = "/opt/rocm/lib";
    char buf[4096];
    if (old && strstr(old, rocm))
        return;
    if (old && old[0])
        snprintf(buf, sizeof buf, "%s:%s", rocm, old);
    else
        snprintf(buf, sizeof buf, "%s", rocm);
    setenv("LD_LIBRARY_PATH", buf, 1);
}

static int finite_f(float x)
{
    return isfinite((double)x);
}

static int run_once(NvInferServerOrt *s, const float *a, const float *b, const int64_t *shape,
                    float **out, size_t *nelem)
{
    const char *names[2] = {"A", "B"};
    const float *inputs[2];
    const int64_t *shapes[2];
    int32_t lens[2] = {4, 4};
    int64_t osh[8];
    int32_t ond = 0;
    inputs[0] = a;
    inputs[1] = b;
    shapes[0] = shape;
    shapes[1] = shape;
    return nvinferserver_ort_run_named(s, names, inputs, shapes, lens, 2, out, osh, &ond, nelem) &&
           *out;
}

int main(int argc, char **argv)
{
    NvInferServerOrtEpOpts o;
    NvInferServerOrt *s = NULL;
    NvInferServerOrtEpResult res;
    const char *lib;
    const char *log;
    char model[4096];
    float A[NEL], B[NEL], ref[NEL];
    float *out1 = NULL;
    float *out2 = NULL;
    size_t n1 = 0, n2 = 0;
    double max_abs = 0.0;
    double max_run = 0.0;
    int i;
    int64_t shape[4] = {1, 3, 8, 8};

    gst_init(&argc, &argv);
    setenv("HIP_VISIBLE_DEVICES", "0", 1);
    prepend_rocm_lib();

    lib = getenv("MAINSTREAM_ORT_LIB");
    if (!lib || !lib[0])
        lib = MAINSTREAM_ORT_LIB_DEFAULT;

    snprintf(model, sizeof model, "%s/tests/models/tiny_add.onnx", NVINFERSERVER_REPO_ROOT);
    memset(&o, 0, sizeof o);
    o.onnx_path = model;
    o.device_id = 0;
    o.fallback_native = 0;
    o.disable_cpu_fallback = 1;
    o.lib_path = (lib && lib[0]) ? lib : NULL;

    res = nvinferserver_ort_open_ep(&o, &s);
    if (res == NVINFERSERVER_ORT_EP_MISSING)
        skip_or_fail(nvinferserver_ort_last_error());
    if (res != NVINFERSERVER_ORT_EP_OK || !s) {
        const char *err = nvinferserver_ort_last_error();
        if (err && (strstr(err, "dlopen") || strstr(err, "OrtGetApiBase") ||
                    strstr(err, "symbol missing")))
            skip_or_fail(err);
        fprintf(stderr, "FAIL open_ep %d: %s\n", (int)res, err ? err : "");
        return 1;
    }

    for (i = 0; i < NEL; i++) {
        A[i] = (float)((i % 17) - 8) * 0.25f;
        B[i] = (float)((i % 13) - 6) * 0.5f;
        ref[i] = A[i] + B[i];
    }
    if (!run_once(s, A, B, shape, &out1, &n1) || !run_once(s, A, B, shape, &out2, &n2)) {
        fprintf(stderr, "FAIL run: %s\n", nvinferserver_ort_last_error());
        nvinferserver_ort_close(s);
        g_free(out1);
        g_free(out2);
        return 1;
    }
    CHECK(n1 == NEL && n2 == NEL, "output element count");
    CHECK(nvinferserver_ort_ep_selected(s) == 1, "EP selected");
    CHECK(nvinferserver_ort_ep_device_id(s) == 0, "device id 0");
    CHECK(nvinferserver_ort_ep_run_count(s) >= 2, "two shipped runs");
    log = nvinferserver_ort_ep_log(s);
    CHECK(log && strstr(log, "MIGraphXExecutionProvider") && strstr(log, "placed on"),
          "ORT placed nodes on MIGraphXExecutionProvider");
    CHECK(strstr(nvinferserver_ort_ep_providers(s), "MIGraphXExecutionProvider") != NULL,
          "provider list names MIGraphXExecutionProvider");
    for (i = 0; i < NEL; i++) {
        double d1, d2;
        CHECK(finite_f(out1[i]) && finite_f(out2[i]), "finite output");
        d1 = fabs((double)out1[i] - (double)ref[i]);
        d2 = fabs((double)out1[i] - (double)out2[i]);
        if (d1 > max_abs)
            max_abs = d1;
        if (d2 > max_run)
            max_run = d2;
    }
    CHECK(max_abs <= TOL, "A+B within 1e-4");
    CHECK(max_run <= TOL, "two runs agree");

    printf("ort_version %s\n", nvinferserver_ort_runtime_version());
    printf("providers %s\n", nvinferserver_ort_ep_providers(s));
    printf("ep_selected %d run_count %llu device_id %d\n", nvinferserver_ort_ep_selected(s),
           (unsigned long long)nvinferserver_ort_ep_run_count(s), nvinferserver_ort_ep_device_id(s));
    printf("nelem %zu max_abs %g max_run_delta %g tol %g\n", n1, max_abs, max_run, TOL);
    printf("out0 %g ref0 %g out_last %g ref_last %g\n", (double)out1[0], (double)ref[0],
           (double)out1[NEL - 1], (double)ref[NEL - 1]);
    printf("ep_log:\n%s\n", log ? log : "");
    printf("finite_outputs 1\n");

    g_free(out1);
    g_free(out2);
    nvinferserver_ort_close(s);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    return 0;
}
