// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// nvds3dfilter "scale" on DS3D frames that live in GPU memory, on a real HIP
// device. Contract: includes/ds3d/common/abi_frame.h (memType(), devId(),
// base()), includes/ds3d/common/idatatype.h (MemType::kGpuCuda is device
// memory, kCpuPinned is host memory), common/func_utils.h (kPointXYZ is 3
// values per point, kLidarXYZI is 4). A device frame is scaled in place on
// its own device and keeps its pointer; the intensity channel is unchanged.
#include <gst/gst.h>

#include <hip/hip_runtime_api.h>

#include <cmath>
#include <cstdio>
#include <vector>

#include <ds3d/common/common.h>
#include <ds3d/common/func_utils.h>
#include <ds3d/common/hpp/datamap.hpp>
#include <ds3d/common/hpp/frame.hpp>
#include <ds3d/common/impl/impl_frames.h>
#include <ds3d/gst/nvds3d_meta.h>

#include "ds3d_hip.h"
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

const char *k_cpu_scale2 = "name: f\n"
                           "type: ds3d::datafilter\n"
                           "config_body:\n"
                           "  transform: scale\n"
                           "  scale: 2.0\n";
const char *k_gpu_scale3 = "name: f\n"
                           "type: ds3d::datafilter\n"
                           "config_body:\n"
                           "  transform: scale\n"
                           "  scale: 3.0\n"
                           "  mem_type: gpu\n"
                           "  gpu_id: 0\n";

std::vector<float> pattern(size_t n, float base)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; ++i)
        v[i] = base + static_cast<float>(i % 1000);
    return v;
}

// Every XYZ value is orig * scale; a 4th (intensity) channel is unchanged.
bool matches(const std::vector<float> &got, const std::vector<float> &orig, int channels,
             float scale)
{
    if (got.size() != orig.size())
        return false;
    for (size_t i = 0; i < got.size(); ++i) {
        float want = (channels == 4 && i % 4 == 3) ? orig[i] : orig[i] * scale;
        if (std::fabs(got[i] - want) > 1e-3f)
            return false;
    }
    return true;
}

// A device frame under key with the given device id; hipFree on release.
float *add_device_points(ds3d::GuardDataMap &map, const char *key, const std::vector<float> &host,
                         int channels, int64_t dev_id)
{
    float *dev = nullptr;
    size_t bytes = host.size() * sizeof(float);
    CHECK(hipMalloc(reinterpret_cast<void **>(&dev), bytes) == hipSuccess, "hipMalloc frame");
    CHECK(hipMemcpy(dev, host.data(), bytes, hipMemcpyHostToDevice) == hipSuccess, "upload");
    int points = static_cast<int>(host.size()) / channels;
    ds3d::Shape shape{2, {points, channels}};
    auto release = [dev](void *) { (void)hipFree(dev); };
    ds3d::FrameGuard frame = channels == 4
                                 ? ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
                                       dev, bytes, shape, ds3d::MemType::kGpuCuda, dev_id, release)
                                 : ds3d::impl::WrapFrame<float, ds3d::FrameType::kPointXYZ>(
                                       dev, bytes, shape, ds3d::MemType::kGpuCuda, dev_id, release);
    CHECK(ds3d::isGood(map.setGuardData(key, frame)), "set device frame");
    return dev;
}

std::vector<float> download(const float *dev, size_t n)
{
    std::vector<float> out(n);
    CHECK(hipMemcpy(out.data(), dev, n * sizeof(float), hipMemcpyDeviceToHost) == hipSuccess,
          "download");
    return out;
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

// Pushes one DS3D buffer for map through nvds3dfilter configured by yml.
GstFlowReturn run_filter(const char *yml, const ds3d::GuardDataMap &map)
{
    GstElement *e = gst_element_factory_make("nvds3dfilter", nullptr);
    CHECK(e != nullptr, "nvds3dfilter");
    if (!e)
        return GST_FLOW_ERROR;
    g_object_set(e, "config-content", yml, nullptr);
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstPad *src = gst_element_get_static_pad(e, "src");
    GstPad *push = gst_pad_new("src", GST_PAD_SRC);
    GstPad *recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    gst_pad_link(push, sink);
    gst_pad_link(src, recv);
    gst_element_set_state(e, GST_STATE_PLAYING);
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("ds3d-scale-gpu"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_new_empty_simple("ds3d/datamap")));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
    GstBuffer *in = nullptr;
    CHECK(ds3d::isGood(NvDs3D_CreateGstBuf(in, map.abiRef(), false)), "DS3D buffer");
    GstFlowReturn ret = in ? gst_pad_push(push, in) : GST_FLOW_ERROR;
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
    while (GstBuffer *b = static_cast<GstBuffer *>(g_queue_pop_head(&g_out)))
        gst_buffer_unref(b);
    return ret;
}

// Lidar and PointXYZ frames in device memory are scaled on the device for
// either mem_type; the frame keeps its device pointer.
void test_device_frames_scaled_in_place()
{
    struct Case {
        const char *yml;
        float scale;
    } cases[] = {{k_cpu_scale2, 2.f}, {k_gpu_scale3, 3.f}};
    for (const Case &c : cases) {
        ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
        std::vector<float> lidar = pattern(4u * 70000u, 1.f);
        std::vector<float> xyz = pattern(3u * 513u, -5.f);
        float *dev_lidar = add_device_points(map, ds3d::kLidarXYZI, lidar, 4, 0);
        float *dev_xyz = add_device_points(map, ds3d::kPointXYZ, xyz, 3, 0);
        guint64 hits = gst_nvds3d_hip_hits();
        CHECK(run_filter(c.yml, map) == GST_FLOW_OK, "device frames scale without error");
        CHECK(gst_nvds3d_hip_hits() >= hits + 2, "both device frames ran the HIP kernel");
        CHECK(matches(download(dev_lidar, lidar.size()), lidar, 4, c.scale),
              "device lidar XYZ scaled, intensity unchanged");
        CHECK(matches(download(dev_xyz, xyz.size()), xyz, 3, c.scale), "device PointXYZ scaled");
        ds3d::FrameGuard frame;
        CHECK(ds3d::isGood(map.getGuardData(ds3d::kLidarXYZI, frame)) && frame &&
                  frame->base() == dev_lidar && frame->memType() == ds3d::MemType::kGpuCuda,
              "device frame keeps its pointer and memory type");
    }
}

// A pinned host frame (hipHostMalloc) is host memory: scaled on the host.
void test_pinned_frame_scaled_on_host()
{
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    std::vector<float> orig = pattern(4u * 9u, 2.f);
    float *pinned = nullptr;
    CHECK(hipHostMalloc(reinterpret_cast<void **>(&pinned), orig.size() * sizeof(float), 0) ==
              hipSuccess,
          "hipHostMalloc");
    if (!pinned)
        return;
    std::copy(orig.begin(), orig.end(), pinned);
    ds3d::FrameGuard frame = ds3d::impl::WrapFrame<float, ds3d::FrameType::kLidarXYZI>(
        pinned, orig.size() * sizeof(float), ds3d::Shape{2, {9, 4}}, ds3d::MemType::kCpuPinned, 0,
        [pinned](void *) { (void)hipHostFree(pinned); });
    CHECK(ds3d::isGood(map.setGuardData(ds3d::kLidarXYZI, frame)), "set pinned frame");
    CHECK(run_filter(k_gpu_scale3, map) == GST_FLOW_OK, "pinned frame scales");
    CHECK(matches(std::vector<float>(pinned, pinned + orig.size()), orig, 4, 3.f),
          "pinned lidar XYZ scaled on the host");
}

// A device frame that names a device this host does not have is a flow
// error, and its data is left as it was.
void test_missing_device_is_an_error()
{
    int count = 0;
    CHECK(hipGetDeviceCount(&count) == hipSuccess, "device count");
    ds3d::GuardDataMap map(NvDs3d_CreateDataHashMap(), true);
    std::vector<float> xyz = pattern(3u * 4u, 1.f);
    float *dev = add_device_points(map, ds3d::kPointXYZ, xyz, 3, count);
    CHECK(run_filter(k_cpu_scale2, map) == GST_FLOW_ERROR, "unknown device is a flow error");
    CHECK(matches(download(dev, xyz.size()), xyz, 3, 1.f), "unknown device: data unchanged");
}

}  // namespace

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nvds3d_hip_available()) {
        std::printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvds3d_register(nullptr), "register nvds3d");
    test_device_frames_scaled_in_place();
    test_pinned_frame_scaled_on_host();
    test_missing_device_is_an_error();
    if (g_fail) {
        std::fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    std::printf("ds3d scale gpu: all checks passed\n");
    return 0;
}
