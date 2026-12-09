// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// The unmodified app references these from --version. The tree does not define them.

#include <stdio.h>

extern "C" void nvds_version_print(void)
{
    printf("DeepStreamSDK 9.1 mainstream\n");
}

extern "C" void nvds_dependencies_version_print(void)
{
    printf("DeepStreamSDK dependencies mainstream\n");
}
