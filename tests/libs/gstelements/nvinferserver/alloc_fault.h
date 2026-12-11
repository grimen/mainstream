/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ALLOC_FAULT_H
#define NVINFERSERVER_ALLOC_FAULT_H

#ifdef __cplusplus
extern "C" {
#endif

/* Make the nth operator new from now on throw std::bad_alloc (0 disarms). */
void alloc_fault_arm(unsigned nth);
/* Disarm; returns 1 if the armed allocation failed. */
int alloc_fault_disarm(void);

#ifdef __cplusplus
}
#endif

#endif
