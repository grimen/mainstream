/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Test-only Triton backend at the TRITONBACKEND boundary (the entry points
 * nvinferserver dlopens from TRITON_ENSEMBLE_BACKEND_SO). It answers every
 * request with one INT32 count, unless STANDIN_BACKEND says otherwise:
 *   backend_init_fail  TRITONBACKEND_Initialize returns an error
 *   model_init_fail    TRITONBACKEND_ModelInitialize returns an error
 *   init_fail   TRITONBACKEND_ModelInstanceInitialize returns an error
 *   exec_fail   TRITONBACKEND_ModelInstanceExecute returns an error
 *   no_output   execute succeeds but leaves the requests without an output
 * The request layout is the triton_shim one used by the recommended.cc build.
 *
 * Errors are owned by the caller, which must release each one with
 * TRITONSERVER_ErrorDelete (tritonserver.h). This library is also the
 * server side here, so it provides ErrorNew/ErrorDelete and counts the errors
 * not yet deleted (standin_live_errors).
 *
 * Each initialize that succeeds stores a state on its object, as backends do
 * (TRITONBACKEND_BackendSetState, ModelSetState, ModelInstanceSetState); the
 * matching finalize frees it. standin_live_states counts the states not freed
 * yet; standin_fini_log lists the finalize calls in order (B backend, M model,
 * I instance) since standin_reset. With STANDIN_FINI_FAIL=1 each finalize
 * also returns an error.
 */
#include "triton/core/tritonbackend.h"

#include <stdlib.h>
#include <string.h>

#include <string>

struct TRITONSERVER_Error {
    TRITONSERVER_Error_Code code;
};

namespace {

int g_live_errors;
int g_live_states;
std::string g_fini_log;

TRITONSERVER_Error *standin_error()
{
    return TRITONSERVER_ErrorNew(TRITONSERVER_ERROR_INTERNAL, "standin");
}

bool mode_is(const char *mode)
{
    const char *v = getenv("STANDIN_BACKEND");
    return v && strcmp(v, mode) == 0;
}

TRITONSERVER_Error *init_state(void **state, const char *fail_mode)
{
    if (mode_is(fail_mode))
        return standin_error();
    *state = malloc(1);
    g_live_states++;
    return nullptr;
}

TRITONSERVER_Error *fini_state(void **state, char tag)
{
    g_fini_log += tag;
    if (*state) {
        free(*state);
        *state = nullptr;
        g_live_states--;
    }
    const char *fail = getenv("STANDIN_FINI_FAIL");
    return fail && fail[0] == '1' ? standin_error() : nullptr;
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

int standin_live_states(void)
{
    return g_live_states;
}

const char *standin_fini_log(void)
{
    return g_fini_log.c_str();
}

void standin_reset(void)
{
    g_live_states = 0;
    g_fini_log.clear();
}

TRITONSERVER_Error *TRITONBACKEND_Initialize(TRITONBACKEND_Backend *backend)
{
    return init_state(&backend->state, "backend_init_fail");
}

TRITONSERVER_Error *TRITONBACKEND_Finalize(TRITONBACKEND_Backend *backend)
{
    return fini_state(&backend->state, 'B');
}

TRITONSERVER_Error *TRITONBACKEND_ModelInitialize(TRITONBACKEND_Model *model)
{
    return init_state(&model->state, "model_init_fail");
}

TRITONSERVER_Error *TRITONBACKEND_ModelFinalize(TRITONBACKEND_Model *model)
{
    return fini_state(&model->state, 'M');
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceInitialize(TRITONBACKEND_ModelInstance *instance)
{
    return init_state(&instance->state, "init_fail");
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceFinalize(TRITONBACKEND_ModelInstance *instance)
{
    return fini_state(&instance->state, 'I');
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
