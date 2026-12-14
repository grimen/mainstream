// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Contract and fault-injection tests for nvds3dfilter, nvds3dmixer,
// ds3d_cfg, ds3d_datamap, ds3d_lidar_infer, and the gstnvds3d plugin.
#include <dlfcn.h>
#include <gst/app/gstappsrc.h>
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <migraphx/migraphx.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <ds3d/common/common.h>
#include <ds3d/common/hpp/dataloader.hpp>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/impl/impl_frames.h>
#include <ds3d/gst/nvds3d_gst_plugin.h>
#include <ds3d/gst/nvds3d_meta.h>

#include "ds3d_buf.h"
#include "ds3d_cfg.h"
#include "ds3d_hip.h"
#include "gstnvds3dfilter.h"
#include "gstnvds3dmixer.h"

namespace {

int g_fail = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int g_fail_buf_alloc = 0;
int g_fail_buf_map_countdown = 0;
int g_shrink_write_map = 0;
int g_fail_add_meta = 0;
int g_fail_meta_register = 0;
int g_fail_appsrc_push = 0;
int g_fail_pad_new_from_template = 0;
int g_fail_element_add_pad = 0;
int g_mock_mgx = 0;

void *const kFakeMgxHandle = reinterpret_cast<void *>(0x12345678);

int g_mgx_fail_opts_create = 0;
int g_mgx_fail_parse = 0;
int g_mgx_fail_copts_create = 0;
int g_mgx_fail_copts_offload = 0;
int g_mgx_fail_target_create = 0;
int g_mgx_fail_compile = 0;
int g_mgx_fail_shape_create_at = 0;
int g_mgx_shape_create_calls = 0;
int g_mgx_fail_arg_create_at = 0;
int g_mgx_arg_create_calls = 0;
int g_mgx_fail_params_create = 0;
int g_mgx_fail_params_add_at = 0;
int g_mgx_params_add_calls = 0;
int g_mgx_fail_run = 0;
int g_mgx_fail_args_size = 0;
int g_mgx_fail_args_get = 0;
int g_mgx_fail_arg_shape = 0;
int g_mgx_fail_shape_type = 0;
int g_mgx_fail_shape_bytes = 0;
int g_mgx_fail_arg_buffer = 0;

std::vector<float> g_mgx_out_boxes;
int32_t g_mgx_out_count = 0;

struct FakeShape {
    migraphx_shape_datatype_t dtype;
    size_t bytes;
};

struct FakeArg {
    FakeShape shape;
    void *data;
};

struct FakeOutputs {
    FakeArg args[2];
};

static int g_dummy_obj = 0;

void reset_mgx_faults()
{
    g_mgx_fail_opts_create = 0;
    g_mgx_fail_parse = 0;
    g_mgx_fail_copts_create = 0;
    g_mgx_fail_copts_offload = 0;
    g_mgx_fail_target_create = 0;
    g_mgx_fail_compile = 0;
    g_mgx_fail_shape_create_at = 0;
    g_mgx_shape_create_calls = 0;
    g_mgx_fail_arg_create_at = 0;
    g_mgx_arg_create_calls = 0;
    g_mgx_fail_params_create = 0;
    g_mgx_fail_params_add_at = 0;
    g_mgx_params_add_calls = 0;
    g_mgx_fail_run = 0;
    g_mgx_fail_args_size = 0;
    g_mgx_fail_args_get = 0;
    g_mgx_fail_arg_shape = 0;
    g_mgx_fail_shape_type = 0;
    g_mgx_fail_shape_bytes = 0;
    g_mgx_fail_arg_buffer = 0;
}

migraphx_status mock_opts_create(migraphx_onnx_options_t *out)
{
    if (g_mgx_fail_opts_create)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_onnx_options_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_opts_destroy(migraphx_onnx_options_t)
{
    return migraphx_status_success;
}
migraphx_status mock_parse(migraphx_program_t *out, const char *, migraphx_onnx_options_t)
{
    if (g_mgx_fail_parse)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_program_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_copts_create(migraphx_compile_options_t *out)
{
    if (g_mgx_fail_copts_create)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_compile_options_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_copts_destroy(migraphx_compile_options_t)
{
    return migraphx_status_success;
}
migraphx_status mock_copts_offload(migraphx_compile_options_t, bool)
{
    return g_mgx_fail_copts_offload ? migraphx_status_bad_param : migraphx_status_success;
}
migraphx_status mock_target_create(migraphx_target_t *out, const char *)
{
    if (g_mgx_fail_target_create)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_target_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_target_destroy(migraphx_target_t)
{
    return migraphx_status_success;
}
migraphx_status mock_compile(migraphx_program_t, migraphx_target_t, migraphx_compile_options_t)
{
    return g_mgx_fail_compile ? migraphx_status_bad_param : migraphx_status_success;
}
migraphx_status mock_prog_destroy(migraphx_program_t)
{
    return migraphx_status_success;
}
migraphx_status mock_shape_create(migraphx_shape_t *out, migraphx_shape_datatype_t, size_t *,
                                  size_t)
{
    g_mgx_shape_create_calls++;
    if (g_mgx_fail_shape_create_at == g_mgx_shape_create_calls)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_shape_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_shape_destroy(migraphx_shape_t)
{
    return migraphx_status_success;
}
migraphx_status mock_arg_create(migraphx_argument_t *out, const_migraphx_shape_t, void *)
{
    g_mgx_arg_create_calls++;
    if (g_mgx_fail_arg_create_at == g_mgx_arg_create_calls)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_argument_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_arg_destroy(migraphx_argument_t)
{
    return migraphx_status_success;
}
migraphx_status mock_params_create(migraphx_program_parameters_t *out)
{
    if (g_mgx_fail_params_create)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<migraphx_program_parameters_t>(&g_dummy_obj);
    return migraphx_status_success;
}
migraphx_status mock_params_destroy(migraphx_program_parameters_t)
{
    return migraphx_status_success;
}
migraphx_status mock_params_add(migraphx_program_parameters_t, const char *,
                                const_migraphx_argument_t)
{
    g_mgx_params_add_calls++;
    if (g_mgx_fail_params_add_at == g_mgx_params_add_calls)
        return migraphx_status_bad_param;
    return migraphx_status_success;
}
migraphx_status mock_run(migraphx_arguments_t *out, migraphx_program_t,
                         migraphx_program_parameters_t)
{
    if (g_mgx_fail_run)
        return migraphx_status_bad_param;
    auto *res = new FakeOutputs();
    res->args[0].shape.dtype = migraphx_shape_float_type;
    res->args[0].shape.bytes = g_mgx_out_boxes.size() * sizeof(float);
    res->args[0].data = g_mgx_out_boxes.empty() ? static_cast<void *>(&g_dummy_obj)
                                                : static_cast<void *>(g_mgx_out_boxes.data());
    res->args[1].shape.dtype = migraphx_shape_int32_type;
    res->args[1].shape.bytes = sizeof(int32_t);
    res->args[1].data = &g_mgx_out_count;
    *out = reinterpret_cast<migraphx_arguments_t>(res);
    return migraphx_status_success;
}
migraphx_status mock_args_destroy(migraphx_arguments_t a)
{
    delete reinterpret_cast<FakeOutputs *>(a);
    return migraphx_status_success;
}
migraphx_status mock_args_size(size_t *out, migraphx_arguments_t)
{
    if (g_mgx_fail_args_size)
        return migraphx_status_bad_param;
    *out = 2;
    return migraphx_status_success;
}
migraphx_status mock_args_get(const_migraphx_argument_t *out, migraphx_arguments_t a, size_t idx)
{
    if (g_mgx_fail_args_get)
        return migraphx_status_bad_param;
    auto *res = reinterpret_cast<FakeOutputs *>(a);
    *out = reinterpret_cast<const_migraphx_argument_t>(&res->args[idx]);
    return migraphx_status_success;
}
migraphx_status mock_arg_shape(const_migraphx_shape_t *out, const_migraphx_argument_t a)
{
    if (g_mgx_fail_arg_shape)
        return migraphx_status_bad_param;
    const auto *arg = reinterpret_cast<const FakeArg *>(a);
    *out = reinterpret_cast<const_migraphx_shape_t>(&arg->shape);
    return migraphx_status_success;
}
migraphx_status mock_shape_type(migraphx_shape_datatype_t *out, const_migraphx_shape_t s)
{
    if (g_mgx_fail_shape_type)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<const FakeShape *>(s)->dtype;
    return migraphx_status_success;
}
migraphx_status mock_shape_bytes(size_t *out, const_migraphx_shape_t s)
{
    if (g_mgx_fail_shape_bytes)
        return migraphx_status_bad_param;
    *out = reinterpret_cast<const FakeShape *>(s)->bytes;
    return migraphx_status_success;
}
migraphx_status mock_arg_buffer(char **out, const_migraphx_argument_t a)
{
    if (g_mgx_fail_arg_buffer)
        return migraphx_status_bad_param;
    *out = static_cast<char *>(reinterpret_cast<const FakeArg *>(a)->data);
    return migraphx_status_success;
}

}  // namespace

extern "C" {
GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *alloc, gsize size,
                                          GstAllocationParams *params);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *alloc, gsize size,
                                          GstAllocationParams *params)
{
    if (g_fail_buf_alloc > 0) {
        g_fail_buf_alloc--;
        return nullptr;
    }
    return __real_gst_buffer_new_allocate(alloc, size, params);
}

gboolean __real_gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map_countdown > 0) {
        g_fail_buf_map_countdown--;
        if (g_fail_buf_map_countdown == 0)
            return FALSE;
    }
    gboolean ok = __real_gst_buffer_map(buf, info, flags);
    if (ok && g_shrink_write_map > 0 && (flags & GST_MAP_WRITE)) {
        g_shrink_write_map--;
        if (info->size > 4)
            info->size = 4;
    }
    return ok;
}

GstMeta *__real_gst_buffer_add_meta(GstBuffer *buf, const GstMetaInfo *info, gpointer params);
GstMeta *__wrap_gst_buffer_add_meta(GstBuffer *buf, const GstMetaInfo *info, gpointer params)
{
    if (g_fail_add_meta > 0) {
        g_fail_add_meta--;
        return nullptr;
    }
    return __real_gst_buffer_add_meta(buf, info, params);
}

const GstMetaInfo *__real_gst_meta_register(GType api, const gchar *impl, gsize size,
                                            GstMetaInitFunction init, GstMetaFreeFunction free_fn,
                                            GstMetaTransformFunction transform);
const GstMetaInfo *__wrap_gst_meta_register(GType api, const gchar *impl, gsize size,
                                            GstMetaInitFunction init, GstMetaFreeFunction free_fn,
                                            GstMetaTransformFunction transform)
{
    if (g_fail_meta_register > 0) {
        g_fail_meta_register--;
        return nullptr;
    }
    return __real_gst_meta_register(api, impl, size, init, free_fn, transform);
}

GstFlowReturn __real_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *buf);
GstFlowReturn __wrap_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *buf)
{
    if (g_fail_appsrc_push > 0) {
        g_fail_appsrc_push--;
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    return __real_gst_app_src_push_buffer(src, buf);
}

GstPad *__real_gst_pad_new_from_template(GstPadTemplate *templ, const gchar *name);
GstPad *__wrap_gst_pad_new_from_template(GstPadTemplate *templ, const gchar *name)
{
    if (g_fail_pad_new_from_template > 0) {
        g_fail_pad_new_from_template--;
        return nullptr;
    }
    return __real_gst_pad_new_from_template(templ, name);
}

gboolean __real_gst_element_add_pad(GstElement *element, GstPad *pad);
gboolean __wrap_gst_element_add_pad(GstElement *element, GstPad *pad)
{
    if (g_fail_element_add_pad > 0) {
        g_fail_element_add_pad--;
        gst_object_unref(pad);
        return FALSE;
    }
    return __real_gst_element_add_pad(element, pad);
}

void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (file && std::strstr(file, "migraphx")) {
        if (g_mock_mgx == 1)
            return nullptr;
        if (g_mock_mgx == 2)
            return kFakeMgxHandle;
    }
    return __real_dlopen(file, mode);
}

void *__real_dlsym(void *handle, const char *sym);
void *__wrap_dlsym(void *handle, const char *sym)
{
    if (handle == kFakeMgxHandle && sym) {
        if (std::strcmp(sym, "migraphx_parse_onnx") == 0)
            return reinterpret_cast<void *>(mock_parse);
        if (std::strcmp(sym, "migraphx_onnx_options_create") == 0)
            return reinterpret_cast<void *>(mock_opts_create);
        if (std::strcmp(sym, "migraphx_onnx_options_destroy") == 0)
            return reinterpret_cast<void *>(mock_opts_destroy);
        if (std::strcmp(sym, "migraphx_compile_options_create") == 0)
            return reinterpret_cast<void *>(mock_copts_create);
        if (std::strcmp(sym, "migraphx_compile_options_destroy") == 0)
            return reinterpret_cast<void *>(mock_copts_destroy);
        if (std::strcmp(sym, "migraphx_compile_options_set_offload_copy") == 0)
            return reinterpret_cast<void *>(mock_copts_offload);
        if (std::strcmp(sym, "migraphx_target_create") == 0)
            return reinterpret_cast<void *>(mock_target_create);
        if (std::strcmp(sym, "migraphx_target_destroy") == 0)
            return reinterpret_cast<void *>(mock_target_destroy);
        if (std::strcmp(sym, "migraphx_program_compile") == 0)
            return reinterpret_cast<void *>(mock_compile);
        if (std::strcmp(sym, "migraphx_program_destroy") == 0)
            return reinterpret_cast<void *>(mock_prog_destroy);
        if (std::strcmp(sym, "migraphx_shape_create") == 0)
            return reinterpret_cast<void *>(mock_shape_create);
        if (std::strcmp(sym, "migraphx_shape_destroy") == 0)
            return reinterpret_cast<void *>(mock_shape_destroy);
        if (std::strcmp(sym, "migraphx_argument_create") == 0)
            return reinterpret_cast<void *>(mock_arg_create);
        if (std::strcmp(sym, "migraphx_argument_destroy") == 0)
            return reinterpret_cast<void *>(mock_arg_destroy);
        if (std::strcmp(sym, "migraphx_argument_buffer") == 0)
            return reinterpret_cast<void *>(mock_arg_buffer);
        if (std::strcmp(sym, "migraphx_argument_shape") == 0)
            return reinterpret_cast<void *>(mock_arg_shape);
        if (std::strcmp(sym, "migraphx_program_parameters_create") == 0)
            return reinterpret_cast<void *>(mock_params_create);
        if (std::strcmp(sym, "migraphx_program_parameters_destroy") == 0)
            return reinterpret_cast<void *>(mock_params_destroy);
        if (std::strcmp(sym, "migraphx_program_parameters_add") == 0)
            return reinterpret_cast<void *>(mock_params_add);
        if (std::strcmp(sym, "migraphx_program_run") == 0)
            return reinterpret_cast<void *>(mock_run);
        if (std::strcmp(sym, "migraphx_arguments_destroy") == 0)
            return reinterpret_cast<void *>(mock_args_destroy);
        if (std::strcmp(sym, "migraphx_arguments_size") == 0)
            return reinterpret_cast<void *>(mock_args_size);
        if (std::strcmp(sym, "migraphx_arguments_get") == 0)
            return reinterpret_cast<void *>(mock_args_get);
        if (std::strcmp(sym, "migraphx_shape_type") == 0)
            return reinterpret_cast<void *>(mock_shape_type);
        if (std::strcmp(sym, "migraphx_shape_bytes") == 0)
            return reinterpret_cast<void *>(mock_shape_bytes);
    }
    return __real_dlsym(handle, sym);
}
}  // extern "C"

namespace {

class DummyLoader : public ds3d::abiDataLoader {
  public:
    void setUserData_i(const ds3d::abiRefAny *) override
    {
    }
    const ds3d::abiRefAny *getUserData_i() const override
    {
        return nullptr;
    }
    void setErrorCallback_i(const ds3d::abiErrorCB &) override
    {
    }
    ds3d::ErrCode start_i(const char *, uint32_t, const char *) override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode readData_i(ds3d::abiRefDataMap *&datamap) override
    {
        datamap = NvDs3d_CreateDataHashMap();
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode readDataAsync_i(const ds3d::abiOnDataCB *) override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode stop_i() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode flush_i() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::State state_i() const override
    {
        return ds3d::State::kRunning;
    }
    const char *getCaps_i(ds3d::CapsPort) const override
    {
        return "ds3d/datamap";
    }
};

class ReadOnlyDataMap : public ds3d::abiDataMap {
  public:
    explicit ReadOnlyDataMap(ds3d::abiRefDataMap *inner) : inner_(inner)
    {
    }
    ~ReadOnlyDataMap() override
    {
        if (inner_)
            inner_->destroy();
    }
    ds3d::ErrCode setBuf_i(const char *, ds3d::TIdType, ds3d::abiRefAny *) override
    {
        return ds3d::ErrCode::kUnknown;
    }
    ds3d::ErrCode getBuf_i(const char *key, ds3d::TIdType tid,
                           const ds3d::abiRefAny *&data) const override
    {
        return inner_->data()->getBuf_i(key, tid, data);
    }
    ds3d::ErrCode removeBuf_i(const char *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    bool has_i(const char *key) const override
    {
        return inner_->data()->has_i(key);
    }
    ds3d::ErrCode clear_i() override
    {
        return ds3d::ErrCode::kGood;
    }
    ds3d::ErrCode copy_i(ds3d::abiDataMap *, ds3d::DataMapPolicy, char *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    ds3d::ErrCode copy_i(ds3d::abiDataMap *, const char *, ds3d::DataMapPolicy, char *) override
    {
        return ds3d::ErrCode::kUnsupported;
    }
    int32_t getSize_i() override
    {
        return inner_->data()->getSize_i();
    }
    void printDebug_i() const override
    {
    }

  private:
    ds3d::abiRefDataMap *inner_;
};

void test_plugin_so_in_child()
{
#ifdef DS3D_PLUGIN_SO
    pid_t pid = fork();
    CHECK(pid >= 0, "fork plugin child");
    if (pid == 0) {
        void *h = dlopen(DS3D_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h)
            exit(2);
        using DescFn = const GstPluginDesc *(*)();
        using RegFn = gboolean (*)();
        auto get_desc = reinterpret_cast<DescFn>(dlsym(h, "gst_plugin_nvds3d_get_desc"));
        auto reg_fn = reinterpret_cast<RegFn>(dlsym(h, "gst_plugin_nvds3d_register"));
        if (!get_desc || !reg_fn)
            exit(3);
        const GstPluginDesc *d = get_desc();
        if (!d || !d->name)
            exit(4);
        if (!reg_fn())
            exit(5);
        dlclose(h);
        exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "plugin dlopen + register");
#endif
}

void test_meta_register_fail_in_child()
{
    pid_t pid = fork();
    CHECK(pid >= 0, "fork meta_register child");
    if (pid == 0) {
        g_fail_meta_register = 1;
        ds3d::abiRefDataMap *m = NvDs3d_CreateDataHashMap();
        GstBuffer *buf = nullptr;
        ds3d::ErrCode rc = NvDs3D_CreateGstBuf(buf, m, false);
        m->destroy();
        exit(rc == ds3d::ErrCode::kGst && buf == nullptr ? 0 : 1);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "meta_register fail returns kGst");
}

void test_cfg_faults()
{
    gst_nvds3d_cfg_init(nullptr);
    GstNvDs3dCfg cfg;
    CHECK(!gst_nvds3d_cfg_parse("transform: scale\n", nullptr), "cfg_parse null out");
    CHECK(gst_nvds3d_cfg_parse(nullptr, &cfg), "cfg_parse null yaml");
    CHECK(gst_nvds3d_cfg_parse("", &cfg), "cfg_parse empty yaml");

    CHECK(!gst_nvds3d_cfg_parse_file(nullptr, &cfg), "cfg_parse_file null path");
    CHECK(!gst_nvds3d_cfg_parse_file("", &cfg), "cfg_parse_file empty path");
    CHECK(!gst_nvds3d_cfg_parse_file("/nonexistent/ds3d.yaml", &cfg), "cfg_parse_file missing");
    CHECK(!gst_nvds3d_cfg_parse_file("/nonexistent/ds3d.yaml", nullptr), "cfg_parse_file null out");

    // Trailing quote/space/CR in scan_scalars + invalid float in postprocess_score_thresh
    CHECK(gst_nvds3d_cfg_parse("onnx_file: 'model.onnx' \r\n"
                               "config_path: \"/tmp/cfg.yaml\" \r\n"
                               "postprocess_score_thresh: not_a_float\n"
                               "transform: [1, 2]\n"
                               "scale: not_a_float\n"
                               "gpu_id: not_a_uint\n"
                               "mem_type: gpu\n"
                               "force_sync: \"1\"\n",
                               &cfg),
          "cfg_parse scalar/type errors + mem gpu + force_sync 1");
    CHECK(cfg.mem == GST_NVDS3D_MEM_HIP, "mem_type gpu");
    CHECK(cfg.force_sync == TRUE, "force_sync string 1");
    CHECK(std::strcmp(cfg.onnx_file, "model.onnx") == 0, "trimmed onnx_file");

    CHECK(gst_nvds3d_cfg_parse("force_sync: \"0\"\n", &cfg), "force_sync string 0");
    CHECK(cfg.force_sync == FALSE, "force_sync false");
    CHECK(gst_nvds3d_cfg_parse("force_sync: maybe\n", &cfg), "force_sync invalid string");
    CHECK(gst_nvds3d_cfg_parse("force_sync: [1, 2]\n", &cfg), "force_sync sequence");

    // Multi-doc with leading null/non-map docs and fallback doc without matching type
    CHECK(gst_nvds3d_cfg_parse(
              "---\nnull\n---\n- 1\n---\ntype: other\nscale: 2.0\n---\ntype: other2\n", &cfg),
          "multi-doc null + non-map + non-matching");
    // Only null / non-map docs
    CHECK(gst_nvds3d_cfg_parse("null\n", &cfg), "only null doc");
    CHECK(gst_nvds3d_cfg_parse("---\n~\n", &cfg), "only tilde doc");
    CHECK(gst_nvds3d_cfg_parse("- 1\n", &cfg), "sequence-only doc");
    // Invalid YAML with and without onnx_file scalar fallback
    CHECK(!gst_nvds3d_cfg_parse("a: [\n", &cfg), "invalid yaml no onnx_file");
    CHECK(gst_nvds3d_cfg_parse("a: [\nonnx_file: fallback.onnx\n", &cfg),
          "invalid yaml with onnx_file fallback");
    CHECK(std::strcmp(cfg.onnx_file, "fallback.onnx") == 0, "fallback onnx_file");
}

void test_datamap_faults()
{
    // Unsupported batch meta stubs
    NvDsBatchMeta *bm = reinterpret_cast<NvDsBatchMeta *>(0x1);
    CHECK(NvDs3D_CreateEmptyBatchMeta(nullptr, bm, 1) == ds3d::ErrCode::kUnsupported &&
              bm == nullptr,
          "CreateEmptyBatchMeta unsupported");
    CHECK(NvDs3D_BatchMeta_SetDataMapAsMeta(nullptr, nullptr) == ds3d::ErrCode::kUnsupported,
          "BatchMeta_SetDataMapAsMeta unsupported");

    // gst_nvds3d_buf_merge null / empty
    CHECK(gst_nvds3d_buf_merge(nullptr, 1) == nullptr, "merge null bufs");
    GstBuffer *dummy_arr[1] = {nullptr};
    CHECK(gst_nvds3d_buf_merge(dummy_arr, 0) == nullptr, "merge 0 bufs");

    // NvDs3D_CreateGstBuf map failure & add_meta failure
    ds3d::abiRefDataMap *m = NvDs3d_CreateDataHashMap();
    GstBuffer *buf = nullptr;
    g_fail_buf_map_countdown = 1;
    CHECK(NvDs3D_CreateGstBuf(buf, m, false) == ds3d::ErrCode::kMem && buf == nullptr,
          "CreateGstBuf map fail");
    g_fail_add_meta = 1;
    CHECK(NvDs3D_CreateGstBuf(buf, m, false) == ds3d::ErrCode::kGst && buf == nullptr,
          "CreateGstBuf add_meta fail");
    CHECK(NvDs3D_CreateGstBuf(buf, m, false) == ds3d::ErrCode::kGood && buf != nullptr,
          "CreateGstBuf ok");

    // meta_transform non-copy quark and add_meta fail
    const GstMetaInfo *info = gst_meta_get_info("NvDs3DDataMapMeta");
    CHECK(info != nullptr, "NvDs3DDataMapMeta registered");
    GstMeta *meta = gst_buffer_get_meta(buf, info->api);
    GstBuffer *dst = gst_buffer_new();
    CHECK(info->transform_func(dst, meta, buf, g_quark_from_static_string("other"), nullptr) ==
              FALSE,
          "meta_transform non-copy");
    g_fail_add_meta = 1;
    CHECK(info->transform_func(dst, meta, buf, g_quark_from_static_string("gst-copy"), nullptr) ==
              FALSE,
          "meta_transform add_meta fail");
    gst_buffer_unref(dst);

    // gst_nvds3d_buf_merge failure when NvDs3D_CreateGstBuf fails
    g_fail_buf_alloc = 1;
    CHECK(gst_nvds3d_buf_merge(&buf, 1) == nullptr, "merge CreateGstBuf fail");

    // NvDs3D_Find1stDataMap on meta with map == nullptr
    GstBuffer *empty_meta_buf = gst_buffer_new();
    gst_buffer_add_meta(empty_meta_buf, info, nullptr);
    const ds3d::abiRefDataMap *found = nullptr;
    CHECK(NvDs3D_Find1stDataMap(empty_meta_buf, found) == ds3d::ErrCode::kNotFound,
          "Find1stDataMap null meta->map");
    gst_buffer_unref(empty_meta_buf);

    // Raw buffer (no meta) with gst_buffer_map failure for IsDs3DBuf and Find1stDataMap
    GstBuffer *raw = gst_buffer_new_allocate(nullptr, sizeof(NvDs3DBuffer), nullptr);
    g_fail_buf_map_countdown = 1;
    CHECK(!NvDs3D_IsDs3DBuf(raw), "IsDs3DBuf map fail");
    g_fail_buf_map_countdown = 1;
    CHECK(NvDs3D_Find1stDataMap(raw, found) == ds3d::ErrCode::kGst, "Find1stDataMap map fail");
    gst_buffer_unref(raw);
    gst_buffer_unref(buf);
    m->destroy();

    // on_need_data: CreateGstBuf failure + push_buffer failure
    GstElement *src_el = gst_element_factory_make("appsrc", "fault_appsrc");
    CHECK(src_el != nullptr, "appsrc make");
    if (src_el) {
        auto *ref = ds3d::NewAbiRef<ds3d::abiDataLoader>(new DummyLoader());
        CHECK(NvDs3D_GstAppSrcSetDataloader(GST_APP_SRC(src_el), ref) == ds3d::ErrCode::kGood,
              "SetDataloader");
        g_fail_buf_alloc = 1;
        g_signal_emit_by_name(src_el, "need-data", static_cast<guint>(0));
        g_fail_appsrc_push = 1;
        g_signal_emit_by_name(src_el, "need-data", static_cast<guint>(0));
        gst_object_unref(src_el);
    }
}

void test_filter_and_mixer_faults()
{
    CHECK(gst_nvds3d_register(nullptr), "register ds3d");

    // nvds3dfilter faults
    GstElement *flt = gst_element_factory_make("nvds3dfilter", "flt_fault");
    CHECK(flt != nullptr, "make nvds3dfilter");
    if (flt) {
        g_object_set(flt, "config-file", "/nonexistent/ds3d_flt.yaml", "config-content", "a: [\n",
                     nullptr);
        GObjectClass *oc = G_OBJECT_GET_CLASS(flt);
        GParamSpec *pspec = g_object_class_find_property(oc, "config-file");
        GValue v = G_VALUE_INIT;
        g_value_init(&v, G_TYPE_STRING);
        oc->set_property(G_OBJECT(flt), 999, &v, pspec);
        oc->get_property(G_OBJECT(flt), 999, &v, pspec);
        g_value_unset(&v);

        GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(flt);
        GstCaps *caps = gst_caps_from_string("ds3d/datamap");
        gsize sz = 0;
        CHECK(btc->get_unit_size(GST_BASE_TRANSFORM(flt), caps, nullptr) == FALSE,
              "get_unit_size null");
        CHECK(btc->get_unit_size(GST_BASE_TRANSFORM(flt), caps, &sz) == TRUE && sz == 12,
              "get_unit_size valid");
        gst_caps_unref(caps);
        gst_object_unref(flt);
    }

    // nvds3dmixer faults
    GstElement *mix = gst_element_factory_make("nvds3dmixer", "mix_fault");
    CHECK(mix != nullptr, "make nvds3dmixer");
    if (mix) {
        g_object_set(mix, "config-file", "/nonexistent/ds3d_mix.yaml", "config-content", "a: [\n",
                     nullptr);
        GObjectClass *oc = G_OBJECT_GET_CLASS(mix);
        GParamSpec *pspec = g_object_class_find_property(oc, "config-file");
        GValue v = G_VALUE_INIT;
        g_value_init(&v, G_TYPE_STRING);
        oc->set_property(G_OBJECT(mix), 999, &v, pspec);
        oc->get_property(G_OBJECT(mix), 999, &v, pspec);
        g_value_unset(&v);

        GstElementClass *ec = GST_ELEMENT_GET_CLASS(mix);
        GstPadTemplate *sink_t = gst_element_class_get_pad_template(ec, "sink_%u");
        GstPadTemplate *src_t = gst_element_class_get_pad_template(ec, "src");

        CHECK(ec->request_new_pad(mix, nullptr, nullptr, nullptr) == nullptr, "req null tmpl");
        CHECK(ec->request_new_pad(mix, src_t, nullptr, nullptr) == nullptr, "req src tmpl");
        CHECK(ec->request_new_pad(mix, sink_t, "badname", nullptr) == nullptr, "req bad name");
        CHECK(ec->request_new_pad(mix, sink_t, "sink_0extra", nullptr) == nullptr,
              "req trailing junk name");
        g_fail_pad_new_from_template = 1;
        CHECK(ec->request_new_pad(mix, sink_t, "sink_0", nullptr) == nullptr,
              "req pad_new_from_template fail");
        g_fail_element_add_pad = 1;
        CHECK(ec->request_new_pad(mix, sink_t, "sink_0", nullptr) == nullptr,
              "req element_add_pad fail");

        // Force sync mixing fault paths
        g_object_set(mix, "config-content", "config_body:\n  force_sync: true\n", nullptr);
        GstPad *p0 = gst_element_request_pad_simple(mix, "sink_0");
        GstPad *p1 = gst_element_request_pad_simple(mix, "sink_1");
        CHECK(p0 != nullptr && p1 != nullptr, "request sink_0 and sink_1");

        auto push_pair = [&]() {
            GstBuffer *b0 = gst_buffer_new_allocate(nullptr, 12, nullptr);
            GstBuffer *b1 = gst_buffer_new_allocate(nullptr, 12, nullptr);
            gst_pad_chain(p0, b0);
            return gst_pad_chain(p1, b1);
        };

        // 1. out alloc fails (line 180)
        GstBuffer *b0 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        GstBuffer *b1 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        gst_pad_chain(p0, b0);
        g_fail_buf_alloc = 1;
        CHECK(gst_pad_chain(p1, b1) == GST_FLOW_ERROR, "mix out alloc fail");

        // 2. out write map fails (line 183)
        b0 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        b1 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        gst_pad_chain(p0, b0);
        g_fail_buf_map_countdown = 1;
        CHECK(gst_pad_chain(p1, b1) == GST_FLOW_ERROR, "mix out map fail");

        // 3. input read map fails (line 188, mapped=TRUE cleanup at line 215/217)
        b0 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        b1 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        gst_pad_chain(p0, b0);
        g_fail_buf_map_countdown = 2;
        CHECK(gst_pad_chain(p1, b1) == GST_FLOW_ERROR, "mix in map fail");

        // 4. wmap.size < rmap.size overflow check (lines 190-191)
        b0 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        b1 = gst_buffer_new_allocate(nullptr, 12, nullptr);
        gst_pad_chain(p0, b0);
        g_shrink_write_map = 1;
        CHECK(gst_pad_chain(p1, b1) == GST_FLOW_ERROR, "mix wmap overflow");
        (void)push_pair;

        // 5. chain with null element_private (lines 236-237)
        gpointer saved = gst_pad_get_element_private(p0);
        gst_pad_set_element_private(p0, nullptr);
        GstBuffer *orphan = gst_buffer_new_allocate(nullptr, 12, nullptr);
        CHECK(gst_pad_chain(p0, orphan) == GST_FLOW_ERROR, "chain null sink");
        gst_pad_set_element_private(p0, saved);

        gst_element_release_request_pad(mix, p0);
        gst_element_release_request_pad(mix, p1);
        gst_object_unref(p0);
        gst_object_unref(p1);
        gst_object_unref(mix);
    }

    if (!gst_nvds3d_hip_available()) {
        float pts[6] = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f};
        CHECK(gst_nvds3d_hip_hits() == 0, "cpu hip hits 0");
        CHECK(!gst_nvds3d_hip_scale(pts, 2, 2.0f, 0), "cpu hip scale false");
        CHECK(!gst_nvds3d_hip_scale_device(pts, 2, 3, 2.0f, 0), "cpu hip scale_device false");
    }
}

GstBuffer *make_lidar_buf(ds3d::MemType mem, bool null_base)
{
    static std::vector<float> storage(204800 * 4, 0.5f);
    ds3d::Shape shape{2, {204800, 4}};
    float *ptr = null_base ? nullptr : storage.data();
    ds3d::FrameGuard frame = ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
        ptr, storage.size() * sizeof(float), shape, mem, 0, [](void *) {});
    ds3d::abiRefDataMap *m = NvDs3d_CreateDataHashMap();
    ds3d::GuardDataMap map(*m);
    map.setGuardData(ds3d::kLidarXYZI, frame);
    GstBuffer *buf = nullptr;
    NvDs3D_CreateGstBuf(buf, m, true);
    return buf;
}

void test_lidar_infer_faults()
{
    GstNvDs3dCfg cfg;
    gst_nvds3d_cfg_init(&cfg);

    // Guard lines 219 & 232
    CHECK(!gst_nvds3d_lidar_infer(nullptr, &cfg), "infer null buf");
    GstBuffer *gpu_buf = make_lidar_buf(ds3d::MemType::kGpuCuda, false);
    CHECK(!gst_nvds3d_lidar_infer(gpu_buf, nullptr), "infer null cfg");
    CHECK(!gst_nvds3d_lidar_infer(gpu_buf, &cfg), "infer empty onnx_file");
    std::snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "rel.onnx");
    std::snprintf(cfg.config_path, sizeof cfg.config_path, "no_slash.yaml");
    CHECK(!gst_nvds3d_lidar_infer(gpu_buf, &cfg), "infer non-cpu mem");
    gst_buffer_unref(gpu_buf);

    GstBuffer *null_base_buf = make_lidar_buf(ds3d::MemType::kCpu, true);
    CHECK(!gst_nvds3d_lidar_infer(null_base_buf, &cfg), "infer null base");
    gst_buffer_unref(null_base_buf);

    GstBuffer *buf = make_lidar_buf(ds3d::MemType::kCpu, false);

    // 1. dlopen returns NULL -> hits load_mgx line 101 and ensure_program line 137 + onnx_path 181
    g_mock_mgx = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer dlopen fail");

    // 2. Switch to mock MIGraphX API
    g_mock_mgx = 2;
    reset_mgx_faults();
    g_mgx_fail_opts_create = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer opts_create fail");

    reset_mgx_faults();
    g_mgx_fail_parse = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer parse fail");

    reset_mgx_faults();
    g_mgx_fail_copts_create = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer copts_create fail");

    reset_mgx_faults();
    g_mgx_fail_copts_offload = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer copts_offload fail");

    reset_mgx_faults();
    g_mgx_fail_target_create = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer target_create fail");

    reset_mgx_faults();
    g_mgx_fail_compile = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "infer compile fail (destroys program)");

    // Compile succeeds with model A, then fail each inference step one by one
    g_mgx_out_boxes = {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.9f};
    g_mgx_out_count = 1;

    reset_mgx_faults();
    g_mgx_fail_shape_create_at = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "shape_create #1 fail");

    reset_mgx_faults();
    g_mgx_fail_shape_create_at = 2;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "shape_create #2 fail");

    reset_mgx_faults();
    g_mgx_fail_arg_create_at = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "arg_create #1 fail");

    reset_mgx_faults();
    g_mgx_fail_arg_create_at = 2;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "arg_create #2 fail");

    reset_mgx_faults();
    g_mgx_fail_params_create = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "params_create fail");

    reset_mgx_faults();
    g_mgx_fail_params_add_at = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "params_add #1 fail");

    reset_mgx_faults();
    g_mgx_fail_params_add_at = 2;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "params_add #2 fail");

    reset_mgx_faults();
    g_mgx_fail_run = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "run fail");

    reset_mgx_faults();
    g_mgx_fail_args_size = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "args_size fail");

    reset_mgx_faults();
    g_mgx_fail_args_get = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "args_get fail");

    reset_mgx_faults();
    g_mgx_fail_arg_shape = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "arg_shape fail");

    reset_mgx_faults();
    g_mgx_fail_shape_type = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "shape_type fail");

    reset_mgx_faults();
    g_mgx_fail_shape_bytes = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "shape_bytes fail");

    reset_mgx_faults();
    g_mgx_fail_arg_buffer = 1;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "arg_buffer fail");

    // box_count <= 0 -> line 298
    reset_mgx_faults();
    g_mgx_out_count = 0;
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "box_count == 0 fail");

    // kept.empty() -> line 199 (score below threshold)
    reset_mgx_faults();
    g_mgx_out_count = 1;
    g_mgx_out_boxes = {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.1f};
    CHECK(!gst_nvds3d_lidar_infer(buf, &cfg), "attach_boxes kept empty");

    // Switch model path to destroy previous api->program (line 156) + succeed
    std::snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "/tmp/other_model.onnx");
    g_mgx_out_boxes = {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 0.f, 0.9f};
    CHECK(gst_nvds3d_lidar_infer(buf, &cfg), "infer model switch + attach_boxes ok");

    // Also exercise nvds3dfilter transform_ip success path with onnx_file set
    GstElement *flt = gst_element_factory_make("nvds3dfilter", "flt_infer_ok");
    if (flt) {
        g_object_set(flt, "config-content", "onnx_file: /tmp/other_model.onnx\n", nullptr);
        GstBaseTransformClass *btc = GST_BASE_TRANSFORM_GET_CLASS(flt);
        CHECK(btc->transform_ip(GST_BASE_TRANSFORM(flt), buf) == GST_FLOW_OK,
              "filter transform_ip onnx ok");
        gst_object_unref(flt);
    }

    // Read-only datamap: setGuardData fails -> line 208
    static std::vector<float> ro_pts(204800 * 4, 0.5f);
    ds3d::Shape shape{2, {204800, 4}};
    ds3d::FrameGuard frame = ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
        ro_pts.data(), ro_pts.size() * sizeof(float), shape, ds3d::MemType::kCpu, 0, [](void *) {});
    ds3d::abiRefDataMap *inner = NvDs3d_CreateDataHashMap();
    ds3d::GuardDataMap inner_guard(*inner);
    inner_guard.setGuardData(ds3d::kLidarXYZI, frame);
    auto *ro_map = ds3d::NewAbiRef<ds3d::abiDataMap>(new ReadOnlyDataMap(inner));
    GstBuffer *ro_buf = nullptr;
    NvDs3D_CreateGstBuf(ro_buf, ro_map, true);
    CHECK(!gst_nvds3d_lidar_infer(ro_buf, &cfg), "attach_boxes setGuardData fail");
    gst_buffer_unref(ro_buf);

    gst_buffer_unref(buf);
    g_mock_mgx = 0;
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_plugin_so_in_child();
    test_meta_register_fail_in_child();
    test_cfg_faults();
    test_datamap_faults();
    test_filter_and_mixer_faults();
    test_lidar_infer_faults();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("ds3d faults: all checks passed\n");
    return 0;
}
