// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Library-internal links between the runtime helpers and Pipeline.
#ifndef SERVICE_MAKER_RUNTIME_INTERNAL_HPP
#define SERVICE_MAKER_RUNTIME_INTERNAL_HPP

#include <gst/gst.h>

namespace deepstream {
class Pipeline;

// The Pipeline whose GstPipeline contains `element`, or nullptr.
Pipeline *pipeline_of(GstElement *element);

// The GstObject type registered under type_name, a concrete subclass of the
// Service Maker custom object type; registered on first use.
GType custom_object_subtype(const char *type_name);

// type_id when it names a concrete GstObject type, otherwise the plain custom
// object type: custom objects and factories take free-form type numbers.
GType custom_object_type(unsigned long type_id);
}  // namespace deepstream

#endif
