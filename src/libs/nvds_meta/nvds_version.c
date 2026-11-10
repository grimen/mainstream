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

void nvds_version_print(void)
{
    printf("DeepStreamSDK %u.%u.%u (Mainstream)\n", NVDS_VERSION_MAJOR, NVDS_VERSION_MINOR,
           NVDS_VERSION_MICRO);
}

void nvds_dependencies_version_print(void)
{
    printf("DeepStreamSDK dependencies: portable HIP and MIGraphX backends\n");
}
