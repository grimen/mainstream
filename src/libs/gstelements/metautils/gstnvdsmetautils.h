/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSMETAUTILS_H
#define GST_NVDSMETAUTILS_H

#include <gst/gst.h>

G_BEGIN_DECLS

gboolean gst_nvdsmetainsert_register(GstPlugin *plugin);
gboolean gst_nvdsmetaextract_register(GstPlugin *plugin);
gboolean gst_nvdsmetautils_register(GstPlugin *plugin);

G_END_DECLS

#endif
