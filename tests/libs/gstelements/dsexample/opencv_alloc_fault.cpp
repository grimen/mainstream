/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Installs a failing cv::MatAllocator so tests can verify that dsexample_blur
 * catches cv::Exception cleanly when OpenCV allocation fails.
 */
#if defined(DSEXAMPLE_HAVE_OPENCV)
#include <opencv2/core/mat.hpp>

namespace {
class FailingMatAllocator final : public cv::MatAllocator {
  public:
    cv::UMatData *allocate(int, const int *, int, void *, size_t *, cv::AccessFlag,
                           cv::UMatUsageFlags) const override
    {
        CV_Error(cv::Error::StsNoMem, "injected allocation failure");
    }
    bool allocate(cv::UMatData *, cv::AccessFlag, cv::UMatUsageFlags) const override
    {
        CV_Error(cv::Error::StsNoMem, "injected allocation failure");
    }
    void deallocate(cv::UMatData *) const override
    {
    }
};
FailingMatAllocator g_failing_alloc;
cv::MatAllocator *g_saved_alloc = nullptr;
}  // namespace
#endif

extern "C" void dsexample_test_set_cv_alloc_fail(int enable)
{
#if defined(DSEXAMPLE_HAVE_OPENCV)
    if (enable) {
        g_saved_alloc = cv::Mat::getDefaultAllocator();
        cv::Mat::setDefaultAllocator(&g_failing_alloc);
    }
    else {
        cv::Mat::setDefaultAllocator(g_saved_alloc ? g_saved_alloc : cv::Mat::getStdAllocator());
        g_saved_alloc = nullptr;
    }
#else
    (void)enable;
#endif
}
