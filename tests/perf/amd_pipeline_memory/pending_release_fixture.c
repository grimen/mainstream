/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void delay(long nanoseconds)
{
    struct timespec value = {nanoseconds / 1000000000, nanoseconds % 1000000000};
    nanosleep(&value, NULL);
}

#ifdef PENDING_BACKEND
static unsigned char storage;
static atomic_int entered, proceed, calls;
int hipMalloc(void **pointer, size_t size)
{
    (void)size;
    *pointer = &storage;
    return 0;
}
int hipFree(void *pointer)
{
    if (pointer != &storage)
        abort();
    if (atomic_fetch_add(&calls, 1) == 0) {
        atomic_store(&entered, 1);
        while (!atomic_load(&proceed))
            delay(1000000);
        if (getenv("FAIL_RELEASE"))
            return 22;
    }
    return 0;
}
int release_entered(void)
{
    return atomic_load(&entered);
}
void allow_release(void)
{
    atomic_store(&proceed, 1);
}
#else
int hipMalloc(void **pointer, size_t size);
int hipFree(void *pointer);
int release_entered(void);
void allow_release(void);
static int release_status;
static void *release_one(void *pointer)
{
    release_status = hipFree(pointer);
    return NULL;
}
int main(void)
{
    void *first = NULL, *second = NULL;
    if (hipMalloc(&first, 3110400))
        return 2;
    pthread_t thread;
    if (pthread_create(&thread, NULL, release_one, first))
        return 3;
    while (!release_entered())
        delay(1000000);
    if (!getenv("FAIL_RELEASE") && (hipMalloc(&second, 4096) || second != first))
        return 4;
    delay(2200000000L);
    allow_release();
    pthread_join(thread, NULL);
    if (release_status != (getenv("FAIL_RELEASE") ? 22 : 0))
        return 5;
    delay(2200000000L);
    return hipFree(second ? second : first);
}
#endif
