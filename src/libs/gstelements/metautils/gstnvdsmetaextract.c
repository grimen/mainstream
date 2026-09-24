/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmetaextract — GstBaseTransform. Property deserialize-lib from GREEN
 * gstnvdsmetaextract.cpp. Unset lib uses CPU builtin SEI deserialize.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsmetautils.h"
#include "meta_serialize.h"

#include <dlfcn.h>
#include <gst/audio/audio.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvdsmetaextract_debug);
#define GST_CAT_DEFAULT gst_nvdsmetaextract_debug

/* DS 9.1 pad templates: any video format (memory:NVMM) and any audio format
 * (memory:NVMM, interleaved or not); system memory accepted as well. */
#define AUDIO_FIELDS                                                                               \
    "format=(string)" GST_AUDIO_FORMATS_ALL ", layout=(string){ interleaved, non-interleaved }, "  \
    "channels=(int)[ 1, MAX ], rate=(int)[ 1, MAX ]"
#define VIDEO_SYS_CAPS GST_VIDEO_CAPS_MAKE(GST_VIDEO_FORMATS_ALL)
#define VIDEO_NVMM_CAPS GST_VIDEO_CAPS_MAKE_WITH_FEATURES("memory:NVMM", GST_VIDEO_FORMATS_ALL)
#define META_CAPS                                                                                  \
    VIDEO_SYS_CAPS "; " VIDEO_NVMM_CAPS "; audio/x-raw, " AUDIO_FIELDS                             \
                   "; audio/x-raw(memory:NVMM), " AUDIO_FIELDS

enum { PROP_0, PROP_DESERIALIZE_LIB };

typedef void (*NvDsDeserializeFunc)(GstBuffer *buf);

typedef struct _GstNvDsMetaExtract {
    GstBaseTransform parent;
    gchar *deserialize_lib;
    void *lib_handle;
    NvDsDeserializeFunc deserialize_func;
} GstNvDsMetaExtract;

typedef struct _GstNvDsMetaExtractClass {
    GstBaseTransformClass parent_class;
} GstNvDsMetaExtractClass;

#define GST_TYPE_NVDSMETAEXTRACT (gst_nvdsmetaextract_get_type())
#define GST_NVDSMETAEXTRACT(obj)                                                                   \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMETAEXTRACT, GstNvDsMetaExtract))

G_DEFINE_TYPE(GstNvDsMetaExtract, gst_nvdsmetaextract, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(META_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(META_CAPS));

static void gst_nvdsmetaextract_set_property(GObject *object, guint prop_id, const GValue *value,
                                             GParamSpec *pspec)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(object);
    switch (prop_id) {
        case PROP_DESERIALIZE_LIB:
            g_free(self->deserialize_lib);
            self->deserialize_lib = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsmetaextract_get_property(GObject *object, guint prop_id, GValue *value,
                                             GParamSpec *pspec)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(object);
    switch (prop_id) {
        case PROP_DESERIALIZE_LIB:
            g_value_set_string(value, self->deserialize_lib);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvdsmetaextract_start(GstBaseTransform *trans)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(trans);
    self->deserialize_func = nvds_meta_deserialize_builtin;
    if (self->lib_handle) {
        dlclose(self->lib_handle);
        self->lib_handle = NULL;
    }
    if (self->deserialize_lib && self->deserialize_lib[0] != '\0' &&
        g_strcmp0(self->deserialize_lib, "builtin") != 0) {
        NvDsDeserializeFunc fn;
        self->lib_handle = dlopen(self->deserialize_lib, RTLD_NOW);
        if (!self->lib_handle) {
            GST_ERROR_OBJECT(self, "deserialize-lib %s: %s", self->deserialize_lib, dlerror());
            return FALSE;
        }
        fn = (NvDsDeserializeFunc)dlsym(self->lib_handle, "deserialize_data");
        if (!fn) {
            GST_ERROR_OBJECT(self, "deserialize_data missing in %s", self->deserialize_lib);
            return FALSE;
        }
        self->deserialize_func = fn;
    }
    return TRUE;
}

static gboolean gst_nvdsmetaextract_stop(GstBaseTransform *trans)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(trans);
    if (self->lib_handle) {
        dlclose(self->lib_handle);
        self->lib_handle = NULL;
    }
    self->deserialize_func = nvds_meta_deserialize_builtin;
    return TRUE;
}

static GstFlowReturn gst_nvdsmetaextract_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(trans);
    if (self->deserialize_func)
        self->deserialize_func(buf);
    return GST_FLOW_OK;
}

static void gst_nvdsmetaextract_finalize(GObject *object)
{
    GstNvDsMetaExtract *self = GST_NVDSMETAEXTRACT(object);
    g_free(self->deserialize_lib);
    if (self->lib_handle)
        dlclose(self->lib_handle);
    G_OBJECT_CLASS(gst_nvdsmetaextract_parent_class)->finalize(object);
}

static void gst_nvdsmetaextract_class_init(GstNvDsMetaExtractClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdsmetaextract_set_property;
    gobject_class->get_property = gst_nvdsmetaextract_get_property;
    gobject_class->finalize = gst_nvdsmetaextract_finalize;

    g_object_class_install_property(
        gobject_class, PROP_DESERIALIZE_LIB,
        g_param_spec_string("deserialize-lib", "De-serialization library name",
                            "Set de-serialization library Name to be used", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "nvdsmetaextract", "Filter/Video",
                                          "Deserialize NvDs meta from SEI / deserialize-lib",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &src_template);
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsmetaextract_transform_ip);
    trans_class->start = GST_DEBUG_FUNCPTR(gst_nvdsmetaextract_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_nvdsmetaextract_stop);
    trans_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvdsmetaextract_init(GstNvDsMetaExtract *self)
{
    self->deserialize_lib = NULL;
    self->lib_handle = NULL;
    self->deserialize_func = nvds_meta_deserialize_builtin;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}

gboolean gst_nvdsmetaextract_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsmetaextract_debug, "nvdsmetaextract", 0, "nvdsmetaextract");
    return gst_element_register(plugin, "nvdsmetaextract", GST_RANK_NONE, GST_TYPE_NVDSMETAEXTRACT);
}

gboolean gst_nvdsmetautils_register(GstPlugin *plugin)
{
    return gst_nvdsmetainsert_register(plugin) && gst_nvdsmetaextract_register(plugin);
}
