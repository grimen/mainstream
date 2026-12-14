/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for ms_cudart, the CUDA runtime entry points that unmodified
 * DeepStream apps link with -lcudart (src/libs/ms_cudart/include/
 * cuda_runtime_api.h). Expected behaviour comes from the public CUDA Runtime
 * API reference:
 *   - a NULL output pointer is cudaErrorInvalidValue;
 *   - cudaGetErrorName returns the enum name of the code;
 *   - cudaGetLastError returns the last error a runtime call produced in this
 *     thread and resets it to cudaSuccess;
 *   - cudaMemcpy of zero bytes is a successful no-op.
 * Runs on hosts with and without a GPU; the device branch only runs when
 * cudaGetDeviceCount reports one.
 */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "cuda_runtime_api.h"

static int g_fail;
static int g_fail_dev_count = 0;
static int g_pci_fopen_mode = 0; /* 1=NULL, 2=non-hex content */

int __real_hipGetDeviceCount(int *count);
int __wrap_hipGetDeviceCount(int *count)
{
    if (g_fail_dev_count)
        return 100; /* hipErrorNoDevice */
    return __real_hipGetDeviceCount(count);
}

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (path && strstr(path, "/sys/bus/pci/devices/")) {
        if (g_pci_fopen_mode == 1)
            return NULL;
        if (g_pci_fopen_mode == 2) {
            static char bad[] = "not-hex\n";
            return fmemopen(bad, sizeof(bad) - 1, "r");
        }
    }
    return __real_fopen(path, mode);
}
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void test_error_names(void)
{
    CHECK(strcmp(cudaGetErrorName(cudaSuccess), "cudaSuccess") == 0, "name success");
    CHECK(strcmp(cudaGetErrorName(cudaErrorInvalidValue), "cudaErrorInvalidValue") == 0,
          "name invalid value");
    CHECK(strcmp(cudaGetErrorName(cudaErrorUnknown), "cudaErrorUnknown") == 0, "name unknown");
}

/* CUDA Runtime API reference, 6.13 Error Handling: cudaGetErrorString "Returns
 * the description string for an error code"; both it and cudaGetErrorName
 * return "unrecognized error code" for a code they do not recognize. The
 * descriptions are the cudaError enum entries in 7.x Data types. */
static void test_error_strings(void)
{
    CHECK(strcmp(cudaGetErrorString(cudaSuccess), "The API call returned with no errors.") == 0,
          "string success");
    CHECK(strcmp(cudaGetErrorString(cudaErrorInvalidValue),
                 "This indicates that one or more of the parameters passed to the API call is "
                 "not within an acceptable range of values.") == 0,
          "string invalid value");
    CHECK(strcmp(cudaGetErrorString(cudaErrorUnknown),
                 "This indicates that an unknown internal error has occurred.") == 0,
          "string unknown");
}

static void test_unrecognized_codes(void)
{
    const int codes[] = {2, 998, 1000, -1};
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        cudaError_t e = (cudaError_t)codes[i];
        CHECK(strcmp(cudaGetErrorName(e), "unrecognized error code") == 0, "name unrecognized");
        CHECK(strcmp(cudaGetErrorString(e), "unrecognized error code") == 0, "string unrecognized");
    }
}

static void test_null_outputs(void)
{
    (void)cudaGetLastError();
    CHECK(cudaGetDeviceCount(NULL) == cudaErrorInvalidValue, "count NULL");
    CHECK(cudaGetDevice(NULL) == cudaErrorInvalidValue, "device NULL");
    CHECK(cudaGetDeviceProperties(NULL, 0) == cudaErrorInvalidValue, "prop NULL");
}

static void test_last_error_is_sticky_until_read(void)
{
    (void)cudaGetLastError();
    CHECK(cudaGetLastError() == cudaSuccess, "clean state");
    CHECK(cudaGetDevice(NULL) == cudaErrorInvalidValue, "produce an error");
    CHECK(cudaGetLastError() == cudaErrorInvalidValue, "last error reported");
    CHECK(cudaGetLastError() == cudaSuccess, "last error reset after read");
}

static void *other_thread(void *arg)
{
    *(cudaError_t *)arg = cudaGetLastError();
    return NULL;
}

static void test_last_error_is_per_thread(void)
{
    (void)cudaGetLastError();
    CHECK(cudaGetDevice(NULL) == cudaErrorInvalidValue, "produce an error");
    cudaError_t seen = cudaErrorUnknown;
    pthread_t t;
    CHECK(pthread_create(&t, NULL, other_thread, &seen) == 0, "thread");
    pthread_join(t, NULL);
    CHECK(seen == cudaSuccess, "another thread does not see this thread's error");
    CHECK(cudaGetLastError() == cudaErrorInvalidValue, "this thread still sees it");
}

static void test_memcpy_host(void)
{
    unsigned char src[64], dst[64];
    for (size_t i = 0; i < sizeof src; i++)
        src[i] = (unsigned char)(i * 7 + 1);

    memset(dst, 0xEE, sizeof dst);
    CHECK(cudaMemcpy(dst, src, 0, cudaMemcpyHostToHost) == cudaSuccess, "zero bytes");
    CHECK(dst[0] == 0xEE, "zero bytes copies nothing");

    memset(dst, 0, sizeof dst);
    CHECK(cudaMemcpy(dst, src, sizeof src, cudaMemcpyHostToHost) == cudaSuccess, "H2H");
    CHECK(memcmp(dst, src, sizeof src) == 0, "H2H bytes");

    (void)cudaGetLastError();
    CHECK(cudaMemcpy(NULL, src, sizeof src, cudaMemcpyHostToHost) == cudaErrorInvalidValue,
          "NULL dst");
    CHECK(cudaMemcpy(dst, NULL, sizeof src, cudaMemcpyHostToHost) == cudaErrorInvalidValue,
          "NULL src");
    CHECK(cudaGetLastError() == cudaErrorInvalidValue, "memcpy error is the last error");
}

/* The portable runtime names host buffers as device pointers (open infer
 * tensors, src/libs/ms_cudart/ms_cudart.c). Every direction must deliver the
 * bytes between two host buffers. */
static void test_memcpy_host_named_as_device(void)
{
    const cudaMemcpyKind kinds[] = {cudaMemcpyHostToDevice, cudaMemcpyDeviceToHost,
                                    cudaMemcpyDeviceToDevice};
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        unsigned char src[32], dst[32];
        memset(src, (int)(0x40 + k), sizeof src);
        memset(dst, 0, sizeof dst);
        CHECK(cudaMemcpy(dst, src, sizeof src, kinds[k]) == cudaSuccess, "copy");
        CHECK(memcmp(dst, src, sizeof src) == 0, "bytes delivered");
    }
}

static void test_devices(void)
{
    int count = -1;
    struct cudaDeviceProp prop;
    cudaError_t rc = cudaGetDeviceCount(&count);
    (void)cudaGetLastError();

    /* An out-of-range ordinal is an error on every host. */
    CHECK(cudaGetDeviceProperties(&prop, -1) != cudaSuccess, "device -1");
    CHECK(cudaGetLastError() != cudaSuccess, "device -1 sets the last error");

    if (rc != cudaSuccess || count <= 0) {
        int dev = -1;
        printf("no GPU: cudaGetDeviceCount rc=%d count=%d\n", (int)rc, count);
        CHECK(cudaGetDeviceProperties(&prop, 0) != cudaSuccess, "no device 0 properties");
        CHECK(cudaGetLastError() != cudaSuccess, "properties error is the last error");
        CHECK(cudaGetDevice(&dev) != cudaSuccess, "no current device");
        CHECK(cudaGetLastError() != cudaSuccess, "device error is the last error");
        CHECK(cudaGetLastError() == cudaSuccess, "reset");
        return;
    }
    int dev = -1;
    CHECK(cudaGetDevice(&dev) == cudaSuccess, "current device");
    CHECK(dev >= 0 && dev < count, "current device in range");
    memset(&prop, 0x5A, sizeof prop);
    CHECK(cudaGetDeviceProperties(&prop, 0) == cudaSuccess, "device 0 properties");
    CHECK(memchr(prop.name, '\0', sizeof prop.name) != NULL, "name terminated");
    CHECK(prop.name[0] != '\0', "name non-empty");
    CHECK(prop.integrated == 0 || prop.integrated == 1, "integrated is a flag");
    CHECK(cudaGetDeviceProperties(&prop, count) != cudaSuccess, "device == count");
    (void)cudaGetLastError();
}

int main(void)
{
    test_error_names();
    test_error_strings();
    test_unrecognized_codes();
    test_null_outputs();
    test_last_error_is_sticky_until_read();
    test_last_error_is_per_thread();
    test_memcpy_host();
    test_memcpy_host_named_as_device();
    test_devices();
    /* cudaMalloc / cudaFree contracts and HIP/PCI fault paths. */
    {
        void *p = NULL;
        int count = -1;
        struct cudaDeviceProp prop;

        CHECK(cudaMalloc(NULL, 16) == cudaErrorInvalidValue, "cudaMalloc(NULL) -> InvalidValue");
        CHECK(cudaGetLastError() == cudaErrorInvalidValue, "cudaMalloc(NULL) sets last error");
        CHECK(cudaFree(NULL) == cudaSuccess, "cudaFree(NULL) is a no-op");

        if (cudaMalloc(&p, 64) == cudaSuccess && p != NULL) {
            CHECK(cudaFree(p) == cudaSuccess, "cudaFree releases cudaMalloc block");
        }
        else {
            (void)cudaGetLastError();
        }

        g_fail_dev_count = 1;
        CHECK(cudaGetDeviceCount(&count) == cudaErrorUnknown,
              "hipGetDeviceCount error maps to cudaErrorUnknown");
        (void)cudaGetLastError();
        g_fail_dev_count = 0;

        if (cudaGetDeviceCount(&count) == cudaSuccess && count > 0) {
            g_pci_fopen_mode = 1;
            CHECK(cudaGetDeviceProperties(&prop, 0) == cudaSuccess,
                  "missing PCI sysfs device file still succeeds");
            g_pci_fopen_mode = 2;
            CHECK(cudaGetDeviceProperties(&prop, 0) == cudaSuccess,
                  "non-hex PCI sysfs device file still succeeds");
            g_pci_fopen_mode = 0;
        }
    }
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("ms_cudart: ok\n");
    return 0;
}
