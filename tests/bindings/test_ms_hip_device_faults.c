/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection tests for libms_hip_device (src/bindings/cuda/ms_hip_device.c).
 */
#define _GNU_SOURCE
#define __HIP_PLATFORM_AMD__ 1

#include <dlfcn.h>
#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <string.h>

extern int ms_hip_init(void);
extern int ms_hip_device_count(int *count);
extern int ms_hip_device_props(int device, int *integrated);

static int g_fail = 0;
static int g_fopen_mode = 0; /* 0=real, 1=NULL, 2=bad hex, 3=good hex */
static int g_hip_mode = 1;   /* 1=sim ok, 2=fail props */

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*real_fopen)(const char *, const char *) = NULL;
    if (!real_fopen)
        real_fopen = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, "fopen");
    if (path && strstr(path, "/sys/bus/pci/devices/")) {
        if (g_fopen_mode == 1)
            return NULL;
        if (g_fopen_mode == 2) {
            static char bad[] = "nothex\n";
            return fmemopen(bad, sizeof(bad) - 1, "r");
        }
        if (g_fopen_mode == 3) {
            static char good[] = "0x744c\n";
            return fmemopen(good, sizeof(good) - 1, "r");
        }
    }
    return real_fopen(path, mode);
}

hipError_t hipInit(unsigned int flags)
{
    (void)flags;
    if (g_hip_mode == 1)
        return hipSuccess;
    static hipError_t (*real_fn)(unsigned int) = NULL;
    if (!real_fn)
        real_fn = (hipError_t (*)(unsigned int))dlsym(RTLD_NEXT, "hipInit");
    return real_fn(flags);
}

hipError_t hipGetDeviceCount(int *count)
{
    if (g_hip_mode == 1) {
        *count = 1;
        return hipSuccess;
    }
    static hipError_t (*real_fn)(int *) = NULL;
    if (!real_fn)
        real_fn = (hipError_t (*)(int *))dlsym(RTLD_NEXT, "hipGetDeviceCount");
    return real_fn(count);
}

hipError_t hipGetDeviceProperties(hipDeviceProp_t *prop, int device)
{
    if (g_hip_mode == 2)
        return hipErrorInvalidDevice;
    if (g_hip_mode == 1) {
        memset(prop, 0, sizeof(*prop));
        snprintf(prop->name, sizeof(prop->name), "mock-rx7900xt");
        snprintf(prop->gcnArchName, sizeof(prop->gcnArchName), "gfx1100");
        prop->integrated = 0;
        return hipSuccess;
    }
    static hipError_t (*real_fn)(hipDeviceProp_t *, int) = NULL;
    if (!real_fn)
        real_fn =
            (hipError_t (*)(hipDeviceProp_t *, int))dlsym(RTLD_NEXT, "hipGetDeviceProperties");
    return real_fn(prop, device);
}

int main(void)
{
    int cnt = 0;
    int integ = -1;

    CHECK(ms_hip_init() == 0, "ms_hip_init ok");
    CHECK(ms_hip_device_count(NULL) == 1, "ms_hip_device_count null");
    CHECK(ms_hip_device_count(&cnt) == 0 && cnt == 1, "ms_hip_device_count ok");

    CHECK(ms_hip_device_props(0, NULL) == 1, "ms_hip_device_props null");

    g_hip_mode = 2;
    CHECK(ms_hip_device_props(0, &integ) == 1, "ms_hip_device_props hip fail");
    g_hip_mode = 1;

    g_fopen_mode = 1;
    CHECK(ms_hip_device_props(0, &integ) == 0 && integ == 0, "props fopen null");

    g_fopen_mode = 2;
    CHECK(ms_hip_device_props(0, &integ) == 0, "props fscanf bad");

    g_fopen_mode = 3;
    CHECK(ms_hip_device_props(0, &integ) == 0, "props fscanf ok");
    g_fopen_mode = 0;

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("ms_hip_device faults: all checks passed\n");
    return 0;
}
