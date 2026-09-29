// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Test-only fillers for the C++ analytics structs. Python reads them through
// mainstream_analytics_*_json; it does not lay the structs out itself.
#include "nvds_analytics_meta.h"

extern "C" void *shim_test_analytics_obj(void)
{
    static NvDsAnalyticsObjInfo meta;
    meta.roiStatus = {"gate"};
    meta.ocStatus = {"crowd"};
    meta.lcStatus = {"door"};
    meta.dirStatus = "east";
    meta.objStatus = "moving";
    meta.unique_id = 9;
    return &meta;
}

extern "C" void *shim_test_analytics_frame(void)
{
    static NvDsAnalyticsFrameMeta meta;
    meta.ocStatus = {{"gate", true}};
    meta.objInROIcnt = {{"gate", 5}};
    meta.objLCCurrCnt = {{"door", 2}};
    meta.objLCCumCnt = {{"door", 11}};
    meta.objCnt = {{3, 8}};
    meta.unique_id = 9;
    return &meta;
}
