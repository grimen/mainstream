/* SPDX-License-Identifier: Apache-2.0 */
/* A shallow buffer copy retains the original device-surface owner, so the
 * converter must still find that surface through the copy (as a DeepStream
 * NVMM buffer copy still maps to the same NvBufSurface descriptor). */
#include "convert.h"
#include "nvbufsurface_priv.h"
#include <stdio.h>

static unsigned failures;
#define CHECK(condition, message)                                                                  \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "FAIL parent-surface:%d: %s\n", __LINE__, message);                    \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

int main(void)
{
    gst_init(NULL, NULL);
    guint live = nvbuf_surface_live_count();
    GstBufferPool *pool = gst_buffer_pool_new();
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=NV12,width=16,height=16");
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, 384, 1, 1);
    CHECK(gst_buffer_pool_set_config(pool, config), "configure one-buffer pool");
    CHECK(gst_buffer_pool_set_active(pool, TRUE), "activate one-buffer pool");
    GstBuffer *parent = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &parent, NULL) == GST_FLOW_OK && parent,
          "acquire parent buffer");
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0 && surface, "allocate host test surface");
    if (!parent || !surface)
        return 1;
    surface->numFilled = 1;
    CHECK(NvBufSurfaceMemSet(surface, 0, 0, 0x31) == 0, "initialize surface pixels");
    gst_nv_convert_attach_surface(parent, surface);
    GstBuffer *first = gst_buffer_copy(parent);
    GstBuffer *second = first ? gst_buffer_copy(first) : NULL;
    GstBuffer *unrelated = gst_buffer_new_allocate(NULL, 384, NULL);
    CHECK(unrelated && gst_buffer_add_parent_buffer_meta(unrelated, parent),
          "retain a parent without sharing its memory");
    CHECK(first && second, "make two successive shallow copies");
    CHECK(first && gst_buffer_get_parent_buffer_meta(first), "GStreamer retains pooled parent");
    gst_buffer_unref(parent);
    parent = NULL;
    GstBufferPoolAcquireParams acquire = {0};
    acquire.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &parent, &acquire) != GST_FLOW_OK && !parent,
          "copied memory prevents early parent reuse");
    NvBufSurface *found = first ? gst_nv_convert_peek_surface(first) : NULL;
    CHECK(found == surface, "first shallow copy resolves the retained surface");
    found = second ? gst_nv_convert_peek_surface(second) : NULL;
    CHECK(found == surface, "successive copy resolves the retained surface");
    if (found) {
        CHECK(found->numFilled == 1 && found->surfaceList[0].width == 16,
              "surface descriptor survives parent release");
        CHECK(((guint8 *)found->surfaceList[0].dataPtr)[0] == 0x31,
              "surface contents survive parent release");
    }
    CHECK(!gst_nv_convert_peek_surface(unrelated),
          "a lifetime-only parent must not label unrelated child memory");
    /* A child with a different number of memories, or none at all, does not
     * hold the parent's storage either. */
    GstBuffer *extra = first ? gst_buffer_copy(first) : NULL;
    if (extra) {
        gst_buffer_append_memory(extra, gst_allocator_alloc(NULL, 16, NULL));
        CHECK(!gst_nv_convert_peek_surface(extra), "an extra memory breaks the shared storage");
    }
    gst_clear_buffer(&extra);
    GstBuffer *empty = gst_buffer_new();
    CHECK(first && gst_buffer_add_parent_buffer_meta(empty, first), "retain a parent, no memory");
    CHECK(!gst_nv_convert_peek_surface(empty), "an empty child holds none of the parent's storage");
    gst_clear_buffer(&empty);
    /* Each link of a parent chain shares the same memory. A chain within the
     * documented depth resolves; a longer one stops instead of walking on. */
    GstBuffer *chain = first ? gst_buffer_ref(first) : NULL;
    for (guint depth = 1; chain && depth <= 64; ++depth) {
        GstBuffer *link = gst_buffer_new();
        gst_buffer_append_memory(link, gst_buffer_get_memory(chain, 0));
        gst_buffer_add_parent_buffer_meta(link, chain);
        gst_buffer_unref(chain);
        chain = link;
        if (depth == 62)
            CHECK(gst_nv_convert_peek_surface(chain) == surface, "62 shared links resolve");
    }
    CHECK(chain && !gst_nv_convert_peek_surface(chain), "a 65-buffer chain stops at the bound");
    gst_clear_buffer(&chain);
    gst_clear_buffer(&unrelated);
    gst_clear_buffer(&first);
    gst_clear_buffer(&second);
    CHECK(gst_buffer_pool_acquire_buffer(pool, &parent, &acquire) == GST_FLOW_OK && parent,
          "parent returns to the pool after both copies release");
    if (parent) {
        CHECK(gst_nv_convert_peek_surface(parent) == surface, "pooled surface stays reusable");
        gst_buffer_unref(parent);
    }
    gst_buffer_pool_set_active(pool, FALSE);
    gst_object_unref(pool);
    gst_caps_unref(caps);
    CHECK(nvbuf_surface_live_count() == live, "surface retires exactly once with its owner");
    return failures ? 1 : 0;
}
