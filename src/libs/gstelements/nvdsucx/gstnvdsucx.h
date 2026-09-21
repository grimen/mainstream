/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSUCX_H
#define GST_NVDSUCX_H

#include <gst/gst.h>

G_BEGIN_DECLS

gboolean gst_nvdsucx_register(GstPlugin *plugin);
gboolean gst_nvdsucx_have_ucx(void);
const char *gst_nvdsucx_io_backend_name(GstElement *e);

G_END_DECLS

#endif
