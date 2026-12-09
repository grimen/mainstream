/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#ifdef ORIGIN_GST
#include <gst/gst.h>
#endif

#ifdef ORIGIN_MODULE
struct Payload {
    unsigned marker, batch;
};
static volatile unsigned completed;
int NvBufSurfaceCreate(void **out, unsigned batch, const void *params)
{
    if (params == (const void *)(uintptr_t)1)
        return -7;
    struct Payload *p = malloc(sizeof *p);
    if (!p)
        return -8;
    *p = (struct Payload){ORIGIN_MARKER, batch};
    *out = p;
    return 0;
}
int NvBufSurfaceAllocate(void **out, unsigned batch, const void *params)
{
    return NvBufSurfaceCreate(out, batch, params);
}
int NvBufSurfaceDestroy(void *out)
{
    struct Payload *p = out;
    if (!p || p->marker != ORIGIN_MARKER)
        return -9;
    free(p);
    return 0;
}
int exercise_surface(void *module, int allocate, unsigned batch, int fail)
{
    int (*create)(void **, unsigned, const void *) =
        dlsym(module, allocate ? "NvBufSurfaceAllocate" : "NvBufSurfaceCreate");
    int (*destroy)(void *) = dlsym(module, "NvBufSurfaceDestroy");
    if (!create || !destroy)
        return 1;
    void *out = NULL;
    int rc = create(&out, batch, fail ? (const void *)(uintptr_t)1 : NULL);
    if (fail)
        return rc == -7 && out == NULL ? 0 : 2;
    struct Payload *p = out;
    if (rc || !p || p->marker != ORIGIN_MARKER || p->batch != batch)
        return 3;
    rc = destroy(out);
    completed++;
    return rc;
}
int capture_surface(void *module, unsigned batch, void **out, int (**release)(void *))
{
    int (*create)(void **, unsigned, const void *) = dlsym(module, "NvBufSurfaceAllocate");
    *release = dlsym(module, "NvBufSurfaceDestroy");
    if (!create || !*release)
        return 1;
    int rc = create(out, batch, NULL);
    struct Payload *p = *out;
    completed++;
    return rc || !p || p->marker != ORIGIN_MARKER || p->batch != batch ? 2 : 0;
}
#ifdef ORIGIN_GST
GstFlowReturn exercise_pool(GstBufferPool *pool, GstBuffer **out,
                            GstBufferPoolAcquireParams *params)
{
    GstFlowReturn rc = gst_buffer_pool_acquire_buffer(pool, out, params);
    completed++;
    return rc;
}
#endif
#else
int main(int argc, char **argv)
{
    if (argc != 3)
        return 1;
    void *a = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    void *b = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!a || !b)
        return 2;
    int (*fa)(void *, int, unsigned, int) = dlsym(a, "exercise_surface");
    int (*fb)(void *, int, unsigned, int) = dlsym(b, "exercise_surface");
    if (!fa || !fb || fa(a, 0, 2, 0) || fa(a, 1, 3, 0) || fb(b, 0, 4, 0) || fa(a, 0, 6, 1))
        return 3;
    int (*capture)(void *, unsigned, void **, int (**)(void *)) = dlsym(b, "capture_surface");
    void *held = NULL;
    int (*release)(void *) = NULL;
    /* Exercise the release callback outside its local library's caller scope. */
    if (!capture || capture(b, 5, &held, &release) || !release || release(held))
        return 3;
#ifdef ORIGIN_GST
    gst_init(NULL, NULL);
    GstFlowReturn (*pa)(GstBufferPool *, GstBuffer **, GstBufferPoolAcquireParams *) =
        dlsym(a, "exercise_pool");
    GstFlowReturn (*pb)(GstBufferPool *, GstBuffer **, GstBufferPoolAcquireParams *) =
        dlsym(b, "exercise_pool");
    GstBufferPool *pool = gst_buffer_pool_new();
    GstStructure *config = gst_buffer_pool_get_config(pool);
    GstCaps *caps = gst_caps_new_empty_simple("test/x-pool-origin");
    gst_buffer_pool_config_set_params(config, caps, 16, 0, 2);
    gst_caps_unref(caps);
    if (!pa || !pb || !gst_buffer_pool_set_config(pool, config) ||
        !gst_buffer_pool_set_active(pool, TRUE))
        return 4;
    GstBufferPoolAcquireParams params = {.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT};
    GstBuffer *first = NULL, *second = NULL, *extra = NULL;
    if (pa(pool, &first, &params) != GST_FLOW_OK || pa(pool, &second, &params) != GST_FLOW_OK ||
        pa(pool, &extra, &params) != GST_FLOW_EOS || extra ||
        pb(pool, &extra, &params) != GST_FLOW_EOS || extra)
        return 5;
    gst_buffer_unref(first);
    if (pb(pool, &extra, &params) != GST_FLOW_OK || !extra)
        return 6;
    gst_buffer_unref(extra);
    gst_buffer_unref(second);
    if (!gst_buffer_pool_set_active(pool, FALSE) || pa(pool, &extra, &params) != GST_FLOW_FLUSHING)
        return 7;
    gst_object_unref(pool);
    gst_deinit();
#endif
    dlclose(a);
    dlclose(b);
    return 0;
}
#endif
