/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ENGINE_H
#define NVINFERSERVER_ENGINE_H

#include "nvinferserver_cfg.h"

#include <gst/video/video.h>
#include "nvdsmeta.h"

G_BEGIN_DECLS

typedef struct NvInferServerEngine NvInferServerEngine;

/* ORT if compiled in, else MIGraphX InferenceProvider (dlopen). NULL = dummy. */
NvInferServerEngine *nvinferserver_engine_open(const NvInferServerCfg *cfg);
void nvinferserver_engine_close(NvInferServerEngine *e);
gboolean nvinferserver_engine_ready(const NvInferServerEngine *e);
const char *nvinferserver_engine_backend(const NvInferServerEngine *e);

gboolean nvinferserver_engine_infer_frame(NvInferServerEngine *e, GstVideoFrame *vf,
                                          NvDsFrameMeta *frame, NvDsBatchMeta *batch);

G_END_DECLS
#endif
