/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Two-pipeline IPC contract for nvunixfdsink / nvunixfdsrc, CPU only.
 *
 * Contract sources:
 *  - DS 9.1 Gst-nvunixfd page: the sink sends the NvBufSurface handle, timestamp
 *    and other data of a non-batched buffer to clients; "The batched
 *    NvBufSurface is not supported"; nvunixfdsrc creates a new NvBufSurface from
 *    the received data; socket-type / socket-path / connection-attempts /
 *    connection-interval.
 *  - GStreamer unixfdsink / unixfdsrc (which these elements derive from): fds
 *    cross the socket without copying, the server keeps a buffer until every
 *    client releases it, abstract socket addresses are supported, a stopped
 *    sink removes its socket file, the source's socket properties may change
 *    in READY (unixfdsink already listens in READY, so its path changes in
 *    NULL).
 *  - includes/nvbufsurface.h: bufferDesc is the DMA-BUF fd, planeParams give
 *    each plane's pitch and offset.
 *
 * The plugin is loaded from GST_PLUGIN_PATH, the way applications load it.
 * The device frame is an NvBufSurface descriptor over a memfd: the elements
 * only see an fd and a plane layout, so no GPU or VA device is involved.
 * Upstream unixfdsrc / unixfdsink are the reference peers.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gio/gio.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/allocators/gstfdmemory.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 64
#define H 48
#define Y_SIZE (W * H)
#define FRAME_SIZE (Y_SIZE * 3 / 2)
#define NV12_CAPS "format=NV12,width=64,height=48,framerate=10/1"

static guint8 pattern_byte(gsize i, guint seed)
{
    return (guint8)((i * 7u + seed * 13u + 3u) & 0xffu);
}

static int make_frame_fd(guint seed, gsize size)
{
    int fd = memfd_create("nvunixfd-ipc-frame", MFD_CLOEXEC);
    guint8 *p;
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        return -1;
    }
    for (gsize i = 0; i < size; i++)
        p[i] = pattern_byte(i, seed);
    munmap(p, size);
    return fd;
}

static gboolean same_file(int a, int b)
{
    struct stat sa, sb;
    return fstat(a, &sa) == 0 && fstat(b, &sb) == 0 && sa.st_dev == sb.st_dev &&
           sa.st_ino == sb.st_ino;
}

/* ---- producer-side device frame: NvBufSurface over a memfd ---- */

typedef struct {
    NvBufSurface surf;
    NvBufSurfaceParams params[2];
    int fd;
    gsize size;
    gboolean *released;
} DeviceFrame;

static void device_frame_free(gpointer data)
{
    DeviceFrame *f = data;
    if (f->released)
        *f->released = TRUE;
    if (f->fd >= 0)
        close(f->fd);
    g_free(f);
}

typedef struct {
    guint width, height, pitch, offset, bpp;
} Plane;

/* One W x H pitch-linear frame, all planes in one DMA-BUF (nvbufsurface.h:
 * bufferDesc is the fd, planeParams give each plane's pitch and offset). */
static DeviceFrame *device_frame_fmt(guint seed, gboolean *released, NvBufSurfaceColorFormat fmt)
{
    static const Plane nv12[] = {{W, H, W, 0, 1}, {W / 2, H / 2, W, Y_SIZE, 2}};
    static const Plane i420[] = {{W, H, W, 0, 1},
                                 {W / 2, H / 2, W / 2, Y_SIZE, 1},
                                 {W / 2, H / 2, W / 2, Y_SIZE * 5 / 4, 1}};
    static const Plane packed[] = {{W, H, W * 4, 0, 4}};
    const Plane *planes = nv12;
    guint n = 2;
    DeviceFrame *f = g_new0(DeviceFrame, 1);

    if (fmt == NVBUF_COLOR_FORMAT_YUV420) {
        planes = i420;
        n = 3;
    }
    else if (fmt == NVBUF_COLOR_FORMAT_RGBA || fmt == NVBUF_COLOR_FORMAT_BGRx) {
        planes = packed;
        n = 1;
    }
    f->size = n == 1 ? W * H * 4 : FRAME_SIZE;
    f->fd = make_frame_fd(seed, f->size);
    f->released = released;
    f->surf.batchSize = 1;
    f->surf.numFilled = 1;
    f->surf.memType = NVBUF_MEM_CUDA_DEVICE;
    f->surf.surfaceList = f->params;
    for (guint i = 0; i < 2; i++) {
        NvBufSurfaceParams *p = &f->params[i];
        p->width = W;
        p->height = H;
        p->pitch = planes[0].pitch;
        p->colorFormat = fmt;
        p->layout = NVBUF_LAYOUT_PITCH;
        p->bufferDesc = (guint64)f->fd;
        p->dataSize = (guint32)f->size;
        p->planeParams.num_planes = n;
        for (guint k = 0; k < n; k++) {
            p->planeParams.width[k] = planes[k].width;
            p->planeParams.height[k] = planes[k].height;
            p->planeParams.pitch[k] = planes[k].pitch;
            p->planeParams.offset[k] = planes[k].offset;
            p->planeParams.psize[k] = planes[k].pitch * planes[k].height;
            p->planeParams.bytesPerPix[k] = planes[k].bpp;
        }
    }
    return f;
}

static DeviceFrame *device_frame_new(guint seed, gboolean *released)
{
    return device_frame_fmt(seed, released, NVBUF_COLOR_FORMAT_NV12);
}

/* An NVMM GstBuffer: the surface rides in qdata, the GstMemory is a small
 * host placeholder (what unixfdsink's proposed shm allocator would give). */
static GstBuffer *nvmm_buffer(DeviceFrame *f, GstClockTime pts)
{
    GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
    gst_buffer_memset(b, 0, 0xee, 16);
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DTS(b) = pts;
    GST_BUFFER_DURATION(b) = 100 * GST_MSECOND;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              &f->surf, device_frame_free);
    return b;
}

/* A host frame in fd memory, as unixfdsink's proposed allocator gives. */
static GstBuffer *fd_buffer(int fd, gsize size)
{
    GstAllocator *alloc = gst_fd_allocator_new();
    GstBuffer *b = gst_buffer_new();
    gst_buffer_append_memory(b,
                             gst_fd_allocator_alloc(alloc, dup(fd), size, GST_FD_MEMORY_FLAG_NONE));
    gst_object_unref(alloc);
    GST_BUFFER_PTS(b) = 0;
    return b;
}

/* ---- pipelines ---- */

static void socket_path(char *buf, size_t n, const char *tag)
{
    snprintf(buf, n, "/tmp/nvunixfd-ipc-%s-%d", tag, (int)getpid());
    unlink(buf);
}

static GstElement *launch(const char *desc)
{
    GError *err = NULL;
    GstElement *p = gst_parse_launch(desc, &err);
    if (err) {
        fprintf(stderr, "parse '%s': %s\n", desc, err->message);
        g_clear_error(&err);
        if (p)
            gst_object_unref(p);
        return NULL;
    }
    return p;
}

static GstElement *child(GstElement *pipe, const char *name)
{
    GstElement *e = gst_bin_get_by_name(GST_BIN(pipe), name);
    if (e)
        gst_object_unref(e); /* the pipeline keeps it alive */
    return e;
}

static void stop(GstElement *pipe)
{
    if (!pipe)
        return;
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

/* Start a pipeline. The socket is bound or connected by the time this
 * returns; an appsrc pipeline prerolls only with its first buffer. */
static gboolean play(GstElement *pipe)
{
    return gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

/* First ERROR or EOS on a pipeline bus within the timeout, or NULL. */
static GstMessage *wait_end(GstElement *pipe, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    gst_object_unref(bus);
    return m;
}

static gboolean is_error(GstMessage *m, GQuark domain, gint code)
{
    GError *e = NULL;
    gboolean match;
    if (!m || GST_MESSAGE_TYPE(m) != GST_MESSAGE_ERROR)
        return FALSE;
    gst_message_parse_error(m, &e, NULL);
    match = e && e->domain == domain && e->code == code;
    if (!match)
        fprintf(stderr, "unexpected error: %s\n", e ? e->message : "?");
    g_clear_error(&e);
    return match;
}

static gboolean wait_flag(const gboolean *flag, gint64 timeout_us)
{
    gint64 end = g_get_monotonic_time() + timeout_us;
    while (!*flag && g_get_monotonic_time() < end)
        g_usleep(10000);
    return *flag;
}

/* unixfdsink drops frames while it has no client, and accepts clients on
 * its own thread. Push host frames until one arrives: then the receiver is
 * a registered client. */
static gboolean handshake(GstElement *tx, GstElement *rx)
{
    int fd = make_frame_fd(9, FRAME_SIZE);
    gboolean ok = FALSE;
    for (int tries = 0; tries < 30 && !ok; tries++) {
        GstSample *s;
        gst_app_src_push_buffer(GST_APP_SRC(child(tx, "a")), fd_buffer(fd, FRAME_SIZE));
        s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 100 * GST_MSECOND);
        ok = s != NULL;
        if (s)
            gst_sample_unref(s);
    }
    close(fd);
    return ok;
}

/* ---- 1. device frames cross as the same DMA-BUF, held until released ---- */

/* unixfdsrc rebases timestamps onto the receiving pipeline's running time,
 * so the contract is the producer's timeline up to one constant offset. */
static gboolean sample_matches(GstSample *s, int frame_fd, gsize size, guint seed,
                               GstClockTime *pts)
{
    GstBuffer *b = s ? gst_sample_get_buffer(s) : NULL;
    GstMemory *m;
    GstMapInfo map;
    gboolean pixels = TRUE;

    if (!b || gst_buffer_n_memory(b) != 1)
        return FALSE;
    m = gst_buffer_peek_memory(b, 0);
    CHECK(gst_is_dmabuf_memory(m), "device frame arrives as DMA-BUF memory");
    CHECK(gst_is_dmabuf_memory(m) && same_file(gst_dmabuf_memory_get_fd(m), frame_fd),
          "receiver gets the producer's DMA-BUF, not a host copy");
    CHECK(GST_BUFFER_PTS_IS_VALID(b), "PTS survives the socket");
    *pts = GST_BUFFER_PTS(b);
    CHECK(GST_BUFFER_DURATION(b) == 100 * GST_MSECOND, "duration survives the socket");
    if (!gst_buffer_map(b, &map, GST_MAP_READ))
        return FALSE;
    pixels = map.size >= size;
    for (gsize i = 0; pixels && i < size; i++)
        pixels = map.data[i] == pattern_byte(i, seed);
    gst_buffer_unmap(b, &map);
    CHECK(pixels, "pixels arrive intact");
    return TRUE;
}

static void test_device_frame_zero_copy_and_lifetime(void)
{
    char path[128], *desc;
    GstElement *tx, *rx;
    GstAppSrc *src;
    GstAppSink *sink;
    gboolean released1 = FALSE, released2 = FALSE;
    DeviceFrame *f1, *f2;
    int fd1, fd2;
    GstClockTime pts1 = GST_CLOCK_TIME_NONE, pts2 = GST_CLOCK_TIME_NONE;
    GstSample *s1, *s2;
    GstMessage *m;

    socket_path(path, sizeof(path), "zc");
    desc = g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw(memory:NVMM)," NV12_CAPS
                           "\" ! nvunixfdsink socket-path=%s sync=false",
                           path);
    tx = launch(desc);
    g_free(desc);
    desc = g_strdup_printf("unixfdsrc socket-path=%s ! appsink name=s sync=false", path);
    rx = launch(desc);
    g_free(desc);
    CHECK(tx && rx, "zero-copy pipelines parse");
    if (!tx || !rx)
        goto out;
    CHECK(play(tx) && play(rx), "zero-copy pipelines start");
    CHECK(handshake(tx, rx), "receiver connects");
    src = GST_APP_SRC(child(tx, "a"));
    sink = GST_APP_SINK(child(rx, "s"));

    f1 = device_frame_new(1, &released1);
    f2 = device_frame_new(2, &released2);
    fd1 = dup(f1->fd); /* the producer closes its own fd when it releases a frame */
    fd2 = dup(f2->fd);
    gst_app_src_push_buffer(src, nvmm_buffer(f1, 0));
    s1 = gst_app_sink_try_pull_sample(sink, 3 * GST_SECOND);
    CHECK(s1 && sample_matches(s1, fd1, FRAME_SIZE, 1, &pts1), "first device frame received");
    gst_app_src_push_buffer(src, nvmm_buffer(f2, 100 * GST_MSECOND));
    s2 = gst_app_sink_try_pull_sample(sink, 3 * GST_SECOND);
    CHECK(s2 && sample_matches(s2, fd2, FRAME_SIZE, 2, &pts2), "second device frame received");
    CHECK(pts2 - pts1 == 100 * GST_MSECOND, "frame spacing survives the socket");

    /* unixfdsink contract: the server keeps a buffer while a client holds it.
     * The producer frame (its pool slot) must not be recycled under the
     * receiver even though later frames have been sent. */
    g_usleep(100000);
    CHECK(!released1, "producer frame stays alive while the receiver holds it");
    if (s1)
        gst_sample_unref(s1);
    CHECK(wait_flag(&released1, 2 * G_USEC_PER_SEC),
          "producer frame is released once the receiver is done");

    gst_app_src_end_of_stream(src);
    m = wait_end(rx, 3 * GST_SECOND);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, "EOS propagates to the receiver");
    if (m)
        gst_message_unref(m);
    if (s2)
        gst_sample_unref(s2);
    close(fd1);
    close(fd2);
out:
    stop(rx);
    stop(tx);
    unlink(path);
}

/* ---- 1b. every NVMM colour format with a video equivalent crosses ---- */

static void test_device_formats_cross(void)
{
    static const struct {
        NvBufSurfaceColorFormat fmt;
        const char *caps;
    } formats[] = {
        {NVBUF_COLOR_FORMAT_YUV420, "format=I420,width=64,height=48"},
        {NVBUF_COLOR_FORMAT_RGBA, "format=RGBA,width=64,height=48"},
        {NVBUF_COLOR_FORMAT_BGRx, "format=BGRx,width=64,height=48"},
    };
    for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
        char path[128], *desc;
        GstElement *tx, *rx;
        GstSample *s = NULL;
        GstClockTime pts;
        GstBuffer *b;
        DeviceFrame *f;
        gsize size;
        int fd;

        socket_path(path, sizeof(path), "fmt");
        desc = g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw(memory:NVMM),%s\" ! "
                               "nvunixfdsink socket-path=%s sync=false",
                               formats[i].caps, path);
        tx = launch(desc);
        g_free(desc);
        desc = g_strdup_printf("unixfdsrc socket-path=%s ! appsink name=s sync=false", path);
        rx = launch(desc);
        g_free(desc);
        if (!tx || !rx || !play(tx) || !play(rx) || !handshake(tx, rx)) {
            CHECK(FALSE, formats[i].caps);
            goto next;
        }
        f = device_frame_fmt(6 + i, NULL, formats[i].fmt);
        fd = dup(f->fd);
        size = f->size;
        b = nvmm_buffer(f, 0);
        /* A pool buffer may carry a host-layout GstVideoMeta; the DMA-BUF's
         * own plane layout replaces it. */
        gst_buffer_add_video_meta(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_GRAY8, 4, 4);
        gst_app_src_push_buffer(GST_APP_SRC(child(tx, "a")), b);
        s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 3 * GST_SECOND);
        if (!s || !sample_matches(s, fd, size, 6 + i, &pts)) {
            fprintf(stderr, "format: %s\n", formats[i].caps);
            CHECK(FALSE, "device frame of this format crosses as its DMA-BUF");
        }
        if (s)
            gst_sample_unref(s);
        close(fd);
    next:
        stop(rx);
        stop(tx);
        unlink(path);
    }
}

/* ---- 2. device frames that cannot be shared are refused at the sender ---- */

typedef void (*BreakFrame)(DeviceFrame *f);

static void break_batched(DeviceFrame *f)
{
    f->surf.batchSize = 2;
    f->surf.numFilled = 2;
}
static void break_format(DeviceFrame *f)
{
    f->params[0].colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
}
static void break_no_planes(DeviceFrame *f)
{
    f->params[0].planeParams.num_planes = 0;
}
static void break_fd(DeviceFrame *f)
{
    f->params[0].bufferDesc = (guint64)G_MAXUINT32 + 5u;
}
static void break_pitch(DeviceFrame *f)
{
    f->params[0].planeParams.pitch[1] = 0;
}
static void break_offset_order(DeviceFrame *f)
{
    f->params[0].planeParams.offset[1] = 0;
}
static void break_offset_past_end(DeviceFrame *f)
{
    f->params[0].planeParams.offset[1] = FRAME_SIZE;
}
static void break_size(DeviceFrame *f)
{
    f->params[0].dataSize = 0;
}

static void test_unshareable_device_frames_refused(void)
{
    static const struct {
        const char *name;
        BreakFrame brk;
    } cases[] = {
        {"batched NvBufSurface", break_batched},
        {"colour format without a video equivalent", break_format},
        {"surface without planes", break_no_planes},
        {"bufferDesc that is not an fd", break_fd},
        {"plane with zero pitch", break_pitch},
        {"planes out of order", break_offset_order},
        {"plane beyond the buffer", break_offset_past_end},
        {"surface with zero size", break_size},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        char path[128], *desc;
        gboolean released = FALSE;
        GstElement *tx, *rx;
        GstAppSink *sink;
        GstSample *s;
        GstMessage *m;
        DeviceFrame *f;

        socket_path(path, sizeof(path), "bad");
        desc =
            g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw(memory:NVMM)," NV12_CAPS
                            "\" ! nvunixfdsink socket-path=%s sync=false",
                            path);
        tx = launch(desc);
        g_free(desc);
        desc = g_strdup_printf("unixfdsrc socket-path=%s ! appsink name=s sync=false", path);
        rx = launch(desc);
        g_free(desc);
        if (!tx || !rx || !play(tx) || !play(rx) || !handshake(tx, rx)) {
            CHECK(FALSE, cases[i].name);
            stop(rx);
            stop(tx);
            continue;
        }
        sink = GST_APP_SINK(child(rx, "s"));
        f = device_frame_new(3, &released);
        cases[i].brk(f);
        gst_app_src_push_buffer(GST_APP_SRC(child(tx, "a")), nvmm_buffer(f, 0));
        m = wait_end(tx, 3 * GST_SECOND);
        if (!is_error(m, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED)) {
            fprintf(stderr, "case: %s\n", cases[i].name);
            CHECK(FALSE, "sender reports an unshareable device frame as a resource error");
        }
        if (m)
            gst_message_unref(m);
        s = gst_app_sink_try_pull_sample(sink, 200 * GST_MSECOND);
        if (s) {
            fprintf(stderr, "case: %s\n", cases[i].name);
            CHECK(FALSE, "no frame crosses for an unshareable device frame");
            gst_sample_unref(s);
        }
        stop(rx);
        stop(tx);
        CHECK(released, "refused device frame is released");
        unlink(path);
    }
}

/* ---- 3. host frames still cross as their own fd memory ---- */

static void test_host_frame_with_system_surface_crosses(void)
{
    char path[128], *desc;
    GstElement *tx, *rx;
    GstSample *s;
    GstBuffer *b;
    DeviceFrame *f;
    int fd;

    socket_path(path, sizeof(path), "host");
    desc = g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw," NV12_CAPS
                           "\" ! nvunixfdsink socket-path=%s sync=false",
                           path);
    tx = launch(desc);
    g_free(desc);
    desc = g_strdup_printf("unixfdsrc socket-path=%s ! appsink name=s sync=false", path);
    rx = launch(desc);
    g_free(desc);
    if (!tx || !rx || !play(tx) || !play(rx) || !handshake(tx, rx)) {
        CHECK(FALSE, "host-frame pipelines connect");
        goto out;
    }
    /* A system-memory surface is not a device frame: the buffer's own fd
     * memory (what unixfdsink's proposed allocator hands out) is sent. */
    f = device_frame_new(4, NULL);
    f->surf.memType = NVBUF_MEM_SYSTEM;
    fd = dup(f->fd);
    b = fd_buffer(fd, FRAME_SIZE);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              &f->surf, device_frame_free);
    gst_app_src_push_buffer(GST_APP_SRC(child(tx, "a")), b);
    s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 3 * GST_SECOND);
    CHECK(s != NULL, "system-memory frame crosses");
    if (s) {
        GstBuffer *rb = gst_sample_get_buffer(s);
        GstMemory *m = gst_buffer_peek_memory(rb, 0);
        GstMapInfo map;
        CHECK(GST_BUFFER_PTS_IS_VALID(rb), "host frame PTS survives");
        CHECK(gst_is_fd_memory(m) && same_file(gst_fd_memory_get_fd(m), fd),
              "host frame crosses as its own fd");
        if (gst_buffer_map(rb, &map, GST_MAP_READ)) {
            gboolean same = map.size >= FRAME_SIZE;
            for (gsize i = 0; same && i < FRAME_SIZE; i++)
                same = map.data[i] == pattern_byte(i, 4);
            CHECK(same, "host frame bytes arrive intact");
            gst_buffer_unmap(rb, &map);
        }
        gst_sample_unref(s);
    }
    close(fd);
out:
    stop(rx);
    stop(tx);
    unlink(path);
}

/* ---- 4. receiver: a received DMA-BUF must become an NVMM surface ---- */

typedef struct {
    const char *name;
    const char *caps; /* producer caps; GStreamer 1.24 sends no GstVideoMeta */
    gsize size;       /* DMA-BUF size */
    GQuark domain;    /* expected receiver error */
    gint code;
} RxCase;

static void test_receiver_requires_importable_layout(void)
{
    /* memfd DMA-BUFs with a valid layout are still not device memory; the
     * receiver must say so rather than label host bytes memory:NVMM. A
     * layout it cannot describe as an NvBufSurface is a format error. */
    const RxCase cases[] = {
        {"NV12 frame that is not device memory", "video/x-raw," NV12_CAPS, FRAME_SIZE,
         GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED},
        {"I420 frame that is not device memory",
         "video/x-raw,format=I420,width=64,height=48,framerate=10/1", FRAME_SIZE,
         GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED},
        {"RGBA frame that is not device memory", "video/x-raw,format=RGBA,width=32,height=24",
         32 * 24 * 4, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED},
        {"BGRx frame that is not device memory", "video/x-raw,format=BGRx,width=32,height=24",
         32 * 24 * 4, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED},
        {"GRAY8 has no NvBufSurface format", "video/x-raw,format=GRAY8,width=64,height=48",
         FRAME_SIZE, GST_STREAM_ERROR, GST_STREAM_ERROR_FORMAT},
        {"non-video caps", "application/x-nvunixfd-test", FRAME_SIZE, GST_STREAM_ERROR,
         GST_STREAM_ERROR_FORMAT},
        {"DMA-BUF smaller than its caps", "video/x-raw," NV12_CAPS, 1024, GST_STREAM_ERROR,
         GST_STREAM_ERROR_FORMAT},
    };

    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        const RxCase *c = &cases[i];
        char path[128], *desc;
        GstElement *tx, *rx;
        GstAllocator *alloc = gst_dmabuf_allocator_new();
        GstAppSrc *src;
        GstMessage *m = NULL;
        GstSample *s;
        int fd = make_frame_fd(5, c->size);

        socket_path(path, sizeof(path), "rx");
        desc = g_strdup_printf("appsrc name=a format=time caps=\"%s\" ! unixfdsink socket-path=%s "
                               "sync=false",
                               c->caps, path);
        tx = launch(desc);
        g_free(desc);
        desc = g_strdup_printf("nvunixfdsrc socket-path=%s ! appsink name=s sync=false", path);
        rx = launch(desc);
        g_free(desc);
        if (!tx || !rx || !play(tx) || !play(rx)) {
            CHECK(FALSE, c->name);
            goto next;
        }
        src = GST_APP_SRC(child(tx, "a"));
        /* GStreamer 1.24 unixfdsink drops frames until a client is connected */
        for (int tries = 0; tries < 20 && !m; tries++) {
            GstBuffer *b = gst_buffer_new();
            gst_buffer_append_memory(b, gst_dmabuf_allocator_alloc(alloc, dup(fd), c->size));
            GST_BUFFER_PTS(b) = tries * 100 * GST_MSECOND;
            gst_app_src_push_buffer(src, b);
            m = wait_end(rx, 100 * GST_MSECOND);
        }
        if (!is_error(m, c->domain, c->code)) {
            fprintf(stderr, "case: %s\n", c->name);
            CHECK(FALSE, "receiver reports the DMA-BUF it cannot turn into a surface");
        }
        if (m)
            gst_message_unref(m);
        s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 100 * GST_MSECOND);
        if (s) {
            fprintf(stderr, "case: %s\n", c->name);
            CHECK(FALSE, "a frame without a device surface is not passed on as NVMM");
            gst_sample_unref(s);
        }
    next:
        stop(rx);
        stop(tx);
        gst_object_unref(alloc);
        close(fd);
        unlink(path);
    }
}

/* ---- 5. connection-attempts is finite when set ---- */

static void test_connection_attempts_exhausted(void)
{
    char path[128];
    GstElement *rx = launch("nvunixfdsrc name=u ! fakesink sync=false");
    GstMessage *m;
    gint64 started;

    if (!rx)
        return;
    socket_path(path, sizeof(path), "absent");
    g_object_set(child(rx, "u"), "socket-path", path, "connection-attempts", 3,
                 "connection-interval", G_GUINT64_CONSTANT(20000), NULL);
    started = g_get_monotonic_time();
    CHECK(gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "missing socket does not fail the state change itself");
    m = wait_end(rx, 3 * GST_SECOND);
    CHECK(is_error(m, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NOT_FOUND),
          "exhausted connection-attempts posts a not-found error");
    CHECK(g_get_monotonic_time() - started >= 50000,
          "every connection attempt waits connection-interval");
    if (m)
        gst_message_unref(m);
    stop(rx);
}

/* ---- 6. abstract socket addresses ---- */

static void test_abstract_socket_roundtrip(void)
{
    char name[128], *desc;
    GstElement *tx, *rx;
    GstSample *s;
    GstMessage *m;

    snprintf(name, sizeof(name), "nvunixfd-ipc-abstract-%d", (int)getpid());
    desc = g_strdup_printf("videotestsrc is-live=true num-buffers=20 ! video/x-raw," NV12_CAPS
                           " ! nvunixfdsink socket-type=abstract socket-path=%s sync=false",
                           name);
    tx = launch(desc);
    g_free(desc);
    desc = g_strdup_printf("nvunixfdsrc socket-type=abstract socket-path=%s ! "
                           "appsink name=s sync=false",
                           name);
    rx = launch(desc);
    g_free(desc);
    if (!tx || !rx) {
        CHECK(FALSE, "abstract pipelines parse");
        goto out;
    }
    CHECK(play(tx), "abstract sender plays");
    CHECK(play(rx), "abstract receiver connects without a filesystem path");
    CHECK(!g_file_test(name, G_FILE_TEST_EXISTS), "abstract socket creates no file");
    s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 3 * GST_SECOND);
    CHECK(s != NULL, "frame crosses an abstract socket");
    if (s)
        gst_sample_unref(s);
    m = wait_end(tx, 5 * GST_SECOND);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, "abstract sender reaches EOS");
    if (m)
        gst_message_unref(m);
out:
    stop(rx);
    stop(tx);
}

/* ---- 7. sender restart on a new path; receiver path set in READY ---- */

static gboolean receive_one(GstElement *rx)
{
    GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(child(rx, "s")), 3 * GST_SECOND);
    if (s)
        gst_sample_unref(s);
    return s != NULL;
}

static void test_sender_restart_on_new_path(void)
{
    char first[128], second[128];
    GstElement *tx = launch("videotestsrc is-live=true ! video/x-raw," NV12_CAPS
                            " ! nvunixfdsink name=k sync=false");
    GstElement *rx = launch("nvunixfdsrc name=u ! appsink name=s sync=false");
    GstElement *u;
    gchar *got = NULL;

    if (!tx || !rx) {
        CHECK(FALSE, "restart pipelines parse");
        goto out;
    }
    socket_path(first, sizeof(first), "first");
    socket_path(second, sizeof(second), "second");
    u = child(rx, "u");
    g_object_set(child(tx, "k"), "socket-path", first, NULL);
    g_object_set(u, "socket-path", first, NULL);
    CHECK(play(tx) && play(rx), "first session starts");
    CHECK(receive_one(rx), "frame crosses in the first session");

    /* The receiver goes to READY, the sender restarts elsewhere. */
    gst_element_set_state(rx, GST_STATE_READY);
    gst_element_set_state(tx, GST_STATE_NULL);
    CHECK(!g_file_test(first, G_FILE_TEST_EXISTS), "stopped sender removes its socket");
    g_object_set(child(tx, "k"), "socket-path", second, NULL);
    CHECK(play(tx), "sender restarts on a new path");
    CHECK(g_file_test(second, G_FILE_TEST_EXISTS), "restarted sender listens on the new path");
    g_object_set(u, "socket-path", second, "socket-type", G_UNIX_SOCKET_ADDRESS_PATH, NULL);
    g_object_get(u, "socket-path", &got, NULL);
    CHECK(g_strcmp0(got, second) == 0, "receiver socket-path set in READY reads back");
    g_free(got);
    CHECK(play(rx), "receiver reconnects on the path set in READY");
    CHECK(receive_one(rx), "frame crosses after the sender restarts");
out:
    stop(rx);
    stop(tx);
    unlink(first);
    unlink(second);
}

/* ---- 8. GstBaseSink-style sync / qos / async on the sink ---- */

static void test_sink_basesink_properties(void)
{
    GstElement *k = gst_element_factory_make("nvunixfdsink", NULL);
    gboolean sync = FALSE, qos = TRUE, async = FALSE;

    if (!k) {
        CHECK(FALSE, "nvunixfdsink factory");
        return;
    }
    g_object_get(k, "sync", &sync, "qos", &qos, "async", &async, NULL);
    CHECK(sync && !qos && async, "sync=true qos=false async=true by default");
    g_object_set(k, "sync", FALSE, "qos", TRUE, "async", FALSE, NULL);
    /* DS no-op properties may be set any number of times. */
    g_object_set(k, "gpu-id", 1u, "compute-hw", 1, NULL);
    g_object_set(k, "gpu-id", 1u, "compute-hw", 1, NULL);
    gst_element_set_state(k, GST_STATE_READY);
    g_object_get(k, "sync", &sync, "qos", &qos, "async", &async, NULL);
    CHECK(!sync && qos && !async, "values set in NULL survive READY");
    g_object_set(k, "sync", TRUE, "qos", FALSE, "async", TRUE, NULL);
    g_object_get(k, "sync", &sync, "qos", &qos, "async", &async, NULL);
    CHECK(sync && !qos && async, "values set in READY read back");
    gst_element_set_state(k, GST_STATE_NULL);
    gst_object_unref(k);
}

/* ---- 9. DS no-op properties and the NVMM caps nvunixfdsrc offers ---- */

static void test_src_properties_and_caps(void)
{
    static const char *formats[] = {"NV12", "I420", "RGBA", "BGRx"};
    GstElement *u = gst_element_factory_make("nvunixfdsrc", NULL);
    GstElement *fs = gst_object_ref_sink(gst_element_factory_make("fakesink", NULL));
    GstPad *pad, *peer;
    GstCaps *caps, *nvmm;
    guint gpu = 0;
    gboolean copy = FALSE;
    gint hw = 0;

    if (!u) {
        CHECK(FALSE, "nvunixfdsrc factory");
        gst_object_unref(fs);
        return;
    }
    gst_object_ref_sink(u);
    /* Accepted for DS compatibility; setting one twice is fine. */
    g_object_set(u, "gpu-id", 1u, "buffer-copy", TRUE, "compute-hw", 2, NULL);
    g_object_set(u, "gpu-id", 1u, "buffer-copy", TRUE, "compute-hw", 2, NULL);
    g_object_get(u, "gpu-id", &gpu, "buffer-copy", &copy, "compute-hw", &hw, NULL);
    CHECK(gpu == 1 && copy && hw == 2, "nvunixfdsrc DS properties read back");

    /* Ask the way a downstream element does: through its linked sink pad. */
    pad = gst_element_get_static_pad(u, "src");
    peer = gst_element_get_static_pad(fs, "sink");
    CHECK(gst_pad_link(pad, peer) == GST_PAD_LINK_OK, "nvunixfdsrc links to a sink");
    caps = gst_pad_peer_query_caps(peer, NULL);
    CHECK(caps && !gst_caps_is_any(caps) && !gst_caps_is_empty(caps),
          "nvunixfdsrc offers concrete caps before connecting");
    for (guint i = 0; caps && i < gst_caps_get_size(caps); i++)
        CHECK(gst_caps_features_contains(gst_caps_get_features(caps, i), "memory:NVMM"),
              "every offered structure is memory:NVMM");
    for (guint i = 0; i < G_N_ELEMENTS(formats); i++) {
        gchar *str = g_strdup_printf("video/x-raw(memory:NVMM),format=%s", formats[i]);
        GstCaps *want = gst_caps_from_string(str);
        CHECK(caps && gst_caps_can_intersect(caps, want), str);
        gst_caps_unref(want);
        g_free(str);
    }
    if (caps)
        gst_caps_unref(caps);
    /* A caps query honours its filter. */
    nvmm = gst_caps_from_string("video/x-raw(memory:NVMM),format=NV12");
    caps = gst_pad_peer_query_caps(peer, nvmm);
    {
        GstCaps *rgba = gst_caps_from_string("video/x-raw(memory:NVMM),format=RGBA");
        CHECK(caps && gst_caps_can_intersect(caps, nvmm) && !gst_caps_can_intersect(caps, rgba),
              "filtered caps query returns only the filtered format");
        gst_caps_unref(rgba);
    }
    if (caps)
        gst_caps_unref(caps);
    gst_caps_unref(nvmm);
    nvmm = gst_caps_from_string("video/x-raw(memory:NVMM),format=NV12,width=64,height=48");
    CHECK(gst_pad_peer_query_accept_caps(peer, nvmm), "nvunixfdsrc accepts NVMM NV12 caps");
    gst_caps_unref(nvmm);
    gst_object_unref(peer);
    gst_object_unref(pad);
    gst_object_unref(fs);
    gst_object_unref(u);
}

/* An optional argument selects the tests whose names contain it. */
#define RUN(fn)                                                                                    \
    do {                                                                                           \
        if (argc < 2 || strstr(#fn, argv[1])) {                                                    \
            gint64 t0 = g_get_monotonic_time();                                                    \
            fn();                                                                                  \
            fprintf(stderr, "== %s %" G_GINT64_FORMAT " ms\n", #fn,                                \
                    (g_get_monotonic_time() - t0) / 1000);                                         \
        }                                                                                          \
    } while (0)

/* ---- 10. the plugin file ---- */

/* GST_PLUGIN_DEFINE exports gst_plugin_<name>_get_desc (GStreamer >= 1.14):
 * the descriptor names the plugin nvunixfd, and its init registers both
 * elements. */
static void test_plugin_descriptor(void)
{
    void *module = dlopen(NVUNIXFD_PLUGIN, RTLD_NOW | RTLD_LOCAL);
    CHECK(module != NULL, "open the nvunixfd plugin module");
    if (!module)
        return;
    const GstPluginDesc *(*get_desc)(void) =
        (const GstPluginDesc *(*)(void))dlsym(module, "gst_plugin_nvunixfd_get_desc");
    CHECK(get_desc != NULL, "plugin exports its descriptor getter");
    const GstPluginDesc *desc = get_desc ? get_desc() : NULL;
    CHECK(desc && strcmp(desc->name, "nvunixfd") == 0 && desc->major_version == GST_VERSION_MAJOR &&
              desc->minor_version == GST_VERSION_MINOR && desc->plugin_init != NULL,
          "descriptor names nvunixfd for this GStreamer");
    /* ..._register() registers the same plugin statically (GStreamer >= 1.14). */
    void (*register_plugin)(void) = (void (*)(void))dlsym(module, "gst_plugin_nvunixfd_register");
    CHECK(register_plugin != NULL, "plugin exports its static register function");
    if (register_plugin)
        register_plugin();
    GstElementFactory *factory = gst_element_factory_find("nvunixfdsink");
    CHECK(factory != NULL, "the element is registered after register()");
    if (factory)
        gst_object_unref(factory);
    /* Not closed: the registered element types live in this module. */
}

/* ---- 9. the sent frame describes the surface planes ---- */

typedef struct {
    gboolean seen;
    guint n_video_meta;
    GstVideoMeta copy;
    gboolean dmabuf;
} Sent;

static GstPadProbeReturn capture_sent(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    Sent *sent = data;
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    gpointer state = NULL;
    GstMeta *meta;
    (void)pad;
    sent->seen = TRUE;
    while ((meta = gst_buffer_iterate_meta_filtered(b, &state, GST_VIDEO_META_API_TYPE))) {
        sent->n_video_meta++;
        sent->copy = *(GstVideoMeta *)meta;
    }
    sent->dmabuf =
        gst_buffer_n_memory(b) == 1 && gst_is_dmabuf_memory(gst_buffer_peek_memory(b, 0));
    return GST_PAD_PROBE_OK;
}

/* nvbufsurface.h planeParams are the frame's layout. A GstVideoMeta the
 * producer left on its host placeholder describes that placeholder, not the
 * surface: the DMA-BUF that is sent carries exactly one GstVideoMeta, with
 * the surface's pitches and offsets. Observed at nvunixfdsink's sink pad,
 * after the element has replaced the buffer. */
static void test_sent_frame_layout_is_the_surface(void)
{
    char path[128], *desc;
    Sent sent = {0};
    GstElement *tx;
    GstPad *pad;
    GstBuffer *b;
    DeviceFrame *f;
    gsize stale_offset[GST_VIDEO_MAX_PLANES] = {0, 3};
    gint stale_stride[GST_VIDEO_MAX_PLANES] = {7, 7};

    socket_path(path, sizeof(path), "layout");
    desc = g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw(memory:NVMM)," NV12_CAPS
                           "\" ! nvunixfdsink name=u socket-path=%s sync=false",
                           path);
    tx = launch(desc);
    g_free(desc);
    if (!tx || !play(tx)) {
        CHECK(FALSE, "layout sender plays");
        stop(tx);
        return;
    }
    pad = gst_element_get_static_pad(child(tx, "u"), "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, capture_sent, &sent, NULL);
    gst_object_unref(pad);
    f = device_frame_new(6, NULL);
    b = nvmm_buffer(f, 0);
    gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, W, H, 2,
                                   stale_offset, stale_stride);
    gst_app_src_push_buffer(GST_APP_SRC(child(tx, "a")), b);
    for (int i = 0; i < 100 && !sent.seen; i++)
        g_usleep(10000);
    CHECK(sent.seen, "device frame reaches the sink");
    CHECK(sent.dmabuf, "device frame is sent as its DMA-BUF");
    CHECK(sent.n_video_meta == 1, "exactly one GstVideoMeta on the sent frame");
    CHECK(sent.copy.format == GST_VIDEO_FORMAT_NV12 && sent.copy.width == W &&
              sent.copy.height == H && sent.copy.n_planes == 2,
          "sent GstVideoMeta has the surface format and size");
    CHECK(sent.copy.stride[0] == W && sent.copy.stride[1] == W && sent.copy.offset[0] == 0 &&
              sent.copy.offset[1] == Y_SIZE,
          "sent GstVideoMeta has the surface pitches and offsets");
    stop(tx);
    unlink(path);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_registry_check_feature_version(gst_registry_get(), "unixfdsrc", 1, 24, 0) ||
        !gst_registry_check_feature_version(gst_registry_get(), "unixfdsink", 1, 24, 0)) {
        puts("SKIP: upstream unixfdsrc/unixfdsink (GStreamer >= 1.24) not installed");
        return 0;
    }
    {
        GstElementFactory *f = gst_element_factory_find("nvunixfdsink");
        CHECK(f != NULL, "nvunixfd plugin loads from GST_PLUGIN_PATH");
        if (!f)
            return 1;
        gst_object_unref(f);
    }
    RUN(test_device_frame_zero_copy_and_lifetime);
    RUN(test_device_formats_cross);
    RUN(test_unshareable_device_frames_refused);
    RUN(test_host_frame_with_system_surface_crosses);
    RUN(test_receiver_requires_importable_layout);
    RUN(test_connection_attempts_exhausted);
    RUN(test_abstract_socket_roundtrip);
    RUN(test_sender_restart_on_new_path);
    RUN(test_sink_basesink_properties);
    RUN(test_src_properties_and_caps);
    RUN(test_sent_frame_layout_is_the_surface);
    RUN(test_plugin_descriptor);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    puts("nvunixfd ipc contract ok");
    return 0;
}
