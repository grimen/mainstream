/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Test-only Triton backend at the TRITONBACKEND boundary (the entry points
 * nvinferserver dlopens from TRITON_ENSEMBLE_BACKEND_SO). It answers every
 * request with one INT32 count, unless STANDIN_BACKEND says otherwise:
 *   init_fail   TRITONBACKEND_ModelInstanceInitialize returns an error
 *   exec_fail   TRITONBACKEND_ModelInstanceExecute returns an error
 *   no_output   execute succeeds but leaves the requests without an output
 * The request layout is the triton_shim one used by the recommended.cc build.
 */
#include "triton/core/tritonbackend.h"

#include <stdlib.h>
#include <string.h>

namespace {

char g_error_token;

TRITONSERVER_Error *standin_error()
{
    return reinterpret_cast<TRITONSERVER_Error *>(&g_error_token);
}

bool mode_is(const char *mode)
{
    const char *v = getenv("STANDIN_BACKEND");
    return v && strcmp(v, mode) == 0;
}

}  // namespace

extern "C" {

TRITONSERVER_Error *TRITONBACKEND_Initialize(TRITONBACKEND_Backend *)
{
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInitialize(TRITONBACKEND_Model *)
{
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceInitialize(TRITONBACKEND_ModelInstance *)
{
    return mode_is("init_fail") ? standin_error() : nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceExecute(TRITONBACKEND_ModelInstance *,
                                                       TRITONBACKEND_Request **requests,
                                                       uint32_t count)
{
    if (mode_is("exec_fail"))
        return standin_error();
    if (mode_is("no_output"))
        return nullptr;
    for (uint32_t i = 0; i < count; i++)
        requests[i]->output_i32 = {static_cast<int32_t>(i + 1)};
    return nullptr;
}

}  // extern "C"
