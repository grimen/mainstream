// SPDX-License-Identifier: Apache-2.0
// Test guard, not a provider implementation: abort before any provider call.
#include "provider.h"
#include <cstdio>
#include <cstdlib>
extern "C" ProviderStatus __wrap_provider_create(const ProviderConfig *, ProviderKind,
                                                 ProviderCtx **)
{
    std::fputs("ERROR: provider execution is forbidden in this CPU-only gate\n", stderr);
    std::abort();
}
