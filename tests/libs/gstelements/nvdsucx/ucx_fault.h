/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * UCX library boundary for the nvdsucx tests of a UCX build (ucx_fault.c,
 * linked with -Wl,--wrap for each entry point below). Each flag makes its
 * call fail the way UCX reports a failure; with every flag clear the real
 * library runs.
 */
#ifndef NVDSUCX_TEST_UCX_FAULT_H
#define NVDSUCX_TEST_UCX_FAULT_H

typedef struct {
    int config_read; /* ucp_config_read returns UCS_ERR_NO_MEMORY */
    int init;        /* ucp_init returns UCS_ERR_UNSUPPORTED: UCX cannot start */
    int worker;      /* ucp_worker_create returns UCS_ERR_NO_RESOURCE */
    int stuck;       /* ucp_request_check_status reports UCS_INPROGRESS */
} UcxFault;

extern UcxFault ucx_fault;

#endif
