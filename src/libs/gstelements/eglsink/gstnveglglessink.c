/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nveglglessink — clean-room GstBin matching the DS nveglglessink factory
 * name. Backends: waylandsink, then autovideosink/glimagesink, then
 * fakesink so cpu-ci negotiates. NVIDIA Key Properties from the public
 * sink table; unmapped names are logged-once no-ops.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnveglglessink.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct _GstNvEglGlesSink GstNvEglGlesSink;
typedef struct _GstNvEglGlesSinkClass GstNvEglGlesSinkClass;

struct _GstNvEglGlesSinkClass {
    GstBinClass parent_class;
};

struct _GstNvEglGlesSink {
    GstBin parent;
    GstPad *ghost_sink;
    GstElement *vc;
    GstElement *sink;
    gboolean built;
    gboolean dummy;

    gboolean sync;
    gboolean qos;
    gboolean async;
    gint window_x;
    gint window_y;
    gint window_width;
    gint window_height;
    gint display_id;
    guint gpu_id;
    guint noop_logged;
};

#define GST_TYPE_NV_EGLGLESSINK (gst_nv_eglglessink_get_type())
#define GST_NV_EGLGLESSINK(obj)                                                                    \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_EGLGLESSINK, GstNvEglGlesSink))

G_DEFINE_TYPE(GstNvEglGlesSink, gst_nv_eglglessink, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_eglglessink_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_eglglessink_debug);

enum {
    PROP_0,
    PROP_SYNC,
    PROP_QOS,
    PROP_ASYNC,
    PROP_WINDOW_X,
    PROP_WINDOW_Y,
    PROP_WINDOW_WIDTH,
    PROP_WINDOW_HEIGHT,
    PROP_DISPLAY_ID,
    PROP_GPU_ID
};

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static gboolean have_factory(const char *name)
{
    GstElementFactory *factory = gst_element_factory_find(name);
    if (!factory)
        return FALSE;
    gst_object_unref(factory);
    return TRUE;
}

static gboolean have_prop(GstElement *e, const char *name)
{
    return g_object_class_find_property(G_OBJECT_GET_CLASS(e), name) != NULL;
}

static gboolean unix_socket_connectable(const gchar *path)
{
    struct sockaddr_un address = {0};
    if (strlen(path) >= sizeof(address.sun_path))
        return FALSE;
    address.sun_family = AF_UNIX;
    g_strlcpy(address.sun_path, path, sizeof(address.sun_path));
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return FALSE;
    gboolean available = connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0;
    close(fd);
    return available;
}

static gboolean have_wayland_display(void)
{
    const gchar *name = g_getenv("WAYLAND_DISPLAY");
    if (!name || !*name)
        return FALSE;
    if (g_path_is_absolute(name))
        return unix_socket_connectable(name);
    const gchar *runtime = g_getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime)
        return FALSE;
    gchar *path = g_build_filename(runtime, name, NULL);
    gboolean available = unix_socket_connectable(path);
    g_free(path);
    return available;
}

static gboolean have_x_display(void)
{
    const gchar *display = g_getenv("DISPLAY");
    if (!display || !*display)
        return FALSE;

    /* Local X11 names require a live Unix socket; remote DISPLAY values are
     * left to the selected sink because they can use TCP or SSH forwarding. */
    if (g_str_has_prefix(display, "unix:"))
        display += 4;
    else if (*display != ':')
        return TRUE;
    if (*display++ != ':' || !g_ascii_isdigit(*display))
        return FALSE;
    const gchar *end = display;
    while (g_ascii_isdigit(*end))
        end++;
    if (*end && *end != '.')
        return FALSE;
    gchar *path = g_strdup_printf("/tmp/.X11-unix/X%.*s", (int)(end - display), display);
    gboolean available = unix_socket_connectable(path);
    g_free(path);
    return available;
}

static void log_noop_once(GstNvEglGlesSink *self, guint bit, const char *name)
{
    if (self->noop_logged & (1u << bit))
        return;
    self->noop_logged |= (1u << bit);
    GST_INFO_OBJECT(self, "%s accepted (no-op on this sink backend)", name);
}

static void apply_sink_props(GstNvEglGlesSink *self)
{
    GstElement *s = self->sink;
    if (have_prop(s, "sync"))
        g_object_set(s, "sync", self->sync, NULL);
    if (have_prop(s, "qos"))
        g_object_set(s, "qos", self->qos, NULL);
    if (have_prop(s, "async"))
        g_object_set(s, "async", self->async, NULL);
}

static void drop_child(GstNvEglGlesSink *self, GstElement **slot)
{
    GstElement *e = *slot;
    if (!e)
        return;
    if (GST_OBJECT_PARENT(e) == GST_OBJECT(self))
        gst_bin_remove(GST_BIN(self), e);
    else {
        gst_object_ref_sink(e);
        gst_object_unref(e);
    }
    *slot = NULL;
}

static void gst_nv_eglglessink_teardown_inner(GstNvEglGlesSink *self)
{
    if (self->ghost_sink && GST_IS_GHOST_PAD(self->ghost_sink))
        gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), NULL);
    drop_child(self, &self->vc);
    drop_child(self, &self->sink);
    self->built = FALSE;
    self->dummy = FALSE;
}

static gboolean ghost_sink_to(GstNvEglGlesSink *self, GstElement *first)
{
    GstPad *s = gst_element_get_static_pad(first, "sink");
    gboolean ok = s && gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_sink), s);
    if (s)
        gst_object_unref(s);
    return ok;
}

static gboolean add_and_link(GstNvEglGlesSink *self, GstElement **elems, guint n)
{
    for (guint i = 0; i < n; i++) {
        if (!gst_bin_add(GST_BIN(self), elems[i]))
            return FALSE;
    }
    for (guint i = 0; i + 1 < n; i++) {
        if (!gst_element_link(elems[i], elems[i + 1]))
            return FALSE;
    }
    return ghost_sink_to(self, elems[0]);
}

static gboolean gst_nv_eglglessink_try_backend(GstNvEglGlesSink *self, const char *factory,
                                               gboolean convert)
{
    guint n = 0;
    GstElement *chain[3];

    if (convert && have_factory("videoconvert")) {
        self->vc = gst_element_factory_make("videoconvert", "vc");
        if (self->vc)
            chain[n++] = self->vc;
    }
    self->sink = gst_element_factory_make(factory, "vsink");
    if (!self->sink)
        return FALSE;
    apply_sink_props(self);
    chain[n++] = self->sink;
    if (!add_and_link(self, chain, n))
        return FALSE;
    self->dummy = (g_strcmp0(factory, "fakesink") == 0);
    self->built = TRUE;
    return TRUE;
}

static gboolean gst_nv_eglglessink_build_inner(GstNvEglGlesSink *self)
{
    if (self->built)
        return TRUE;
    gboolean wayland = have_wayland_display();
    gboolean x11 = have_x_display();
    if (wayland && have_factory("waylandsink")) {
        if (gst_nv_eglglessink_try_backend(self, "waylandsink", TRUE))
            return TRUE;
        GST_WARNING_OBJECT(self, "backend waylandsink failed, trying next");
        gst_nv_eglglessink_teardown_inner(self);
    }
    if (wayland || x11) {
        static const char *graphical[] = {"glimagesink", "autovideosink"};
        for (guint i = 0; i < G_N_ELEMENTS(graphical); i++) {
            if (!have_factory(graphical[i]))
                continue;
            if (gst_nv_eglglessink_try_backend(self, graphical[i], TRUE))
                return TRUE;
            GST_WARNING_OBJECT(self, "backend %s failed, trying next", graphical[i]);
            gst_nv_eglglessink_teardown_inner(self);
        }
    }
    if (gst_nv_eglglessink_try_backend(self, "fakesink", FALSE))
        return TRUE;
    gst_nv_eglglessink_teardown_inner(self);
    return FALSE;
}

static GstStateChangeReturn gst_nv_eglglessink_change_state(GstElement *element,
                                                            GstStateChange transition)
{
    GstNvEglGlesSink *self = GST_NV_EGLGLESSINK(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!gst_nv_eglglessink_build_inner(self))
            return GST_STATE_CHANGE_FAILURE;
    }
    GstStateChangeReturn ret =
        GST_ELEMENT_CLASS(gst_nv_eglglessink_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_READY_TO_NULL)
        gst_nv_eglglessink_teardown_inner(self);
    return ret;
}

static void gst_nv_eglglessink_finish_playing(GstElement *element, gpointer user_data)
{
    (void)user_data;
    GST_STATE_LOCK(element);
    if (GST_STATE_TARGET(element) == GST_STATE_PLAYING && GST_STATE(element) == GST_STATE_PAUSED &&
        GST_STATE_PENDING(element) == GST_STATE_VOID_PENDING)
        gst_element_set_state(element, GST_STATE_PLAYING);
    GST_STATE_UNLOCK(element);
}

/* A GstBaseSink goes on to PLAYING by itself after its first buffer. A GstBin stops
 * at PAUSED and relies on its parent, but a pipeline that is already PLAYING does not
 * set it again. The state lock cannot be taken here, so finish on another thread. */
static void gst_nv_eglglessink_handle_message(GstBin *bin, GstMessage *message)
{
    gboolean done = GST_MESSAGE_TYPE(message) == GST_MESSAGE_ASYNC_DONE;
    GST_BIN_CLASS(gst_nv_eglglessink_parent_class)->handle_message(bin, message);
    if (done && GST_STATE_TARGET(bin) == GST_STATE_PLAYING)
        gst_element_call_async(GST_ELEMENT(bin), gst_nv_eglglessink_finish_playing, NULL, NULL);
}

static void gst_nv_eglglessink_set_property(GObject *obj, guint prop_id, const GValue *value,
                                            GParamSpec *pspec)
{
    GstNvEglGlesSink *self = GST_NV_EGLGLESSINK(obj);
    switch (prop_id) {
        case PROP_SYNC:
            self->sync = g_value_get_boolean(value);
            if (self->sink && have_prop(self->sink, "sync"))
                g_object_set(self->sink, "sync", self->sync, NULL);
            break;
        case PROP_QOS:
            self->qos = g_value_get_boolean(value);
            if (self->sink && have_prop(self->sink, "qos"))
                g_object_set(self->sink, "qos", self->qos, NULL);
            break;
        case PROP_ASYNC:
            self->async = g_value_get_boolean(value);
            if (self->sink && have_prop(self->sink, "async"))
                g_object_set(self->sink, "async", self->async, NULL);
            break;
        case PROP_WINDOW_X:
            self->window_x = g_value_get_int(value);
            log_noop_once(self, 0, "window-x");
            break;
        case PROP_WINDOW_Y:
            self->window_y = g_value_get_int(value);
            log_noop_once(self, 1, "window-y");
            break;
        case PROP_WINDOW_WIDTH:
            self->window_width = g_value_get_int(value);
            log_noop_once(self, 2, "window-width");
            break;
        case PROP_WINDOW_HEIGHT:
            self->window_height = g_value_get_int(value);
            log_noop_once(self, 3, "window-height");
            break;
        case PROP_DISPLAY_ID:
            self->display_id = g_value_get_int(value);
            log_noop_once(self, 4, "display-id");
            break;
        case PROP_GPU_ID:
            /* deepstream_python_apps sets this on the dGPU sink. The host
             * backend does not place frames on a CUDA device. */
            self->gpu_id = g_value_get_uint(value);
            log_noop_once(self, 5, "gpu-id");
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_eglglessink_get_property(GObject *obj, guint prop_id, GValue *value,
                                            GParamSpec *pspec)
{
    GstNvEglGlesSink *self = GST_NV_EGLGLESSINK(obj);
    switch (prop_id) {
        case PROP_SYNC:
            g_value_set_boolean(value, self->sync);
            break;
        case PROP_QOS:
            g_value_set_boolean(value, self->qos);
            break;
        case PROP_ASYNC:
            g_value_set_boolean(value, self->async);
            break;
        case PROP_WINDOW_X:
            g_value_set_int(value, self->window_x);
            break;
        case PROP_WINDOW_Y:
            g_value_set_int(value, self->window_y);
            break;
        case PROP_WINDOW_WIDTH:
            g_value_set_int(value, self->window_width);
            break;
        case PROP_WINDOW_HEIGHT:
            g_value_set_int(value, self->window_height);
            break;
        case PROP_DISPLAY_ID:
            g_value_set_int(value, self->display_id);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nv_eglglessink_class_init(GstNvEglGlesSinkClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_eglglessink_debug, "nveglglessink", 0, "nveglglessink");

    gobject_class->set_property = gst_nv_eglglessink_set_property;
    gobject_class->get_property = gst_nv_eglglessink_get_property;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_eglglessink_change_state);
    GST_BIN_CLASS(klass)->handle_message = GST_DEBUG_FUNCPTR(gst_nv_eglglessink_handle_message);

    gst_element_class_set_static_metadata(element_class, "NvEglGlesSink", "Sink/Video",
                                          "DeepStream-compatible EGL/GLES sink (host fallback)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_template);

    g_object_class_install_property(
        gobject_class, PROP_SYNC,
        g_param_spec_boolean("sync", "sync", "Sync on the clock", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_QOS,
        g_param_spec_boolean("qos", "qos", "Generate Quality-of-Service events", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ASYNC,
        g_param_spec_boolean("async", "async", "Go asynchronously to PAUSED", TRUE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_WINDOW_X,
                                    g_param_spec_int("window-x", "window-x", "Window X position",
                                                     G_MININT, G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_WINDOW_Y,
                                    g_param_spec_int("window-y", "window-y", "Window Y position",
                                                     G_MININT, G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_WINDOW_WIDTH,
                                    g_param_spec_int("window-width", "window-width", "Window width",
                                                     0, G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_WINDOW_HEIGHT,
                                    g_param_spec_int("window-height", "window-height",
                                                     "Window height", 0, G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_DISPLAY_ID,
                                    g_param_spec_int("display-id", "display-id", "Display ID", 0,
                                                     G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GPU_ID,
        g_param_spec_uint("gpu-id", "gpu-id", "GPU id (no-op on the host backend)", 0, G_MAXUINT, 0,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_eglglessink_init(GstNvEglGlesSink *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&sink_template);
    self->ghost_sink = gst_ghost_pad_new_no_target_from_template("sink", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_sink);
    gst_bin_set_suppressed_flags(GST_BIN(self), GST_ELEMENT_FLAG_SOURCE | GST_ELEMENT_FLAG_SINK);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SINK);
    self->sync = TRUE;
    self->qos = FALSE;
    self->async = TRUE;
}

gboolean gst_nv_eglglessink_register(GstPlugin *plugin)
{
    /* nv3dsink is the Jetson factory name; same GType / rank as nveglglessink. */
    if (!gst_element_register(plugin, "nveglglessink", GST_RANK_PRIMARY,
                              gst_nv_eglglessink_get_type()))
        return FALSE;
    return gst_element_register(plugin, "nv3dsink", GST_RANK_PRIMARY,
                                gst_nv_eglglessink_get_type());
}
