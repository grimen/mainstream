/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_GST_INFER_H
#define NVINFER_GST_INFER_H
/* includes/gstnvdsinfer.h has no include guard. This wrapper is the one
 * include path for NvDsInferTensorMeta inside nvinfer. nvdsinfer.h is a C
 * header with C++ default member initializers; C++ TUs that compile with
 * -Werror must not treat that as a local defect. */
#ifdef __cplusplus
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wnon-c-typedef-for-linkage"
#endif
#endif
#include "gstnvdsinfer.h"
#ifdef __cplusplus
#pragma GCC diagnostic pop
#endif
#endif
