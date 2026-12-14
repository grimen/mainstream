/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection and edge-case tests for src/libs/gstelements/mux:
 * plugin.c, mux_audio_meta.c, mux_config.cpp, mux_blit.c, gstnvstreamdemux.c,
 * and gstnvstreammux.c.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "gstnvstreamdemux.h"
#include "gstnvstreammux.h"
#include "mux_audio_meta.h"
#include "mux_blit.h"
#include "mux_config.h"
#include "mux_hip.h"
#include "mux_surface_meta.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"
#include "nvbufsurface_priv.h"
#include "nvbufsurftransform.h"
#include "nvds_latency_meta.h"

/* ---- Linker --wrap hooks ---- */

static volatile int g_fail_create_batch_meta = 0;
static volatile int g_fail_add_nvds_meta = 0;
static volatile int g_fail_acq_user_meta = 0;
static volatile int g_fail_surf_create = 0;
static volatile int g_fail_surf_map_at = 0;
static volatile int g_fake_surf_map_null = 0;
static volatile int g_fail_surf_ref = 0;
static volatile int g_fail_add_meta = 0;
static volatile int g_fail_mem_wrapped = 0;
static volatile int g_fail_buf_wrapped = 0;
static volatile int g_fail_buf_copy_into = 0;
static volatile int g_fail_parent_meta = 0;
static volatile int g_fail_buf_alloc = 0;
static volatile int g_fail_vframe_map = 0;
static volatile int g_fail_meta_api_reg = 0;
static volatile int g_fail_fmt_to_nvbuf = 0;
static volatile int g_fail_pool_active = 0;
static volatile int g_fail_buf_map_at = 0;
static volatile int g_neg_real_time = 0;
static volatile int g_fail_fmt_to_str = 0;
static volatile int g_hide_hip = 0;
static volatile int g_fail_hip_compose = 0;
static volatile int g_fail_hip_async_at = 0;
static volatile int g_fail_hip_sync = 0;

static void reset_hooks(void)
{
    g_fail_create_batch_meta = 0;
    g_fail_add_nvds_meta = 0;
    g_fail_acq_user_meta = 0;
    g_fail_surf_create = 0;
    g_fail_surf_map_at = 0;
    g_fake_surf_map_null = 0;
    g_fail_surf_ref = 0;
    g_fail_add_meta = 0;
    g_fail_mem_wrapped = 0;
    g_fail_buf_wrapped = 0;
    g_fail_buf_copy_into = 0;
    g_fail_parent_meta = 0;
    g_fail_buf_alloc = 0;
    g_fail_vframe_map = 0;
    g_fail_meta_api_reg = 0;
    g_fail_fmt_to_nvbuf = 0;
    g_fail_pool_active = 0;
    g_fail_buf_map_at = 0;
    g_neg_real_time = 0;
    g_fail_fmt_to_str = 0;
    g_hide_hip = 0;
    g_fail_hip_compose = 0;
    g_fail_hip_async_at = 0;
    g_fail_hip_sync = 0;
}

extern NvDsBatchMeta *__real_nvds_create_batch_meta(guint max_batch_size);
NvDsBatchMeta *__wrap_nvds_create_batch_meta(guint max_batch_size)
{
    if (g_fail_create_batch_meta > 0 && --g_fail_create_batch_meta == 0)
        return NULL;
    return __real_nvds_create_batch_meta(max_batch_size);
}

extern NvDsMeta *__real_gst_buffer_add_nvds_meta(GstBuffer *buffer, gpointer meta_data,
                                                 gpointer user_data, NvDsMetaCopyFunc copy_func,
                                                 NvDsMetaReleaseFunc release_func);
NvDsMeta *__wrap_gst_buffer_add_nvds_meta(GstBuffer *buffer, gpointer meta_data, gpointer user_data,
                                          NvDsMetaCopyFunc copy_func,
                                          NvDsMetaReleaseFunc release_func)
{
    if (g_fail_add_nvds_meta > 0 && --g_fail_add_nvds_meta == 0)
        return NULL;
    return __real_gst_buffer_add_nvds_meta(buffer, meta_data, user_data, copy_func, release_func);
}

extern NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_user_meta > 0 && --g_fail_acq_user_meta == 0)
        return NULL;
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

extern int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                                     NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_surf_create > 0) {
        g_fail_surf_create--;
        return -1;
    }
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

extern int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane,
                                  NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_at > 0 && --g_fail_surf_map_at == 0)
        return -1;
    if (g_fake_surf_map_null)
        return 0;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

extern int __real_nvbuf_surface_ref_internal(NvBufSurface *surf);
int __wrap_nvbuf_surface_ref_internal(NvBufSurface *surf)
{
    if (g_fail_surf_ref > 0 && --g_fail_surf_ref == 0)
        return -1;
    return __real_nvbuf_surface_ref_internal(surf);
}

extern GstMeta *__real_gst_buffer_add_meta(GstBuffer *buffer, const GstMetaInfo *info,
                                           gpointer params);
GstMeta *__wrap_gst_buffer_add_meta(GstBuffer *buffer, const GstMetaInfo *info, gpointer params)
{
    if (g_fail_add_meta > 0 && --g_fail_add_meta == 0)
        return NULL;
    return __real_gst_buffer_add_meta(buffer, info, params);
}

extern GstMemory *__real_gst_memory_new_wrapped(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                                gsize offset, gsize size, gpointer user_data,
                                                GDestroyNotify notify);
GstMemory *__wrap_gst_memory_new_wrapped(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                         gsize offset, gsize size, gpointer user_data,
                                         GDestroyNotify notify)
{
    if (g_fail_mem_wrapped > 0 && --g_fail_mem_wrapped == 0)
        return NULL;
    return __real_gst_memory_new_wrapped(flags, data, maxsize, offset, size, user_data, notify);
}

extern GstBuffer *__real_gst_buffer_new_wrapped_full(GstMemoryFlags flags, gpointer data,
                                                     gsize maxsize, gsize offset, gsize size,
                                                     gpointer user_data, GDestroyNotify notify);
GstBuffer *__wrap_gst_buffer_new_wrapped_full(GstMemoryFlags flags, gpointer data, gsize maxsize,
                                              gsize offset, gsize size, gpointer user_data,
                                              GDestroyNotify notify)
{
    if (g_fail_buf_wrapped > 0 && --g_fail_buf_wrapped == 0)
        return NULL;
    return __real_gst_buffer_new_wrapped_full(flags, data, maxsize, offset, size, user_data,
                                              notify);
}

extern gboolean __real_gst_buffer_copy_into(GstBuffer *dest, GstBuffer *src,
                                            GstBufferCopyFlags flags, gsize offset, gsize size);
gboolean __wrap_gst_buffer_copy_into(GstBuffer *dest, GstBuffer *src, GstBufferCopyFlags flags,
                                     gsize offset, gsize size)
{
    if (g_fail_buf_copy_into > 0 && --g_fail_buf_copy_into == 0)
        return FALSE;
    return __real_gst_buffer_copy_into(dest, src, flags, offset, size);
}

extern GstParentBufferMeta *__real_gst_buffer_add_parent_buffer_meta(GstBuffer *buffer,
                                                                     GstBuffer *ref);
GstParentBufferMeta *__wrap_gst_buffer_add_parent_buffer_meta(GstBuffer *buffer, GstBuffer *ref)
{
    if (g_fail_parent_meta > 0 && --g_fail_parent_meta == 0)
        return NULL;
    return __real_gst_buffer_add_parent_buffer_meta(buffer, ref);
}

extern GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                                 GstAllocationParams *params);
GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *allocator, gsize size,
                                          GstAllocationParams *params)
{
    if (g_fail_buf_alloc > 0 && --g_fail_buf_alloc == 0)
        return NULL;
    return __real_gst_buffer_new_allocate(allocator, size, params);
}

extern gboolean __real_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                           GstBuffer *buffer, GstMapFlags flags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *frame, const GstVideoInfo *info,
                                    GstBuffer *buffer, GstMapFlags flags)
{
    if (g_fail_vframe_map > 0 && --g_fail_vframe_map == 0)
        return FALSE;
    return __real_gst_video_frame_map(frame, info, buffer, flags);
}

extern GType __real_gst_meta_api_type_register(const gchar *api, const gchar **tags);
GType __wrap_gst_meta_api_type_register(const gchar *api, const gchar **tags)
{
    if (g_fail_meta_api_reg > 0 && --g_fail_meta_api_reg == 0)
        return 0;
    return __real_gst_meta_api_type_register(api, tags);
}

extern gboolean __real_gst_nv_mux_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out);
gboolean __wrap_gst_nv_mux_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out)
{
    if (g_fail_fmt_to_nvbuf > 0 && --g_fail_fmt_to_nvbuf == 0)
        return FALSE;
    return __real_gst_nv_mux_format_to_nvbuf(fmt, out);
}

extern gboolean __real_gst_buffer_pool_set_active(GstBufferPool *pool, gboolean active);
gboolean __wrap_gst_buffer_pool_set_active(GstBufferPool *pool, gboolean active)
{
    if (active && g_fail_pool_active > 0 && --g_fail_pool_active == 0)
        return FALSE;
    return __real_gst_buffer_pool_set_active(pool, active);
}

extern gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_fail_buf_map_at > 0 && --g_fail_buf_map_at == 0)
        return FALSE;
    return __real_gst_buffer_map(buffer, info, flags);
}

extern gint64 __real_g_get_real_time(void);
gint64 __wrap_g_get_real_time(void)
{
    if (g_neg_real_time > 0 && --g_neg_real_time == 0)
        return -1;
    return __real_g_get_real_time();
}

extern const gchar *__real_gst_video_format_to_string(GstVideoFormat format);
const gchar *__wrap_gst_video_format_to_string(GstVideoFormat format)
{
    if (g_fail_fmt_to_str > 0 && --g_fail_fmt_to_str == 0)
        return NULL;
    return __real_gst_video_format_to_string(format);
}

extern gboolean __real_gst_nv_mux_hip_available(void);
gboolean __wrap_gst_nv_mux_hip_available(void)
{
    if (g_hide_hip)
        return FALSE;
    return __real_gst_nv_mux_hip_available();
}

extern gboolean __real_gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info,
                                                    NvBufSurface *dst, guint index,
                                                    gboolean enable_padding,
                                                    guint interpolation_method);
gboolean __wrap_gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info,
                                             NvBufSurface *dst, guint index,
                                             gboolean enable_padding, guint interpolation_method)
{
    if (g_fail_hip_compose > 0 && --g_fail_hip_compose == 0)
        return FALSE;
    return __real_gst_nv_mux_hip_compose_frame(in, in_info, dst, index, enable_padding,
                                               interpolation_method);
}

extern gboolean __real_gst_nv_mux_hip_compose_frame_async(GstBuffer *in,
                                                          const GstVideoInfo *in_info,
                                                          NvBufSurface *dst, guint index,
                                                          gboolean enable_padding,
                                                          guint interpolation_method);
gboolean __wrap_gst_nv_mux_hip_compose_frame_async(GstBuffer *in, const GstVideoInfo *in_info,
                                                   NvBufSurface *dst, guint index,
                                                   gboolean enable_padding,
                                                   guint interpolation_method)
{
    if (g_fail_hip_async_at > 0 && --g_fail_hip_async_at == 0)
        return FALSE;
    return __real_gst_nv_mux_hip_compose_frame_async(in, in_info, dst, index, enable_padding,
                                                     interpolation_method);
}

extern gboolean __real_gst_nv_mux_hip_synchronize(NvBufSurface *dst);
gboolean __wrap_gst_nv_mux_hip_synchronize(NvBufSurface *dst)
{
    if (g_fail_hip_sync > 0 && --g_fail_hip_sync == 0)
        return FALSE;
    return __real_gst_nv_mux_hip_synchronize(dst);
}

/* ---- Helpers ---- */

static NvBufSurface *make_surf(guint batch, guint w, guint h, NvBufSurfaceColorFormat fmt,
                               NvBufSurfaceMemType mem)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = {0};
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem;
    assert(NvBufSurfaceCreate(&s, batch, &p) == 0);
    s->numFilled = batch;
    return s;
}

static GstBuffer *make_video_buf(GstVideoFormat fmt, gint w, gint h, GstClockTime pts)
{
    GstVideoInfo vi;
    gst_video_info_set_format(&vi, fmt, w, h);
    GstBuffer *b = gst_buffer_new_allocate(NULL, vi.size, NULL);
    assert(b != NULL);
    gst_buffer_memset(b, 0, 0x42, vi.size);
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DURATION(b) = 33 * GST_MSECOND;
    return b;
}

static GstBuffer *make_dev_video_buf(GstVideoFormat fmt, NvBufSurfaceColorFormat cfmt, gint w,
                                     gint h, GstClockTime pts)
{
    NvBufSurface *s = make_surf(1, (guint)w, (guint)h, cfmt, NVBUF_MEM_CUDA_DEVICE);
    GstBuffer *b = gst_nv_wrap_surface_as_video_copy(s, fmt, FALSE);
    assert(b != NULL);
    GST_BUFFER_PTS(b) = pts;
    GST_BUFFER_DURATION(b) = 33 * GST_MSECOND;
    return b;
}

static void push_video_setup(GstPad *sinkpad, GstVideoFormat fmt, gint w, gint h, gboolean nvmm)
{
    GstCaps *caps = gst_caps_new_simple(
        "video/x-raw", "format", G_TYPE_STRING, gst_video_format_to_string(fmt), "width",
        G_TYPE_INT, w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    if (nvmm)
        gst_caps_set_features(caps, 0, gst_caps_features_new("memory:NVMM", NULL));
    assert(gst_pad_send_event(sinkpad, gst_event_new_stream_start("s0")));
    assert(gst_pad_send_event(sinkpad, gst_event_new_caps(caps)));
    gst_caps_unref(caps);
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    assert(gst_pad_send_event(sinkpad, gst_event_new_segment(&seg)));
}

typedef struct {
    GMutex lock;
    GCond cond;
    guint buffers;
    guint eos;
    GstFlowReturn next_ret;
    GstBuffer *last_buf;
} SinkCollector;

static GstFlowReturn collector_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    SinkCollector *c = gst_pad_get_element_private(pad);
    (void)parent;
    g_mutex_lock(&c->lock);
    c->buffers++;
    if (c->last_buf)
        gst_buffer_unref(c->last_buf);
    c->last_buf = buf;
    GstFlowReturn r = c->next_ret;
    g_cond_broadcast(&c->cond);
    g_mutex_unlock(&c->lock);
    return r;
}

static gboolean collector_event(GstPad *pad, GstObject *parent, GstEvent *ev)
{
    SinkCollector *c = gst_pad_get_element_private(pad);
    (void)parent;
    if (GST_EVENT_TYPE(ev) == GST_EVENT_EOS) {
        g_mutex_lock(&c->lock);
        c->eos++;
        g_cond_broadcast(&c->cond);
        g_mutex_unlock(&c->lock);
    }
    gst_event_unref(ev);
    return TRUE;
}

static GstStaticPadTemplate any_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstPad *make_collector_pad(SinkCollector *c)
{
    memset(c, 0, sizeof(*c));
    g_mutex_init(&c->lock);
    g_cond_init(&c->cond);
    c->next_ret = GST_FLOW_OK;
    GstPad *p = gst_pad_new_from_static_template(&any_sink_tmpl, "sink");
    gst_pad_set_element_private(p, c);
    gst_pad_set_chain_function(p, collector_chain);
    gst_pad_set_event_function(p, collector_event);
    gst_pad_set_active(p, TRUE);
    return p;
}

static void free_collector_pad(GstPad *p, SinkCollector *c)
{
    gst_pad_set_active(p, FALSE);
    gst_object_unref(p);
    if (c->last_buf)
        gst_buffer_unref(c->last_buf);
    g_mutex_clear(&c->lock);
    g_cond_clear(&c->cond);
}

static gboolean wait_collector(SinkCollector *c, guint want_bufs, guint want_eos, gint64 ms)
{
    gint64 end = g_get_monotonic_time() + ms * 1000;
    g_mutex_lock(&c->lock);
    while (c->buffers < want_bufs || c->eos < want_eos) {
        if (!g_cond_wait_until(&c->cond, &c->lock, end))
            break;
    }
    gboolean ok = c->buffers >= want_bufs && c->eos >= want_eos;
    g_mutex_unlock(&c->lock);
    return ok;
}

/* ---- 1. plugin.c (dlopen in forked child before parent registers GTypes) ---- */

static void test_plugin_so_load(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(MUX_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen(%s) failed: %s\n", MUX_PLUGIN_SO, dlerror());
            exit(2);
        }
        typedef const GstPluginDesc *(*GetDescFn)(void);
        typedef void (*RegFn)(void);
        GetDescFn get_desc = (GetDescFn)dlsym(h, "gst_plugin_nvmultistream_get_desc");
        RegFn reg_fn = (RegFn)dlsym(h, "gst_plugin_nvmultistream_register");
        assert(get_desc && get_desc()->name);
        assert(reg_fn);
        reg_fn();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ---- 2. mux_blit.c meta API registration failure in forked child ---- */

static void test_surface_meta_api_fail_child(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        NvBufSurface *s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *b = gst_buffer_new_allocate(NULL, 64, NULL);
        g_fail_meta_api_reg = 1;
        (void)gst_nv_buffer_attach_surface_metadata(b, s, GST_VIDEO_FORMAT_NV12);
        gst_buffer_unref(b);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ---- 3. mux_audio_meta.c & mux_config.cpp faults ---- */

static gpointer um_str_copy_cb(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    (void)user_data;
    return um && um->user_meta_data ? g_strdup((const gchar *)um->user_meta_data) : NULL;
}

static void um_str_release_cb(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    (void)user_data;
    if (um) {
        g_free(um->user_meta_data);
        um->user_meta_data = NULL;
    }
}

static void test_audio_meta_and_config_faults(void)
{
    reset_hooks();
    /* mux_audio_meta.c: 21, 90, 107, 133 */
    g_fail_create_batch_meta = 1;
    assert(gst_nv_mux_audio_batch_meta_new(2) == NULL);
    assert(gst_nv_mux_audio_batch_meta_copy(NULL, NULL) == NULL);
    gst_nv_mux_audio_batch_meta_release(NULL, NULL);
    NvDsBatchMeta *bm = gst_nv_mux_audio_batch_meta_new(2);
    assert(bm != NULL);
    /* Exercise user_meta + classifier_meta deep copy & release (mux_audio_meta.c: 52-67, 114-116)
     */
    {
        NvDsAudioFrameMeta *afm = gst_nv_mux_audio_frame_meta_acquire(bm);
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(bm);
        um->base_meta.meta_type = (NvDsMetaType)(NVDS_START_USER_META + 1);
        um->user_meta_data = g_strdup("u");
        um->base_meta.copy_func = um_str_copy_cb;
        um->base_meta.release_func = um_str_release_cb;
        afm->frame_user_meta_list = g_list_append(afm->frame_user_meta_list, um);
        NvDsClassifierMeta *cm = nvds_acquire_classifier_meta_from_pool(bm);
        NvDsLabelInfo *li = nvds_acquire_label_info_meta_from_pool(bm);
        li->result_class_id = 1;
        nvds_add_label_info_meta_to_classifier(cm, li);
        afm->classifier_meta_list = g_list_append(afm->classifier_meta_list, cm);
        gst_nv_mux_audio_frame_meta_add(bm, afm);
        NvDsBatchMeta *bm_copy = gst_nv_mux_audio_batch_meta_copy(bm, NULL);
        assert(bm_copy != NULL);
        gst_nv_mux_audio_batch_meta_release(bm_copy, NULL);
    }
    GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
    g_fail_add_nvds_meta = 1;
    assert(!gst_nv_mux_audio_batch_meta_attach(b, bm));
    gst_nv_mux_audio_batch_meta_release(bm, NULL);
    gst_buffer_unref(b);

    /* mux_config.cpp: 60 (bad .cfg keyfile), 90-93 (corrupt .yml throws YAML::ParserException) */
    GstNvMuxParsedConfig cfg;
    char bad_cfg[] = "/tmp/mux_bad_cfg_XXXXXX";
    int fd1 = mkstemp(bad_cfg);
    assert(fd1 >= 0);
    const char *bad_ini = "[property\nbroken";
    assert(write(fd1, bad_ini, strlen(bad_ini)) == (ssize_t)strlen(bad_ini));
    close(fd1);
    assert(!gst_nv_mux_config_parse(bad_cfg, 2, &cfg));
    unlink(bad_cfg);

    char bad_yml[] = "/tmp/mux_bad_XXXXXX.yml";
    int fd2 = mkstemps(bad_yml, 4);
    assert(fd2 >= 0);
    const char *corrupt_yaml = "property:\n  - [unclosed: {broken\n";
    assert(write(fd2, corrupt_yaml, strlen(corrupt_yaml)) == (ssize_t)strlen(corrupt_yaml));
    close(fd2);
    assert(!gst_nv_mux_config_parse(bad_yml, 2, &cfg));
    unlink(bad_yml);
    reset_hooks();
}

/* ---- 4. mux_blit.c faults & edge paths ---- */

static void test_mux_blit_faults(void)
{
    reset_hooks();
    NvBufSurfaceColorFormat cf = NVBUF_COLOR_FORMAT_INVALID;
    /* 16, 27-28 */
    assert(!gst_nv_mux_format_to_nvbuf(GST_VIDEO_FORMAT_NV12, NULL));
    assert(!gst_nv_mux_format_to_nvbuf(GST_VIDEO_FORMAT_GRAY8, &cf));

    /* 118-128 (Algo2 area scale), 263, 272, 287, 289, 305-306 */
    GstVideoInfo vi;
    gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_NV12, 16, 16);
    GstBuffer *src_buf = make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0);
    GstVideoFrame vf;
    assert(gst_video_frame_map(&vf, &vi, src_buf, GST_MAP_READ));

    NvBufSurface *dst8 = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
    /* Algo2 downscale 16x16 -> 8x8 */
    assert(gst_nv_mux_blit_frame(&vf, dst8, 0, FALSE, NvBufSurfTransformInter_Algo2));
    /* NULL/oob args (287) */
    assert(!gst_nv_mux_blit_frame(NULL, dst8, 0, FALSE, 0));
    assert(!gst_nv_mux_blit_frame(&vf, dst8, 5, FALSE, 0));
    /* NvBufSurfaceMap fail (289) */
    g_fail_surf_map_at = 1;
    assert(!gst_nv_mux_blit_frame(&vf, dst8, 0, FALSE, 0));
    /* dw == 0 (305-306) */
    dst8->surfaceList[0].width = 0;
    assert(!gst_nv_mux_blit_frame(&vf, dst8, 0, FALSE, 0));
    dst8->surfaceList[0].width = 8;

    /* copy_planes_same_size: n != num_planes (263) and !s || !d (272).
     * With both src and dst width=0, line 295 enters copy_planes_same_size, then line 304
     * exits cleanly on dw==0 without running blit_nearest on corrupt plane metadata. */
    NvBufSurface *dst16 = make_surf(1, 16, 16, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
    {
        GstVideoFrame vf0 = vf;
        vf0.info.width = 0;
        dst16->surfaceList[0].width = 0;
        dst16->surfaceList[0].planeParams.num_planes = 1;
        assert(!gst_nv_mux_blit_frame(&vf0, dst16, 0, FALSE, NvBufSurfTransformInter_Nearest));
        dst16->surfaceList[0].planeParams.num_planes = 2;
        vf0.data[0] = NULL;
        assert(!gst_nv_mux_blit_frame(&vf0, dst16, 0, FALSE, 0));
        dst16->surfaceList[0].width = 16;
    }
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(src_buf);
    NvBufSurfaceDestroy(dst8);
    NvBufSurfaceDestroy(dst16);

    /* surface_meta_transform: 387 (non-copy), 389 (ref fail), 393-395 (add_meta fail) */
    {
        NvBufSurface *s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
        assert(b != NULL);
        GstMeta *m = gst_buffer_get_meta(b, g_type_from_name("GstNvMuxSurfaceMetaAPI"));
        assert(m && m->info && m->info->transform_func);
        GstBuffer *dst = gst_buffer_new();
        /* non-copy quark (387) */
        assert(m->info->transform_func(dst, m, b, g_quark_from_static_string("custom"), NULL));
        /* ref fail (389) */
        g_fail_surf_ref = 1;
        assert(!m->info->transform_func(dst, m, b, _gst_meta_transform_copy, NULL));
        /* add_meta fail (393-395) */
        g_fail_add_meta = 1;
        assert(!m->info->transform_func(dst, m, b, _gst_meta_transform_copy, NULL));
        /* peek via surface meta when qdata is removed (674) */
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                  g_quark_from_static_string("nvbufsurface"), NULL, NULL);
        /* Note: clearing qdata called nvbuf_gst_free once if qdata owned it! So first ref it */
        gst_buffer_unref(dst);
        /* Re-test 674 safely on a copied buffer whose meta owns the ref */
        NvBufSurface *s2 = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *b2 = gst_nv_wrap_surface_as_video_copy(s2, GST_VIDEO_FORMAT_NV12, TRUE);
        GstBuffer *copy = gst_buffer_copy(b2);
        /* Remove non-owning qdata alias from copy -> peek falls through to surface meta (674) */
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(copy),
                                  g_quark_from_static_string("nvbufsurface"), NULL, NULL);
        assert(gst_nv_buffer_peek_surface(copy) == s2);
        gst_buffer_unref(copy);
        gst_buffer_unref(b2);
        gst_buffer_unref(b);
    }

    /* peek_surface NULL (668) and 0 memories (676) */
    assert(gst_nv_buffer_peek_surface(NULL) == NULL);
    GstBuffer *empty = gst_buffer_new();
    assert(gst_nv_buffer_peek_surface(empty) == NULL);
    gst_buffer_unref(empty);

    /* attach_surface_metadata / attach_surface faults: 468, 479, 503, 510, 513-514, 526-527 */
    {
        NvBufSurface *s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *small = gst_buffer_new_allocate(NULL, 4, NULL);
        GstBuffer *okb = make_video_buf(GST_VIDEO_FORMAT_NV12, 8, 8, 0);
        assert(!gst_nv_buffer_attach_surface_metadata(NULL, s, GST_VIDEO_FORMAT_NV12)); /* 468 */
        assert(!gst_nv_buffer_attach_surface(NULL, s, GST_VIDEO_FORMAT_NV12, TRUE));    /* 503 */
        /* add_meta fail (479) */
        g_fail_add_meta = 1;
        assert(!gst_nv_buffer_attach_surface_metadata(okb, s, GST_VIDEO_FORMAT_NV12));
        /* NvBufSurfaceMap fail (510) */
        g_fail_surf_map_at = 1;
        assert(!gst_nv_buffer_attach_surface(okb, s, GST_VIDEO_FORMAT_NV12, TRUE));
        /* gst_video_frame_map fail (513-514) */
        g_fail_vframe_map = 1;
        assert(!gst_nv_buffer_attach_surface(okb, s, GST_VIDEO_FORMAT_NV12, TRUE));
        /* bytes > src_pitch (526-527) */
        guint saved_pitch = s->surfaceList[0].planeParams.pitch[0];
        s->surfaceList[0].planeParams.pitch[0] = 1;
        assert(!gst_nv_buffer_attach_surface(okb, s, GST_VIDEO_FORMAT_NV12, TRUE));
        s->surfaceList[0].planeParams.pitch[0] = saved_pitch;
        /* Successful attach so okb owns s; also test surface_view faults (541, 545-546, 550-551,
         * 564-565) */
        assert(gst_nv_buffer_attach_surface(okb, s, GST_VIDEO_FORMAT_NV12, TRUE));
        assert(gst_nv_buffer_surface_view(small) == NULL); /* 541 */
        g_fail_surf_ref = 1;
        assert(gst_nv_buffer_surface_view(okb) == NULL); /* 541 ref fail */
        g_fail_buf_wrapped = 1;
        assert(gst_nv_buffer_surface_view(okb) == NULL); /* 545-546 */
        g_fail_buf_copy_into = 1;
        assert(gst_nv_buffer_surface_view(okb) == NULL); /* 550-551 */
        g_fail_parent_meta = 1;
        assert(gst_nv_buffer_surface_view(okb) == NULL); /* 564-565 */
        gst_buffer_unref(small);
        gst_buffer_unref(okb);
    }

    /* gst_nv_wrap_surface_as_video_copy faults: 579, 583-590, 600-601, 459/605-607, 615-617,
     * 621-624, 628, 632, 635-639, 646, 648 */
    {
        assert(gst_nv_wrap_surface_as_video_copy(NULL, GST_VIDEO_FORMAT_NV12, TRUE) ==
               NULL); /*579*/
        /* UNKNOWN format fallback wrapper (583-590) */
        NvBufSurface *s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_UNKNOWN, TRUE);
        assert(b != NULL);
        gst_buffer_unref(b);

        /* alloc fail (600-601) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        g_fail_buf_alloc = 1;
        assert(gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE) == NULL);

        /* wrap_surface_memory fail (459, 605-607) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        g_fail_mem_wrapped = 1;
        assert(gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, FALSE) == NULL);

        /* NvBufSurfaceMap fail (615-617) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        g_fail_surf_map_at = 1;
        assert(gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE) == NULL);

        /* gst_video_frame_map fail (621-624) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        g_fail_vframe_map = 1;
        assert(gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE) == NULL);

        /* n > GST_VIDEO_FRAME_N_PLANES (628): NV12 surf (2 planes) -> RGBA dst (1 plane) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_RGBA, TRUE);
        assert(b != NULL);
        gst_buffer_unref(b);

        /* bytes > ds (648): RGBA surf (bpp=4, bytes=32) -> NV12 dst (stride=8) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
        b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
        assert(b != NULL);
        gst_buffer_unref(b);

        /* bytes > ss (646): shrink pitch[0] = 1 */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        s->surfaceList[0].planeParams.pitch[0] = 1;
        b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
        assert(b != NULL);
        gst_buffer_unref(b);

        /* !s && sp->dataPtr fallback (632) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        g_fake_surf_map_null = 1;
        b = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
        g_fake_surf_map_null = 0;
        assert(b != NULL);
        gst_buffer_unref(b);

        /* !s && !sp->dataPtr -> NULL (635-639) */
        s = make_surf(1, 8, 8, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        void *saved_dp = s->surfaceList[0].dataPtr;
        s->surfaceList[0].dataPtr = NULL;
        g_fake_surf_map_null = 1;
        /* Restore dataPtr before destroy? wrap calls NvBufSurfaceDestroy(s), which frees
         * batch->items[0].sys (not surfaceList[0].dataPtr), so setting dataPtr=NULL is leak-free */
        (void)saved_dp;
        assert(gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE) == NULL);
        g_fake_surf_map_null = 0;
    }
    reset_hooks();
}

/* ---- 5. gstnvstreamdemux.c faults & edge paths ---- */

static gpointer lat_copy_cb(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = data;
    NvDsMetaCompLatency *l = g_memdup2(um->user_meta_data, sizeof(NvDsMetaCompLatency));
    return l;
}

static void lat_release_cb(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = data;
    g_free(um->user_meta_data);
}

static void test_demux_faults(void)
{
    reset_hooks();
    GstElement *demux = gst_element_factory_make("nvstreamdemux", "demux_f");
    assert(demux != NULL);
    assert(gst_element_set_state(demux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
    GstPad *sink = gst_element_get_static_pad(demux, "sink");
    assert(sink != NULL);

    /* request_new_pad bad name (647-648), duplicate (652-654), release bad pad (672) */
    GstElementClass *dec = GST_ELEMENT_GET_CLASS(demux);
    GstPadTemplate *stmpl = gst_element_class_get_pad_template(dec, "src_%u");
    assert(dec->request_new_pad(demux, stmpl, "bad", NULL) == NULL);
    assert(dec->request_new_pad(demux, stmpl, NULL, NULL) == NULL);
    GstPad *src0 = gst_element_request_pad_simple(demux, "src_0");
    assert(src0 != NULL);
    assert(dec->request_new_pad(demux, stmpl, "src_0", NULL) == NULL);
    dec->release_pad(demux, sink); /* 672: name "sink" != src_%u */

    /* derive_src_caps when !sink_caps (123) + structure_get_uint_any int & missing (463-465, 467)
     */
    {
        GstStructure *st = gst_structure_new("update-caps", "stream-id", G_TYPE_INT, 0, "width-val",
                                             G_TYPE_INT, 32, NULL);
        GstEvent *uev = gst_event_new_custom((GstEventType)GST_NVEVENT_UPDATE_CAPS, st);
        assert(gst_pad_send_event(sink, uev));
    }

    /* gst_nvstreamdemux_chain: no batch meta (411-413) */
    GstBuffer *nob = gst_buffer_new_allocate(NULL, 16, NULL);
    assert(gst_pad_chain(sink, nob) == GST_FLOW_ERROR);

    /* src_0 unlinked (432-433), missing src_99 (430), !fm (424) */
    {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *bm = nvds_create_batch_meta(3);
        NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm);
        f0->pad_index = 0;
        nvds_add_frame_meta_to_batch(bm, f0);
        NvDsFrameMeta *f1 = nvds_acquire_frame_meta_from_pool(bm);
        f1->pad_index = 99;
        nvds_add_frame_meta_to_batch(bm, f1);
        bm->num_frames_in_batch = 3; /* 3rd slot has !fm -> 424 */
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        assert(gst_pad_chain(sink, b) == GST_FLOW_OK);
    }

    /* Link src_0 to collector; push without sink caps -> !gst_pad_has_current_caps (437-438) */
    SinkCollector c0;
    GstPad *cp0 = make_collector_pad(&c0);
    assert(gst_pad_link(src0, cp0) == GST_PAD_LINK_OK);
    {
        GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm);
        f0->pad_index = 0;
        nvds_add_frame_meta_to_batch(bm, f0);
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        assert(gst_pad_chain(sink, b) == GST_FLOW_OK);
    }

    /* split_frames with src_surf==NULL & !have_info (293-295): manually put caps on src0 */
    {
        GstCaps *c = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width",
                                         G_TYPE_INT, 16, "height", G_TYPE_INT, 16, NULL);
        assert(gst_pad_push_event(src0, gst_event_new_stream_start("s0")));
        assert(gst_pad_push_event(src0, gst_event_new_caps(c)));
        gst_caps_unref(c);

        GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm);
        f0->pad_index = 0;
        nvds_add_frame_meta_to_batch(bm, f0);
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        /* Also test GST_FLOW_NOT_LINKED -> OK (451) */
        c0.next_ret = GST_FLOW_NOT_LINKED;
        assert(gst_pad_chain(sink, b) == GST_FLOW_OK);
        c0.next_ret = GST_FLOW_OK;
    }

    /* Send real sink CAPS with num-surfaces-per-frame=2, then UPDATE_CAPS for stream 1 before
     * requesting src_1 so caps_for_index hits pad_caps (141) */
    {
        GstCaps *caps =
            gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                                16, "height", G_TYPE_INT, 16, "framerate", GST_TYPE_FRACTION, 30, 1,
                                "num-surfaces-per-frame", G_TYPE_INT, 2, NULL);
        assert(gst_pad_send_event(sink, gst_event_new_caps(caps)));
        gst_caps_unref(caps);
        GstStructure *st =
            gst_structure_new("update-caps", "stream-id", G_TYPE_UINT, 1u, "width-val", G_TYPE_UINT,
                              16u, "height-val", G_TYPE_UINT, 16u, NULL);
        assert(gst_pad_send_event(sink,
                                  gst_event_new_custom((GstEventType)GST_NVEVENT_UPDATE_CAPS, st)));
        GstPad *src1 = gst_element_request_pad_simple(demux, "src_1");
        SinkCollector c1;
        GstPad *cp1 = make_collector_pad(&c1);
        assert(gst_pad_link(src1, cp1) == GST_PAD_LINK_OK);

        /* split_frames: src_surf==NULL & have_info & format_to_nvbuf fail (286-290) + nspf=2
         * with only 1 frame meta in list (328) + copy_latency_metas (229, 234, 237) */
        GstBuffer *b = gst_buffer_new_allocate(NULL, 16, NULL);
        NvDsBatchMeta *bm = nvds_create_batch_meta(2);
        NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm);
        f0->pad_index = 1;
        f0->frame_num = 7;
        nvds_add_frame_meta_to_batch(bm, f0);
        bm->num_frames_in_batch = 2; /* n=2, but only 1 item in list -> 328 */
        /* non-latency batch user meta (229) */
        NvDsUserMeta *u0 = nvds_acquire_user_meta_from_pool(bm);
        u0->base_meta.meta_type = (NvDsMetaType)(NVDS_START_USER_META + 1);
        nvds_add_user_meta_to_batch(bm, u0);
        /* latency meta with copy_func == NULL (234) */
        NvDsUserMeta *u1 = nvds_acquire_user_meta_from_pool(bm);
        u1->base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
        NvDsMetaCompLatency l1 = {0};
        l1.source_id = 1;
        l1.frame_num = 7;
        u1->user_meta_data = &l1;
        u1->base_meta.copy_func = NULL;
        nvds_add_user_meta_to_batch(bm, u1);
        /* latency meta with valid copy_func, fail acquire_user_meta_from_pool (237) */
        NvDsUserMeta *u2 = nvds_acquire_user_meta_from_pool(bm);
        u2->base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
        NvDsMetaCompLatency *l2 = g_new0(NvDsMetaCompLatency, 1);
        l2->source_id = 1;
        l2->frame_num = 7;
        u2->user_meta_data = l2;
        u2->base_meta.copy_func = lat_copy_cb;
        u2->base_meta.release_func = lat_release_cb;
        nvds_add_user_meta_to_batch(bm, u2);
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        g_fail_fmt_to_nvbuf = 1;
        g_fail_acq_user_meta = 1;
        assert(gst_pad_chain(sink, b) == GST_FLOW_OK);
        reset_hooks();

        /* copy_slot map src fail (250) & map dst fail (252-253) + split_frames create fail (301,
         * 443-446) + wrap fail (312) */
        for (int mode = 0; mode < 4; mode++) {
            NvBufSurface *s = make_surf(1, 16, 16, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
            GstBuffer *sb = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
            NvDsBatchMeta *sbm = nvds_create_batch_meta(1);
            NvDsFrameMeta *sf = nvds_acquire_frame_meta_from_pool(sbm);
            sf->pad_index = 1;
            nvds_add_frame_meta_to_batch(sbm, sf);
            NvDsMeta *sm = gst_buffer_add_nvds_meta(sb, sbm, NULL, nvds_batch_meta_copy_func,
                                                    nvds_batch_meta_release_func);
            sm->meta_type = NVDS_BATCH_GST_META;
            if (mode == 0)
                g_fail_surf_map_at = 1; /* copy_slot map src fail (250) */
            else if (mode == 1)
                g_fail_surf_map_at = 2; /* copy_slot map dst fail (252-253) */
            else if (mode == 2)
                g_fail_surf_create = 1; /* NvBufSurfaceCreate fail (301, 443-446) */
            else
                g_fail_buf_alloc = 1; /* wrap fail (312, 443-446) */
            GstFlowReturn fr = gst_pad_chain(sink, sb);
            assert(mode < 2 ? fr == GST_FLOW_OK : fr == GST_FLOW_ERROR);
            reset_hooks();
        }

        /* chain_audio faults: 355-357, 366-369, 385, 390, 393 */
        GstCaps *acaps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE",
                                             "layout", G_TYPE_STRING, "interleaved", "channels",
                                             G_TYPE_INT, 1, "rate", G_TYPE_INT, 16000, NULL);
        gst_caps_set_features(acaps, 0, gst_caps_features_new("memory:NVMM", NULL));
        assert(gst_pad_send_event(sink, gst_event_new_caps(acaps)));
        gst_caps_unref(acaps);

        /* Too-small audio buffer -> 355-357 */
        assert(gst_pad_chain(sink, gst_buffer_new_allocate(NULL, 4, NULL)) == GST_FLOW_ERROR);

        /* Multi-entry NvBufAudio: entry 0 missing/zero (366-369), entry 1 -> src_0 (returns
         * FLOW_ERROR -> 390, 393), entry 2 -> src_1 (dropped because ret==FLOW_ERROR -> 385) */
        NvBufAudio ab = {0};
        guint8 pcm[16] = {1, 2, 3, 4};
        NvBufAudioParams ap[4];
        memset(ap, 0, sizeof(ap));
        ap[0].sourceId = 0;
        ap[0].dataPtr = NULL;
        ap[0].dataSize = 0; /* src0 linked -> unrefs src (366-369) */
        ap[1].sourceId = 99;
        ap[1].dataPtr = pcm;
        ap[1].dataSize = 16; /* no src_99 (366) */
        ap[2].sourceId = 0;
        ap[2].dataPtr = pcm;
        ap[2].dataSize = 16;
        ap[3].sourceId = 1;
        ap[3].dataPtr = pcm;
        ap[3].dataSize = 16;
        ab.batchSize = 4;
        ab.numFilled = 4;
        ab.audioBuffers = ap;
        GstBuffer *abuf = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &ab, sizeof(ab), 0,
                                                      sizeof(ab), NULL, NULL);
        c0.next_ret = GST_FLOW_ERROR;
        assert(gst_pad_chain(sink, abuf) == GST_FLOW_ERROR);
        c0.next_ret = GST_FLOW_OK;

        gst_pad_unlink(src1, cp1);
        free_collector_pad(cp1, &c1);
        gst_element_release_request_pad(demux, src1);
        gst_object_unref(src1);
    }

    gst_element_set_state(demux, GST_STATE_NULL);
    gst_pad_unlink(src0, cp0);
    free_collector_pad(cp0, &c0);
    gst_element_release_request_pad(demux, src0);
    gst_object_unref(src0);
    gst_object_unref(sink);
    gst_object_unref(demux);
    reset_hooks();
}

/* ---- 6. gstnvstreammux.c faults & edge paths ---- */

static gboolean fail_activate_mode(GstPad *pad, GstObject *parent, GstPadMode mode, gboolean active)
{
    (void)pad;
    (void)parent;
    (void)mode;
    (void)active;
    return FALSE;
}

typedef struct {
    GstElement *mux;
    GstPad *sinkpad;
    int mode; /* 1=send FLUSH_START, 2=send FLUSH_STOP + EOS */
    int fired;
} LatencyProbeCtx;

static GstPadProbeReturn latency_query_probe(GstPad *pad, GstPadProbeInfo *info, gpointer udata)
{
    LatencyProbeCtx *ctx = udata;
    GstQuery *q = GST_PAD_PROBE_INFO_QUERY(info);
    if (GST_QUERY_TYPE(q) == GST_QUERY_LATENCY && !ctx->fired) {
        ctx->fired = 1;
        if (ctx->mode == 1) {
            gst_pad_send_event(pad, gst_event_new_flush_start());
        }
        else if (ctx->mode == 2) {
            /* Drain this pad's single queued frame without setting mux->flushing, mark EOS
             * non-blockingly via no-pipeline-eos, then enable pipeline EOS -> sets eos_requested */
            gst_pad_send_event(pad, gst_event_new_flush_stop(TRUE));
            gst_pad_send_event(pad, gst_event_new_eos());
            g_object_set(ctx->mux, "drop-pipeline-eos", FALSE, NULL);
        }
        gst_query_set_latency(q, FALSE, 0, GST_CLOCK_TIME_NONE);
        return GST_PAD_PROBE_HANDLED;
    }
    return GST_PAD_PROBE_OK;
}

static void test_mux_pad_prop_lifecycle_faults(void)
{
    reset_hooks();
    GstElement *mux = gst_element_factory_make("nvstreammux", "mux_lp");
    assert(mux != NULL);

    /* Invalid pad name (2032-2033) & duplicate sink_0 / sink_audio_0 (2046-2050) */
    GstElementClass *mec = GST_ELEMENT_GET_CLASS(mux);
    GstPadTemplate *vtmpl = gst_element_class_get_pad_template(mec, "sink_%u");
    GstPadTemplate *atmpl = gst_element_class_get_pad_template(mec, "sink_audio_%u");
    assert(mec->request_new_pad(mux, vtmpl, "bogus", NULL) == NULL);
    GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *a0 = gst_element_request_pad_simple(mux, "sink_audio_0");
    assert(s0 && a0);
    assert(mec->request_new_pad(mux, vtmpl, "sink_0", NULL) == NULL);
    assert(mec->request_new_pad(mux, atmpl, "sink_audio_0", NULL) == NULL);

    /* Nonexistent config-file-path (324) */
    g_object_set(mux, "config-file-path", "/nonexistent/mux_cfg_missing.txt", NULL);

    /* Invalid property ID default branches (2317-2318, 2392-2393) */
    GObjectClass *oc = G_OBJECT_GET_CLASS(mux);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    GParamSpec *ps = g_param_spec_uint("dummy", "d", "d", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(mux), 9999, &v, ps);
    oc->get_property(G_OBJECT(mux), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* Exercise num-surfaces-per-frame, frame-num-reset-on-stream-reset, frame-duration set/get */
    guint64 fd_val = 0;
    g_object_set(mux, "num-surfaces-per-frame", 2, "frame-num-reset-on-stream-reset", TRUE,
                 "frame-duration", (guint64)33, NULL);
    g_object_get(mux, "frame-duration", &fd_val, NULL);
    assert(fd_val == 33);
    g_object_set(mux, "frame-duration", (guint64)GST_CLOCK_TIME_NONE, NULL);

    /* caps_are_audio empty caps (1710), parse_audio_caps failures (779, 784, 793, 796, 803,
     * 1867-1868) — invoke pad eventfunc directly to bypass template accept-caps precheck */
    GstCaps *empty_caps = gst_caps_new_empty();
    GstEvent *ec1 = gst_event_new_custom(
        GST_EVENT_CAPS, gst_structure_new("GstEventCaps", "caps", GST_TYPE_CAPS, empty_caps, NULL));
    GstEvent *ec2 = gst_event_new_custom(
        GST_EVENT_CAPS, gst_structure_new("GstEventCaps", "caps", GST_TYPE_CAPS, empty_caps, NULL));
    (void)GST_PAD_EVENTFUNC(s0)(s0, GST_OBJECT(mux), ec1);
    (void)GST_PAD_EVENTFUNC(a0)(a0, GST_OBJECT(mux), ec2);
    gst_caps_unref(empty_caps);

    GstCaps *vid_caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width",
                                            G_TYPE_INT, 16, "height", G_TYPE_INT, 16, NULL);
    (void)GST_PAD_EVENTFUNC(a0)(a0, GST_OBJECT(mux), gst_event_new_caps(vid_caps)); /* 792 */
    gst_caps_unref(vid_caps);

    GstCaps *nofmt_a = gst_caps_new_simple("audio/x-raw", "rate", G_TYPE_INT, 16000, "channels",
                                           G_TYPE_INT, 1, NULL);
    (void)GST_PAD_EVENTFUNC(a0)(a0, GST_OBJECT(mux), gst_event_new_caps(nofmt_a)); /* 775, 799 */
    gst_caps_unref(nofmt_a);

    GstCaps *f32_a = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "F32LE", "layout",
                                         G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, 16000,
                                         "channels", G_TYPE_INT, 1, NULL);
    (void)GST_PAD_EVENTFUNC(a0)(a0, GST_OBJECT(mux), gst_event_new_caps(f32_a)); /* 779 */
    gst_caps_unref(f32_a);

    GstCaps *badfmt_a = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S24LE", "rate",
                                            G_TYPE_INT, 16000, "channels", G_TYPE_INT, 1, NULL);
    assert(!GST_PAD_EVENTFUNC(s0)(s0, GST_OBJECT(mux),
                                  gst_event_new_caps(badfmt_a))); /* 780, 799, 1834-1835 */
    gst_caps_unref(badfmt_a);

    /* Duplicate audio STREAM_START / CAPS / SEGMENT on sink_audio_1 (1838-1839, 1896-1897,
     * 1931-1932) */
    GstPad *a1 = gst_element_request_pad_simple(mux, "sink_audio_1");
    GstCaps *acaps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout",
                                         G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, 16000,
                                         "channels", G_TYPE_INT, 1, NULL);
    GstSegment aseg;
    gst_segment_init(&aseg, GST_FORMAT_TIME);
    assert(gst_pad_send_event(a0, gst_event_new_stream_start("a0")));
    assert(gst_pad_send_event(a1, gst_event_new_stream_start("a1"))); /* 1838-1839 */
    assert(gst_pad_send_event(a0, gst_event_new_caps(acaps)));
    assert(gst_pad_send_event(a1, gst_event_new_caps(acaps))); /* 1896-1897 */
    assert(gst_pad_send_event(a0, gst_event_new_segment(&aseg)));
    assert(gst_pad_send_event(a1, gst_event_new_segment(&aseg))); /* 1931-1932 */
    gst_caps_unref(acaps);

    /* frame_num_reset_on_eos (1948) + EOS fallback when !loop_alive (1965-1966, 1971-1972) */
    g_object_set(mux, "frame-num-reset-on-eos", TRUE, NULL);
    assert(gst_pad_send_event(s0, gst_event_new_eos()));
    assert(gst_pad_send_event(a0, gst_event_new_eos()));
    (void)gst_pad_send_event(a1, gst_event_new_eos()); /* all pads EOS while !loop_alive */

    /* release_pad when !loop_alive: STREAM_EOS for video (2131-2132, 2145, 2149) and aux
     * (2146-2147) */
    gst_element_release_request_pad(mux, a1);
    gst_object_unref(a1);
    gst_element_release_request_pad(mux, a0);
    gst_object_unref(a0);
    gst_element_release_request_pad(mux, s0);
    gst_object_unref(s0);

    /* chain with mpad == NULL (1770-1771) */
    GstPad *s1 = gst_element_request_pad_simple(mux, "sink_1");
    gpointer saved_mpad = gst_pad_get_element_private(s1);
    gst_pad_set_element_private(s1, NULL);
    assert(gst_pad_chain(s1, gst_buffer_new_allocate(NULL, 16, NULL)) == GST_FLOW_ERROR);
    gst_pad_set_element_private(s1, saved_mpad);

    /* change_state parent failure (2205) via failing pad activate_mode */
    gst_pad_set_active(s1, FALSE);
    gst_pad_set_activatemode_function(s1, fail_activate_mode);
    assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE);
    gst_element_set_state(mux, GST_STATE_NULL);
    gst_element_release_request_pad(mux, s1);
    gst_object_unref(s1);
    gst_object_unref(mux);

    /* finalize with loop_thread still running and sink pad still attached (2401-2406, 2415) */
    GstElement *mux2 = gst_element_factory_make("nvstreammux", "mux_fin");
    g_object_set(mux2, "batch-size", 1, "width", 16, "height", 16, NULL);
    GstPad *fs0 = gst_element_request_pad_simple(mux2, "sink_0");
    assert(gst_element_set_state(mux2, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
    gst_object_unref(fs0);
    /* Directly finalize while thread & sink still active (note: expected GStreamer refcount drop)
     */
    gst_object_unref(mux2);
    reset_hooks();
}

static void test_mux_video_batch_faults(void)
{
    reset_hooks();
    /* Each sub-case pushes into a fresh nvstreammux with a collector on src */
    /* A: batch-size=0 wait (1595-1596) + EOS clear (1575, 1516) */
    {
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_bs0");
        g_object_set(mux, "batch-size", 0, "width", 16, "height", 16, NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0)) == GST_FLOW_OK);
        g_usleep(30000); /* let mux_loop hit batch_size==0 wait (1595-1596) */
        assert(gst_pad_send_event(s0, gst_event_new_eos()));
        assert(wait_collector(&col, 0, 1, 2000));
        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);
        gst_object_unref(mux);
    }

    /* B: FLUSH_START + FLUSH_STOP (1570-1571, 1976-1983, 2002-2010) + pending_clear audio (534)
     * + release_pad PAD_DELETED when !loop_alive (2143) + make_src_caps fmt_to_str NULL (764) +
     * now_ntp_ns negative (730) + form_batch: fmt_to_nvbuf fail (849), pool_set_active fail (869),
     * recycled SYSTEM surface match (918), recycled NvDsMeta removal (1045) */
    {
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_fl");
        g_object_set(mux, "batch-size", 4, "batched-push-timeout", -1, "width", 16, "height", 16,
                     "buffer-pool-size", 1, NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        GstPad *a0 = gst_element_request_pad_simple(mux, "sink_audio_0");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);

        /* make_src_caps gst_video_format_to_string NULL (764) */
        g_fail_fmt_to_str = 2; /* 1st is in push_video_setup, 2nd is in make_src_caps */
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);
        reset_hooks();

        /* Queue 1 video + 1 audio buf, then FLUSH_START (1976-1983, 1570-1571, 534) & FLUSH_STOP
         * (2002-2010) */
        g_neg_real_time = 1; /* 730 */
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0)) == GST_FLOW_OK);
        assert(gst_pad_chain(a0, gst_buffer_new_allocate(NULL, 64, NULL)) == GST_FLOW_OK);
        g_usleep(20000);
        assert(gst_pad_send_event(s0, gst_event_new_flush_start()));
        g_usleep(30000);
        assert(gst_pad_send_event(s0, gst_event_new_flush_stop(TRUE)));

        /* Batch 1: batch-size=1, pool_set_active fails (869), fmt_to_nvbuf fails (849),
         * CUDA_DEVICE NvBufSurfaceCreate fails -> falls back to SYSTEM and succeeds */
        g_object_set(mux, "batch-size", 1, NULL);
        g_fail_pool_active = 1;
        g_fail_fmt_to_nvbuf = 1;
        g_fail_surf_create = 1;
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 1000)) ==
               GST_FLOW_OK);
        assert(wait_collector(&col, 1, 0, 2000));
        reset_hooks();
        /* Release batch 1 buffer so pool (size=1) can recycle it for batch 2 */
        g_mutex_lock(&col.lock);
        gst_clear_buffer(&col.last_buf);
        g_mutex_unlock(&col.lock);

        /* Batch 2: creates pool (size=1), CUDA_DEVICE fails -> SYSTEM attached to pool buffer.
         * Mark NvDsMeta POOLED before returning buffer so pool preserves it and Batch 3 hits 1028
         */
        g_fail_surf_create = 1;
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 2000)) ==
               GST_FLOW_OK);
        assert(wait_collector(&col, 2, 0, 2000));
        reset_hooks();
        g_mutex_lock(&col.lock);
        if (col.last_buf) {
            GstMeta *nm = (GstMeta *)gst_buffer_get_nvds_meta(col.last_buf);
            if (nm)
                GST_META_FLAG_SET(nm, GST_META_FLAG_POOLED);
        }
        gst_clear_buffer(&col.last_buf);
        g_mutex_unlock(&col.lock);

        /* Batch 3: recycles pool buffer -> hits SYSTEM surface match (918) AND removes old NvDsMeta
         * (1028) */
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 3000)) ==
               GST_FLOW_OK);
        assert(wait_collector(&col, 3, 0, 2000));

        /* Now force a fatal error so mux_loop stops while s0 was announced -> release_pad sends
         * PAD_DELETED directly (2143) */
        col.next_ret = GST_FLOW_ERROR;
        (void)gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 4000));
        g_usleep(50000);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);

        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, a0);
        gst_object_unref(a0);
        gst_object_unref(mux);
    }

    /* C: form_batch failure modes:
     *   0: buf_alloc NULL (886)
     *   1: both NvBufSurfaceCreate fail (923-924)
     *   2: attach_surface_metadata fail (931-932)
     *   3: attach_surface fail (1040-1042)
     *   4: surface_view fail on CUDA_DEVICE (1061)
     */
    for (int mode = 0; mode < 5; mode++) {
        reset_hooks();
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_fb");
        g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, NULL);
        if (mode != 4)
            g_hide_hip = 1;
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);

        GstBuffer *inb = make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0);
        if (mode == 0) {
            g_fail_pool_active = 1;
            g_fail_buf_alloc = 1; /* 886 */
        }
        else if (mode == 1) {
            g_fail_surf_create = 2; /* 923-924 */
        }
        else if (mode == 2) {
            g_fail_add_meta = 1; /* 931-932 */
        }
        else if (mode == 3) {
            g_fail_surf_map_at = 2; /* 1st map in blit_frame, 2nd in attach_surface -> 1040-1042 */
        }
        else if (mode == 4) {
            g_fail_parent_meta = 1; /* 1061 (on GPU CUDA_DEVICE) */
        }
        assert(gst_pad_chain(s0, inb) == GST_FLOW_OK);
        g_usleep(50000);
        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);
        gst_object_unref(mux);
        reset_hooks();
    }

    /* D: GPU HIP async composition fault paths (only when HIP available):
     *   0: native_device_only + 2nd frame compose_frame_async fails -> 973-978
     *   1: mixed (device + host) + host compose_frame fails -> synchronize ok -> host blit
     * (981-982) 2: mixed (device + host) + host compose_frame fails + synchronize fails -> 983-986
     *   3: native_device_only + end-of-batch hip_synchronize fails -> 1026-1029
     */
    if (__real_gst_nv_mux_hip_available()) {
        for (int mode = 0; mode < 4; mode++) {
            reset_hooks();
            GstElement *mux = gst_element_factory_make("nvstreammux", "mux_hipf");
            g_object_set(mux, "batch-size", 2, "width", 16, "height", 16, NULL);
            GstPad *src = gst_element_get_static_pad(mux, "src");
            SinkCollector col;
            GstPad *cp = make_collector_pad(&col);
            assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
            GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
            assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
            push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, TRUE);

            GstBuffer *b0 =
                make_dev_video_buf(GST_VIDEO_FORMAT_NV12, NVBUF_COLOR_FORMAT_NV12, 16, 16, 0);
            GstBuffer *b1 = (mode == 0 || mode == 3)
                                ? make_dev_video_buf(GST_VIDEO_FORMAT_NV12, NVBUF_COLOR_FORMAT_NV12,
                                                     16, 16, 1000)
                                : make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 1000);
            if (mode == 0)
                g_fail_hip_async_at = 2; /* 1st sets batch_hip_pending, 2nd fails -> 973-978 */
            else if (mode == 1)
                g_fail_hip_compose = 1; /* 981-982 -> host blit succeeds */
            else if (mode == 2) {
                g_fail_hip_compose = 1;
                g_fail_hip_sync = 1; /* 983-986 */
            }
            else if (mode == 3) {
                g_fail_hip_sync = 1; /* 1026-1029 */
            }
            assert(gst_pad_chain(s0, b0) == GST_FLOW_OK);
            assert(gst_pad_chain(s0, b1) == GST_FLOW_OK);
            if (mode == 1)
                assert(wait_collector(&col, 1, 0, 2000));
            else
                g_usleep(50000);
            gst_element_set_state(mux, GST_STATE_NULL);
            gst_pad_unlink(src, cp);
            free_collector_pad(cp, &col);
            gst_object_unref(src);
            gst_element_release_request_pad(mux, s0);
            gst_object_unref(s0);
            gst_object_unref(mux);
            reset_hooks();
        }
    }
    reset_hooks();
}

static void test_mux_audio_and_sync_faults(void)
{
    reset_hooks();

    /* A: aux audio queue_ready timeout<0 (1401-1402), timeout>=0 (1403, 1621), eos_due (1447),
     * unlinked src_audio (1236-1237), push_deferred_events aux (1545) & flushing skip (1539) */
    {
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_aux");
        g_object_set(mux, "batch-size", 4, "batched-push-timeout", -1, NULL);
        GstPad *a0 = gst_element_request_pad_simple(mux, "sink_audio_0");
        GstPad *a1 = gst_element_request_pad_simple(mux, "sink_audio_1");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        GstCaps *acaps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE",
                                             "layout", G_TYPE_STRING, "interleaved", "rate",
                                             G_TYPE_INT, 16000, "channels", G_TYPE_INT, 1, NULL);
        assert(gst_pad_send_event(a0, gst_event_new_stream_start("a0")));
        assert(gst_pad_send_event(a0, gst_event_new_caps(acaps)));
        gst_caps_unref(acaps);

        /* A1: timeout=20000 -> wait deadline for pending_audio (1588) then timeout (1403) ->
         * src_audio unlinked (1236-1237) */
        g_object_set(mux, "batched-push-timeout", 20000, NULL);
        assert(gst_pad_chain(a0, gst_buffer_new_allocate(NULL, 64, NULL)) == GST_FLOW_OK);
        g_usleep(50000);
        /* A2: timeout=-1, 1 buffer < batch_size=4 -> hits 1401-1402 */
        g_object_set(mux, "batched-push-timeout", -1, NULL);
        assert(gst_pad_chain(a0, gst_buffer_new_allocate(NULL, 64, NULL)) == GST_FLOW_OK);
        g_usleep(20000);
        /* Send EOS on a0 & a1 -> audio_ready eos_due (1447) */
        assert(gst_pad_send_event(a0, gst_event_new_eos()));
        assert(gst_pad_send_event(a1, gst_event_new_eos()));

        /* Reset via FLUSH_START/STOP, then test release_pad aux deferred_events (1512) */
        (void)gst_pad_send_event(a0, gst_event_new_flush_start());
        (void)gst_pad_send_event(a1, gst_event_new_flush_start());
        (void)gst_pad_send_event(a0, gst_event_new_flush_stop(TRUE));
        (void)gst_pad_send_event(a1, gst_event_new_flush_stop(TRUE));
        g_object_set(mux, "drop-pipeline-eos", TRUE, "batch-size", 4, "batched-push-timeout", -1,
                     NULL);
        /* Fresh sink_audio_2 (stream_eos_sent == FALSE): hold a queued buffer so next_stream_eos
         * waits, mark EOS, then set FLUSHING & release so release_pad enqueues aux STREAM_EOS into
         * deferred_events -> hits push_deferred_events line 1512! */
        GstPad *a2 = gst_element_request_pad_simple(mux, "sink_audio_2");
        assert(gst_pad_chain(a2, gst_buffer_new_allocate(NULL, 64, NULL)) == GST_FLOW_OK);
        assert(gst_pad_send_event(a2, gst_event_new_eos()));
        GST_PAD_SET_FLUSHING(a2);
        gst_element_release_request_pad(mux, a2);
        gst_object_unref(a2);
        g_usleep(30000);
        gst_element_release_request_pad(mux, a0);
        gst_object_unref(a0);
        gst_element_release_request_pad(mux, a1);
        gst_object_unref(a1);
        gst_element_set_state(mux, GST_STATE_NULL);
        gst_object_unref(mux);
    }

    /* B: NVMM audio re-batch faults: append_nvmm_audio map fail (1099), overflow break (1104),
     * NULL dataPtr (1109), no src_bm (1126-1128), meta attach fail (1188), queue_take overflow
     * (1422) */
    {
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_anvmm");
        g_object_set(mux, "batch-size", 3, "batched-push-timeout", 20000, NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);

        GstCaps *acaps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE",
                                             "layout", G_TYPE_STRING, "interleaved", "rate",
                                             G_TYPE_INT, 16000, "channels", G_TYPE_INT, 1, NULL);
        gst_caps_set_features(acaps, 0, gst_caps_features_new("memory:NVMM", NULL));
        assert(gst_pad_send_event(s0, gst_event_new_stream_start("an0")));
        assert(gst_pad_send_event(s0, gst_event_new_caps(acaps)));
        gst_caps_unref(acaps);

        /* Two 2-entry NVMM audio batches -> 2+2 > batch_size(3) -> hits queue_take 1422!
         * Also has no NvDsBatchMeta -> hits 1126-1128, and entry 1 has dataPtr==NULL -> 1109! */
        static guint8 pcm[16] = {1, 2, 3, 4};
        NvBufAudio ab1 = {0}, ab2 = {0};
        NvBufAudioParams ap1[2], ap2[2];
        memset(ap1, 0, sizeof(ap1));
        memset(ap2, 0, sizeof(ap2));
        ap1[0].sourceId = 0;
        ap1[0].channels = 1;
        ap1[0].bpf = 2;
        ap1[0].rate = 16000;
        ap1[0].dataPtr = pcm;
        ap1[0].dataSize = 16;
        ap1[1].sourceId = 0;
        ap1[1].channels = 1;
        ap1[1].bpf = 2;
        ap1[1].rate = 16000;
        ap1[1].dataPtr = NULL;
        ap1[1].dataSize = 0; /* 1109 */
        ab1.batchSize = 2;
        ab1.numFilled = 2;
        ab1.audioBuffers = ap1;
        ap2[0] = ap1[0];
        ap2[1] = ap1[0];
        ab2.batchSize = 2;
        ab2.numFilled = 2;
        ab2.audioBuffers = ap2;

        GstBuffer *b1 = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &ab1, sizeof(ab1), 0,
                                                    sizeof(ab1), NULL, NULL);
        GstBuffer *b2 = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &ab2, sizeof(ab2), 0,
                                                    sizeof(ab2), NULL, NULL);
        assert(gst_pad_chain(s0, b1) == GST_FLOW_OK);
        assert(gst_pad_chain(s0, b2) == GST_FLOW_OK);
        assert(wait_collector(&col, 2, 0, 2000));

        /* Batch-size=1 + fail nvmm_audio_entries map once -> it->slots=1 while in->numFilled=2 ->
         * hits 1104 (out->numFilled >= out->batchSize)! And fail add_nvds_meta -> 1188! */
        g_object_set(mux, "batch-size", 1, NULL);
        GstBuffer *b3 = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &ab1, sizeof(ab1), 0,
                                                    sizeof(ab1), NULL, NULL);
        g_fail_buf_map_at = 1;    /* fails in nvmm_audio_entries -> slots=1; succeeds in append */
        g_fail_add_nvds_meta = 1; /* hits 1188 */
        assert(gst_pad_chain(s0, b3) == GST_FLOW_OK);
        assert(wait_collector(&col, 3, 0, 2000));
        reset_hooks();

        /* Fail gst_buffer_map in append_nvmm_audio (1099): 1st map in nvmm_audio_entries succeeds,
         * 2nd in append_nvmm_audio fails! */
        GstBuffer *b4 = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, &ab1, sizeof(ab1), 0,
                                                    sizeof(ab1), NULL, NULL);
        g_fail_buf_map_at = 2;
        assert(gst_pad_chain(s0, b4) == GST_FLOW_OK);
        assert(wait_collector(&col, 4, 0, 2000));
        reset_hooks();

        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);
        gst_object_unref(mux);
    }

    /* C: sync-inputs + adaptive config + held frame (266, 394) + current_running_time (581, 583) +
     * sync_query_peer_latency interrupted by flush (1601) and drained+EOS (1608-1610) */
    {
        char cfg_path[] = "/tmp/mux_pol_XXXXXX.cfg";
        int fd = mkstemps(cfg_path, 4);
        assert(fd >= 0);
        const char *txt = "[property]\nbatch-size=2\nadaptive-batching=1\n";
        assert(write(fd, txt, strlen(txt)) == (ssize_t)strlen(txt));
        close(fd);

        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_sync");
        g_object_set(mux, "config-file-path", cfg_path, "sync-inputs", TRUE, "batched-push-timeout",
                     10000, "width", 16, "height", 16, NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        GstPad *a0 = gst_element_request_pad_simple(mux, "sink_audio_0"); /* hits adaptive 266 */

        GstClock *clk = gst_system_clock_obtain();
        gst_element_set_clock(mux, clk);
        /* base_time == 0 in PAUSED -> hits current_running_time 583 */
        gst_element_set_base_time(mux, 0);
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0)) == GST_FLOW_OK);
        assert(wait_collector(&col, 1, 0, 2000));

        /* Now PLAYING with base_time in future -> now < base -> hits 581 */
        assert(gst_element_set_state(mux, GST_STATE_PLAYING) == GST_STATE_CHANGE_SUCCESS);
        gst_element_set_base_time(mux, gst_clock_get_time(clk) + 60 * GST_SECOND);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0)) == GST_FLOW_OK);
        assert(wait_collector(&col, 2, 0, 2000));

        /* Now set base_time 1s in the past, push TWO future frames (PTS=10s, 11s) -> 1st held,
         * 2nd held via blocked list (696), both skipped in policy_select (394)! */
        gst_element_set_base_time(mux, gst_clock_get_time(clk) - GST_SECOND);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 10 * GST_SECOND)) ==
               GST_FLOW_OK);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 11 * GST_SECOND)) ==
               GST_FLOW_OK);
        g_usleep(40000); /* lets mux_loop run policy_select with it->held == TRUE (394, 696) */

        gst_element_set_state(mux, GST_STATE_NULL);
        gst_object_unref(clk);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);
        gst_element_release_request_pad(mux, a0);
        gst_object_unref(a0);
        gst_object_unref(mux);
        unlink(cfg_path);
    }

    /* D: sync_query_peer_latency interrupted by FLUSH_START (1601) and by FLUSH_STOP+EOS
     * (1608-1610) */
    for (int mode = 1; mode <= 2; mode++) {
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_lq");
        g_object_set(mux, "batch-size", 2, "sync-inputs", TRUE, "batched-push-timeout", 10000,
                     "width", 16, "height", 16, "drop-pipeline-eos", mode == 2, NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        /* Link a dummy upstream srcpad so gst_pad_query_default forwards LATENCY query */
        GstPad *up = gst_pad_new("up", GST_PAD_SRC);
        gst_pad_set_active(up, TRUE);
        assert(gst_pad_link(up, s0) == GST_PAD_LINK_OK);

        LatencyProbeCtx ctx = {mux, s0, mode, 0};
        gulong pid = gst_pad_add_probe(s0, GST_PAD_PROBE_TYPE_QUERY_UPSTREAM, latency_query_probe,
                                       &ctx, NULL);

        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0)) == GST_FLOW_OK);
        if (mode == 2)
            assert(wait_collector(&col, 0, 1, 2000));
        else
            g_usleep(50000);

        gst_pad_remove_probe(s0, pid);
        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(up, s0);
        gst_pad_set_active(up, FALSE);
        gst_object_unref(up);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_element_release_request_pad(mux, s0);
        gst_object_unref(s0);
        gst_object_unref(mux);
    }

    reset_hooks();
}

static GType no_xform_meta_api_get_type(void)
{
    static gsize id = 0;
    if (g_once_init_enter(&id)) {
        static const gchar *tags[] = {NULL};
        GType t = gst_meta_api_type_register("TestMuxNoXformMetaAPI", tags);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static gboolean no_xform_meta_init(GstMeta *meta, gpointer params, GstBuffer *buf)
{
    (void)meta;
    (void)params;
    (void)buf;
    return TRUE;
}

static const GstMetaInfo *no_xform_meta_get_info(void)
{
    static const GstMetaInfo *info = NULL;
    if (g_once_init_enter(&info)) {
        const GstMetaInfo *i = gst_meta_register(no_xform_meta_api_get_type(), "TestMuxNoXformMeta",
                                                 sizeof(GstMeta), no_xform_meta_init, NULL, NULL);
        g_once_init_leave(&info, i);
    }
    return info;
}

typedef struct {
    GstElement *mux;
    GThread *stopper;
    int triggered;
} StopOnDeferredCtx;

static gpointer stop_mux_thread(gpointer data)
{
    GstElement *mux = data;
    gst_element_set_state(mux, GST_STATE_READY);
    return NULL;
}

static GstPadProbeReturn stop_on_deferred_probe(GstPad *pad, GstPadProbeInfo *info, gpointer udata)
{
    StopOnDeferredCtx *ctx = udata;
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    (void)pad;
    if ((guint)GST_EVENT_TYPE(ev) == (guint)GST_NVEVENT_STREAM_EOS && !ctx->triggered) {
        ctx->triggered = 1;
        /* Start PAUSED->READY on a helper thread so mux->stop becomes TRUE before the 2nd
         * deferred event in push_deferred_events is popped -> hits line 1506! */
        ctx->stopper = g_thread_new("stop_mux", stop_mux_thread, ctx->mux);
        g_usleep(30000);
    }
    return GST_PAD_PROBE_OK;
}

static void carrier_release_cb(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = data;
    (void)user_data;
    if (um && um->user_meta_data)
        gst_buffer_unref(GST_BUFFER(um->user_meta_data));
}

static void test_mux_remaining_edges(void)
{
    reset_hooks();

    /* 1. mux_blit.c:265 contiguous copy_planes_same_size (64x16 NV12: stride==64==pitch) */
    {
        GstVideoInfo vi;
        gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_NV12, 64, 16);
        GstBuffer *b = make_video_buf(GST_VIDEO_FORMAT_NV12, 64, 16, 0);
        GstVideoFrame vf;
        assert(gst_video_frame_map(&vf, &vi, b, GST_MAP_READ));
        NvBufSurface *dst = make_surf(1, 64, 16, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        assert(gst_nv_mux_blit_frame(&vf, dst, 0, FALSE, 0));
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(b);
        NvBufSurfaceDestroy(dst);
    }

    /* 2. gstnvstreamdemux.c:210,212 move_gst_metas: GstMeta with NULL transform_func + VideoMeta */
    {
        GstElement *demux = gst_element_factory_make("nvstreamdemux", "demux_m");
        assert(gst_element_set_state(demux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        GstPad *sink = gst_element_get_static_pad(demux, "sink");
        GstPad *src0 = gst_element_request_pad_simple(demux, "src_0");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src0, cp) == GST_PAD_LINK_OK);
        push_video_setup(sink, GST_VIDEO_FORMAT_NV12, 16, 16, FALSE);

        NvBufSurface *s = make_surf(1, 16, 16, NVBUF_COLOR_FORMAT_NV12, NVBUF_MEM_SYSTEM);
        GstBuffer *sb = gst_nv_wrap_surface_as_video_copy(s, GST_VIDEO_FORMAT_NV12, TRUE);
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = 0;
        nvds_add_frame_meta_to_batch(bm, fm);
        /* Attach NVDS_BUFFER_GST_AS_FRAME_USER_META holding a buffer with no-transform meta &
         * GstVideoMeta */
        GstBuffer *carrier = make_video_buf(GST_VIDEO_FORMAT_NV12, 16, 16, 0);
        gst_buffer_add_meta(carrier, no_xform_meta_get_info(), NULL);
        gst_buffer_add_video_meta(carrier, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 16,
                                  16);
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(bm);
        um->base_meta.meta_type = (NvDsMetaType)NVDS_BUFFER_GST_AS_FRAME_USER_META;
        um->user_meta_data = carrier;
        um->base_meta.release_func = carrier_release_cb;
        nvds_add_user_meta_to_frame(fm, um);
        NvDsMeta *m = gst_buffer_add_nvds_meta(sb, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        assert(gst_pad_chain(sink, sb) == GST_FLOW_OK);
        assert(col.buffers == 1);

        gst_element_set_state(demux, GST_STATE_NULL);
        gst_pad_unlink(src0, cp);
        free_collector_pad(cp, &col);
        gst_element_release_request_pad(demux, src0);
        gst_object_unref(src0);
        gst_object_unref(sink);
        gst_object_unref(demux);
    }

    /* 3. USE_NEW_NVSTREAMMUX=yes (740, 744) + drain_pad_queue keeping other pad (543, 546) +
     * push_deferred_events seeing mux->stop between two deferred events (1506) */
    {
        g_setenv("USE_NEW_NVSTREAMMUX", "yes", TRUE);
        GstElement *mux = gst_element_factory_make("nvstreammux", "mux_rem");
        g_object_set(mux, "batch-size", 4, "batched-push-timeout", -1, "drop-pipeline-eos", TRUE,
                     NULL);
        GstPad *src = gst_element_get_static_pad(mux, "src");
        SinkCollector col;
        GstPad *cp = make_collector_pad(&col);
        assert(gst_pad_link(src, cp) == GST_PAD_LINK_OK);
        GstPad *s0 = gst_element_request_pad_simple(mux, "sink_0");
        GstPad *s1 = gst_element_request_pad_simple(mux, "sink_1");
        assert(gst_element_set_state(mux, GST_STATE_PAUSED) == GST_STATE_CHANGE_SUCCESS);
        push_video_setup(s0, GST_VIDEO_FORMAT_NV12, 32, 24, FALSE); /* hits 740, 744 */
        push_video_setup(s1, GST_VIDEO_FORMAT_NV12, 32, 24, FALSE);
        g_unsetenv("USE_NEW_NVSTREAMMUX");

        /* Queue 1 frame on s0 and 1 frame on s1, then FLUSH_STOP on s0 -> drain_pad_queue keeps
         * s1's frame (543, 546) */
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 32, 24, 0)) == GST_FLOW_OK);
        assert(gst_pad_chain(s1, make_video_buf(GST_VIDEO_FORMAT_NV12, 32, 24, 0)) == GST_FLOW_OK);
        assert(gst_pad_send_event(s0, gst_event_new_flush_stop(TRUE)));

        /* Queue 1 frame on s0 again, mark EOS on both s0 & s1 (still queued so next_stream_eos
         * hasn't emitted), install stop probe on src, then release both flushing pads to enqueue
         * TWO deferred STREAM_EOS events; probe sets mux->stop during 1st -> 2nd hits 1506! */
        assert(gst_pad_chain(s0, make_video_buf(GST_VIDEO_FORMAT_NV12, 32, 24, 1000)) ==
               GST_FLOW_OK);
        assert(gst_pad_send_event(s0, gst_event_new_eos()));
        assert(gst_pad_send_event(s1, gst_event_new_eos()));
        StopOnDeferredCtx sctx = {mux, NULL, 0};
        gulong spid = gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                        stop_on_deferred_probe, &sctx, NULL);
        GST_PAD_SET_FLUSHING(s0);
        GST_PAD_SET_FLUSHING(s1);
        gst_element_release_request_pad(mux, s0);
        gst_element_release_request_pad(mux, s1);
        gst_object_unref(s0);
        gst_object_unref(s1);
        g_usleep(80000);
        if (sctx.stopper)
            g_thread_join(sctx.stopper);
        gst_pad_remove_probe(src, spid);
        gst_element_set_state(mux, GST_STATE_NULL);
        gst_pad_unlink(src, cp);
        free_collector_pad(cp, &col);
        gst_object_unref(src);
        gst_object_unref(mux);
    }
    reset_hooks();
}

int main(int argc, char **argv)
{
    test_plugin_so_load();
    test_surface_meta_api_fail_child();

    gst_init(&argc, &argv);
    assert(gst_nvmultistream_register(NULL));

    test_audio_meta_and_config_faults();
    test_mux_blit_faults();
    test_demux_faults();
    test_mux_pad_prop_lifecycle_faults();
    test_mux_video_batch_faults();
    test_mux_audio_and_sync_faults();
    test_mux_remaining_edges();

    printf("test_nvstreammux_faults: ALL PASS\n");
    return 0;
}
