/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSSR_SR_MUX_H
#define GST_NVDSSR_SR_MUX_H

#include "gst-nvdssr.h"

G_BEGIN_DECLS

/* qtmux / matroskamux when present; otherwise an in-tree MP4/MKV writer. */
GstElement *gst_nvdssr_make_muxer(NvDsSRContainerType type, const gchar *name);

G_END_DECLS

#endif
