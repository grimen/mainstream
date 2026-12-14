/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsvideotemplate — GstBaseTransform that dlopens customlib-name and
 * calls ProcessBuffer. Missing lib is CPU identity. HIP fill is optional
 * via customlib-props hip-fill:1 on CUDA_DEVICE RGBA.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsvideotemplate.h"

#include "customlib.h"
#include "videotemplate_hip.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvdsvideotemplate_debug);
#define GST_CAT_DEFAULT gst_nvdsvideotemplate_debug

#define DEFAULT_GPU_ID 0
#define HIP_FILL_R 0xA1
#define HIP_FILL_G 0xB2
#define HIP_FILL_B 0xC3
#define HIP_FILL_A 0xFF

#define VIDEO_CAPS                                                                                 \
    "video/x-raw, format=(string){ NV12, RGBA, I420 }; "                                           \
    "video/x-raw(memory:NVMM), format=(string){ NV12, RGBA, I420, RGB, BGR, GRAY8 }"

enum {
    PROP_0,
    PROP_CUSTOMLIB_NAME,
    PROP_GPU_DEVICE_ID,
    PROP_CUSTOMLIB_PROPS,
    PROP_CUSTOMLIB_PROPS_VALUES,
    PROP_DUMMY_META_INSERT,
    PROP_FILL_DUMMY_BATCH_META,
    PROP_CONFIG_FILE_PATH,
    PROP_CUSTOMLIB_ABI
};

typedef struct {
    gchar *key;
    gchar *value;
} PropKV;

typedef struct _GstNvDsVideoTemplate {
    GstBaseTransform parent;
    gchar *custom_lib_name;
    gchar *custom_prop_string;
    gchar *custom_lib_abi;
    gchar *config_file;
    guint gpu_id;
    gboolean dummy_meta_insert;
    gboolean fill_dummy_batch_meta;
    gboolean config_locked;
    gboolean hip_fill;
    GPtrArray *props;
    NvDsCustomLib algo;
    gboolean algo_open;
} GstNvDsVideoTemplate;

typedef struct _GstNvDsVideoTemplateClass {
    GstBaseTransformClass parent_class;
} GstNvDsVideoTemplateClass;

#define GST_TYPE_NVDSVIDEOTEMPLATE (gst_nvdsvideotemplate_get_type())
#define GST_NVDSVIDEOTEMPLATE(obj)                                                                 \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSVIDEOTEMPLATE, GstNvDsVideoTemplate))

G_DEFINE_TYPE(GstNvDsVideoTemplate, gst_nvdsvideotemplate, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void prop_free(gpointer p)
{
    /* GPtrArray only stores non-null PropKV* entries created by add_prop(). */
    PropKV *kv = p;
    g_free(kv->key);
    g_free(kv->value);
    g_free(kv);
}

static gboolean hip_fill_truthy(const char *v)
{
    return v && (g_ascii_strcasecmp(v, "1") == 0 || g_ascii_strcasecmp(v, "true") == 0);
}

static void add_prop(GstNvDsVideoTemplate *self, const char *key, const char *value)
{
    PropKV *kv;

    /* Callers always pass non-null key and value strings. */
    kv = g_new0(PropKV, 1);
    kv->key = g_strdup(key);
    kv->value = g_strdup(value);
    g_ptr_array_add(self->props, kv);
    if (g_strcmp0(key, "hip-fill") == 0)
        self->hip_fill = hip_fill_truthy(value);
}

static gboolean parse_customlib_props(GstNvDsVideoTemplate *self, const char *s)
{
    const char *colon;
    gchar *key, *val;

    /* Callers only pass non-null customlib-props strings. */
    colon = strchr(s, ':');
    if (!colon || colon == s)
        return FALSE;
    key = g_strndup(s, (gsize)(colon - s));
    val = g_strdup(colon + 1);
    add_prop(self, key, val);
    g_free(key);
    g_free(val);
    return TRUE;
}

static gboolean parse_config_file(GstNvDsVideoTemplate *self)
{
    gchar *contents = NULL;
    gchar **lines;
    gsize i;

    /* Caller checks self->config_file != NULL before calling. */
    if (!g_file_get_contents(self->config_file, &contents, NULL, NULL))
        return FALSE;
    lines = g_strsplit(contents, "\n", -1);
    g_free(contents);
    for (i = 0; lines[i]; i++) {
        gchar *line = g_strstrip(lines[i]);
        gchar *eq, *key, *val;
        if (line[0] == '\0' || line[0] == '#')
            continue;
        eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        key = g_strstrip(line);
        val = g_strstrip(eq + 1);
        if (g_strcmp0(key, "customlib-name") == 0) {
            g_free(self->custom_lib_name);
            self->custom_lib_name = g_strdup(val);
        }
        else if (g_strcmp0(key, "gpu-id") == 0) {
            self->gpu_id = (guint)g_ascii_strtoull(val, NULL, 10);
        }
        else if (g_strcmp0(key, "dummy-meta-insert") == 0) {
            self->dummy_meta_insert = hip_fill_truthy(val);
        }
        else if (g_strcmp0(key, "fill-dummy-batch-meta") == 0) {
            self->fill_dummy_batch_meta = hip_fill_truthy(val);
        }
        else if (g_str_has_prefix(key, "customlib-props")) {
            g_free(self->custom_prop_string);
            self->custom_prop_string = g_strdup(val);
            parse_customlib_props(self, val);
        }
        else if (g_strcmp0(key, "customlib-abi") == 0) {
            g_free(self->custom_lib_abi);
            self->custom_lib_abi = g_strdup(val);
        }
    }
    g_strfreev(lines);
    return TRUE;
}

static void gst_nvdsvideotemplate_set_property(GObject *object, guint prop_id, const GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(object);

    switch (prop_id) {
        case PROP_CONFIG_FILE_PATH:
            g_free(self->config_file);
            self->config_file = g_value_dup_string(value);
            if (self->config_file) {
                if (parse_config_file(self))
                    self->config_locked = TRUE;
            }
            break;
        case PROP_GPU_DEVICE_ID:
            if (!self->config_locked)
                self->gpu_id = g_value_get_uint(value);
            break;
        case PROP_DUMMY_META_INSERT:
            if (!self->config_locked)
                self->dummy_meta_insert = g_value_get_boolean(value);
            break;
        case PROP_FILL_DUMMY_BATCH_META:
            if (!self->config_locked)
                self->fill_dummy_batch_meta = g_value_get_boolean(value);
            break;
        case PROP_CUSTOMLIB_NAME:
            if (!self->config_locked) {
                g_free(self->custom_lib_name);
                self->custom_lib_name = g_value_dup_string(value);
            }
            break;
        case PROP_CUSTOMLIB_ABI:
            if (!self->config_locked) {
                g_free(self->custom_lib_abi);
                self->custom_lib_abi = g_value_dup_string(value);
            }
            break;
        case PROP_CUSTOMLIB_PROPS:
            if (!self->config_locked) {
                g_free(self->custom_prop_string);
                self->custom_prop_string = g_value_dup_string(value);
                if (self->custom_prop_string &&
                    !parse_customlib_props(self, self->custom_prop_string)) {
                    GST_ERROR_OBJECT(self, "customlib-props required format is key:value");
                }
                if (self->algo_open && self->custom_prop_string) {
                    const char *colon = strchr(self->custom_prop_string, ':');
                    if (colon && colon != self->custom_prop_string) {
                        gchar *k = g_strndup(self->custom_prop_string,
                                             (gsize)(colon - self->custom_prop_string));
                        if (!nvds_customlib_set_property(&self->algo, k, colon + 1))
                            GST_ELEMENT_ERROR(self, LIBRARY, SETTINGS,
                                              ("Custom library rejected property %s", k),
                                              ("customlib-props=%s", self->custom_prop_string));
                        g_free(k);
                    }
                }
            }
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsvideotemplate_get_property(GObject *object, guint prop_id, GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(object);

    switch (prop_id) {
        case PROP_CONFIG_FILE_PATH:
            g_value_set_string(value, self->config_file);
            break;
        case PROP_GPU_DEVICE_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        case PROP_CUSTOMLIB_NAME:
            g_value_set_string(value, self->custom_lib_name);
            break;
        case PROP_CUSTOMLIB_ABI:
            g_value_set_string(value, self->custom_lib_abi ? self->custom_lib_abi : "auto");
            break;
        case PROP_CUSTOMLIB_PROPS:
            g_value_set_string(value, self->custom_prop_string);
            break;
        case PROP_CUSTOMLIB_PROPS_VALUES: {
            const char *env = g_getenv("NVDS_CUSTOMLIB");
            char *s = NULL;
            if (env && env[0])
                s = nvds_customlib_query_path(env);
            else if (self->algo_open)
                s = nvds_customlib_query(&self->algo);
            g_value_set_string(value, s);
            g_free(s);
            break;
        }
        case PROP_DUMMY_META_INSERT:
            g_value_set_boolean(value, self->dummy_meta_insert);
            break;
        case PROP_FILL_DUMMY_BATCH_META:
            g_value_set_boolean(value, self->fill_dummy_batch_meta);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static int abi_from_string(const char *s)
{
    if (!s || s[0] == '\0' || g_ascii_strcasecmp(s, "auto") == 0)
        return NVDS_CUSTOMLIB_ABI_AUTO;
    if (g_ascii_strcasecmp(s, "c") == 0)
        return NVDS_CUSTOMLIB_ABI_C;
    if (g_ascii_strcasecmp(s, "cxx") == 0)
        return NVDS_CUSTOMLIB_ABI_CXX;
    return -1;
}

static gboolean gst_nvdsvideotemplate_start(GstBaseTransform *trans)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    NvDsCustomLibCreateParams params;
    GError *err = NULL;
    guint i;
    int abi = abi_from_string(self->custom_lib_abi);

    if (abi < 0) {
        GST_ERROR_OBJECT(self, "customlib-abi must be auto, c, or cxx");
        return FALSE;
    }
    memset(&params, 0, sizeof(params));
    params.element = trans;
    params.gpu_id = self->gpu_id;
    params.dummy_meta_insert = self->dummy_meta_insert;
    params.fill_dummy_batch_meta = self->fill_dummy_batch_meta;
    params.abi = abi;
    if (self->algo_open) {
        nvds_customlib_close(&self->algo);
        self->algo_open = FALSE;
    }
    if (!nvds_customlib_open(&self->algo, self->custom_lib_name, &params, &err)) {
        GST_ERROR_OBJECT(self, "customlib-name %s: %s", self->custom_lib_name,
                         err ? err->message : "open failed");
        g_clear_error(&err);
        return FALSE;
    }
    self->algo_open = TRUE;
    for (i = 0; i < self->props->len; i++) {
        PropKV *kv = g_ptr_array_index(self->props, i);
        if (!nvds_customlib_set_property(&self->algo, kv->key, kv->value)) {
            GST_ERROR_OBJECT(self, "Custom library rejected property %s:%s", kv->key, kv->value);
            nvds_customlib_close(&self->algo);
            self->algo_open = FALSE;
            return FALSE;
        }
    }
    return TRUE;
}

static gboolean gst_nvdsvideotemplate_stop(GstBaseTransform *trans)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    if (self->algo_open) {
        nvds_customlib_close(&self->algo);
        self->algo_open = FALSE;
    }
    return TRUE;
}

static gboolean gst_nvdsvideotemplate_set_caps(GstBaseTransform *trans, GstCaps *in_caps,
                                               GstCaps *out_caps)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    NvDsCustomLibCreateParams params = {0};

    params.element = trans;
    params.in_caps = in_caps;
    params.out_caps = out_caps;
    params.gpu_id = self->gpu_id;
    params.dummy_meta_insert = self->dummy_meta_insert;
    params.fill_dummy_batch_meta = self->fill_dummy_batch_meta;
    params.abi = abi_from_string(self->custom_lib_abi);
    if (params.abi < 0)
        params.abi = NVDS_CUSTOMLIB_ABI_AUTO;
    return nvds_customlib_set_init_params(&self->algo, &params) != 0;
}

static GstCaps *gst_nvdsvideotemplate_transform_caps(GstBaseTransform *trans,
                                                     GstPadDirection direction, GstCaps *in_caps,
                                                     GstCaps *filter)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    GstBaseTransformClass *parent = GST_BASE_TRANSFORM_CLASS(gst_nvdsvideotemplate_parent_class);
    GstCaps *base = parent->transform_caps ? parent->transform_caps(trans, direction, in_caps, NULL)
                                           : gst_caps_ref(in_caps);
    GstCaps *result = base;

    if (self->algo.get_compatible_caps) {
        GstCaps *compatible =
            nvds_customlib_get_compatible_caps(&self->algo, direction, in_caps, gst_caps_ref(base));
        result = compatible ? gst_caps_intersect_full(base, compatible, GST_CAPS_INTERSECT_FIRST)
                            : gst_caps_new_empty();
        if (compatible)
            gst_caps_unref(compatible);
        gst_caps_unref(base);
    }
    if (filter) {
        GstCaps *filtered = gst_caps_intersect_full(result, filter, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = filtered;
    }
    return result;
}

static gboolean gst_nvdsvideotemplate_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);

    if (!nvds_customlib_handle_event(&self->algo, event)) {
        gst_event_unref(event);
        return FALSE;
    }
    return GST_BASE_TRANSFORM_CLASS(gst_nvdsvideotemplate_parent_class)->sink_event(trans, event);
}

static GstFlowReturn gst_nvdsvideotemplate_finish_buffer(GstNvDsVideoTemplate *self, GstBuffer *buf,
                                                         int rc)
{
    NvBufSurface *surf;

    if (rc == NVDS_CUSTOM_BUFFER_DROP || rc == NVDS_CUSTOM_BUFFER_ASYNC)
        return GST_BASE_TRANSFORM_FLOW_DROPPED;
    if (rc != NVDS_CUSTOM_BUFFER_OK)
        return GST_FLOW_ERROR;
    if (self->hip_fill) {
        surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf), nvq());
        if (surf && surf->memType == NVBUF_MEM_CUDA_DEVICE &&
            !gst_nvdsvideotemplate_hip_fill(surf, self->gpu_id, HIP_FILL_R, HIP_FILL_G, HIP_FILL_B,
                                            HIP_FILL_A))
            return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvdsvideotemplate_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    if (self->algo.cxx_abi)
        return GST_FLOW_OK;
    return gst_nvdsvideotemplate_finish_buffer(self, buf, nvds_customlib_process(&self->algo, buf));
}

static GstFlowReturn gst_nvdsvideotemplate_generate_output(GstBaseTransform *trans,
                                                           GstBuffer **outbuf)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(trans);
    GstFlowReturn flow = GST_BASE_TRANSFORM_CLASS(gst_nvdsvideotemplate_parent_class)
                             ->generate_output(trans, outbuf);
    if (flow != GST_FLOW_OK || !*outbuf || !self->algo.cxx_abi)
        return flow;

    /* A DeepStream C++ library returning Buffer_Async owns the reference
     * passed to ProcessBuffer and may push it before the callback returns. */
    int rc = nvds_customlib_process(&self->algo, *outbuf);
    if (rc == NVDS_CUSTOM_BUFFER_ASYNC) {
        *outbuf = NULL;
        return GST_FLOW_OK;
    }
    return gst_nvdsvideotemplate_finish_buffer(self, *outbuf, rc);
}

static void gst_nvdsvideotemplate_finalize(GObject *object)
{
    GstNvDsVideoTemplate *self = GST_NVDSVIDEOTEMPLATE(object);
    if (self->algo_open)
        nvds_customlib_close(&self->algo);
    g_free(self->custom_lib_name);
    g_free(self->custom_prop_string);
    g_free(self->custom_lib_abi);
    g_free(self->config_file);
    if (self->props)
        g_ptr_array_free(self->props, TRUE);
    G_OBJECT_CLASS(gst_nvdsvideotemplate_parent_class)->finalize(object);
}

static void gst_nvdsvideotemplate_class_init(GstNvDsVideoTemplateClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdsvideotemplate_set_property;
    gobject_class->get_property = gst_nvdsvideotemplate_get_property;
    gobject_class->finalize = gst_nvdsvideotemplate_finalize;

    g_object_class_install_property(
        gobject_class, PROP_GPU_DEVICE_ID,
        g_param_spec_uint(
            "gpu-id", "Set GPU Device ID", "Set GPU Device ID", 0, G_MAXUINT, DEFAULT_GPU_ID,
            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE_PATH,
        g_param_spec_string("config-file", "Config file path",
                            "Set config file path to load properties from (takes precedence over "
                            "individual properties)",
                            NULL, (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOMLIB_NAME,
        g_param_spec_string("customlib-name", "Custom library name",
                            "Set custom library Name to be used", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOMLIB_ABI,
        g_param_spec_string("customlib-abi", "Custom library ABI",
                            "auto, c, or cxx. auto uses the C callback ABI when ProcessBuffer and "
                            "DestroyCustomAlgoCtx are both exported, and the C++ IDSCustomLibrary "
                            "factory otherwise. It does not guess CreateCustomAlgoCtx's signature.",
                            "auto", (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOMLIB_PROPS,
        g_param_spec_string("customlib-props", "Custom Library Properties",
                            "Set Custom Library Properties (key:value) string, can be set multiple "
                            "times, vector is maintained internally",
                            NULL, (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CUSTOMLIB_PROPS_VALUES,
        g_param_spec_string("props-values", "Custom library property values",
                            "Customlib property values", NULL,
                            (GParamFlags)(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_DUMMY_META_INSERT,
        g_param_spec_boolean("dummy-meta-insert", "dummy-meta-insert",
                             "Set to enable dummy meta data insertion", FALSE,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_FILL_DUMMY_BATCH_META,
        g_param_spec_boolean("fill-dummy-batch-meta", "fill-dummy-batch-meta",
                             "Set to fill dummy batch meta data sent from nvstreammux", FALSE,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "nvdsvideotemplate", "Filter/Video",
                                          "Custom-lib hook for transform/in-place video processing",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);

    trans_class->start = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_stop);
    trans_class->set_caps = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_set_caps);
    trans_class->transform_caps = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_transform_caps);
    trans_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_sink_event);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_transform_ip);
    trans_class->generate_output = GST_DEBUG_FUNCPTR(gst_nvdsvideotemplate_generate_output);
    trans_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvdsvideotemplate_init(GstNvDsVideoTemplate *self)
{
    self->gpu_id = DEFAULT_GPU_ID;
    self->props = g_ptr_array_new_with_free_func(prop_free);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvdsvideotemplate_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsvideotemplate_debug, "nvdsvideotemplate", 0,
                            "nvdsvideotemplate");
    return gst_element_register(plugin, "nvdsvideotemplate", GST_RANK_PRIMARY,
                                GST_TYPE_NVDSVIDEOTEMPLATE);
}
