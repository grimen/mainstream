/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvimage.h"
#include "gstnvimage_priv.h"

gboolean gst_nv_image_have_factory(const char *name)
{
    GstElementFactory *f;

    if (!name)
        return FALSE;
    f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    /* Rank NONE still counts: vajpegdec is registered at none on this box. */
    return TRUE;
}

gboolean gst_nv_image_have_prop(GstElement *e, const char *name)
{
    if (!e || !name)
        return FALSE;
    return g_object_class_find_property(G_OBJECT_GET_CLASS(e), name) != NULL;
}

const char *gst_nv_image_pick_jpeg_decoder(gboolean hw)
{
    if (hw && gst_nv_image_have_factory("vajpegdec"))
        return "vajpegdec";
    if (gst_nv_image_have_factory("jpegdec"))
        return "jpegdec";
    if (gst_nv_image_have_factory("avdec_mjpeg"))
        return "avdec_mjpeg";
    return NULL;
}

const char *gst_nv_image_pick_jpeg_encoder(gboolean hw)
{
    if (hw && gst_nv_image_have_factory("vajpegenc"))
        return "vajpegenc";
    if (gst_nv_image_have_factory("jpegenc"))
        return "jpegenc";
    if (gst_nv_image_have_factory("avenc_mjpeg"))
        return "avenc_mjpeg";
    return NULL;
}

const char *gst_nv_image_pick_png_decoder(void)
{
    if (gst_nv_image_have_factory("pngdec"))
        return "pngdec";
    return NULL;
}

const char *gst_nv_image_pick_png_encoder(void)
{
    if (gst_nv_image_have_factory("pngenc"))
        return "pngenc";
    return NULL;
}

gboolean gst_nv_image_is_jpeg_media(const char *media)
{
    return g_strcmp0(media, "image/jpeg") == 0 || g_strcmp0(media, "video/x-mjpeg") == 0;
}

gboolean gst_nv_image_is_png_media(const char *media)
{
    return g_strcmp0(media, "image/png") == 0;
}

void gst_nv_image_drop_child(GstBin *bin, GstElement **slot)
{
    GstElement *e;
    GstState current = GST_STATE_VOID_PENDING;
    GstState pending = GST_STATE_VOID_PENDING;
    GstStateChangeReturn ret;

    if (!slot)
        return;
    e = *slot;
    if (!e)
        return;
    ret = gst_element_set_state(e, GST_STATE_NULL);
    if (ret != GST_STATE_CHANGE_FAILURE)
        ret = gst_element_get_state(e, &current, &pending, GST_CLOCK_TIME_NONE);
    if (ret == GST_STATE_CHANGE_FAILURE || current != GST_STATE_NULL ||
        pending != GST_STATE_VOID_PENDING)
        GST_WARNING_OBJECT(bin, "child %s did not reach NULL before removal",
                           GST_ELEMENT_NAME(e));
    if (GST_OBJECT_PARENT(e) == GST_OBJECT(bin))
        gst_bin_remove(bin, e);
    else {
        gst_object_ref_sink(e);
        gst_object_unref(e);
    }
    *slot = NULL;
}

gboolean gst_nv_image_ghost_link(GstBin *bin, GstPad *gsink, GstPad *gsrc, GstElement **elems,
                                 guint n)
{
    GstPad *s, *r;
    gboolean ok;
    guint i;

    if (!bin || !gsink || !gsrc || !elems || n == 0)
        return FALSE;
    for (i = 0; i < n; i++) {
        if (!elems[i])
            return FALSE;
        if (!gst_bin_add(bin, elems[i]))
            return FALSE;
    }
    for (i = 0; i + 1 < n; i++) {
        if (!gst_element_link(elems[i], elems[i + 1]))
            return FALSE;
    }
    s = gst_element_get_static_pad(elems[0], "sink");
    r = gst_element_get_static_pad(elems[n - 1], "src");
    ok = s && r && gst_ghost_pad_set_target(GST_GHOST_PAD(gsink), s) &&
         gst_ghost_pad_set_target(GST_GHOST_PAD(gsrc), r);
    if (s)
        gst_object_unref(s);
    if (r)
        gst_object_unref(r);
    if (!ok)
        return FALSE;
    for (i = 0; i < n; i++)
        gst_element_sync_state_with_parent(elems[i]);
    return TRUE;
}

void gst_nv_image_apply_uint(GstElement *e, const char *name, guint value)
{
    if (gst_nv_image_have_prop(e, name))
        g_object_set(e, name, value, NULL);
}

void gst_nv_image_apply_int(GstElement *e, const char *name, gint value)
{
    if (gst_nv_image_have_prop(e, name))
        g_object_set(e, name, value, NULL);
}

GType gst_nv_image_idct_method_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {
        {0, "islow", "islow"}, {1, "ifast", "ifast"}, {2, "float", "float"}, {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvIDCTMethod", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

GType gst_nv_image_out_mem_type_get_type(void)
{
    static gsize id = 0;
    static const GEnumValue values[] = {{0, "memtype_default", "memtype_default"},
                                        {1, "memtype_pinned", "memtype_pinned"},
                                        {2, "memtype_device", "memtype_device"},
                                        {4, "memtype_surface_array", "memtype_surface_array"},
                                        {0, NULL, NULL}};
    if (g_once_init_enter(&id)) {
        GType t = g_enum_register_static("GstNvDecMemType", values);
        g_once_init_leave(&id, t);
    }
    return (GType)id;
}

gboolean gst_nv_image_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvjpegdec", GST_RANK_PRIMARY + 15,
                                gst_nv_jpeg_dec_get_type()) &&
           gst_element_register(plugin, "nvjpegenc", GST_RANK_PRIMARY + 10,
                                gst_nv_jpeg_enc_get_type()) &&
           gst_element_register(plugin, "nvimagedec", GST_RANK_PRIMARY + 14,
                                gst_nv_image_dec_get_type()) &&
           gst_element_register(plugin, "nvimageenc", GST_RANK_PRIMARY + 9,
                                gst_nv_image_enc_get_type());
}
