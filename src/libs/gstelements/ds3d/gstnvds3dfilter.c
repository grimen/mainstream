/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds3dfilter / nvds3dbridge — YAML-configured XYZ point-cloud
 * transform. Frozen includes/ds3d is read-only; this does not compile
 * NVIDIA CUDA lidar fusion or cuda_utils.h. v1 is identity/passthrough
 * plus scale. Bridge is a thin alias. The mixer is a separate element.
 * mainstream change (#458): an onnx_file runs PointPillars on a DS3D datamap
 * instead of treating the buffer as raw XYZ.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "ds3d_cfg.h"
#include "ds3d_hip.h"
#include "ds3d_pc.h"
#include "gstnvds3dfilter.h"
#include "gstnvds3dmixer.h"

#include <string.h>

struct _GstNvDs3dFilter {
    GstBaseTransform parent;
    gchar *config_file;
    gchar *config_content;
    GstNvDs3dCfg cfg;
};

enum { PROP_0, PROP_CONFIG_FILE, PROP_CONFIG_CONTENT };

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("ds3d/datamap"));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("ds3d/datamap"));

G_DEFINE_TYPE(GstNvDs3dFilter, gst_nvds3dfilter, GST_TYPE_BASE_TRANSFORM);

#define GST_CAT_DEFAULT gst_nvds3dfilter_debug
GST_DEBUG_CATEGORY_STATIC(gst_nvds3dfilter_debug);

static void apply_yaml(GstNvDs3dFilter *self)
{
    GstNvDs3dCfg cfg;
    gst_nvds3d_cfg_init(&cfg);
    if (self->config_file && self->config_file[0]) {
        if (!gst_nvds3d_cfg_parse_file(self->config_file, &cfg))
            GST_WARNING_OBJECT(self, "config-file %s parse failed", self->config_file);
    }
    if (self->config_content && self->config_content[0]) {
        GstNvDs3dCfg from_content;
        gst_nvds3d_cfg_init(&from_content);
        if (gst_nvds3d_cfg_parse(self->config_content, &from_content))
            cfg = from_content;
        else
            GST_WARNING_OBJECT(self, "config-content parse failed");
    }
    self->cfg = cfg;
}

static void gst_nvds3dfilter_set_property(GObject *obj, guint prop_id, const GValue *value,
                                          GParamSpec *pspec)
{
    GstNvDs3dFilter *self = GST_NVDS3DFILTER(obj);
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            g_free(self->config_file);
            self->config_file = g_value_dup_string(value);
            apply_yaml(self);
            break;
        case PROP_CONFIG_CONTENT:
            g_free(self->config_content);
            self->config_content = g_value_dup_string(value);
            apply_yaml(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds3dfilter_get_property(GObject *obj, guint prop_id, GValue *value,
                                          GParamSpec *pspec)
{
    GstNvDs3dFilter *self = GST_NVDS3DFILTER(obj);
    switch (prop_id) {
        case PROP_CONFIG_FILE:
            g_value_set_string(value, self->config_file);
            break;
        case PROP_CONFIG_CONTENT:
            g_value_set_string(value, self->config_content);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, prop_id, pspec);
    }
}

static void gst_nvds3dfilter_finalize(GObject *obj)
{
    GstNvDs3dFilter *self = GST_NVDS3DFILTER(obj);
    g_free(self->config_file);
    g_free(self->config_content);
    self->config_file = NULL;
    self->config_content = NULL;
    G_OBJECT_CLASS(gst_nvds3dfilter_parent_class)->finalize(obj);
}

static gboolean gst_nvds3dfilter_set_caps(GstBaseTransform *base, GstCaps *incaps, GstCaps *outcaps)
{
    (void)incaps;
    (void)outcaps;
    gst_base_transform_set_in_place(base, TRUE);
    gst_base_transform_set_passthrough(base, FALSE);
    return TRUE;
}

static gboolean gst_nvds3dfilter_get_unit_size(GstBaseTransform *base, GstCaps *caps, gsize *size)
{
    (void)base;
    (void)caps;
    if (!size)
        return FALSE;
    *size = GST_NVDS3D_XYZ_STRIDE;
    return TRUE;
}

static GstFlowReturn gst_nvds3dfilter_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvDs3dFilter *self = GST_NVDS3DFILTER(base);
    GstMapInfo map;
    size_t n;
    float *xyz;
    gboolean hip_ok = FALSE;

    /* mainstream change (#458) */
    if (self->cfg.onnx_file[0]) {
        if (!gst_nvds3d_lidar_infer(buf, &self->cfg))
            return GST_FLOW_ERROR;
        return GST_FLOW_OK;
    }
    if (!gst_buffer_map(buf, &map, GST_MAP_READWRITE))
        return GST_FLOW_ERROR;
    n = gst_nvds3d_pc_npoints(map.size);
    xyz = (float *)map.data;
    if (n && self->cfg.xform == GST_NVDS3D_XFORM_SCALE) {
        if (self->cfg.mem == GST_NVDS3D_MEM_HIP && gst_nvds3d_hip_available())
            hip_ok = gst_nvds3d_hip_scale(xyz, n, self->cfg.scale, self->cfg.gpu_id);
        if (!hip_ok)
            gst_nvds3d_pc_scale(xyz, n, self->cfg.scale);
    }
    gst_buffer_unmap(buf, &map);
    return GST_FLOW_OK;
}

static void gst_nvds3dfilter_class_init(GstNvDs3dFilterClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvds3dfilter_debug, "nvds3dfilter", 0, "nvds3dfilter");

    gobject_class->set_property = gst_nvds3dfilter_set_property;
    gobject_class->get_property = gst_nvds3dfilter_get_property;
    gobject_class->finalize = gst_nvds3dfilter_finalize;

    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string("config-file", "config-file", "YAML config file path", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_CONTENT,
        g_param_spec_string("config-content", "config-content", "YAML config content", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "NvDs3DFilter", "Filter/Converter",
                                          "YAML DS3D point-cloud filter (identity/scale)",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);

    trans->set_caps = GST_DEBUG_FUNCPTR(gst_nvds3dfilter_set_caps);
    trans->transform_ip = GST_DEBUG_FUNCPTR(gst_nvds3dfilter_transform_ip);
    trans->get_unit_size = GST_DEBUG_FUNCPTR(gst_nvds3dfilter_get_unit_size);
    trans->passthrough_on_same_caps = FALSE;
}

static void gst_nvds3dfilter_init(GstNvDs3dFilter *self)
{
    self->config_file = NULL;
    self->config_content = NULL;
    gst_nvds3d_cfg_init(&self->cfg);
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvds3d_register(GstPlugin *plugin)
{
    /* Bridge stays a single-sink alias. Mixer is its own N-pad element. */
    return gst_element_register(plugin, "nvds3dfilter", GST_RANK_PRIMARY, GST_TYPE_NVDS3DFILTER) &&
           gst_element_register(plugin, "nvds3dbridge", GST_RANK_PRIMARY, GST_TYPE_NVDS3DFILTER) &&
           gst_element_register(plugin, "nvds3dmixer", GST_RANK_PRIMARY, GST_TYPE_NVDS3DMIXER);
}
