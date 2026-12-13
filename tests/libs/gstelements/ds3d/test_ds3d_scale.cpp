// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// nvds3dfilter / nvds3dmixer "scale" transform on ds3d/datamap buffers that
// carry a real NvDs3DBuffer body.
// Contract: includes/ds3d/gst/nvds3d_meta.h (NvDs3DBuffer = 'DS3D' magic plus
// a datamap pointer; NvDs3D_Find1stDataMap), common/func_utils.h (kPointXYZ
// is 3 values per point, kLidarXYZI is 4), common/common.h (DS3D::PointXYZ,
// DS3D::LidarXYZI keys) and the deepstream-3d-lidar-sensor-fusion configs,
// which feed nvds3dmixer per-source keys (DS3D::LidarXYZI_0, _1, ...).
// The scale transform must change the point values, never the buffer body.
// A frame keeps the memory it declares (abi_frame.h memType()/devId(),
// idatatype.h MemType): host and pinned frames are scaled on the host, a
// kGpuCuda frame is scaled in place on its own device.
#include <gst/gst.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <ds3d/common/common.h>
#include <ds3d/common/func_utils.h>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/impl/impl_frames.h>
#include <ds3d/gst/nvds3d_meta.h>

#include "gstnvds3dfilter.h"

namespace {

int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                   \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

bool g_fail_map;
bool g_fail_alloc;  // allocations of NvDs3DBuffer size fail while set

// Requests for an in-place device scale. The wrapper records them and fails:
// the pointers in this test are host memory and must not reach HIP.
struct DeviceScale {
    const float *points;
    size_t npoints;
    guint stride;
    float scale;
    gint dev_id;
};
std::vector<DeviceScale> g_device_scales;

}  // namespace

extern "C" gboolean __wrap_gst_nvds3d_hip_scale_device(float *points, size_t npoints, guint stride,
                                                       float scale, gint dev_id)
{
    g_device_scales.push_back({points, npoints, stride, scale, dev_id});
    return FALSE;
}

// Fault injection (-Wl,--wrap): no GPU or HIP is faked.
extern "C" gboolean __real_gst_buffer_map(GstBuffer *, GstMapInfo *, GstMapFlags);
extern "C" gboolean __wrap_gst_buffer_map(GstBuffer *buf, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_map && (flags & GST_MAP_WRITE))
        return FALSE;
    return __real_gst_buffer_map(buf, info, flags);
}
extern "C" GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *, gsize, GstAllocationParams *);
extern "C" GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize size,
                                                     GstAllocationParams *p)
{
    if (g_fail_alloc && size == sizeof(NvDs3DBuffer))
        return nullptr;
    return __real_gst_buffer_new_allocate(a, size, p);
}

namespace {

const char *k_scale2 = "name: f\n"
                       "type: ds3d::datafilter\n"
                       "config_body:\n"
                       "  transform: scale\n"
                       "  scale: 2.0\n";
const char *k_sync_scale2 = "name: m\n"
                            "type: ds3d::datamixer\n"
                            "config_body:\n"
                            "  force_sync: true\n"
                            "  transform: scale\n"
                            "  scale: 2.0\n";

// Adds an fp32 point frame under key. channels is 3 (kPointXYZ) or 4
// (kLidarXYZI); value i is base + i. Returns the frame's base pointer.
float *add_points(ds3d::GuardDataMap &map, const char *key, int points, int channels, float base,
                  ds3d::MemType mem = ds3d::MemType::kCpu, int64_t dev_id = 0)
{
    size_t n = static_cast<size_t>(points) * static_cast<size_t>(channels);
    auto *data = new float[n];
    for (size_t i = 0; i < n; ++i)
        data[i] = base + static_cast<float>(i);
    ds3d::Shape shape{2, {points, channels}};
    ds3d::FrameGuard frame =
        channels == 4
            ? ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
                  data, n * sizeof(float), shape, mem, dev_id, [data](void *) { delete[] data; })
            : ds3d::impl::WrapFrame<float, ds3d::FrameType::kPointXYZ>(
                  data, n * sizeof(float), shape, mem, dev_id, [data](void *) { delete[] data; });
    CHECK(ds3d::isGood(map.setGuardData(key, frame)), "set point frame");
    return data;
}

const float *points_of(const ds3d::abiRefDataMap *ref, const char *key, size_t *count)
{
    *count = 0;
    if (!ref)
        return nullptr;
    ds3d::GuardDataMap map(*ref);
    ds3d::FrameGuard frame;
    if (!ds3d::isGood(map.getGuardData(key, frame)) || !frame)
        return nullptr;
    *count = frame->bytes() / sizeof(float);
    return static_cast<const float *>(frame->base());
}

// Every XYZ value is (base + i) * scale; the 4th lidar channel is unchanged.
bool scaled(const ds3d::abiRefDataMap *ref, const char *key, int channels, float base, float scale)
{
    size_t n = 0;
    const float *v = points_of(ref, key, &n);
    if (!v || n == 0)
        return false;
    for (size_t i = 0; i < n; ++i) {
        float orig = base + static_cast<float>(i);
        float want = (channels == 4 && i % 4 == 3) ? orig : orig * scale;
        if (std::fabs(v[i] - want) > 1e-4f)
            return false;
    }
    return true;
}

struct Body {
    uint32_t magic = 0;
    const void *datamap = nullptr;
};

Body body_of(GstBuffer *buf)
{
    Body b;
    NvDs3DBuffer raw{};
    if (buf && gst_buffer_get_size(buf) >= sizeof raw) {
        gst_buffer_extract(buf, 0, &raw, sizeof raw);
        b.magic = raw.magicID;
        b.datamap = raw.datamap;
    }
    return b;
}

// A buffer whose only link to the datamap is the NvDs3DBuffer body: no meta.
GstBuffer *raw_body_buffer(const ds3d::abiRefDataMap *map)
{
    NvDs3DBuffer body{};
    body.magicID = NVDS3D_BUF_MAGIC_ID;
    body.datamap = const_cast<ds3d::abiRefDataMap *>(map);
    GstBuffer *raw = gst_buffer_new_allocate(nullptr, sizeof body, nullptr);
    gst_buffer_fill(raw, 0, &body, sizeof body);
    return raw;
}

GQueue g_out = G_QUEUE_INIT;

GstFlowReturn recv_chain(GstPad *, GstObject *, GstBuffer *buf)
{
    g_queue_push_tail(&g_out, buf);
    return GST_FLOW_OK;
}

gboolean recv_event(GstPad *, GstObject *, GstEvent *event)
{
    gst_event_unref(event);
    return TRUE;
}

void preamble(GstPad *push)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("ds3d-scale"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_new_empty_simple("ds3d/datamap")));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
}

// Runs element factory with config-content yml; pushes ins[i] into the i-th
// sink (static "sink" for the filter, requested sink_%u for the mixer).
struct Run {
    std::vector<GstFlowReturn> rets;
    GstBuffer *out = nullptr;
};

Run run(const char *factory, const char *yml, std::vector<GstBuffer *> ins)
{
    Run r;
    GstElement *e = gst_element_factory_make(factory, nullptr);
    CHECK(e != nullptr, factory);
    if (!e) {
        for (GstBuffer *b : ins)
            gst_buffer_unref(b);
        return r;
    }
    g_object_set(e, "config-content", yml, nullptr);
    bool mixer = std::strcmp(factory, "nvds3dmixer") == 0;
    std::vector<GstPad *> sinks, pushes;
    for (size_t i = 0; i < ins.size(); ++i) {
        GstPad *sink = nullptr;
        if (mixer) {
            std::string name = "sink_" + std::to_string(i);
            GstPadTemplate *templ =
                gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), "sink_%u");
            sink = gst_element_request_pad(e, templ, name.c_str(), nullptr);
        }
        else {
            sink = gst_element_get_static_pad(e, "sink");
        }
        GstPad *push = gst_pad_new("src", GST_PAD_SRC);
        gst_pad_set_active(push, TRUE);
        gst_pad_link(push, sink);
        sinks.push_back(sink);
        pushes.push_back(push);
    }
    GstPad *src = gst_element_get_static_pad(e, "src");
    GstPad *recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(recv, TRUE);
    gst_pad_link(src, recv);
    gst_element_set_state(e, GST_STATE_PLAYING);
    for (GstPad *p : pushes)
        preamble(p);
    for (size_t i = 0; i < ins.size(); ++i)
        r.rets.push_back(gst_pad_push(pushes[i], ins[i]));
    r.out = static_cast<GstBuffer *>(g_queue_pop_head(&g_out));
    gst_element_set_state(e, GST_STATE_NULL);
    for (GstPad *p : pushes) {
        gst_pad_set_active(p, FALSE);
        gst_object_unref(p);
    }
    for (GstPad *s : sinks) {
        if (mixer)
            gst_element_release_request_pad(e, s);
        gst_object_unref(s);
    }
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(recv);
    gst_object_unref(src);
    gst_object_unref(e);
    while (GstBuffer *b = static_cast<GstBuffer *>(g_queue_pop_head(&g_out)))
        gst_buffer_unref(b);
    return r;
}

bool all_ok(const Run &r)
{
    for (GstFlowReturn f : r.rets)
        if (f != GST_FLOW_OK)
            return false;
    return !r.rets.empty();
}

const ds3d::abiRefDataMap *find_map(GstBuffer *buf)
{
    const ds3d::abiRefDataMap *ref = nullptr;
    if (!buf || !ds3d::isGood(NvDs3D_Find1stDataMap(buf, ref)))
        return nullptr;
    return ref;
}

// A buffer made by NvDs3D_CreateGstBuf: the body header stays intact and
// the lidar frame's XYZ values are scaled.
void test_filter_scales_meta_buffer()
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    add_points(map, ds3d::kLidarXYZI, 8, 4, 1.f);
    GstBuffer *in = nullptr;
    CHECK(ds3d::isGood(NvDs3D_CreateGstBuf(in, map.abiRef(), false)), "create");
    Body before = body_of(in);
    Run r = run("nvds3dfilter", k_scale2, {in});
    CHECK(all_ok(r) && r.out, "filter scale accepts a DS3D buffer");
    Body after = body_of(r.out);
    CHECK(after.magic == NVDS3D_BUF_MAGIC_ID, "NvDs3DBuffer magic intact");
    CHECK(after.datamap == before.datamap, "NvDs3DBuffer datamap pointer intact");
    CHECK(scaled(map.abiRef(), ds3d::kLidarXYZI, 4, 1.f, 2.f), "lidar XYZ scaled, I unchanged");
    const ds3d::abiRefDataMap *out_map = find_map(r.out);
    CHECK(out_map && out_map->data() == map.abiRef()->data(), "output carries the same datamap");
    if (r.out)
        gst_buffer_unref(r.out);
}

// A buffer that carries only the raw NvDs3DBuffer body: the pointer must
// survive, and the PointXYZ frame it points at is scaled.
void test_filter_scales_raw_body()
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    add_points(map, ds3d::kPointXYZ, 5, 3, 0.5f);
    Run r = run("nvds3dfilter", k_scale2, {raw_body_buffer(map.abiRef())});
    CHECK(all_ok(r) && r.out, "filter scale accepts a raw-body DS3D buffer");
    Body after = body_of(r.out);
    CHECK(after.magic == NVDS3D_BUF_MAGIC_ID, "raw body magic intact");
    CHECK(after.datamap == map.abiRef(), "raw body datamap pointer intact");
    CHECK(find_map(r.out) == map.abiRef(), "raw body still yields its datamap");
    CHECK(scaled(map.abiRef(), ds3d::kPointXYZ, 3, 0.5f, 2.f), "PointXYZ scaled");
    if (r.out)
        gst_buffer_unref(r.out);
}

// Point frames under any key are scaled; pinned host frames on the host,
// and a datamap without points passes unchanged.
void test_filter_scale_keys_and_memory()
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    add_points(map, "DS3D::LidarXYZI_1", 3, 4, 10.f);
    add_points(map, "DS3D::Pinned", 2, 3, 7.f, ds3d::MemType::kCpuPinned);
    add_points(map, "DS3D::NoMem", 2, 3, 3.f, ds3d::MemType::kNone);
    CHECK(ds3d::isGood(map.setData("frame", uint32_t(9))), "set u32");
    GstBuffer *in = nullptr;
    NvDs3D_CreateGstBuf(in, map.abiRef(), false);
    g_device_scales.clear();
    Run r = run("nvds3dfilter", k_scale2, {in});
    CHECK(all_ok(r) && r.out, "filter scale");
    CHECK(scaled(map.abiRef(), "DS3D::LidarXYZI_1", 4, 10.f, 2.f), "suffixed lidar key scaled");
    CHECK(scaled(map.abiRef(), "DS3D::Pinned", 3, 7.f, 2.f), "pinned host frame scaled on host");
    CHECK(scaled(map.abiRef(), "DS3D::NoMem", 3, 3.f, 1.f), "frame without memory left alone");
    CHECK(g_device_scales.empty(), "host frames never go to the device scale");
    uint32_t v = 0;
    CHECK(ds3d::isGood(map.getData("frame", v)) && v == 9, "non-frame value unchanged");
    if (r.out)
        gst_buffer_unref(r.out);

    ds3d::GuardDataMap empty(NvDs3d_CreateDataHashMap(), true);
    NvDs3D_CreateGstBuf(in, empty.abiRef(), false);
    Body before = body_of(in);
    r = run("nvds3dfilter", k_scale2, {in});
    CHECK(all_ok(r) && r.out, "datamap without points passes");
    CHECK(body_of(r.out).magic == before.magic && body_of(r.out).datamap == before.datamap,
          "datamap without points: body intact");
    if (r.out)
        gst_buffer_unref(r.out);
}

// A kGpuCuda frame is scaled in place on the device it names, whatever the
// filter's mem_type, with its own stride. The host never writes through the
// device pointer, and a device scale that fails is a flow error.
void test_device_frames_scale_on_their_device()
{
    static const char *cpu_cfg = k_scale2;
    static const char *gpu_cfg = "name: f\n"
                                 "type: ds3d::datafilter\n"
                                 "config_body:\n"
                                 "  transform: scale\n"
                                 "  scale: 0.5\n"
                                 "  mem_type: gpu\n"
                                 "  gpu_id: 0\n";
    struct Case {
        const char *cfg;
        float scale;
    } cases[] = {{cpu_cfg, 2.f}, {gpu_cfg, 0.5f}};
    for (const Case &c : cases) {
        ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
        float *lidar = add_points(map, ds3d::kLidarXYZI, 3, 4, 1.f, ds3d::MemType::kGpuCuda, 1);
        g_device_scales.clear();
        Run r = run("nvds3dfilter", c.cfg, {raw_body_buffer(map.abiRef())});
        CHECK(g_device_scales.size() == 1, "one device scale per device frame");
        if (g_device_scales.size() == 1) {
            const DeviceScale &d = g_device_scales[0];
            CHECK(d.points == lidar, "device scale gets the frame's own pointer");
            CHECK(d.npoints == 3 && d.stride == 4, "device scale gets points and stride");
            CHECK(d.scale == c.scale, "device scale gets the configured factor");
            CHECK(d.dev_id == 1, "device scale runs on the frame's device");
        }
        CHECK(scaled(map.abiRef(), ds3d::kLidarXYZI, 4, 1.f, 1.f),
              "host never writes a device frame");
        CHECK(r.rets.size() == 1 && r.rets[0] == GST_FLOW_ERROR && !r.out,
              "failed device scale is a flow error");
        if (r.out)
            gst_buffer_unref(r.out);
    }

    // Host frames next to the device frame are still scaled on the host.
    ds3d::GuardDataMap mixed(NvDs3d_CreateDataHashMap(), true);
    add_points(mixed, ds3d::kPointXYZ, 2, 3, 5.f, ds3d::MemType::kGpuCuda, 0);
    add_points(mixed, "DS3D::Host", 2, 3, 5.f);
    g_device_scales.clear();
    Run r = run("nvds3dfilter", k_scale2, {raw_body_buffer(mixed.abiRef())});
    CHECK(g_device_scales.size() == 1 && g_device_scales[0].stride == 3,
          "PointXYZ device frame scaled with stride 3");
    CHECK(scaled(mixed.abiRef(), "DS3D::Host", 3, 5.f, 2.f), "host frame beside it scaled");
    CHECK(r.rets.size() == 1 && r.rets[0] == GST_FLOW_ERROR, "device failure still fails");
    if (r.out)
        gst_buffer_unref(r.out);

    // A device frame too small to hold one point is not sent to the device.
    ds3d::GuardDataMap tiny(NvDs3d_CreateDataHashMap(), true);
    auto *two = new float[2]{1.f, 2.f};
    ds3d::FrameGuard f2 = ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
        two, 2 * sizeof(float), ds3d::Shape{2, {0, 4}}, ds3d::MemType::kGpuCuda, 0,
        [two](void *) { delete[] two; });
    CHECK(ds3d::isGood(tiny.setGuardData(ds3d::kLidarXYZI, f2)), "set empty device frame");
    g_device_scales.clear();
    r = run("nvds3dfilter", k_scale2, {raw_body_buffer(tiny.abiRef())});
    CHECK(all_ok(r) && g_device_scales.empty(), "device frame without points passes untouched");
    if (r.out)
        gst_buffer_unref(r.out);

    // nvds3dmixer: a failed device scale fails the push, with and without
    // force_sync.
    static const char *async_mix = "name: m\n"
                                   "type: ds3d::datamixer\n"
                                   "config_body:\n"
                                   "  transform: scale\n"
                                   "  scale: 2.0\n";
    ds3d::GuardDataMap dev(NvDs3d_CreateDataHashMap(), true);
    add_points(dev, ds3d::kPointXYZ, 2, 3, 1.f, ds3d::MemType::kGpuCuda, 0);
    g_device_scales.clear();
    Run m = run("nvds3dmixer", async_mix, {raw_body_buffer(dev.abiRef())});
    CHECK(g_device_scales.size() == 1, "async mixer asks the device to scale");
    CHECK(m.rets.size() == 1 && m.rets[0] == GST_FLOW_ERROR && !m.out,
          "async mixer: failed device scale is a flow error");
    if (m.out)
        gst_buffer_unref(m.out);
    g_device_scales.clear();
    m = run("nvds3dmixer", k_sync_scale2,
            {raw_body_buffer(dev.abiRef()), raw_body_buffer(dev.abiRef())});
    CHECK(g_device_scales.size() == 1, "force_sync mixer scales the merged frame once");
    CHECK(m.rets.size() == 2 && m.rets[1] == GST_FLOW_ERROR && !m.out,
          "force_sync mixer: failed device scale is a flow error");
    if (m.out)
        gst_buffer_unref(m.out);
}

// nvds3dmixer without force_sync: each DS3D buffer is scaled in its datamap.
void test_mixer_async_scale_ds3d()
{
    static const char *yml = "name: m\n"
                             "type: ds3d::datamixer\n"
                             "config_body:\n"
                             "  transform: scale\n"
                             "  scale: 3.0\n";
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    add_points(map, ds3d::kPointXYZ, 4, 3, 1.f);
    Run r = run("nvds3dmixer", yml, {raw_body_buffer(map.abiRef())});
    CHECK(all_ok(r) && r.out, "async mixer push");
    CHECK(body_of(r.out).magic == NVDS3D_BUF_MAGIC_ID && body_of(r.out).datamap == map.abiRef(),
          "async mixer keeps the body");
    CHECK(scaled(map.abiRef(), ds3d::kPointXYZ, 3, 1.f, 3.f), "async mixer scales the frame");
    if (r.out)
        gst_buffer_unref(r.out);
}

// nvds3dmixer force_sync with DS3D inputs: one DS3D buffer whose datamap
// holds every input's keys (sink-index order), each point frame scaled once.
void test_mixer_force_sync_merges_datamaps()
{
    ds3d::GuardDataMap a(NvDs3d_CreateDataHashMap(), true);
    ds3d::GuardDataMap b(NvDs3d_CreateDataHashMap(), true);
    add_points(a, "DS3D::LidarXYZI_0", 4, 4, 1.f);
    add_points(b, "DS3D::LidarXYZI_1", 2, 4, 100.f);
    CHECK(ds3d::isGood(a.setData("shared", uint32_t(1))), "a shared");
    CHECK(ds3d::isGood(b.setData("shared", uint32_t(2))), "b shared");
    GstBuffer *ba = nullptr;
    NvDs3D_CreateGstBuf(ba, a.abiRef(), false);
    Run r = run("nvds3dmixer", k_sync_scale2, {ba, raw_body_buffer(b.abiRef())});
    CHECK(all_ok(r) && r.out, "force_sync mixes two DS3D buffers");
    CHECK(r.out && NvDs3D_IsDs3DBuf(r.out), "mix output is a DS3D buffer");
    CHECK(body_of(r.out).magic == NVDS3D_BUF_MAGIC_ID, "mix output body has the magic");
    const ds3d::abiRefDataMap *m = find_map(r.out);
    CHECK(m != nullptr, "mix output has a datamap");
    CHECK(m && body_of(r.out).datamap == m, "mix output body points at its datamap");
    CHECK(scaled(m, "DS3D::LidarXYZI_0", 4, 1.f, 2.f), "sink_0 lidar scaled once");
    CHECK(scaled(m, "DS3D::LidarXYZI_1", 4, 100.f, 2.f), "sink_1 lidar scaled once");
    uint32_t v = 0;
    if (m) {
        ds3d::GuardDataMap view(*m);
        CHECK(ds3d::isGood(view.getData("shared", v)) && v == 2, "later sink wins a shared key");
    }
    if (r.out)
        gst_buffer_unref(r.out);
}

// force_sync cannot mix a DS3D buffer with a packed XYZ buffer.
void test_mixer_force_sync_rejects_mixed_inputs()
{
    ds3d::GuardDataMap a(NvDs3d_CreateDataHashMap(), true);
    add_points(a, ds3d::kPointXYZ, 2, 3, 1.f);
    GstBuffer *ba = nullptr;
    NvDs3D_CreateGstBuf(ba, a.abiRef(), false);
    static const float xyz[3] = {1.f, 2.f, 3.f};
    GstBuffer *plain = gst_buffer_new_allocate(nullptr, sizeof xyz, nullptr);
    gst_buffer_fill(plain, 0, xyz, sizeof xyz);
    Run r = run("nvds3dmixer", k_sync_scale2, {ba, plain});
    CHECK(r.rets.size() == 2 && r.rets[1] == GST_FLOW_ERROR, "mixed inputs are a flow error");
    CHECK(r.out == nullptr, "mixed inputs produce no output");
    CHECK(scaled(a.abiRef(), ds3d::kPointXYZ, 3, 1.f, 1.f), "rejected input left unscaled");
    if (r.out)
        gst_buffer_unref(r.out);
}

// A datamap of another implementation: it forwards to a hash map but is not
// one, so its keys cannot be listed (abi_obj.h has no iteration).
class ForeignMap : public ds3d::abiDataMap {
  public:
    ForeignMap() : inner_(NvDs3d_CreateDataHashMap())
    {
    }
    ~ForeignMap() override
    {
        inner_->destroy();
    }
    ds3d::ErrCode setBuf_i(const char *k, ds3d::TIdType t, ds3d::abiRefAny *d) override
    {
        return inner_->data()->setBuf_i(k, t, d);
    }
    ds3d::ErrCode getBuf_i(const char *k, ds3d::TIdType t, const ds3d::abiRefAny *&d) const override
    {
        return inner_->data()->getBuf_i(k, t, d);
    }
    ds3d::ErrCode removeBuf_i(const char *k) override
    {
        return inner_->data()->removeBuf_i(k);
    }
    bool has_i(const char *k) const override
    {
        return inner_->data()->has_i(k);
    }
    ds3d::ErrCode clear_i() override
    {
        return inner_->data()->clear_i();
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

// A foreign datamap: the DS3D point-cloud keys are found and scaled; such a
// map cannot be merged by force_sync.
void test_foreign_datamap()
{
    ds3d::GuardDataMap map(ds3d::NewAbiRef<ds3d::abiDataMap>(new ForeignMap()), true);
    add_points(map, ds3d::kPointXYZ, 3, 3, 1.f);
    add_points(map, ds3d::kLidarXYZI, 2, 4, 5.f);
    add_points(map, "DS3D::Other", 2, 3, 9.f);
    Run r = run("nvds3dfilter", k_scale2, {raw_body_buffer(map.abiRef())});
    CHECK(all_ok(r) && r.out, "filter scale on a foreign datamap");
    CHECK(scaled(map.abiRef(), ds3d::kPointXYZ, 3, 1.f, 2.f), "foreign PointXYZ scaled");
    CHECK(scaled(map.abiRef(), ds3d::kLidarXYZI, 4, 5.f, 2.f), "foreign LidarXYZI scaled");
    if (r.out)
        gst_buffer_unref(r.out);

    // A device frame in a foreign datamap goes to its device as well; the
    // failed device scale fails the buffer.
    ds3d::GuardDataMap dev(ds3d::NewAbiRef<ds3d::abiDataMap>(new ForeignMap()), true);
    add_points(dev, ds3d::kPointXYZ, 2, 3, 1.f, ds3d::MemType::kGpuCuda, 0);
    g_device_scales.clear();
    r = run("nvds3dfilter", k_scale2, {raw_body_buffer(dev.abiRef())});
    CHECK(g_device_scales.size() == 1, "foreign device frame sent to the device");
    CHECK(r.rets.size() == 1 && r.rets[0] == GST_FLOW_ERROR && !r.out,
          "foreign map: failed device scale is a flow error");
    if (r.out)
        gst_buffer_unref(r.out);

    ds3d::GuardDataMap other(NvDs3d_CreateDataHashMap(), true);
    Run m = run("nvds3dmixer", k_sync_scale2,
                {raw_body_buffer(other.abiRef()), raw_body_buffer(map.abiRef())});
    CHECK(m.rets.size() == 2 && m.rets[1] == GST_FLOW_ERROR && !m.out,
          "force_sync cannot merge a foreign datamap");
    if (m.out)
        gst_buffer_unref(m.out);
}

// Frames that are not fp32 point clouds keep their values.
void test_other_frames_untouched()
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    auto *half = new uint16_t[6]{1, 2, 3, 4, 5, 6};
    ds3d::FrameGuard f16 = ds3d::impl::WrapFrame<uint16_t, ds3d::FrameType::kPointXYZ>(
        half, 6 * sizeof(uint16_t), ds3d::Shape{2, {2, 3}}, ds3d::MemType::kCpu, 0,
        [half](void *) { delete[] half; });
    CHECK(ds3d::isGood(map.setGuardData("DS3D::Fp16", f16)), "set fp16 frame");
    auto *custom = new float[3]{1.f, 2.f, 3.f};
    ds3d::FrameGuard fc = ds3d::impl::WrapFrame<float, ds3d::FrameType::kCustom>(
        custom, 3 * sizeof(float), ds3d::Shape{1, {3}}, ds3d::MemType::kCpu, 0,
        [custom](void *) { delete[] custom; });
    CHECK(ds3d::isGood(map.setGuardData("DS3D::Custom", fc)), "set custom frame");
    Run r = run("nvds3dfilter", k_scale2, {raw_body_buffer(map.abiRef())});
    CHECK(all_ok(r), "filter accepts other frames");
    CHECK(half[0] == 1 && half[5] == 6, "fp16 frame unchanged");
    CHECK(custom[0] == 1.f && custom[2] == 3.f, "custom frame unchanged");
    if (r.out)
        gst_buffer_unref(r.out);
}

// A 'DS3D' body without a datamap, and a packed XYZ buffer that cannot be
// written, are flow errors rather than silent passes.
void test_filter_errors()
{
    Run r = run("nvds3dfilter", k_scale2, {raw_body_buffer(nullptr)});
    CHECK(r.rets.size() == 1 && r.rets[0] == GST_FLOW_ERROR && !r.out,
          "DS3D body without datamap is an error");
    if (r.out)
        gst_buffer_unref(r.out);

    // Mapping fails (fault injected): no data to scale.
    static const float xyz[3] = {1.f, 2.f, 3.f};
    GstBuffer *plain = gst_buffer_new_allocate(nullptr, sizeof xyz, nullptr);
    gst_buffer_fill(plain, 0, xyz, sizeof xyz);
    g_fail_map = true;
    r = run("nvds3dfilter", k_scale2, {plain});
    g_fail_map = false;
    CHECK(r.rets.size() == 1 && r.rets[0] == GST_FLOW_ERROR && !r.out,
          "unmappable XYZ buffer is an error");
    if (r.out)
        gst_buffer_unref(r.out);
}

// force_sync: no output buffer can be allocated (fault injected).
void test_merge_alloc_failure()
{
    ds3d::GuardDataMap a(NvDs3d_CreateDataHashMap(), true);
    add_points(a, ds3d::kPointXYZ, 2, 3, 1.f);
    GstBuffer *in0 = raw_body_buffer(a.abiRef());
    GstBuffer *in1 = raw_body_buffer(a.abiRef());
    g_fail_alloc = true;  // the inputs above already exist
    Run m = run("nvds3dmixer", k_sync_scale2, {in0, in1});
    g_fail_alloc = false;
    CHECK(m.rets.size() == 2 && m.rets[1] == GST_FLOW_ERROR && !m.out,
          "no merged buffer is a flow error");
    CHECK(scaled(a.abiRef(), ds3d::kPointXYZ, 3, 1.f, 1.f), "nothing scaled");
    if (m.out)
        gst_buffer_unref(m.out);
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvds3d_register(nullptr), "register nvds3d");
    test_filter_scales_meta_buffer();
    test_filter_scales_raw_body();
    test_filter_scale_keys_and_memory();
    test_device_frames_scale_on_their_device();
    test_mixer_async_scale_ds3d();
    test_mixer_force_sync_merges_datamaps();
    test_mixer_force_sync_rejects_mixed_inputs();
    test_foreign_datamap();
    test_other_frames_untouched();
    test_filter_errors();
    test_merge_alloc_failure();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("ds3d scale: all checks passed\n");
    return 0;
}
