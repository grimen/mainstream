/* SPDX-License-Identifier: Apache-2.0 */
#include "nvbufsurface.h"
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int other_create(NvBufSurface **s);
int other_lookup(int fd, void **out);
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x);                                        \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
int main(void)
{
    NvBufSurface *s = NULL;
    CHECK(other_create(&s) == 0);
    CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ_WRITE) == 0);
    CHECK(NvBufSurfaceUnMap(s, 0, 0) == 0);
    CHECK(NvBufSurfaceDestroy(s) == 0);
    int fd = open("/dev/null", O_RDONLY);
    CHECK(fd >= 0);
    void *out = NULL;
    /* Traverse creator registry after a release through another runtime copy. */
    CHECK(other_lookup(fd, &out) == -1 && out == NULL);
    close(fd);
    return 0;
}
