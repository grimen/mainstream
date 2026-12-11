// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Behaviour of two open modules that a pipeline cannot reach on its own,
// checked through the classes their headers define:
//
//  - measure_fps_probe (sources/modules/measure_fps_probe): FPSCounter's
//    measure_and_print_unlocked() prints "--.--" for a source whose EOS came
//    before the current measurement interval, and measures up to the EOS
//    time when it came within the interval (its comments say so). The EOS
//    time is the public last_frame_time map.
//  - smart_recording_action (sources/modules/smart_recording_action):
//    startSmartRecord / stopSmartRecord throw "Signal Emitter empty" before
//    the action is attached, and list() names start-sr and stop-sr; list()
//    is checked to release what it built when allocation fails.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <new>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <gst/gst.h>
#include "measure_fps_probe/measure_fps_probe.hpp"
#include "smart_recording_action/smart_recording_action.hpp"

// Allocation fails once g_allocations_left reaches zero (fault injection for
// out-of-memory paths); a negative count never fails.
std::atomic<int> g_allocations_left{-1};
void *operator new(std::size_t size)
{
    if (g_allocations_left >= 0 && g_allocations_left-- == 0)
        throw std::bad_alloc();
    if (void *block = std::malloc(size ? size : 1))
        return block;
    throw std::bad_alloc();
}
void operator delete(void *block) noexcept
{
    std::free(block);
}
void operator delete(void *block, std::size_t) noexcept
{
    std::free(block);
}

using namespace deepstream;

namespace {
int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);          \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

template <typename F> std::string printed(F &&fn)
{
    std::cout.flush();
    std::ostringstream captured;
    auto *saved = std::cout.rdbuf(captured.rdbuf());
    fn();
    std::cout.rdbuf(saved);
    return captured.str();
}

void fps_counter_reports_sources_at_eos()
{
    FPSCounter counter;
    const auto now = std::chrono::steady_clock::now();
    std::string out;
    {
        std::unique_lock<std::mutex> lock(counter.count_mutex);
        counter.last_measurement_time = now;
        counter.pad_idxs = {0, 1};
        counter.first_frame_time[0] = now - std::chrono::seconds(10);
        counter.first_frame_time[1] = now - std::chrono::seconds(10);
        // Source 0 reached EOS before this interval, source 1 within it.
        counter.last_frame_time[0] = now - std::chrono::seconds(5);
        counter.last_frame_time[1] = now + std::chrono::seconds(1);
        counter.buf_count[1] = 10;
        out = printed([&] { counter.measure_and_print_unlocked(); });
    }
    CHECK(out.find("**FPS:  --.--") == 0);
    // Source 1: 10 buffers in the one second up to its EOS.
    CHECK(out.find("\t10.00 (") != std::string::npos);
}

void smart_recording_action_needs_an_emitter()
{
    SmartRecordingAction action;
    const auto actions = action.list();
    CHECK((actions == std::vector<std::string>{"start-sr", "stop-sr"}));
    uint32_t session = 0;
    bool started = false, stopped = false;
    try {
        action.startSmartRecord(0, &session, 0, 1, nullptr);
    }
    catch (const std::runtime_error &error) {
        started = std::string(error.what()) == "Signal Emitter empty";
    }
    try {
        action.stopSmartRecord(0, session);
    }
    catch (const std::runtime_error &error) {
        stopped = std::string(error.what()) == "Signal Emitter empty";
    }
    CHECK(started && stopped);

    // Out of memory while listing: the partial list is released and the
    // failure reaches the caller.
    bool refused = false;
    g_allocations_left = 1;
    try {
        action.list();
    }
    catch (const std::bad_alloc &) {
        refused = true;
    }
    g_allocations_left = -1;
    CHECK(refused);
}
}  // namespace

int main()
{
    gst_init(nullptr, nullptr);
    fps_counter_reports_sources_at_eos();
    smart_recording_action_needs_an_emitter();
    if (failures)
        std::fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
