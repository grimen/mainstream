// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// A probe module whose parameter spec is not YAML.
#include "buffer_probe.hpp"
#include "common_factory.hpp"
#include "custom_factory.hpp"
#include "plugin.h"

namespace {
class Idle : public deepstream::BufferProbe::IBatchMetadataObserver {
  public:
    deepstream::probeReturn handleData(deepstream::BufferProbe &,
                                       const deepstream::BatchMetadata &) override
    {
        return deepstream::probeReturn::Probe_Ok;
    }
};
const char *broken_spec = "[{name: broken";
}  // namespace
using deepstream::BufferProbe;

DS_CUSTOM_PLUGIN_DEFINE(sm_test_badspec, "broken parameter spec", "0.1", "LGPL")
DS_CUSTOM_FACTORY_DEFINE_FULL("sm_test_badspec", "badspec", "probe", "broken parameter spec",
                              "mainstream", "", broken_spec, BufferProbe, new Idle)
