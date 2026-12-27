/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvunixfdsrc / nvunixfdsink around the GStreamer elements they wrap.
 *
 * Contract sources:
 *  - DS 9.1 Gst-nvunixfd page: nvunixfdsink sends the NvBufSurface of a
 *    non-batched buffer; nvunixfdsrc creates a new NvBufSurface from the
 *    received data; socket-path / socket-type / connection-attempts.
 *  - The element header comment (gstnvunixfd.c): the elements wrap the OSS
 *    unixfdsrc / unixfdsink and fall back to shmsrc / shmsink.
 *  - GObject: an unknown property id is reported with a warning.
 *  - GStreamer: a bin whose child cannot change state fails that state
 *    change; GstVideoMeta describes a buffer's plane layout.
 *
 * The wrapped elements are replaced through the registry with stand-ins: a
 * factory that is missing, an element without the pad to proxy, a child that
 * fails a state change, and appsrc in place of unixfdsrc so the received
 * buffers can be chosen. No GPU, VA or HIP device is involved or faked.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvunixfd.h"
#include "nvbuf_fdmap.h"
#include "nvbufsurface.h"

/* Library stand-ins, linked with --wrap:
 *  - gst_dmabuf_allocator_alloc is documented nullable; it can be made to
 *    return NULL.
 *  - gst_buffer_copy_into can be made to also carry GstVideoMeta, as a
 *    GStreamer that copies memory-tagged metas would. */
GstMemory *__real_gst_dmabuf_allocator_alloc(GstAllocator *allocator, gint fd, gsize size);
gboolean __real_gst_buffer_copy_into(GstBuffer *dest, GstBuffer *src, GstBufferCopyFlags flags,
                                     gsize offset, gsize size);
static gboolean g_no_dmabuf_memory;
static gboolean g_copy_video_meta;

GstMemory *__wrap_gst_dmabuf_allocator_alloc(GstAllocator *allocator, gint fd, gsize size)
{
    if (g_no_dmabuf_memory)
        return NULL;
    return __real_gst_dmabuf_allocator_alloc(allocator, fd, size);
}

gboolean __wrap_gst_buffer_copy_into(GstBuffer *dest, GstBuffer *src, GstBufferCopyFlags flags,
                                     gsize offset, gsize size)
{
    gboolean ok = __real_gst_buffer_copy_into(dest, src, flags, offset, size);
    GstVideoMeta *m = g_copy_video_meta ? gst_buffer_get_video_meta(src) : NULL;
    if (ok && m && !gst_buffer_get_video_meta(dest))
        gst_buffer_add_video_meta_full(dest, m->flags, m->format, m->width, m->height, m->n_planes,
                                       m->offset, m->stride);
    return ok;
}

/*  - gst_buffer_add_custom_meta is documented nullable (a name that is not
 *    a registered custom meta); it can be made to return NULL.
 *  - nvbuf_fdmap_import / nvbuf_fdmap_destroy (nvbuf_fdmap.h) can be made to
 *    accept any DMA-BUF and record the layout hint they were given, so the
 *    layout nvunixfdsrc chose is observable without a device. */
GstCustomMeta *__real_gst_buffer_add_custom_meta(GstBuffer *buffer, const gchar *name);
int __real_nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out);
void __real_nvbuf_fdmap_destroy(NvBufSurface *surf);
static gboolean g_no_custom_meta;
static gboolean g_accept_import;
static NvBufSurfaceMapParams g_import_hint;
static guint g_n_imports;
static GHashTable *g_accepted_surfaces;

GstCustomMeta *__wrap_gst_buffer_add_custom_meta(GstBuffer *buffer, const gchar *name)
{
    if (g_no_custom_meta)
        return NULL;
    return __real_gst_buffer_add_custom_meta(buffer, name);
}

int __wrap_nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    if (!g_accept_import)
        return __real_nvbuf_fdmap_import(dmabuf_fd, hint, out);
    g_import_hint = *hint;
    g_n_imports++;
    *out = g_new0(NvBufSurface, 1);
    if (!g_accepted_surfaces)
        g_accepted_surfaces = g_hash_table_new(NULL, NULL);
    g_hash_table_add(g_accepted_surfaces, *out);
    return 0;
}

void __wrap_nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    if (g_accepted_surfaces && g_hash_table_remove(g_accepted_surfaces, surf))
        g_free(surf);
    else
        __real_nvbuf_fdmap_destroy(surf);
}

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- stand-in elements ---- */

/* An element with no pads at all: nothing to proxy. */
typedef GstElement NoPads;
typedef GstElementClass NoPadsClass;
G_DEFINE_TYPE(NoPads, no_pads, GST_TYPE_ELEMENT)
static void no_pads_class_init(NoPadsClass *k)
{
    gst_element_class_set_static_metadata(k, "no pads", "Testing", "stand-in", "tests");
}
static void no_pads_init(NoPads *e)
{
    (void)e;
}

/* A child that refuses one state transition. */
static GstStateChange g_refused;
typedef GstElement Refuser;
typedef GstElementClass RefuserClass;
G_DEFINE_TYPE(Refuser, refuser, GST_TYPE_ELEMENT)
static GstStateChangeReturn refuser_change_state(GstElement *e, GstStateChange t)
{
    if (t == g_refused)
        return GST_STATE_CHANGE_FAILURE;
    return GST_ELEMENT_CLASS(refuser_parent_class)->change_state(e, t);
}
static void refuser_class_init(RefuserClass *k)
{
    k->change_state = refuser_change_state;
    gst_element_class_set_static_metadata(k, "refuser", "Testing", "stand-in", "tests");
}
static void refuser_init(Refuser *e)
{
    (void)e;
}

/* unixfdsink as of GStreamer 1.26: a sink pad and min-memory-size. */
static GstStaticPadTemplate g_any_sink =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
typedef struct {
    GstElement parent;
    gint64 min_memory_size;
} MinMemSink;
typedef GstElementClass MinMemSinkClass;
G_DEFINE_TYPE(MinMemSink, min_mem_sink, GST_TYPE_ELEMENT)
static void min_mem_sink_set(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    (void)id;
    (void)p;
    ((MinMemSink *)o)->min_memory_size = g_value_get_int64(v);
}
static void min_mem_sink_get(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    (void)id;
    (void)p;
    g_value_set_int64(v, ((MinMemSink *)o)->min_memory_size);
}
static void min_mem_sink_class_init(MinMemSinkClass *k)
{
    G_OBJECT_CLASS(k)->set_property = min_mem_sink_set;
    G_OBJECT_CLASS(k)->get_property = min_mem_sink_get;
    g_object_class_install_property(
        G_OBJECT_CLASS(k), 1,
        g_param_spec_int64("min-memory-size", "", "", -1, G_MAXINT64, 0, G_PARAM_READWRITE));
    gst_element_class_add_static_pad_template(k, &g_any_sink);
    gst_element_class_set_static_metadata(k, "unixfdsink 1.26", "Sink", "stand-in", "tests");
}
static void min_mem_sink_init(MinMemSink *e)
{
    gst_element_add_pad(GST_ELEMENT(e), gst_pad_new_from_static_template(&g_any_sink, "sink"));
}

/* ---- registry ---- */

static GstPluginFeature *g_saved[8];
static guint g_n_saved;

static void hide_factory(const char *name)
{
    GstRegistry *r = gst_registry_get();
    GstPluginFeature *f = gst_registry_lookup_feature(r, name);
    if (!f)
        return;
    gst_registry_remove_feature(r, f);
    g_saved[g_n_saved++] = f;
}

static void restore_factories(void)
{
    GstRegistry *r = gst_registry_get();
    while (g_n_saved) {
        GstPluginFeature *f = g_saved[--g_n_saved];
        GstPluginFeature *standin = gst_registry_lookup_feature(r, GST_OBJECT_NAME(f));
        if (standin) {
            gst_registry_remove_feature(r, standin);
            gst_object_unref(standin);
        }
        gst_registry_add_feature(r, f);
    }
}

static void standin(const char *name, GType type)
{
    hide_factory(name);
    CHECK(gst_element_register(NULL, name, GST_RANK_PRIMARY + 1, type), name);
}

static gboolean have(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (f)
        gst_object_unref(f);
    return f != NULL;
}

/* The element the wrapper created inside itself (its only child). */
static GstElement *inner_child(GstElement *bin)
{
    GstElement *found = NULL;
    GList *l;
    GST_OBJECT_LOCK(bin);
    for (l = GST_BIN_CHILDREN(bin); l; l = l->next)
        if (!G_TYPE_CHECK_INSTANCE_TYPE(l->data, refuser_get_type()))
            found = gst_object_ref(l->data);
    GST_OBJECT_UNLOCK(bin);
    return found;
}

static const char *inner_factory(GstElement *bin)
{
    GstElement *e = inner_child(bin);
    const char *name = NULL;
    if (e) {
        GstElementFactory *f = gst_element_get_factory(e);
        name = f ? GST_OBJECT_NAME(f) : NULL;
        gst_object_unref(e);
    }
    return name;
}

/* GStreamer 1.24 unixfdsink can hang in READY->NULL when it stops before its
 * socket thread's main loop runs. Give the thread time to start before a
 * started unixfdsink is stopped. */
static void let_listener_start(void)
{
    g_usleep(100 * 1000);
}

static gchar *socket_path(const char *tag)
{
    return g_strdup_printf("/tmp/nvunixfd-standin-%s-%d", tag, (int)getpid());
}

/* ---- 1. fallback to the shared-memory elements ---- */

static void test_sink_falls_back_to_shmsink(void)
{
    puts("sink falls back to shmsink");
    if (!have("shmsink")) {
        printf("SKIP-CASE shmsink not installed\n");
        return;
    }
    gchar *first = socket_path("shm-first"), *second = socket_path("shm-second");
    hide_factory("unixfdsink");
    GstElement *pipe = gst_parse_launch("videotestsrc is-live=true ! nvunixfdsink name=u", NULL);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "u");
    g_object_set(sink, "socket-path", first, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "nvunixfdsink reaches READY on shmsink");
    CHECK(g_strcmp0(inner_factory(sink), "shmsink") == 0, "without unixfdsink, shmsink is wrapped");
    CHECK(g_file_test(first, G_FILE_TEST_EXISTS), "shmsink listens on socket-path in READY");
    /* A path set while listening is kept and used from the next start. */
    g_object_set(sink, "socket-path", second, NULL);
    gst_element_set_state(pipe, GST_STATE_NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "restart on shmsink");
    CHECK(g_file_test(second, G_FILE_TEST_EXISTS), "socket-path set in READY is used next");
    CHECK(!g_file_test(first, G_FILE_TEST_EXISTS), "the earlier socket is gone");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipe);
    restore_factories();
    unlink(first);
    unlink(second);
    g_free(first);
    g_free(second);
}

/* unixfdsink listens from READY; properties set then are kept for the next
 * start. */
static void test_sink_properties_in_ready(void)
{
    puts("sink properties in ready");
    gchar *path = socket_path("ready");
    GstElement *sink = gst_element_factory_make("nvunixfdsink", NULL);
    g_object_set(sink, "socket-path", path, NULL);
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "nvunixfdsink READY");
    gchar *other = socket_path("ready-other");
    let_listener_start();
    g_object_set(sink, "socket-type", 2 /* G_UNIX_SOCKET_ADDRESS_PATH */, "socket-path", other,
                 NULL);
    gchar *got = NULL;
    gint type = -1;
    g_object_get(sink, "socket-path", &got, "socket-type", &type, NULL);
    CHECK(g_strcmp0(got, other) == 0 && type == 2, "socket properties set in READY read back");
    g_free(got);
    gst_element_set_state(sink, GST_STATE_NULL);
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "restart after a READY property change");
    CHECK(g_file_test(other, G_FILE_TEST_EXISTS), "restart listens on the new socket-path");
    let_listener_start();
    gst_element_set_state(sink, GST_STATE_NULL);
    gst_object_unref(sink);
    unlink(path);
    unlink(other);
    g_free(path);
    g_free(other);
}

/* A wrapped element without the pad to proxy is skipped for the next one. */
static void test_element_without_pad_is_skipped(void)
{
    puts("element without pad is skipped");
    standin("unixfdsink", no_pads_get_type());
    standin("unixfdsrc", no_pads_get_type());
    GstElement *sink = gst_element_factory_make("nvunixfdsink", NULL);
    GstElement *src = gst_element_factory_make("nvunixfdsrc", NULL);
    gchar *path = socket_path("nopad");
    g_object_set(sink, "socket-path", path, NULL);
    if (have("shmsink")) {
        CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
              "sink skips an element without a sink pad");
        CHECK(g_strcmp0(inner_factory(sink), "shmsink") == 0, "sink falls back to shmsink");
    }
    else {
        CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
              "sink without a usable element fails READY");
    }
    if (have("shmsrc")) {
        CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
              "src skips an element without a src pad");
        CHECK(g_strcmp0(inner_factory(src), "shmsrc") == 0, "src falls back to shmsrc");
    }
    else {
        CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
              "src without a usable element fails READY");
    }
    gst_element_set_state(sink, GST_STATE_NULL);
    gst_element_set_state(src, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(src);
    restore_factories();
    unlink(path);
    g_free(path);
}

/* GStreamer 1.26 unixfdsink can copy small buffers into its own shared
 * memory (min-memory-size). nvunixfdsink sends device frames as their own
 * DMA-BUF, so it turns that copy off wherever the property exists. */
static void test_sink_disables_shm_copy(void)
{
    puts("sink disables shm copy");
    standin("unixfdsink", min_mem_sink_get_type());
    GstElement *sink = gst_element_factory_make("nvunixfdsink", NULL);
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "nvunixfdsink READY on a 1.26-style unixfdsink");
    GstElement *inner = inner_child(sink);
    gint64 min = 0;
    if (inner) {
        g_object_get(inner, "min-memory-size", &min, NULL);
        gst_object_unref(inner);
    }
    CHECK(min == -1, "min-memory-size is set to -1 (never copy)");
    gst_element_set_state(sink, GST_STATE_NULL);
    gst_object_unref(sink);
    restore_factories();
}

/* With neither the unixfd nor the shm element installed there is nothing to
 * wrap: READY fails. */
static void test_no_element_to_wrap(void)
{
    puts("no element to wrap");
    hide_factory("unixfdsink");
    hide_factory("shmsink");
    hide_factory("unixfdsrc");
    hide_factory("shmsrc");
    GstElement *sink = gst_element_factory_make("nvunixfdsink", NULL);
    GstElement *src = gst_element_factory_make("nvunixfdsrc", NULL);
    CHECK(gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "sink with nothing to wrap fails READY");
    CHECK(gst_element_set_state(src, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "src with nothing to wrap fails READY");
    gst_object_unref(sink);
    gst_object_unref(src);
    restore_factories();
}

/* GstBin: an application may add its own children. One whose name the
 * wrapped element would take makes the wrap impossible: READY fails, the bin
 * and the application's child stay intact. */
static void check_name_clash(const char *factory)
{
    GstElement *bin = gst_element_factory_make(factory, NULL);
    gchar *path = socket_path("clash");
    g_object_set(bin, "socket-path", path, NULL);
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, factory);
    GstElement *inner = inner_child(bin);
    gchar *name = inner ? gst_element_get_name(inner) : NULL;
    if (inner)
        gst_object_unref(inner);
    let_listener_start();
    gst_element_set_state(bin, GST_STATE_NULL);
    unlink(path);
    CHECK(name != NULL, "wrapped element is a child of the bin");
    if (!name) {
        gst_object_unref(bin);
        g_free(path);
        return;
    }
    GstElement *mine = gst_element_factory_make("identity", name);
    gst_object_ref(mine);
    CHECK(gst_bin_add(GST_BIN(bin), mine), "application child added");
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "a name clash with the wrapped element fails READY");
    CHECK(GST_OBJECT_PARENT(mine) == GST_OBJECT(bin), "application child is kept");
    CHECK(GST_OBJECT_REFCOUNT_VALUE(mine) == 2, "application child reference count unchanged");
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
    gst_object_unref(mine);
    unlink(path);
    g_free(path);
    g_free(name);
}

static void test_name_clash(void)
{
    puts("name clash");
    check_name_clash("nvunixfdsink");
    check_name_clash("nvunixfdsrc");
}

/* ---- 2. state changes refused by another child ---- */

/* NULL->READY refused by a sibling: the bin stays in NULL and reaches READY
 * once the sibling is gone. */
static void check_retry_after_refused_ready(const char *factory, const char *hidden)
{
    printf("retry after refused READY: %s\n", factory);
    if (hidden)
        hide_factory(hidden);
    GstElement *bin = gst_element_factory_make(factory, NULL);
    gchar *path = socket_path("retry");
    g_object_set(bin, "socket-path", path, NULL);
    GstElement *refuser = g_object_new(refuser_get_type(), NULL);
    g_refused = GST_STATE_CHANGE_NULL_TO_READY;
    gst_object_ref(refuser);
    gst_bin_add(GST_BIN(bin), refuser);
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE,
          "a refusing child fails READY");
    gst_bin_remove(GST_BIN(bin), refuser);
    gst_object_unref(refuser);
    CHECK(gst_element_set_state(bin, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS,
          "READY succeeds once the refusing child is gone");
    GstElement *inner = inner_child(bin);
    CHECK(inner != NULL, "a wrapped element after the retry");
    if (inner)
        gst_object_unref(inner);
    let_listener_start();
    gst_element_set_state(bin, GST_STATE_NULL);
    gst_object_unref(bin);
    restore_factories();
    unlink(path);
    g_free(path);
}

/* nvunixfdsrc waits for an absent socket in PAUSED. If the bin cannot reach
 * PAUSED, no wait is left running: connection-attempts never expires into a
 * not-found error afterwards. */
static void test_src_failed_pause_leaves_no_wait(void)
{
    puts("src failed pause leaves no wait");
    gchar *path = socket_path("absent");
    GstElement *pipe = gst_pipeline_new(NULL);
    GstElement *src = gst_element_factory_make("nvunixfdsrc", NULL);
    g_object_set(src, "socket-path", path, "connection-attempts", 1, "connection-interval",
                 G_GUINT64_CONSTANT(10000), NULL);
    gst_bin_add(GST_BIN(pipe), src);
    GstElement *refuser = g_object_new(refuser_get_type(), NULL);
    g_refused = GST_STATE_CHANGE_READY_TO_PAUSED;
    gst_bin_add(GST_BIN(src), refuser);
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) == GST_STATE_CHANGE_SUCCESS, "src READY");
    CHECK(gst_element_set_state(src, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE,
          "a refusing child fails PAUSED");
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, 300 * GST_MSECOND, GST_MESSAGE_ERROR);
    CHECK(m == NULL, "no socket wait outlives the failed state change");
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    CHECK(gst_element_set_state(pipe, GST_STATE_NULL) == GST_STATE_CHANGE_SUCCESS, "back to NULL");
    gst_object_unref(pipe);
    g_free(path);
}

/* ---- 3. unknown property ids ---- */

static int g_invalid_warnings;

static void count_invalid(const gchar *domain, GLogLevelFlags level, const gchar *message,
                          gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    if (strstr(message, "invalid") && strstr(message, "property"))
        g_invalid_warnings++;
}

static void check_invalid_property_id(const char *factory)
{
    GstElement *e = gst_element_factory_make(factory, NULL);
    GObjectClass *k = G_OBJECT_GET_CLASS(e);
    GParamSpec *pspec = g_object_class_find_property(k, "gpu-id");
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 7);
    /* The warning is logged in the element's own (default) log domain. */
    guint handler = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_invalid, NULL);
    g_invalid_warnings = 0;
    k->set_property(G_OBJECT(e), 999, &v, pspec);
    k->get_property(G_OBJECT(e), 999, &v, pspec);
    g_log_remove_handler(NULL, handler);
    CHECK(g_invalid_warnings == 2, "unknown property ids are reported for set and get");
    CHECK(g_value_get_uint(&v) == 7, "get with an unknown id leaves the value alone");
    guint gpu = 9;
    g_object_get(e, "gpu-id", &gpu, NULL);
    CHECK(gpu == 0, "set with an unknown id changes no property");
    g_value_unset(&v);
    gst_object_unref(e);
}

static void test_invalid_property_ids(void)
{
    puts("invalid property ids");
    check_invalid_property_id("nvunixfdsink");
    check_invalid_property_id("nvunixfdsrc");
}

/* ---- 4. what nvunixfdsrc does with received buffers ---- */

static int memfd_of(gsize size)
{
    int fd = memfd_create("nvunixfd-standin", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

typedef struct {
    GstElement *pipe;
    GstAppSrc *in;
    GstAppSink *out;
} RxPipe;

static void rx_stop(RxPipe *p)
{
    gst_element_set_state(p->pipe, GST_STATE_NULL);
    if (p->in)
        gst_object_unref(p->in);
    gst_object_unref(p->out);
    gst_object_unref(p->pipe);
    restore_factories();
}

/* nvunixfdsrc with appsrc standing in for unixfdsrc, so the test chooses what
 * "arrives over the socket". */
static gboolean rx_start(RxPipe *p, const char *caps)
{
    standin("unixfdsrc", gst_app_src_get_type());
    p->pipe = gst_parse_launch("nvunixfdsrc name=u ! appsink name=s sync=false", NULL);
    GstElement *u = gst_bin_get_by_name(GST_BIN(p->pipe), "u");
    p->out = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(p->pipe), "s"));
    gst_element_set_state(p->pipe, GST_STATE_READY);
    GstElement *inner = inner_child(u);
    p->in = inner && GST_IS_APP_SRC(inner) ? GST_APP_SRC(inner) : NULL;
    gst_object_unref(u);
    if (!p->in) {
        if (inner)
            gst_object_unref(inner);
        CHECK(FALSE, "appsrc stands in for unixfdsrc");
        rx_stop(p);
        return FALSE;
    }
    GstCaps *c = gst_caps_from_string(caps);
    g_object_set(p->in, "format", GST_FORMAT_TIME, "caps", c, NULL);
    gst_caps_unref(c);
    gst_element_set_state(p->pipe, GST_STATE_PLAYING);
    return TRUE;
}

static GstMessage *rx_error(RxPipe *p)
{
    GstBus *bus = gst_element_get_bus(p->pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, 2 * GST_SECOND, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    return m;
}

#define NV12_64x48 "video/x-raw,format=NV12,width=64,height=48,framerate=10/1"

/* A received buffer that is not a single DMA-BUF is passed on unchanged. */
static void test_rx_multi_memory_passes_through(void)
{
    puts("rx multi memory passes through");
    RxPipe p;
    if (!rx_start(&p, NV12_64x48))
        return;
    GstBuffer *b = gst_buffer_new();
    gst_buffer_append_memory(b, gst_allocator_alloc(NULL, 64 * 48, NULL));
    gst_buffer_append_memory(b, gst_allocator_alloc(NULL, 64 * 24, NULL));
    GST_BUFFER_PTS(b) = 0;
    gst_app_src_push_buffer(p.in, b);
    GstSample *s = gst_app_sink_try_pull_sample(p.out, 2 * GST_SECOND);
    CHECK(s != NULL, "multi-memory buffer passes through");
    if (s) {
        GstBuffer *rb = gst_sample_get_buffer(s);
        CHECK(gst_buffer_n_memory(rb) == 2, "both memories kept");
        CHECK(gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(rb),
                                        g_quark_from_static_string("nvbufsurface")) == NULL,
              "no surface invented for it");
        gst_sample_unref(s);
    }
    rx_stop(&p);
}

/* An empty DMA-BUF cannot hold a frame: resource error, no frame. */
static void test_rx_empty_dmabuf_refused(void)
{
    puts("rx empty dmabuf refused");
    RxPipe p;
    if (!rx_start(&p, NV12_64x48))
        return;
    int fd = memfd_of(4096);
    GstAllocator *alloc = gst_dmabuf_allocator_new();
    GstBuffer *b = gst_buffer_new();
    gst_buffer_append_memory(b, gst_dmabuf_allocator_alloc(alloc, fd, 0));
    gst_object_unref(alloc);
    GST_BUFFER_PTS(b) = 0;
    gst_app_src_push_buffer(p.in, b);
    GstMessage *m = rx_error(&p);
    GError *err = NULL;
    if (m)
        gst_message_parse_error(m, &err, NULL);
    CHECK(err && err->domain == GST_RESOURCE_ERROR && err->code == GST_RESOURCE_ERROR_FAILED,
          "empty DMA-BUF is a resource error");
    g_clear_error(&err);
    if (m)
        gst_message_unref(m);
    GstSample *s = gst_app_sink_try_pull_sample(p.out, 100 * GST_MSECOND);
    CHECK(s == NULL, "no frame for an empty DMA-BUF");
    if (s)
        gst_sample_unref(s);
    rx_stop(&p);
}

/* A DMA-BUF that carries GstVideoMeta (what GStreamer 1.26 unixfdsrc
 * delivers) is described by that meta, not by the caps: with caps that are
 * not video at all it still gets as far as the device import. A memfd is not
 * device memory, so where the import refuses it the error is a resource
 * error, never a format error. */
static void test_rx_video_meta_layout(void)
{
    puts("rx video meta layout");
    RxPipe p;
    if (!rx_start(&p, "application/x-nvunixfd-test"))
        return;
    gsize size = 64 * 48 * 3 / 2;
    int fd = memfd_of(size);
    GstAllocator *alloc = gst_dmabuf_allocator_new();
    GstBuffer *b = gst_buffer_new();
    gst_buffer_append_memory(b, gst_dmabuf_allocator_alloc(alloc, fd, size));
    gst_object_unref(alloc);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, 64 * 48};
    gint strides[GST_VIDEO_MAX_PLANES] = {64, 64};
    gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 64, 48, 2,
                                   offsets, strides);
    GST_BUFFER_PTS(b) = 0;
    gst_app_src_push_buffer(p.in, b);
    GstSample *s = gst_app_sink_try_pull_sample(p.out, 2 * GST_SECOND);
    if (s) {
        CHECK(gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(gst_sample_get_buffer(s)),
                                        g_quark_from_static_string("nvbufsurface")) != NULL,
              "a frame that crosses carries the imported surface");
        gst_sample_unref(s);
    }
    else {
        GstMessage *m = rx_error(&p);
        GError *err = NULL;
        if (m)
            gst_message_parse_error(m, &err, NULL);
        CHECK(err && err->domain == GST_RESOURCE_ERROR, "layout from GstVideoMeta is accepted");
        g_clear_error(&err);
        if (m)
            gst_message_unref(m);
    }
    rx_stop(&p);
}

/* ---- 5. what nvunixfdsink sends for a device frame ---- */

#define FW 64
#define FH 48
#define FRAME_BYTES (FW * FH * 3 / 2)

typedef struct {
    NvBufSurface surf;
    NvBufSurfaceParams params;
    int fd;
} DeviceFrame;

static void device_frame_free(gpointer data)
{
    DeviceFrame *f = data;
    close(f->fd);
    g_free(f);
}

/* One frame in one DMA-BUF, described by nvbufsurface.h planeParams.
 * The fd is a memfd: the element only sees an fd and a layout. */
static GstBuffer *device_frame_buffer_layout(NvBufSurfaceColorFormat format, guint n_planes,
                                             const guint *pitches, const guint *offsets, guint size)
{
    DeviceFrame *f = g_new0(DeviceFrame, 1);
    f->fd = memfd_of(size);
    f->surf.batchSize = 1;
    f->surf.numFilled = 1;
    f->surf.memType = NVBUF_MEM_CUDA_DEVICE;
    f->surf.surfaceList = &f->params;
    f->params.width = FW;
    f->params.height = FH;
    f->params.pitch = pitches[0];
    f->params.colorFormat = format;
    f->params.layout = NVBUF_LAYOUT_PITCH;
    f->params.bufferDesc = (guint64)f->fd;
    f->params.dataSize = size;
    f->params.planeParams.num_planes = n_planes;
    for (guint i = 0; i < n_planes; i++) {
        guint end = i + 1 < n_planes ? offsets[i + 1] : size;
        f->params.planeParams.width[i] = i ? FW / 2 : FW;
        f->params.planeParams.height[i] = i ? FH / 2 : FH;
        f->params.planeParams.pitch[i] = pitches[i];
        f->params.planeParams.offset[i] = offsets[i];
        f->params.planeParams.psize[i] = end - offsets[i];
        f->params.planeParams.bytesPerPix[i] = format == NVBUF_COLOR_FORMAT_RGBA ? 4 : i + 1;
    }
    GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
    GST_BUFFER_PTS(b) = 0;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b), g_quark_from_static_string("nvbufsurface"),
                              &f->surf, device_frame_free);
    return b;
}

/* A tightly packed NV12 frame. */
static GstBuffer *device_frame_buffer(void)
{
    static const guint pitches[] = {FW, FW};
    static const guint offsets[] = {0, FW * FH};
    return device_frame_buffer_layout(NVBUF_COLOR_FORMAT_NV12, 2, pitches, offsets, FRAME_BYTES);
}

typedef struct {
    gboolean seen;
    guint n_video_meta;
    GstVideoMeta meta;
    GstBuffer *buffer;
} Sent;

static GstPadProbeReturn capture_sent(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    Sent *sent = data;
    gpointer state = NULL;
    GstMeta *m;
    (void)pad;
    while ((m = gst_buffer_iterate_meta_filtered(GST_PAD_PROBE_INFO_BUFFER(info), &state,
                                                 GST_VIDEO_META_API_TYPE))) {
        sent->n_video_meta++;
        sent->meta = *(GstVideoMeta *)m;
    }
    if (!sent->buffer)
        sent->buffer = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    __atomic_store_n(&sent->seen, TRUE, __ATOMIC_RELEASE);
    return GST_PAD_PROBE_OK;
}

typedef struct {
    GstElement *pipe;
    GstElement *sink;
    gchar *path;
} TxPipe;

static void tx_start_format(TxPipe *t, const char *format)
{
    t->path = socket_path("tx");
    gchar *desc = g_strdup_printf("appsrc name=a format=time caps=\"video/x-raw(memory:NVMM),"
                                  "format=%s,width=64,height=48,framerate=10/1\" ! "
                                  "nvunixfdsink name=u sync=false socket-path=%s",
                                  format, t->path);
    t->pipe = gst_parse_launch(desc, NULL);
    g_free(desc);
    t->sink = gst_bin_get_by_name(GST_BIN(t->pipe), "u");
    gst_element_set_state(t->pipe, GST_STATE_PLAYING);
    let_listener_start();
}

static void tx_start(TxPipe *t)
{
    tx_start_format(t, "NV12");
}

static void tx_push(TxPipe *t, GstBuffer *b)
{
    GstElement *a = gst_bin_get_by_name(GST_BIN(t->pipe), "a");
    gst_app_src_push_buffer(GST_APP_SRC(a), b);
    gst_object_unref(a);
}

static void tx_stop(TxPipe *t)
{
    gst_element_set_state(t->pipe, GST_STATE_NULL);
    gst_object_unref(t->sink);
    gst_object_unref(t->pipe);
    unlink(t->path);
    g_free(t->path);
}

/* When the DMA-BUF cannot be wrapped as GstMemory the frame is not sent:
 * a resource error, and the element keeps running. */
static void test_tx_dmabuf_memory_unavailable(void)
{
    puts("tx dmabuf memory unavailable");
    TxPipe t;
    tx_start(&t);
    g_no_dmabuf_memory = TRUE;
    tx_push(&t, device_frame_buffer());
    GstBus *bus = gst_element_get_bus(t.pipe);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, 2 * GST_SECOND, GST_MESSAGE_ERROR);
    g_no_dmabuf_memory = FALSE;
    GError *err = NULL;
    if (m)
        gst_message_parse_error(m, &err, NULL);
    CHECK(err && err->domain == GST_RESOURCE_ERROR && err->code == GST_RESOURCE_ERROR_FAILED,
          "unwrappable DMA-BUF is a resource error");
    g_clear_error(&err);
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    tx_stop(&t);
}

/* nvbufsurface.h planeParams are the frame's layout. If the producer's
 * GstVideoMeta (which describes its host placeholder) were carried over to
 * the sent buffer, it is replaced: the sent DMA-BUF has exactly one
 * GstVideoMeta, with the surface's pitches and offsets. */
static void test_tx_producer_video_meta_replaced(void)
{
    puts("tx producer video meta replaced");
    TxPipe t;
    Sent sent = {0};
    tx_start(&t);
    GstPad *pad = gst_element_get_static_pad(t.sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, capture_sent, &sent, NULL);
    gst_object_unref(pad);
    GstBuffer *b = device_frame_buffer();
    gsize stale_offset[GST_VIDEO_MAX_PLANES] = {0, 3};
    gint stale_stride[GST_VIDEO_MAX_PLANES] = {7, 7};
    gst_buffer_add_video_meta_full(b, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, FW, FH, 2,
                                   stale_offset, stale_stride);
    g_copy_video_meta = TRUE;
    tx_push(&t, b);
    for (int i = 0; i < 200 && !sent.seen; i++)
        g_usleep(10000);
    g_copy_video_meta = FALSE;
    CHECK(sent.seen, "device frame reaches the sink");
    CHECK(sent.n_video_meta == 1, "exactly one GstVideoMeta on the sent frame");
    CHECK(sent.meta.stride[0] == FW && sent.meta.stride[1] == FW && sent.meta.offset[0] == 0 &&
              sent.meta.offset[1] == FW * FH,
          "sent GstVideoMeta has the surface pitches and offsets");
    tx_stop(&t);
    if (sent.buffer)
        gst_buffer_unref(sent.buffer);
}

/* ---- 6. the plane layout carried beside GstVideoMeta ---- */

/* GStreamer 1.24-1.28 unixfdsrc drops GstVideoMeta (its deserializer needs
 * the memory, which arrives after the metas). The element header comment:
 * nvunixfdsink also sends the layout as this custom meta, and nvunixfdsrc
 * turns it back into GstVideoMeta; absent or malformed, the caps decide. */
#define LAYOUT_META "GstNvUnixFdPlaneLayout"

typedef struct {
    const char *name;
    const char *caps_format;
    NvBufSurfaceColorFormat surface_format;
    GstVideoFormat video_format;
    guint n_planes;
    guint pitches[2];
    guint offsets[2];
    guint size;
} Layout;

/* Both are padded, so they differ from the tightly packed layout of the
 * caps: a frame imported with the caps layout is told apart. */
static const Layout k_nv12_padded = {
    "NV12", "NV12",     NVBUF_COLOR_FORMAT_NV12, GST_VIDEO_FORMAT_NV12,
    2,      {128, 128}, {0, 128 * FH + 256},     128 * FH + 256 + 128 * FH / 2};
static const Layout k_rgba_padded = {
    "RGBA",           "RGBA", NVBUF_COLOR_FORMAT_RGBA, GST_VIDEO_FORMAT_RGBA, 1,
    {FW * 4 + 64, 0}, {0, 0}, (FW * 4 + 64) * FH};

/* The buffer nvunixfdsink hands to unixfdsink for one device frame. */
static GstBuffer *sent_frame(const Layout *l)
{
    TxPipe t;
    Sent sent = {0};
    tx_start_format(&t, l->caps_format);
    GstPad *pad = gst_element_get_static_pad(t.sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, capture_sent, &sent, NULL);
    gst_object_unref(pad);
    tx_push(&t, device_frame_buffer_layout(l->surface_format, l->n_planes, l->pitches, l->offsets,
                                           l->size));
    for (int i = 0; i < 200 && !__atomic_load_n(&sent.seen, __ATOMIC_ACQUIRE); i++)
        g_usleep(10000);
    tx_stop(&t);
    return sent.buffer;
}

/* What unixfdsrc delivers: one DMA-BUF, and no GstVideoMeta. */
static GstBuffer *received_frame(gsize size)
{
    GstAllocator *alloc = gst_dmabuf_allocator_new();
    GstBuffer *b = gst_buffer_new();
    gst_buffer_append_memory(b, gst_dmabuf_allocator_alloc(alloc, memfd_of(size), size));
    gst_object_unref(alloc);
    GST_BUFFER_PTS(b) = 0;
    return b;
}

static gboolean copy_field(GQuark id, const GValue *value, gpointer s)
{
    gst_structure_id_set_value(s, id, value);
    return TRUE;
}

/* The custom meta as unixfdsrc deserializes it: its structure, field by
 * field, on the received buffer. */
static void copy_layout_meta(GstBuffer *to, GstBuffer *from)
{
    GstCustomMeta *src = gst_buffer_get_custom_meta(from, LAYOUT_META);
    GstCustomMeta *dst = gst_buffer_add_custom_meta(to, LAYOUT_META);
    gst_structure_foreach(gst_custom_meta_get_structure(src), copy_field,
                          gst_custom_meta_get_structure(dst));
}

/* Push one received buffer through nvunixfdsrc with the device import
 * stood in; the frame that comes out, or NULL. */
static GstSample *receive(const char *caps, GstBuffer *b)
{
    RxPipe p;
    GstSample *s;
    if (!rx_start(&p, caps)) {
        gst_buffer_unref(b);
        return NULL;
    }
    g_accept_import = TRUE;
    g_n_imports = 0;
    memset(&g_import_hint, 0, sizeof(g_import_hint));
    gst_app_src_push_buffer(p.in, b);
    s = gst_app_sink_try_pull_sample(p.out, 2 * GST_SECOND);
    g_accept_import = FALSE;
    rx_stop(&p);
    return s;
}

static void check_layout_round_trip(const Layout *l)
{
    printf("layout round trip: %s\n", l->name);
    GstBuffer *sent = sent_frame(l);
    CHECK(sent != NULL, "device frame reaches the sink");
    if (!sent)
        return;
    GstVideoMeta *exported = gst_buffer_get_video_meta(sent);
    CHECK(exported != NULL, "sent frame has GstVideoMeta");
    CHECK(gst_buffer_get_custom_meta(sent, LAYOUT_META) != NULL, "sent frame has the layout meta");
    if (!exported || !gst_buffer_get_custom_meta(sent, LAYOUT_META)) {
        gst_buffer_unref(sent);
        return;
    }
    GstBuffer *rx = received_frame(l->size);
    copy_layout_meta(rx, sent);
    gchar *caps = g_strdup_printf("video/x-raw,format=%s,width=%d,height=%d,framerate=10/1",
                                  l->caps_format, FW, FH);
    GstSample *s = receive(caps, rx);
    g_free(caps);
    CHECK(s != NULL, "received frame crosses nvunixfdsrc");
    CHECK(g_n_imports == 1, "received frame is imported once");
    if (s) {
        GstBuffer *out = gst_sample_get_buffer(s);
        GstVideoMeta *m = gst_buffer_get_video_meta(out);
        CHECK(m != NULL, "received frame carries GstVideoMeta again");
        if (m) {
            gboolean same = m->format == exported->format && m->width == exported->width &&
                            m->height == exported->height && m->n_planes == exported->n_planes;
            for (guint i = 0; same && i < m->n_planes; i++)
                same = m->offset[i] == exported->offset[i] && m->stride[i] == exported->stride[i];
            CHECK(same, "restored GstVideoMeta equals the sent one");
            CHECK(m->format == l->video_format && m->width == FW && m->height == FH &&
                      m->n_planes == l->n_planes,
                  "restored format, size and plane count are the surface's");
        }
        CHECK(gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out),
                                        g_quark_from_static_string("nvbufsurface")) != NULL,
              "imported surface rides on the frame");
        gst_sample_unref(s);
    }
    gboolean hint_ok = g_import_hint.num_planes == l->n_planes &&
                       g_import_hint.totalSize == l->size &&
                       g_import_hint.colorFormat == l->surface_format;
    for (guint i = 0; hint_ok && i < l->n_planes; i++)
        hint_ok = g_import_hint.planes[i].pitch == l->pitches[i] &&
                  g_import_hint.planes[i].offset == l->offsets[i];
    CHECK(hint_ok, "the device import is given the sent layout, not the caps layout");
    gst_buffer_unref(sent);
}

static void test_layout_round_trip(void)
{
    check_layout_round_trip(&k_nv12_padded);
    check_layout_round_trip(&k_rgba_padded);
}

/* gst_buffer_add_custom_meta returns NULL: the frame is still sent, with its
 * GstVideoMeta and without the layout meta. */
static void test_tx_layout_meta_unavailable(void)
{
    puts("tx layout meta unavailable");
    g_no_custom_meta = TRUE;
    GstBuffer *sent = sent_frame(&k_nv12_padded);
    g_no_custom_meta = FALSE;
    CHECK(sent != NULL, "device frame is still sent");
    if (!sent)
        return;
    GstVideoMeta *m = gst_buffer_get_video_meta(sent);
    CHECK(m && m->stride[0] == 128 && m->offset[1] == k_nv12_padded.offsets[1],
          "sent frame keeps its GstVideoMeta");
    CHECK(gst_buffer_get_custom_meta(sent, LAYOUT_META) == NULL, "no layout meta is sent");
    gst_buffer_unref(sent);
}

/* The padded NV12 layout written field by field, as nvunixfdsink sends it. */
static void set_padded_nv12(GstStructure *s)
{
    gst_structure_set(s, "format", G_TYPE_STRING, "NV12", "width", G_TYPE_UINT, FW, "height",
                      G_TYPE_UINT, FH, "n-planes", G_TYPE_UINT, 2, "offset-0", G_TYPE_UINT64,
                      (guint64)0, "stride-0", G_TYPE_INT, 128, "offset-1", G_TYPE_UINT64,
                      (guint64)k_nv12_padded.offsets[1], "stride-1", G_TYPE_INT, 128, NULL);
}

static void spoil_none(GstStructure *s)
{
    (void)s;
}
static void spoil_format(GstStructure *s)
{
    gst_structure_set(s, "format", G_TYPE_STRING, "not-a-format", NULL);
}
static void spoil_width(GstStructure *s)
{
    gst_structure_remove_field(s, "width");
}
static void spoil_height(GstStructure *s)
{
    gst_structure_remove_field(s, "height");
}
static void spoil_n_planes(GstStructure *s)
{
    gst_structure_remove_field(s, "n-planes");
}
static void spoil_no_planes(GstStructure *s)
{
    gst_structure_set(s, "n-planes", G_TYPE_UINT, 0, NULL);
}
/* One plane too many; every plane up to it has its offset and stride, so
 * only the count is wrong. */
static void spoil_too_many_planes(GstStructure *s)
{
    for (guint i = 2; i <= GST_VIDEO_MAX_PLANES; i++) {
        gchar *key = g_strdup_printf("offset-%u", i);
        gst_structure_set(s, key, G_TYPE_UINT64, (guint64)(k_nv12_padded.offsets[1] + i), NULL);
        g_free(key);
        key = g_strdup_printf("stride-%u", i);
        gst_structure_set(s, key, G_TYPE_INT, 128, NULL);
        g_free(key);
    }
    gst_structure_set(s, "n-planes", G_TYPE_UINT, GST_VIDEO_MAX_PLANES + 1, NULL);
}
static void spoil_offset(GstStructure *s)
{
    gst_structure_remove_field(s, "offset-1");
}
static void spoil_stride(GstStructure *s)
{
    gst_structure_remove_field(s, "stride-1");
}
#if GLIB_SIZEOF_SIZE_T < 8
static void spoil_offset_beyond_gsize(GstStructure *s)
{
    gst_structure_set(s, "offset-1", G_TYPE_UINT64, (guint64)G_MAXSIZE + 1, NULL);
}
#endif

/* NULL: no layout meta at all. */
static void check_layout(const char *what, void (*spoil)(GstStructure *), gboolean kept)
{
    printf("layout meta: %s\n", what);
    GstBuffer *rx = received_frame(k_nv12_padded.size);
    if (spoil) {
        GstStructure *s =
            gst_custom_meta_get_structure(gst_buffer_add_custom_meta(rx, LAYOUT_META));
        set_padded_nv12(s);
        spoil(s);
    }
    GstSample *sample = receive(NV12_64x48, rx);
    CHECK(sample != NULL, what);
    CHECK(g_n_imports == 1, "frame is imported once");
    if (kept) {
        CHECK(g_import_hint.planes[0].pitch == 128 &&
                  g_import_hint.planes[1].offset == k_nv12_padded.offsets[1],
              "a well-formed layout meta decides the import layout");
    }
    else {
        CHECK(g_import_hint.planes[0].pitch == FW && g_import_hint.planes[1].pitch == FW &&
                  g_import_hint.planes[1].offset == FW * FH,
              "without a usable layout meta the caps decide the import layout");
    }
    if (sample) {
        GstVideoMeta *m = gst_buffer_get_video_meta(gst_sample_get_buffer(sample));
        CHECK(kept ? m != NULL : m == NULL,
              kept ? "GstVideoMeta restored" : "no GstVideoMeta is invented");
        gst_sample_unref(sample);
    }
}

static void test_layout_meta_malformed(void)
{
    check_layout("well formed", spoil_none, TRUE);
    check_layout("absent", NULL, FALSE);
    check_layout("unknown format", spoil_format, FALSE);
    check_layout("no width", spoil_width, FALSE);
    check_layout("no height", spoil_height, FALSE);
    check_layout("no n-planes", spoil_n_planes, FALSE);
    check_layout("n-planes 0", spoil_no_planes, FALSE);
    check_layout("n-planes above GST_VIDEO_MAX_PLANES", spoil_too_many_planes, FALSE);
    check_layout("no offset of plane 1", spoil_offset, FALSE);
    check_layout("no stride of plane 1", spoil_stride, FALSE);
#if GLIB_SIZEOF_SIZE_T < 8
    check_layout("offset beyond gsize", spoil_offset_beyond_gsize, FALSE);
#else
    /* A guint64 offset cannot exceed a 64-bit gsize. */
    puts("SKIP-CASE offset beyond gsize: not representable with a 64-bit gsize");
#endif
}

/* A CAPS event built with gst_event_new_custom may carry caps that are not
 * fixed. They cannot be relabelled into a CAPS event (gst_event_new_caps
 * takes fixed caps only), so the element passes the event on unchanged and
 * GStreamer's own caps check refuses it at the next pad. The element itself
 * must not try to build a CAPS event from them. */
static gint g_new_caps_criticals;
static gint g_other_criticals;

static void count_criticals(const gchar *domain, GLogLevelFlags level, const gchar *message,
                            gpointer data)
{
    (void)domain;
    (void)level;
    (void)data;
    if (strstr(message, "gst_event_new_caps"))
        g_atomic_int_inc(&g_new_caps_criticals);
    else
        g_atomic_int_inc(&g_other_criticals);
}

static void test_rx_unfixed_caps_event(void)
{
    puts("rx unfixed caps event");
    /* fakesink: appsink would itself rebuild a CAPS event from the caps. */
    standin("unixfdsrc", gst_app_src_get_type());
    GstElement *pipe = gst_parse_launch("nvunixfdsrc name=u ! fakesink", NULL);
    GstElement *u = gst_bin_get_by_name(GST_BIN(pipe), "u");
    gst_element_set_state(pipe, GST_STATE_READY);
    GstElement *inner = inner_child(u);
    CHECK(inner && GST_IS_APP_SRC(inner), "appsrc stands in for unixfdsrc");
    /* GStreamer's own accept-caps check on unfixed caps is a critical too; only
     * the one from building a CAPS event counts here. The refused event stays
     * sticky on the pad and the appsrc thread sends it again, so criticals are
     * allowed until that thread has stopped. */
    GLogLevelFlags fatal = g_log_set_always_fatal(G_LOG_FATAL_MASK);
    guint handler = g_log_set_handler("GStreamer", G_LOG_LEVEL_CRITICAL, count_criticals, NULL);
    g_new_caps_criticals = g_other_criticals = 0;
    gst_element_set_state(pipe, GST_STATE_PAUSED);
    if (inner) {
        GstPad *src = gst_element_get_static_pad(inner, "src");
        gst_pad_push_event(src, gst_event_new_stream_start("unfixed"));
        GstCaps *any = gst_caps_new_any();
        GstEvent *ev = gst_event_new_custom(
            GST_EVENT_CAPS, gst_structure_new("GstEventCaps", "caps", GST_TYPE_CAPS, any, NULL));
        gst_pad_push_event(src, ev);
        gst_caps_unref(any);
        gst_object_unref(src);
        gst_object_unref(inner);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    g_log_remove_handler("GStreamer", handler);
    g_log_set_always_fatal(fatal);
    CHECK(g_new_caps_criticals == 0, "no CAPS event is built from unfixed caps");
    gst_object_unref(u);
    gst_object_unref(pipe);
    restore_factories();
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    /* A refcount or argument error inside the elements is a failure. */
    g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    CHECK(gst_nv_unixfd_register(NULL), "register nvunixfd");
    if (!have("unixfdsink") || !have("unixfdsrc")) {
        printf("SKIP: GStreamer unixfdsink/unixfdsrc not installed\n");
        return 0;
    }
    test_sink_falls_back_to_shmsink();
    test_sink_properties_in_ready();
    test_element_without_pad_is_skipped();
    test_sink_disables_shm_copy();
    test_no_element_to_wrap();
    test_name_clash();
    /* The bin stops an already started child when a sibling refuses READY;
     * GStreamer 1.24 unixfdsink can hang stopping that fast (see
     * let_listener_start), so the sink case wraps shmsink. */
    if (have("shmsink"))
        check_retry_after_refused_ready("nvunixfdsink", "unixfdsink");
    check_retry_after_refused_ready("nvunixfdsrc", NULL);
    test_src_failed_pause_leaves_no_wait();
    test_invalid_property_ids();
    test_rx_multi_memory_passes_through();
    test_rx_empty_dmabuf_refused();
    test_rx_video_meta_layout();
    test_rx_unfixed_caps_event();
    test_tx_dmabuf_memory_unavailable();
    test_tx_producer_video_meta_replaced();
    test_layout_round_trip();
    test_tx_layout_meta_unavailable();
    test_layout_meta_malformed();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvunixfd stand-in contract ok\n");
    return 0;
}
