/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* mainstream change: open datamap plus the appsrc loader bridge the
 * lidar sample calls. The closed libnvdsgst_3d_gst is not on this machine. */
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <ds3d/common/hpp/dataloader.hpp>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/common.h>
#include <ds3d/common/hpp/obj.hpp>
#include <ds3d/gst/nvds3d_meta.h>

#include "ds3d_buf.h"

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace {

struct MapEntry {
    ds3d::TIdType type = 0;
    ds3d::abiRefAny *ref = nullptr;
};

class DataHashMap : public ds3d::abiDataMap {
public:
    ~DataHashMap() override { clear_i(); }

    ds3d::ErrCode setBuf_i(const char *key, ds3d::TIdType tid, ds3d::abiRefAny *data) override
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!key || !data)
            return ds3d::ErrCode::kNullPtr;
        auto &slot = entries_[key];
        if (slot.ref)
            slot.ref->destroy();
        slot.type = tid;
        slot.ref = data;
        return ds3d::ErrCode::kGood;
    }

    ds3d::ErrCode getBuf_i(const char *key, ds3d::TIdType tid, const ds3d::abiRefAny *&data) const override
    {
        std::lock_guard<std::mutex> lock(mu_);
        data = nullptr;
        if (!key)
            return ds3d::ErrCode::kNullPtr;
        auto found = entries_.find(key);
        if (found == entries_.end() || !found->second.ref)
            return ds3d::ErrCode::kNotFound;
        if (found->second.type != tid)
            return ds3d::ErrCode::kTypeId;
        data = found->second.ref;
        return ds3d::ErrCode::kGood;
    }

    ds3d::ErrCode removeBuf_i(const char *key) override
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!key)
            return ds3d::ErrCode::kNullPtr;
        auto found = entries_.find(key);
        if (found == entries_.end())
            return ds3d::ErrCode::kNotFound;
        if (found->second.ref)
            found->second.ref->destroy();
        entries_.erase(found);
        return ds3d::ErrCode::kGood;
    }

    bool has_i(const char *key) const override
    {
        std::lock_guard<std::mutex> lock(mu_);
        return key && entries_.find(key) != entries_.end();
    }

    ds3d::ErrCode clear_i() override
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto &item : entries_) {
            if (item.second.ref)
                item.second.ref->destroy();
        }
        entries_.clear();
        return ds3d::ErrCode::kGood;
    }

    ds3d::ErrCode copy_i(ds3d::abiDataMap *input, ds3d::DataMapPolicy, char *) override
    {
        return copy_from(input, nullptr);
    }

    ds3d::ErrCode copy_i(ds3d::abiDataMap *input, const char *key, ds3d::DataMapPolicy, char *) override
    {
        return copy_from(input, key);
    }

    int32_t getSize_i() override
    {
        std::lock_guard<std::mutex> lock(mu_);
        return static_cast<int32_t>(entries_.size());
    }

    // Calls fn(key, type, ref) for every entry, under the map lock.
    template <typename Fn> void forEach(Fn fn) const
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto &item : entries_)
            fn(item.first.c_str(), item.second.type, item.second.ref);
    }

    void printDebug_i() const override
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto &item : entries_)
            std::fprintf(stderr, "datamap key %s\n", item.first.c_str());
    }

private:
    ds3d::ErrCode copy_from(ds3d::abiDataMap *input, const char *only)
    {
        if (!input)
            return ds3d::ErrCode::kNullPtr;
        auto *src = dynamic_cast<DataHashMap *>(input);
        if (!src)
            return ds3d::ErrCode::kUnsupported;
        std::lock_guard<std::mutex> lock_src(src->mu_);
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto &item : src->entries_) {
            if (only && item.first != only)
                continue;
            auto &slot = entries_[item.first];
            if (slot.ref)
                slot.ref->destroy();
            slot.type = item.second.type;
            slot.ref = item.second.ref ? static_cast<ds3d::abiRefAny *>(item.second.ref->refCopy_i()) : nullptr;
        }
        return ds3d::ErrCode::kGood;
    }

    mutable std::mutex mu_;
    std::unordered_map<std::string, MapEntry> entries_;
};

struct NvDs3DMeta {
    GstMeta meta;
    ds3d::abiRefDataMap *map;
};

GType meta_api()
{
    static GType type = 0;
    if (type == 0)
        type = g_type_from_name("NvDs3DDataMapMetaAPI");
    if (type == 0) {
        /* tags must be a non-null, NULL-terminated array. The app, the
         * gstnvds3d plugin, and the loader each link this static lib. */
        static const gchar *tags[] = {nullptr};
        type = gst_meta_api_type_register("NvDs3DDataMapMetaAPI", tags);
    }
    return type;
}

const GstMetaInfo *meta_info();

gboolean meta_init(GstMeta *meta, gpointer, GstBuffer *)
{
    reinterpret_cast<NvDs3DMeta *>(meta)->map = nullptr;
    return TRUE;
}

void meta_free(GstMeta *meta, GstBuffer *)
{
    auto *self = reinterpret_cast<NvDs3DMeta *>(meta);
    if (self->map) {
        self->map->destroy();
        self->map = nullptr;
    }
}

gboolean meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *, GQuark type, gpointer)
{
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return FALSE;
    auto *src = reinterpret_cast<NvDs3DMeta *>(meta);
    auto *copy = reinterpret_cast<NvDs3DMeta *>(gst_buffer_add_meta(dest, meta_info(), nullptr));
    if (!copy)
        return FALSE;
    copy->map = src->map ? static_cast<ds3d::abiRefDataMap *>(src->map->refCopy_i()) : nullptr;
    return TRUE;
}

const GstMetaInfo *meta_info()
{
    static const GstMetaInfo *info = nullptr;
    if (!info)
        info = gst_meta_get_info("NvDs3DDataMapMeta");
    if (!info) {
        GType api = meta_api();
        if (api)
            info = gst_meta_register(api, "NvDs3DDataMapMeta", sizeof(NvDs3DMeta), meta_init,
                                     meta_free, meta_transform);
    }
    return info;
}

NvDs3DMeta *meta_of(GstBuffer *buf)
{
    if (!buf)
        return nullptr;
    return reinterpret_cast<NvDs3DMeta *>(gst_buffer_get_meta(buf, meta_api()));
}

struct LoaderBridge {
    ds3d::abiRefDataLoader *ref = nullptr;
    bool eos = false;
    bool in_push = false;
};

void bridge_destroy(gpointer data)
{
    auto *bridge = static_cast<LoaderBridge *>(data);
    if (bridge && bridge->ref)
        bridge->ref->destroy();
    delete bridge;
}

void on_need_data(GstAppSrc *src, guint, gpointer user)
{
    auto *bridge = static_cast<LoaderBridge *>(user);
    if (!bridge || !bridge->ref || bridge->eos || bridge->in_push)
        return;
    bridge->in_push = true;
    ds3d::abiDataLoader *loader = bridge->ref->data();
    ds3d::abiRefDataMap *map = nullptr;
    ds3d::ErrCode code = loader ? loader->readData_i(map) : ds3d::ErrCode::kNullPtr;
    if (code == ds3d::ErrCode::KEndOfStream || (ds3d::isGood(code) && !map)) {
        bridge->eos = true;
        bridge->in_push = false;
        gst_app_src_end_of_stream(src);
        return;
    }
    if (!ds3d::isGood(code) || !map) {
        bridge->eos = true;
        bridge->in_push = false;
        if (map)
            map->destroy();
        GST_ELEMENT_ERROR(src, RESOURCE, READ, ("lidar dataloader read failed"),
                          ("code %d", static_cast<int>(code)));
        return;
    }
    GstBuffer *buf = nullptr;
    ds3d::ErrCode made = NvDs3D_CreateGstBuf(buf, map, true);
    if (!ds3d::isGood(made) || !buf) {
        map->destroy();
        bridge->in_push = false;
        GST_ELEMENT_ERROR(src, RESOURCE, READ, ("lidar datamap buffer failed"), (nullptr));
        return;
    }
    GstFlowReturn ret = gst_app_src_push_buffer(src, buf);
    bridge->in_push = false;
    if (ret != GST_FLOW_OK && ret != GST_FLOW_FLUSHING) {
        GST_ELEMENT_ERROR(src, STREAM, FAILED, ("appsrc push failed"), ("flow %d", ret));
    }
}

// Hands an fp32 PointXYZ / LidarXYZI frame to fn with the memory it lives in.
// Frames of another type, or with no memory type, are left alone. ref is a
// stored abiFrame entry. FALSE when fn failed.
bool visit_points(const ds3d::abiRefAny *ref, GstNvDs3dPointsFn fn, gpointer user)
{
    const auto *frame = static_cast<const ds3d::abiFrame *>(ref->data());
    guint stride = 0;
    if (frame->frameType() == ds3d::FrameType::kPointXYZ)
        stride = 3;
    else if (frame->frameType() == ds3d::FrameType::kLidarXYZI)
        stride = 4;
    if (!stride || frame->dataType() != ds3d::DataType::kFp32 || !frame->base())
        return true;
    GstNvDs3dPointsMem mem = GST_NVDS3D_POINTS_HOST;
    if (frame->memType() == ds3d::MemType::kGpuCuda)
        mem = GST_NVDS3D_POINTS_DEVICE;
    else if (frame->memType() != ds3d::MemType::kCpu &&
             frame->memType() != ds3d::MemType::kCpuPinned)
        return true;
    size_t npoints = frame->bytes() / (stride * sizeof(float));
    if (!npoints)
        return true;
    return fn(static_cast<float *>(frame->base()), npoints, stride, mem,
              static_cast<gint>(frame->devId()), user) != FALSE;
}

// appsink side of NvDs3D_CreateDataRenderSink: every ds3d/datamap sample
// reaching the sink goes to the datarender (abi_dataprocess.h: preroll_i on
// the first buffer, render_i for each).
struct RenderBridge {
    ds3d::abiRefDataRender *ref = nullptr;
};

void render_bridge_destroy(gpointer data)
{
    auto *bridge = static_cast<RenderBridge *>(data);
    bridge->ref->destroy();
    delete bridge;
}

GstFlowReturn render_sample(GstAppSink *sink, RenderBridge *bridge, bool preroll)
{
    GstSample *sample = preroll ? gst_app_sink_pull_preroll(sink) : gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_FLUSHING;
    // The sample, and with it the buffer's datamap, lives until the render
    // reports the data done (its callback reference is dropped).
    std::shared_ptr<GstSample> hold(sample, gst_sample_unref);
    const ds3d::abiRefDataMap *map = nullptr;
    GstBuffer *buf = gst_sample_get_buffer(sample);
    if (!buf || !ds3d::isGood(NvDs3D_Find1stDataMap(buf, map)) || !map) {
        GST_ELEMENT_ERROR(sink, STREAM, FORMAT, ("datarender input is not a DS3D datamap buffer"),
                          (nullptr));
        return GST_FLOW_ERROR;
    }
    ds3d::abiDataRender *render = bridge->ref->data();
    ds3d::ErrCode code;
    if (preroll) {
        code = render->preroll_i(map);
    }
    else {
        ds3d::GuardCB<ds3d::abiOnDataCB> done;
        done.setFn<ds3d::ErrCode, const ds3d::abiRefDataMap *>(
            [hold](ds3d::ErrCode, const ds3d::abiRefDataMap *) {});
        code = render->render_i(map, done.abiRef());
    }
    if (!ds3d::isGood(code)) {
        GST_ELEMENT_ERROR(sink, STREAM, FAILED,
                          ("datarender %s failed", preroll ? "preroll" : "render"),
                          ("code %d", static_cast<int>(code)));
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

GstFlowReturn on_new_preroll(GstAppSink *sink, gpointer user)
{
    return render_sample(sink, static_cast<RenderBridge *>(user), true);
}

GstFlowReturn on_new_sample(GstAppSink *sink, gpointer user)
{
    return render_sample(sink, static_cast<RenderBridge *>(user), false);
}

}  // namespace

extern "C" {

gboolean gst_nvds3d_buf_is_ds3d(GstBuffer *buf)
{
    return NvDs3D_IsDs3DBuf(buf) ? TRUE : FALSE;
}

gboolean gst_nvds3d_buf_foreach_points(GstBuffer *buf, GstNvDs3dPointsFn fn, gpointer user)
{
    const ds3d::abiRefDataMap *ref = nullptr;
    if (!fn || !ds3d::isGood(NvDs3D_Find1stDataMap(buf, ref)) || !ref || !ref->data())
        return FALSE;
    const ds3d::TIdType frame_id = ds3d::abiFrame::__typeid();
    bool ok = true;
    if (const auto *hash = dynamic_cast<const DataHashMap *>(ref->data())) {
        hash->forEach([&](const char *, ds3d::TIdType tid, const ds3d::abiRefAny *data) {
            if (tid == frame_id && !visit_points(data, fn, user))
                ok = false;
        });
        return ok ? TRUE : FALSE;
    }
    // A datamap of another implementation cannot be listed: use the DS3D
    // point-cloud keys from ds3d/common/common.h.
    for (const char *key : {ds3d::kPointXYZ, ds3d::kLidarXYZI}) {
        const ds3d::abiRefAny *data = nullptr;
        if (ds3d::isGood(ref->data()->getBuf_i(key, frame_id, data)) &&
            !visit_points(data, fn, user))
            ok = false;
    }
    return ok ? TRUE : FALSE;
}

GstBuffer *gst_nvds3d_buf_merge(GstBuffer *const *bufs, guint n)
{
    if (!bufs || n == 0)
        return nullptr;
    ds3d::abiRefDataMap *merged = NvDs3d_CreateDataHashMap();
    for (guint i = 0; i < n; ++i) {
        const ds3d::abiRefDataMap *ref = nullptr;
        if (!ds3d::isGood(NvDs3D_Find1stDataMap(bufs[i], ref)) || !ref || !ref->data() ||
            !ds3d::isGood(merged->data()->copy_i(const_cast<ds3d::abiDataMap *>(ref->data()),
                                                 ds3d::DataMapPolicy{}, nullptr))) {
            merged->destroy();
            return nullptr;
        }
    }
    GstBuffer *out = nullptr;
    if (!ds3d::isGood(NvDs3D_CreateGstBuf(out, merged, true))) {
        merged->destroy();
        return nullptr;
    }
    return out;
}

ds3d::abiRefDataMap *NvDs3d_CreateDataHashMap()
{
    return ds3d::NewAbiRef<ds3d::abiDataMap>(new DataHashMap());
}

ds3d::ErrCode NvDs3D_CreateGstBuf(GstBuffer *&outBuf, ds3d::abiRefDataMap *datamap, bool takeOwner)
{
    outBuf = nullptr;
    if (!datamap)
        return ds3d::ErrCode::kNullPtr;
    GstBuffer *buf = gst_buffer_new_allocate(nullptr, sizeof(NvDs3DBuffer), nullptr);
    if (!buf)
        return ds3d::ErrCode::kMem;
    GstMapInfo mapped;
    if (!gst_buffer_map(buf, &mapped, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return ds3d::ErrCode::kMem;
    }
    auto *body = reinterpret_cast<NvDs3DBuffer *>(mapped.data);
    body->magicID = NVDS3D_BUF_MAGIC_ID;
    body->datamap = datamap;
    gst_buffer_unmap(buf, &mapped);
    const GstMetaInfo *info = meta_info();
    if (!info) {
        gst_buffer_unref(buf);
        return ds3d::ErrCode::kGst;
    }
    auto *meta = reinterpret_cast<NvDs3DMeta *>(gst_buffer_add_meta(buf, info, nullptr));
    if (!meta) {
        gst_buffer_unref(buf);
        return ds3d::ErrCode::kGst;
    }
    meta->map = takeOwner ? datamap : static_cast<ds3d::abiRefDataMap *>(datamap->refCopy_i());
    outBuf = buf;
    return ds3d::ErrCode::kGood;
}

ds3d::ErrCode NvDs3D_CreateEmptyBatchMeta(GstBuffer *, NvDsBatchMeta *&batchMeta, uint32_t)
{
    batchMeta = nullptr;
    return ds3d::ErrCode::kUnsupported;
}

bool NvDs3D_IsDs3DBuf(GstBuffer *buf)
{
    if (meta_of(buf))
        return true;
    if (!buf || gst_buffer_get_size(buf) < sizeof(NvDs3DBuffer))
        return false;
    GstMapInfo mapped;
    if (!gst_buffer_map(buf, &mapped, GST_MAP_READ))
        return false;
    bool ok = mapped.size >= sizeof(NvDs3DBuffer) &&
              reinterpret_cast<const NvDs3DBuffer *>(mapped.data)->magicID == NVDS3D_BUF_MAGIC_ID;
    gst_buffer_unmap(buf, &mapped);
    return ok;
}

ds3d::ErrCode NvDs3D_BatchMeta_SetDataMapAsMeta(NvDsBatchMeta *, const ds3d::abiRefDataMap *)
{
    return ds3d::ErrCode::kUnsupported;
}

ds3d::ErrCode NvDs3D_Find1stDataMap(GstBuffer *buf, const ds3d::abiRefDataMap *&datamap)
{
    datamap = nullptr;
    if (!buf)
        return ds3d::ErrCode::kNullPtr;
    if (NvDs3DMeta *meta = meta_of(buf)) {
        if (!meta->map)
            return ds3d::ErrCode::kNotFound;
        datamap = meta->map;
        return ds3d::ErrCode::kGood;
    }
    if (gst_buffer_get_size(buf) < sizeof(NvDs3DBuffer))
        return ds3d::ErrCode::kNotFound;
    GstMapInfo mapped;
    if (!gst_buffer_map(buf, &mapped, GST_MAP_READ))
        return ds3d::ErrCode::kGst;
    const auto *body = reinterpret_cast<const NvDs3DBuffer *>(mapped.data);
    ds3d::ErrCode code = ds3d::ErrCode::kNotFound;
    if (mapped.size >= sizeof(NvDs3DBuffer) && body->magicID == NVDS3D_BUF_MAGIC_ID && body->datamap) {
        datamap = body->datamap;
        code = ds3d::ErrCode::kGood;
    }
    gst_buffer_unmap(buf, &mapped);
    return code;
}

ds3d::ErrCode NvDs3D_UpdateDataMap(GstBuffer *buf, const ds3d::abiRefDataMap *datamap)
{
    if (!buf || !datamap)
        return ds3d::ErrCode::kNullPtr;
    NvDs3DMeta *meta = meta_of(buf);
    if (!meta)
        return ds3d::ErrCode::kNotFound;
    ds3d::abiRefDataMap *copy = static_cast<ds3d::abiRefDataMap *>(datamap->refCopy_i());
    if (meta->map)
        meta->map->destroy();
    meta->map = copy;
    return ds3d::ErrCode::kGood;
}

ds3d::ErrCode NvDs3D_GstAppSrcSetDataloader(GstAppSrc *src, ds3d::abiRefDataLoader *refLoader)
{
    if (!src || !refLoader || !refLoader->data())
        return ds3d::ErrCode::kNullPtr;
    auto *bridge = new LoaderBridge();
    bridge->ref = refLoader;
    g_object_set_data_full(G_OBJECT(src), "nvds3d-loader", bridge, bridge_destroy);
    g_signal_connect(src, "need-data", G_CALLBACK(on_need_data), bridge);
    return ds3d::ErrCode::kGood;
}

// Takes the caller's render reference (nvds3d_gst_plugin.h passes
// render.release()); the appsink drops it when it is destroyed.
ds3d::ErrCode NvDs3D_GstAppSinkSetDataRender(GstAppSink *sink, ds3d::abiRefDataRender *refRender)
{
    if (!sink || !refRender || !refRender->data()) {
        if (refRender)
            refRender->destroy();
        return ds3d::ErrCode::kNullPtr;
    }
    auto *bridge = new RenderBridge();
    bridge->ref = refRender;
    GstAppSinkCallbacks callbacks = {};
    callbacks.new_preroll = on_new_preroll;
    callbacks.new_sample = on_new_sample;
    gst_app_sink_set_callbacks(sink, &callbacks, bridge, render_bridge_destroy);
    return ds3d::ErrCode::kGood;
}

}  // extern "C"
