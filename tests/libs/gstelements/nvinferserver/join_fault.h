/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_JOIN_FAULT_H
#define NVINFERSERVER_JOIN_FAULT_H

#ifdef __cplusplus
extern "C" {
#endif

/* While armed, ensemble_join returns ENSEMBLE_JOIN_LENGTH (0 disarms). */
void join_fault_arm(int on);

#ifdef __cplusplus
}
#endif

#endif
