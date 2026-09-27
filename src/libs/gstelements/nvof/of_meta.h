/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OF_META_H
#define OF_META_H

#include <gst/gst.h>
#include "nvds_opticalflow_meta.h"
#include "nvdsmeta.h"

G_BEGIN_DECLS

NvDsOpticalFlowMeta *of_meta_new(unsigned int rows, unsigned int cols, unsigned long frame_num);
NvDsOpticalFlowMeta *of_meta_dup(const NvDsOpticalFlowMeta *src);
void of_meta_free(NvDsOpticalFlowMeta *m);

gpointer of_gst_copy(gpointer data, gpointer user_data);
void of_gst_free(gpointer data, gpointer user_data);
gpointer of_user_copy(gpointer data, gpointer user_data);
void of_user_release(gpointer data, gpointer user_data);

NvDsOpticalFlowMeta *of_meta_from_buffer(GstBuffer *buf);
void of_meta_attach(GstBuffer *buf, NvDsOpticalFlowMeta *of);
void of_meta_attach_frame(NvDsBatchMeta *batch, NvDsFrameMeta *frame, NvDsOpticalFlowMeta *of);

G_END_DECLS

#endif
