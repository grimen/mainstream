// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// A probe module whose parameter spec holds every kind of entry: typed
// defaults, a default that does not read as its type, an entry without a
// default, an entry that is not a mapping and a default that is not a scalar.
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
const char *params_spec = "[{name: ratio, type: float, default_value: 1.5},"
                          "{name: count, type: integer, default_value: many},"
                          "{name: flag, type: boolean, default_value: true},"
                          "{name: label, type: string, default_value: \"text\"},"
                          "{name: unset, type: string},"
                          "7,"
                          "{name: list, type: string, default_value: [1, 2]},"
                          "{name: untyped, default_value: plain},]";
}  // namespace
using deepstream::BufferProbe;

DS_CUSTOM_PLUGIN_DEFINE(sm_test_params, "parameter spec cases", "0.1", "LGPL")
DS_CUSTOM_FACTORY_DEFINE_FULL("sm_test_params", "params", "probe", "parameter spec cases",
                              "mainstream", "", params_spec, BufferProbe, new Idle)
