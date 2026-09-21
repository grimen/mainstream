/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef META_SERIALIZE_H
#define META_SERIALIZE_H

#include <gst/gst.h>

void nvds_meta_serialize_builtin(GstBuffer *buf);
void nvds_meta_deserialize_builtin(GstBuffer *buf);

#endif
