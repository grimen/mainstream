/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Secondary nvinfer on RGBA must use nvds_roi_gather (HIP on this box).
 * SKIP without libmigraphx_c / resnet50 ONNX.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvdsmeta.h"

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

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static int find_onnx(char *out, size_t n)
{
    const char *names[] = {"resnet50-v2-7.onnx", NULL};
    const char *roots[] = {
        getenv("MAINSTREAM_MODELS_DIR"),
        NVINFER_REPO_ROOT "/tests/models",
        NVINFER_REPO_ROOT "/docs/research/inference/models",
        NVINFER_REPO_ROOT "/../mainstream-models/docs/research/inference/models",
    };
    for (size_t r = 0; r < sizeof roots / sizeof roots[0]; r++) {
        if (!roots[r] || !roots[r][0])
            continue;
        for (int i = 0; names[i]; i++) {
            snprintf(out, n, "%s/%s", roots[r], names[i]);
            if (file_exists(out))
                return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char onnx[512];
    if (!find_onnx(onnx, sizeof onnx)) {
        printf("SKIP no resnet50 ONNX\n");
        return 0;
    }
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 1;
    cfg.process_mode = 2;
    cfg.infer_c = 3;
    cfg.infer_h = 224;
    cfg.infer_w = 224;
    cfg.batch_size = 1;
    cfg.unique_id = 2;
    cfg.operate_on_gie_id = 1;
    cfg.net_scale = 0.00392156862745098f;
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    if (!eng || !nvinfer_engine_ready(eng)) {
        printf("SKIP engine not ready\n");
        if (eng)
            nvinfer_engine_close(eng);
        return 0;
    }

    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 320, 240);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map");
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    gint pitch = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++) {
            guint8 *px = p + y * pitch + x * 4;
            int in = (x >= 40 && x < 120 && y >= 30 && y < 120);
            px[0] = in ? 200 : 16;
            px[1] = in ? 40 : 16;
            px[2] = in ? 40 : 16;
            px[3] = 255;
        }

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 320;
    fm->source_frame_height = 240;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = 1;
    obj->class_id = 0;
    obj->rect_params.left = 40;
    obj->rect_params.top = 30;
    obj->rect_params.width = 80;
    obj->rect_params.height = 90;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);

    int before = nvinfer_engine_roi_hip_hits();
    CHECK(nvinfer_engine_infer_objects(eng, &vf, fm, batch) == TRUE, "infer RGBA ROI");
    int hits = nvinfer_engine_roi_hip_hits() - before;
    CHECK(hits >= 1, "nvds_roi_gather used for RGBA crop");
    printf("nvinfer roi-hip hits=%d classifier=%s\n", hits,
           obj->classifier_meta_list ? "yes" : "no");
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvinfer_roi_hip: ok\n");
    return 0;
}
