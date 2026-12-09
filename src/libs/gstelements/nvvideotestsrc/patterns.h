/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOTESTSRC_PATTERNS_H
#define GST_NVVIDEOTESTSRC_PATTERNS_H

#include <gst/gst.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

/* DS 9.1: 0=smpte, 1=mandelbrot, 2=gradient. This build also has snow/black. */
enum {
    GST_NV_VIDEO_TEST_SRC_SMPTE = 0,
    GST_NV_VIDEO_TEST_SRC_MANDELBROT = 1,
    GST_NV_VIDEO_TEST_SRC_GRADIENT = 2,
    GST_NV_VIDEO_TEST_SRC_SNOW = 3,
    GST_NV_VIDEO_TEST_SRC_BLACK = 4
};

void gst_nv_videotestsrc_host_fill(GstVideoFrame *f, gint pattern, guint frame, gint hspeed);

G_END_DECLS

#endif
