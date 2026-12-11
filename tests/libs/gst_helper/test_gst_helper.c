/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* A10 contract: gstnvdsbufferpool.h + nvdsgstutils.h + bus/NTP call sites. */
#include "gst-nvevent.h"
#include "gstnvdsbufferpool.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

extern gint64 nvds_get_current_utc_time(void);
extern guint nvds_bin_bus_handler(GstElement *, GMainLoop *);
extern void configure_source_for_ntp_sync(GstElement *);

static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)

typedef struct {
    GObject parent;
    gboolean ntp_sync;
} FakeSrc;
typedef struct {
    GObjectClass parent;
} FakeSrcClass;
static GType fake_src_get_type(void);
static void fake_src_set(GObject *o, guint id, const GValue *v, GParamSpec *p)
{
    (void)id;
    if (!strcmp(p->name, "ntp-sync"))
        ((FakeSrc *)o)->ntp_sync = g_value_get_boolean(v);
}
static void fake_src_get(GObject *o, guint id, GValue *v, GParamSpec *p)
{
    (void)id;
    if (!strcmp(p->name, "ntp-sync"))
        g_value_set_boolean(v, ((FakeSrc *)o)->ntp_sync);
}
static void fake_src_init(FakeSrc *s)
{
    s->ntp_sync = FALSE;
}
static void fake_src_class_init(FakeSrcClass *k)
{
    G_OBJECT_CLASS(k)->set_property = fake_src_set;
    G_OBJECT_CLASS(k)->get_property = fake_src_get;
    g_object_class_install_property(
        G_OBJECT_CLASS(k), 1,
        g_param_spec_boolean("ntp-sync", "ntp", "n", FALSE, G_PARAM_READWRITE));
}
G_DEFINE_TYPE(FakeSrc, fake_src, G_TYPE_OBJECT)

/* GstBin with a source-setup signal (uridecodebin contract). */
typedef struct {
    GstBin parent;
} FakeUri;
typedef struct {
    GstBinClass parent;
} FakeUriClass;
static GType fake_uri_get_type(void);
static void fake_uri_class_init(FakeUriClass *k)
{
    g_signal_new("source-setup", G_TYPE_FROM_CLASS(k), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                 G_TYPE_NONE, 1, GST_TYPE_ELEMENT);
}
static void fake_uri_init(FakeUri *b)
{
    (void)b;
}
G_DEFINE_TYPE(FakeUri, fake_uri, GST_TYPE_BIN)

static gboolean g_timed_out;
static gboolean timeout_fail(gpointer loop)
{
    g_timed_out = TRUE;
    g_main_loop_quit((GMainLoop *)loop);
    return G_SOURCE_REMOVE;
}

/* Open GstBufferPool and NvBufSurface contracts: negotiated caps and requested
 * memory type must describe the surface actually returned to the caller. */
static void check_pool_contract(void)
{
    GstBufferPool *pool = gst_nvds_buffer_pool_new();
    GstCaps *caps = gst_caps_from_string("video/x-raw,width=32,height=16,format=NV12");
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 2, 2);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_SYSTEM, "batch-size",
                      G_TYPE_UINT, 3, NULL);
    CHECK(gst_buffer_pool_set_config(pool, config), "NV12 pool configured");
    CHECK(gst_buffer_pool_set_active(pool, TRUE), "NV12 pool activated");
    GstBuffer *first = NULL, *second = NULL, *third = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &first, NULL) == GST_FLOW_OK && first,
          "first preallocated buffer acquired");
    CHECK(gst_buffer_pool_acquire_buffer(pool, &second, NULL) == GST_FLOW_OK && second,
          "second preallocated buffer acquired");
    GstBufferPoolAcquireParams no_wait = {0};
    no_wait.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &third, &no_wait) != GST_FLOW_OK && !third,
          "configured max buffers enforced without blocking");
    if (first) {
        GstMapInfo map;
        if (gst_buffer_map(first, &map, GST_MAP_READ)) {
            NvBufSurface *s = (NvBufSurface *)map.data;
            CHECK(s->memType == NVBUF_MEM_SYSTEM, "requested SYSTEM memory retained");
            CHECK(s->batchSize == 3, "requested batch size retained");
            CHECK(s->surfaceList[0].width == 32 && s->surfaceList[0].height == 16,
                  "caps dimensions retained");
            CHECK(s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12,
                  "NV12 caps allocate NV12 surface");
            gst_buffer_unmap(first, &map);
        }
        else {
            CHECK(FALSE, "surface descriptor maps");
        }
        CHECK(gst_buffer_get_nvds_batch_meta(first) == NULL,
              "metadata omitted without NVDS option");
        gst_buffer_unref(first);
    }
    GstBuffer *reused = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &reused, NULL) == GST_FLOW_OK && reused,
          "released buffer reusable");
    if (reused)
        gst_buffer_unref(reused);
    if (second)
        gst_buffer_unref(second);
    CHECK(gst_buffer_pool_set_active(pool, FALSE), "pool deactivated");
    gst_caps_unref(caps);

    caps = gst_caps_from_string("video/x-raw,width=24,height=12,format=GRAY8");
    config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_SYSTEM, "batch-size",
                      G_TYPE_UINT, 1, NULL);
    CHECK(gst_buffer_pool_set_config(pool, config), "pool reconfigured after stop");
    CHECK(gst_buffer_pool_set_active(pool, TRUE), "reconfigured pool activated");
    GstBuffer *gray = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &gray, NULL) == GST_FLOW_OK && gray,
          "reconfigured buffer acquired");
    if (gray) {
        GstMapInfo map;
        if (gst_buffer_map(gray, &map, GST_MAP_READ)) {
            NvBufSurface *s = (NvBufSurface *)map.data;
            CHECK(s->batchSize == 1 && s->surfaceList[0].width == 24 &&
                      s->surfaceList[0].height == 12 &&
                      s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_GRAY8,
                  "new caps and batch replace old allocation");
            gst_buffer_unmap(gray, &map);
        }
        else {
            CHECK(FALSE, "reconfigured surface descriptor maps");
        }
        gst_buffer_unref(gray);
    }
    gst_buffer_pool_set_active(pool, FALSE);
    gst_caps_unref(caps);
    gst_object_unref(pool);

    /* An impossible requested type must never produce a SYSTEM buffer. */
    pool = gst_nvds_buffer_pool_new();
    config = gst_buffer_pool_get_config(pool);
    caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=RGBA");
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    gst_structure_set(config, "memtype", G_TYPE_UINT, G_MAXUINT, NULL);
    if (gst_buffer_pool_set_config(pool, config)) {
        gboolean active = gst_buffer_pool_set_active(pool, TRUE);
        CHECK(!active, "unsupported requested memory type refuses activation");
        if (active)
            gst_buffer_pool_set_active(pool, FALSE);
    }
    gst_caps_unref(caps);
    gst_object_unref(pool);

    /* Device allocation is conditional on the backend, but a successful
     * acquisition must preserve the requested memory type on every host.
     * The explicit AMD gate must never pass by skipping device allocation. */
    const gboolean require_amd = g_getenv("MAINSTREAM_REQUIRE_AMD_POOL") != NULL;
    const gchar *gpu_env = g_getenv("MAINSTREAM_GPU_ID");
    const guint gpu_id = gpu_env ? (guint)g_ascii_strtoull(gpu_env, NULL, 10) : 0;
    pool = gst_nvds_buffer_pool_new();
    config = gst_buffer_pool_get_config(pool);
    caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=RGBA");
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_CUDA_DEVICE, "gpu-id",
                      G_TYPE_UINT, gpu_id, NULL);
    gboolean configured = gst_buffer_pool_set_config(pool, config);
    if (require_amd)
        CHECK(configured, "AMD device pool must configure");
    if (configured) {
        gboolean active = gst_buffer_pool_set_active(pool, TRUE);
        if (require_amd)
            CHECK(active, "AMD device pool must activate");
        if (active) {
            GstBuffer *device = NULL;
            CHECK(gst_buffer_pool_acquire_buffer(pool, &device, NULL) == GST_FLOW_OK && device,
                  "active device pool produces a buffer");
            if (device) {
                GstMapInfo map;
                if (gst_buffer_map(device, &map, GST_MAP_READ)) {
                    NvBufSurface *s = (NvBufSurface *)map.data;
                    CHECK(s->memType == NVBUF_MEM_CUDA_DEVICE,
                          "device request never falls back to SYSTEM memory");
                    if (require_amd) {
                        NvBufSurfaceMapParams exported;
                        CHECK(s->gpuId == gpu_id && s->surfaceList[0].dataPtr != NULL,
                              "AMD pool returns a pointer on the requested device");
                        CHECK(NvBufSurfaceGetMapParams(s, 0, &exported) == 0 && exported.fd > 0,
                              "AMD pool returns a live VA/DMABUF allocation");
                    }
                    gst_buffer_unmap(device, &map);
                }
                else {
                    CHECK(FALSE, "device surface descriptor maps");
                }
                gst_buffer_unref(device);
            }
            gst_buffer_pool_set_active(pool, FALSE);
        }
    }
    gst_caps_unref(caps);
    gst_object_unref(pool);

    pool = gst_nvds_buffer_pool_new();
    config = gst_buffer_pool_get_config(pool);
    caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=Y444");
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    CHECK(!gst_buffer_pool_set_config(pool, config),
          "unsupported negotiated format is rejected at configuration");
    gst_caps_unref(caps);
    gst_object_unref(pool);

    /* A pool allocates one layout: caps that do not name a single fixed
     * format (a format list, or two structures) are rejected. The config is
     * a GstStructure; these caps are written into it directly because
     * gst_buffer_pool_config_set_params only takes fixed caps. */
    const char *unfixed[] = {
        "video/x-raw,width=16,height=8,format={NV12,RGBA}",
        "video/x-raw,width=16,height=8,format=NV12;video/x-raw,width=16,height=8,format=RGBA",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(unfixed); i++) {
        pool = gst_nvds_buffer_pool_new();
        config = gst_buffer_pool_get_config(pool);
        caps = gst_caps_from_string(unfixed[i]);
        gst_buffer_pool_config_set_params(config, NULL, sizeof(NvBufSurface), 1, 1);
        gst_structure_set(config, "caps", GST_TYPE_CAPS, caps, NULL);
        CHECK(!gst_buffer_pool_set_config(pool, config), "caps without one fixed layout rejected");
        gst_caps_unref(caps);
        gst_object_unref(pool);
    }

    /* GstBufferPool: a configuration the base pool cannot parse (here a
     * max-buffers that is not a number) makes set_config fail; the pool
     * still accepts a valid configuration afterwards. */
    pool = gst_nvds_buffer_pool_new();
    config = gst_buffer_pool_get_config(pool);
    caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=RGBA");
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    gst_structure_set(config, "max-buffers", G_TYPE_STRING, "one", NULL);
    CHECK(!gst_buffer_pool_set_config(pool, config), "config the base pool rejects fails");
    config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, sizeof(NvBufSurface), 1, 1);
    CHECK(gst_buffer_pool_set_config(pool, config), "valid config accepted after a rejected one");
    gst_caps_unref(caps);
    gst_object_unref(pool);
}

/* gst-nvevent.h: stream-eos round trip. Savant reads source-id back. */
static void check_stream_eos(void)
{
    GstEvent *ev = gst_nvevent_new_stream_eos(7);
    guint source_id = 0;
    CHECK(ev != NULL, "stream-eos event");
    CHECK((guint)GST_EVENT_TYPE(ev) == (guint)GST_NVEVENT_STREAM_EOS, "stream-eos event type");
    gst_nvevent_parse_stream_eos(ev, &source_id);
    CHECK(source_id == 7, "stream-eos source-id");
    gst_event_unref(ev);

    ev = gst_nvevent_new_stream_start(3, "person-car");
    gchar *stream_id = NULL;
    source_id = 0;
    CHECK(ev != NULL, "stream-start event");
    gst_nvevent_parse_stream_start(ev, &source_id, &stream_id);
    CHECK(source_id == 3, "stream-start source-id");
    CHECK(stream_id && strcmp(stream_id, "person-car") == 0, "stream-start stream-id");
    g_free(stream_id);
    gst_event_unref(ev);
}

/* Acquire one buffer from a configured pool and return its surface
 * descriptor (surfaceList cleared: it dies with the pool) and the first
 * surface's size; FALSE if the pool would not configure or allocate. */
typedef struct {
    NvBufSurface desc;
    guint width, height;
} PoolSurface;
static gboolean pool_surface(GstCaps *caps, guint size, guint batch, PoolSurface *out)
{
    GstBufferPool *pool = gst_nvds_buffer_pool_new();
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, size, 1, 1);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_SYSTEM, "batch-size",
                      G_TYPE_UINT, batch, NULL);
    gboolean ok =
        gst_buffer_pool_set_config(pool, config) && gst_buffer_pool_set_active(pool, TRUE);
    if (ok) {
        GstBuffer *buf = NULL;
        ok = gst_buffer_pool_acquire_buffer(pool, &buf, NULL) == GST_FLOW_OK && buf;
        if (ok) {
            GstMapInfo map;
            ok = gst_buffer_map(buf, &map, GST_MAP_READ) && map.size >= sizeof(NvBufSurface);
            if (ok) {
                const NvBufSurface *surf = (const NvBufSurface *)map.data;
                out->desc = *surf;
                out->desc.surfaceList = NULL;
                out->width = surf->surfaceList ? surf->surfaceList[0].width : 0;
                out->height = surf->surfaceList ? surf->surfaceList[0].height : 0;
                gst_buffer_unmap(buf, &map);
            }
            gst_buffer_unref(buf);
        }
        gst_buffer_pool_set_active(pool, FALSE);
    }
    gst_object_unref(pool);
    return ok;
}

/* Configurations the DeepStream call sites hand the pool: every buffer holds
 * a whole NvBufSurface descriptor, sized by caps when caps give a size, and
 * configurations that cannot describe a surface are refused. */
static void check_pool_configs(void)
{
    PoolSurface s;
    GstCaps *caps = gst_caps_from_string("video/x-raw,width=8,height=4,format=RGBA");
    CHECK(pool_surface(caps, 0, 1, &s), "configured size below the descriptor still allocates");
    CHECK(s.desc.batchSize == 1 && s.width == 8 && s.height == 4,
          "small configured size keeps the caps surface");
    gst_caps_unref(caps);

    caps = gst_caps_from_string("video/x-raw,width=10,height=6");
    CHECK(pool_surface(caps, sizeof(NvBufSurface), 2, &s), "caps without a format allocate");
    CHECK(s.desc.batchSize == 2 && s.width == 10 && s.height == 6,
          "batch size and caps size kept without a caps format");
    gst_caps_unref(caps);

    CHECK(pool_surface(NULL, sizeof(NvBufSurface), 1, &s), "config without caps allocates");
    CHECK(s.desc.batchSize == 1 && s.desc.memType == NVBUF_MEM_SYSTEM,
          "caps-less surface descriptor");

    caps = gst_caps_from_string("video/x-raw,width=8,height=4,format=RGBA");
    CHECK(!pool_surface(caps, sizeof(NvBufSurface), 0, &s), "zero batch size refused");
    gst_caps_unref(caps);
}

/* nvds_bin_bus_handler: a watch only where there is a bus and a loop; an
 * ERROR message ends the loop like EOS does. */
static void check_bus_handler(void)
{
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GstElement *bare = gst_element_factory_make("fakesrc", NULL);
    CHECK(nvds_bin_bus_handler(bare, loop) == 0, "no watch on an element without a bus");
    gst_object_unref(bare);

    GstElement *bin = gst_pipeline_new("e");
    CHECK(nvds_bin_bus_handler(bin, NULL) == 0, "no watch without a loop");
    guint id = nvds_bin_bus_handler(bin, loop);
    CHECK(id > 0, "watch installed for error test");
    g_timed_out = FALSE;
    guint to = g_timeout_add(2000, timeout_fail, loop);
    GError *err = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_FAILED, "test");
    gst_element_post_message(bin, gst_message_new_error(GST_OBJECT(bin), err, "debug"));
    g_error_free(err);
    g_main_loop_run(loop);
    g_source_remove(to);
    CHECK(!g_timed_out, "ERROR quit the loop");
    g_source_remove(id);
    g_main_loop_unref(loop);
    gst_object_unref(bin);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    check_stream_eos();
    check_pool_contract();
    check_pool_configs();
    check_bus_handler();
    configure_source_for_ntp_sync(NULL); /* tolerated */

    GstBufferPool *pool = gst_nvds_buffer_pool_new();
    CHECK(pool != NULL, "pool created");
    CHECK(GST_IS_NVDS_BUFFER_POOL(pool), "is NvDs pool");
    CHECK(GST_IS_BUFFER_POOL(pool), "is GstBufferPool subclass");
    const gchar *const *opts = gst_buffer_pool_get_options(pool);
    CHECK(opts != NULL, "options vector");
    int found = 0, nopt = 0;
    if (opts) {
        for (; opts[nopt]; nopt++)
            if (!strcmp(opts[nopt], GST_BUFFER_POOL_OPTION_NVDS_META))
                found = 1;
    }
    CHECK(found, "options contain GST_BUFFER_POOL_OPTION_NVDS_META");
    CHECK(opts && opts[nopt] == NULL, "options NULL-terminated");
    CHECK(gst_nvds_buffer_pool_get_type() != 0, "type id stable");

    GstStructure *config = gst_buffer_pool_get_config(pool);
    GstCaps *caps = gst_caps_from_string("video/x-raw,width=16,height=8,format=RGBA");
    gst_buffer_pool_config_set_params(config, caps, (guint)sizeof(NvBufSurface), 1, 1);
    gst_buffer_pool_config_add_option(config, GST_BUFFER_POOL_OPTION_NVDS_META);
    gst_structure_set(config, "memtype", G_TYPE_UINT, (guint)NVBUF_MEM_SYSTEM, "gpu-id",
                      G_TYPE_UINT, 0, "batch-size", G_TYPE_UINT, 1, NULL);
    CHECK(gst_buffer_pool_set_config(pool, config), "set_config");
    gst_caps_unref(caps);
    CHECK(gst_buffer_pool_set_active(pool, TRUE), "set_active");
    GstBuffer *buf = NULL;
    CHECK(gst_buffer_pool_acquire_buffer(pool, &buf, NULL) == GST_FLOW_OK && buf, "acquire");
    GstMapInfo map;
    CHECK(gst_buffer_map(buf, &map, GST_MAP_READ), "map");
    CHECK(map.size >= sizeof(NvBufSurface), "descriptor size");
    NvBufSurface *surf = (NvBufSurface *)map.data;
    CHECK(surf && surf->batchSize >= 1, "NvBufSurface in buffer");
    CHECK(surf->memType == NVBUF_MEM_SYSTEM, "SYSTEM memType");
    gst_buffer_unmap(buf, &map);
    CHECK(gst_buffer_get_nvds_batch_meta(buf) != NULL, "NVDS meta attached");
    gst_buffer_unref(buf);
    gst_buffer_pool_set_active(pool, FALSE);
    gst_object_unref(pool);

    gint64 t1 = nvds_get_current_utc_time(), t2 = nvds_get_current_utc_time();
    CHECK(t2 >= t1 && t1 > 1600000000000LL, "utc ms epoch-scale monotonic");

    GstElement *src = (GstElement *)g_object_new(fake_src_get_type(), NULL);
    configure_source_for_ntp_sync(src);
    gboolean v = FALSE;
    g_object_get(src, "ntp-sync", &v, NULL);
    CHECK(v == TRUE, "ntp-sync set on property-bearing source");
    gst_object_unref(src);

    GstElement *plain = gst_element_factory_make("fakesrc", NULL);
    configure_source_for_ntp_sync(plain);
    CHECK(plain != NULL, "absent properties tolerated");
    gst_object_unref(plain);

    /* uridecodebin-shaped: source-setup configures the inner rtspsrc-like elem. */
    GstElement *uri = (GstElement *)g_object_new(fake_uri_get_type(), NULL);
    configure_source_for_ntp_sync(uri);
    GstElement *inner = (GstElement *)g_object_new(fake_src_get_type(), NULL);
    g_signal_emit_by_name(uri, "source-setup", inner);
    v = FALSE;
    g_object_get(inner, "ntp-sync", &v, NULL);
    CHECK(v == TRUE, "source-setup configured inner ntp-sync");
    gst_object_unref(inner);
    gst_object_unref(uri);

    GstElement *real_uri = gst_element_factory_make("uridecodebin", NULL);
    if (real_uri) {
        configure_source_for_ntp_sync(real_uri);
        CHECK(g_signal_handler_find(real_uri, G_SIGNAL_MATCH_ID,
                                    g_signal_lookup("source-setup", G_OBJECT_TYPE(real_uri)), 0,
                                    NULL, NULL, NULL) != 0,
              "uridecodebin source-setup connected");
        gst_object_unref(real_uri);
    }

    GstElement *bin = gst_pipeline_new("p");
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    CHECK(nvds_bin_bus_handler(NULL, loop) == 0, "NULL bin");
    guint id = nvds_bin_bus_handler(bin, loop);
    CHECK(id > 0, "watch installed");
    g_timed_out = FALSE;
    guint to = g_timeout_add(2000, timeout_fail, loop);
    gst_element_set_state(bin, GST_STATE_PLAYING);
    gst_element_post_message(bin, gst_message_new_eos(GST_OBJECT(bin)));
    g_main_loop_run(loop);
    g_source_remove(to);
    CHECK(!g_timed_out, "EOS quit the loop");
    g_source_remove(id);
    gst_element_set_state(bin, GST_STATE_NULL);
    g_main_loop_unref(loop);
    gst_object_unref(bin);

    if (fails) {
        fprintf(stderr, "\n%d FAILURES\n", fails);
        return 1;
    }
    printf("all nvdsgst_helper conformance tests passed\n");
    return 0;
}
