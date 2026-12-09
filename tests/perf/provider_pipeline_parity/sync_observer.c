/* SPDX-License-Identifier: Apache-2.0 */
/* Diagnostic only: time synchronization APIs without changing calls or results. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <hip/hip_runtime_api.h>

typedef struct {
    void *caller;
    const char *api;
    uint64_t calls, elapsed_ns, failures, default_stream;
} Observation;
static Observation rows[64];
static unsigned used, overflow;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static hipError_t (*device_sync)(void);
static hipError_t (*stream_sync)(hipStream_t);
static void resolve(void)
{
    device_sync = dlsym(RTLD_NEXT, "hipDeviceSynchronize");
    stream_sync = dlsym(RTLD_NEXT, "hipStreamSynchronize");
}
static uint64_t now(void)
{
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (uint64_t)value.tv_sec * 1000000000 + (uint64_t)value.tv_nsec;
}
static void record(void *caller, const char *api, uint64_t elapsed, hipError_t result, int zero)
{
    pthread_mutex_lock(&lock);
    unsigned i;
    for (i = 0; i < used; ++i)
        if (rows[i].caller == caller && rows[i].api == api)
            break;
    if (i == used) {
        if (used == 64) {
            ++overflow;
            pthread_mutex_unlock(&lock);
            return;
        }
        rows[used++] = (Observation){.caller = caller, .api = api};
    }
    ++rows[i].calls;
    rows[i].elapsed_ns += elapsed;
    rows[i].failures += result != hipSuccess;
    rows[i].default_stream += zero;
    pthread_mutex_unlock(&lock);
}
hipError_t hipDeviceSynchronize(void)
{
    pthread_once(&once, resolve);
    if (!device_sync)
        return hipErrorNotInitialized;
    uint64_t started = now();
    hipError_t result = device_sync();
    record(__builtin_return_address(0), "device", now() - started, result, 0);
    return result;
}
hipError_t hipStreamSynchronize(hipStream_t stream)
{
    pthread_once(&once, resolve);
    if (!stream_sync)
        return hipErrorNotInitialized;
    uint64_t started = now();
    hipError_t result = stream_sync(stream);
    record(__builtin_return_address(0), "stream", now() - started, result, stream == NULL);
    return result;
}
__attribute__((destructor)) static void report(void)
{
    fprintf(stderr, "SYNC_OBSERVER {\"overflow\":%u,\"rows\":[", overflow);
    for (unsigned i = 0; i < used; ++i) {
        Dl_info info = {0};
        dladdr(rows[i].caller, &info);
        fprintf(stderr,
                "%s{\"api\":\"%s\",\"module\":\"%s\",\"offset\":%llu,"
                "\"calls\":%llu,\"elapsed_ns\":%llu,\"failures\":%llu,\"default_stream\":%llu}",
                i ? "," : "", rows[i].api, info.dli_fname ? info.dli_fname : "unknown",
                (unsigned long long)((uintptr_t)rows[i].caller - (uintptr_t)info.dli_fbase),
                (unsigned long long)rows[i].calls, (unsigned long long)rows[i].elapsed_ns,
                (unsigned long long)rows[i].failures, (unsigned long long)rows[i].default_stream);
    }
    fprintf(stderr, "]}\n");
}
