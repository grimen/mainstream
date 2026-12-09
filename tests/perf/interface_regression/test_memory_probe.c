/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>
#include "memory_probe.h"
static void *retained[2048];
static unsigned count;
int main(int argc, char **argv)
{
    assert(argc == 2);
    int growing = !strcmp(argv[1], "growing");
    char *fake[] = {"probe", "probe", "64", "--memory"};
    assert(perf_memory_requested(4, fake));
    PERF_MEMORY_PROFILE("allocator_probe", 64, (void *)&main, {
        void *p = malloc(256);
        assert(p);
        memset(p, 1, 256);
        if (growing) {
            assert(count < 2048);
            retained[count++] = p;
        }
        else
            free(p);
    });
    for (unsigned i = 0; i < count; i++)
        free(retained[i]);
    return 0;
}
