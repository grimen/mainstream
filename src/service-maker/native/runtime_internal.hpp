// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Library-internal links between the runtime helpers and Pipeline.
#ifndef SERVICE_MAKER_RUNTIME_INTERNAL_HPP
#define SERVICE_MAKER_RUNTIME_INTERNAL_HPP

#include <memory>
#include <string>
#include <gst/gst.h>
#include "nvbufsurface.h"

namespace deepstream {
class Pipeline;
class CustomObject;

// The Pipeline whose GstPipeline contains `element`, or nullptr.
Pipeline *pipeline_of(GstElement *element);

// The GstObject type registered under type_name, a concrete subclass of the
// Service Maker custom object type; registered on first use.
GType custom_object_subtype(const char *type_name);

// type_id when it names a concrete GstObject type, otherwise the plain custom
// object type: custom objects and factories take free-form type numbers.
GType custom_object_type(unsigned long type_id);

// The parameter spec (plugin.h DS_CUSTOM_FACTORY_DEFINE_PARAMS) of the module
// that registered `factory`; empty for factories registered in code.
std::string module_param_spec(const std::string &factory);

// Channels of a packed (one-plane, 8 bits per channel) colour format, 0 for
// other formats.
unsigned int packed_channels(NvBufSurfaceColorFormat format);

// An object of `factory` from the module library lib<module>.so, as the
// YAML node type "<module>.<factory>" names it; nullptr when either is
// unknown.
std::unique_ptr<CustomObject> create_module_object(const std::string &module,
                                                   const std::string &factory,
                                                   const std::string &name);
}  // namespace deepstream

#endif
