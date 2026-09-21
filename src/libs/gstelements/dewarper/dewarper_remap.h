/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DEWARPER_REMAP_H
#define DEWARPER_REMAP_H

#include <gst/gst.h>
#include "dewarper_proj.h"

G_BEGIN_DECLS

gboolean gst_nv_dewarper_remap_plane(const guint8 *src, guint8 *dst, const DewarpJob *job);
gboolean gst_nv_dewarper_scale_plane(const guint8 *src, int sw, int sh, int spitch, guint8 *dst,
                                     int dw, int dh, int dpitch, int address_mode);

G_END_DECLS

#endif
