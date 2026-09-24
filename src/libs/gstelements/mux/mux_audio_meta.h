/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Mux-private audio batch meta: NvDsBatchMeta whose frame_meta_list holds
 * NvDsAudioFrameMeta (includes/nvds_audio_meta.h). libnvds_meta does not yet
 * export the nvds_audio_meta.h API (nvds_create_audio_batch_meta & co.), so
 * nvstreammux builds the same shape from the public nvdsmeta.h calls. Swap to
 * the nvds_* audio API once libnvds_meta provides it.
 */
#ifndef __GST_NV_MUX_AUDIO_META_H__
#define __GST_NV_MUX_AUDIO_META_H__

#include <gst/gst.h>

#include "nvds_audio_meta.h"

G_BEGIN_DECLS

/* NvDsBatchMeta with max_frames_in_batch = max_batch_size and an empty
 * NvDsAudioFrameMeta list. */
NvDsBatchMeta *gst_nv_mux_audio_batch_meta_new(guint max_batch_size);

/* Zeroed NvDsAudioFrameMeta owned by batch (NVDS_AUDIO_FRAME_META). */
NvDsAudioFrameMeta *gst_nv_mux_audio_frame_meta_acquire(NvDsBatchMeta *batch);

void gst_nv_mux_audio_frame_meta_add(NvDsBatchMeta *batch, NvDsAudioFrameMeta *frame);

/* Copies fields, classifier and user meta lists of src into dst (dst lists
 * are appended to; dst keeps its base_meta). */
void gst_nv_mux_audio_frame_meta_copy(NvDsAudioFrameMeta *src, NvDsAudioFrameMeta *dst);

/* NvDsMeta copy/release pair for the audio batch meta. */
gpointer gst_nv_mux_audio_batch_meta_copy(gpointer data, gpointer user_data);
void gst_nv_mux_audio_batch_meta_release(gpointer data, gpointer user_data);

/* Attaches batch to buf as NVDS_BATCH_GST_META (fork gstnvstreammux.cpp). */
gboolean gst_nv_mux_audio_batch_meta_attach(GstBuffer *buf, NvDsBatchMeta *batch);

G_END_DECLS

#endif
