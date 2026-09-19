/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * CPU-only stand-in for NVTX. gstnvinfer.h stores an nvtxDomainHandle_t;
 * the parsers never call NVTX.
 */
#ifndef NVTX3_NVTOOLSEXT_H
#define NVTX3_NVTOOLSEXT_H

#ifdef __cplusplus
extern "C" {
#endif

typedef void *nvtxDomainHandle_t;

#ifdef __cplusplus
}
#endif

#endif /* NVTX3_NVTOOLSEXT_H */
