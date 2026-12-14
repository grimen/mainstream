/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The IInferCustomProcessor boundary of the two Triton sample schedulers
 * (nvinferserver_yolo, nvinferserver_ensemble), driven with a test-only
 * custom processor (probe_processor.cpp) and a test-only TRITONBACKEND
 * library (standin_triton_backend.cc).
 *
 * Contract inputs:
 *   - includes/nvdsinferserver/infer_custom_process.h: a processor may fail
 *     CreateInferServerCustomProcess (NULL), extraInputProcess or
 *     inferenceDone; each failure fails the batch.
 *   - infer_ioptions.h / infer_datatypes.h and the open reference
 *     implementation infer_options.h (BufOptions): the probe checks the
 *     IOptions, IBatchBuffer and IBatchArray handed to it and reports each
 *     broken rule.
 *   - The TRITONBACKEND entry points: an error from initialize or execute, or
 *     a request left without its count, fails the batch. The caller owns a
 *     returned TRITONSERVER_Error and releases it with TRITONSERVER_ErrorDelete
 *     (tritonserver.h; nvdsinferserver CHECK_TRTIS_ERR_W_ACTION).
 *   - Secondary mode batches every object; objects of one frame repeat that
 *     frame's stream id (gstnvinferserver_impl.cpp addBatchOptions). The
 *     processor's STREAM_ID tensor goes to the backend as is.
 *   - A model that fails to load leaves the loaded one in use and frees what
 *     the failed load created (gstnvinfer_impl.cpp DsNvInferImpl::loadModel);
 *     a replaced model is freed. provider_create/provider_destroy are
 *     wrapped to count live contexts. A custom processor library that does
 *     not load, or whose CreateInferServerCustomProcess fails, is closed
 *     again; a replaced processor is deleted and its library closed
 *     (nvdsinferserver infer_extra_processor.cpp initCustomProcessor deletes
 *     the processor before its DlLibHandle dlcloses; infer_utils.cpp
 *     DlLibHandle). dlopen/dlclose are wrapped to count library references.
 *   - OPTION_NVDS_SREAM_IDS holds each entry's frameMeta->pad_index
 *     (gstnvinferserver_impl.cpp addBatchOptions), not source_id.
 *   - NvDsBatchMeta lists arrive from upstream elements and may hold NULL
 *     entries; a NULL entry is skipped, the rest of the batch still runs.
 *   - provider.h: provider_create rejects a model path or cache dir of 512
 *     bytes or more; outputs come back as the MIGraphX graph produced them.
 *   - A backend whose initialization fails part way is unloaded the way
 *     Triton core unloads it: every object whose initialize was called gets
 *     its finalize, the one whose initialize failed included, instances
 *     before the model and the model before the backend (triton core
 *     backend_model_instance.cc ~TritonModelInstance, backend_model.cc
 *     ~TritonModel, backend_manager.cc ~TritonBackend call the fini entry
 *     point whenever the backend has one). The finalize entry points are
 *     optional (tritonbackend.h); dlsym is wrapped to hide them.
 *   - Output tensors left in device memory need HIP. Without the HIP runtime
 *     library the copy fails and so does the batch.
 *   - nvinferserver_{yolo,ensemble}_transform return gboolean to C callers: an
 *     exception thrown by the processor, or a failed allocation (sweep over
 *     every operator new of one batch, alloc_fault.cpp), returns FALSE.
 *
 * The MIGraphX C API is mock_mgx.c; dlopen is wrapped (-Wl,--wrap=dlopen) only
 * to hide libamdhip64 around the device-output runs.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "alloc_fault.h"
#include "join_fault.h"
#include "gstnvdsmeta.h"
#include "mock_mgx.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"
#include "nvinferserver_ensemble.h"
#include "nvinferserver_yolo.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define ENSEMBLE_DIR NVINFERSERVER_REPO_ROOT "/src/apps/sample_apps/TritonBackendEnsemble"
#define YOLO_DIR NVINFERSERVER_REPO_ROOT "/src/apps/sample_apps/TritonOnnxYolo"
#define FIXTURES NVINFERSERVER_REPO_ROOT "/tests/fixtures"

/* ---- dlopen: hide the HIP runtime on request ----------------------------- */

void *__real_dlopen(const char *file, int mode);
int __real_dlclose(void *handle);
void *__wrap_dlopen(const char *file, int mode);

static int g_hide_hip;
static int g_stub_hip_d2h;
static int g_stub_hip_sentinel;

static int stub_hip_memcpy(void *dst, const void *src, size_t bytes, int kind)
{
    (void)kind;
    if (!dst || !src)
        return -1;
    memcpy(dst, src, bytes);
    return 0;
}

/* ---- provider contexts: count the live ones ------------------------------ */

ProviderStatus __real_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                      ProviderCtx **out);
ProviderStatus __wrap_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                      ProviderCtx **out);
ProviderStatus __real_provider_destroy(ProviderCtx *ctx);
ProviderStatus __wrap_provider_destroy(ProviderCtx *ctx);

static int g_live_ctx;

ProviderStatus __wrap_provider_create(const ProviderConfig *cfg, ProviderKind kind,
                                      ProviderCtx **out)
{
    ProviderStatus st = __real_provider_create(cfg, kind, out);
    if (st == NV_PROV_OK && out && *out)
        g_live_ctx++;
    return st;
}

ProviderStatus __wrap_provider_destroy(ProviderCtx *ctx)
{
    ProviderStatus st = __real_provider_destroy(ctx);
    if (st == NV_PROV_OK)
        g_live_ctx--;
    return st;
}

/* TRITONSERVER_Error objects the stand-in backend handed out and nobody
 * deleted yet. */
static int standin_live_errors(void)
{
    void *so = __real_dlopen(NVINFERSERVER_STANDIN_BACKEND, RTLD_NOW | RTLD_NOLOAD);
    int (*live)(void) = so ? (int (*)(void))dlsym(so, "standin_live_errors") : NULL;
    int n = live ? live() : -1;
    if (so)
        __real_dlclose(so);
    return n;
}

int __wrap_dlclose(void *handle);

/* dlsym: hide the optional TRITONBACKEND_*Finalize entry points on request. */
void *__real_dlsym(void *handle, const char *name);
void *__wrap_dlsym(void *handle, const char *name);
static int g_hide_finalize;

void *__wrap_dlsym(void *handle, const char *name)
{
    if (g_stub_hip_d2h && handle == &g_stub_hip_sentinel && name && strcmp(name, "hipMemcpy") == 0)
        return (void *)(uintptr_t)stub_hip_memcpy;
    if (g_hide_finalize && name && strncmp(name, "TRITONBACKEND_", 14) == 0 &&
        strstr(name, "Finalize"))
        return NULL;
    return __real_dlsym(handle, name);
}

static void *standin_sym(const char *name)
{
    void *so = __real_dlopen(NVINFERSERVER_STANDIN_BACKEND, RTLD_NOW | RTLD_NOLOAD);
    void *sym = so ? __real_dlsym(so, name) : NULL;
    if (so)
        __real_dlclose(so);
    return sym;
}

static int standin_live_states(void)
{
    int (*live)(void) = (int (*)(void))standin_sym("standin_live_states");
    return live ? live() : -1;
}

static const char *standin_fini_log(void)
{
    const char *(*log)(void) = (const char *(*)(void))standin_sym("standin_fini_log");
    return log ? log() : "?";
}

static void standin_reset(void)
{
    void (*reset)(void) = (void (*)(void))standin_sym("standin_reset");
    if (reset)
        reset();
}

/* References opened through the wrapped dlopen and not closed yet. */
static struct {
    void *handle;
    int refs;
} g_dl[32];

void *__wrap_dlopen(const char *file, int mode)
{
    void *h;
    if (g_stub_hip_d2h && file && strstr(file, "libamdhip64"))
        return &g_stub_hip_sentinel;
    if (g_hide_hip && file && strstr(file, "libamdhip64"))
        return NULL;
    h = __real_dlopen(file, mode);
    if (h && !(mode & RTLD_NOLOAD)) {
        size_t i, free_slot = G_N_ELEMENTS(g_dl);
        for (i = 0; i < G_N_ELEMENTS(g_dl); i++) {
            if (g_dl[i].handle == h)
                break;
            if (!g_dl[i].handle && free_slot == G_N_ELEMENTS(g_dl))
                free_slot = i;
        }
        if (i == G_N_ELEMENTS(g_dl))
            i = free_slot;
        if (i < G_N_ELEMENTS(g_dl)) {
            g_dl[i].handle = h;
            g_dl[i].refs++;
        }
    }
    return h;
}

int __wrap_dlclose(void *handle)
{
    for (size_t i = 0; i < G_N_ELEMENTS(g_dl); i++) {
        if (handle && g_dl[i].handle == handle)
            g_dl[i].refs--;
    }
    return __real_dlclose(handle);
}

/* Open references to the library at path (0 if it is not loaded). */
static int dl_refs(const char *path)
{
    void *h = __real_dlopen(path, RTLD_NOW | RTLD_NOLOAD);
    int refs = 0;
    if (!h)
        return 0;
    for (size_t i = 0; i < G_N_ELEMENTS(g_dl); i++) {
        if (g_dl[i].handle == h)
            refs = g_dl[i].refs;
    }
    __real_dlclose(h);
    return refs;
}

/* Probe processors created and not yet deleted. */
static int live_processors(void)
{
    void *h = __real_dlopen(NVINFERSERVER_PROBE_PROCESSOR, RTLD_NOW | RTLD_NOLOAD);
    int (*live)(void) = h ? (int (*)(void))dlsym(h, "probe_live_processors") : NULL;
    int n = live ? live() : 0;
    if (h)
        __real_dlclose(h);
    return n;
}

/* ---- Graphs behind the MIGraphX boundary -------------------------------- */

enum {
    M_OK = 0,
    M_RANK3,    /* primary outputs [C,H,W] */
    M_RANK1,    /* primary outputs [C] */
    M_NARROW,   /* bbox carries fewer channels than coverage classes */
    M_NULL,     /* first output has no data pointer */
    M_ZERO_DIM, /* first output has a zero dimension */
    M_DEVICE,   /* outputs left in device memory */
    M_RENAMED,  /* primary outputs under other names */
};

static int g_mode;

static void set_out(MockOut *o, const char *name, const void *data, int32_t nd, int64_t d0,
                    int64_t d1, int64_t d2, int64_t d3)
{
    o->name = name;
    o->data = data;
    o->shape_len = nd;
    o->shape[0] = d0;
    o->shape[1] = d1;
    o->shape[2] = d2;
    o->shape[3] = d3;
    o->device = g_mode == M_DEVICE;
}

static int primary_graph(MockOut *outs, int32_t *n_out)
{
    /* Class 0 (and class 1 for M_NARROW) coverage 0.90; box cx,cy,w,h = 0.5. */
    static float cov[4];
    static float bbox[16];
    const char *cov_name = g_mode == M_RENAMED ? "coverage" : "output_cov/Sigmoid:0";
    const char *box_name = g_mode == M_RENAMED ? "boxes" : "output_bbox/BiasAdd:0";
    for (int i = 0; i < 4; i++)
        cov[i] = i == 0 || (g_mode == M_NARROW && i == 1) ? 0.90f : 0.01f;
    for (int i = 0; i < 16; i++)
        bbox[i] = 0.5f;
    if (g_mode == M_RANK3) {
        set_out(&outs[0], cov_name, cov, 3, 4, 1, 1, 0);
        set_out(&outs[1], box_name, bbox, 3, 16, 1, 1, 0);
    }
    else if (g_mode == M_RANK1) {
        set_out(&outs[0], cov_name, cov, 1, 4, 0, 0, 0);
        set_out(&outs[1], box_name, bbox, 1, 16, 0, 0, 0);
    }
    else if (g_mode == M_NARROW) {
        set_out(&outs[0], cov_name, cov, 4, 1, 4, 1, 1);
        set_out(&outs[1], box_name, bbox, 4, 1, 4, 1, 1);
    }
    else {
        set_out(&outs[0], cov_name, g_mode == M_NULL ? NULL : cov, 4, 1, 4, 1, 1);
        set_out(&outs[1], box_name, bbox, 4, 1, 16, 1, 1);
    }
    *n_out = 2;
    return 0;
}

static int classifier_graph(int classes, MockOut *outs, int32_t *n_out)
{
    static float make[20];
    static float type[6];
    float *p = classes == 20 ? make : type;
    for (int i = 0; i < classes; i++)
        p[i] = i == 0 ? 0.80f : 0.01f;
    set_out(&outs[0], "predictions/Softmax:0", p, 2, 1, classes, 0, 0);
    *n_out = 1;
    return 0;
}

static int yolo_graph(MockOut *outs, int32_t *n_out)
{
    static float boxes[8] = {115, 80, 175, 160, 160, 40, 205, 100};
    static float scores[80 * 2];
    static int32_t indices[6] = {0, 0, 0, 0, 2, 1};
    set_out(&outs[0], "yolonms_layer_1/ExpandDims_1:0", g_mode == M_NULL ? NULL : boxes, 3, 1,
            g_mode == M_ZERO_DIM ? 0 : 2, 4, 0);
    set_out(&outs[1], "yolonms_layer_1/ExpandDims_3:0", scores, 3, 1, 80, 2, 0);
    set_out(&outs[2], "yolonms_layer_1/concat_2:0", indices, 2, 2, 3, 0, 0);
    *n_out = 3;
    return 0;
}

static int graph(const char *model, const ProviderTensor *in, int32_t n_in, MockOut *outs,
                 int32_t *n_out)
{
    (void)in;
    (void)n_in;
    if (strcmp(model, "primary.onnx") == 0)
        return primary_graph(outs, n_out);
    if (strcmp(model, "vehicle_make.onnx") == 0)
        return classifier_graph(20, outs, n_out);
    if (strcmp(model, "vehicle_type.onnx") == 0)
        return classifier_graph(6, outs, n_out);
    if (strcmp(model, "yolov3-10.onnx") == 0)
        return yolo_graph(outs, n_out);
    return -1;
}

/* ---- Probe report -------------------------------------------------------- */

static char g_report[256];

static void report_reset(void)
{
    unlink(g_report);
}

/* Every probe rule held, and both callbacks ran. */
static void expect_clean_report(const char *tag)
{
    gchar *text = NULL;
    if (!g_file_get_contents(g_report, &text, NULL, NULL)) {
        CHECK(FALSE, tag);
        return;
    }
    CHECK(strstr(text, "RAN extra\n") != NULL, "extraInputProcess ran");
    CHECK(strstr(text, "RAN done\n") != NULL, "inferenceDone ran");
    gchar **lines = g_strsplit(text, "\n", -1);
    for (gchar **it = lines; *it; it++) {
        if (g_str_has_prefix(*it, "FAIL ")) {
            fprintf(stderr, "%s: probe %s\n", tag, *it);
            g_fail++;
        }
    }
    g_strfreev(lines);
    g_free(text);
}

/* Fail each allocation of one batch in turn: every one fails the batch, and
 * the first run past the last allocation succeeds again. */
static void sweep_allocations(const char *tag, gboolean (*run)(void))
{
    unsigned failed = 0;
    for (unsigned nth = 1; nth < 100000; nth++) {
        alloc_fault_arm(nth);
        gboolean ok = run();
        if (!alloc_fault_disarm()) {
            CHECK(ok, tag);
            CHECK(failed > 0, "the batch allocates");
            return;
        }
        failed++;
        if (ok) {
            fprintf(stderr, "%s: allocation %u failed but the batch succeeded\n", tag, nth);
            g_fail++;
        }
    }
    CHECK(FALSE, "allocation sweep ends");
}

/* ---- Meta helpers ------------------------------------------------------- */

static NvDsBatchMeta *batch_with_frames(guint n, guint w, guint h)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_id = i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        fm->source_frame_width = (gint)w;
        fm->source_frame_height = (gint)h;
        nvds_add_frame_meta_to_batch(batch, fm);
    }
    return batch;
}

static NvDsFrameMeta *frame_at(NvDsBatchMeta *batch, guint idx)
{
    GList *l = g_list_nth(batch->frame_meta_list, idx);
    return l ? (NvDsFrameMeta *)l->data : NULL;
}

static guint obj_count(NvDsFrameMeta *fm)
{
    guint n = 0;
    for (GList *o = fm ? fm->obj_meta_list : NULL; o; o = o->next)
        n += o->data != NULL;
    return n;
}

static NvDsObjectMeta *add_obj(NvDsBatchMeta *batch, NvDsFrameMeta *fm, gint gie, gint cls, float w,
                               float h)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = gie;
    obj->class_id = cls;
    obj->rect_params.width = w;
    obj->rect_params.height = h;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
    return obj;
}

static gboolean parse_cfg(NvInferServerCfg *cfg, const char *path)
{
    nvinferserver_cfg_init(cfg);
    return nvinferserver_cfg_parse(cfg, path, NULL);
}

/* ---- YOLO --------------------------------------------------------------- */

static gboolean yolo_run(const NvInferServerCfg *cfg, const char *cfg_path, int mode)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(1, 640, 480);
    gboolean ok;
    g_mode = mode;
    ok = nvinferserver_yolo_transform(cfg, cfg_path, buf, batch, 640, 480);
    g_mode = M_OK;
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    return ok;
}

static NvInferServerCfg g_yolo_cfg;
static char g_yolo_cfg_path[512];

static gboolean yolo_ok_run(void)
{
    return yolo_run(&g_yolo_cfg, g_yolo_cfg_path, M_OK);
}

static void test_yolo(void)
{
    char dir[] = "/tmp/nvinferserver-probe-yolo-XXXXXX";
    char p[512];
    char cfg_path[512];
    char long_cache[700];
    NvInferServerCfg cfg;

    CHECK(parse_cfg(&cfg, YOLO_DIR "/config_triton_inferserver_primary_yolov3_onnx_custom.txt"),
          "parse upstream yolov3 config");
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1", dir);
    g_mkdir_with_parents(p, 0755);
    snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx", dir);
    CHECK(symlink(FIXTURES "/triton_yolo/yolov3-10.onnx", p) == 0, "link model");
    snprintf(p, sizeof p, "%s/nvdsinferserver_custom_impl_yolo", dir);
    g_mkdir_with_parents(p, 0755);
    snprintf(p, sizeof p, "%s/nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so",
             dir);
    CHECK(symlink(NVINFERSERVER_PROBE_PROCESSOR, p) == 0, "link probe processor");
    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", dir);

    /* A cache dir the provider rejects: no session. */
    memset(long_cache, 'c', sizeof long_cache - 1);
    long_cache[0] = '/';
    long_cache[sizeof long_cache - 1] = '\0';
    setenv("MAINSTREAM_MXR_CACHE", long_cache, 1);
    CHECK(!yolo_run(&cfg, cfg_path, M_OK), "yolo with a cache dir the provider rejects fails");
    unsetenv("MAINSTREAM_MXR_CACHE");

    setenv("PROBE_CREATE", "null", 1);
    CHECK(!yolo_run(&cfg, cfg_path, M_OK), "yolo: CreateInferServerCustomProcess NULL fails");
    unsetenv("PROBE_CREATE");

    /* A NULL frame entry from upstream is skipped; the real frame runs and the
     * probe finds every interface rule held. */
    {
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = batch_with_frames(1, 640, 480);
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
        report_reset();
        CHECK(nvinferserver_yolo_transform(&cfg, cfg_path, buf, batch, 640, 480),
              "yolo skips a NULL frame entry");
        batch->frame_meta_list = g_list_remove(batch->frame_meta_list, NULL);
        expect_clean_report("yolo");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }

    setenv("PROBE_EXTRA", "fail", 1);
    CHECK(!yolo_run(&cfg, cfg_path, M_OK), "yolo: extraInputProcess failure fails");
    setenv("PROBE_EXTRA", "throw", 1);
    CHECK(!yolo_run(&cfg, cfg_path, M_OK), "yolo: a throwing extraInputProcess fails the batch");
    unsetenv("PROBE_EXTRA");
    g_yolo_cfg = cfg;
    g_strlcpy(g_yolo_cfg_path, cfg_path, sizeof g_yolo_cfg_path);
    sweep_allocations("yolo allocation sweep", yolo_ok_run);
    setenv("PROBE_DONE", "fail", 1);
    CHECK(!yolo_run(&cfg, cfg_path, M_OK), "yolo: inferenceDone failure fails");
    unsetenv("PROBE_DONE");

    CHECK(!yolo_run(&cfg, cfg_path, M_NULL), "yolo: output without data fails");
    CHECK(!yolo_run(&cfg, cfg_path, M_ZERO_DIM), "yolo: output with a zero dimension fails");
    g_hide_hip = 1;
    CHECK(!yolo_run(&cfg, cfg_path, M_DEVICE), "yolo: device output without the HIP runtime fails");
    g_hide_hip = 0;
}

static void make_yolo_dir(char *dir, const char *model_target, const char *processor)
{
    char p[512];
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(p, 512, "%s/triton_model_repo/yolov3-10_onnx/1", dir);
    g_mkdir_with_parents(p, 0755);
    snprintf(p, 512, "%s/triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx", dir);
    CHECK(symlink(model_target, p) == 0, "link model");
    snprintf(p, 512, "%s/nvdsinferserver_custom_impl_yolo", dir);
    g_mkdir_with_parents(p, 0755);
    snprintf(p, 512, "%s/nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so", dir);
    CHECK(symlink(processor, p) == 0, "link processor");
}

/* The text of the probe report, or "" (static). */
static const char *report_text(void)
{
    static char text[4096];
    gchar *got = NULL;
    text[0] = 0;
    if (g_file_get_contents(g_report, &got, NULL, NULL))
        g_strlcpy(text, got, sizeof text);
    g_free(got);
    return text;
}

/* Switching models: a model that does not load leaves the loaded one in use
 * and frees its own context; a model that loads replaces and frees the old. */
static void test_yolo_switch(void)
{
    char good[] = "/tmp/nvinferserver-probe-yolo-good-XXXXXX";
    char bad[] = "/tmp/nvinferserver-probe-yolo-bad-XXXXXX";
    char other[] = "/tmp/nvinferserver-probe-yolo-other-XXXXXX";
    char good_cfg[512], bad_cfg[512], other_cfg[512];
    NvInferServerCfg cfg;
    int live;

    CHECK(parse_cfg(&cfg, YOLO_DIR "/config_triton_inferserver_primary_yolov3_onnx_custom.txt"),
          "parse upstream yolov3 config");
    make_yolo_dir(good, FIXTURES "/triton_yolo/yolov3-10.onnx", NVINFERSERVER_PROBE_PROCESSOR);
    make_yolo_dir(bad, "/no/such/yolov3-10.onnx", NVINFERSERVER_PROBE_PROCESSOR);
    make_yolo_dir(other, FIXTURES "/triton_yolo/yolov3-10.onnx", NVINFERSERVER_PROBE_PROCESSOR);
    snprintf(good_cfg, sizeof good_cfg, "%s/config.txt", good);
    snprintf(bad_cfg, sizeof bad_cfg, "%s/config.txt", bad);
    snprintf(other_cfg, sizeof other_cfg, "%s/config.txt", other);

    CHECK(yolo_run(&cfg, good_cfg, M_OK), "yolo loads the first model");
    live = g_live_ctx;
    CHECK(!yolo_run(&cfg, bad_cfg, M_OK), "yolo: a model that does not compile fails");
    CHECK(g_live_ctx == live, "the failed model's context is destroyed");
    CHECK(yolo_run(&cfg, good_cfg, M_OK), "the loaded model still runs after a failed switch");
    CHECK(g_live_ctx == live, "the loaded model is not reloaded");
    CHECK(yolo_run(&cfg, other_cfg, M_OK), "yolo switches to another model");
    CHECK(g_live_ctx == live, "the replaced model's context is destroyed");
}

/* Switching processor libraries: one that does not load is closed again and
 * the loaded processor stays in use; one that loads replaces the old
 * processor, which is deleted and its library closed. */
static void test_yolo_processor_switch(void)
{
    char good[] = "/tmp/nvinferserver-probe-yproc-good-XXXXXX";
    char nosym[] = "/tmp/nvinferserver-probe-yproc-nosym-XXXXXX";
    char null[] = "/tmp/nvinferserver-probe-yproc-null-XXXXXX";
    char other[] = "/tmp/nvinferserver-probe-yproc-other-XXXXXX";
    char good_cfg[512], nosym_cfg[512], null_cfg[512], other_cfg[512];
    const char *model = FIXTURES "/triton_yolo/yolov3-10.onnx";
    NvInferServerCfg cfg;
    int procs, probe_refs, standin_refs;

    CHECK(parse_cfg(&cfg, YOLO_DIR "/config_triton_inferserver_primary_yolov3_onnx_custom.txt"),
          "parse upstream yolov3 config");
    make_yolo_dir(good, model, NVINFERSERVER_PROBE_PROCESSOR);
    make_yolo_dir(nosym, model, NVINFERSERVER_STANDIN_BACKEND);
    make_yolo_dir(null, model, NVINFERSERVER_PROBE_PROCESSOR);
    make_yolo_dir(other, model, NVINFERSERVER_PROBE_PROCESSOR);
    snprintf(good_cfg, sizeof good_cfg, "%s/config.txt", good);
    snprintf(nosym_cfg, sizeof nosym_cfg, "%s/config.txt", nosym);
    snprintf(null_cfg, sizeof null_cfg, "%s/config.txt", null);
    snprintf(other_cfg, sizeof other_cfg, "%s/config.txt", other);

    CHECK(yolo_run(&cfg, good_cfg, M_OK), "yolo loads the first processor");
    procs = live_processors();
    probe_refs = dl_refs(NVINFERSERVER_PROBE_PROCESSOR);
    standin_refs = dl_refs(NVINFERSERVER_STANDIN_BACKEND);
    CHECK(procs == 1 && probe_refs == 1, "one processor, one library reference");
    CHECK(!yolo_run(&cfg, nosym_cfg, M_OK),
          "yolo: a library without CreateInferServerCustomProcess fails");
    CHECK(dl_refs(NVINFERSERVER_STANDIN_BACKEND) == standin_refs,
          "the library without the factory is closed again");
    CHECK(yolo_run(&cfg, good_cfg, M_OK), "the loaded processor still runs");
    setenv("PROBE_CREATE", "null", 1);
    CHECK(!yolo_run(&cfg, null_cfg, M_OK), "yolo: a factory that returns NULL fails");
    unsetenv("PROBE_CREATE");
    CHECK(dl_refs(NVINFERSERVER_PROBE_PROCESSOR) == probe_refs,
          "the library whose factory failed is closed again");
    CHECK(live_processors() == procs, "the loaded processor is kept");
    CHECK(yolo_run(&cfg, other_cfg, M_OK), "yolo switches to another processor");
    CHECK(live_processors() == procs, "the replaced processor is deleted");
    CHECK(dl_refs(NVINFERSERVER_PROBE_PROCESSOR) == probe_refs,
          "the replaced processor's library reference is closed");

    /* OPTION_NVDS_SREAM_IDS is the frame's pad_index. */
    {
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = batch_with_frames(1, 640, 480);
        frame_at(batch, 0)->pad_index = 5;
        report_reset();
        CHECK(nvinferserver_yolo_transform(&cfg, other_cfg, buf, batch, 640, 480), "yolo runs");
        CHECK(strstr(report_text(), "STREAM_IDS 5\n") != NULL,
              "yolo: stream id is the frame's pad_index");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
}

/* ---- Ensemble: Primary_Detector ---------------------------------------- */

static gboolean primary_run(const NvInferServerCfg *cfg, int mode, guint *objs)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(1, 1920, 1080);
    gboolean ok;
    g_mode = mode;
    ok = nvinferserver_ensemble_transform(cfg, ENSEMBLE_DIR "/config_infer_primary.txt", buf, batch,
                                          1920, 1080);
    g_mode = M_OK;
    if (objs)
        *objs = obj_count(frame_at(batch, 0));
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    return ok;
}

static void test_primary(void)
{
    char long_model[700];
    NvInferServerCfg cfg;
    guint objs = 0;
    CHECK(parse_cfg(&cfg, ENSEMBLE_DIR "/config_infer_primary.txt"),
          "parse config_infer_primary.txt");

    memset(long_model, 'm', sizeof long_model - 1);
    long_model[0] = '/';
    long_model[sizeof long_model - 1] = '\0';
    setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", long_model, 1);
    CHECK(!primary_run(&cfg, M_OK, NULL), "primary with a model path the provider rejects fails");
    {
        int live = g_live_ctx;
        setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", "/no/such/primary.onnx", 1);
        CHECK(!primary_run(&cfg, M_OK, NULL), "primary with a model that does not compile fails");
        CHECK(g_live_ctx == live, "the failed primary context is destroyed");
        setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", FIXTURES "/triton_ensemble/primary.onnx", 1);
        CHECK(primary_run(&cfg, M_OK, NULL), "primary loads after a failed load");
        CHECK(g_live_ctx == live + 1, "one primary context");
    }

    {
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = batch_with_frames(1, 1920, 1080);
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
        CHECK(nvinferserver_ensemble_transform(&cfg, ENSEMBLE_DIR "/config_infer_primary.txt", buf,
                                               batch, 1920, 1080),
              "primary skips a NULL frame entry");
        batch->frame_meta_list = g_list_remove(batch->frame_meta_list, NULL);
        CHECK(obj_count(frame_at(batch, 0)) == 1, "the real frame is still detected");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }

    /* Coverage/bbox without the batch axis: [C,H,W] and [C]. */
    CHECK(primary_run(&cfg, M_RANK3, &objs) && objs == 1, "primary decodes [C,H,W] outputs");
    CHECK(primary_run(&cfg, M_RANK1, &objs) && objs == 1, "primary decodes [C] outputs");
    /* Class 1 is above threshold but bbox has no channels for it: no box. */
    CHECK(primary_run(&cfg, M_NARROW, &objs) && objs == 1,
          "a class without bbox channels has no box");
    CHECK(!primary_run(&cfg, M_NULL, NULL), "primary output without data fails");
    g_hide_hip = 1;
    CHECK(!primary_run(&cfg, M_DEVICE, NULL),
          "primary device output without the HIP runtime fails");
    g_hide_hip = 0;
}

/* Run as its own process: the provider keeps a program's output names. */
static void test_primary_renamed(void)
{
    NvInferServerCfg cfg;
    guint objs = 0;
    CHECK(parse_cfg(&cfg, ENSEMBLE_DIR "/config_infer_primary.txt"),
          "parse config_infer_primary.txt");
    setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", FIXTURES "/triton_ensemble/primary.onnx", 1);
    /* Other tensor names: coverage and bbox are found by their element count. */
    CHECK(primary_run(&cfg, M_RENAMED, &objs) && objs == 1,
          "primary finds outputs by element count");
}

/* ---- Ensemble: triton_custom_backend_ensemble -------------------------- */

static gboolean secondary_run(const NvInferServerCfg *cfg, guint frames, guint objs_per_frame)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(frames, 1920, 1080);
    gboolean ok;
    for (guint f = 0; f < frames; f++) {
        for (guint o = 0; o < objs_per_frame; o++)
            add_obj(batch, frame_at(batch, f), 1, 0, 400.f, 400.f);
    }
    ok = nvinferserver_ensemble_transform(cfg, ENSEMBLE_DIR "/config_infer_secondary_ensemble.txt",
                                          buf, batch, 1920, 1080);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    return ok;
}

static NvInferServerCfg g_secondary_cfg;

static gboolean secondary_ok_run(void)
{
    return secondary_run(&g_secondary_cfg, 1, 1);
}

static void test_secondary(void)
{
    const char *cfg_path = ENSEMBLE_DIR "/config_infer_secondary_ensemble.txt";
    NvInferServerCfg cfg;
    CHECK(parse_cfg(&cfg, cfg_path), "parse config_infer_secondary_ensemble.txt");
    setenv("TRITON_ENSEMBLE_PROCESSOR_SO", NVINFERSERVER_PROBE_PROCESSOR, 1);
    setenv("TRITON_ENSEMBLE_BACKEND_SO", NVINFERSERVER_STANDIN_BACKEND, 1);
    setenv("TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL", FIXTURES "/triton_ensemble/vehicle_make.onnx", 1);
    setenv("TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL", FIXTURES "/triton_ensemble/vehicle_type.onnx", 1);

    /* A processor whose factory fails is closed again. */
    {
        int refs = dl_refs(NVINFERSERVER_PROBE_PROCESSOR);
        setenv("PROBE_CREATE", "null", 1);
        CHECK(!secondary_run(&cfg, 1, 1), "ensemble: a factory that returns NULL fails");
        unsetenv("PROBE_CREATE");
        CHECK(dl_refs(NVINFERSERVER_PROBE_PROCESSOR) == refs,
              "ensemble: the library whose factory failed is closed again");
    }

    {
        /* Keep the stand-in loaded (uncounted) so its error count survives
         * the element closing it. */
        void *keep = __real_dlopen(NVINFERSERVER_STANDIN_BACKEND, RTLD_NOW | RTLD_LOCAL);
        int refs = dl_refs(NVINFERSERVER_STANDIN_BACKEND);
        setenv("STANDIN_BACKEND", "init_fail", 1);
        CHECK(!secondary_run(&cfg, 1, 1), "backend initialize error fails");
        CHECK(!secondary_run(&cfg, 1, 1), "backend initialize error fails again");
        CHECK(standin_live_errors() == 0, "the initialize error is deleted");
        CHECK(dl_refs(NVINFERSERVER_STANDIN_BACKEND) == refs,
              "a backend that fails to initialize is closed again");

        /* Partial initialization: what was initialized is finalized. */
        static const struct {
            const char *mode, *fini;
        } partial[] = {
            {"backend_init_fail", "B"},
            {"model_init_fail", "MB"},
            {"init_fail", "IMB"},
        };
        for (size_t i = 0; i < G_N_ELEMENTS(partial); i++) {
            char msg[160];
            standin_reset();
            setenv("STANDIN_BACKEND", partial[i].mode, 1);
            CHECK(!secondary_run(&cfg, 1, 1), "a partial backend initialization fails");
            snprintf(msg, sizeof msg, "%s: finalize calls '%s', want '%s'", partial[i].mode,
                     standin_fini_log(), partial[i].fini);
            CHECK(strcmp(standin_fini_log(), partial[i].fini) == 0, msg);
            snprintf(msg, sizeof msg, "%s: %d backend states left after the failure",
                     partial[i].mode, standin_live_states());
            CHECK(standin_live_states() == 0, msg);
            CHECK(standin_live_errors() == 0, "the initialize error is deleted");
            CHECK(dl_refs(NVINFERSERVER_STANDIN_BACKEND) == refs,
                  "a partly initialized backend is closed again");
        }

        /* A finalize that returns an error: the error is deleted and the
         * rest of the unload still runs. */
        standin_reset();
        setenv("STANDIN_BACKEND", "init_fail", 1);
        setenv("STANDIN_FINI_FAIL", "1", 1);
        CHECK(!secondary_run(&cfg, 1, 1), "failing finalize: initialize error fails");
        CHECK(strcmp(standin_fini_log(), "IMB") == 0, "failing finalize: every finalize runs");
        CHECK(standin_live_errors() == 0, "failing finalize: the finalize errors are deleted");
        unsetenv("STANDIN_FINI_FAIL");

        /* A backend without the optional finalize entry points still fails
         * cleanly; there is nothing to call. */
        g_hide_finalize = 1;
        standin_reset();
        setenv("STANDIN_BACKEND", "init_fail", 1);
        CHECK(!secondary_run(&cfg, 1, 1), "no finalize entry points: initialize error fails");
        CHECK(standin_fini_log()[0] == '\0', "no finalize entry point is called");
        CHECK(dl_refs(NVINFERSERVER_STANDIN_BACKEND) == refs,
              "no finalize entry points: the backend is closed again");
        g_hide_finalize = 0;
        standin_reset();
        unsetenv("STANDIN_BACKEND");
        if (keep)
            __real_dlclose(keep);
    }

    setenv("PROBE_EXTRA", "fail", 1);
    CHECK(!secondary_run(&cfg, 1, 1), "ensemble: extraInputProcess failure fails");
    setenv("PROBE_EXTRA", "throw", 1);
    CHECK(!secondary_run(&cfg, 1, 1), "ensemble: a throwing extraInputProcess fails the batch");
    unsetenv("PROBE_EXTRA");
    g_secondary_cfg = cfg;
    sweep_allocations("ensemble allocation sweep", secondary_ok_run);
    setenv("STANDIN_BACKEND", "exec_fail", 1);
    CHECK(!secondary_run(&cfg, 1, 1), "backend execute error fails");
    CHECK(standin_live_errors() == 0, "the execute error is deleted");
    setenv("STANDIN_BACKEND", "no_output", 1);
    CHECK(!secondary_run(&cfg, 1, 1), "backend request without a count fails");
    unsetenv("STANDIN_BACKEND");
    setenv("PROBE_DONE", "fail", 1);
    CHECK(!secondary_run(&cfg, 1, 1), "ensemble: inferenceDone failure fails");
    unsetenv("PROBE_DONE");
    /* Two objects of one frame: one batch, the stream id repeats. */
    report_reset();
    CHECK(secondary_run(&cfg, 1, 2), "two objects of one frame are one batch");
    expect_clean_report("ensemble, two objects of one frame");
    /* Each entry's stream id is its frame's pad_index, not its source_id. */
    {
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = batch_with_frames(2, 1920, 1080);
        frame_at(batch, 0)->pad_index = 7;
        frame_at(batch, 1)->pad_index = 3;
        add_obj(batch, frame_at(batch, 0), 1, 0, 400.f, 400.f);
        add_obj(batch, frame_at(batch, 0), 1, 0, 400.f, 400.f);
        add_obj(batch, frame_at(batch, 1), 1, 0, 400.f, 400.f);
        report_reset();
        CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1920, 1080),
              "ensemble runs");
        CHECK(strstr(report_text(), "STREAM_IDS 7,7,3\n") != NULL,
              "ensemble: stream ids are each object's frame pad_index");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
    CHECK(secondary_run(&cfg, 2, 3), "three objects in each of two frames");
    /* The processor's STREAM_ID tensor repeats a stream id across the batch:
     * the backend gets it as written, nothing joins on it. */
    setenv("PROBE_STREAM", "dup", 1);
    CHECK(secondary_run(&cfg, 2, 1), "a repeated STREAM_ID value is not an error");
    unsetenv("PROBE_STREAM");
    /* A join that does not cover the batch fails it. */
    join_fault_arm(1);
    CHECK(!secondary_run(&cfg, 1, 1), "a failed stream-id/count join fails the batch");
    join_fault_arm(0);

    /* NULL entries in frame, object, classifier and label lists are skipped. */
    {
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = batch_with_frames(1, 1920, 1080);
        NvDsFrameMeta *fm = frame_at(batch, 0);
        NvDsObjectMeta *obj = add_obj(batch, fm, 1, 0, 400.f, 400.f);
        NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(batch);
        NvDsLabelInfo *label = nvds_acquire_label_info_meta_from_pool(batch);
        label->label_id = 0;
        g_strlcpy(label->result_label, "probe", MAX_LABEL_SIZE);
        nvds_add_label_info_meta_to_classifier(cm, label);
        nvds_add_classifier_meta_to_object(obj, cm);
        cm->label_info_list = g_list_prepend(cm->label_info_list, NULL);
        obj->classifier_meta_list = g_list_prepend(obj->classifier_meta_list, NULL);
        fm->obj_meta_list = g_list_prepend(fm->obj_meta_list, NULL);
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
        report_reset();
        CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1920, 1080),
              "ensemble skips NULL list entries");
        batch->frame_meta_list = g_list_remove(batch->frame_meta_list, NULL);
        fm->obj_meta_list = g_list_remove(fm->obj_meta_list, NULL);
        obj->classifier_meta_list = g_list_remove(obj->classifier_meta_list, NULL);
        cm->label_info_list = g_list_remove(cm->label_info_list, NULL);
        expect_clean_report("ensemble");
        nvds_destroy_batch_meta(batch);

        /* A batch without frames has nothing to classify. */
        batch = nvds_create_batch_meta(1);
        CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 0, 0),
              "an empty batch is not an error");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    unsetenv("MAINSTREAM_MXR_CACHE");
    mock_mgx_install(graph);
    snprintf(g_report, sizeof g_report, "/tmp/nvinferserver-probe-%d.txt", (int)getpid());
    setenv("PROBE_REPORT", g_report, 1);
    if (argc > 1 && strcmp(argv[1], "renamed") == 0) {
        test_primary_renamed();
    }
    else if (argc > 1 && strcmp(argv[1], "d2h") == 0) {
        char dir[] = "/tmp/nvinferserver-probe-d2h-XXXXXX";
        char p[512];
        char cfg_path[512];
        NvInferServerCfg cfg;
        CHECK(parse_cfg(&cfg, YOLO_DIR "/config_triton_inferserver_primary_yolov3_onnx_custom.txt"),
              "d2h: parse upstream yolov3 config");
        CHECK(mkdtemp(dir) != NULL, "d2h: mkdtemp");
        snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1", dir);
        g_mkdir_with_parents(p, 0755);
        snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx", dir);
        CHECK(symlink(FIXTURES "/triton_yolo/yolov3-10.onnx", p) == 0, "d2h: link model");
        snprintf(p, sizeof p, "%s/nvdsinferserver_custom_impl_yolo", dir);
        g_mkdir_with_parents(p, 0755);
        snprintf(p, sizeof p,
                 "%s/nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so", dir);
        CHECK(symlink(NVINFERSERVER_PROBE_PROCESSOR, p) == 0, "d2h: link probe processor");
        snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", dir);
        g_stub_hip_d2h = 1;
        CHECK(yolo_run(&cfg, cfg_path, M_DEVICE), "yolo: device output copies through HIP d2h");
        g_stub_hip_d2h = 0;
    }
    else {
        test_yolo();
        test_yolo_switch();
        test_yolo_processor_switch();
        test_primary();
        test_secondary();
    }
    unlink(g_report);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_processor_probe: all checks passed\n");
    return 0;
}
