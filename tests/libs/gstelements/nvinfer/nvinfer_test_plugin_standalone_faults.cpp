// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Standalone throwing plugin fixture (no FactoryRuntimeGet symbol).
#include <cstdint>
#include <stdexcept>

extern "C" int NvDsInferHipPluginEnqueue(void *, void *const *, int, int, const int64_t *, int)
{
    throw std::runtime_error("standalone enqueue throw");
}
