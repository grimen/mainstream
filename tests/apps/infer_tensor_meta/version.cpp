// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
#include "nvds_version.h"
extern "C" void nvds_version(unsigned int *major, unsigned int *minor)
{
    if (major)
        *major = NVDS_VERSION_MAJOR;
    if (minor)
        *minor = NVDS_VERSION_MINOR;
}
