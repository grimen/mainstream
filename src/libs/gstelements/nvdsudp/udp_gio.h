/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_DSUDP_GIO_H
#define GST_NV_DSUDP_GIO_H

#include <gst/gst.h>

G_BEGIN_DECLS

GstElement *gst_nv_dsudp_gio_src_new(void);
GstElement *gst_nv_dsudp_gio_sink_new(void);

G_END_DECLS

#endif
