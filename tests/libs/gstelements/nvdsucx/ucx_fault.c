/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "ucx_fault.h"

#include <ucp/api/ucp.h>

UcxFault ucx_fault;

ucs_status_t __real_ucp_config_read(const char *env_prefix, const char *filename,
                                    ucp_config_t **config_p);
ucs_status_t __wrap_ucp_config_read(const char *env_prefix, const char *filename,
                                    ucp_config_t **config_p);
ucs_status_t __wrap_ucp_config_read(const char *env_prefix, const char *filename,
                                    ucp_config_t **config_p)
{
    if (ucx_fault.config_read)
        return UCS_ERR_NO_MEMORY;
    return __real_ucp_config_read(env_prefix, filename, config_p);
}

/* ucp_init is an inline wrapper of ucp_init_version in ucp.h. */
ucs_status_t __real_ucp_init_version(unsigned api_major_version, unsigned api_minor_version,
                                     const ucp_params_t *params, const ucp_config_t *config,
                                     ucp_context_h *context_p);
ucs_status_t __wrap_ucp_init_version(unsigned api_major_version, unsigned api_minor_version,
                                     const ucp_params_t *params, const ucp_config_t *config,
                                     ucp_context_h *context_p);
ucs_status_t __wrap_ucp_init_version(unsigned api_major_version, unsigned api_minor_version,
                                     const ucp_params_t *params, const ucp_config_t *config,
                                     ucp_context_h *context_p)
{
    if (ucx_fault.init)
        return UCS_ERR_UNSUPPORTED;
    return __real_ucp_init_version(api_major_version, api_minor_version, params, config, context_p);
}

ucs_status_t __real_ucp_worker_create(ucp_context_h context, const ucp_worker_params_t *params,
                                      ucp_worker_h *worker_p);
ucs_status_t __wrap_ucp_worker_create(ucp_context_h context, const ucp_worker_params_t *params,
                                      ucp_worker_h *worker_p);
ucs_status_t __wrap_ucp_worker_create(ucp_context_h context, const ucp_worker_params_t *params,
                                      ucp_worker_h *worker_p)
{
    if (ucx_fault.worker)
        return UCS_ERR_NO_RESOURCE;
    return __real_ucp_worker_create(context, params, worker_p);
}

ucs_status_t __real_ucp_request_check_status(void *request);
ucs_status_t __wrap_ucp_request_check_status(void *request);
ucs_status_t __wrap_ucp_request_check_status(void *request)
{
    ucs_status_t s = __real_ucp_request_check_status(request);
    return ucx_fault.stuck ? UCS_INPROGRESS : s;
}
