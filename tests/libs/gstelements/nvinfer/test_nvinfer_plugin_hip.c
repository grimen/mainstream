/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU enqueue contract (issue #190): on a HIP box the custom-lib enqueue
 * must run at infer time (hits >= 1). SKIP without HIP. Does not require a
 * TensorRT engine. MIGraphX custom op nvinfer_iplugin is invoked when
 * libmigraphx_c can compile the stand-in 1-op program.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_test_plugin_expect.h"

#ifndef NVINFER_TEST_PLUGIN_LIB
#define NVINFER_TEST_PLUGIN_LIB ""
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
