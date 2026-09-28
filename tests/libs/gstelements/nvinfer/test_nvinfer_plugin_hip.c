/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU enqueue contract (issue #190): on a HIP box the custom-lib enqueue
 * must run at infer time (hits >= 1). SKIP without HIP. Does not require a
 * TensorRT engine. MIGraphX custom op nvinfer_iplugin is invoked when
 * libmigraphx_c can compile the stand-in 1-op program.
 */
#include <dlfcn.h>
#include <glob.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_plugin.h"
#include "nvinfer_test_plugin_expect.h"

#ifndef NVINFER_TEST_PLUGIN_LIB
#define NVINFER_TEST_PLUGIN_LIB ""
#endif
#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef int (*hits_fn)(void);
typedef void (*reset_fn)(void);
typedef void (*mode_fn)(int);
static int mgx_lib_present(void);

#ifdef MAINSTREAM_HAVE_HIP
static void test_device_tensor_contract(void *h)
{
    mode_fn set_mode = (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode");
    hits_fn last_elements = (hits_fn)dlsym(h, "nvinfer_test_plugin_last_elements");
    hits_fn last_device = (hits_fn)dlsym(h, "nvinfer_test_plugin_last_device");
    NvInferPlugin *p = NULL;
    float src[4] = {1.f, 2.f, 3.f, 4.f};
    float got[4] = {0};
    float still[4] = {0};
    float *dev = NULL;
    const float *processed = NULL;
    const int64_t shape[2] = {2, 2};
    CHECK(set_mode && last_elements && last_device, "device fixture controls");
    if (!set_mode || !last_elements || !last_device)
        return;
    set_mode(1);
    CHECK(hipMalloc((void **)&dev, sizeof src) == hipSuccess, "allocate device input");
    if (!dev)
        return;
    CHECK(hipMemcpy(dev, src, sizeof src, hipMemcpyHostToDevice) == hipSuccess,
          "upload device input");
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p) && p, "open device plugin");
    if (p) {
        CHECK(nvinfer_plugin_process_tensor(p, dev, 1, shape, 2, &processed),
              "process device tensor");
        CHECK(processed &&
                  hipMemcpy(got, processed, sizeof got, hipMemcpyDeviceToHost) == hipSuccess,
              "download processed tensor");
        CHECK(hipMemcpy(still, dev, sizeof still, hipMemcpyDeviceToHost) == hipSuccess,
              "download original tensor");
        CHECK(got[0] == 2.f && got[3] == 8.f && still[0] == 1.f && still[3] == 4.f,
              "device callback transforms copy, preserving source");
        CHECK(last_elements() == 4 && last_device() == 1, "shape and device residency passed");
        set_mode(4); /* registered MIGraphX op multiplies the actual tensor by three */
        CHECK(nvinfer_plugin_process_tensor(p, dev, 1, shape, 2, &processed),
              "process device tensor through custom op");
        CHECK(processed &&
                  hipMemcpy(got, processed, sizeof got, hipMemcpyDeviceToHost) == hipSuccess,
              "download custom-op result");
        CHECK(got[0] == 3.f && got[3] == 12.f,
              "MIGraphX custom-op values feed the device tensor result");
        nvinfer_plugin_close(p);
    }
    hipFree(dev);
    set_mode(0);
}
#endif

static void test_model_receives_plugin_tensor(void *h)
{
    char onnx[512];
    struct stat st;
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf;
    NvDsObjectMeta *obj;
    hits_fn last_elements = (hits_fn)dlsym(h, "nvinfer_test_plugin_last_elements");
    hits_fn last_device = (hits_fn)dlsym(h, "nvinfer_test_plugin_last_device");
    hits_fn mgx = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_MGX_HITS_NAME);
    mode_fn set_mode = (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode");
    int mgx_before = mgx ? mgx() : 0;
    float baseline = 0.f, scaled = 0.f, secondary = 0.f;
    char cwd[1024];
    char dir[] = "/tmp/nvinfer-plugin-gpu-model-XXXXXX";
    glob_t matches = {0};
    FILE *file;
    snprintf(onnx, sizeof onnx, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    CHECK(stat(onnx, &st) == 0, "tiny_add model present");
    if (stat(onnx, &st) != 0)
        return;
    CHECK(set_mode && getcwd(cwd, sizeof cwd), "GPU model fixture setup");
    if (!set_mode || !getcwd(cwd, sizeof cwd))
        return;
    if (!mkdtemp(dir)) {
        CHECK(0, "GPU model temporary directory");
        return;
    }
    if (chdir(dir) != 0) {
        CHECK(0, "GPU model output directory");
        rmdir(dir);
        return;
    }
    set_mode(0);
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    cfg.dump_output_tensor = TRUE;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "MIGraphX model with plugin opens");
    if (!eng)
        return;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 16, 16);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        CHECK(0, "allocate model frame");
        nvinfer_engine_close(eng);
        return;
    }
    gst_buffer_memset(buf, 0, 128, info.size);
    if (!gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE)) {
        CHECK(0, "map model frame");
        gst_buffer_unref(buf);
        nvinfer_engine_close(eng);
        return;
    }
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 16;
    fm->source_frame_height = 16;
    nvds_add_frame_meta_to_batch(batch, fm);
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch), "baseline GPU model inference");
    set_mode(1);
    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch), "scaled GPU model inference");
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = 0;
    obj->rect_params.top = 0;
    obj->rect_params.width = 16;
    obj->rect_params.height = 16;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
    CHECK(nvinfer_engine_infer_object(eng, &vf, fm, batch, obj),
          "scaled secondary GPU model inference");
    CHECK(last_elements && last_elements() == 3 * 8 * 8,
          "plugin sees full model input, not fixed scratch");
    CHECK(last_device && last_device() == 1, "model input remains on device");
    if (mgx_lib_present())
        CHECK(mgx && mgx() > mgx_before, "registered MIGraphX custom op executes");
    CHECK(((guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&vf, 0))[0] == 128,
          "source pixels remain unchanged");
    CHECK(glob("*_op_tensor.bin", 0, NULL, &matches) == 0 && matches.gl_pathc == 1,
          "GPU model output dump available");
    if (matches.gl_pathc == 1) {
        file = fopen(matches.gl_pathv[0], "rb");
        CHECK(file != NULL, "open GPU model output dump");
        if (file) {
            CHECK(fread(&baseline, sizeof baseline, 1, file) == 1, "read baseline GPU output");
            CHECK(fseek(file, 3 * 8 * 8 * sizeof(float) - sizeof(float), SEEK_CUR) == 0,
                  "seek scaled GPU output");
            CHECK(fread(&scaled, sizeof scaled, 1, file) == 1, "read scaled GPU output");
            CHECK(fseek(file, 3 * 8 * 8 * sizeof(float) - sizeof(float), SEEK_CUR) == 0,
                  "seek secondary GPU output");
            CHECK(fread(&secondary, sizeof secondary, 1, file) == 1, "read secondary GPU output");
            fclose(file);
        }
        CHECK(fabsf(baseline) > 0.01f && fabsf(scaled - 2.f * baseline) < 0.01f &&
                  fabsf(secondary - scaled) < 0.01f,
              "primary and secondary GPU outputs use plugin tensor values");
    }
    for (size_t i = 0; i < matches.gl_pathc; i++)
        unlink(matches.gl_pathv[i]);
    globfree(&matches);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    set_mode(0);
    CHECK(chdir(cwd) == 0 && rmdir(dir) == 0, "remove GPU model output directory");
}

static int mgx_lib_present(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            dlclose(h);
            return 1;
        }
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            dlclose(h);
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    hits_fn enq = NULL, mgx = NULL;
    reset_fn reset = NULL;
    void *h;
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *buf;
    int hits0, mgx0;

    gst_init(&argc, &argv);
    if (!nvinfer_engine_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(NVINFER_TEST_PLUGIN_LIB[0] != 0, "fixture .so");
    h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    CHECK(h != NULL, "dlopen fixture");
    if (!h)
        return 1;
    enq = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_ENQUEUE_HITS_NAME);
    mgx = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_MGX_HITS_NAME);
    reset = (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME);
    CHECK(enq && mgx && reset, "hit symbols");
    if (!enq || !reset)
        return 1;
#ifdef MAINSTREAM_HAVE_HIP
    test_device_tensor_contract(h);
#endif
    test_model_receives_plugin_tensor(h);
    reset();
    hits0 = enq();
    mgx0 = mgx();

    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.unique_id = 1;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "plugin dummy ready on HIP box");
    if (!eng)
        return 1;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 32, 32);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf && gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map nv12");
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);

    CHECK(nvinfer_engine_infer_frame(eng, &vf, fm, batch) == TRUE, "infer HIP plugin");
    CHECK(enq() >= hits0 + 1, "HIP plugin enqueue called >= 1");
    if (mgx_lib_present())
        CHECK(mgx() >= mgx0 + 1, "MIGraphX custom op compute called >= 1");

    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    dlclose(h);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        fflush(stderr);
        return 1;
    }
    printf("nvinfer_plugin_hip: all checks passed\n");
    fflush(stdout);
    return 0;
}
