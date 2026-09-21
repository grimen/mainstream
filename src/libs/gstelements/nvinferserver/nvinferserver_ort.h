/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ORT_H
#define NVINFERSERVER_ORT_H

#include <glib.h>
#include <stddef.h>
#include <stdint.h>

G_BEGIN_DECLS

typedef struct NvInferServerOrt NvInferServerOrt;

gboolean nvinferserver_ort_available(void);
NvInferServerOrt *nvinferserver_ort_open(const char *onnx);
void nvinferserver_ort_close(NvInferServerOrt *s);
/* Host FP32 run. outs[i] is g_malloc'd; caller g_free's. */
gboolean nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                               int32_t shape_len, const char *in_name, float **out, int64_t *oshape,
                               int32_t *oshape_len, size_t *nelem);

G_END_DECLS
#endif
