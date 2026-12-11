// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// A ds3d::datarender custom library for the ensemble_render module test. It
// derives from impl::BaseImplDataRender as the DS3D custom manual asks
// (includes/ds3d/common/impl/impl_datarender.h), records what each datamap
// carries under DS3D::LidarXYZI and reports every datamap as consumed.
#include <atomic>
#include <cstring>
#include <string>
#include "ds3d/common/hpp/datarender.hpp"
#include "ds3d/common/hpp/frame.hpp"
#include "ds3d/common/impl/impl_datarender.h"

using namespace ds3d;

namespace {
std::atomic<int> g_frames{0};
std::atomic<int> g_points{0};
std::atomic<int> g_started{0};
float g_first_x = 0;

class CountingRender final : public impl::BaseImplDataRender {
  protected:
    ErrCode startImpl(const std::string &content, const std::string &) override
    {
        setInputCaps("ds3d/datamap");
        ++g_started;
        return content.empty() ? ErrCode::kConfig : ErrCode::kGood;
    }
    ErrCode stopImpl() override
    {
        return ErrCode::kGood;
    }
    ErrCode flushImpl() override
    {
        return ErrCode::kGood;
    }
    ErrCode prerollImpl(GuardDataMap) override
    {
        return ErrCode::kGood;
    }
    ErrCode renderImpl(GuardDataMap datamap, OnGuardDataCBImpl done) override
    {
        FrameGuard frame;
        if (isGood(datamap.getGuardData(kLidarXYZI, frame)) && frame) {
            g_points = frame->shape().d[0];
            std::memcpy(&g_first_x, frame->base(), sizeof g_first_x);
        }
        ++g_frames;
        done(ErrCode::kGood, datamap);
        return ErrCode::kGood;
    }
};
}  // namespace

DS3D_EXTERN_C_BEGIN
DS3D_EXPORT_API abiRefDataRender *createSmTestRender()
{
    return NewAbiRef<abiDataRender>(new CountingRender);
}
DS3D_EXPORT_API int sm_test_render_frames()
{
    return g_frames;
}
DS3D_EXPORT_API int sm_test_render_points()
{
    return g_points;
}
DS3D_EXPORT_API int sm_test_render_started()
{
    return g_started;
}
DS3D_EXPORT_API float sm_test_render_first_x()
{
    return g_first_x;
}
DS3D_EXTERN_C_END
