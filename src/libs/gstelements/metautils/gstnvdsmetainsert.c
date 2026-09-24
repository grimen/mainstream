/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmetainsert — GstBaseTransform. Property serialize-lib from GREEN
 * gstnvdsmetainsert.cpp. Unset lib uses CPU builtin SEI serialize.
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

GST_DEBUG_CATEGORY_STATIC(gst_nvdsmetainsert_debug);
#define GST_CAT_DEFAULT gst_nvdsmetainsert_debug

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

enum { PROP_0, PROP_SERIALIZE_LIB };

typedef void (*NvDsSerializeFunc)(GstBuffer *buf);

typedef struct _GstNvDsMetaInsert {
    GstBaseTransform parent;
    gchar *serialize_lib;
    void *lib_handle;
    NvDsSerializeFunc serialize_func;
} GstNvDsMetaInsert;

typedef struct _GstNvDsMetaInsertClass {
    GstBaseTransformClass parent_class;
} GstNvDsMetaInsertClass;

#define GST_TYPE_NVDSMETAINSERT (gst_nvdsmetainsert_get_type())
#define GST_NVDSMETAINSERT(obj)                                                                    \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMETAINSERT, GstNvDsMetaInsert))

G_DEFINE_TYPE(GstNvDsMetaInsert, gst_nvdsmetainsert, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(META_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(META_CAPS));

static void gst_nvdsmetainsert_set_property(GObject *object, guint prop_id, const GValue *value,
                                            GParamSpec *pspec)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(object);
    switch (prop_id) {
        case PROP_SERIALIZE_LIB:
            g_free(self->serialize_lib);
            self->serialize_lib = g_value_dup_string(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsmetainsert_get_property(GObject *object, guint prop_id, GValue *value,
                                            GParamSpec *pspec)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(object);
    switch (prop_id) {
        case PROP_SERIALIZE_LIB:
            g_value_set_string(value, self->serialize_lib);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvdsmetainsert_start(GstBaseTransform *trans)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(trans);
    self->serialize_func = nvds_meta_serialize_builtin;
    if (self->lib_handle) {
        dlclose(self->lib_handle);
        self->lib_handle = NULL;
    }
    if (self->serialize_lib && self->serialize_lib[0] != '\0' &&
        g_strcmp0(self->serialize_lib, "builtin") != 0) {
        NvDsSerializeFunc fn;
        self->lib_handle = dlopen(self->serialize_lib, RTLD_NOW);
        if (!self->lib_handle) {
            GST_ERROR_OBJECT(self, "serialize-lib %s: %s", self->serialize_lib, dlerror());
            return FALSE;
        }
        fn = (NvDsSerializeFunc)dlsym(self->lib_handle, "serialize_data");
        if (!fn) {
            GST_ERROR_OBJECT(self, "serialize_data missing in %s", self->serialize_lib);
            return FALSE;
        }
        self->serialize_func = fn;
    }
    return TRUE;
}

static gboolean gst_nvdsmetainsert_stop(GstBaseTransform *trans)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(trans);
    if (self->lib_handle) {
        dlclose(self->lib_handle);
        self->lib_handle = NULL;
    }
    self->serialize_func = nvds_meta_serialize_builtin;
    return TRUE;
}

static GstFlowReturn gst_nvdsmetainsert_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(trans);
    if (self->serialize_func)
        self->serialize_func(buf);
    return GST_FLOW_OK;
}

static void gst_nvdsmetainsert_finalize(GObject *object)
{
    GstNvDsMetaInsert *self = GST_NVDSMETAINSERT(object);
    g_free(self->serialize_lib);
    if (self->lib_handle)
        dlclose(self->lib_handle);
    G_OBJECT_CLASS(gst_nvdsmetainsert_parent_class)->finalize(object);
}

static void gst_nvdsmetainsert_class_init(GstNvDsMetaInsertClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdsmetainsert_set_property;
    gobject_class->get_property = gst_nvdsmetainsert_get_property;
    gobject_class->finalize = gst_nvdsmetainsert_finalize;

    g_object_class_install_property(
        gobject_class, PROP_SERIALIZE_LIB,
        g_param_spec_string("serialize-lib", "Serialization library name",
                            "Set serialization library Name to be used", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "nvdsmetainsert", "Filter/Video",
                                          "Serialize NvDs meta onto buffers (SEI / serialize-lib)",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &src_template);
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsmetainsert_transform_ip);
    trans_class->start = GST_DEBUG_FUNCPTR(gst_nvdsmetainsert_start);
    trans_class->stop = GST_DEBUG_FUNCPTR(gst_nvdsmetainsert_stop);
    trans_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvdsmetainsert_init(GstNvDsMetaInsert *self)
{
    self->serialize_lib = NULL;
    self->lib_handle = NULL;
    self->serialize_func = nvds_meta_serialize_builtin;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}

gboolean gst_nvdsmetainsert_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsmetainsert_debug, "nvdsmetainsert", 0, "nvdsmetainsert");
    return gst_element_register(plugin, "nvdsmetainsert", GST_RANK_NONE, GST_TYPE_NVDSMETAINSERT);
}
