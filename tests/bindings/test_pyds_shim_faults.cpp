// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract and fault-injection tests for pyds_shim.c, schema_shim.c,
// preprocess_bridge.cpp, and analytics_bridge.cpp.
#include <dlfcn.h>
#include <gst/gst.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_analytics_meta.h"
#include "nvds_latency_meta.h"
#include "nvds_opticalflow_meta.h"
#include "nvds_tracker_meta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvdspreprocess_meta.h"

namespace {

int g_fail = 0;
int g_fail_create_batch = 0;
int g_fail_buf_alloc = 0;
int g_fail_buf_wrapped = 0;
int g_fail_buf_map = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

}  // namespace

extern "C" {

/* ELF interposers for calls inside libpyds_shim.so */
NvDsBatchMeta *nvds_create_batch_meta(guint max_batch_size)
{
    if (g_fail_create_batch > 0) {
        g_fail_create_batch--;
        return nullptr;
    }
    static auto real_fn =
        reinterpret_cast<NvDsBatchMeta *(*)(guint)>(dlsym(RTLD_NEXT, "nvds_create_batch_meta"));
    return real_fn(max_batch_size);
}

GstBuffer *gst_buffer_new_allocate(GstAllocator *alloc, gsize size, GstAllocationParams *params)
{
    if (g_fail_buf_alloc > 0) {
        g_fail_buf_alloc--;
        return nullptr;
    }
    static auto real_fn =
        reinterpret_cast<GstBuffer *(*)(GstAllocator *, gsize, GstAllocationParams *)>(
            dlsym(RTLD_NEXT, "gst_buffer_new_allocate"));
    return real_fn(alloc, size, params);
}

GstBuffer *gst_buffer_new_wrapped_full(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                       gsize offset, gsize size, gpointer user_data,
                                       GDestroyNotify notify)
{
    if (g_fail_buf_wrapped > 0) {
        g_fail_buf_wrapped--;
        return nullptr;
    }
    static auto real_fn = reinterpret_cast<GstBuffer *(*)(GstMemoryFlags, gpointer, gsize, gsize,
                                                          gsize, gpointer, GDestroyNotify)>(
        dlsym(RTLD_NEXT, "gst_buffer_new_wrapped_full"));
    return real_fn(flags, data, maxsize, offset, size, user_data, notify);
}

gboolean gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map > 0) {
        g_fail_buf_map--;
        return FALSE;
    }
    static auto real_fn = reinterpret_cast<gboolean (*)(GstBuffer *, GstMapInfo *, GstMapFlags)>(
        dlsym(RTLD_NEXT, "gst_buffer_map"));
    return real_fn(buf, info, flags);
}

/* Declarations of exported symbols in libpyds_shim.so */
void shim_obj_set_label(NvDsObjectMeta *o, const char *s);
unsigned long long shim_obj_object_id(NvDsObjectMeta *o);
float shim_obj_confidence(NvDsObjectMeta *o);
void shim_obj_bbox(NvDsObjectMeta *o, float *out);
void shim_obj_set_bbox(NvDsObjectMeta *o, const float *in);
unsigned shim_frame_num_objs(NvDsFrameMeta *f);
unsigned shim_frame_batch_id(NvDsFrameMeta *f);
int shim_frame_num(NvDsFrameMeta *f);
unsigned shim_frame_source_id(NvDsFrameMeta *f);
unsigned shim_frame_pad_index(NvDsFrameMeta *f);
unsigned long long shim_frame_buf_pts(NvDsFrameMeta *f);
const char *shim_classifier_type(NvDsClassifierMeta *c);
void shim_label_set_result(NvDsLabelInfo *l, const char *s);
unsigned shim_label_num_classes(NvDsLabelInfo *l);
const char *shim_display_text(NvDsDisplayMeta *d, int i);
void shim_display_set_text(NvDsDisplayMeta *d, int i, const char *s);
unsigned shim_display_num_lines(NvDsDisplayMeta *d);
int shim_enum_nvdsinfer_segmentation_meta(void);
int shim_enum_nvds_user_meta(void);
int shim_max_label_size(void);
int shim_max_display_elements(void);
void *shim_test_alloc_seg(unsigned w, unsigned h, unsigned classes);
void shim_test_seg_set(void *p, unsigned y, unsigned x, int cls);
void shim_test_free_seg(void *p);
unsigned shim_seg_classes(void *p);
int shim_seg_unique_id(void *p);
void *shim_seg_class_map(void *p);
void *shim_test_gst_buffer_with_batch(unsigned n);
void shim_gst_buffer_unref(void *buf);
NvBufSurface *shim_nvbuf_create(unsigned w, unsigned h);
int shim_nvbuf_destroy(NvBufSurface *s);
void *shim_nvbuf_addr(NvBufSurface *s, int index, int plane);
void *shim_nvbuf_device_addr(NvBufSurface *s, int index, int plane);
unsigned shim_nvbuf_pitch(NvBufSurface *s, int index, int plane);
unsigned shim_nvbuf_bpp(NvBufSurface *s, int index, int plane);
NvBufSurface *shim_gst_buffer_to_nvbuf(void *p);
void *shim_test_gst_buffer_with_surface(unsigned w, unsigned h);
void *shim_test_gst_buffer_with_raw_surface(unsigned w, unsigned h);
long shim_field_offset(const char *st, const char *field);
long shim_struct_size(const char *st);
void shim_text_params_set(NvOSD_TextParams *t, const char *s);
void *shim_gst_buffer_add_nvds_meta(void *buffer, void *meta_data, void *user_data, void *copy_func,
                                    void *release_func);
void *shim_nvds_set_input_system_timestamp(void *buffer, const char *element_name);
void shim_nvds_add_reference_timestamp_meta(void *buffer, const char *element_name,
                                            unsigned frame_id);
void shim_test_latency_set_ids(void *user_meta, unsigned source_id, unsigned frame_num);
double shim_test_latency_in_timestamp(void *user_meta);
void shim_test_free_tensor(void *p);
int shim_test_ntp_sync_value(void *elem);

long schema_field_offset(const char *structure, const char *field);
long schema_struct_size(const char *structure);
void schema_replace_string(char **slot, const char *value);
unsigned schema_measure_buffer_latency(void *buffer, unsigned *source_id, unsigned *frame_num,
                                       double *comp_in, double *latency, unsigned cap);
void *schema_tensor_layer_host_buffer(const NvDsInferTensorMeta *meta, unsigned index);

size_t mainstream_preprocess_roi_count(const void *ptr);
int mainstream_preprocess_roi_box(const void *ptr, size_t index, float *out);
void *mainstream_preprocess_roi_frame_meta(const void *ptr, size_t index);

const char *mainstream_analytics_obj_json(const void *ptr);
const char *mainstream_analytics_frame_json(const void *ptr);

}  // extern "C"

namespace {

void test_pyds_shim()
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    CHECK(batch != nullptr, "create batch");
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    NvDsClassifierMeta *cls = nvds_acquire_classifier_meta_from_pool(batch);
    NvDsLabelInfo *lbl = nvds_acquire_label_info_meta_from_pool(batch);
    NvDsDisplayMeta *disp = nvds_acquire_display_meta_from_pool(batch);

    shim_obj_set_label(nullptr, "x");
    obj->object_id = 42;
    obj->confidence = 0.75f;
    CHECK(shim_obj_object_id(nullptr) == 0 && shim_obj_object_id(obj) == 42, "obj_object_id");
    CHECK(shim_obj_confidence(nullptr) == 0.f && shim_obj_confidence(obj) == 0.75f,
          "obj_confidence");
    float in_box[4] = {1.f, 2.f, 3.f, 4.f};
    float out_box[4] = {};
    shim_obj_set_bbox(nullptr, in_box);
    shim_obj_set_bbox(obj, nullptr);
    shim_obj_set_bbox(obj, in_box);
    shim_obj_bbox(nullptr, out_box);
    shim_obj_bbox(obj, nullptr);
    shim_obj_bbox(obj, out_box);
    CHECK(out_box[0] == 1.f && out_box[3] == 4.f, "obj_bbox roundtrip");

    frame->num_obj_meta = 3;
    frame->batch_id = 1;
    frame->frame_num = 7;
    frame->source_id = 2;
    frame->pad_index = 4;
    frame->buf_pts = 999;
    CHECK(shim_frame_num_objs(nullptr) == 0 && shim_frame_num_objs(frame) == 3, "frame_num_objs");
    CHECK(shim_frame_batch_id(nullptr) == 0 && shim_frame_batch_id(frame) == 1, "frame_batch_id");
    CHECK(shim_frame_num(nullptr) == 0 && shim_frame_num(frame) == 7, "frame_num");
    CHECK(shim_frame_source_id(nullptr) == 0 && shim_frame_source_id(frame) == 2,
          "frame_source_id");
    CHECK(shim_frame_pad_index(nullptr) == 0 && shim_frame_pad_index(frame) == 4,
          "frame_pad_index");
    CHECK(shim_frame_buf_pts(nullptr) == 0 && shim_frame_buf_pts(frame) == 999, "frame_buf_pts");

    CHECK(shim_classifier_type(nullptr) == nullptr && shim_classifier_type(cls) == nullptr,
          "classifier_type");
    shim_label_set_result(nullptr, "cat");
    lbl->num_classes = 5;
    CHECK(shim_label_num_classes(nullptr) == 0 && shim_label_num_classes(lbl) == 5,
          "label_num_classes");

    CHECK(shim_display_text(nullptr, 0) == nullptr && shim_display_text(disp, -1) == nullptr,
          "display_text invalid");
    shim_display_set_text(nullptr, 0, "hi");
    shim_display_set_text(disp, -1, "hi");
    shim_display_set_text(disp, 0, "hello");
    CHECK(std::strcmp(shim_display_text(disp, 0), "hello") == 0, "display_text get");
    shim_display_set_text(disp, 0, nullptr);
    CHECK(std::strcmp(shim_display_text(disp, 0), "") == 0, "display_text empty");
    CHECK(shim_display_num_lines(nullptr) == 0 && shim_display_num_lines(disp) == 0,
          "display_num_lines");

    CHECK(shim_enum_nvdsinfer_segmentation_meta() == static_cast<int>(NVDSINFER_SEGMENTATION_META),
          "enum seg");
    CHECK(shim_enum_nvds_user_meta() == static_cast<int>(NVDS_USER_META), "enum user");
    CHECK(shim_max_label_size() == MAX_LABEL_SIZE, "max label");
    CHECK(shim_max_display_elements() == MAX_ELEMENTS_IN_DISPLAY_META, "max display");

    void *seg = shim_test_alloc_seg(2, 2, 4);
    shim_test_seg_set(nullptr, 0, 0, 1);
    shim_test_seg_set(seg, 9, 0, 1);
    CHECK(shim_seg_classes(nullptr) == 0 && shim_seg_classes(seg) == 4, "seg_classes");
    CHECK(shim_seg_unique_id(nullptr) == 0 && shim_seg_unique_id(seg) == 0, "seg_unique_id");
    CHECK(shim_seg_class_map(nullptr) == nullptr && shim_seg_class_map(seg) != nullptr,
          "seg_class_map");
    shim_test_free_seg(nullptr);
    shim_test_free_seg(seg);

    // Batch buffer alloc failure paths
    g_fail_create_batch = 1;
    CHECK(shim_test_gst_buffer_with_batch(1) == nullptr, "batch create_batch fail");
    g_fail_buf_alloc = 1;
    CHECK(shim_test_gst_buffer_with_batch(1) == nullptr, "batch buf alloc fail");

    // NvBufSurface error & raw-surface paths
    CHECK(shim_nvbuf_create(0, 0) == nullptr, "nvbuf create 0x0 fail");
    NvBufSurface *surf = shim_nvbuf_create(16, 8);
    CHECK(surf != nullptr, "nvbuf create ok");
    CHECK(shim_nvbuf_addr(nullptr, 0, 0) == nullptr && shim_nvbuf_addr(surf, -1, 0) == nullptr,
          "nvbuf_addr invalid");
    CHECK(shim_nvbuf_device_addr(nullptr, 0, 0) == nullptr &&
              shim_nvbuf_device_addr(surf, 0, 0) == nullptr,
          "nvbuf_device_addr invalid/system");
    // Exercise non-system branches of shim_nvbuf_device_addr
    NvBufSurfaceMemType orig_mt = surf->memType;
    surf->memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(shim_nvbuf_device_addr(surf, 0, 0) == surf->surfaceList[0].dataPtr,
          "nvbuf_device_addr dataPtr");
    surf->surfaceList[0].mappedAddr.cudaPtr = reinterpret_cast<void *>(0x1234);
    CHECK(shim_nvbuf_device_addr(surf, 0, 0) == reinterpret_cast<void *>(0x1234),
          "nvbuf_device_addr cudaPtr");
    surf->surfaceList[0].mappedAddr.cudaPtr = nullptr;
    surf->memType = orig_mt;
    CHECK(shim_nvbuf_pitch(nullptr, 0, 0) == 0 && shim_nvbuf_bpp(nullptr, 0, 0) == 0,
          "nvbuf pitch/bpp null");
    shim_nvbuf_destroy(surf);

    // gst_buffer_to_nvbuf map failure
    GstBuffer *plain = gst_buffer_new_allocate(nullptr, sizeof(NvBufSurface), nullptr);
    g_fail_buf_map = 1;
    CHECK(shim_gst_buffer_to_nvbuf(plain) == nullptr, "buffer_to_nvbuf map fail");
    gst_buffer_unref(plain);

    // test_gst_buffer_with_surface & with_raw_surface fault + success paths
    CHECK(shim_test_gst_buffer_with_surface(0, 0) == nullptr, "buf_with_surface 0x0");
    g_fail_buf_wrapped = 1;
    CHECK(shim_test_gst_buffer_with_surface(16, 8) == nullptr, "buf_with_surface wrapped fail");

    CHECK(shim_test_gst_buffer_with_raw_surface(0, 0) == nullptr, "buf_with_raw_surface 0x0");
    g_fail_buf_alloc = 1;
    CHECK(shim_test_gst_buffer_with_raw_surface(16, 8) == nullptr,
          "buf_with_raw_surface alloc fail");
    void *raw_buf = shim_test_gst_buffer_with_raw_surface(16, 8);
    CHECK(raw_buf != nullptr && shim_gst_buffer_to_nvbuf(raw_buf) != nullptr,
          "buf_with_raw_surface ok");
    shim_gst_buffer_unref(raw_buf);

    // Remaining NULL guards
    CHECK(shim_field_offset(nullptr, "x") == -1 && shim_field_offset("NoSuch", "x") == -1,
          "shim_field_offset invalid");
    CHECK(shim_struct_size(nullptr) == -1 && shim_struct_size("NoSuch") == -1,
          "shim_struct_size invalid");
    shim_text_params_set(nullptr, "x");
    CHECK(shim_gst_buffer_add_nvds_meta(nullptr, nullptr, nullptr, nullptr, nullptr) == nullptr,
          "add_nvds_meta null");
    CHECK(shim_nvds_set_input_system_timestamp(nullptr, "el") == nullptr, "set_input_ts null");
    shim_nvds_add_reference_timestamp_meta(nullptr, "el", 0);
    shim_test_latency_set_ids(nullptr, 0, 0);
    CHECK(shim_test_latency_in_timestamp(nullptr) == 0.0, "latency_in_ts null");
    shim_test_free_tensor(nullptr);
    CHECK(shim_test_ntp_sync_value(nullptr) == -1, "ntp_sync_value null");

    nvds_add_frame_meta_to_batch(batch, frame);
    nvds_add_obj_meta_to_frame(frame, obj, nullptr);
    nvds_add_classifier_meta_to_object(obj, cls);
    nvds_add_label_info_meta_to_classifier(cls, lbl);
    nvds_add_display_meta_to_frame(frame, disp);
    nvds_destroy_batch_meta(batch);
}

void test_schema_shim()
{
    CHECK(schema_field_offset(nullptr, "type") == -1, "schema_field_offset null");
    CHECK(schema_field_offset("NoSuchStruct", "type") == -1, "schema_field_offset unknown");

    CHECK(schema_struct_size(nullptr) == -1, "schema_struct_size null");
    static const char *const kStructs[] = {
        "NvDsRect",
        "NvDsEventMsgMeta",
        "NvDsVehicleObject",
        "NvDsPersonObject",
        "CustomDataStruct",
        "NvDsTargetMiscDataBatch",
        "NvDsTargetMiscDataStream",
        "NvDsTargetMiscDataObject",
        "NvDsTargetMiscDataFrame",
        "NvDsOpticalFlowMeta",
    };
    for (const char *name : kStructs)
        CHECK(schema_struct_size(name) > 0, name);
    CHECK(schema_struct_size("UnknownStruct") == -1, "schema_struct_size unknown");

    schema_replace_string(nullptr, "abc");

    unsigned sid = 0, fnum = 0;
    double cin = 0.0, lat = 0.0;
    CHECK(schema_measure_buffer_latency(nullptr, &sid, &fnum, &cin, &lat, 1) == 0,
          "measure_latency null buf");
    GstBuffer *nobatch = gst_buffer_new();
    CHECK(schema_measure_buffer_latency(nobatch, &sid, &fnum, &cin, &lat, 1) == 0,
          "measure_latency no batch meta");
    gst_buffer_unref(nobatch);

    // schema_tensor_layer_host_buffer fallback to output_layers_info[i].buffer
    NvDsInferLayerInfo linfo = {};
    float val = 1.0f;
    linfo.buffer = &val;
    NvDsInferTensorMeta tmeta = {};
    tmeta.num_output_layers = 1;
    tmeta.output_layers_info = &linfo;
    CHECK(schema_tensor_layer_host_buffer(&tmeta, 0) == &val, "tensor host_buffer fallback");
}

void test_preprocess_and_analytics_bridges()
{
    float box[4] = {};
    CHECK(mainstream_preprocess_roi_count(nullptr) == 0, "preprocess roi_count null");
    CHECK(mainstream_preprocess_roi_box(nullptr, 0, box) == 0, "preprocess roi_box null");
    CHECK(mainstream_preprocess_roi_frame_meta(nullptr, 0) == nullptr, "preprocess frame null");

    GstNvDsPreProcessBatchMeta pm;
    NvDsRoiMeta roi = {};
    roi.roi.left = 10.f;
    roi.roi.top = 20.f;
    roi.roi.width = 30.f;
    roi.roi.height = 40.f;
    pm.roi_vector.push_back(roi);
    CHECK(mainstream_preprocess_roi_count(&pm) == 1, "preprocess roi_count 1");
    CHECK(mainstream_preprocess_roi_box(&pm, 0, nullptr) == 0, "preprocess roi_box null out");
    CHECK(mainstream_preprocess_roi_box(&pm, 5, box) == 0, "preprocess roi_box oob");
    CHECK(mainstream_preprocess_roi_box(&pm, 0, box) == 1 && box[0] == 10.f && box[3] == 40.f,
          "preprocess roi_box ok");

    // analytics_bridge.cpp quote escaping (\", \\, control char < 0x20)
    NvDsAnalyticsObjInfo obj;
    obj.roiStatus = {"r\"1", "r\\2"};
    obj.ocStatus = {"oc\x01\n"};
    obj.lcStatus = {"lc"};
    obj.dirStatus = "north\"\\";
    obj.objStatus = "ok\t";
    obj.unique_id = 7;
    const char *json = mainstream_analytics_obj_json(&obj);
    CHECK(json != nullptr && std::strstr(json, "\\\"") != nullptr &&
              std::strstr(json, "\\\\") != nullptr && std::strstr(json, "\\u0001") != nullptr,
          "analytics obj json escapes");

    NvDsAnalyticsFrameMeta fm;
    fm.ocStatus["z"] = true;
    fm.objInROIcnt["a"] = 2;
    fm.objLCCurrCnt["b"] = 1;
    fm.objLCCumCnt["c"] = 3;
    fm.objCnt[0] = 4;
    fm.unique_id = 7;
    CHECK(mainstream_analytics_frame_json(&fm) != nullptr, "analytics frame json");
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_pyds_shim();
    test_schema_shim();
    test_preprocess_and_analytics_bridges();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("pyds_shim faults: all checks passed\n");
    return 0;
}
