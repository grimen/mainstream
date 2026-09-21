/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSPREPROCESS_H
#define GST_NVDSPREPROCESS_H

#include <gst/gst.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

gboolean gst_nvdspreprocess_register(GstPlugin *plugin);

/* 1 if HIP was compiled in and hipGetDeviceCount > 0. */
int nvdspreprocess_hip_available(void);
uint64_t nvdspreprocess_hip_hits(void);
void nvdspreprocess_hip_reset_hits(void);

#ifdef __cplusplus
}
#endif
#endif
