/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvds_version.h"

#include <stdio.h>

void nvds_version(unsigned int *major, unsigned int *minor)
{
    if (major)
        *major = NVDS_VERSION_MAJOR;
    if (minor)
        *minor = NVDS_VERSION_MINOR;
}

#define NVDS_VERSION_TOKEN_(value) #value
#define NVDS_VERSION_TOKEN(value) NVDS_VERSION_TOKEN_(value)

void nvds_version_print(void)
{
    puts("DeepStreamSDK " NVDS_VERSION_TOKEN(NVDS_VERSION_MAJOR) "." NVDS_VERSION_TOKEN(
        NVDS_VERSION_MINOR) "." NVDS_VERSION_TOKEN(NVDS_VERSION_MICRO) " (Mainstream)");
}

void nvds_dependencies_version_print(void)
{
    printf("DeepStreamSDK dependencies: portable HIP and MIGraphX backends\n");
}
