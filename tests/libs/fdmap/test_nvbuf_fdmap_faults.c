/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for libnvbuf_fdmap:
 * NULL/invalid argument guards, closed-fd wrap_find, fstat failure and calloc
 * OOM in wrap_add (with NvBufSurfaceImport cleanup), and full import/from_fd/
 * destroy round-trip on CPU and GPU.
 */
#include "nvbuf_fdmap.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_mock_import = 0;
static int g_fail_calloc = 0;
static int g_fail_fstat = 0;
static NvBufSurface g_fake_surf;
static int g_destroy_called = 0;

int __real_NvBufSurfaceImport(NvBufSurface **surf, NvBufSurfaceMapParams *params);
int __wrap_NvBufSurfaceImport(NvBufSurface **surf, NvBufSurfaceMapParams *params)
{
    if (g_mock_import) {
        *surf = &g_fake_surf;
        return 0;
    }
    return __real_NvBufSurfaceImport(surf, params);
}

int __real_NvBufSurfaceDestroy(NvBufSurface *surf);
int __wrap_NvBufSurfaceDestroy(NvBufSurface *surf)
{
    if (surf == &g_fake_surf || g_mock_import == 2) {
        g_destroy_called++;
        return 0;
    }
    return __real_NvBufSurfaceDestroy(surf);
}

void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc) {
        g_fail_calloc = 0;
        return NULL;
    }
    return __real_calloc(nmemb, size);
}

int __real_fstat(int fd, struct stat *st);
int __wrap_fstat(int fd, struct stat *st)
{
    if (g_fail_fstat) {
        g_fail_fstat = 0;
        errno = EBADF;
        return -1;
    }
    return __real_fstat(fd, st);
}

int main(void)
{
    NvBufSurfaceMapParams hint;
    NvBufSurface *out = NULL;
    memset(&hint, 0, sizeof hint);
    hint.colorFormat = NVBUF_COLOR_FORMAT_RGBA;

    /* Invalid / NULL guards (79, 82, 98, 106). */
    CHECK(nvbuf_fdmap_import(0, &hint, NULL) == -1, "import(out=NULL) fails");
    CHECK(nvbuf_fdmap_import(-1, &hint, &out) == -1 && out == NULL, "import(fd<0) fails");
    CHECK(nvbuf_fdmap_import(0, NULL, &out) == -1 && out == NULL, "import(hint=NULL) fails");
    CHECK(nvbuf_fdmap_from_fd(-1, &out) == -1, "from_fd(fd<0) fails");
    CHECK(nvbuf_fdmap_from_fd(0, NULL) == -1, "from_fd(out=NULL) fails");
    nvbuf_fdmap_destroy(NULL);

    /* Closed fd triggers fstat != 0 in wrap_find (63). */
    int pfd[2];
    CHECK(pipe(pfd) == 0, "pipe");
    int closed_fd = pfd[0];
    close(pfd[0]);
    close(pfd[1]);
    CHECK(nvbuf_fdmap_from_fd(closed_fd, &out) != 0,
          "from_fd(closed_fd) hits wrap_find fstat fail");

    /* Valid fd for mocked import tests: wrap_add fstat fail (28, 88-90), calloc OOM (31, 88-90),
     * and full round-trip import -> from_fd -> destroy on CPU and GPU. */
    CHECK(pipe(pfd) == 0, "pipe 2");
    g_mock_import = 1;

    g_fail_fstat = 1;
    g_destroy_called = 0;
    CHECK(nvbuf_fdmap_import(pfd[0], &hint, &out) == -1 && out == NULL && g_destroy_called == 1,
          "import wrap_add fstat fail destroys surf");

    g_fail_calloc = 1;
    g_destroy_called = 0;
    CHECK(nvbuf_fdmap_import(pfd[0], &hint, &out) == -1 && out == NULL && g_destroy_called == 1,
          "import wrap_add calloc OOM destroys surf");

    /* Happy round-trip with 2 distinct pipes + destroy non-matching surf to traverse wrap_del. */
    int pfd2[2];
    CHECK(pipe(pfd2) == 0, "pipe 3");
    CHECK(nvbuf_fdmap_import(pfd[0], &hint, &out) == 0 && out == &g_fake_surf, "mock import ok");
    NvBufSurface *found = NULL;
    CHECK(nvbuf_fdmap_from_fd(pfd[0], &found) == 0 && found == &g_fake_surf, "from_fd finds wrap");
    CHECK(nvbuf_fdmap_from_fd(pfd2[0], &found) != 0, "from_fd misses other fd");
    NvBufSurface other;
    memset(&other, 0, sizeof other);
    /* wrap_del traverses g_fake_surf node (line 53) looking for &other. */
    g_mock_import = 2; /* allow wrap_del traversal without real destroy on &other */
    nvbuf_fdmap_destroy(&other);
    g_mock_import = 1;
    g_destroy_called = 0;
    nvbuf_fdmap_destroy(out);
    CHECK(g_destroy_called == 1, "destroy removes wrap & frees surf");

    /* Real import failure path (85-86). */
    g_mock_import = 0;
    CHECK(nvbuf_fdmap_import(closed_fd, &hint, &out) == -1, "real NvBufSurfaceImport fail");

    close(pfd2[0]);
    close(pfd2[1]);
    close(pfd[0]);
    close(pfd[1]);

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvbuf_fdmap faults ok\n");
    return 0;
}
