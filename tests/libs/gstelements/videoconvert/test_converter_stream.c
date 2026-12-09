/* SPDX-License-Identifier: Apache-2.0 */
/* #1004: owned completion, independent work, input/wait failures. */
/* Also: retry after a failed wait, and an earlier HIP error on the thread. */
#define _POSIX_C_SOURCE 200809L
#include "convert.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <hip/hip_runtime_api.h>

static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int released, test_done, arm_gate, fail_input, fail_wait;
static atomic_int callback_finished;
static hipStream_t unrelated, verification, last_completion;
static gboolean observing_conversion;
static void *owned_streams[4];
static unsigned owned_creates, owned_live;
static int fail_create;

int __real_NvBufSurfaceSyncForDevice(NvBufSurface *, int, int);
hipError_t __real_hipStreamSynchronize(hipStream_t);
hipError_t __real_hipStreamCreateWithFlags(hipStream_t *, unsigned);
hipError_t __real_hipStreamDestroy(hipStream_t);
hipError_t __wrap_hipStreamCreateWithFlags(hipStream_t *stream, unsigned flags)
{
    if (observing_conversion && fail_create) {
        fail_create = 0;
        *stream = NULL;
        return hipErrorOutOfMemory;
    }
    hipError_t result = __real_hipStreamCreateWithFlags(stream, flags);
    if (observing_conversion && result == hipSuccess) {
        assert(flags & hipStreamNonBlocking);
        assert(owned_creates < 4);
        owned_streams[owned_creates++] = *stream;
        owned_live++;
    }
    return result;
}
hipError_t __wrap_hipStreamDestroy(hipStream_t stream)
{
    hipError_t result = __real_hipStreamDestroy(stream);
    if (result == hipSuccess)
        for (unsigned i = 0; i < owned_creates; ++i)
            if (owned_streams[i] == stream) {
                owned_streams[i] = NULL;
                owned_live--;
                break;
            }
    return result;
}
static void callback(void *ignored)
{
    (void)ignored;
    pthread_mutex_lock(&gate_lock);
    while (!released)
        pthread_cond_wait(&gate_cond, &gate_lock);
    pthread_mutex_unlock(&gate_lock);
    atomic_store(&callback_finished, 1);
}
static void *watchdog(void *ignored)
{
    (void)ignored;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 2;
    pthread_mutex_lock(&gate_lock);
    while (!test_done) {
        int rc = pthread_cond_timedwait(&gate_cond, &gate_lock, &deadline);
        if (rc == ETIMEDOUT) {
            released = 1;
            pthread_cond_broadcast(&gate_cond);
            break;
        }
        assert(!rc);
    }
    pthread_mutex_unlock(&gate_lock);
    return NULL;
}
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surface, int index, int plane)
{
    if (fail_input)
        return -1;
    int rc = __real_NvBufSurfaceSyncForDevice(surface, index, plane);
    if (!rc && arm_gate) {
        arm_gate = 0;
        /* Producer coherence has completed. Work queued after this boundary is
         * unrelated to either surface; it uses an independent nonblocking stream. */
        assert(hipLaunchHostFunc(unrelated, callback, NULL) == hipSuccess);
    }
    return rc;
}
hipError_t __wrap_hipStreamSynchronize(hipStream_t stream)
{
    if (observing_conversion)
        last_completion = stream;
    if (observing_conversion && fail_wait) {
        --fail_wait;
        return hipErrorInvalidValue;
    }
    return __real_hipStreamSynchronize(stream);
}

static GstNvHipScratch *scratch;
static gboolean convert(NvBufSurface *input, NvBufSurface *output, const GstNvCrop *crop)
{
    observing_conversion = TRUE;
    gboolean result =
        gst_nv_convert_surface_hip_scratch(scratch, input, 0, output, 0, crop, crop, 0, 0, TRUE);
    observing_conversion = FALSE;
    return result;
}

static NvBufSurface *surface_new(void)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = params.height = 64;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *surface = NULL;
    assert(!NvBufSurfaceCreate(&surface, 1, &params) && surface);
    surface->numFilled = 1;
    return surface;
}

static void assert_luma(NvBufSurface *surface, unsigned char expected)
{
    NvBufSurfaceParams *sp = &surface->surfaceList[0];
    assert(!NvBufSurfaceSyncForCpu(surface, 0, -1));
    assert(!NvBufSurfaceMap(surface, 0, -1, NVBUF_MAP_READ));
    const unsigned char *y = sp->mappedAddr.addr[0];
    assert(y);
    for (unsigned row = 0; row < 64; ++row)
        for (unsigned x = 0; x < 64; ++x)
            assert(y[row * sp->planeParams.pitch[0] + x] == expected);
    assert(!NvBufSurfaceUnMap(surface, 0, -1));
}

/* A conversion whose completion wait fails must not hand a surface downstream:
 * the element reports an error and leaves the output buffer without pixels to
 * read. The next frame converts normally through the same element. */
static void element_failed_wait_publishes_nothing(void)
{
    assert(gst_nvvideoconvert_register(NULL));
    GstElement *element = gst_element_factory_make("nvvideoconvert", NULL);
    assert(element);
    g_object_set(element, "disable-passthrough", TRUE, "interpolation-method", 0, NULL);
    GstCaps *caps = gst_caps_from_string(
        "video/x-raw(memory:NVMM),format=NV12,width=64,height=64,framerate=30/1");
    GstBaseTransformClass *klass = GST_BASE_TRANSFORM_GET_CLASS(element);
    assert(klass->set_caps(GST_BASE_TRANSFORM(element), caps, caps));
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 64, 64);
    NvBufSurface *source = surface_new();
    assert(!NvBufSurfaceMemSet(source, 0, 0, 203));
    assert(!NvBufSurfaceMemSet(source, 0, 1, 128));
    GstBuffer *in = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_nv_convert_attach_surface(in, source);

    GstBuffer *rejected = gst_buffer_new_allocate(NULL, info.size, NULL);
    fail_wait = 1;
    observing_conversion = TRUE;
    GstFlowReturn flow = klass->transform(GST_BASE_TRANSFORM(element), in, rejected);
    observing_conversion = FALSE;
    assert(fail_wait == 0);
    assert(flow != GST_FLOW_OK);
    assert(!gst_nv_convert_peek_surface(rejected) &&
           "a failed completion wait must not publish an output surface");

    GstBuffer *accepted = gst_buffer_new_allocate(NULL, info.size, NULL);
    assert(klass->transform(GST_BASE_TRANSFORM(element), in, accepted) == GST_FLOW_OK);
    NvBufSurface *published = gst_nv_convert_peek_surface(accepted);
    assert(published && published != source);
    assert_luma(published, 203);

    gst_buffer_unref(rejected);
    gst_buffer_unref(accepted);
    gst_buffer_unref(in);
    gst_object_unref(element);
    gst_caps_unref(caps);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gboolean default_work = argc == 2 && strcmp(argv[1], "--default") == 0;
    if (!gst_nv_hip_available()) {
        g_print("SKIP: no HIP device\n");
        return 0;
    }
    NvBufSurface *input = surface_new(), *output = surface_new();
    assert(!NvBufSurfaceMemSet(input, 0, 0, 64));
    assert(!NvBufSurfaceMemSet(input, 0, 1, 128));
    assert(!NvBufSurfaceMemSet(output, 0, -1, 17));
    GstNvCrop unset = {0};
    scratch = gst_nv_hip_scratch_new();
    assert(scratch);
    fail_create = 1;
    assert(!convert(input, output, &unset));
    assert(fail_create == 0 && owned_live == 0);
    /* Load the kernel before arming the independent-work gate. */
    assert(convert(input, output, &unset));
    assert(!NvBufSurfaceMemSet(input, 0, 0, 72));
    assert(!NvBufSurfaceMemSet(output, 0, -1, 17));
    if (!default_work)
        assert(hipStreamCreateWithFlags(&unrelated, hipStreamNonBlocking) == hipSuccess);
    assert(hipStreamCreateWithFlags(&verification, hipStreamNonBlocking) == hipSuccess);
    unsigned char *sample = NULL;
    assert(hipHostMalloc((void **)&sample, 1, hipHostMallocDefault) == hipSuccess);
    NvBufSurfaceParams *sp = &output->surfaceList[0];
    const unsigned char *device = sp->mappedAddr.cudaPtr ? sp->mappedAddr.cudaPtr : sp->dataPtr;
    assert(device);
    pthread_t guard;
    assert(!pthread_create(&guard, NULL, watchdog, NULL));
    arm_gate = 1;
    gboolean ok = convert(input, output, &unset);
    gboolean independent = !atomic_load(&callback_finished);
    hipError_t owned_ready = hipStreamQuery(last_completion);
    hipError_t copied = hipMemcpyAsync(sample, device + sp->planeParams.offset[0], 1,
                                       hipMemcpyDeviceToHost, verification);
    hipError_t verified = hipStreamSynchronize(verification);
    gboolean published_pixels = *sample == 72;
    pthread_mutex_lock(&gate_lock);
    test_done = released = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate_lock);
    assert(!pthread_join(guard, NULL));
    assert(hipStreamSynchronize(unrelated) == hipSuccess);
    assert(ok && owned_ready == hipSuccess && copied == hipSuccess && verified == hipSuccess &&
           published_pixels);
    assert(independent && "converter completion must not wait on unrelated nonblocking work");
    assert(!NvBufSurfaceSyncForCpu(output, 0, -1));
    assert(!NvBufSurfaceMap(output, 0, -1, NVBUF_MAP_READ));
    const unsigned char *y = sp->mappedAddr.addr[0], *uv = sp->mappedAddr.addr[1];
    assert(y && uv);
    for (unsigned row = 0; row < 64; ++row)
        for (unsigned x = 0; x < 64; ++x)
            assert(y[row * sp->planeParams.pitch[0] + x] == 72);
    for (unsigned row = 0; row < 32; ++row)
        for (unsigned x = 0; x < 64; ++x)
            assert(uv[row * sp->planeParams.pitch[1] + x] == 128);
    assert(!NvBufSurfaceUnMap(output, 0, -1));
    fail_input = 1;
    assert(!convert(input, output, &unset));
    fail_input = 0;
    /* A failed wait rejects the call and leaves the owned stream idle. The
     * retry must publish the pixels that are current at the retry, not the
     * frame of an earlier successful call and not the untouched destination. */
    assert(!NvBufSurfaceMemSet(input, 0, 0, 91));
    assert(!NvBufSurfaceMemSet(output, 0, -1, 17));
    fail_wait = 1;
    assert(!convert(input, output, &unset));
    assert(fail_wait == 0 && hipStreamQuery(last_completion) == hipSuccess);
    assert(!NvBufSurfaceMemSet(input, 0, 0, 154));
    assert(!NvBufSurfaceMemSet(output, 0, -1, 17));
    assert(convert(input, output, &unset));
    assert(hipStreamQuery(last_completion) == hipSuccess);
    assert_luma(output, 154);
    /* An unrelated, already handled HIP error on this thread is not a failure
     * of the next conversion. The error is left pending on purpose. */
    assert(hipSetDevice(-1) != hipSuccess);
    assert(!NvBufSurfaceMemSet(input, 0, 0, 33));
    assert(!NvBufSurfaceMemSet(output, 0, -1, 17));
    assert(convert(input, output, &unset));
    assert_luma(output, 33);
    assert(owned_creates <= 1);
    element_failed_wait_publishes_nothing();
    gst_nv_hip_scratch_free(scratch);
    assert(owned_live == 0);
    if (unrelated)
        assert(hipStreamDestroy(unrelated) == hipSuccess);
    assert(hipStreamDestroy(verification) == hipSuccess);
    assert(hipHostFree(sample) == hipSuccess);
    assert(!NvBufSurfaceDestroy(input));
    assert(!NvBufSurfaceDestroy(output));
    return 0;
}
