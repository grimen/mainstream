#include "nvds_rest_metrics.h"

#include <atomic>
#include <cassert>
#include <thread>

static void snapshots_survive_update_and_cleanup()
{
    NvDsMetricsFrameLatency frame[] = {{1, 11, 1.0, 11.0}};
    NvDsMetricsCompLatency component[] = {{"decoder", 1.0, 2.0, 1, 11, 0, 0, 3.0}};
    NvDsMetricsFpsData fps[] = {{1, 11.0, "camera-11"}};
    nvds_update_shared_frame_latency_data(frame, 1);
    nvds_update_shared_comp_latency_data(component, 1);
    nvds_update_shared_fps_data(fps, 1);

    guint a = 0, b = 0, c = 0;
    auto *old_frame = nvds_get_shared_frame_latency_data(&a);
    auto *old_component = nvds_get_shared_comp_latency_data(&b);
    auto *old_fps = nvds_get_shared_fps_data(&c);
    assert(old_frame && a == 1 && old_frame != g_shared_frame_latency_data.frame_latency_data);
    assert(old_component && b == 1 &&
           old_component != g_shared_comp_latency_data.comp_latency_data);
    assert(old_fps && c == 1 && old_fps != g_shared_frame_latency_data.fps_data);

    frame[0].frame_num = component[0].frame_num = 22;
    fps[0].fps_val = 22.0;
    nvds_update_shared_frame_latency_data(frame, 1);
    nvds_update_shared_comp_latency_data(component, 1);
    nvds_update_shared_fps_data(fps, 1);
    nvds_cleanup_shared_frame_latency_data();
    nvds_cleanup_shared_comp_latency_data();

    assert(old_frame[0].frame_num == 11);
    assert(old_component[0].frame_num == 11);
    assert(old_fps[0].fps_val == 11.0);
    g_free(old_frame);
    g_free(old_component);
    g_free(old_fps);

    a = b = c = 99;
    assert(nvds_get_shared_frame_latency_data(&a) == nullptr && a == 0);
    assert(nvds_get_shared_comp_latency_data(&b) == nullptr && b == 0);
    assert(nvds_get_shared_fps_data(&c) == nullptr && c == 0);
}

static void concurrent_update_read_cleanup()
{
    constexpr unsigned iterations = 20000;
    std::atomic<bool> failed{false};
    std::thread writer([&] {
        for (unsigned i = 1; i <= iterations; ++i) {
            NvDsMetricsFrameLatency frame[] = {{i, i, double(i), double(i)}};
            NvDsMetricsCompLatency component[] = {
                {"decoder", double(i), double(i), i, i, 0, 0, double(i)}};
            NvDsMetricsFpsData fps[] = {{i, double(i), "camera"}};
            nvds_update_shared_frame_latency_data(frame, 1);
            nvds_update_shared_comp_latency_data(component, 1);
            nvds_update_shared_fps_data(fps, 1);
            if (i % 17 == 0) {
                nvds_cleanup_shared_frame_latency_data();
                nvds_cleanup_shared_comp_latency_data();
            }
        }
    });
    auto reader = [&] {
        for (unsigned i = 0; i < iterations; ++i) {
            guint count = 0;
            auto *frame = nvds_get_shared_frame_latency_data(&count);
            if (frame && (count != 1 || frame[0].frame_num != frame[0].source_id))
                failed = true;
            g_free(frame);
            auto *component = nvds_get_shared_comp_latency_data(&count);
            if (component && (count != 1 || component[0].frame_num != component[0].source_id))
                failed = true;
            g_free(component);
            auto *fps = nvds_get_shared_fps_data(&count);
            if (fps && (count != 1 || fps[0].fps_val != double(fps[0].source_id)))
                failed = true;
            g_free(fps);
        }
    };
    std::thread first(reader), second(reader);
    writer.join();
    first.join();
    second.join();
    assert(!failed);
    nvds_cleanup_shared_frame_latency_data();
    nvds_cleanup_shared_comp_latency_data();
}

int main()
{
    snapshots_survive_update_and_cleanup();
    concurrent_update_read_cleanup();
}
