// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// The Savant auxiliary-stream generator hands each GstBuffer one frame for the
// caller to draw. nvbufsurface.h starts a created surface with numFilled 0
// ("Initialized to zero when an instance of the structure is created"), and
// DeepStream's own sources set numFilled once a frame is filled because
// "This metadata is required by other downstream DeepStream plugins"
// (src/gst-plugins/gst-nvvideotestsrc/gstnvvideotestsrc.cpp). The generated
// surface must therefore report its frame as filled.
#include <cstdio>

#include <gst/gst.h>

#include "nvbufsurface.h"
#include "nvbufsurface_generator.h"

static int failures;
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                      \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main()
{
    gst_init(nullptr, nullptr);
    GstCaps *caps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=RGBA,width=8,height=4,framerate=30/1");
    CHECK(caps);
    {
        NvBufSurfaceGenerator generator(caps, 0, NVBUF_MEM_SYSTEM);
        GstBuffer *buffer = gst_buffer_new();
        generator.create_surface(buffer);
        auto *surface = static_cast<NvBufSurface *>(gst_mini_object_get_qdata(
            GST_MINI_OBJECT_CAST(buffer), g_quark_from_static_string("nvbufsurface")));
        CHECK(surface);
        if (surface) {
            CHECK(surface->batchSize == 1);
            CHECK(surface->numFilled == 1);
            CHECK(surface->surfaceList[0].width == 8 && surface->surfaceList[0].height == 4);
        }
        GstMapInfo map;
        CHECK(gst_buffer_map(buffer, &map, GST_MAP_READ));
        CHECK(reinterpret_cast<NvBufSurface *>(map.data) == surface);
        gst_buffer_unmap(buffer, &map);
        gst_buffer_unref(buffer);
    }
    gst_caps_unref(caps);
    if (failures)
        std::fprintf(stderr, "%d FAIL\n", failures);
    return failures ? 1 : 0;
}
