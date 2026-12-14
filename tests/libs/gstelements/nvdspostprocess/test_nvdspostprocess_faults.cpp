/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for nvdspostprocess.
 */
#include <assert.h>
#include <dlfcn.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include "gstnvdsmeta.h"
#include "gstnvdspostprocess.h"
#include "nvdsmeta.h"
#include "postprocess_cfg.h"
#include "postprocess_parse.h"

/* ---- Linker --wrap hooks ---- */

static int g_fail_create_batch = 0;
static int g_fail_acquire_obj = 0;
static int g_fail_acquire_cls = 0;
static int g_fail_acquire_lbl = 0;
static int g_fail_acquire_user = 0;

static int g_hip_dlopen_mode = 0; /* 0=pass, 1=fail first(libamdhip64.so) then fake, 2=fail all */
static int g_hip_cur_dev = 0;
static int g_hip_set_dev_rc = 0;
static int g_hip_memcpy_rc = 0;

static int fake_hip_memcpy(void *dst, const void *src, size_t bytes, int kind)
{
    (void)kind;
    if (g_hip_memcpy_rc != 0)
        return g_hip_memcpy_rc;
    memcpy(dst, src, bytes);
    return 0;
}

static int fake_hip_get_device(int *dev)
{
    *dev = g_hip_cur_dev;
    return 0;
}

static int fake_hip_set_device(int dev)
{
    if (g_hip_set_dev_rc != 0)
        return g_hip_set_dev_rc;
    g_hip_cur_dev = dev;
    return 0;
}

static int g_fake_hip_handle = 42;

extern "C" {

extern NvDsBatchMeta *__real_nvds_create_batch_meta(guint max_batch_size);
NvDsBatchMeta *__wrap_nvds_create_batch_meta(guint max_batch_size)
{
    if (g_fail_create_batch > 0) {
        g_fail_create_batch--;
        return nullptr;
    }
    return __real_nvds_create_batch_meta(max_batch_size);
}

extern NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acquire_obj > 0) {
        g_fail_acquire_obj--;
        return nullptr;
    }
    return __real_nvds_acquire_obj_meta_from_pool(batch_meta);
}

extern NvDsClassifierMeta *__real_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acquire_cls > 0) {
        g_fail_acquire_cls--;
        return nullptr;
    }
    return __real_nvds_acquire_classifier_meta_from_pool(batch_meta);
}

extern NvDsLabelInfo *__real_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acquire_lbl > 0) {
        g_fail_acquire_lbl--;
        return nullptr;
    }
    return __real_nvds_acquire_label_info_meta_from_pool(batch_meta);
}

extern NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acquire_user > 0) {
        g_fail_acquire_user--;
        return nullptr;
    }
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

extern void *__real_dlopen(const char *filename, int flags);
void *__wrap_dlopen(const char *filename, int flags)
{
    if (filename && strstr(filename, "libamdhip64.so")) {
        if (g_hip_dlopen_mode == 2)
            return nullptr;
        if (g_hip_dlopen_mode == 1) {
            if (strcmp(filename, "libamdhip64.so") == 0)
                return nullptr;
            return &g_fake_hip_handle;
        }
    }
    return __real_dlopen(filename, flags);
}

extern void *__real_dlsym(void *handle, const char *symbol);
void *__wrap_dlsym(void *handle, const char *symbol)
{
    if (handle == &g_fake_hip_handle && symbol) {
        if (strcmp(symbol, "hipMemcpy") == 0)
            return reinterpret_cast<void *>(fake_hip_memcpy);
        if (strcmp(symbol, "hipGetDevice") == 0)
            return reinterpret_cast<void *>(fake_hip_get_device);
        if (strcmp(symbol, "hipSetDevice") == 0)
            return reinterpret_cast<void *>(fake_hip_set_device);
    }
    return __real_dlsym(handle, symbol);
}

} /* extern "C" */

static std::string write_temp_file(const char *suffix, const char *body)
{
    std::string tmpl = std::string("/tmp/nvdspostprocess_fault_XXXXXX") + suffix;
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    int fd = mkstemps(buf.data(), (int)strlen(suffix));
    assert(fd >= 0);
    ssize_t n = write(fd, body, strlen(body));
    assert(n == (ssize_t)strlen(body));
    close(fd);
    return std::string(buf.data());
}

static void test_plugin_module(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = __real_dlopen(POSTPROCESS_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h)
            exit(1);
        using GetDescFn = const GstPluginDesc *(*)();
        using RegFn = void (*)();
        auto gd =
            reinterpret_cast<GetDescFn>(__real_dlsym(h, "gst_plugin_nvdspostprocess_get_desc"));
        auto rf = reinterpret_cast<RegFn>(__real_dlsym(h, "gst_plugin_nvdspostprocess_register"));
        if (!gd || !rf || !gd())
            exit(2);
        rf();
        dlclose(h);
        exit(0);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

static void test_cfg_edges(void)
{
    NvDsPostprocessCfg cfg;
    assert(!nvdspostprocess_cfg_parse(nullptr, "/tmp/x.txt"));
    assert(!nvdspostprocess_cfg_parse(&cfg, nullptr));
    assert(!nvdspostprocess_cfg_parse(&cfg, ""));
    assert(!nvdspostprocess_cfg_parse(&cfg, "/tmp/definitely_missing_postprocess_cfg.txt"));

    /* Label file with blank line and trailing whitespace */
    std::string lbl_path = write_temp_file(".txt", "car ; sedan  \n\n  person \t\n");

    /* INI covering all keys, class-attrs-all, class-attrs-0, unknown-in-class-attrs, missing label
     * file, and NaN segmentation-threshold */
    std::string ini_body = "[property]\n"
                           "gpu-id=0\n"
                           "process-mode=1\n"
                           "gie-unique-id=7\n"
                           "network-type=0\n"
                           "num-detected-classes=4\n"
                           "cluster-mode=2\n"
                           "pre-cluster-threshold=0.25\n"
                           "nms-iou-threshold=0.45\n"
                           "topk=10\n"
                           "eps=0.5\n"
                           "minBoxes=2\n"
                           "dbscan-min-score=0.3\n"
                           "class-attrs-foo=1\n"
                           "labelfile-path=/tmp/no_such_labels_file_xyz.txt\n"
                           "[class-attrs-all]\n"
                           "pre-cluster-threshold=0.3\n"
                           "nms-iou-threshold=0.5\n"
                           "topk=5\n"
                           "eps=0.4\n"
                           "minBoxes=1\n"
                           "dbscan-min-score=0.2\n"
                           "gpu-id=0\n"
                           "[class-attrs-0]\n"
                           "pre-cluster-threshold=0.2\n"
                           "nms-iou-threshold=0.4\n"
                           "topk=3\n"
                           "eps=0.6\n"
                           "minBoxes=2\n"
                           "dbscan-min-score=0.1\n";
    std::string ini_path = write_temp_file(".txt", ini_body.c_str());
    assert(nvdspostprocess_cfg_parse(&cfg, ini_path.c_str()));
    assert(cfg.class_attrs.count(0) == 1);
    assert(cfg.class_attrs[0].has_nms_iou && cfg.class_attrs[0].has_topk &&
           cfg.class_attrs[0].has_eps && cfg.class_attrs[0].has_min_boxes &&
           cfg.class_attrs[0].has_dbscan_score);
    unlink(ini_path.c_str());

    /* INI with bad segmentation-threshold -> NaN -> parse returns FALSE */
    std::string bad_ini = write_temp_file(".txt", "[property]\nsegmentation-threshold=not_a_num\n");
    assert(!nvdspostprocess_cfg_parse(&cfg, bad_ini.c_str()));
    unlink(bad_ini.c_str());

    /* YAML with non-colon line, quoted value, inline comment, and valid label file */
    std::string yml_body = "property:\n"
                           "  no_colon_line_ignored\n"
                           "  classifier-type: \"vehicle\"\n"
                           "  gpu-id: 0 # inline comment\n"
                           "  labelfile-path: \"" +
                           lbl_path + "\"\n";
    std::string yml_path = write_temp_file(".yml", yml_body.c_str());
    assert(nvdspostprocess_cfg_parse(&cfg, yml_path.c_str()));
    assert(cfg.classifier_type == "vehicle");
    assert(cfg.labels.size() == 2 && cfg.labels[0] == "car" && cfg.labels[1] == "person");
    unlink(yml_path.c_str());
    unlink(lbl_path.c_str());
}

static void test_hip_copy_and_datatypes(void)
{
    /* Child process with dlopen returning NULL for both HIP paths -> hits lines 49, 59, 122 */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        g_hip_dlopen_mode = 2;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsPostprocessCfg cfg;
        cfg.unique_id = 1;
        cfg.network_type = 0;
        float vals[6] = {10, 10, 20, 20, 0.9f, 0};
        void *dev_ptrs[1] = {vals};
        NvDsInferLayerInfo layer = {};
        layer.dataType = FLOAT;
        layer.inferDims.numDims = 1;
        layer.inferDims.d[0] = 6;
        NvDsInferTensorMeta tm = {};
        tm.unique_id = 1;
        tm.num_output_layers = 1;
        tm.output_layers_info = &layer;
        tm.out_buf_ptrs_dev = dev_ptrs;
        assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
        nvds_destroy_batch_meta(batch);
        exit(0);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* Parent process with fake HIP dlopen (1st fails -> 2nd succeeds with fake symbols):
     * exercises device switch fail (63), device switch + restore (67), memcpy fail (122),
     * and success! */
    g_hip_dlopen_mode = 1;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsPostprocessCfg cfg;
    cfg.unique_id = 1;
    cfg.network_type = 0;
    cfg.labels = {"car"};
    float vals[6] = {10, 10, 20, 20, 0.9f, 0};
    void *dev_ptrs[1] = {vals};
    NvDsInferLayerInfo layer = {};
    layer.dataType = FLOAT;
    layer.inferDims.numDims = 1;
    layer.inferDims.d[0] = 6;
    NvDsInferTensorMeta tm = {};
    tm.unique_id = 1;
    tm.gpu_id = 1;
    tm.num_output_layers = 1;
    tm.output_layers_info = &layer;
    tm.out_buf_ptrs_dev = dev_ptrs;

    /* set_device fails -> line 63 */
    g_hip_cur_dev = 0;
    g_hip_set_dev_rc = -1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* memcpy fails -> line 122 + restore device (67) */
    g_hip_set_dev_rc = 0;
    g_hip_memcpy_rc = -1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* memcpy succeeds -> hits 1D detector (256) + label from cfg.labels (213) */
    g_hip_memcpy_rc = 0;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);

    /* All non-float data types + HALF subnormal/inf/nan + invalid dataType + layer_elements errors
     */
    tm.out_buf_ptrs_dev = nullptr;
    NvDsInferLayerInfo bad_layer = {};
    tm.output_layers_info = &bad_layer;

    /* Invalid dataType (84-85, 111) */
    bad_layer.dataType = static_cast<NvDsInferDataType>(99);
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* numDims == 0 (26, 114) */
    bad_layer.dataType = FLOAT;
    bad_layer.inferDims.numDims = 0;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* dim == 0 (31) */
    bad_layer.inferDims.numDims = 1;
    bad_layer.inferDims.d[0] = 0;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* numElements mismatch (35) */
    bad_layer.inferDims.d[0] = 6;
    bad_layer.inferDims.numElements = 99;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* NULL source buffer (128) */
    bad_layer.inferDims.numElements = 6;
    bad_layer.buffer = nullptr;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* HALF subnormal (0x0001), +inf (0x7c00), NaN (0x7c01), normal (0x3c00) -> lines 95, 97-98, 240
     */
    uint16_t hbuf[6] = {0x0001, 0x7c00, 0x7c01, 0x3c00, 0x3c00, 0x0000};
    bad_layer.dataType = HALF;
    bad_layer.buffer = hbuf;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* INT8 (79, 142-144) */
    int8_t i8buf[6] = {10, 10, 20, 20, 1, 0};
    bad_layer.dataType = INT8;
    bad_layer.buffer = i8buf;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);

    /* UINT8 (81, 145-147) */
    uint8_t u8buf[6] = {10, 10, 20, 20, 1, 0};
    bad_layer.dataType = UINT8;
    bad_layer.buffer = u8buf;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);

    /* INT32 (148-152) */
    int32_t i32buf[6] = {10, 10, 20, 20, 1, 0};
    bad_layer.dataType = INT32;
    bad_layer.buffer = i32buf;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);

    /* INT64 (82-83, 154-158) */
    int64_t i64buf[6] = {10, 10, 20, 20, 1, 0};
    bad_layer.dataType = INT64;
    bad_layer.buffer = i64buf;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);

    nvds_destroy_batch_meta(batch);
}

static void test_detector_resnet_classifier_seg_faults(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 100;
    frame->source_frame_height = 100;
    nvds_add_frame_meta_to_batch(batch, frame);

    NvDsPostprocessCfg cfg;
    cfg.unique_id = 3;

    /* selected_layer: output_layers_info == NULL (178, 670) and unmatched name (189) */
    NvDsInferTensorMeta tm = {};
    tm.unique_id = 3;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    NvDsInferLayerInfo l = {};
    l.layerName = const_cast<char *>("other");
    l.dataType = FLOAT;
    l.inferDims.numDims = 1;
    l.inferDims.d[0] = 6;
    float d1[6] = {10, 10, 20, 20, 0.9f, 0};
    l.buffer = d1;
    tm.num_output_layers = 1;
    tm.output_layers_info = &l;
    cfg.output_blob = "missing_name";
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
    cfg.output_blob.clear();

    /* Unknown network_type (676-677) */
    cfg.network_type = 99;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
    cfg.network_type = 0;

    /* parse_detector shapes: 3D (1,2,6) -> 259-260, 3D transposed (1,6,2) -> 261-263,
     * bad shape (1,4) -> 266, empty detections -> 285, class_attrs out-of-range + all 5 attrs
     * (295-315), attach_object pool fail (197) */
    float d3d[12] = {10, 10, 20, 20, 0.9f, 0, 50, 50, 20, 20, 0.9f, 0};
    l.inferDims.numDims = 3;
    l.inferDims.d[0] = 1;
    l.inferDims.d[1] = 2;
    l.inferDims.d[2] = 6;
    l.buffer = d3d;
    cfg.class_attrs[2048].has_threshold = true;
    auto &a0 = cfg.class_attrs[0];
    a0.has_nms_iou = true;
    a0.nms_iou = 0.5f;
    a0.has_topk = true;
    a0.topk = 5;
    a0.has_eps = true;
    a0.eps = 0.3f;
    a0.has_min_boxes = true;
    a0.min_boxes = 1;
    a0.has_dbscan_score = true;
    a0.dbscan_score = 0.1f;
    g_fail_acquire_obj = 1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 2);

    /* Transposed (1, 6, 2) */
    float d3t[12] = {10, 50, 10, 50, 20, 20, 20, 20, 0.9f, 0.9f, 0, 0};
    l.inferDims.d[1] = 6;
    l.inferDims.d[2] = 2;
    l.buffer = d3t;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 2);

    /* Bad shape (1, 4) -> 266 */
    l.inferDims.numDims = 2;
    l.inferDims.d[0] = 1;
    l.inferDims.d[1] = 4;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* Empty detections (all below threshold) -> 285 */
    float low[6] = {10, 10, 20, 20, 0.01f, 0};
    l.inferDims.numDims = 1;
    l.inferDims.d[0] = 6;
    l.buffer = low;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* parse_resnet_pair error & edge paths (343, 350, 355, 370, 403, 412, 418, 424, 431) */
    cfg.output_blobs = {"output_cov/Sigmoid", "output_bbox/BiasAdd"};
    NvDsInferLayerInfo rl[2] = {};
    rl[0].layerName = const_cast<char *>("output_cov/Sigmoid");
    rl[1].layerName = const_cast<char *>("output_bbox/BiasAdd");
    rl[0].dataType = rl[1].dataType = FLOAT;
    float cov_data[4] = {0.01f, 0.9f, 0.9f, 0.9f};
    /* 4 grid cells (1x2x2): cell0 low conf (403); cell1 NaN box (412); cell2 inverted x2<x1 (418);
     * cell3 clipped out-of-ROI right<=left (424) -> packed.empty() (431) */
    float box_data[16] = {
        /* x1 */ 0, std::numeric_limits<float>::quiet_NaN(),
        -10.f,      0.f,
        /* y1 */ 0, 0,
        0,          0.f,
        /* x2 */ 1, 1,
        -10.f,      1.f,
        /* y2 */ 1, 1,
        1,          1.f,
    };
    rl[0].buffer = cov_data;
    rl[1].buffer = box_data;
    tm.num_output_layers = 2;
    tm.output_layers_info = rl;
    /* Missing network_info -> 343 */
    rl[0].inferDims.numDims = 3;
    rl[0].inferDims.d[0] = 1;
    rl[0].inferDims.d[1] = 2;
    rl[0].inferDims.d[2] = 2;
    rl[1].inferDims.numDims = 3;
    rl[1].inferDims.d[0] = 4;
    rl[1].inferDims.d[1] = 2;
    rl[1].inferDims.d[2] = 2;
    tm.network_info.width = 0;
    tm.network_info.height = 0;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* Bad dims (2D) -> 350 */
    tm.network_info.width = 64;
    tm.network_info.height = 64;
    rl[0].inferDims.numDims = 2;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* Mismatched box channels (< classes*4) -> 355 */
    rl[0].inferDims.numDims = 3;
    rl[1].inferDims.d[0] = 2;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
    rl[1].inferDims.d[0] = 4;

    /* roi_width <= 0 -> 370 */
    NvDsRoiMeta zero_roi = {};
    zero_roi.roi.width = 0;
    zero_roi.roi.height = 10;
    assert(nvdspostprocess_parse_tensor_for_roi(batch, frame, nullptr, &zero_roi, &tm, &cfg) == 0);

    /* Hit 403, 412, 418, 424, 431 via ROI with offset_left pushing x2+1-offset_left <= 0 */
    NvDsRoiMeta clip_roi = {};
    clip_roi.roi.left = 0;
    clip_roi.roi.top = 0;
    clip_roi.roi.width = 100;
    clip_roi.roi.height = 100;
    clip_roi.scale_ratio_x = 1.0;
    clip_roi.scale_ratio_y = 1.0;
    clip_roi.offset_left = 1000.0;
    clip_roi.offset_top = 0.0;
    assert(nvdspostprocess_parse_tensor_for_roi(batch, frame, nullptr, &clip_roi, &tm, &cfg) == 0);

    /* parse_classifier edge & fault paths (452, 456, 468-469, 476, 482-483, 491, 496, 500,
     * 505, 526-528, 539, 551-554) */
    cfg.network_type = 1;
    cfg.output_blobs.clear();
    cfg.process_mode = 2;
    /* !target && process_mode != 1 -> 452 */
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* target class_id not in operate_on_class_ids -> 456 */
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->class_id = 5;
    nvds_add_obj_meta_to_frame(frame, obj, nullptr);
    cfg.operate_on_class_ids = {1, 2};
    assert(nvdspostprocess_parse_tensor_for_object(batch, frame, obj, &tm, &cfg) == 0);
    cfg.operate_on_class_ids.clear();

    /* Empty output_blobs, layer0 NULL buffer (476), layer1 NaN (482-483), layer2 low score (491)
     * -> attributes.empty() (500) */
    cfg.process_mode = 1;
    cfg.classifier_threshold = 0.5f;
    float nan_cls[2] = {std::numeric_limits<float>::quiet_NaN(), 0.9f};
    float low_cls[2] = {0.1f, 0.2f};
    NvDsInferLayerInfo cl[3] = {};
    cl[0].dataType = FLOAT;
    cl[0].inferDims.numDims = 1;
    cl[0].inferDims.d[0] = 2;
    cl[0].buffer = nullptr;
    cl[1] = cl[0];
    cl[1].buffer = nan_cls;
    cl[2] = cl[0];
    cl[2].buffer = low_cls;
    tm.num_output_layers = 3;
    tm.output_layers_info = cl;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* Valid classifier with empty label_rows -> 496 + pool failures (505, 526-528, 539, 551-554) */
    float ok_cls[2] = {0.2f, 0.9f};
    cl[0].buffer = ok_cls;
    tm.num_output_layers = 1;
    g_fail_acquire_obj = 1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
    g_fail_acquire_cls = 1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);
    g_fail_acquire_lbl = 1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* parse_segmentation edge & fault paths (569, 582, 603, 634-637) */
    cfg.network_type = 2;
    NvDsInferLayerInfo sl = {};
    sl.dataType = FLOAT;
    sl.inferDims.numDims = 2;
    sl.inferDims.d[0] = 2;
    sl.inferDims.d[1] = 2;
    float sdata[8] = {0.1f, 0.9f, 0.8f, 0.2f, 0.9f, 0.1f, 0.2f, 0.8f};
    sl.buffer = sdata;
    tm.num_output_layers = 1;
    tm.output_layers_info = &sl;
    /* numDims == 2 -> 603 */
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* numDims == 3, acquire user meta fails -> 634-637 */
    sl.inferDims.numDims = 3;
    sl.inferDims.d[0] = 2;
    sl.inferDims.d[1] = 2;
    sl.inferDims.d[2] = 2;
    g_fail_acquire_user = 1;
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 0);

    /* Succeed once to get segmentation_copy & segmentation_release callbacks, then invoke on NULL
     * user_meta_data (569, 582) */
    assert(nvdspostprocess_parse_tensor(batch, frame, &tm, &cfg) == 1);
    NvDsUserMeta *seg_um = nullptr;
    for (GList *it = frame->frame_user_meta_list; it; it = it->next) {
        auto *u = static_cast<NvDsUserMeta *>(it->data);
        if (u && u->base_meta.meta_type == (NvDsMetaType)NVDSINFER_SEGMENTATION_META)
            seg_um = u;
    }
    assert(seg_um != nullptr);
    NvDsUserMeta empty_um = {};
    empty_um.user_meta_data = nullptr;
    assert(seg_um->base_meta.copy_func(&empty_um, nullptr) == nullptr);
    seg_um->base_meta.release_func(&empty_um, nullptr);

    nvds_destroy_batch_meta(batch);
}

static void test_element_faults(void)
{
    GstElement *el = gst_element_factory_make("nvdspostprocess", NULL);
    assert(el);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);
    GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(el);

    /* Invalid property ID (106-108, 129-131) */
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    GParamSpec *ps = g_param_spec_uint("bad", "bad", "bad", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(el), 9999, &v, ps);
    oc->get_property(G_OBJECT(el), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* ensure_batch returns NULL when nvds_create_batch_meta fails (171, 251) */
    GstBuffer *buf0 = gst_buffer_new_allocate(NULL, 64, NULL);
    g_fail_create_batch = 1;
    assert(btc->transform_ip(GST_BASE_TRANSFORM(el), buf0) == GST_FLOW_OK);
    gst_buffer_unref(buf0);

    /* Non-preprocessor mode: object-level tensor meta (195) + synthetic NULL frame node (255) */
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 64;
    fm->source_frame_height = 64;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    nvds_add_obj_meta_to_frame(fm, obj, nullptr);

    NvDsUserMeta *non_tensor_um = nvds_acquire_user_meta_from_pool(batch);
    non_tensor_um->base_meta.meta_type = static_cast<NvDsMetaType>(NVDS_START_USER_META + 1);
    non_tensor_um->user_meta_data = nullptr;
    nvds_add_user_meta_to_frame(fm, non_tensor_um);

    NvDsInferTensorMeta tm = {};
    tm.unique_id = 0;
    NvDsUserMeta *oum = nvds_acquire_user_meta_from_pool(batch);
    oum->base_meta.meta_type = NVDSINFER_TENSOR_OUTPUT_META;
    oum->user_meta_data = &tm;
    nvds_add_user_meta_to_obj(obj, oum);

    batch->frame_meta_list = g_list_append(batch->frame_meta_list, nullptr);
    GstBuffer *buf1 = gst_buffer_new_allocate(NULL, 64, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf1, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;
    assert(btc->transform_ip(GST_BASE_TRANSFORM(el), buf1) == GST_FLOW_OK);
    batch->frame_meta_list = g_list_remove_all(batch->frame_meta_list, nullptr);

    /* Preprocessor mode: non-ROI user meta (225), ROI with object_meta matching fm->obj_meta_list
     * (209), and non-tensor user meta inside roi->roi_user_meta_list (234) */
    g_object_set(el, "preprocessor-support", TRUE, NULL);
    NvDsUserMeta *non_roi = nvds_acquire_user_meta_from_pool(batch);
    non_roi->base_meta.meta_type = static_cast<NvDsMetaType>(NVDS_START_USER_META + 1);
    non_roi->user_meta_data = nullptr;
    nvds_add_user_meta_to_frame(fm, non_roi);

    NvDsRoiMeta roi = {};
    roi.object_meta = obj;
    NvDsUserMeta bad_rum = {};
    bad_rum.base_meta.meta_type = static_cast<NvDsMetaType>(NVDS_START_USER_META + 1);
    bad_rum.user_meta_data = nullptr;
    roi.roi_user_meta_list = g_list_append(nullptr, &bad_rum);
    NvDsUserMeta *roi_um = nvds_acquire_user_meta_from_pool(batch);
    roi_um->base_meta.meta_type = NVDS_ROI_META;
    roi_um->user_meta_data = &roi;
    nvds_add_user_meta_to_frame(fm, roi_um);

    assert(btc->transform_ip(GST_BASE_TRANSFORM(el), buf1) == GST_FLOW_OK);
    g_list_free(roi.roi_user_meta_list);
    roi.roi_user_meta_list = nullptr;
    roi_um->user_meta_data = nullptr;
    oum->user_meta_data = nullptr;

    gst_buffer_unref(buf1);
    gst_object_unref(el);
}

int main(int argc, char **argv)
{
    test_plugin_module();
    gst_init(&argc, &argv);
    assert(gst_nvdspostprocess_register(NULL));

    test_cfg_edges();
    test_hip_copy_and_datatypes();
    test_detector_resnet_classifier_seg_faults();
    test_element_faults();

    printf("test_nvdspostprocess_faults: ALL PASS\n");
    return 0;
}
