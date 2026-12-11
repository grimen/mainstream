/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * mainstream change
 *
 * The built nvinferserver element is a single-model runner. This file is the
 * ensemble scheduler for the two model names in the unmodified Triton sample.
 * It does not replace recommended.cc or the custom processor: those .so files
 * are the pinned, unmodified sources. A direct ORT session is not used.
 */
#include "nvinferserver_ensemble.h"

#include "ensemble_join.h"
#include "infer_custom_process.h"
#include "infer_datatypes.h"
#include "nvbufsurface.h"
#include "provider.h"
#include "triton/core/tritonbackend.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#define PRIMARY_H 32
#define PRIMARY_W 32
#define CLASS_H 224
#define CLASS_W 224

namespace {

struct HostTensor {
    std::string name;
    std::vector<float> values;
    std::vector<int64_t> shape;
};

struct Session {
    ProviderCtx *ctx = nullptr;
    ProviderProgram *prog = nullptr;
    int channels = 0;
    int height = 0;
    int width = 0;
};

struct TritonFns {
    void *so = nullptr;
    TRITONSERVER_Error *(*initialize)(TRITONBACKEND_Backend *) = nullptr;
    TRITONSERVER_Error *(*model_initialize)(TRITONBACKEND_Model *) = nullptr;
    TRITONSERVER_Error *(*instance_initialize)(TRITONBACKEND_ModelInstance *) = nullptr;
    TRITONSERVER_Error *(*execute)(TRITONBACKEND_ModelInstance *, TRITONBACKEND_Request **,
                                   uint32_t) = nullptr;
    /* Optional (tritonbackend.h): a backend need not implement them. */
    TRITONSERVER_Error *(*finalize)(TRITONBACKEND_Backend *) = nullptr;
    TRITONSERVER_Error *(*model_finalize)(TRITONBACKEND_Model *) = nullptr;
    TRITONSERVER_Error *(*instance_finalize)(TRITONBACKEND_ModelInstance *) = nullptr;
    /* The caller owns a returned error and must delete it (tritonserver.h).
     * The shim runtime linked into the backend library provides it. */
    void (*error_delete)(TRITONSERVER_Error *) = nullptr;
    TRITONBACKEND_Backend backend{};
    TRITONBACKEND_Model model{};
    TRITONBACKEND_ModelInstance instance{};
    bool ready = false;
};

struct Processor {
    void *so = nullptr;
    nvdsinferserver::IInferCustomProcessor *proc = nullptr;
};

Session g_primary;
Session g_make;
Session g_type;
TritonFns g_triton;
Processor g_processor;

int d2h(void *host, const void *dev, size_t bytes)
{
    static int (*hip_memcpy)(void *, const void *, size_t, int) = nullptr;
    static int resolved = 0;
    if (!resolved) {
        void *handle = dlopen("libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (!handle)
            handle = dlopen("/opt/rocm/lib/libamdhip64.so", RTLD_LAZY | RTLD_LOCAL);
        if (handle)
            hip_memcpy = reinterpret_cast<int (*)(void *, const void *, size_t, int)>(
                dlsym(handle, "hipMemcpy"));
        resolved = 1;
    }
    if (!hip_memcpy)
        return -1;
    return hip_memcpy(host, dev, bytes, 2);
}

bool copy_tensor(const ProviderTensor &tensor, HostTensor *out)
{
    int64_t count = 1;
    out->shape.clear();
    for (int i = 0; i < tensor.shape_len; i++) {
        int64_t dim = tensor.shape[i] > 0 ? tensor.shape[i] : 1;
        out->shape.push_back(dim);
        count *= dim;
    }
    if (count <= 0 || !tensor.ptr)
        return false;
    out->name = tensor.name ? tensor.name : "";
    out->values.resize(static_cast<size_t>(count));
    if (tensor.device) {
        if (d2h(out->values.data(), tensor.ptr, static_cast<size_t>(count) * sizeof(float)) != 0)
            return false;
    }
    else {
        memcpy(out->values.data(), tensor.ptr, static_cast<size_t>(count) * sizeof(float));
    }
    return true;
}

bool open_session(Session *session, const char *path, int height, int width)
{
    if (session->prog)
        return true;
    ProviderConfig config;
    memset(&config, 0, sizeof config);
    config.model_path = path;
    config.precision = NV_PROV_FP32;
    config.batch_mode = 0;
    config.gpu_id = 0;
    config.cache_dir = getenv("MAINSTREAM_MXR_CACHE");
    /* A model that fails to load frees what it created, so a later batch
     * starts clean (gst-nvinfer DsNvInferImpl::loadModel). */
    ProviderCtx *ctx = nullptr;
    ProviderProgram *prog = nullptr;
    if (provider_create(&config, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK || !ctx) {
        g_printerr("TRITON_ENSEMBLE_COMPILE fail open %s\n", path ? path : "?");
        return false;
    }
    int64_t shape[4] = {1, 3, height, width};
    if (provider_program_get(ctx, shape, 4, 1, &prog) != NV_PROV_OK || !prog) {
        g_printerr("TRITON_ENSEMBLE_COMPILE fail %s (%s)\n", path, provider_error_string(ctx));
        provider_destroy(ctx);
        return false;
    }
    session->ctx = ctx;
    session->prog = prog;
    session->channels = 3;
    session->height = height;
    session->width = width;
    g_print("TRITON_ENSEMBLE_COMPILE ok %s target=%s\n", path,
            provider_compile_target() ? provider_compile_target() : "?");
    return true;
}

bool run_session(Session *session, const std::vector<float> &input, std::vector<HostTensor> *outs)
{
    int64_t shape[4] = {1, session->channels, session->height, session->width};
    ProviderTensor in;
    memset(&in, 0, sizeof in);
    in.name = "input_1:0";
    in.ptr = input.data();
    in.shape = shape;
    in.shape_len = 4;
    in.device = 0;
    ProviderTensor *raw = nullptr;
    int32_t n_out = 0;
    ProviderStatus status = provider_run(session->ctx, session->prog, &in, 1, &raw, &n_out);
    if (status != NV_PROV_OK || !raw || n_out <= 0) {
        g_printerr("TRITON_ENSEMBLE_RUN fail (%s)\n",
                   session->ctx ? provider_error_string(session->ctx) : "no session");
        return false;
    }
    outs->clear();
    for (int32_t i = 0; i < n_out; i++) {
        HostTensor host;
        if (!copy_tensor(raw[i], &host)) {
            provider_outputs_release(session->ctx, raw);
            return false;
        }
        outs->push_back(std::move(host));
    }
    provider_outputs_release(session->ctx, raw);
    return true;
}

const HostTensor *find_named(const std::vector<HostTensor> &outs, const char *name, int64_t count)
{
    for (const HostTensor &tensor : outs) {
        if (tensor.name == name)
            return &tensor;
    }
    for (const HostTensor &tensor : outs) {
        if (static_cast<int64_t>(tensor.values.size()) == count)
            return &tensor;
    }
    return nullptr;
}

void grid_layout(const HostTensor &tensor, int *batch, int *channels, int *gh, int *gw)
{
    const std::vector<int64_t> &shape = tensor.shape;
    *batch = 1;
    *channels = 1;
    *gh = 1;
    *gw = 1;
    if (shape.size() == 4) {
        *batch = static_cast<int>(shape[0]);
        *channels = static_cast<int>(shape[1]);
        *gh = static_cast<int>(shape[2]);
        *gw = static_cast<int>(shape[3]);
    }
    else if (shape.size() == 3) {
        *channels = static_cast<int>(shape[0]);
        *gh = static_cast<int>(shape[1]);
        *gw = static_cast<int>(shape[2]);
    }
    else if (shape.size() == 1) {
        *channels = static_cast<int>(shape[0]);
    }
}

float at_grid(const HostTensor &tensor, int batch, int channel, int y, int x, int channels, int gh,
              int gw)
{
    size_t index = static_cast<size_t>(((batch * channels + channel) * gh + y) * gw + x);
    if (index >= tensor.values.size())
        return 0.f;
    return tensor.values[index];
}

struct Box {
    int class_id;
    float score;
    float left;
    float top;
    float width;
    float height;
};

float iou(const Box &a, const Box &b)
{
    float x1 = std::max(a.left, b.left);
    float y1 = std::max(a.top, b.top);
    float x2 = std::min(a.left + a.width, b.left + b.width);
    float y2 = std::min(a.top + a.height, b.top + b.height);
    float iw = x2 - x1;
    float ih = y2 - y1;
    if (iw <= 0.f || ih <= 0.f)
        return 0.f;
    float inter = iw * ih;
    float uni = a.width * a.height + b.width * b.height - inter;
    return uni > 0.f ? inter / uni : 0.f;
}

void attach_box(NvDsFrameMeta *frame, NvDsBatchMeta *batch, guint unique_id, const Box &box)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    if (!obj)
        return; /* includes/nvdsmeta.h does not promise an object meta */
    obj->unique_component_id = static_cast<gint>(unique_id);
    obj->class_id = box.class_id;
    obj->confidence = box.score;
    obj->rect_params.left = box.left;
    obj->rect_params.top = box.top;
    obj->rect_params.width = box.width;
    obj->rect_params.height = box.height;
    obj->rect_params.border_width = 2;
    obj->rect_params.border_color.red = 1.f;
    obj->rect_params.border_color.green = 0.f;
    obj->rect_params.border_color.blue = 0.f;
    obj->rect_params.border_color.alpha = 1.f;
    g_strlcpy(obj->obj_label, "vehicle", MAX_LABEL_SIZE);
    obj->text_params.display_text = g_strdup(obj->obj_label);
    obj->text_params.x_offset = static_cast<gint>(box.left);
    obj->text_params.y_offset = static_cast<gint>(box.top);
    obj->text_params.font_params.font_name = const_cast<char *>("Serif");
    obj->text_params.font_params.font_size = 10;
    obj->text_params.font_params.font_color.alpha = 1.f;
    nvds_add_obj_meta_to_frame(frame, obj, nullptr);
    g_print("TRITON_ENSEMBLE_DETECT stream=%u class=%d score=%.6f left=%.1f top=%.1f width=%.1f "
            "height=%.1f\n",
            frame->source_id, box.class_id, box.score, box.left, box.top, box.width, box.height);
    fflush(stdout);
}

bool detect_frame(const NvInferServerCfg *cfg, NvDsFrameMeta *frame, NvDsBatchMeta *batch, int fw,
                  int fh)
{
    const char *path = getenv("TRITON_ENSEMBLE_PRIMARY_MODEL");
    if (!path || !path[0]) {
        g_printerr("TRITON_ENSEMBLE_PRIMARY_MODEL is required\n");
        return false;
    }
    if (!open_session(&g_primary, path, PRIMARY_H, PRIMARY_W))
        return false;
    std::vector<float> input(static_cast<size_t>(3 * PRIMARY_H * PRIMARY_W), 1.f);
    std::vector<HostTensor> outs;
    if (!run_session(&g_primary, input, &outs))
        return false;
    const HostTensor *cov = find_named(outs, "output_cov/Sigmoid:0", 4);
    const HostTensor *bbox = find_named(outs, "output_bbox/BiasAdd:0", 16);
    if (!cov || !bbox) {
        g_printerr("TRITON_ENSEMBLE_DETECT missing cov/bbox tensors\n");
        return false;
    }
    int cov_b = 1, cov_c = 1, gh = 1, gw = 1;
    int box_b = 1, box_c = 1, bgh = 1, bgw = 1;
    grid_layout(*cov, &cov_b, &cov_c, &gh, &gw);
    grid_layout(*bbox, &box_b, &box_c, &bgh, &bgw);
    (void)cov_b;
    (void)box_b;
    if (gh != bgh || gw != bgw || gh <= 0 || gw <= 0) {
        g_printerr("TRITON_ENSEMBLE_DETECT grid mismatch\n");
        return false;
    }
    float threshold = cfg->pre_threshold > 0.f ? cfg->pre_threshold : 0.4f;
    int classes = cov_c;
    if (cfg->num_detected_classes > 0)
        classes = std::min(classes, static_cast<int>(cfg->num_detected_classes));
    std::vector<Box> boxes;
    for (int y = 0; y < gh; y++) {
        for (int x = 0; x < gw; x++) {
            for (int c = 0; c < classes; c++) {
                float score = at_grid(*cov, 0, c, y, x, cov_c, gh, gw);
                if (!(score > threshold) || score > 1.f)
                    continue;
                float cx = at_grid(*bbox, 0, c * 4 + 0, y, x, box_c, gh, gw);
                float cy = at_grid(*bbox, 0, c * 4 + 1, y, x, box_c, gh, gw);
                float bw = at_grid(*bbox, 0, c * 4 + 2, y, x, box_c, gh, gw);
                float bh = at_grid(*bbox, 0, c * 4 + 3, y, x, box_c, gh, gw);
                Box box;
                box.class_id = c;
                box.score = score;
                box.width = bw * static_cast<float>(fw);
                box.height = bh * static_cast<float>(fh);
                box.left = (cx - bw * 0.5f) * static_cast<float>(fw);
                box.top = (cy - bh * 0.5f) * static_cast<float>(fh);
                if (box.width <= 1.f || box.height <= 1.f)
                    continue;
                boxes.push_back(box);
            }
        }
    }
    std::sort(boxes.begin(), boxes.end(),
              [](const Box &a, const Box &b) { return a.score > b.score; });
    std::vector<Box> kept;
    for (const Box &box : boxes) {
        bool drop = false;
        for (const Box &prior : kept) {
            if (prior.class_id == box.class_id && iou(prior, box) > 0.5f)
                drop = true;
        }
        if (!drop)
            kept.push_back(box);
        if (kept.size() >= 20)
            break;
    }
    for (const Box &box : kept)
        attach_box(frame, batch, cfg->unique_id ? cfg->unique_id : 1, box);
    return true;
}

class BatchBuf : public nvdsinferserver::IBatchBuffer {
  public:
    nvdsinferserver::InferBufferDescription desc{};
    std::vector<uint8_t> storage;

    const nvdsinferserver::InferBufferDescription &getBufDesc() const override
    {
        return desc;
    }
    void *getBufPtr(uint32_t batchIdx) const override
    {
        (void)batchIdx;
        return const_cast<uint8_t *>(storage.data());
    }
    uint32_t getBatchSize() const override
    {
        return 0;
    }
    uint64_t getTotalBytes() const override
    {
        return storage.size();
    }
    size_t getBufOffset(uint32_t batchIdx) const override
    {
        (void)batchIdx;
        return 0;
    }
};

class OptTable : public nvdsinferserver::IOptions {
  public:
    std::vector<uint64_t> stream_ids;
    std::vector<NvDsFrameMeta *> frames;
    std::vector<NvDsObjectMeta *> objects;
    std::vector<NvBufSurfaceParams> params;
    std::vector<NvBufSurfaceParams *> param_ptrs;
    NvDsBatchMeta *batch = nullptr;
    GstBuffer *gst = nullptr;
    NvBufSurface surface{};
    NvBufSurface *surface_ptr = nullptr;
    int64_t unique_id = 0;

    bool hasValue(const std::string &key) const override
    {
        return key == OPTION_NVDS_SREAM_IDS || key == OPTION_NVDS_FRAME_META_LIST ||
               key == OPTION_NVDS_OBJ_META_LIST || key == OPTION_NVDS_BATCH_META ||
               key == OPTION_NVDS_GST_BUFFER || key == OPTION_NVDS_BUF_SURFACE ||
               key == OPTION_NVDS_BUF_SURFACE_PARAMS_LIST || key == OPTION_NVDS_UNIQUE_ID;
    }
    /* The four lists are arrays (oArray, as in infer_options.h BufOptions):
     * stream ids hold oUint entries, the others oObject entries. */
    nvdsinferserver::OptionType getType(const std::string &name) const override
    {
        if (name == OPTION_NVDS_SREAM_IDS || name == OPTION_NVDS_FRAME_META_LIST ||
            name == OPTION_NVDS_OBJ_META_LIST || name == OPTION_NVDS_BUF_SURFACE_PARAMS_LIST)
            return nvdsinferserver::OptionType::oArray;
        if (name == OPTION_NVDS_UNIQUE_ID)
            return nvdsinferserver::OptionType::oInt;
        if (hasValue(name))
            return nvdsinferserver::OptionType::oObject;
        return nvdsinferserver::OptionType::oNone;
    }
    uint32_t getCount() const override
    {
        return 8;
    }
    std::string getKey(uint32_t idx) const override
    {
        static const char *keys[] = {OPTION_NVDS_SREAM_IDS,
                                     OPTION_NVDS_FRAME_META_LIST,
                                     OPTION_NVDS_OBJ_META_LIST,
                                     OPTION_NVDS_BATCH_META,
                                     OPTION_NVDS_GST_BUFFER,
                                     OPTION_NVDS_BUF_SURFACE,
                                     OPTION_NVDS_BUF_SURFACE_PARAMS_LIST,
                                     OPTION_NVDS_UNIQUE_ID};
        return idx < 8 ? keys[idx] : "";
    }

  protected:
    NvDsInferStatus getValuePtr(const std::string &name, nvdsinferserver::OptionType type,
                                void *&ptr) const override
    {
        if (name == OPTION_NVDS_BATCH_META && type == nvdsinferserver::OptionType::oObject) {
            ptr = const_cast<NvDsBatchMeta **>(&batch);
            return NVDSINFER_SUCCESS;
        }
        if (name == OPTION_NVDS_GST_BUFFER && type == nvdsinferserver::OptionType::oObject) {
            ptr = const_cast<GstBuffer **>(&gst);
            return NVDSINFER_SUCCESS;
        }
        if (name == OPTION_NVDS_BUF_SURFACE && type == nvdsinferserver::OptionType::oObject) {
            ptr =
                const_cast<NvBufSurface **>(reinterpret_cast<NvBufSurface *const *>(&surface_ptr));
            return NVDSINFER_SUCCESS;
        }
        if (name == OPTION_NVDS_UNIQUE_ID && type == nvdsinferserver::OptionType::oInt) {
            ptr = const_cast<int64_t *>(&unique_id);
            return NVDSINFER_SUCCESS;
        }
        return NVDSINFER_CUSTOM_LIB_FAILED;
    }
    NvDsInferStatus getArraySize(const std::string &key, uint32_t &size) const override
    {
        if (key == OPTION_NVDS_SREAM_IDS)
            size = static_cast<uint32_t>(stream_ids.size());
        else if (key == OPTION_NVDS_FRAME_META_LIST)
            size = static_cast<uint32_t>(frames.size());
        else if (key == OPTION_NVDS_OBJ_META_LIST)
            size = static_cast<uint32_t>(objects.size());
        else if (key == OPTION_NVDS_BUF_SURFACE_PARAMS_LIST)
            size = static_cast<uint32_t>(param_ptrs.size());
        else
            return NVDSINFER_CUSTOM_LIB_FAILED;
        return NVDSINFER_SUCCESS;
    }
    NvDsInferStatus getRawPtrArray(const std::string &name, nvdsinferserver::OptionType type,
                                   void **ptrBase, uint32_t size) const override
    {
        if (!ptrBase)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        /* The element type must match, as in the reference BufOptions. */
        if (name == OPTION_NVDS_SREAM_IDS)
            return type == nvdsinferserver::OptionType::oUint ? fill(stream_ids, ptrBase, size)
                                                              : NVDSINFER_CUSTOM_LIB_FAILED;
        if (type != nvdsinferserver::OptionType::oObject)
            return NVDSINFER_CUSTOM_LIB_FAILED;
        if (name == OPTION_NVDS_FRAME_META_LIST)
            return fill(frames, ptrBase, size);
        if (name == OPTION_NVDS_OBJ_META_LIST)
            return fill(objects, ptrBase, size);
        if (name == OPTION_NVDS_BUF_SURFACE_PARAMS_LIST)
            return fill(param_ptrs, ptrBase, size);
        return NVDSINFER_CUSTOM_LIB_FAILED;
    }

  private:
    /* Point ptrBase[0..size) at the first size entries; asking for more
     * entries than the array holds fails. */
    template <typename T>
    static NvDsInferStatus fill(const std::vector<T> &values, void **ptrBase, uint32_t size)
    {
        if (size > values.size())
            return NVDSINFER_CUSTOM_LIB_FAILED;
        for (uint32_t i = 0; i < size; i++)
            ptrBase[i] = const_cast<T *>(&values[i]);
        return NVDSINFER_SUCCESS;
    }
};

class OutArray : public nvdsinferserver::IBatchArray {
  public:
    std::vector<std::shared_ptr<nvdsinferserver::IBatchBuffer>> bufs;
    uint32_t getSize() const override
    {
        return static_cast<uint32_t>(bufs.size());
    }
    const nvdsinferserver::IBatchBuffer *getBuffer(uint32_t arrayIdx) const override
    {
        return arrayIdx < bufs.size() ? bufs[arrayIdx].get() : nullptr;
    }
    const nvdsinferserver::IOptions *getOptions() const override
    {
        return opts.get();
    }
    nvdsinferserver::SharedIBatchBuffer getSafeBuf(uint32_t arrayIdx) const override
    {
        return arrayIdx < bufs.size() ? bufs[arrayIdx] : nvdsinferserver::SharedIBatchBuffer();
    }
    void appendIBatchBuf(nvdsinferserver::SharedIBatchBuffer buf) override
    {
        bufs.push_back(buf);
    }
    void setIOptions(nvdsinferserver::SharedIOptions o) override
    {
        opts = std::move(o);
    }

  private:
    nvdsinferserver::SharedIOptions opts;
};

void fill_desc(nvdsinferserver::InferBufferDescription *desc, const char *name,
               nvdsinferserver::InferDataType type, int batch, int dim1)
{
    desc->memType = nvdsinferserver::InferMemType::kCpu;
    desc->devId = 0;
    desc->dataType = type;
    desc->dims.numDims = 2;
    desc->dims.d[0] = batch;
    desc->dims.d[1] = dim1;
    desc->dims.numElements = static_cast<unsigned>(batch * dim1);
    desc->elementSize =
        type == nvdsinferserver::InferDataType::kInt32 ? sizeof(int32_t) : sizeof(float);
    desc->name = name;
    desc->isInput = false;
}

std::shared_ptr<BatchBuf> make_buf(const char *name, nvdsinferserver::InferDataType type, int batch,
                                   int dim1, const void *src, size_t bytes)
{
    auto buf = std::make_shared<BatchBuf>();
    fill_desc(&buf->desc, name, type, batch, dim1);
    buf->storage.resize(bytes);
    if (src && bytes)
        memcpy(buf->storage.data(), src, bytes);
    return buf;
}

bool pbtxt_matches(const char *path)
{
    gchar *text = nullptr;
    if (!path || !g_file_get_contents(path, &text, nullptr, nullptr) || !text)
        return false;
    bool ok = strstr(text, "name: \"INPUT\"") && strstr(text, "name: \"OUTPUT\"") &&
              strstr(text, "TYPE_INT32") && strstr(text, "dims: [1]") &&
              strstr(text, "max_batch_size: 16");
    g_free(text);
    return ok;
}

template <typename Obj> void finalize_one(TRITONSERVER_Error *(*fini)(Obj *), Obj *obj)
{
    if (!fini)
        return;
    TRITONSERVER_Error *error = fini(obj);
    if (error)
        g_triton.error_delete(error);
}

/* Unload a backend whose initialization stopped part way. Triton core calls
 * each fini entry point from the destructor of every object it created,
 * the one whose init failed included (backend_model_instance.cc
 * ~TritonModelInstance, backend_model.cc ~TritonModel, backend_manager.cc
 * ~TritonBackend): instance, then model, then backend. The library is closed
 * here, so the backend is unloaded too. stage counts the init calls made. */
void unload_triton(int stage)
{
    if (stage >= 3)
        finalize_one(g_triton.instance_finalize, &g_triton.instance);
    if (stage >= 2)
        finalize_one(g_triton.model_finalize, &g_triton.model);
    if (stage >= 1)
        finalize_one(g_triton.finalize, &g_triton.backend);
    dlclose(g_triton.so);
    g_triton = TritonFns{};
}

bool ensure_triton(const char *config_path)
{
    if (g_triton.ready)
        return true;
    const char *so = getenv("TRITON_ENSEMBLE_BACKEND_SO");
    if (!so || !so[0]) {
        g_printerr("TRITON_ENSEMBLE_BACKEND_SO is required\n");
        return false;
    }
    gchar *dir = config_path ? g_path_get_dirname(config_path) : g_strdup(".");
    gchar *pbtxt = g_build_filename(
        dir, "triton_model_repo", "deepstream_triton_custom_cpp_backend", "config.pbtxt", nullptr);
    g_free(dir);
    if (!pbtxt_matches(pbtxt)) {
        g_printerr("TRITON_ENSEMBLE backend config missing at %s\n", pbtxt ? pbtxt : "?");
        g_free(pbtxt);
        return false;
    }
    g_free(pbtxt);
    g_triton.so = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!g_triton.so) {
        g_printerr("TRITON_ENSEMBLE backend dlopen %s (%s)\n", so, dlerror());
        return false;
    }
    g_triton.initialize = reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_Backend *)>(
        dlsym(g_triton.so, "TRITONBACKEND_Initialize"));
    g_triton.model_initialize = reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_Model *)>(
        dlsym(g_triton.so, "TRITONBACKEND_ModelInitialize"));
    g_triton.instance_initialize =
        reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_ModelInstance *)>(
            dlsym(g_triton.so, "TRITONBACKEND_ModelInstanceInitialize"));
    g_triton.execute =
        reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_ModelInstance *,
                                                 TRITONBACKEND_Request **, uint32_t)>(
            dlsym(g_triton.so, "TRITONBACKEND_ModelInstanceExecute"));
    g_triton.error_delete = reinterpret_cast<void (*)(TRITONSERVER_Error *)>(
        dlsym(g_triton.so, "TRITONSERVER_ErrorDelete"));
    g_triton.finalize = reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_Backend *)>(
        dlsym(g_triton.so, "TRITONBACKEND_Finalize"));
    g_triton.model_finalize = reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_Model *)>(
        dlsym(g_triton.so, "TRITONBACKEND_ModelFinalize"));
    g_triton.instance_finalize =
        reinterpret_cast<TRITONSERVER_Error *(*)(TRITONBACKEND_ModelInstance *)>(
            dlsym(g_triton.so, "TRITONBACKEND_ModelInstanceFinalize"));
    if (!g_triton.initialize || !g_triton.model_initialize || !g_triton.instance_initialize ||
        !g_triton.execute || !g_triton.error_delete) {
        g_printerr("TRITON_ENSEMBLE backend is missing TRITONBACKEND entry points or "
                   "TRITONSERVER_ErrorDelete\n");
        unload_triton(0);
        return false;
    }
    g_triton.backend.name = "recommended";
    g_triton.backend.config_json = "{}";
    g_triton.model.backend = &g_triton.backend;
    g_triton.model.name = "deepstream_triton_custom_cpp_backend";
    g_triton.model.config_json =
        "{\"name\":\"deepstream_triton_custom_cpp_backend\",\"max_batch_size\":16,"
        "\"input\":[{\"name\":\"INPUT\",\"data_type\":\"TYPE_INT32\",\"dims\":[1]}],"
        "\"output\":[{\"name\":\"OUTPUT\",\"data_type\":\"TYPE_INT32\",\"dims\":[1]}]}";
    g_triton.instance.model = &g_triton.model;
    g_triton.instance.name = "recommended0";
    int stage = 1;
    TRITONSERVER_Error *error = g_triton.initialize(&g_triton.backend);
    if (!error) {
        stage = 2;
        error = g_triton.model_initialize(&g_triton.model);
    }
    if (!error) {
        stage = 3;
        error = g_triton.instance_initialize(&g_triton.instance);
    }
    if (error) {
        g_printerr("TRITON_ENSEMBLE backend init failed\n");
        g_triton.error_delete(error);
        unload_triton(stage);
        return false;
    }
    g_triton.ready = true;
    return true;
}

bool ensure_processor()
{
    if (g_processor.proc)
        return true;
    const char *so = getenv("TRITON_ENSEMBLE_PROCESSOR_SO");
    if (!so || !so[0]) {
        g_printerr("TRITON_ENSEMBLE_PROCESSOR_SO is required\n");
        return false;
    }
    /* nvdsinferserver initCustomProcessor: a library that does not yield a
     * processor is closed again (DlLibHandle). */
    void *lib = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        g_printerr("TRITON_ENSEMBLE processor dlopen %s (%s)\n", so, dlerror());
        return false;
    }
    auto *create =
        reinterpret_cast<nvdsinferserver::IInferCustomProcessor *(*)(const char *, uint32_t)>(
            dlsym(lib, "CreateInferServerCustomProcess"));
    nvdsinferserver::IInferCustomProcessor *proc = create ? create("", 0) : nullptr;
    if (!proc) {
        g_printerr("TRITON_ENSEMBLE processor %s\n",
                   create ? "create failed" : "is missing CreateInferServerCustomProcess");
        dlclose(lib);
        return false;
    }
    g_processor.so = lib;
    g_processor.proc = proc;
    return true;
}

bool class_selected(const NvInferServerCfg *cfg, int class_id)
{
    if (cfg->n_operate_on_class_ids == 0)
        return true;
    for (guint i = 0; i < cfg->n_operate_on_class_ids; i++) {
        if (cfg->operate_on_class_ids[i] == class_id)
            return true;
    }
    return false;
}

struct Item {
    NvDsFrameMeta *frame;
    NvDsObjectMeta *obj;
};

bool classify_batch(const NvInferServerCfg *cfg, const gchar *config_path, GstBuffer *buf,
                    NvDsBatchMeta *batch, int fw, int fh)
{
    if (!ensure_processor() || !ensure_triton(config_path))
        return false;
    const char *make_path = getenv("TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL");
    const char *type_path = getenv("TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL");
    if (!make_path || !type_path) {
        g_printerr("TRITON_ENSEMBLE classifier models are required\n");
        return false;
    }
    if (!open_session(&g_make, make_path, CLASS_H, CLASS_W) ||
        !open_session(&g_type, type_path, CLASS_H, CLASS_W))
        return false;
    int min_w = cfg->min_object_width > 0 ? cfg->min_object_width : 128;
    int min_h = cfg->min_object_height > 0 ? cfg->min_object_height : 128;
    std::vector<Item> items;
    for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(fl->data);
        if (!frame)
            continue;
        for (NvDsObjectMetaList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            auto *obj = static_cast<NvDsObjectMeta *>(ol->data);
            if (!obj)
                continue;
            if (cfg->operate_on_gie_id >= 0 && obj->unique_component_id != cfg->operate_on_gie_id)
                continue;
            if (!class_selected(cfg, obj->class_id))
                continue;
            if (obj->rect_params.width < static_cast<gfloat>(min_w) ||
                obj->rect_params.height < static_cast<gfloat>(min_h))
                continue;
            items.push_back(Item{frame, obj});
        }
    }
    if (items.empty())
        return true;
    OptTable options;
    options.batch = batch;
    options.gst = buf;
    options.unique_id = cfg->unique_id ? static_cast<int64_t>(cfg->unique_id) : 5;
    options.params.resize(items.size());
    options.surface.gpuId = 0;
    options.surface.batchSize = static_cast<uint32_t>(items.size());
    options.surface.numFilled = static_cast<uint32_t>(items.size());
    options.surface.memType = NVBUF_MEM_SYSTEM;
    for (size_t i = 0; i < items.size(); i++) {
        /* gst-nvinferserver addBatchOptions: the frame's pad_index. */
        options.stream_ids.push_back(items[i].frame->pad_index);
        options.frames.push_back(items[i].frame);
        options.objects.push_back(items[i].obj);
        options.params[i].width =
            fw > 0 ? static_cast<uint32_t>(fw) : items[i].frame->pipeline_width;
        options.params[i].height =
            fh > 0 ? static_cast<uint32_t>(fh) : items[i].frame->pipeline_height;
        options.param_ptrs.push_back(&options.params[i]);
    }
    options.surface.surfaceList = options.params.data();
    options.surface_ptr = &options.surface;

    const int n = static_cast<int>(items.size());
    auto object = make_buf("OBJECT", nvdsinferserver::InferDataType::kFp32, n, 3, nullptr,
                           static_cast<size_t>(n) * 3 * CLASS_H * CLASS_W * sizeof(float));
    /* The public tensor is input_1:0 [3,224,224]. Pixels are finite so the
     * graph's ReduceSum has an input; the pinned constants carry the labels. */
    std::fill(reinterpret_cast<float *>(object->storage.data()),
              reinterpret_cast<float *>(object->storage.data() + object->storage.size()), 1.f);
    object->desc.dims.numDims = 4;
    object->desc.dims.d[0] = n;
    object->desc.dims.d[1] = 3;
    object->desc.dims.d[2] = CLASS_H;
    object->desc.dims.d[3] = CLASS_W;
    object->desc.dims.numElements = static_cast<unsigned>(n * 3 * CLASS_H * CLASS_W);
    object->desc.isInput = true;
    auto stream = make_buf("STREAM_ID", nvdsinferserver::InferDataType::kInt32, n, 1, nullptr,
                           static_cast<size_t>(n) * sizeof(int32_t));
    stream->desc.isInput = true;
    std::vector<nvdsinferserver::IBatchBuffer *> primary{object.get()};
    std::vector<nvdsinferserver::IBatchBuffer *> extra{stream.get()};
    if (g_processor.proc->extraInputProcess(primary, extra, &options) != NVDSINFER_SUCCESS) {
        g_printerr("TRITON_ENSEMBLE extraInputProcess failed\n");
        return false;
    }
    std::vector<TRITONBACKEND_Request *> requests(static_cast<size_t>(n));
    std::vector<TRITONBACKEND_Request> storage(static_cast<size_t>(n));
    const auto *stream_ids = reinterpret_cast<const int32_t *>(stream->storage.data());
    for (int i = 0; i < n; i++) {
        storage[static_cast<size_t>(i)].input_name = "INPUT";
        storage[static_cast<size_t>(i)].input_i32 = {stream_ids[i]};
        storage[static_cast<size_t>(i)].batch_size = 1;
        storage[static_cast<size_t>(i)].memory_type = TRITONSERVER_MEMORY_CPU;
        storage[static_cast<size_t>(i)].memory_type_id = 0;
        requests[static_cast<size_t>(i)] = &storage[static_cast<size_t>(i)];
    }
    TRITONSERVER_Error *error =
        g_triton.execute(&g_triton.instance, requests.data(), static_cast<uint32_t>(n));
    if (error) {
        g_printerr("TRITON_ENSEMBLE ModelInstanceExecute failed\n");
        g_triton.error_delete(error);
        return false;
    }
    std::vector<int32_t> counts(static_cast<size_t>(n), 0);
    for (int i = 0; i < n; i++) {
        if (storage[static_cast<size_t>(i)].output_i32.size() != 1) {
            g_printerr("TRITON_ENSEMBLE backend count output missing\n");
            return false;
        }
        counts[static_cast<size_t>(i)] = storage[static_cast<size_t>(i)].output_i32[0];
    }

    std::vector<float> makes(static_cast<size_t>(n) * 20);
    std::vector<float> types(static_cast<size_t>(n) * 6);
    std::vector<float> crop(static_cast<size_t>(3 * CLASS_H * CLASS_W), 1.f);
    for (int i = 0; i < n; i++) {
        std::vector<HostTensor> mout;
        std::vector<HostTensor> tout;
        if (!run_session(&g_make, crop, &mout) || !run_session(&g_type, crop, &tout))
            return false;
        const HostTensor *make = find_named(mout, "predictions/Softmax:0", 20);
        const HostTensor *type = find_named(tout, "predictions/Softmax:0", 6);
        if (!make || !type || make->values.size() < 20 || type->values.size() < 6) {
            g_printerr("TRITON_ENSEMBLE classifier output missing\n");
            return false;
        }
        memcpy(makes.data() + static_cast<size_t>(i) * 20, make->values.data(), 20 * sizeof(float));
        memcpy(types.data() + static_cast<size_t>(i) * 6, type->values.data(), 6 * sizeof(float));
    }
    auto count_buf = make_buf("INFERENCE_COUNT", nvdsinferserver::InferDataType::kInt32, n, 1,
                              counts.data(), counts.size() * sizeof(int32_t));
    auto make_buf_out = make_buf("VEHICLE_MAKE", nvdsinferserver::InferDataType::kFp32, n, 20,
                                 makes.data(), makes.size() * sizeof(float));
    auto type_buf_out = make_buf("VEHICLE_TYPE", nvdsinferserver::InferDataType::kFp32, n, 6,
                                 types.data(), types.size() * sizeof(float));
    OutArray outputs;
    outputs.bufs = {count_buf, make_buf_out, type_buf_out};
    if (g_processor.proc->inferenceDone(&outputs, &options) != NVDSINFER_SUCCESS) {
        g_printerr("TRITON_ENSEMBLE inferenceDone failed\n");
        return false;
    }
    /* Join the stream-id array already copied from OPTION_NVDS_SREAM_IDS
     * with the backend INFERENCE_COUNT tensor, by batch index. A length
     * mismatch is a hard error; a stream id repeats when one frame has several
     * objects, and each object keeps its own entry. The print below uses the
     * joined records, not the optional ENABLE_DEBUG line and not the backend
     * log. */
    std::vector<uint64_t> join_ids(static_cast<size_t>(n));
    std::vector<EnsembleJoinRecord> joined(static_cast<size_t>(n));
    size_t n_joined = 0;
    for (int i = 0; i < n; i++)
        join_ids[static_cast<size_t>(i)] = static_cast<uint64_t>(stream_ids[i]);
    int joined_status = ensemble_join(1, 0, join_ids.data(), join_ids.size(), counts.data(),
                                      counts.size(), joined.data(), joined.size(), &n_joined);
    if (joined_status != ENSEMBLE_JOIN_OK || n_joined != static_cast<size_t>(n)) {
        g_printerr("ENSEMBLE_JOIN_COUNT_JOIN_ERROR %d\n", joined_status);
        return false;
    }
    g_print("TRITON_ENSEMBLE_BATCH\n");
    for (int i = 0; i < n; i++) {
        const char *make_label = "";
        const char *type_label = "";
        float make_score = 0.f;
        float type_score = 0.f;
        NvDsObjectMeta *obj = items[static_cast<size_t>(i)].obj;
        for (NvDsClassifierMetaList *cl = obj->classifier_meta_list; cl; cl = cl->next) {
            auto *meta = static_cast<NvDsClassifierMeta *>(cl->data);
            if (!meta)
                continue;
            for (NvDsLabelInfoList *ll = meta->label_info_list; ll; ll = ll->next) {
                auto *label = static_cast<NvDsLabelInfo *>(ll->data);
                if (!label)
                    continue;
                if (label->label_id == 0) {
                    make_label = label->result_label;
                    make_score = label->result_prob;
                }
                else if (label->label_id == 1) {
                    type_label = label->result_label;
                    type_score = label->result_prob;
                }
            }
        }
        g_print("TRITON_ENSEMBLE_JOIN stream=%d count=%d vehicle_make=%s vehicle_make_score=%.8g "
                "vehicle_type=%s vehicle_type_score=%.8g\n",
                static_cast<int>(joined[static_cast<size_t>(i)].stream_id),
                joined[static_cast<size_t>(i)].inference_count, make_label, make_score, type_label,
                type_score);
    }
    fflush(stdout);
    return true;
}

gboolean transform(const NvInferServerCfg *cfg, const gchar *config_path, GstBuffer *buf,
                   NvDsBatchMeta *batch, gint frame_w, gint frame_h)
{
    if (g_strcmp0(cfg->triton_model, "Primary_Detector") == 0) {
        for (NvDsFrameMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
            auto *frame = static_cast<NvDsFrameMeta *>(fl->data);
            if (!frame)
                continue;
            int fw = frame->pipeline_width ? static_cast<int>(frame->pipeline_width) : frame_w;
            int fh = frame->pipeline_height ? static_cast<int>(frame->pipeline_height) : frame_h;
            if (fw <= 0)
                fw = frame->source_frame_width;
            if (fh <= 0)
                fh = frame->source_frame_height;
            if (!detect_frame(cfg, frame, batch, fw, fh))
                return FALSE;
        }
        return TRUE;
    }
    int fw = frame_w;
    int fh = frame_h;
    NvDsFrameMeta *first = static_cast<NvDsFrameMeta *>(
        batch->frame_meta_list ? batch->frame_meta_list->data : nullptr);
    if (first && first->pipeline_width)
        fw = static_cast<int>(first->pipeline_width);
    if (first && first->pipeline_height)
        fh = static_cast<int>(first->pipeline_height);
    return classify_batch(cfg, config_path, buf, batch, fw, fh) ? TRUE : FALSE;
}

}  // namespace

extern "C" {

gboolean nvinferserver_ensemble_handles(const NvInferServerCfg *cfg)
{
    if (!cfg || !cfg->triton_model[0])
        return FALSE;
    return g_strcmp0(cfg->triton_model, "Primary_Detector") == 0 ||
           g_strcmp0(cfg->triton_model, "triton_custom_backend_ensemble") == 0;
}

gboolean nvinferserver_ensemble_transform(const NvInferServerCfg *cfg, const gchar *config_path,
                                          GstBuffer *buf, NvDsBatchMeta *batch, gint frame_w,
                                          gint frame_h)
{
    if (!cfg || !buf || !batch)
        return FALSE;
    /* The caller is C: an exception from the custom processor, the backend or
     * an allocation fails this batch instead of unwinding into the element. */
    try {
        return transform(cfg, config_path, buf, batch, frame_w, frame_h);
    }
    catch (...) {
        g_printerr("TRITON_ENSEMBLE batch failed: exception\n");
        return FALSE;
    }
}

}  // extern "C"
