/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int hipMalloc(void **, size_t);
int hipFree(void *);

__attribute__((noinline)) void *allocate_frame(void)
{
    void *p = NULL;
    if (hipMalloc(&p, 1920 * 1080 * 3 / 2))
        abort();
    return p;
}

int main(void)
{
    void *a = allocate_frame(), *b = allocate_frame(), *tensor = NULL;
    int (*dynamic_malloc)(void **, size_t) = dlsym(RTLD_DEFAULT, "hipMalloc");
    if (!dynamic_malloc || dynamic_malloc(&tensor, 4096))
        return 2;
    printf("%p\n", (void *)allocate_frame);
    fflush(stdout);
    struct timespec delay = {2, 0};
    nanosleep(&delay, NULL);
    if (hipFree(a) || hipFree(b) || hipFree(tensor))
        return 3;
    return 0;
}
