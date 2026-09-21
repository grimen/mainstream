/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOTESTSRC_H
#define GST_NVVIDEOTESTSRC_H

#include <gst/gst.h>
#include <gst/base/gstpushsrc.h>

G_BEGIN_DECLS

#define GST_TYPE_NV_VIDEO_TEST_SRC (gst_nv_video_test_src_get_type())
G_DECLARE_FINAL_TYPE(GstNvVideoTestSrc, gst_nv_video_test_src, GST, NV_VIDEO_TEST_SRC, GstPushSrc)

gboolean gst_nv_video_test_src_register(GstPlugin *plugin);

G_END_DECLS

#endif
