/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* The NVIDIA mains call these on --version. The tree declares them in
 * includes/nvds_version.h and does not define them. */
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
    unsigned int major = 0;
    unsigned int minor = 0;

    nvds_version(&major, &minor);
    printf("DeepStreamSDK %u.%u\n", major, minor);
}

void nvds_dependencies_version_print(void)
{
    printf("DeepStreamSDK dependencies\n");
}
