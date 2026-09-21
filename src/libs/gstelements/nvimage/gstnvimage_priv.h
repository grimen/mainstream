/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_IMAGE_PRIV_H
#define GST_NV_IMAGE_PRIV_H

#include <gst/gst.h>

G_BEGIN_DECLS

gboolean gst_nv_image_have_factory(const char *name);
gboolean gst_nv_image_have_prop(GstElement *e, const char *name);
const char *gst_nv_image_pick_jpeg_decoder(gboolean hw);
const char *gst_nv_image_pick_jpeg_encoder(gboolean hw);
const char *gst_nv_image_pick_png_decoder(void);
const char *gst_nv_image_pick_png_encoder(void);
gboolean gst_nv_image_is_jpeg_media(const char *media);
gboolean gst_nv_image_is_png_media(const char *media);
gboolean gst_nv_image_ghost_link(GstBin *bin, GstPad *gsink, GstPad *gsrc, GstElement **elems,
                                 guint n);
void gst_nv_image_drop_child(GstBin *bin, GstElement **slot);
void gst_nv_image_apply_uint(GstElement *e, const char *name, guint value);
void gst_nv_image_apply_int(GstElement *e, const char *name, gint value);
GType gst_nv_image_idct_method_get_type(void);
GType gst_nv_image_out_mem_type_get_type(void);

GType gst_nv_jpeg_dec_get_type(void);
GType gst_nv_jpeg_enc_get_type(void);
GType gst_nv_image_dec_get_type(void);
GType gst_nv_image_enc_get_type(void);

G_END_DECLS

#endif
