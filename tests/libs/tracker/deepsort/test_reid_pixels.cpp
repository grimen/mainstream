// SPDX-License-Identifier: Apache-2.0
#include "reid_crop.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                              \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)
int main()
{
    float r = 0, g = 0, b = 0;
    std::vector<uint8_t> bytes{10, 20, 30, 255, 40, 50, 60, 255};
    NvBufSurfaceParams p{};
    p.width = 2;
    p.height = 1;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.dataPtr = bytes.data();
    p.dataSize = bytes.size();
    CHECK(reid_sample_rgb(&p, 1, 0, &r, &g, &b));
    CHECK(r == 40 && g == 50 && b == 60);
    p.dataSize = 4;
    CHECK(!reid_sample_rgb(&p, 1, 0, &r, &g, &b));
    CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b));  // whole layout is truncated
    p.dataSize = 8;
    p.pitch = 4;
    CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b));
    p.pitch = 0;
    p.mappedAddr.addr[0] = bytes.data() + 2;
    p.planeParams.offset[0] = 2;
    CHECK(!reid_sample_rgb(&p, 1, 0, &r, &g, &b));
    p.planeParams.psize[0] = 8;  // contradictory plane extent cannot enlarge allocation
    CHECK(!reid_sample_rgb(&p, 1, 0, &r, &g, &b));
    p.mappedAddr.addr[0] = nullptr;
    p.planeParams = {};
    p.dataSize = 0;
    CHECK(!reid_sample_rgb(&p, 0, 0, &r, &g, &b));
    bytes = {10, 20, 30, 40, 50, 60};
    p.dataPtr = bytes.data();
    p.dataSize = 6;
    p.width = 1;
    p.height = 2;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    CHECK(reid_sample_rgb(&p, 0, 1, &r, &g, &b));
    CHECK(r == 40 && g == 50 && b == 60);
    p.colorFormat = NVBUF_COLOR_FORMAT_BGR;
    CHECK(reid_sample_rgb(&p, 0, 1, &r, &g, &b));
    CHECK(r == 60 && g == 50 && b == 40);
    bytes = {9, 9, 10, 20, 30, 255, 9, 9, 40, 50, 60, 255};
    p.dataPtr = bytes.data();
    p.dataSize = 12;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.pitch = 6;
    p.planeParams.offset[0] = 2;
    CHECK(reid_sample_rgb(&p, 0, 1, &r, &g, &b));
    CHECK(r == 40 && g == 50 && b == 60);
    p.planeParams.psize[0] = 9;
    CHECK(!reid_sample_rgb(&p, 0, 1, &r, &g, &b));
    p.planeParams = {};
    p.width = 2;
    p.height = 2;
    p.pitch = 0;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    bytes = {20, 30, 40, 50, 128, 128};
    p.dataPtr = bytes.data();
    p.dataSize = 6;
    CHECK(reid_sample_rgb(&p, 1, 1, &r, &g, &b));
    CHECK(r == 50 && g == 50 && b == 50);
    p.dataSize = 5;
    CHECK(!reid_sample_rgb(&p, 1, 1, &r, &g, &b));
    p.dataSize = 0;
    p.dataPtr = nullptr;
    uint8_t y[] = {20, 30, 40, 50}, uv[] = {128, 128};
    p.mappedAddr.addr[0] = y;
    p.mappedAddr.addr[1] = uv;
    p.planeParams.num_planes = 2;
    p.planeParams.psize[0] = 4;
    p.planeParams.psize[1] = 2;
    CHECK(reid_sample_rgb(&p, 1, 1, &r, &g, &b));
    CHECK(r == 50 && g == 50 && b == 50);
    p.planeParams.psize[1] = 1;
    CHECK(!reid_sample_rgb(&p, 1, 1, &r, &g, &b));
    p.mappedAddr.addr[1] = nullptr;
    CHECK(!reid_sample_rgb(&p, 1, 1, &r, &g, &b));
    p = {};
    p.width = 2;
    p.height = 2;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.dataPtr = bytes.data();
    p.dataSize = bytes.size();
    NvBufSurfaceParams *slot = &p;
    NvMOTFrame frame{};
    frame.numBuffers = 1;
    frame.bufferList = &slot;
    float chw[3]{};
    CHECK(!reid_chw_extract(&frame, {0, 0, 2, 2}, 3, 1, 1, 1.f, nullptr, chw));
}
