/* SPDX-License-Identifier: Apache-2.0 */
/* Contract #1000: complete producer writes, not unrelated nonblocking work. */
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "mux_hip.h"
#include "nvinfer_preproc_hip.h"
#include <hip/hip_runtime_api.h>

extern "C" int stream_wait_hold(int *, unsigned long long, void *);
extern "C" int stream_wait_release(int *, void *);
static int failures;
/* CTest reports this exit status as skipped whatever was printed before it. */
static const int skip_status = 77;
/* Both holds give up after hold_seconds of device wall-clock time. Every host
 * wait below is a fraction of that bound, so a producer that also waits for
 * the unrelated stream is still caught: by the time that hold expires on its
 * own, the completion window has closed. */
static const unsigned hold_seconds = 20;
static const gint64 premature_window = 250 * G_TIME_SPAN_MILLISECOND;
static const gint64 completion_window = (gint64)hold_seconds * G_TIME_SPAN_SECOND / 4;
#define CHECK(condition, message)                                                                  \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::fprintf(stderr, "FAIL stream wait:%d: %s\n", __LINE__, message);                  \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

struct Job {
    GMutex mutex;
    GCond cond;
    bool warm_done = false, go = false, done = false;
    bool warm_ok = false, ok = false, preproc = false, deferred = false;
    NvInferPreprocHipJob tensor{};
    GstBuffer *input = nullptr;
    GstVideoInfo info{};
    NvBufSurface *destination = nullptr;
};
static bool invoke(Job *job)
{
    if (job->preproc) {
        if (!job->deferred)
            return nvinfer_preproc_nv12_hip(&job->tensor) == 0;
        return nvinfer_preproc_nv12_hip_async(&job->tensor) == 0 &&
               nvinfer_preproc_hip_synchronize() == 0;
    }
    if (!job->deferred)
        return gst_nv_mux_hip_compose_frame(job->input, &job->info, job->destination, 1, FALSE, 0);
    return gst_nv_mux_hip_compose_frame_async(job->input, &job->info, job->destination, 1, FALSE,
                                              0) &&
           gst_nv_mux_hip_synchronize(job->destination);
}
static gpointer worker(gpointer data)
{
    Job *job = static_cast<Job *>(data);
    bool warmed = invoke(job);
    g_mutex_lock(&job->mutex);
    job->warm_ok = warmed;
    job->warm_done = true;
    g_cond_broadcast(&job->cond);
    while (!job->go)
        g_cond_wait(&job->cond, &job->mutex);
    g_mutex_unlock(&job->mutex);
    bool ok = invoke(job);
    g_mutex_lock(&job->mutex);
    job->ok = ok;
    job->done = true;
    g_cond_broadcast(&job->cond);
    g_mutex_unlock(&job->mutex);
    return nullptr;
}
static bool await(Job *job, bool *flag, gint64 interval)
{
    gint64 deadline = g_get_monotonic_time() + interval;
    while (!*flag && g_cond_wait_until(&job->cond, &job->mutex, deadline)) {
    }
    return *flag;
}
static bool pending(hipStream_t stream)
{
    hipError_t status = hipStreamQuery(stream);
    (void)hipGetLastError();
    return status == hipErrorNotReady;
}
static NvBufSurface *surface(unsigned batch, unsigned width, unsigned height,
                             NvBufSurfaceColorFormat format)
{
    NvBufSurfaceCreateParams params{};
    params.gpuId = 0;
    params.width = width;
    params.height = height;
    params.colorFormat = format;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *value = nullptr;
    CHECK(NvBufSurfaceCreate(&value, batch, &params) == 0 && value,
          "allocate independent device surface");
    if (value)
        value->numFilled = batch;
    return value;
}
/* Device-to-host readback. With a stream, the copy is queued there and only
 * that stream is waited on, so nothing else on the device is drained. */
static bool read_rows(hipStream_t stream, void *host, const void *device, size_t pitch,
                      size_t width, size_t height)
{
    if (!stream)
        return hipMemcpy2D(host, width, device, pitch, width, height, hipMemcpyDeviceToHost) ==
               hipSuccess;
    return hipMemcpy2DAsync(host, width, device, pitch, width, height, hipMemcpyDeviceToHost,
                            stream) == hipSuccess &&
           hipStreamSynchronize(stream) == hipSuccess;
}
static void pixels(NvBufSurface *value, unsigned slot, unsigned plane, unsigned byte,
                   hipStream_t stream)
{
    NvBufSurfaceParams &frame = value->surfaceList[slot];
    unsigned width = frame.planeParams.width[plane] * frame.planeParams.bytesPerPix[plane];
    unsigned height = frame.planeParams.height[plane];
    std::vector<unsigned char> data((size_t)width * height);
    const unsigned char *device =
        static_cast<unsigned char *>(frame.dataPtr) + frame.planeParams.offset[plane];
    CHECK(read_rows(stream, data.data(), device, frame.planeParams.pitch[plane], width, height),
          "read completed pixel plane");
    for (unsigned char sample : data)
        CHECK(sample == byte, "exact pixels survive producer stream completion");
}
static void check_result(Job *job, hipStream_t stream)
{
    if (job->preproc) {
        float values[3 * 8 * 8]{};
        CHECK(read_rows(stream, values, job->tensor.dst, sizeof values, sizeof values, 1),
              "read completed preprocess tensor");
        for (float value : values)
            CHECK(std::isfinite(value) && std::fabs(value - 77.f) < 1e-4f,
                  "byte-rounded neutral BT.601 tensor values");
    }
    else if (job->destination->surfaceList[1].colorFormat == NVBUF_COLOR_FORMAT_NV12) {
        pixels(job->destination, 1, 0, 82, stream);
        pixels(job->destination, 1, 1, 128, stream);
        pixels(job->destination, 0, 0, 17, stream);
        pixels(job->destination, 0, 1, 17, stream);
    }
    else {
        NvBufSurfaceParams &frame = job->destination->surfaceList[1];
        std::vector<unsigned char> data((size_t)frame.width * frame.height * 4);
        CHECK(read_rows(stream, data.data(), frame.dataPtr, frame.pitch, frame.width * 4,
                        frame.height),
              "read scaled RGBA slot");
        for (size_t i = 0; i < data.size(); i += 4)
            CHECK(data[i] == 9 && data[i + 1] == 37 && data[i + 2] == 85 && data[i + 3] == 255,
                  "exact RGBA channels and alpha after scaling");
        pixels(job->destination, 0, 0, 17, stream);
    }
}
static void exercise(Job *job, int *flags, unsigned long long ticks, hipStream_t independent,
                     hipStream_t release)
{
    g_mutex_init(&job->mutex);
    g_cond_init(&job->cond);
    GThread *thread = g_thread_new("producer", worker, job);
    g_mutex_lock(&job->mutex);
    bool warmed = await(job, &job->warm_done, 20 * G_USEC_PER_SEC);
    CHECK(warmed && job->warm_ok, "warm the actual worker's resources before holds");
    g_mutex_unlock(&job->mutex);
    if (job->preproc)
        CHECK(hipMemset(job->tensor.dst, 0, 3 * 8 * 8 * sizeof(float)) == hipSuccess,
              "clear previous tensor");
    else
        for (unsigned i = 0; i < 2; i++)
            CHECK(NvBufSurfaceMemSet(job->destination, i, -1, i ? 0 : 17) == 0,
                  "clear result and guard slot");
    CHECK(hipMemset(flags, 0, 2 * sizeof(int)) == hipSuccess, "initialize release flags");
    CHECK(hipStreamSynchronize(nullptr) == hipSuccess, "finish setup before holds");
    CHECK(stream_wait_hold(flags, ticks, independent) == hipSuccess,
          "hold unrelated nonblocking work");
    CHECK(stream_wait_hold(flags + 1, ticks, nullptr) == hipSuccess,
          "hold the documented producer stream");
    g_mutex_lock(&job->mutex);
    job->go = true;
    g_cond_broadcast(&job->cond);
    bool premature = await(job, &job->done, premature_window);
    CHECK(!premature, "producer cannot return while its own prior work is incomplete");
    g_mutex_unlock(&job->mutex);
    CHECK(stream_wait_release(flags + 1, release) == hipSuccess,
          "release producer work from a separate stream");
    g_mutex_lock(&job->mutex);
    bool completed = await(job, &job->done, completion_window);
    CHECK(completed && job->ok, "producer finishes without waiting for unrelated work");
    g_mutex_unlock(&job->mutex);
    CHECK(pending(independent), "unrelated stream remains pending after producer completion");
    /* The producer has returned and nothing here has waited on its stream yet:
     * its writes must already be in memory. Read them on the idle release
     * stream, which waits for neither the producer stream nor the held one. */
    CHECK(hipStreamSynchronize(release) == hipSuccess, "finish the producer release command");
    check_result(job, release);
    CHECK(pending(independent), "unrelated stream remains pending after direct readback");
    CHECK(stream_wait_release(flags, release) == hipSuccess, "release unrelated work");
    CHECK(hipStreamSynchronize(release) == hipSuccess, "finish release commands");
    CHECK(hipStreamSynchronize(independent) == hipSuccess, "retire unrelated work");
    CHECK(hipStreamSynchronize(nullptr) == hipSuccess, "retire producer work");
    g_thread_join(thread);
    check_result(job, nullptr);
    g_cond_clear(&job->cond);
    g_mutex_clear(&job->mutex);
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nv_mux_hip_available() || !nvinfer_preproc_hip_available()) {
        std::puts("SKIP native HIP required");
        return skip_status;
    }
    int rate = 0;
    if (hipDeviceGetAttribute(&rate, hipDeviceAttributeWallClockRate, 0) != hipSuccess ||
        rate <= 0) {
        std::puts("SKIP bounded device wall-clock timer unavailable");
        return skip_status;
    }
    hipStream_t independent = nullptr, release = nullptr;
    int *flags = nullptr;
    unsigned char *nv12 = nullptr;
    float *tensor = nullptr;
    CHECK(hipStreamCreateWithFlags(&independent, hipStreamNonBlocking) == hipSuccess,
          "independent nonblocking stream");
    CHECK(hipStreamCreateWithFlags(&release, hipStreamNonBlocking) == hipSuccess,
          "separate release stream");
    CHECK(hipMalloc((void **)&flags, 2 * sizeof(int)) == hipSuccess, "release flag storage");
    CHECK(hipMalloc((void **)&nv12, 8 * 8 * 3 / 2) == hipSuccess, "device preprocess source");
    CHECK(hipMalloc((void **)&tensor, 3 * 8 * 8 * sizeof(float)) == hipSuccess,
          "device preprocess destination");
    if (failures)
        return 1;
    unsigned char host[8 * 8 * 3 / 2];
    std::memset(host, 82, 8 * 8);
    std::memset(host + 8 * 8, 128, 8 * 8 / 2);
    CHECK(hipMemcpy(nv12, host, sizeof host, hipMemcpyHostToDevice) == hipSuccess,
          "known NV12 input");
    CHECK(hipMemset(flags, 1, 2 * sizeof(int)) == hipSuccess, "warm kernel flags");
    CHECK(stream_wait_hold(flags, 1, independent) == hipSuccess, "warm hold kernel");
    CHECK(stream_wait_release(flags, release) == hipSuccess, "warm release kernel");
    CHECK(hipStreamSynchronize(independent) == hipSuccess &&
              hipStreamSynchronize(release) == hipSuccess,
          "finish kernel setup");
    NvBufSurface *source = surface(1, 16, 16, NVBUF_COLOR_FORMAT_NV12),
                 *dest = surface(2, 16, 16, NVBUF_COLOR_FORMAT_NV12);
    NvBufSurface *rgba_source = surface(1, 16, 16, NVBUF_COLOR_FORMAT_RGBA),
                 *rgba_dest = surface(2, 8, 8, NVBUF_COLOR_FORMAT_RGBA);
    if (!source || !dest || !rgba_source || !rgba_dest)
        return 1;
    CHECK(NvBufSurfaceMemSet(source, 0, 0, 82) == 0 && NvBufSurfaceMemSet(source, 0, 1, 128) == 0,
          "neutral mux input");
    unsigned char rgba[16 * 16 * 4];
    for (size_t i = 0; i < sizeof rgba; i += 4) {
        rgba[i] = 9;
        rgba[i + 1] = 37;
        rgba[i + 2] = 85;
        rgba[i + 3] = 255;
    }
    CHECK(hipMemcpy2D(rgba_source->surfaceList[0].dataPtr, rgba_source->surfaceList[0].pitch, rgba,
                      16 * 4, 16 * 4, 16, hipMemcpyHostToDevice) == hipSuccess,
          "RGBA mux input");
    GstBuffer *input = gst_buffer_new(), *rgba_input = gst_buffer_new();
    GQuark key = g_quark_from_static_string("nvbufsurface");
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(input), key, source, nullptr);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(rgba_input), key, rgba_source, nullptr);
    // Hard bound on both holds, in device wall-clock ticks (rate is in kHz).
    const unsigned long long ticks = (unsigned long long)rate * 1000 * hold_seconds;
    for (unsigned kind = 0; kind < 3; kind++)
        for (bool deferred : {false, true}) {
            Job job;
            job.preproc = kind == 0;
            job.deferred = deferred;
            if (job.preproc) {
                job.tensor.y = nv12;
                job.tensor.uv = nv12 + 64;
                job.tensor.y_pitch = job.tensor.uv_pitch = 8;
                job.tensor.uv_h = 4;
                job.tensor.src_w = job.tensor.src_h = job.tensor.roi_w = job.tensor.roi_h = 8;
                job.tensor.dst = tensor;
                job.tensor.C = 3;
                job.tensor.H = job.tensor.W = 8;
                job.tensor.scale = 1;
                job.tensor.src_device = job.tensor.dst_device = 1;
            }
            else {
                job.input = kind == 1 ? input : rgba_input;
                job.destination = kind == 1 ? dest : rgba_dest;
                gst_video_info_set_format(
                    &job.info, kind == 1 ? GST_VIDEO_FORMAT_NV12 : GST_VIDEO_FORMAT_RGBA, 16, 16);
            }
            std::printf("stream case=%u deferred=%d\n", kind, deferred);
            std::fflush(stdout);
            exercise(&job, flags, ticks, independent, release);
        }
    gst_buffer_unref(input);
    gst_buffer_unref(rgba_input);
    NvBufSurfaceDestroy(source);
    NvBufSurfaceDestroy(dest);
    NvBufSurfaceDestroy(rgba_source);
    NvBufSurfaceDestroy(rgba_dest);
    CHECK(hipFree(tensor) == hipSuccess && hipFree(nv12) == hipSuccess &&
              hipFree(flags) == hipSuccess,
          "release caller storage");
    CHECK(hipStreamDestroy(independent) == hipSuccess && hipStreamDestroy(release) == hipSuccess,
          "retire fixture streams");
    std::printf("stream completion failures=%d\n", failures);
    return failures ? 1 : 0;
}
