/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * mainstream change
 *
 * yolov3-10_onnx is not the single-output engine and not the 32x32 dummy
 * box. This file dlopens the unmodified custom processor, lets
 * extraInputProcess fill image_shape, runs that graph on MIGraphX, and lets
 * inferenceDone attach object meta. It does not reimplement the parser.
 */
#include "nvinferserver_yolo.h"

#include "infer_custom_process.h"
#include "infer_datatypes.h"
#include "nvbufsurface.h"
#include "provider.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

constexpr int kImage = 3 * 320 * 320;

struct HostOut {
    std::string name;
    std::vector<uint8_t> bytes;
    std::vector<int64_t> shape;
};

struct Session {
    ProviderCtx *ctx = nullptr;
    ProviderProgram *prog = nullptr;
    std::string path;
};

struct Processor {
    void *so = nullptr;
    nvdsinferserver::IInferCustomProcessor *proc = nullptr;
    std::string path;
};

Session g_session;
Processor g_processor;

int d2h(void *host, const void *dev, size_t bytes)
{
    static int (*hip_memcpy)(void *, const void *, size_t, int) = nullptr;
    static int resolved = 0;
    if (!resolved) {
        void *handle = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!handle)
            handle = dlopen("/opt/rocm/lib/libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        hip_memcpy = handle ? reinterpret_cast<int (*)(void *, const void *, size_t, int)>(
                                  dlsym(handle, "hipMemcpy"))
                            : nullptr;
        resolved = 1;
    }
    if (!hip_memcpy || hip_memcpy(host, dev, bytes, 2) != 0)
        return -1;
    return 0;
}

class YoloOptions final : public nvdsinferserver::IOptions {
public:
    void set_int(const std::string &key, int64_t value)
    {
        Entry entry;
        entry.type = nvdsinferserver::OptionType::oInt;
        entry.i = value;
        entries[key] = std::move(entry);
    }

    void set_obj(const std::string &key, void *value)
    {
        Entry entry;
        entry.type = nvdsinferserver::OptionType::oObject;
        entry.obj = value;
        entries[key] = std::move(entry);
    }

    void set_uints(const std::string &key, std::vector<uint64_t> value)
    {
        Entry entry;
        entry.type = nvdsinferserver::OptionType::oArray;
        entry.elem = nvdsinferserver::OptionType::oUint;
        entry.uints = std::move(value);
        entries[key] = std::move(entry);
    }

    void set_ptrs(const std::string &key, std::vector<void *> value)
    {
        Entry entry;
        entry.type = nvdsinferserver::OptionType::oArray;
        entry.elem = nvdsinferserver::OptionType::oObject;
        entry.ptrs = std::move(value);
        entries[key] = std::move(entry);
    }

    bool hasValue(const std::string &key) const override { return entries.count(key) != 0; }

    nvdsinferserver::OptionType getType(const std::string &name) const override
    {
        auto found = entries.find(name);
        if (found == entries.end())
            return nvdsinferserver::OptionType::oNone;
        return found->second.type;
    }

    uint32_t getCount() const override { return static_cast<uint32_t>(entries.size()); }

    std::string getKey(uint32_t idx) const override
    {
        uint32_t at = 0;
        for (const auto &item : entries) {
            if (at == idx)
                return item.first;
            at++;
        }
        return {};
    }

protected:
    NvDsInferStatus getValuePtr(const std::string &name, nvdsinferserver::OptionType type,
                                void *&ptr) const override
    {
        auto found = entries.find(name);
        if (found == entries.end() || found->second.type != type)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        if (type == nvdsinferserver::OptionType::oInt)
            ptr = const_cast<int64_t *>(&found->second.i);
        else if (type == nvdsinferserver::OptionType::oObject)
            ptr = const_cast<void **>(&found->second.obj);
        else
            return NVDSINFER_CUSTOM_LIB_FAILED;
        return NVDSINFER_SUCCESS;
    }

    NvDsInferStatus getArraySize(const std::string &key, uint32_t &size) const override
    {
        auto found = entries.find(key);
        if (found == entries.end() || found->second.type != nvdsinferserver::OptionType::oArray)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        if (found->second.elem == nvdsinferserver::OptionType::oUint)
            size = static_cast<uint32_t>(found->second.uints.size());
        else
            size = static_cast<uint32_t>(found->second.ptrs.size());
        return NVDSINFER_SUCCESS;
    }

    NvDsInferStatus getRawPtrArray(const std::string &name, nvdsinferserver::OptionType type,
                                   void **ptr_base, uint32_t size) const override
    {
        auto found = entries.find(name);
        if (found == entries.end() || found->second.type != nvdsinferserver::OptionType::oArray ||
            !ptr_base)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        /* The element type must match, as in the reference BufOptions. */
        if (type != found->second.elem)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        if (type == nvdsinferserver::OptionType::oUint) {
            if (found->second.uints.size() < size)
                return NVDSINFER_CUSTOM_LIB_FAILED;
            for (uint32_t i = 0; i < size; i++)
                ptr_base[i] = const_cast<uint64_t *>(&found->second.uints[i]);
            return NVDSINFER_SUCCESS;
        }
        if (found->second.ptrs.size() < size)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        for (uint32_t i = 0; i < size; i++)
            ptr_base[i] = const_cast<void **>(&found->second.ptrs[i]);
        return NVDSINFER_SUCCESS;
    }

private:
    /* An array option has type oArray (infer_options.h BufOptions); elem is
     * the type of its entries. A scalar query on an array fails. */
    struct Entry {
        nvdsinferserver::OptionType type = nvdsinferserver::OptionType::oNone;
        nvdsinferserver::OptionType elem = nvdsinferserver::OptionType::oNone;
        int64_t i = 0;
        void *obj = nullptr;
        std::vector<uint64_t> uints;
        std::vector<void *> ptrs;
    };
    std::map<std::string, Entry> entries;
};

class YoloBuf final : public nvdsinferserver::IBatchBuffer {
public:
    YoloBuf(nvdsinferserver::InferBufferDescription description, void *pointer, uint64_t nbytes)
        : desc(std::move(description)), data(pointer), bytes(nbytes)
    {
    }

    const nvdsinferserver::InferBufferDescription &getBufDesc() const override { return desc; }
    void *getBufPtr(uint32_t) const override { return data; }
    uint32_t getBatchSize() const override { return 0; }
    uint64_t getTotalBytes() const override { return bytes; }
    size_t getBufOffset(uint32_t) const override { return 0; }

private:
    nvdsinferserver::InferBufferDescription desc;
    void *data;
    uint64_t bytes;
};

class YoloArray final : public nvdsinferserver::IBatchArray {
public:
    explicit YoloArray(std::vector<nvdsinferserver::SharedIBatchBuffer> buffers) : bufs(std::move(buffers))
    {
    }

    uint32_t getSize() const override { return static_cast<uint32_t>(bufs.size()); }
    const nvdsinferserver::IBatchBuffer *getBuffer(uint32_t index) const override
    {
        return index < bufs.size() ? bufs[index].get() : nullptr;
    }
    const nvdsinferserver::IOptions *getOptions() const override
    {
        return opts.get();
    }
    nvdsinferserver::SharedIBatchBuffer getSafeBuf(uint32_t index) const override
    {
        return index < bufs.size() ? bufs[index] : nvdsinferserver::SharedIBatchBuffer();
    }
    void appendIBatchBuf(nvdsinferserver::SharedIBatchBuffer buf) override { bufs.push_back(std::move(buf)); }
    void setIOptions(nvdsinferserver::SharedIOptions o) override
    {
        opts = std::move(o);
    }

private:
    std::vector<nvdsinferserver::SharedIBatchBuffer> bufs;
    nvdsinferserver::SharedIOptions opts;
};

nvdsinferserver::InferBufferDescription describe(const char *name, const int *dims, unsigned n_dims,
                                                 nvdsinferserver::InferDataType dtype, bool input)
{
    nvdsinferserver::InferBufferDescription desc{};
    desc.memType = nvdsinferserver::InferMemType::kCpu;
    desc.devId = 0;
    desc.dataType = dtype;
    desc.dims.numDims = n_dims;
    desc.dims.numElements = 1;
    for (unsigned i = 0; i < n_dims && i < NVDSINFER_MAX_DIMS; i++) {
        desc.dims.d[i] = dims[i];
        desc.dims.numElements *= static_cast<unsigned>(dims[i] > 0 ? dims[i] : 1);
    }
    desc.elementSize = 4;
    desc.name = name;
    desc.isInput = input;
    return desc;
}

bool ensure_session(const char *model_path)
{
    if (g_session.prog && g_session.path == model_path)
        return true;
    ProviderConfig config;
    memset(&config, 0, sizeof config);
    config.model_path = model_path;
    config.precision = NV_PROV_FP32;
    config.batch_mode = 0;
    config.gpu_id = 0;
    config.cache_dir = getenv("MAINSTREAM_MXR_CACHE");
    /* As gst-nvinfer's runtime model load (DsNvInferImpl::loadModel): build
     * the new model aside. If it fails, free it and keep the loaded one; if
     * it loads, it replaces the old one, which is freed. */
    std::string path = model_path; /* may throw: before anything is created */
    ProviderCtx *ctx = nullptr;
    ProviderProgram *prog = nullptr;
    if (provider_create(&config, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK || !ctx) {
        g_printerr("TRITON_YOLO_COMPILE fail open %s\n", model_path ? model_path : "?");
        return false;
    }
    int64_t shape[4] = {1, 3, 320, 320};
    if (provider_program_get(ctx, shape, 4, 1, &prog) != NV_PROV_OK || !prog) {
        g_printerr("TRITON_YOLO_COMPILE fail %s (%s)\n", model_path, provider_error_string(ctx));
        provider_destroy(ctx);
        return false;
    }
    if (g_session.ctx)
        provider_destroy(g_session.ctx);
    g_session.ctx = ctx;
    g_session.prog = prog;
    g_session.path = std::move(path);
    g_print("TRITON_YOLO_COMPILE ok %s target=%s\n", model_path,
            provider_compile_target() ? provider_compile_target() : "?");
    return true;
}

bool ensure_processor(const char *so_path)
{
    if (g_processor.proc && g_processor.path == so_path)
        return true;
    /* As ensure_session, and nvdsinferserver initCustomProcessor: build the
     * new processor aside. A library that does not yield one is closed again
     * and the loaded processor stays; on success the old processor is deleted
     * before its library is closed. */
    std::string path = so_path; /* may throw: before anything is opened */
    void *lib = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        g_printerr("TRITON_YOLO processor dlopen %s (%s)\n", so_path, dlerror());
        return false;
    }
    auto create =
        reinterpret_cast<nvdsinferserver::IInferCustomProcessor *(*)(const char *, uint32_t)>(
            dlsym(lib, "CreateInferServerCustomProcess"));
    if (!create) {
        g_printerr("TRITON_YOLO processor missing CreateInferServerCustomProcess\n");
        dlclose(lib);
        return false;
    }
    nvdsinferserver::IInferCustomProcessor *proc = create("", 0);
    if (!proc) {
        g_printerr("TRITON_YOLO processor create failed\n");
        dlclose(lib);
        return false;
    }
    delete g_processor.proc;
    if (g_processor.so)
        dlclose(g_processor.so);
    g_processor.so = lib;
    g_processor.proc = proc;
    g_processor.path = std::move(path);
    return true;
}

bool copy_output(const ProviderTensor &tensor, HostOut *out)
{
    int64_t count = 1;
    if (!tensor.ptr || tensor.shape_len <= 0)
        return false;
    for (int i = 0; i < tensor.shape_len; i++) {
        if (tensor.shape[i] <= 0)
            return false;
        count *= tensor.shape[i];
    }
    out->name = tensor.name ? tensor.name : "";
    out->shape.assign(tensor.shape, tensor.shape + tensor.shape_len);
    out->bytes.resize(static_cast<size_t>(count) * sizeof(float));
    if (tensor.device) {
        if (d2h(out->bytes.data(), tensor.ptr, out->bytes.size()) != 0)
            return false;
    }
    else
        memcpy(out->bytes.data(), tensor.ptr, out->bytes.size());
    return true;
}

const HostOut *find_out(const std::vector<HostOut> &outs, const char *name)
{
    for (const HostOut &out : outs) {
        if (out.name == name)
            return &out;
    }
    return nullptr;
}

bool run_frame(nvdsinferserver::IInferCustomProcessor *proc, GstBuffer *buf, NvDsBatchMeta *batch,
               NvDsFrameMeta *frame, NvBufSurface *surface, NvBufSurfaceParams *params, int64_t unique_id)
{
    std::vector<float> image(kImage, 1.f);
    float image_shape[2] = {0.f, 0.f};
    int image_dims[4] = {1, 3, 320, 320};
    int shape_dims[2] = {1, 2};
    auto image_buf = std::make_shared<YoloBuf>(
        describe("input_1", image_dims, 4, nvdsinferserver::InferDataType::kFp32, true), image.data(),
        image.size() * sizeof(float));
    auto shape_buf = std::make_shared<YoloBuf>(
        describe("image_shape", shape_dims, 2, nvdsinferserver::InferDataType::kFp32, true), image_shape,
        sizeof image_shape);
    std::vector<nvdsinferserver::IBatchBuffer *> primary{image_buf.get()};
    std::vector<nvdsinferserver::IBatchBuffer *> extra{shape_buf.get()};
    YoloOptions options;
    /* gst-nvinferserver addBatchOptions: the frame's pad_index. */
    std::vector<uint64_t> stream_ids{frame->pad_index};
    std::vector<void *> frames{frame};
    std::vector<void *> surfaces{params};
    options.set_uints(OPTION_NVDS_SREAM_IDS, stream_ids);
    options.set_obj(OPTION_NVDS_BUF_SURFACE, surface);
    options.set_obj(OPTION_NVDS_BATCH_META, batch);
    options.set_ptrs(OPTION_NVDS_FRAME_META_LIST, frames);
    options.set_int(OPTION_NVDS_UNIQUE_ID, unique_id);
    options.set_ptrs(OPTION_NVDS_BUF_SURFACE_PARAMS_LIST, surfaces);
    options.set_obj(OPTION_NVDS_GST_BUFFER, buf);
    g_print("TRITON_YOLO_SHAPE h=%u w=%u\n", params->height, params->width);
    if (proc->extraInputProcess(primary, extra, &options) != NVDSINFER_SUCCESS) {
        g_printerr("TRITON_YOLO extraInputProcess failed\n");
        return false;
    }
    int64_t image_sh[4] = {1, 3, 320, 320};
    int64_t shape_sh[2] = {1, 2};
    ProviderTensor inputs[2];
    memset(inputs, 0, sizeof inputs);
    inputs[0].name = "input_1";
    inputs[0].ptr = image.data();
    inputs[0].shape = image_sh;
    inputs[0].shape_len = 4;
    inputs[1].name = "image_shape";
    inputs[1].ptr = image_shape;
    inputs[1].shape = shape_sh;
    inputs[1].shape_len = 2;
    ProviderTensor *raw = nullptr;
    int32_t n_out = 0;
    if (provider_run(g_session.ctx, g_session.prog, inputs, 2, &raw, &n_out) != NV_PROV_OK || !raw) {
        g_printerr("TRITON_YOLO_RUN fail (%s)\n", provider_error_string(g_session.ctx));
        return false;
    }
    std::vector<HostOut> outs;
    for (int32_t i = 0; i < n_out; i++) {
        HostOut host;
        if (!copy_output(raw[i], &host)) {
            provider_outputs_release(g_session.ctx, raw);
            g_printerr("TRITON_YOLO_RUN output copy failed\n");
            return false;
        }
        outs.push_back(std::move(host));
    }
    provider_outputs_release(g_session.ctx, raw);
    const HostOut *boxes = find_out(outs, "yolonms_layer_1/ExpandDims_1:0");
    const HostOut *scores = find_out(outs, "yolonms_layer_1/ExpandDims_3:0");
    const HostOut *indices = find_out(outs, "yolonms_layer_1/concat_2:0");
    if (!boxes || !scores || !indices || boxes->shape.size() != 3 || scores->shape.size() != 3 ||
        indices->shape.size() != 2) {
        g_printerr("TRITON_YOLO_RUN missing yolonms outputs\n");
        return false;
    }
    int box_dims[3] = {static_cast<int>(boxes->shape[0]), static_cast<int>(boxes->shape[1]),
                       static_cast<int>(boxes->shape[2])};
    int score_dims[3] = {static_cast<int>(scores->shape[0]), static_cast<int>(scores->shape[1]),
                         static_cast<int>(scores->shape[2])};
    int index_dims[2] = {static_cast<int>(indices->shape[0]), static_cast<int>(indices->shape[1])};
    std::vector<nvdsinferserver::SharedIBatchBuffer> buffers{
        std::make_shared<YoloBuf>(describe(boxes->name.c_str(), box_dims, 3, nvdsinferserver::InferDataType::kFp32,
                                           false),
                                  const_cast<uint8_t *>(boxes->bytes.data()), boxes->bytes.size()),
        std::make_shared<YoloBuf>(
            describe(scores->name.c_str(), score_dims, 3, nvdsinferserver::InferDataType::kFp32, false),
            const_cast<uint8_t *>(scores->bytes.data()), scores->bytes.size()),
        std::make_shared<YoloBuf>(
            describe(indices->name.c_str(), index_dims, 2, nvdsinferserver::InferDataType::kInt32, false),
            const_cast<uint8_t *>(indices->bytes.data()), indices->bytes.size()),
    };
    YoloArray array(std::move(buffers));
    if (proc->inferenceDone(&array, &options) != NVDSINFER_SUCCESS) {
        g_printerr("TRITON_YOLO inferenceDone failed\n");
        return false;
    }
    return true;
}

gboolean transform(const NvInferServerCfg *cfg, const gchar *config_path, GstBuffer *buf,
                   NvDsBatchMeta *batch, gint frame_w, gint frame_h)
{
    gchar *dir = g_path_get_dirname(config_path);
    gchar *model = g_build_filename(dir, "triton_model_repo", "yolov3-10_onnx", "1", "yolov3-10.onnx", NULL);
    gchar *so = g_build_filename(dir, "nvdsinferserver_custom_impl_yolo", "libnvdstriton_custom_impl_yolo.so",
                                 NULL);
    g_free(dir);
    if (!ensure_session(model) || !ensure_processor(so)) {
        g_free(model);
        g_free(so);
        return FALSE;
    }
    g_free(model);
    g_free(so);
    NvBufSurface synthetic;
    NvBufSurfaceParams synthetic_params;
    memset(&synthetic, 0, sizeof synthetic);
    memset(&synthetic_params, 0, sizeof synthetic_params);
    NvBufSurface *surface = static_cast<NvBufSurface *>(gst_mini_object_get_qdata(
        GST_MINI_OBJECT(buf), g_quark_from_static_string("nvbufsurface")));
    if (!surface || !surface->surfaceList) {
        synthetic_params.width = frame_w > 0 ? static_cast<uint32_t>(frame_w) : 1920u;
        synthetic_params.height = frame_h > 0 ? static_cast<uint32_t>(frame_h) : 1080u;
        synthetic.surfaceList = &synthetic_params;
        synthetic.numFilled = 1;
        synthetic.batchSize = 1;
        surface = &synthetic;
    }
    gboolean ok = TRUE;
    for (NvDsMetaList *list = batch->frame_meta_list; list; list = list->next) {
        NvDsFrameMeta *frame = static_cast<NvDsFrameMeta *>(list->data);
        NvBufSurfaceParams *params = surface->surfaceList;
        if (!frame)
            continue;
        if (surface->numFilled > frame->batch_id && surface->surfaceList)
            params = &surface->surfaceList[frame->batch_id];
        if (!run_frame(g_processor.proc, buf, batch, frame, surface, params,
                       static_cast<int64_t>(cfg->unique_id))) {
            ok = FALSE;
            break;
        }
    }
    return ok;
}

}  // namespace

gboolean nvinferserver_yolo_handles(const NvInferServerCfg *cfg)
{
    if (!cfg || !cfg->triton_model[0])
        return FALSE;
    return g_strcmp0(cfg->triton_model, "yolov3-10_onnx") == 0;
}

gboolean nvinferserver_yolo_transform(const NvInferServerCfg *cfg, const gchar *config_path,
                                      GstBuffer *buf, NvDsBatchMeta *batch, gint frame_w,
                                      gint frame_h)
{
    if (!cfg || !config_path || !config_path[0] || !buf || !batch)
        return FALSE;
    /* The caller is C: an exception from the custom processor or an allocation
     * fails this batch instead of unwinding into the element. */
    try {
        return transform(cfg, config_path, buf, batch, frame_w, frame_h);
    }
    catch (...) {
        g_printerr("TRITON_YOLO batch failed: exception\n");
        return FALSE;
    }
}
