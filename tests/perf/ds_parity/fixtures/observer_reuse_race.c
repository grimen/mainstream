/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef OBSERVER_REUSE_STUB
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
static int live, releasing, resume_release, frees, failed;
void fixture_fail_release(void)
{
    failed = 1;
}
void fixture_wait_release(void)
{
    pthread_mutex_lock(&lock);
    while (!releasing)
        pthread_cond_wait(&condition, &lock);
    pthread_mutex_unlock(&lock);
}
void fixture_resume_release(void)
{
    pthread_mutex_lock(&lock);
    resume_release = 1;
    pthread_cond_broadcast(&condition);
    pthread_mutex_unlock(&lock);
}
static void allocate(void)
{
    pthread_mutex_lock(&lock);
    assert(!live);
    live = 1;
    pthread_mutex_unlock(&lock);
}
static int release(void)
{
    pthread_mutex_lock(&lock);
    assert(live);
    if (failed) {
        failed = 0;
        pthread_mutex_unlock(&lock);
        return 7;
    }
    live = 0; /* The backend has released the handle before returning. */
    if (!frees++) {
        releasing = 1;
        pthread_cond_broadcast(&condition);
        while (!resume_release)
            pthread_cond_wait(&condition, &lock);
    }
    pthread_mutex_unlock(&lock);
    return 0;
}
int hipMalloc(void **p, size_t bytes)
{
    (void)bytes;
    allocate();
    *p = (void *)(uintptr_t)0x10000;
    return 0;
}
void fixture_unobserved_allocate(void **p)
{
    allocate();
    *p = (void *)(uintptr_t)0x10000;
}
int hipFree(void *p)
{
    assert(p == (void *)(uintptr_t)0x10000);
    return release();
}
int hipFreeAsync(void *p, void *stream)
{
    assert(stream == (void *)(uintptr_t)0x70000);
    return hipFree(p);
}
int vaCreateBuffer(void *display, unsigned ctx, int type, unsigned size, unsigned n, void *data,
                   unsigned *id)
{
    (void)ctx;
    (void)type;
    (void)size;
    (void)n;
    (void)data;
    assert(display == (void *)(uintptr_t)0x20000);
    allocate();
    *id = 0;
    return 0;
}
int vaDestroyBuffer(void *display, unsigned id)
{
    assert(display == (void *)(uintptr_t)0x20000 && id == 0);
    return release();
}
int vaCreateSurfaces(void *d, unsigned f, unsigned w, unsigned h, unsigned *ids, unsigned n,
                     void *attrs, unsigned na)
{
    (void)f;
    (void)w;
    (void)h;
    (void)attrs;
    (void)na;
    assert(d == (void *)(uintptr_t)0x20000 && n == 2);
    allocate();
    ids[0] = 0;
    ids[1] = 17;
    return 0;
}
int vaDestroySurfaces(void *display, unsigned *ids, int n)
{
    assert(display == (void *)(uintptr_t)0x20000 && n == 2 && ids[0] == 0 && ids[1] == 17);
    return release();
}
#else
int hipMalloc(void **, size_t);
int hipFree(void *);
int hipFreeAsync(void *, void *);
int vaCreateBuffer(void *, unsigned, int, unsigned, unsigned, void *, unsigned *);
int vaDestroyBuffer(void *, unsigned);
int vaCreateSurfaces(void *, unsigned, unsigned, unsigned, unsigned *, unsigned, void *, unsigned);
int vaDestroySurfaces(void *, unsigned *, int);
void fixture_fail_release(void);
void fixture_wait_release(void);
void fixture_resume_release(void);
void fixture_unobserved_allocate(void **);
static const char *mode;
static void *pointer;
static unsigned ids[2];
static int free_handle(void)
{
    if (!strcmp(mode, "va"))
        return vaDestroyBuffer((void *)(uintptr_t)0x20000, ids[0]);
    if (!strcmp(mode, "surfaces"))
        return vaDestroySurfaces((void *)(uintptr_t)0x20000, ids, 2);
    if (!strcmp(mode, "async"))
        return hipFreeAsync(pointer, (void *)(uintptr_t)0x70000);
    return hipFree(pointer);
}
static void allocate_handle(unsigned size)
{
    if (!strcmp(mode, "va"))
        assert(vaCreateBuffer((void *)(uintptr_t)0x20000, 0, 0, size, 1, NULL, ids) == 0);
    else if (!strcmp(mode, "surfaces"))
        assert(vaCreateSurfaces((void *)(uintptr_t)0x20000, 0, 1, 1, ids, 2, NULL, 0) == 0);
    else
        assert(hipMalloc(&pointer, size) == 0);
}
static void *first_release(void *unused)
{
    (void)unused;
    assert(free_handle() == 0);
    return NULL;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    mode = argv[1];
    if (!strcmp(mode, "unknown")) {
        fixture_unobserved_allocate(&pointer);
        fixture_resume_release();
        assert(free_handle() == 0);
        return 0;
    }
    allocate_handle(11);
    if (!strcmp(mode, "failure")) {
        fixture_fail_release();
        assert(free_handle() == 7);
        fixture_resume_release();
    }
    else {
        pthread_t thread;
        assert(pthread_create(&thread, NULL, first_release, NULL) == 0);
        fixture_wait_release();
        allocate_handle(29); /* Reuse succeeds before the first release wrapper returns. */
        fixture_resume_release();
        assert(pthread_join(thread, NULL) == 0);
        struct timespec delay = {1, 100000000};
        nanosleep(&delay, NULL);
    }
    assert(free_handle() == 0);
    return 0;
}
#endif
