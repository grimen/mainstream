/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Slim nvdsanalytics element: in-place video transform + unique-id.
 * Core ROI/line/overcrowd lives in libnvds_analytics (GREEN port).
 *
 * With config-file set (#352): one NvDsAnalyticCtx per pad_index. The
 * results go into NVDS_USER_OBJ_META_NVDSANALYTICS / NVDS_USER_FRAME_META_NVDSANALYTICS
 * user meta the way DS 9.1 attaches them. #317: osd-mode / display-obj-cnt /
 * display-font-size add NvDsDisplayMeta labels and lines to the frame and, for
 * osd-mode=2, the analytics status to the object text.
 * Without config-file, or on buffers without batch meta, buffers pass through
 * unchanged.
 */
#include "gstnvdsanalytics.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#include <memory>
#include <string>
#include <unordered_map>

#include "gst-nvdscustomevent.h"
#include "gstnvdsmeta.h"
#include "nvds_analytics.h"
#include "nvds_analytics_config.h"
#include "nvds_analytics_meta.h"
#include "nvds_analytics_meta_fill.h"
#include "nvds_analytics_overcrowding.h"
#include "nvdsmeta.h"

GST_DEBUG_CATEGORY_STATIC(gst_nvdsanalytics_debug);
#define GST_CAT_DEFAULT gst_nvdsanalytics_debug

/* DS: obj-cnt-win-in-ms defaults to 50 when unset, ctx object timeout 300 ms. */
#define NVDSANALYTICS_DEFAULT_WIN_MS 50u
#define NVDSANALYTICS_OBJ_TIMEOUT_MS 300u

struct NvDsAnalyticsState {
    bool have_config = false;
    bool config_ok = true;
    std::string config_error;
    NvDsAnalyticsConfig config;
    /* per pad_index: the StreamInfo the ctx scaled to the frame size, and the ctx */
    std::unordered_map<gint, StreamInfo> stream_info;
    std::unordered_map<gint, NvDsAnalyticCtxUptr> ctx;
    std::unordered_map<gint, NvDsOvercrowdingGate> overcrowding;
};

typedef struct _GstNvDsAnalytics {
    GstBaseTransform parent;
    guint unique_id;
    gboolean enable;
    gchar *config_file;
    gint width;
    gint height;
    GMutex lock;
    NvDsAnalyticsState *state;
} GstNvDsAnalytics;

typedef struct _GstNvDsAnalyticsClass {
    GstBaseTransformClass parent_class;
} GstNvDsAnalyticsClass;

enum { PROP_0, PROP_UNIQUE_ID, PROP_ENABLE, PROP_CONFIG_FILE };

G_DEFINE_TYPE(GstNvDsAnalytics, gst_nvdsanalytics, GST_TYPE_BASE_TRANSFORM)

/* nvinfer and nvtracker hand NVMM NV12 downstream. The LPR app links
 * nvdsanalytics between them. System-memory-only caps stall that chain. */
static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ RGBA, NV12 }; "
                    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12 }"));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ RGBA, NV12 }; "
                    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12 }"));

/* Called with self->lock held. */
static void load_config(GstNvDsAnalytics *self)
{
    NvDsAnalyticsState *st = self->state;
    st->ctx.clear();
    st->overcrowding.clear();
    st->stream_info.clear();
    st->have_config = self->config_file && self->config_file[0];
    st->config_ok = true;
    st->config_error.clear();
    if (!st->have_config)
        return;
    NvDsAnalyticsConfig cfg;
    st->config_ok = nvds_analytics_parse_config_file(self->config_file, cfg, &st->config_error);
    if (st->config_ok)
        st->config = std::move(cfg);
    else
        GST_WARNING_OBJECT(self, "config-file %s: %s", self->config_file, st->config_error.c_str());
}

static void gst_nvdsanalytics_set_property(GObject *object, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)object;
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            break;
        case PROP_ENABLE:
            self->enable = g_value_get_boolean(value);
            break;
        case PROP_CONFIG_FILE:
            g_mutex_lock(&self->lock);
            g_free(self->config_file);
            self->config_file = g_value_dup_string(value);
            load_config(self);
            g_mutex_unlock(&self->lock);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static void gst_nvdsanalytics_get_property(GObject *object, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)object;
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_ENABLE:
            g_value_set_boolean(value, self->enable);
            break;
        case PROP_CONFIG_FILE:
            g_mutex_lock(&self->lock);
            g_value_set_string(value, self->config_file);
            g_mutex_unlock(&self->lock);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static gboolean gst_nvdsanalytics_start(GstBaseTransform *trans)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)trans;
    g_mutex_lock(&self->lock);
    gboolean ok = self->state->config_ok;
    std::string why = self->state->config_error;
    gchar *path = g_strdup(self->config_file);
    self->state->ctx.clear();
    self->state->overcrowding.clear();
    self->state->stream_info.clear();
    g_mutex_unlock(&self->lock);
    if (!ok)
        GST_ELEMENT_ERROR(self, LIBRARY, SETTINGS, ("Failed to parse config file:%s", path),
                          ("%s", why.c_str()));
    g_free(path);
    return ok;
}

static gboolean gst_nvdsanalytics_set_caps(GstBaseTransform *trans, GstCaps *incaps,
                                           GstCaps *outcaps)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)trans;
    (void)outcaps;
    GstVideoInfo info;
    if (gst_video_info_from_caps(&info, incaps)) {
        g_mutex_lock(&self->lock);
        self->width = GST_VIDEO_INFO_WIDTH(&info);
        self->height = GST_VIDEO_INFO_HEIGHT(&info);
        g_mutex_unlock(&self->lock);
    }
    return TRUE;
}

/*
 * REST /api/v1/analytics/reload-config (#381): GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE.
 * DS gst_nvdsanalytics_sink_event flags a reload of its config-file before the
 * next batch and drops the per-stream contexts once the parse succeeds. Here
 * the event's config_file_path is loaded (empty: the current config-file) and
 * becomes config-file. A file that does not parse is refused (event not
 * handled, bus WARNING) and the running config is kept; DS would stop the
 * pipeline with a settings error at the next batch.
 */
static gboolean reload_config(GstNvDsAnalytics *self, const gchar *event_path)
{
    NvDsAnalyticsConfig cfg;
    std::string why;
    gchar *path;
    gboolean ok;

    g_mutex_lock(&self->lock);
    path = g_strdup(event_path && event_path[0] ? event_path : self->config_file);
    ok = path && path[0] && nvds_analytics_parse_config_file(path, cfg, &why);
    if (ok) {
        NvDsAnalyticsState *st = self->state;
        g_free(self->config_file);
        self->config_file = g_strdup(path);
        st->config = std::move(cfg);
        st->have_config = true;
        st->config_ok = true;
        st->config_error.clear();
        st->ctx.clear();
        st->overcrowding.clear();
        st->stream_info.clear();
    }
    g_mutex_unlock(&self->lock);

    if (ok) {
        GST_INFO_OBJECT(self, "reloaded config-file %s", path);
        g_object_notify(G_OBJECT(self), "config-file");
    }
    else {
        if (why.empty())
            why = "no config file";
        GST_ELEMENT_WARNING(self, LIBRARY, SETTINGS,
                            ("Failed to reload config file:%s", path ? path : ""),
                            ("%s; keeping the running config", why.c_str()));
    }
    g_free(path);
    return ok;
}

static gboolean gst_nvdsanalytics_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)trans;

    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_ANALYTICS_RELOAD_CONFIG_UPDATE) {
        gchar *config_file_path = NULL;
        gboolean ok;

        gst_nvevent_parse_analytics_reload_config_update(event, &config_file_path);
        ok = reload_config(self, config_file_path);
        g_free(config_file_path);
        if (!ok) {
            gst_event_unref(event);
            return FALSE;
        }
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nvdsanalytics_parent_class)->sink_event(trans, event);
}

static gpointer copy_obj_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    return new NvDsAnalyticsObjInfo(*(NvDsAnalyticsObjInfo *)um->user_meta_data);
}

static void release_obj_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    delete (NvDsAnalyticsObjInfo *)um->user_meta_data;
    um->user_meta_data = NULL;
}

static gpointer copy_frame_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    return new NvDsAnalyticsFrameMeta(*(NvDsAnalyticsFrameMeta *)um->user_meta_data);
}

static void release_frame_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    delete (NvDsAnalyticsFrameMeta *)um->user_meta_data;
    um->user_meta_data = NULL;
}

static NvDsUserMeta *acquire_user_meta(NvDsBatchMeta *bm, void *data, NvDsMetaType type,
                                       NvDsMetaCopyFunc copy, NvDsMetaReleaseFunc release)
{
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(bm);
    if (!um)
        return NULL;
    um->user_meta_data = data;
    um->base_meta.meta_type = type;
    um->base_meta.copy_func = copy;
    um->base_meta.release_func = release;
    return um;
}

static guint32 clamp_px(float v)
{
    return v > 0.f ? (guint32)v : 0u;
}

/* Copy the display items into as many NvDsDisplayMeta as they need. */
static void attach_display(NvDsBatchMeta *bm, NvDsFrameMeta *fm, const NvDsAnalyticsOsd &items)
{
    size_t nl = 0, nx = 0;
    while (nl < items.labels.size() || nx < items.lines.size()) {
        NvDsDisplayMeta *dm = nvds_acquire_display_meta_from_pool(bm);
        if (!dm)
            return;
        for (; nl < items.labels.size() && dm->num_labels < MAX_ELEMENTS_IN_DISPLAY_META; nl++) {
            NvOSD_TextParams &t = dm->text_params[dm->num_labels++];
            t = items.labels[nl].params;
            t.display_text = g_strdup(items.labels[nl].text.c_str());
        }
        for (; nx < items.lines.size() && dm->num_lines < MAX_ELEMENTS_IN_DISPLAY_META; nx++)
            dm->line_params[dm->num_lines++] = items.lines[nx];
        nvds_add_display_meta_to_frame(fm, dm);
    }
}

/* Called with self->lock held. */
static void process_frame(GstNvDsAnalytics *self, NvDsBatchMeta *bm, NvDsFrameMeta *fm)
{
    NvDsAnalyticsState *st = self->state;
    gint pad = (gint)fm->pad_index;
    auto it = st->ctx.find(pad);
    if (it == st->ctx.end()) {
        StreamInfo info{};
        auto cfg_it = st->config.stream_info.find(pad);
        if (cfg_it != st->config.stream_info.end()) {
            info = cfg_it->second;
        }
        else {
            info.config_width = (int)st->config.config_width;
            info.config_height = (int)st->config.config_height;
        }
        gint w = fm->pipeline_width ? (gint)fm->pipeline_width : self->width;
        gint h = fm->pipeline_height ? (gint)fm->pipeline_height : self->height;
        if (w <= 0 || h <= 0) {
            w = info.config_width;
            h = info.config_height;
        }
        guint win = st->config.obj_cnt_win_in_ms ? st->config.obj_cnt_win_in_ms
                                                 : NVDSANALYTICS_DEFAULT_WIN_MS;
        StreamInfo &kept = st->stream_info[pad];
        kept = info;
        /* create() scales @kept into frame coordinates in place, like DS. */
        it = st->ctx
                 .emplace(pad, NvDsAnalyticCtx::create(kept, pad, w, h, win,
                                                       NVDSANALYTICS_OBJ_TIMEOUT_MS, win))
                 .first;
    }

    NvDsAnalyticsOsdParams osd;
    osd.osd_mode = st->config.osd_mode;
    osd.font_size = st->config.font_size;
    osd.display_obj_cnt = st->config.display_obj_cnt;

    NvDsAnalyticProcessParams params;
    params.frmPts = fm->buf_pts;
    params.srcId = pad;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *om = (NvDsObjectMeta *)l->data;
        ObjInf o{};
        o.left = clamp_px(om->rect_params.left);
        o.top = clamp_px(om->rect_params.top);
        o.width = clamp_px(om->rect_params.width);
        o.height = clamp_px(om->rect_params.height);
        o.object_id = om->object_id;
        o.class_id = om->class_id;
        params.objList.push_back(o);
    }
    it->second->processSource(params);
    st->overcrowding[pad].apply(st->stream_info[pad], params);

    size_t i = 0;
    for (NvDsMetaList *l = fm->obj_meta_list; l && i < params.objList.size(); l = l->next, i++) {
        const ObjInf &o = params.objList[i];
        if (!nvds_analytics_obj_has_meta(o))
            continue;
        NvDsAnalyticsObjInfo *oi = new NvDsAnalyticsObjInfo();
        nvds_analytics_fill_obj_info(o, self->unique_id, *oi);
        NvDsUserMeta *um = acquire_user_meta(bm, oi, NVDS_USER_OBJ_META_NVDSANALYTICS,
                                             (NvDsMetaCopyFunc)copy_obj_meta,
                                             (NvDsMetaReleaseFunc)release_obj_meta);
        if (um)
            nvds_add_user_meta_to_obj((NvDsObjectMeta *)l->data, um);
        else
            delete oi;
        NvDsObjectMeta *om = (NvDsObjectMeta *)l->data;
        nvds_analytics_fill_obj_osd(o, osd, om->text_params, om->rect_params);
    }

    /* mainstream change (#852): replace stale analytics and put the current
     * result first, before latency and other custom frame metadata. */
    for (NvDsMetaList *l = fm->frame_user_meta_list; l;) {
        NvDsMetaList *next = l->next;
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (um && um->base_meta.meta_type == NVDS_USER_FRAME_META_NVDSANALYTICS)
            nvds_remove_user_meta_from_frame(fm, um);
        l = next;
    }
    NvDsAnalyticsFrameMeta *fmeta = new NvDsAnalyticsFrameMeta();
    nvds_analytics_fill_frame_meta(st->stream_info[pad], params, self->unique_id, *fmeta);
    NvDsUserMeta *um = acquire_user_meta(bm, fmeta, NVDS_USER_FRAME_META_NVDSANALYTICS,
                                         (NvDsMetaCopyFunc)copy_frame_meta,
                                         (NvDsMetaReleaseFunc)release_frame_meta);
    if (um)
        fm->frame_user_meta_list = g_list_prepend(fm->frame_user_meta_list, um);
    else
        delete fmeta;

    NvDsAnalyticsOsd items;
    nvds_analytics_fill_frame_osd(st->stream_info[pad], params, osd, items);
    attach_display(bm, fm, items);
}

static GstFlowReturn gst_nvdsanalytics_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)trans;
    if (!self->enable)
        return GST_FLOW_OK;
    g_mutex_lock(&self->lock);
    NvDsAnalyticsState *st = self->state;
    if (st->have_config && st->config_ok && st->config.enable) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
        if (bm) {
            nvds_acquire_meta_lock(bm);
            for (NvDsMetaList *l = bm->frame_meta_list; l; l = l->next)
                process_frame(self, bm, (NvDsFrameMeta *)l->data);
            nvds_release_meta_lock(bm);
        }
    }
    g_mutex_unlock(&self->lock);
    return GST_FLOW_OK;
}

static void gst_nvdsanalytics_finalize(GObject *object)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)object;
    delete self->state;
    self->state = NULL;
    g_free(self->config_file);
    g_mutex_clear(&self->lock);
    G_OBJECT_CLASS(gst_nvdsanalytics_parent_class)->finalize(object);
}

static void gst_nvdsanalytics_class_init(GstNvDsAnalyticsClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);
    GST_DEBUG_CATEGORY_INIT(gst_nvdsanalytics_debug, "nvdsanalytics", 0, "nvdsanalytics");
    gobject_class->set_property = gst_nvdsanalytics_set_property;
    gobject_class->get_property = gst_nvdsanalytics_get_property;
    gobject_class->finalize = gst_nvdsanalytics_finalize;
    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID", "nvdsanalytics instance id", 0, G_MAXUINT, 17,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_ENABLE,
        g_param_spec_boolean("enable", "Enable", "Enable analytics", TRUE,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string(
            "config-file", "Config File", "nvdsanalytics configuration file (key-file format)",
            NULL,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_PLAYING)));
    gst_element_class_set_static_metadata(element_class, "NvDsAnalytics", "Filter/Video",
                                          "ROI / line-crossing / overcrowding (CPU)", "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsanalytics_transform_ip);
    trans_class->start = GST_DEBUG_FUNCPTR(gst_nvdsanalytics_start);
    trans_class->set_caps = GST_DEBUG_FUNCPTR(gst_nvdsanalytics_set_caps);
    trans_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvdsanalytics_sink_event);
    trans_class->passthrough_on_same_caps = TRUE;
}

static void gst_nvdsanalytics_init(GstNvDsAnalytics *self)
{
    self->unique_id = 17;
    self->enable = TRUE;
    self->config_file = NULL;
    self->width = 0;
    self->height = 0;
    g_mutex_init(&self->lock);
    self->state = new NvDsAnalyticsState();
}

gboolean gst_nvdsanalytics_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdsanalytics", GST_RANK_PRIMARY,
                                gst_nvdsanalytics_get_type());
}
