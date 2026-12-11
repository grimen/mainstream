/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ENGINE_H
#define NVINFERSERVER_ENGINE_H

#include "nvinferserver_cfg.h"

#include <gst/video/video.h>
#include "nvdsmeta.h"

G_BEGIN_DECLS

typedef struct NvInferServerEngine NvInferServerEngine;

/* Native MIGraphX is the default. ORT+MIGraphX only when explicitly selected.
 * NULL when no backend opened. */
NvInferServerEngine *nvinferserver_engine_open(const NvInferServerCfg *cfg);
void nvinferserver_engine_close(NvInferServerEngine *e);
gboolean nvinferserver_engine_ready(const NvInferServerEngine *e);
const char *nvinferserver_engine_backend(const NvInferServerEngine *e);
/* Times the engine entered the native MIGraphX path, including an explicit
 * ORT fallback. An ORT failure without that flag does not increment. */
guint64 nvinferserver_engine_native_attempts(void);
/* 1 when the open engine holds an ORT session whose MIGraphX EP was appended. */
int nvinferserver_engine_ort_ep_selected(const NvInferServerEngine *e);

/* FALSE when the run fails; nvinferserver_engine_error then says why. */
gboolean nvinferserver_engine_infer_frame(NvInferServerEngine *e, GstVideoFrame *vf,
                                          NvDsFrameMeta *frame, NvDsBatchMeta *batch);
/* The backend's last error, never NULL. */
const char *nvinferserver_engine_error(const NvInferServerEngine *e);

G_END_DECLS
#endif
