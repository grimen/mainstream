/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Recording NvMOT low-level library for the #381 tracker reload test.
 * Implements the includes/nvdstracker.h entry points nvtracker resolves from
 * ll-lib-file, and records every NvMOT_UpdateParams call. The test dlopens
 * the same file and reads the record through the mock_nvmot_* accessors.
 */
#include <string>

#include "nvdstracker.h"

namespace {
struct MockCtx {
    int unused;
};
int g_updates;
std::string g_last_config;
}  // namespace

extern "C" {

NvMOTStatus NvMOT_Query(uint16_t customConfigFilePathSize, char *pCustomConfigFilePath,
                        NvMOTQuery *pQuery)
{
    (void)customConfigFilePathSize;
    (void)pCustomConfigFilePath;
    if (pQuery)
        pQuery->maxTargetsPerStream = 16;
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_Init(NvMOTConfig *pConfigIn, NvMOTContextHandle *pContextHandle,
                       NvMOTConfigResponse *pConfigResponse)
{
    (void)pConfigIn;
    (void)pConfigResponse;
    if (!pContextHandle)
        return NvMOTStatus_Error;
    *pContextHandle = reinterpret_cast<NvMOTContextHandle>(new MockCtx());
    return NvMOTStatus_OK;
}

void NvMOT_DeInit(NvMOTContextHandle contextHandle)
{
    delete reinterpret_cast<MockCtx *>(contextHandle);
}

NvMOTStatus NvMOT_Process(NvMOTContextHandle contextHandle, NvMOTProcessParams *pParams,
                          NvMOTTrackedObjBatch *pTrackedObjectsBatch)
{
    (void)contextHandle;
    (void)pParams;
    if (pTrackedObjectsBatch)
        pTrackedObjectsBatch->numFilled = 0;
    return NvMOTStatus_OK;
}

NvMOTStatus NvMOT_UpdateParams(NvMOTContextHandle contextHandle, const std::string &configStr)
{
    if (!contextHandle)
        return NvMOTStatus_Error;
    g_updates++;
    g_last_config = configStr;
    return NvMOTStatus_OK;
}

int mock_nvmot_update_count(void)
{
    return g_updates;
}

const char *mock_nvmot_last_config(void)
{
    return g_last_config.c_str();
}

}  // extern "C"
