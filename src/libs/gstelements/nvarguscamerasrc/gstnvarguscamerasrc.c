/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvarguscamerasrc — clean-room GstBin matching the DS nvarguscamerasrc
 * factory / pad / property contract (public gst-inspect + #198). Inner
 * graph: v4l2src (libcamerasrc if v4l2src is absent). sensor-id / device
 * map to v4l2src device=/dev/videoN. Argus/ISP keys are accepted no-ops.
 * Do not clone libargus/CSI/ISP.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvarguscamerasrc.h"

#include <stdio.h>
#include <string.h>

#define DEFAULT_SENSOR_ID 0
#define DEFAULT_SENSOR_MODE -1
#define DEFAULT_BUFAPI FALSE
#define DEFAULT_SILENT TRUE
#define DEFAULT_TIMEOUT 0
#define DEFAULT_WBMODE 1
#define DEFAULT_SATURATION 1.0f
#define DEFAULT_TNR_STRENGTH -1.0f
#define DEFAULT_TNR_MODE 1
#define DEFAULT_EE_MODE 1
#define DEFAULT_EE_STRENGTH -1.0f
#define DEFAULT_AEANTIBANDING 1
#define DEFAULT_EXPOSURECOMP 0.0f
#define DEFAULT_AELOCK FALSE
#define DEFAULT_AWBLOCK FALSE
#define DEFAULT_MAXPERF FALSE
#define DEFAULT_NUM_BUFFERS -1
#define DEFAULT_DO_TIMESTAMP TRUE
#define DEFAULT_BLOCKSIZE 4096

#define SRC_CAPS                                                                                   \
    "video/x-raw, format=(string){ NV12, I420, UYVY, YUY2, YVYU, NV21, RGBx, BGRx, GRAY8 }, "      \
    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], framerate=(fraction)[ 0/1, MAX ]"

enum {
    PROP_0,
    PROP_SENSOR_ID,
    PROP_SENSOR_MODE,
    PROP_BUFAPI_VERSION,
    PROP_SILENT,
    PROP_TIMEOUT,
    PROP_WBMODE,
    PROP_SATURATION,
    PROP_EXPOSURETIMERANGE,
    PROP_GAINRANGE,
    PROP_ISPDIGITALGAINRANGE,
    PROP_TNR_STRENGTH,
    PROP_TNR_MODE,
    PROP_EE_MODE,
    PROP_EE_STRENGTH,
    PROP_AEANTIBANDING,
    PROP_EXPOSURECOMPENSATION,
    PROP_AELOCK,
    PROP_AWBLOCK,
    PROP_MAXPERF,
    PROP_NUM_BUFFERS,
    PROP_DO_TIMESTAMP,
    PROP_BLOCKSIZE,
    PROP_DEVICE
};

typedef struct _GstNvArgusCameraSrc GstNvArgusCameraSrc;
typedef struct _GstNvArgusCameraSrcClass GstNvArgusCameraSrcClass;

struct _GstNvArgusCameraSrcClass {
    GstBinClass parent_class;
};

struct _GstNvArgusCameraSrc {
    GstBin parent;
    GstPad *ghost_src;
    GstElement *src;

    gint sensor_id;
    gint sensor_mode;
    gboolean bufapi_version;
    gboolean silent;
    guint timeout;
    gint wbmode;
    gfloat saturation;
    gchar *exposuretimerange;
    gchar *gainrange;
    gchar *ispdigitalgainrange;
    gfloat tnr_strength;
    gint tnr_mode;
    gint ee_mode;
    gfloat ee_strength;
    gint aeantibanding;
    gfloat exposurecompensation;
    gboolean aelock;
    gboolean awblock;
    gboolean maxperf;
    gint num_buffers;
    gboolean do_timestamp;
    guint blocksize;
    gchar *device;
    guint noop_logged;
};

#define GST_TYPE_NV_ARGUS_CAMERA_SRC (gst_nv_argus_camera_src_get_type())
#define GST_NV_ARGUS_CAMERA_SRC(obj)                                                               \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NV_ARGUS_CAMERA_SRC, GstNvArgusCameraSrc))

G_DEFINE_TYPE(GstNvArgusCameraSrc, gst_nv_argus_camera_src, GST_TYPE_BIN);

#define GST_CAT_DEFAULT gst_nv_argus_camera_src_debug
GST_DEBUG_CATEGORY_STATIC(gst_nv_argus_camera_src_debug);

static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(SRC_CAPS));

static GType wbmode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "off", "off"},
                                        {1, "auto", "auto"},
                                        {2, "incandescent", "incandescent"},
                                        {3, "fluorescent", "fluorescent"},
                                        {4, "warm-fluorescent", "warm-fluorescent"},
                                        {5, "daylight", "daylight"},
                                        {6, "cloudy-daylight", "cloudy-daylight"},
                                        {7, "twilight", "twilight"},
                                        {8, "shade", "shade"},
                                        {9, "manual", "manual"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvArgusCamWBMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType tnr_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "NoiseReduction_Off", "off"},
                                        {1, "NoiseReduction_Fast", "fast"},
                                        {2, "NoiseReduction_HighQuality", "high-quality"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvArgusCamTNRMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType ee_mode_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "EdgeEnhancement_Off", "off"},
                                        {1, "EdgeEnhancement_Fast", "fast"},
                                        {2, "EdgeEnhancement_HighQuality", "high-quality"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvArgusCamEEMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

static GType aeantibanding_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "AeAntibandingMode_Off", "off"},
                                        {1, "AeAntibandingMode_Auto", "auto"},
                                        {2, "AeAntibandingMode_50HZ", "50hz"},
                                        {3, "AeAntibandingMode_60HZ", "60hz"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstMsNvArgusCamAeAntiBandingMode", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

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

static void log_noop_once(GstNvArgusCameraSrc *self, guint bit, const char *name)
{
    if (self->noop_logged & (1u << bit))
        return;
    self->noop_logged |= (1u << bit);
    GST_INFO_OBJECT(self, "%s accepted (no-op; no libargus ISP)", name);
}

static void apply_src_props(GstNvArgusCameraSrc *self)
{
    GstElement *s = self->src;
    const gchar *path;

    if (!s)
        return;
    path = (self->device && self->device[0]) ? self->device : "/dev/video0";
    if (has_prop(G_OBJECT(s), "device"))
        g_object_set(s, "device", path, NULL);
    if (has_prop(G_OBJECT(s), "camera-index"))
        g_object_set(s, "camera-index", self->sensor_id, NULL);
    if (has_prop(G_OBJECT(s), "num-buffers"))
        g_object_set(s, "num-buffers", self->num_buffers, NULL);
    if (has_prop(G_OBJECT(s), "do-timestamp"))
        g_object_set(s, "do-timestamp", self->do_timestamp, NULL);
    if (has_prop(G_OBJECT(s), "blocksize"))
        g_object_set(s, "blocksize", self->blocksize, NULL);
}

static gboolean ghost_src_to(GstNvArgusCameraSrc *self, GstElement *src)
{
    GstPad *pad = gst_element_get_static_pad(src, "src");
    gboolean ok = pad && gst_ghost_pad_set_target(GST_GHOST_PAD(self->ghost_src), pad);
    if (pad)
        gst_object_unref(pad);
    return ok;
}

static gboolean make_inner_src(GstNvArgusCameraSrc *self)
{
    const char *factory = NULL;

    if (self->src)
        return TRUE;
    if (have_factory("v4l2src"))
        factory = "v4l2src";
    else if (have_factory("libcamerasrc"))
        factory = "libcamerasrc";
    if (!factory)
        return FALSE;
    self->src = gst_element_factory_make(factory, "nvargus_inner_src");
    if (!self->src)
        return FALSE;
    if (!gst_bin_add(GST_BIN(self), self->src)) {
        gst_object_unref(self->src);
        self->src = NULL;
        return FALSE;
    }
    apply_src_props(self);
    if (!ghost_src_to(self, self->src))
        return FALSE;
    return TRUE;
}

static GstStateChangeReturn gst_nv_argus_camera_src_change_state(GstElement *element,
                                                                 GstStateChange transition)
{
    GstNvArgusCameraSrc *self = GST_NV_ARGUS_CAMERA_SRC(element);

    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        if (!make_inner_src(self)) {
            GST_ELEMENT_ERROR(self, RESOURCE, NOT_FOUND,
                              ("Need v4l2src or libcamerasrc for nvarguscamerasrc"), (NULL));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    return GST_ELEMENT_CLASS(gst_nv_argus_camera_src_parent_class)
        ->change_state(element, transition);
}

static gboolean parse_video_n(const gchar *path, gint *out)
{
    unsigned int n = 0;

    if (!path || sscanf(path, "/dev/video%u", &n) != 1)
        return FALSE;
    if (n > 255)
        return FALSE;
    *out = (gint)n;
    return TRUE;
}

static void gst_nv_argus_camera_src_set_property(GObject *obj, guint prop_id, const GValue *value,
                                                 GParamSpec *pspec)
{
    GstNvArgusCameraSrc *self = GST_NV_ARGUS_CAMERA_SRC(obj);

    switch (prop_id) {
        case PROP_SENSOR_ID:
            self->sensor_id = g_value_get_int(value);
            g_free(self->device);
            self->device = g_strdup_printf("/dev/video%d", self->sensor_id);
            apply_src_props(self);
            break;
        case PROP_DEVICE:
            g_free(self->device);
            self->device = g_value_dup_string(value);
            if (!self->device || !self->device[0]) {
                g_free(self->device);
                self->device = g_strdup_printf("/dev/video%d", self->sensor_id);
            }
            else {
                gint n;
                if (parse_video_n(self->device, &n))
                    self->sensor_id = n;
            }
            apply_src_props(self);
            break;
        case PROP_SENSOR_MODE:
            self->sensor_mode = g_value_get_int(value);
            log_noop_once(self, 0, "sensor-mode");
            break;
        case PROP_BUFAPI_VERSION:
            self->bufapi_version = g_value_get_boolean(value);
            log_noop_once(self, 1, "bufapi-version");
            break;
        case PROP_SILENT:
            self->silent = g_value_get_boolean(value);
            break;
        case PROP_TIMEOUT:
            self->timeout = g_value_get_uint(value);
            log_noop_once(self, 2, "timeout");
            break;
        case PROP_WBMODE:
            self->wbmode = g_value_get_enum(value);
            log_noop_once(self, 3, "wbmode");
            break;
        case PROP_SATURATION:
            self->saturation = g_value_get_float(value);
            log_noop_once(self, 4, "saturation");
            break;
        case PROP_EXPOSURETIMERANGE:
            g_free(self->exposuretimerange);
            self->exposuretimerange = g_value_dup_string(value);
            log_noop_once(self, 5, "exposuretimerange");
            break;
        case PROP_GAINRANGE:
            g_free(self->gainrange);
            self->gainrange = g_value_dup_string(value);
            log_noop_once(self, 6, "gainrange");
            break;
        case PROP_ISPDIGITALGAINRANGE:
            g_free(self->ispdigitalgainrange);
            self->ispdigitalgainrange = g_value_dup_string(value);
            log_noop_once(self, 7, "ispdigitalgainrange");
            break;
        case PROP_TNR_STRENGTH:
            self->tnr_strength = g_value_get_float(value);
            log_noop_once(self, 8, "tnr-strength");
            break;
        case PROP_TNR_MODE:
            self->tnr_mode = g_value_get_enum(value);
            log_noop_once(self, 9, "tnr-mode");
            break;
        case PROP_EE_MODE:
            self->ee_mode = g_value_get_enum(value);
            log_noop_once(self, 10, "ee-mode");
            break;
        case PROP_EE_STRENGTH:
            self->ee_strength = g_value_get_float(value);
            log_noop_once(self, 11, "ee-strength");
            break;
        case PROP_AEANTIBANDING:
            self->aeantibanding = g_value_get_enum(value);
            log_noop_once(self, 12, "aeantibanding");
            break;
        case PROP_EXPOSURECOMPENSATION:
            self->exposurecompensation = g_value_get_float(value);
            log_noop_once(self, 13, "exposurecompensation");
            break;
        case PROP_AELOCK:
            self->aelock = g_value_get_boolean(value);
            log_noop_once(self, 14, "aelock");
            break;
        case PROP_AWBLOCK:
            self->awblock = g_value_get_boolean(value);
            log_noop_once(self, 15, "awblock");
            break;
        case PROP_MAXPERF:
            self->maxperf = g_value_get_boolean(value);
            log_noop_once(self, 16, "maxperf");
            break;
        case PROP_NUM_BUFFERS:
            self->num_buffers = g_value_get_int(value);
            apply_src_props(self);
            break;
        case PROP_DO_TIMESTAMP:
            self->do_timestamp = g_value_get_boolean(value);
            apply_src_props(self);
            break;
        case PROP_BLOCKSIZE:
            self->blocksize = g_value_get_uint(value);
            apply_src_props(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_argus_camera_src_get_property(GObject *obj, guint prop_id, GValue *value,
                                                 GParamSpec *pspec)
{
    GstNvArgusCameraSrc *self = GST_NV_ARGUS_CAMERA_SRC(obj);

    switch (prop_id) {
        case PROP_SENSOR_ID:
            g_value_set_int(value, self->sensor_id);
            break;
        case PROP_DEVICE:
            g_value_set_string(value, self->device);
            break;
        case PROP_SENSOR_MODE:
            g_value_set_int(value, self->sensor_mode);
            break;
        case PROP_BUFAPI_VERSION:
            g_value_set_boolean(value, self->bufapi_version);
            break;
        case PROP_SILENT:
            g_value_set_boolean(value, self->silent);
            break;
        case PROP_TIMEOUT:
            g_value_set_uint(value, self->timeout);
            break;
        case PROP_WBMODE:
            g_value_set_enum(value, self->wbmode);
            break;
        case PROP_SATURATION:
            g_value_set_float(value, self->saturation);
            break;
        case PROP_EXPOSURETIMERANGE:
            g_value_set_string(value, self->exposuretimerange);
            break;
        case PROP_GAINRANGE:
            g_value_set_string(value, self->gainrange);
            break;
        case PROP_ISPDIGITALGAINRANGE:
            g_value_set_string(value, self->ispdigitalgainrange);
            break;
        case PROP_TNR_STRENGTH:
            g_value_set_float(value, self->tnr_strength);
            break;
        case PROP_TNR_MODE:
            g_value_set_enum(value, self->tnr_mode);
            break;
        case PROP_EE_MODE:
            g_value_set_enum(value, self->ee_mode);
            break;
        case PROP_EE_STRENGTH:
            g_value_set_float(value, self->ee_strength);
            break;
        case PROP_AEANTIBANDING:
            g_value_set_enum(value, self->aeantibanding);
            break;
        case PROP_EXPOSURECOMPENSATION:
            g_value_set_float(value, self->exposurecompensation);
            break;
        case PROP_AELOCK:
            g_value_set_boolean(value, self->aelock);
            break;
        case PROP_AWBLOCK:
            g_value_set_boolean(value, self->awblock);
            break;
        case PROP_MAXPERF:
            g_value_set_boolean(value, self->maxperf);
            break;
        case PROP_NUM_BUFFERS:
            g_value_set_int(value, self->num_buffers);
            break;
        case PROP_DO_TIMESTAMP:
            g_value_set_boolean(value, self->do_timestamp);
            break;
        case PROP_BLOCKSIZE:
            g_value_set_uint(value, self->blocksize);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
            break;
    }
}

static void gst_nv_argus_camera_src_finalize(GObject *obj)
{
    GstNvArgusCameraSrc *self = GST_NV_ARGUS_CAMERA_SRC(obj);

    g_free(self->exposuretimerange);
    g_free(self->gainrange);
    g_free(self->ispdigitalgainrange);
    g_free(self->device);
    G_OBJECT_CLASS(gst_nv_argus_camera_src_parent_class)->finalize(obj);
}

static void gst_nv_argus_camera_src_class_init(GstNvArgusCameraSrcClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nv_argus_camera_src_debug, "nvarguscamerasrc", 0,
                            "nvarguscamerasrc");

    gobject_class->set_property = gst_nv_argus_camera_src_set_property;
    gobject_class->get_property = gst_nv_argus_camera_src_get_property;
    gobject_class->finalize = gst_nv_argus_camera_src_finalize;
    element_class->change_state = GST_DEBUG_FUNCPTR(gst_nv_argus_camera_src_change_state);

    gst_element_class_set_static_metadata(element_class, "NvArgusCameraSrc", "Video/Capture",
                                          "DeepStream-compatible camera source (v4l2src wrap)",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &src_template);

    g_object_class_install_property(
        gobject_class, PROP_SENSOR_ID,
        g_param_spec_int("sensor-id", "Sensor ID", "Set the id of camera sensor to use. Default 0.",
                         0, 255, DEFAULT_SENSOR_ID,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DEVICE,
        g_param_spec_string("device", "Device", "V4L2 device path (maps from sensor-id)",
                            "/dev/video0",
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(gobject_class, PROP_SENSOR_MODE,
                                    g_param_spec_int("sensor-mode", "Sensor mode",
                                                     "Select sensor mode; -1 auto/best match", -1,
                                                     G_MAXINT, DEFAULT_SENSOR_MODE,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_BUFAPI_VERSION,
        g_param_spec_boolean("bufapi-version", "bufapi-version",
                             "Enable new buffer API (no-op on v4l2src wrap)", DEFAULT_BUFAPI,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SILENT,
        g_param_spec_boolean("silent", "Silent", "Produce verbose output ?", DEFAULT_SILENT,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_TIMEOUT,
        g_param_spec_uint("timeout", "Timeout", "timeout to capture in seconds", 0, G_MAXINT,
                          DEFAULT_TIMEOUT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_WBMODE,
        g_param_spec_enum("wbmode", "White balance mode",
                          "White balance affects the color temperature of the photo",
                          wbmode_get_type(), DEFAULT_WBMODE,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SATURATION,
        g_param_spec_float("saturation", "Saturation", "Property to adjust saturation value", 0.0f,
                           2.0f, DEFAULT_SATURATION, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_EXPOSURETIMERANGE,
        g_param_spec_string("exposuretimerange", "Exposure time range",
                            "Exposure Time Range (low, high) in nanoseconds", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_GAINRANGE,
        g_param_spec_string("gainrange", "Gain range", "Gain Time Range (low, high)", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_ISPDIGITALGAINRANGE,
        g_param_spec_string("ispdigitalgainrange", "ISP digital gain range",
                            "ISP Digital Gain Range (low, high)", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_TNR_STRENGTH,
        g_param_spec_float("tnr-strength", "TNR strength",
                           "property to adjust temporal noise reduction strength", -1.0f, 1.0f,
                           DEFAULT_TNR_STRENGTH, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_TNR_MODE,
        g_param_spec_enum("tnr-mode", "TNR mode",
                          "property to select temporal noise reduction mode", tnr_mode_get_type(),
                          DEFAULT_TNR_MODE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_EE_MODE,
                                    g_param_spec_enum("ee-mode", "EE mode",
                                                      "property to select edge enhancement mode",
                                                      ee_mode_get_type(), DEFAULT_EE_MODE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_EE_STRENGTH,
        g_param_spec_float("ee-strength", "EE strength",
                           "property to adjust edge enhancement strength", -1.0f, 1.0f,
                           DEFAULT_EE_STRENGTH, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_AEANTIBANDING,
        g_param_spec_enum("aeantibanding", "AE antibanding",
                          "property to set the auto exposure antibanding mode",
                          aeantibanding_get_type(), DEFAULT_AEANTIBANDING,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_EXPOSURECOMPENSATION,
        g_param_spec_float("exposurecompensation", "Exposure compensation",
                           "property to adjust exposure compensation", -2.0f, 2.0f,
                           DEFAULT_EXPOSURECOMP, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_AELOCK,
        g_param_spec_boolean("aelock", "AE lock", "set or unset the auto exposure lock",
                             DEFAULT_AELOCK, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_AWBLOCK,
        g_param_spec_boolean("awblock", "AWB lock", "set or unset the auto white balance lock",
                             DEFAULT_AWBLOCK, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_MAXPERF,
        g_param_spec_boolean("maxperf", "Max performance", "set or unset the max performace",
                             DEFAULT_MAXPERF, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_NUM_BUFFERS,
        g_param_spec_int("num-buffers", "num-buffers",
                         "Number of buffers to output before sending EOS (-1 = unlimited)", -1,
                         G_MAXINT, DEFAULT_NUM_BUFFERS,
                         G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
    g_object_class_install_property(
        gobject_class, PROP_DO_TIMESTAMP,
        g_param_spec_boolean("do-timestamp", "do-timestamp", "Apply current stream time to buffers",
                             DEFAULT_DO_TIMESTAMP, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(gobject_class, PROP_BLOCKSIZE,
                                    g_param_spec_uint("blocksize", "blocksize",
                                                      "Size in bytes to read per buffer", 0,
                                                      G_MAXUINT, DEFAULT_BLOCKSIZE,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void gst_nv_argus_camera_src_init(GstNvArgusCameraSrc *self)
{
    GstPadTemplate *tmpl = gst_static_pad_template_get(&src_template);

    self->ghost_src = gst_ghost_pad_new_no_target_from_template("src", tmpl);
    gst_object_unref(tmpl);
    gst_element_add_pad(GST_ELEMENT(self), self->ghost_src);
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SOURCE);

    self->sensor_id = DEFAULT_SENSOR_ID;
    self->sensor_mode = DEFAULT_SENSOR_MODE;
    self->bufapi_version = DEFAULT_BUFAPI;
    self->silent = DEFAULT_SILENT;
    self->timeout = DEFAULT_TIMEOUT;
    self->wbmode = DEFAULT_WBMODE;
    self->saturation = DEFAULT_SATURATION;
    self->tnr_strength = DEFAULT_TNR_STRENGTH;
    self->tnr_mode = DEFAULT_TNR_MODE;
    self->ee_mode = DEFAULT_EE_MODE;
    self->ee_strength = DEFAULT_EE_STRENGTH;
    self->aeantibanding = DEFAULT_AEANTIBANDING;
    self->exposurecompensation = DEFAULT_EXPOSURECOMP;
    self->aelock = DEFAULT_AELOCK;
    self->awblock = DEFAULT_AWBLOCK;
    self->maxperf = DEFAULT_MAXPERF;
    self->num_buffers = DEFAULT_NUM_BUFFERS;
    self->do_timestamp = DEFAULT_DO_TIMESTAMP;
    self->blocksize = DEFAULT_BLOCKSIZE;
    self->device = g_strdup("/dev/video0");

    (void)make_inner_src(self);
}

gboolean gst_nv_argus_camera_src_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvarguscamerasrc", GST_RANK_PRIMARY,
                                GST_TYPE_NV_ARGUS_CAMERA_SRC);
}
