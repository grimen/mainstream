/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Element-level failure contract of the nvdsucx elements:
 *
 * - gst_nvdsucx_register() reports a factory GStreamer refused to register
 *   (gst_element_register is wrapped at the GStreamer boundary);
 * - an unknown property id is the standard GObject "invalid property id"
 *   warning, and addr=NULL falls back to the DS default 127.0.0.1;
 * - a sender reports ERROR for a buffer whose memory cannot be mapped
 *   (video or audio), for user SEI metadata larger than 1 MiB, and for an NVMM
 *   surface whose plane row is wider than its pitch.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "gstnvdsseimeta.h"
#include "nvbufaudio.h"
#include "gstnvdsucx.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- GStreamer boundary (linked with --wrap) ---- */
static int g_fail_register_at;
gboolean __real_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type);
gboolean __wrap_gst_element_register(GstPlugin *plugin, const gchar *name, guint rank, GType type)
{
    if (g_fail_register_at > 0 && --g_fail_register_at == 0)
        return FALSE;
    return __real_gst_element_register(plugin, name, rank, type);
}

/* GStreamer buffer calls whose results the GIR marks nullable / FALSE-able.
 * Each fault is narrowed to the call it targets: the receiver's frame
 * allocation of FAULT_LEN bytes and its write map, the sender's metadata copy,
 * and the receiver's SEI meta. */
#define FAULT_LEN 7
#define NVMM_FRAME_SIZE 48
static int g_fail_alloc, g_fail_nvmm_alloc, g_fail_write_map, g_fail_copy, g_fail_sei;
static int g_fail_surf_create, g_fail_surf_map_write, g_fail_surf_sync_dev;
GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize size, GstAllocationParams *p)
{
    if (g_fail_alloc && size == FAULT_LEN)
        return NULL;
    if (g_fail_nvmm_alloc && size == NVMM_FRAME_SIZE)
        return NULL;
    return __real_gst_buffer_new_allocate(a, size, p);
}
int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *createParams);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *createParams);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *createParams)
{
    if (g_fail_surf_create)
        return -1;
    return __real_NvBufSurfaceCreate(surf, batchSize, createParams);
}
int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_write && type == NVBUF_MAP_WRITE)
        return -1;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}
int __real_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane);
int __wrap_NvBufSurfaceSyncForDevice(NvBufSurface *surf, int index, int plane)
{
    if (g_fail_surf_sync_dev)
        return -1;
    return __real_NvBufSurfaceSyncForDevice(surf, index, plane);
}
gboolean __real_gst_buffer_map(GstBuffer *b, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *b, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *b, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_write_map && (flags & GST_MAP_WRITE) && gst_buffer_get_size(b) == FAULT_LEN)
        return FALSE;
    return __real_gst_buffer_map(b, info, flags);
}
/* gst_buffer_copy is an inline wrapper of gst_mini_object_copy. */
GstMiniObject *__real_gst_mini_object_copy(const GstMiniObject *o);
GstMiniObject *__wrap_gst_mini_object_copy(const GstMiniObject *o);
GstMiniObject *__wrap_gst_mini_object_copy(const GstMiniObject *o)
{
    return g_fail_copy && GST_IS_BUFFER(o) ? NULL : __real_gst_mini_object_copy(o);
}
GstVideoSEIMeta *__real_gst_buffer_add_video_sei_meta(GstBuffer *b);
GstVideoSEIMeta *__wrap_gst_buffer_add_video_sei_meta(GstBuffer *b);
GstVideoSEIMeta *__wrap_gst_buffer_add_video_sei_meta(GstBuffer *b)
{
    return g_fail_sei ? NULL : __real_gst_buffer_add_video_sei_meta(b);
}

static guint16 free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    guint16 port = 0;
    if (fd < 0)
        return 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static GstElement *launch(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static GstElement *launch(const char *fmt, ...)
{
    GError *err = NULL;
    va_list ap;
    gchar *desc;
    GstElement *pipe;
    va_start(ap, fmt);
    desc = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    pipe = gst_parse_launch(desc, &err);
    if (!pipe)
        fprintf(stderr, "parse '%s': %s\n", desc, err ? err->message : "?");
    g_clear_error(&err);
    g_free(desc);
    return pipe;
}

static GstMessageType wait_bus(GstElement *pipe, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    GstMessageType t = m ? GST_MESSAGE_TYPE(m) : GST_MESSAGE_UNKNOWN;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    return t;
}

static void stop(GstElement *pipe)
{
    if (!pipe)
        return;
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

/* A client sink with these properties sends one buffer to a server source. */
static void expect_sender_error(GstBuffer *buf, const char *caps, const char *props,
                                const char *what)
{
    guint16 port = free_port();
    GstElement *rx =
        launch("nvdsucxserversrc addr=127.0.0.1 port=%u %s ! fakesink sync=false", port, props);
    GstElement *tx = launch("appsrc name=up format=time caps=%s ! nvdsucxclientsink "
                            "addr=127.0.0.1 port=%u %s",
                            caps, port, props);
    GstElement *src;
    CHECK(rx && gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "receiver listens");
    CHECK(tx && gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "sender connects");
    src = tx ? gst_bin_get_by_name(GST_BIN(tx), "up") : NULL;
    if (src) {
        gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        gst_object_unref(src);
        CHECK(wait_bus(tx, 5 * GST_SECOND) == GST_MESSAGE_ERROR, what);
    }
    else
        gst_buffer_unref(buf);
    stop(tx);
    stop(rx);
}

static void test_register_failures(void)
{
    for (int n = 1; n <= 5; n++) {
        g_fail_register_at = n;
        CHECK(!gst_nvdsucx_register(NULL), "a refused factory fails gst_nvdsucx_register");
        g_fail_register_at = 0;
    }
    CHECK(gst_nvdsucx_register(NULL), "registration succeeds when GStreamer accepts it");
}

static int g_invalid_id_warnings;
static void count_warnings(const gchar *domain, GLogLevelFlags level, const gchar *message,
                           gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    if (message && strstr(message, "invalid property id"))
        g_invalid_id_warnings++;
}

static void test_properties(void)
{
    static const char *names[] = {"nvdsucxserversink", "nvdsucxclientsink", "nvdsucxserversrc",
                                  "nvdsucxclientsrc"};
    guint handler = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_warnings, NULL);
    guint handler2 = g_log_set_handler("GLib-GObject", G_LOG_LEVEL_WARNING, count_warnings, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        GObjectClass *klass;
        GParamSpec *pspec;
        GValue v = G_VALUE_INIT;
        gchar *addr = NULL;
        CHECK(e != NULL, names[i]);
        if (!e)
            continue;
        g_object_set(e, "addr", NULL, NULL);
        g_object_get(e, "addr", &addr, NULL);
        CHECK(g_strcmp0(addr, "127.0.0.1") == 0, "addr=NULL restores the DS default 127.0.0.1");
        g_free(addr);

        klass = G_OBJECT_GET_CLASS(e);
        pspec = g_object_class_find_property(klass, "port");
        g_value_init(&v, G_TYPE_UINT);
        g_invalid_id_warnings = 0;
        klass->set_property(G_OBJECT(e), 4242, &v, pspec);
        klass->get_property(G_OBJECT(e), 4242, &v, pspec);
        CHECK(g_invalid_id_warnings == 2, "unknown property id warns on set and get");
        g_value_unset(&v);

        /* set_property is reachable without GObject's range check (a subclass
         * chaining up); a zero count still means one. */
        for (guint k = 0; k < 2; k++) {
            const char *prop = k ? "num-conns" : "nvbuf-batch-size";
            guint got = 0;
            pspec = g_object_class_find_property(klass, prop);
            if (!pspec)
                continue;
            g_value_init(&v, G_TYPE_UINT);
            g_value_set_uint(&v, 0);
            klass->set_property(G_OBJECT(e), pspec->param_id, &v, pspec);
            g_value_unset(&v);
            g_object_get(e, prop, &got, NULL);
            CHECK(got == 1, "a zero count is raised to one");
        }
        gst_object_unref(e);
    }
    g_log_remove_handler(NULL, handler);
    g_log_remove_handler("GLib-GObject", handler2);
}

/* A GStreamer memory whose map always fails (an allocator stand-in). */
typedef GstAllocator FailAlloc;
typedef GstAllocatorClass FailAllocClass;
GType fail_alloc_get_type(void);
G_DEFINE_TYPE(FailAlloc, fail_alloc, GST_TYPE_ALLOCATOR)

static gpointer fail_map(GstMemory *mem, gsize maxsize, GstMapFlags flags)
{
    (void)mem;
    (void)maxsize;
    (void)flags;
    return NULL;
}

static void fail_unmap(GstMemory *mem)
{
    (void)mem;
}

static void fail_free(GstAllocator *alloc, GstMemory *mem)
{
    (void)alloc;
    g_free(mem);
}

static void fail_alloc_class_init(FailAllocClass *klass)
{
    klass->free = fail_free;
}

static void fail_alloc_init(FailAlloc *alloc)
{
    alloc->mem_type = "nvdsucx-test-unmappable";
    alloc->mem_map = fail_map;
    alloc->mem_unmap = fail_unmap;
    GST_OBJECT_FLAG_SET(alloc, GST_ALLOCATOR_FLAG_CUSTOM_ALLOC);
}

static GstBuffer *unmappable_buffer(void)
{
    static GstAllocator *alloc;
    GstMemory *mem = g_new0(GstMemory, 1);
    GstBuffer *b = gst_buffer_new();
    if (!alloc)
        alloc = g_object_new(fail_alloc_get_type(), NULL);
    gst_memory_init(mem, 0, alloc, NULL, 64, 0, 0, 64);
    gst_buffer_append_memory(b, mem);
    return b;
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

static void test_sender_rejects(void)
{
    GstBuffer *b;
    GstVideoSEIMeta *sei;
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    static guint8 pcm[4] = {1, 2, 3, 4};
    NvBufAudioParams ap;
    NvBufAudio audio;
    memset(&ap, 0, sizeof(ap));
    memset(&audio, 0, sizeof(audio));
    ap.channels = 1;
    ap.rate = 8000;
    ap.bpf = 2;
    ap.dataPtr = pcm;
    ap.dataSize = sizeof(pcm);
    audio.numFilled = 1;
    audio.batchSize = 1;
    audio.audioBuffers = &ap;

    expect_sender_error(unmappable_buffer(), "video/x-raw", "",
                        "a video buffer whose memory cannot be mapped is an ERROR");
    expect_sender_error(unmappable_buffer(), "audio/x-raw", "buf-type=audio",
                        "an audio buffer whose memory cannot be mapped is an ERROR");

    b = gst_buffer_new_memdup("abc", 3);
    sei = gst_buffer_add_video_sei_meta(b);
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = (1u << 20) + 1;
    sei->sei_metadata_ptr = g_malloc0(sei->sei_metadata_size);
    expect_sender_error(b, "video/x-raw", "", "user SEI metadata above 1 MiB is an ERROR");

    b = gst_buffer_new_memdup(&audio, sizeof(audio));
    sei = gst_buffer_add_video_sei_meta(b);
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = (1u << 20) + 1;
    sei->sei_metadata_ptr = g_malloc0(sei->sei_metadata_size);
    expect_sender_error(b, "audio/x-raw", "buf-type=audio",
                        "an audio batch with user SEI metadata above 1 MiB is an ERROR");

    /* DeepStream batch metadata travels as SEI user metadata under the same
     * 1 MiB cap; 8000 objects serialize to more than that. */
    b = gst_buffer_new_memdup("abc", 3);
    {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        for (int i = 0; i < 8000; i++)
            nvds_add_obj_meta_to_frame(frame, nvds_acquire_obj_meta_from_pool(batch), NULL);
        gst_buffer_add_nvds_meta(b, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    }
    expect_sender_error(b, "video/x-raw", "",
                        "batch metadata serializing to more than 1 MiB is an ERROR");

    p.width = 8;
    p.height = 4;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0 && s, "host NV12 surface");
    if (s) {
        s->numFilled = 1;
        s->surfaceList[0].planeParams.pitch[0] = 4; /* narrower than the 8-byte row */
        b = gst_buffer_new_allocate(NULL, 16, NULL);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                  g_quark_from_static_string("nvbufsurface"), s, surface_free);
        expect_sender_error(b, "video/x-raw(memory:NVMM)", "",
                            "a surface plane wider than its pitch is an ERROR");
    }
}

/* The receiver reports ERROR when it cannot build the frame it received. */
static void expect_receiver_error(GstBuffer *buf, int *fault, const char *what)
{
    guint16 port = free_port();
    GstElement *rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink sync=false", port);
    GstElement *tx = launch("appsrc name=up format=time caps=video/x-raw ! nvdsucxclientsink "
                            "addr=127.0.0.1 port=%u",
                            port);
    GstElement *src;
    CHECK(rx && gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "receiver listens");
    CHECK(tx && gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "sender connects");
    *fault = 1;
    src = tx ? gst_bin_get_by_name(GST_BIN(tx), "up") : NULL;
    if (src) {
        gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        gst_object_unref(src);
        CHECK(wait_bus(rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR, what);
    }
    else
        gst_buffer_unref(buf);
    *fault = 0;
    stop(tx);
    stop(rx);
}

static void expect_nvmm_receiver_error(int *fault, const char *what)
{
    guint16 port = free_port();
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *surf = NULL;
    GstBuffer *buf;
    GstElement *rx = launch("nvdsucxserversrc addr=127.0.0.1 port=%u ! fakesink sync=false", port);
    GstElement *tx = launch("appsrc name=up format=time "
                            "caps=video/x-raw(memory:NVMM),format=NV12,width=8,height=4 ! "
                            "nvdsucxclientsink addr=127.0.0.1 port=%u",
                            port);
    GstElement *src;
    p.width = 8;
    p.height = 4;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&surf, 1, &p) == 0 && surf, "sender host NV12 surface");
    if (!surf) {
        stop(tx);
        stop(rx);
        return;
    }
    surf->numFilled = 1;
    buf = gst_buffer_new_memdup("0123456789abcdef", 16);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, surface_free);
    CHECK(rx && gst_element_set_state(rx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "receiver listens");
    CHECK(tx && gst_element_set_state(tx, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "sender connects");
    *fault = 1;
    src = tx ? gst_bin_get_by_name(GST_BIN(tx), "up") : NULL;
    if (src) {
        gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        gst_object_unref(src);
        CHECK(wait_bus(rx, 5 * GST_SECOND) == GST_MESSAGE_ERROR, what);
    }
    else
        gst_buffer_unref(buf);
    *fault = 0;
    stop(tx);
    stop(rx);
}

static void test_buffer_call_failures(void)
{
    GstBuffer *b;
    GstVideoSEIMeta *sei;
    expect_receiver_error(gst_buffer_new_memdup("1234567", FAULT_LEN), &g_fail_alloc,
                          "a frame buffer that cannot be allocated is an ERROR");
    expect_receiver_error(gst_buffer_new_memdup("1234567", FAULT_LEN), &g_fail_write_map,
                          "a frame buffer that cannot be mapped is an ERROR");
    expect_nvmm_receiver_error(&g_fail_surf_create,
                               "an NVMM surface that cannot be created is an ERROR");
    expect_nvmm_receiver_error(&g_fail_nvmm_alloc,
                               "an NVMM frame buffer that cannot be allocated is an ERROR");
    expect_nvmm_receiver_error(&g_fail_surf_map_write,
                               "an NVMM surface that cannot be mapped is an ERROR");
    expect_nvmm_receiver_error(&g_fail_surf_sync_dev,
                               "an NVMM surface that cannot sync to device is an ERROR");
    b = gst_buffer_new_memdup("abc", 3);
    sei = gst_buffer_add_video_sei_meta(b);
    sei->sei_metadata_type = (guint)GST_USER_SEI_META;
    sei->sei_metadata_size = 4;
    sei->sei_metadata_ptr = g_memdup2("sei", 4);
    expect_receiver_error(b, &g_fail_sei, "SEI metadata that cannot be attached is an ERROR");

    b = gst_buffer_new_memdup("abc", 3);
    gst_buffer_add_nvds_meta(b, nvds_create_batch_meta(1), NULL, nvds_batch_meta_copy_func,
                             nvds_batch_meta_release_func);
    g_fail_copy = 1;
    expect_sender_error(b, "video/x-raw", "",
                        "batch metadata that cannot be copied for serializing is an ERROR");
    {
        NvBufSurfaceCreateParams p = {0};
        NvBufSurface *surf = NULL;
        p.width = 8;
        p.height = 4;
        p.layout = NVBUF_LAYOUT_PITCH;
        p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        p.memType = NVBUF_MEM_SYSTEM;
        CHECK(NvBufSurfaceCreate(&surf, 1, &p) == 0 && surf, "host NV12 surface");
        if (surf) {
            surf->numFilled = 1;
            b = gst_buffer_new_memdup("0123456789abcdef", 16);
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                      g_quark_from_static_string("nvbufsurface"), surf,
                                      surface_free);
            gst_buffer_add_nvds_meta(b, nvds_create_batch_meta(1), NULL, nvds_batch_meta_copy_func,
                                     nvds_batch_meta_release_func);
            expect_sender_error(b, "video/x-raw(memory:NVMM)", "",
                                "NVMM batch metadata that cannot be copied is an ERROR");
        }
    }
    g_fail_copy = 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_register_failures();
    test_properties();
    test_sender_rejects();
    test_buffer_call_failures();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    puts("nvdsucx_faults: all checks passed");
    return 0;
}
