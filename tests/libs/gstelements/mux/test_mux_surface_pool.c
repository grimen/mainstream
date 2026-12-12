/* SPDX-License-Identifier: Apache-2.0 */
/* A child surface view must retain its parent's pool lease, not only the
 * allocation. Otherwise reacquisition cannot safely reuse the batch storage. */
#include <gst/gst.h>
#include "mux_blit.h"
#include "../../../../src/libs/surface/nvbufsurface_priv.h"

typedef struct {
    GstBufferPool parent;
    guint early_releases;
} LeasePool;
typedef struct {
    GstBufferPoolClass parent;
} LeasePoolClass;
G_DEFINE_TYPE(LeasePool, lease_pool, GST_TYPE_BUFFER_POOL)

static void release_buffer(GstBufferPool *pool, GstBuffer *buffer)
{
    NvBufSurface *surface = gst_nv_buffer_peek_surface(buffer);
    if (surface && !nvbuf_surface_unique_internal(surface))
        ((LeasePool *)pool)->early_releases++;
    GST_BUFFER_POOL_CLASS(lease_pool_parent_class)->release_buffer(pool, buffer);
}
static void lease_pool_class_init(LeasePoolClass *klass)
{
    GST_BUFFER_POOL_CLASS(klass)->release_buffer = release_buffer;
}
static void lease_pool_init(LeasePool *pool)
{
    (void)pool;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    guint initial = nvbuf_surface_live_count();
    GstBufferPool *pool = g_object_new(lease_pool_get_type(), NULL);
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=NV12,width=16,height=16");
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, 384, 1, 1);
    gst_caps_unref(caps);
    g_assert_true(gst_buffer_pool_set_config(pool, config));
    g_assert_true(gst_buffer_pool_set_active(pool, TRUE));
    GstBuffer *parent = NULL;
    g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &parent, NULL), ==, GST_FLOW_OK);
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = NULL;
    g_assert_cmpint(NvBufSurfaceCreate(&surface, 16, &params), ==, 0);
    surface->numFilled = 16;
    g_assert_true(gst_nv_buffer_attach_surface_metadata(parent, surface, GST_VIDEO_FORMAT_NV12));

    for (guint i = 0; i < 32; i++) {
        g_assert_true(gst_nv_buffer_surface_matches(parent, 16, 16, 16, NVBUF_COLOR_FORMAT_NV12,
                                                    NVBUF_MEM_SYSTEM, 0));
        GstBuffer *view = gst_nv_buffer_surface_view(parent);
        g_assert_nonnull(view);
        if (i % 2) {
            GstBuffer *copy = gst_buffer_copy(view);
            g_assert_nonnull(copy);
            gst_buffer_unref(view);
            view = copy;
        }
        gst_buffer_unref(parent);
        parent = NULL;
        GstBuffer *other = NULL;
        GstBufferPoolAcquireParams acquire = {.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT};
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &other, &acquire), ==, GST_FLOW_EOS);
        g_assert_null(other);
        g_assert_true(gst_nv_buffer_peek_surface(view) == surface);
        gst_buffer_unref(view);
        g_assert_cmpuint(((LeasePool *)pool)->early_releases, ==, 0);
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &parent, NULL), ==, GST_FLOW_OK);
        g_assert_true(gst_nv_buffer_peek_surface(parent) == surface);
        g_assert_cmpuint(nvbuf_surface_live_count(), ==, initial + 1);
    }
    gst_buffer_unref(parent);
    g_assert_true(gst_buffer_pool_set_active(pool, FALSE));
    gst_object_unref(pool);
    g_assert_cmpuint(nvbuf_surface_live_count(), ==, initial);
    g_print("32 batch views retained the pool lease and reused one surface\n");
    return 0;
}
