// SPDX-License-Identifier: Apache-2.0
#include "reid_crop.h"
#include <cstdio>
#include <cstdlib>
#include <limits>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                              \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)
int main()
{
    NvBufSurfaceParams surface{};
    surface.width = 8;
    surface.height = 6;
    int x0 = -1, y0 = -1, x1 = -1, y1 = -1;
    const float huge = std::numeric_limits<float>::max();
    CHECK(!reid_clip(&surface, {huge, 0, huge, 2}, &x0, &y0, &x1, &y1));
    CHECK(!reid_clip(&surface, {0, huge, 2, huge}, &x0, &y0, &x1, &y1));
    CHECK(reid_clip(&surface, {-huge / 2, -huge / 2, huge, huge}, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0 && y0 == 0 && x1 == 8 && y1 == 6);
    CHECK(reid_clip(&surface, {-0.5f, 1.5f, 3.f, 2.f}, &x0, &y0, &x1, &y1));
    CHECK(x0 == 0 && y0 == 1 && x1 == 3 && y1 == 4);
    CHECK(!reid_clip(&surface, {8, 0, 2, 2}, &x0, &y0, &x1, &y1));
    CHECK(!reid_clip(&surface, {0, 0, 0, 2}, &x0, &y0, &x1, &y1));
    for (float invalid :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
        CHECK(!reid_clip(&surface, {invalid, 0, 2, 2}, &x0, &y0, &x1, &y1));
    surface.width = std::numeric_limits<uint32_t>::max();
    CHECK(!reid_clip(&surface, {0, 0, 2, 2}, &x0, &y0, &x1, &y1));
}
