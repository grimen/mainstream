/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_REPLAY_H
#define GST_NV_REPLAY_H

#include <gst/gst.h>

G_BEGIN_DECLS

/* Registers every feature of the plugin: `nvreplay` (DS 9.1 MOT-label
 * replay transform) and `nvreplaysrc` (mainstream file-URI loop source). */
gboolean gst_nv_replay_register(GstPlugin *plugin);

/* `nvreplaysrc` only (gstnvreplaysrc.c). */
gboolean gst_nv_replay_src_register(GstPlugin *plugin);

G_END_DECLS

#endif
