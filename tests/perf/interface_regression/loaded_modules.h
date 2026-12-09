/* SPDX-License-Identifier: Apache-2.0 */
/* Lists the shared objects loaded into this client process, for the
 * candidate-side check that no NVIDIA library was loaded. The collector
 * asks for it only on the candidate side. */
#ifndef INTERFACE_PERF_LOADED_MODULES_H
#define INTERFACE_PERF_LOADED_MODULES_H
#include <link.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int perf_print_module(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    int *first = (int *)data;
    const char *name = info->dlpi_name;
    if (!name || !*name)
        return 0;
    fputs(*first ? "\"" : ",\"", stdout);
    for (; *name; ++name) {
        if (*name == '"' || *name == '\\')
            putchar('\\');
        if ((unsigned char)*name >= 0x20)
            putchar(*name);
    }
    putchar('"');
    *first = 0;
    return 0;
}
static void perf_print_loaded_modules(void)
{
    const char *wanted = getenv("INTERFACE_PERF_REPORT_MODULES");
    if (!wanted || strcmp(wanted, "1"))
        return;
    int first = 1;
    fputs(",\"loaded_modules\":[", stdout);
    dl_iterate_phdr(perf_print_module, &first);
    putchar(']');
}
#endif
