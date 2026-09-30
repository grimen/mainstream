/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDS3DMIXER_H
#define GST_NVDS3DMIXER_H

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVDS3DMIXER (gst_nvds3dmixer_get_type())
G_DECLARE_FINAL_TYPE(GstNvDs3dMixer, gst_nvds3dmixer, GST, NVDS3DMIXER, GstElement)

G_END_DECLS

#endif
