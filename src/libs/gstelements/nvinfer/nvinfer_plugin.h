/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_PLUGIN_H
#define NVINFER_PLUGIN_H

#include <glib.h>
#include <stddef.h>
#include <stdint.h>

G_BEGIN_DECLS

typedef struct NvInferPlugin NvInferPlugin;

/* dlopen custom-lib-path and look up PluginFactory / HipPluginEnqueue /
 * NvDsInferInitializeInputLayers. Missing plugin symbols are OK.
 * Missing lib: GST_ERROR, return FALSE. */
gboolean nvinfer_plugin_open(const char *lib_path, NvInferPlugin **out);
void nvinfer_plugin_close(NvInferPlugin *p);

/* 1 if Get or NvDsInferHipPluginEnqueue resolved. */
int nvinfer_plugin_loaded(const NvInferPlugin *p);

/* Call NvDsInferInitializeInputLayers once. Missing symbol: no-op, TRUE.
 * A parser-only library receives an image_shape layer. */
gboolean nvinfer_plugin_init_inputs(NvInferPlugin *p, unsigned max_batch, unsigned net_w,
                                    unsigned net_h, unsigned net_c);

/* Copy the two floats written into image_shape. FALSE when that layer was
 * not filled. */
gboolean nvinfer_plugin_copy_image_shape(const NvInferPlugin *p, float out[2]);

/* Run HIP/CPU enqueue on plugin-owned scratch, then the 1-op MIGraphX program
 * if the custom-lib registered nvinfer_iplugin. prefer_device=1 uses HIP
 * scratch when a device exists. */
gboolean nvinfer_plugin_enqueue(NvInferPlugin *p, int prefer_device);

/* Invoke the custom layer on a copy of the actual FP32 inference tensor.
 * output is owned by p until its next invocation or close. Input ownership
 * and residency are preserved. */
gboolean nvinfer_plugin_process_tensor(NvInferPlugin *p, const float *input, int device,
                                       const int64_t *shape, int32_t ndim, const float **output);

/* Internal guard used before copying a MIGraphX result into a provider tensor. */
gboolean nvinfer_plugin_dense_fp32_layout(int type, const size_t *lengths, const size_t *strides,
                                          size_t ndim, const int64_t *expected,
                                          size_t expected_ndim);

G_END_DECLS

#endif
