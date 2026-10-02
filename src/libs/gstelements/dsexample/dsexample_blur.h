/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DSEXAMPLE_BLUR_H
#define DSEXAMPLE_BLUR_H

#include <glib.h>
#include <gst/gst.h>

G_BEGIN_DECLS

/* TRUE when this build links OpenCV and can blur RGBA object rectangles. */
gboolean dsexample_opencv_enabled(void);

/* In-place blur of detector rectangles on one buffer. FALSE if blur was
 * required and the RGBA pixels could not be updated. No object meta is a
 * no-op success. full-frame mode is the caller's decision. */
gboolean dsexample_blur_buffer(GstBuffer *buf, GstCaps *caps);

/* Tightly packed RGBA (stride = width * 4) of one batch slot. Caller g_free. */
gboolean dsexample_copy_rgba(GstBuffer *buf, GstCaps *caps, int batch_index, guint8 **data,
                             int *width, int *height);

void dsexample_evidence_attach(GstElement *element);
void dsexample_evidence_detach(GstElement *element);

G_END_DECLS

#endif
