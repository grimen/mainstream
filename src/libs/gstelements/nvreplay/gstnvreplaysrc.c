/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvreplaysrc — clean-room GstBin from issue #260: loop a file URI.
 * Shipped as `nvreplay` in #260; renamed in #342, which gives the DS 9.1
 * factory name back to the MOT-label replay transform (gstnvreplay.c).
 * mainstream-only factory, not part of the DS 9.1 surface. Inner graph is
 * factory_make("nvurisrcbin") when that factory exists, else filesrc (+ decodebin when present).
 * file-loop forwards to nvurisrcbin, or seek-on-EOS for the filesrc path. Do not rewrite
 * nvurisrcbin.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvreplay.h"

#include <gst/video/video.h>
#include <string.h>

#define DEFAULT_FILE_LOOP FALSE

#define SRC_CAPS                                                                                   \
    GST_VIDEO_CAPS_MAKE_WITH_FEATURES("memory:NVMM", "{ I420, NV12, P010_10LE, BGRx, RGBA, "       \
                                                     "GRAY8 }")                                    \
    ";" GST_VIDEO_CAPS_MAKE("{ I420, P010_10LE, NV12, BGRx, RGBA, GRAY8 }")

enum { PROP_0, PROP_URI, PROP_FILE_LOOP };

enum { INNER_NONE, INNER_NVURISRC, INNER_FILESRC };

typedef struct _GstNvReplaySrc GstNvReplaySrc;
typedef struct _GstNvReplaySrcClass GstNvReplaySrcClass;

struct _GstNvReplaySrcClass {
    GstBinClass parent_class;
};

struct _GstNvReplaySrc {
    GstBin parent;
    GstPad *ghost_src;
    GstElement *inner;
    GstElement *decoder;
    gint kind;
    gchar *uri;
    gboolean file_loop;
    gboolean seek_pending;
    gulong eos_probe;
};

#define GST_TYPE_NV_REPLAY_SRC (gst_nv_replay_src_get_type())
#define GST_NV_REPLAY_SRC(obj)                                                                     \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_REPLAY_SRC, GstNvReplaySrc))

G_DEFINE_TYPE(GstNvReplaySrc, gst_nv_replay_src, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_replay_src_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_replay_src_debug);

static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(SRC_CAPS));

static void apply_props(GstNvReplaySrc *self);

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean has_prop(GObject *obj, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(obj), name) != NULL;
}

static gchar *uri_to_location(const gchar *uri)
{
    GError *err = NULL;
    gchar *path;

    if (!uri || !uri[0])
        return NULL;
    if (!g_str_has_prefix(uri, "file:"))
        return g_strdup(uri);
    path = g_filename_from_uri(uri, NULL, &err);
    if (!path) {
        GST_WARNING("file URI parse failed: %s", err ? err->message : "?");
        g_clear_error(&err);
    }
    return path;
}

static gboolean ghost_src_to(GstNvReplaySrc *self, GstPad *pad)
{
    return pad && gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), pad);
}

static gboolean is_video_pad(GstPad *pad)
{
    GstCaps *caps;
    gboolean ok = FALSE;
    const gchar *name;

    name = GST_PAD_NAME(pad);
    if (name && (g_str_has_prefix(name, "vsrc") || strcmp(name, "src") == 0))
        ok = TRUE;
    caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    if (caps && !gst_caps_is_empty(caps) && gst_caps_get_size(caps) > 0) {
        const gchar *media = gst_structure_get_name(gst_caps_get_structure(caps, 0));
        if (media && g_str_has_prefix(media, "video/"))
            ok = TRUE;
        if (media && g_str_has_prefix(media, "audio/"))
            ok = FALSE;
    }
    if (caps)
        gst_caps_unref(caps);
    return ok;
}

static void on_pad_added(GstElement *elem, GstPad *pad, gpointer user)
{
    GstNvReplaySrc *self = user;

    (void)elem;
    if (!GST_PAD_IS_SRC(pad))
        return;
    if (!is_video_pad(pad))
        return;
    if (!ghost_src_to(self, pad))
        GST_WARNING_OBJECT(self, "failed to ghost inner src pad %s", GST_PAD_NAME(pad));
}

static void ghost_existing_src_pads(GstNvReplaySrc *self, GstElement *elem)
{
    GstIterator *it;
    gboolean done = FALSE;

    it = gst_element_iterate_src_pads(elem);
    while (!done) {
        GValue v = G_VALUE_INIT;
        switch (gst_iterator_next(it, &v)) {
            case GST_ITERATOR_OK: {
                GstPad *pad = g_value_get_object(&v);
                if (GST_PAD_IS_SRC(pad) && is_video_pad(pad))
                    ghost_src_to(self, pad);
                g_value_unset(&v);
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                break;
            default:
                done = TRUE;
                break;
        }
    }
    gst_iterator_free(it);
}

static gboolean restart_inner(GstNvReplaySrc *self)
{
    GstElement *elem;

    if (!self->inner)
        return FALSE;
    /* Drop the ghost target; pad-added re-binds after READY→PLAYING. */
    gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), NULL);
    if (gst_element_set_state(self->inner, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    if (self->decoder &&
        gst_element_set_state(self->decoder, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    apply_props(self);
    elem = self->decoder ? self->decoder : self->inner;
    ghost_existing_src_pads(self, elem);
    if (self->decoder)
        gst_element_sync_state_with_parent(self->decoder);
    gst_element_sync_state_with_parent(self->inner);
    return TRUE;
}

static gboolean idle_loop(gpointer user)
{
    GstNvReplaySrc *self = user;
    GstElement *target = GST_ELEMENT(self);
    gboolean ok;

    /* TIME seek, then BYTES (raw annex-B / filesrc), then READY-cycle. */
    ok = gst_element_seek_simple(target, GST_FORMAT_TIME,
                                 GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0);
    if (!ok && self->inner)
        ok = gst_element_seek_simple(self->inner, GST_FORMAT_TIME,
                                     GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0);
    if (!ok)
        ok = gst_element_seek_simple(target, GST_FORMAT_BYTES, GST_SEEK_FLAG_FLUSH, 0);
    if (!ok && self->inner)
        ok = gst_element_seek_simple(self->inner, GST_FORMAT_BYTES, GST_SEEK_FLAG_FLUSH, 0);
    if (!ok) {
        GST_INFO_OBJECT(self, "file-loop seek failed; restarting inner source");
        ok = restart_inner(self);
    }
    if (!ok)
        GST_WARNING_OBJECT(self, "file-loop restart failed");
    self->seek_pending = FALSE;
    gst_object_unref(self);
    return G_SOURCE_REMOVE;
}

static GstPadProbeReturn on_eos_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstNvReplaySrc *self = user;
    GstEvent *ev;

    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM))
        return GST_PAD_PROBE_OK;
    ev = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(ev) != GST_EVENT_EOS)
        return GST_PAD_PROBE_OK;
    if (!self->file_loop)
        return GST_PAD_PROBE_OK;
    if (self->seek_pending)
        return GST_PAD_PROBE_DROP;
    self->seek_pending = TRUE;
    gst_object_ref(self);
    g_idle_add(idle_loop, self);
    return GST_PAD_PROBE_DROP;
}

static void apply_props(GstNvReplaySrc *self)
{
    if (!self->inner)
        return;
    if (self->kind == INNER_NVURISRC) {
        if (has_prop(G_OBJECT(self->inner), "uri"))
            g_object_set(self->inner, "uri", self->uri, NULL);
        if (has_prop(G_OBJECT(self->inner), "file-loop"))
            g_object_set(self->inner, "file-loop", self->file_loop, NULL);
        if (has_prop(G_OBJECT(self->inner), "disable-audio"))
            g_object_set(self->inner, "disable-audio", TRUE, NULL);
    }
    else if (self->kind == INNER_FILESRC) {
        gchar *loc = uri_to_location(self->uri);
        if (has_prop(G_OBJECT(self->inner), "location"))
            g_object_set(self->inner, "location", loc, NULL);
        g_free(loc);
    }
}

static gboolean make_inner(GstNvReplaySrc *self)
{
    GstElement *src_elem;

    if (self->inner)
        return TRUE;

    if (have_factory("nvurisrcbin")) {
        self->inner = gst_element_factory_make("nvurisrcbin", "nvreplaysrc_inner");
        self->kind = INNER_NVURISRC;
    }
    else if (have_factory("filesrc")) {
        self->inner = gst_element_factory_make("filesrc", "nvreplaysrc_inner");
        self->kind = INNER_FILESRC;
    }
    if (!self->inner) {
        self->kind = INNER_NONE;
        return FALSE;
    }
    if (!gst_bin_add(GST_BIN(self), self->inner)) {
        gst_object_unref(self->inner);
        self->inner = NULL;
        self->kind = INNER_NONE;
        return FALSE;
    }

    src_elem = self->inner;
    if (self->kind == INNER_FILESRC && have_factory("decodebin")) {
        self->decoder = gst_element_factory_make("decodebin", "nvreplaysrc_decodebin");
        if (self->decoder && gst_bin_add(GST_BIN(self), self->decoder)) {
            if (!gst_element_link(self->inner, self->decoder))
                GST_WARNING_OBJECT(self, "filesrc ! decodebin link failed");
            src_elem = self->decoder;
        }
        else if (self->decoder) {
            gst_object_unref(self->decoder);
            self->decoder = NULL;
        }
    }

    apply_props(self);
    g_signal_connect(src_elem, "pad-added", G_CALLBACK(on_pad_added), self);
    ghost_existing_src_pads(self, src_elem);
    if (!self->eos_probe) {
        self->eos_probe = gst_pad_add_probe(self->ghost_src, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                                            on_eos_probe, self, NULL);
    }
    return TRUE;
}

static GstStateChangeReturn gst_nv_replay_src_change_state(GstElement *element,
                                                           GstStateChange transition)
{
    GstNvReplaySrc *self = GST_NV_REPLAY_SRC(element);

    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!make_inner(self)) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND,
                              ("Need nvurisrcbin or filesrc for nvreplaysrc"), (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
        if (!self->uri || !self->uri[0]) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND, ("nvreplaysrc uri is required"), (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
        apply_props(self);
    }
    return GST_ELEMENT_CLASS(gst_nv_replay_src_parent_class)->change_state(element, transition);
}

static void gst_nv_replay_src_set_property(GObject *obj, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
    GstNvReplaySrc *self = GST_NV_REPLAY_SRC(obj);

    switch (prop_id) {
        case PROP_URI:
            g_free(self->uri);
            self->uri = g_value_dup_string(value);
            apply_props(self);
            break;
        case PROP_FILE_LOOP:
            self->file_loop = g_value_get_boolean(value);
            apply_props(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_replay_src_get_property(GObject *obj, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
    GstNvReplaySrc *self = GST_NV_REPLAY_SRC(obj);

    switch (prop_id) {
        case PROP_URI:
            g_value_set_string(value, self->uri);
            break;
        case PROP_FILE_LOOP:
            g_value_set_boolean(value, self->file_loop);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_replay_src_finalize(GObject *obj)
{
    GstNvReplaySrc *self = GST_NV_REPLAY_SRC(obj);

    g_free(self->uri);
    G_OBJECT_CLASS(gst_nv_replay_src_parent_class)->finalize(obj);
}

static void gst_nv_replay_src_class_init(GstNvReplaySrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_replay_src_debug, "nvreplaysrc", 0, "nvreplaysrc");

    gobject_class->set_property = gst_nv_replay_src_set_property;
    gobject_class->get_property = gst_nv_replay_src_get_property;
    gobject_class->finalize = gst_nv_replay_src_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_replay_src_change_state);

    gst_element_class_set_static_metadata(element_class, "NvReplaySrc", "Source/Video",
                                          "Loop a file URI (nvurisrcbin or filesrc wrap)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_template);

    g_object_class_install_property(
        gobject_class, PROP_URI,
        g_param_spec_string("uri", "URI", "URI of the file to replay", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_FILE_LOOP,
        g_param_spec_boolean("file-loop", "Loop file sources after EOS",
                             "Loop file sources after EOS", DEFAULT_FILE_LOOP,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_replay_src_init(GstNvReplaySrc *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&src_template);

    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);

    self->file_loop = DEFAULT_FILE_LOOP;
    (void)make_inner(self);
}

gboolean gst_nv_replay_src_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvreplaysrc", GST_RANK_PRIMARY, GST_TYPE_NV_REPLAY_SRC);
}
