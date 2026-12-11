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
 *
 * Errors are owned by the caller, which must release each one with
 * TRITONSERVER_ErrorDelete (tritonserver.h). This library is also the
 * server side here, so it provides ErrorNew/ErrorDelete and counts the errors
 * not yet deleted (standin_live_errors).
 */
#include "triton/core/tritonbackend.h"

#include <stdlib.h>
#include <string.h>

struct TRITONSERVER_Error {
    TRITONSERVER_Error_Code code;
};

namespace {

int g_live_errors;

TRITONSERVER_Error *standin_error()
{
    return TRITONSERVER_ErrorNew(TRITONSERVER_ERROR_INTERNAL, "standin");
}

bool mode_is(const char *mode)
{
    const char *v = getenv("STANDIN_BACKEND");
    return v && strcmp(v, mode) == 0;
}

}  // namespace

extern "C" {

TRITONSERVER_Error *TRITONSERVER_ErrorNew(TRITONSERVER_Error_Code code, const char *)
{
    auto *error = static_cast<TRITONSERVER_Error *>(malloc(sizeof(TRITONSERVER_Error)));
    if (error) {
        error->code = code;
        g_live_errors++;
    }
    return error;
}

void TRITONSERVER_ErrorDelete(TRITONSERVER_Error *error)
{
    if (error) {
        g_live_errors--;
        free(error);
    }
}

int standin_live_errors(void)
{
    return g_live_errors;
}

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
