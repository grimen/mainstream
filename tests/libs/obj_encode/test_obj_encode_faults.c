/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* nvds_obj_encode.h failure contract: every allocation, thread, surface and
 * metadata failure the encoder can meet leaves the documented result (NULL
 * context, false from process, no attached metadata, or metadata without JPEG
 * bytes) and releases what it took. The test links a private build of the
 * encoder whose libc, thread, surface, metadata-pool and GStreamer calls go
 * through the stand-ins below (obj_encode_fault_hooks.h); each stand-in
 * forwards to the real function unless its call is armed to fail. A failure
 * is armed by kind of call and by the encoder function that makes it, so the
 * test does not depend on how the encoder orders calls across functions. */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                           \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

enum { F_ALLOC, F_MUTEX, F_COND, F_THREAD, F_CREATE, F_MAP, F_USER_META, F_GST_INIT, F_COUNT };

static atomic_int calls[F_COUNT];
static pthread_mutex_t arm_lock = PTHREAD_MUTEX_INITIALIZER;
static int armed_fn = -1;
static const char *armed_site;
static int armed_nth;
static int armed_seen;

/* Counts the encoder's calls and reports whether this one is armed to fail:
 * the nth call of kind fn made from inside the encoder function site. */
static bool inject(int fn, const char *site)
{
    atomic_fetch_add(&calls[fn], 1);
    pthread_mutex_lock(&arm_lock);
    bool fail = fn == armed_fn && strcmp(site, armed_site) == 0 && ++armed_seen == armed_nth;
    pthread_mutex_unlock(&arm_lock);
    return fail;
}

/* Fails the nth call of kind fn made by the encoder function site; fn < 0
 * disarms. nth only counts calls within that one function. */
static void arm_at(int fn, const char *site, int nth)
{
    for (int i = 0; i < F_COUNT; i++)
        atomic_store(&calls[i], 0);
    pthread_mutex_lock(&arm_lock);
    armed_fn = fn;
    armed_site = site;
    armed_nth = nth;
    armed_seen = 0;
    pthread_mutex_unlock(&arm_lock);
}

static void arm(int fn, const char *site)
{
    arm_at(fn, site, 1);
}

static void disarm(void)
{
    arm_at(-1, NULL, 0);
}

/* Live heap blocks and surfaces the encoder allocated and has not released. */
#define MAX_LIVE 4096
static pthread_mutex_t live_lock = PTHREAD_MUTEX_INITIALIZER;
static void *live[MAX_LIVE];
static int live_blocks;
static atomic_int live_surfaces;

static void *track(void *p)
{
    if (!p)
        return NULL;
    pthread_mutex_lock(&live_lock);
    CHECK(live_blocks < MAX_LIVE);
    live[live_blocks++] = p;
    pthread_mutex_unlock(&live_lock);
    return p;
}

static int live_block_count(void)
{
    pthread_mutex_lock(&live_lock);
    int n = live_blocks;
    pthread_mutex_unlock(&live_lock);
    return n;
}

void *fault_malloc(size_t size, const char *site)
{
    return inject(F_ALLOC, site) ? NULL : track(malloc(size));
}

void *fault_calloc(size_t n, size_t size, const char *site)
{
    return inject(F_ALLOC, site) ? NULL : track(calloc(n, size));
}

void fault_free(void *p)
{
    pthread_mutex_lock(&live_lock);
    for (int i = 0; p && i < live_blocks; i++)
        if (live[i] == p) {
            live[i] = live[--live_blocks];
            break;
        }
    pthread_mutex_unlock(&live_lock);
    free(p);
}

int fault_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a, const char *site)
{
    return inject(F_MUTEX, site) ? ENOMEM : pthread_mutex_init(m, a);
}

int fault_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a, const char *site)
{
    return inject(F_COND, site) ? ENOMEM : pthread_cond_init(c, a);
}

int fault_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg,
                         const char *site)
{
    return inject(F_THREAD, site) ? EAGAIN : pthread_create(t, a, fn, arg);
}

int fault_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batch, NvBufSurfaceCreateParams *params,
                             const char *site)
{
    if (inject(F_CREATE, site))
        return -1;
    int rc = NvBufSurfaceCreate(surf, batch, params);
    if (rc == 0)
        atomic_fetch_add(&live_surfaces, 1);
    return rc;
}

int fault_NvBufSurfaceDestroy(NvBufSurface *surf)
{
    atomic_fetch_sub(&live_surfaces, 1);
    return NvBufSurfaceDestroy(surf);
}

int fault_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type,
                          const char *site)
{
    return inject(F_MAP, site) ? -1 : NvBufSurfaceMap(surf, index, plane, type);
}

NvDsUserMeta *fault_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch, const char *site)
{
    return inject(F_USER_META, site) ? NULL : nvds_acquire_user_meta_from_pool(batch);
}

gboolean fault_gst_init_check(int *argc, char ***argv, GError **error, const char *site)
{
    if (inject(F_GST_INIT, site)) {
        g_set_error_literal(error, GST_CORE_ERROR, GST_CORE_ERROR_FAILED, "injected");
        return FALSE;
    }
    return gst_init_check(argc, argv, error);
}

static NvBufSurface *surface;
static NvDsBatchMeta *batch;
static NvDsFrameMeta *frame;
static NvDsObjectMeta *obj;

static void clear_frame_meta(void)
{
    while (frame->frame_user_meta_list)
        nvds_remove_user_meta_from_frame(frame, frame->frame_user_meta_list->data);
}

static NvDsObjEncUsrArgs frame_args(void)
{
    NvDsObjEncUsrArgs args = {0};
    args.isFrame = true;
    args.attachUsrMeta = true;
    args.quality = 80;
    return args;
}

static bool has_jpeg(const NvDsObjEncOutParams *out)
{
    return out && out->outBuffer && out->outLen > 4 && out->outBuffer[0] == 0xff &&
           out->outBuffer[1] == 0xd8 && out->outBuffer[out->outLen - 2] == 0xff &&
           out->outBuffer[out->outLen - 1] == 0xd9;
}

/* A failed process call returns false, attaches nothing and keeps nothing. */
static void expect_process_failure(NvDsObjEncCtxHandle ctx, int fn, const char *site, int nth)
{
    int blocks = live_block_count();
    NvDsObjEncUsrArgs args = frame_args();
    arm_at(fn, site, nth);
    CHECK(!nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    disarm();
    nvds_obj_enc_finish(ctx);
    CHECK(frame->frame_user_meta_list == NULL);
    CHECK(live_block_count() == blocks);
    CHECK(atomic_load(&live_surfaces) == 0);
}

/* A queued encode that fails still completes: finish returns, the attached
 * metadata carries no JPEG bytes, and the context keeps working. */
static NvDsUserMeta *expect_worker_failure(NvDsObjEncCtxHandle ctx, int fn, const char *site)
{
    NvDsObjEncUsrArgs args = frame_args();
    clear_frame_meta();
    arm(fn, site);
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    disarm();
    CHECK(frame->frame_user_meta_list && !frame->frame_user_meta_list->next);
    NvDsUserMeta *m = frame->frame_user_meta_list->data;
    CHECK(m->base_meta.meta_type == NVDS_CROP_IMAGE_META);
    NvDsObjEncOutParams *out = m->user_meta_data;
    CHECK(out && out->outBuffer == NULL && out->outLen == 0);
    /* Without JPEG bytes there is nothing to deep-copy. */
    CHECK(m->base_meta.copy_func(m, NULL) == NULL);
    CHECK(atomic_load(&live_surfaces) == 0);
    return m;
}

static void expect_working(NvDsObjEncCtxHandle ctx)
{
    NvDsObjEncUsrArgs args = frame_args();
    clear_frame_meta();
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(frame->frame_user_meta_list);
    NvDsUserMeta *m = frame->frame_user_meta_list->data;
    CHECK(has_jpeg(m->user_meta_data));
    clear_frame_meta();
}

int main(void)
{
    NvBufSurfaceCreateParams cp = {0};
    cp.width = 16;
    cp.height = 8;
    cp.memType = NVBUF_MEM_SYSTEM;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    CHECK(NvBufSurfaceCreate(&surface, 1, &cp) == 0);
    CHECK(NvBufSurfaceMap(surface, 0, 0, NVBUF_MAP_READ_WRITE) == 0);
    for (unsigned y = 0; y < cp.height; y++)
        memset((uint8_t *)surface->surfaceList[0].mappedAddr.addr[0] +
                   y * surface->surfaceList[0].planeParams.pitch[0],
               100, cp.width * 3);
    CHECK(NvBufSurfaceUnMap(surface, 0, 0) == 0);
    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    obj = nvds_acquire_obj_meta_from_pool(batch);
    nvds_add_obj_meta_to_frame(frame, obj, NULL);

    /* Context creation: any failed resource yields NULL and frees the rest. */
    int fns[] = {F_ALLOC, F_MUTEX, F_COND, F_THREAD};
    for (unsigned i = 0; i < sizeof(fns) / sizeof(fns[0]); i++) {
        arm(fns[i], "nvds_obj_enc_create_context");
        CHECK(nvds_obj_enc_create_context(0) == NULL);
        disarm();
        CHECK(live_block_count() == 0);
    }
    /* NULL handles are accepted by finish and destroy. */
    nvds_obj_enc_finish(NULL);
    nvds_obj_enc_destroy_context(NULL);

    NvDsObjEncCtxHandle ctx = nvds_obj_enc_create_context(0);
    CHECK(ctx);

    /* GStreamer that cannot initialise leaves the CPU JPEG path in charge.
     * This must be the process's first encode, before GStreamer is up. */
    CHECK(!gst_is_initialized());
    NvDsObjEncUsrArgs args = frame_args();
    arm(F_GST_INIT, "encode_va_jpeg");
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    CHECK(atomic_load(&calls[F_GST_INIT]) == 1);
    disarm();
    CHECK(has_jpeg(((NvDsUserMeta *)frame->frame_user_meta_list->data)->user_meta_data));
    clear_frame_meta();

    /* Pin the CPU JPEG path so the worker reaches the CPU encoder on hosts
     * whose VA driver also exposes JPEG encode. */
    gst_init(NULL, NULL);
    GstPluginFeature *va = gst_registry_lookup_feature(gst_registry_get(), "vajpegenc");
    if (va) {
        gst_registry_remove_feature(gst_registry_get(), va);
        gst_object_unref(va);
    }

    /* process: the job, the output state and its lock, the metadata pool, and
     * in stage_rgb both staging surfaces and both maps (the caller's frame and
     * the staging copy; stage_rgb makes two calls of each kind). */
    expect_process_failure(ctx, F_ALLOC, "nvds_obj_enc_process", 1);
    expect_process_failure(ctx, F_ALLOC, "output_new", 1);
    expect_process_failure(ctx, F_MUTEX, "output_new", 1);
    expect_process_failure(ctx, F_USER_META, "nvds_obj_enc_process", 1);
    for (int nth = 1; nth <= 2; nth++) {
        expect_process_failure(ctx, F_CREATE, "stage_rgb", nth);
        expect_process_failure(ctx, F_MAP, "stage_rgb", nth);
    }
    expect_working(ctx);

    /* Worker: mapping the staged RGB crop and the CPU encoder's output record. */
    expect_worker_failure(ctx, F_MAP, "encode_one");
    expect_working(ctx);
    expect_worker_failure(ctx, F_ALLOC, "encode_rgb");
    expect_working(ctx);

    /* Deep copy of finished metadata: failing either the copy's state or its
     * byte buffer yields NULL, as a failed copy_func must. */
    args = frame_args();
    CHECK(nvds_obj_enc_process(ctx, &args, surface, NULL, frame));
    nvds_obj_enc_finish(ctx);
    NvDsUserMeta *m = frame->frame_user_meta_list->data;
    CHECK(has_jpeg(m->user_meta_data));
    int blocks = live_block_count();
    arm(F_ALLOC, "output_new");
    CHECK(m->base_meta.copy_func(m, NULL) == NULL);
    arm(F_ALLOC, "copy_output");
    CHECK(m->base_meta.copy_func(m, NULL) == NULL);
    disarm();
    CHECK(live_block_count() == blocks);
    /* copy and release tolerate absent metadata. */
    CHECK(m->base_meta.copy_func(NULL, NULL) == NULL);
    NvDsUserMeta empty = {0};
    CHECK(m->base_meta.copy_func(&empty, NULL) == NULL);
    m->base_meta.release_func(NULL, NULL);
    m->base_meta.release_func(&empty, NULL);
    clear_frame_meta();

    nvds_obj_enc_destroy_context(ctx);
    CHECK(nvds_destroy_batch_meta(batch));
    CHECK(NvBufSurfaceDestroy(surface) == 0);
    /* Everything the encoder allocated has been returned. */
    CHECK(live_block_count() == 0);
    CHECK(atomic_load(&live_surfaces) == 0);
    puts("obj_encode fault contract PASS");
    return 0;
}
