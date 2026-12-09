/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stddef.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
int hipMalloc(void **, size_t);
int hipFree(void *);
int hipHostMalloc(void **, size_t, unsigned);
int hipHostFree(void *);
int hipEventCreate(void **);
int hipEventDestroy(void *);
int hipStreamCreateWithFlags(void **, unsigned);
int hipStreamDestroy(void *);
int hipStreamEndCapture(void *, void **);
int hipGraphDestroy(void *);
int hipGraphInstantiate(void **, void *, void **, char *, size_t);
int hipGraphExecDestroy(void *);
int hipImportExternalMemory(void **, const void *);
int hipDestroyExternalMemory(void *);
int hipExternalMemoryGetMappedBuffer(void **, void *, const void *);
int NvBufSurfaceCreate(void **, unsigned, const void *);
int NvBufSurfaceDestroy(void *);
int vaCreateSurfaces(void *, unsigned, unsigned, unsigned, unsigned *, unsigned, void *, unsigned);
int vaDestroySurfaces(void *, unsigned *, int);
int vaCreateConfig(void *, int, int, void *, int, unsigned *);
int vaDestroyConfig(void *, unsigned);
int vaCreateContext(void *, unsigned, int, int, int, unsigned *, int, unsigned *);
int vaDestroyContext(void *, unsigned);
int vaCreateBuffer(void *, unsigned, int, unsigned, unsigned, void *, unsigned *);
int vaDestroyBuffer(void *, unsigned);
int hipHostRegister(void *, size_t, unsigned);
int hipHostUnregister(void *);
int hipMemcpy(void *, const void *, size_t, int);
int hipMemcpy2D(void *, size_t, const void *, size_t, size_t, size_t, int);
int hipMemcpy2DAsync(void *, size_t, const void *, size_t, size_t, size_t, int, void *);
int main(int argc, char **argv)
{
    if (argc != 2 && argc != 3 && argc != 4)
        return 2;
    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    int (*allocate)(void **, size_t) = module ? dlsym(module, "hipMalloc") : NULL;
    int (*release)(void *) = module ? dlsym(module, "hipFree") : NULL;
    if (!allocate || !release)
        return 3;
    unsigned char src[32], dst[32], saved[32];
    for (size_t i = 0; i < sizeof src; i++)
        src[i] = (unsigned char)(i + 1);
    int (*copy_async)(void *, const void *, size_t, int, void *) = dlsym(module, "hipMemcpyAsync");
    memset(dst, 0x7f, sizeof dst);
    if (!copy_async || hipMemcpy(dst, src, 8, 1) || memcmp(dst, src, 8) ||
        copy_async(dst, src, 7, 2, NULL) || memcmp(dst, src, 7))
        return 40;
    memset(dst, 0x7f, sizeof dst);
    if (hipMemcpy2D(dst, 8, src, 8, 3, 2, 3))
        return 41;
    for (size_t i = 0; i < sizeof dst; i++)
        if (dst[i] != (i < 16 && i % 8 < 3 ? src[i] : 0x7f))
            return 42;
    memset(dst, 0x7f, sizeof dst);
    if (hipMemcpy2DAsync(dst, 8, src, 8, 2, 3, 4, NULL))
        return 43;
    for (size_t i = 0; i < sizeof dst; i++)
        if (dst[i] != (i < 24 && i % 8 < 2 ? src[i] : 0x7f))
            return 44;
    if (hipMemcpy(dst, src, 1, 0))
        return 45;
    if (hipMemcpy(dst, src, 2, 1024) || memcmp(dst, src, 2))
        return 47;
    memcpy(saved, dst, sizeof dst);
    if (hipMemcpy(dst, src, 0, 1) != 2 || memcmp(saved, dst, sizeof dst))
        return 46;
    void *failed = (void *)1;
    if (hipMalloc(&failed, 0) != 2 || failed != NULL)
        return 9;
    unsigned owner_a, owner_b;
    if (vaCreateConfig((void *)0x1234, 0, 0, NULL, 0, &owner_a) ||
        vaCreateConfig((void *)0x5678, 0, 0, NULL, 0, &owner_b) ||
        vaDestroyConfig((void *)0x1234, owner_a) || vaDestroyConfig((void *)0x5678, owner_b))
        return 14;
    for (unsigned i = 0; i < 101; i++) {
        void *a = NULL, *b = NULL, *c = NULL, *d = NULL, *e = NULL, *f = NULL, *g = NULL, *h = NULL,
             *s = NULL;
        if ((i % 2 ? allocate(&a, 64) : hipMalloc(&a, 64)) || hipHostMalloc(&b, 32, 0) ||
            hipEventCreate(&c) || hipStreamCreateWithFlags(&d, 1) || hipStreamEndCapture(d, &e) ||
            hipGraphInstantiate(&f, e, NULL, NULL, 0) || hipImportExternalMemory(&g, NULL) ||
            hipExternalMemoryGetMappedBuffer(&h, g, NULL) || NvBufSurfaceCreate(&s, 4, NULL))
            return 4;
        void *registered = malloc(64);
        if (!registered || hipHostRegister(registered, 64, 0))
            return 15;
        unsigned va_surf[4], config, context, buffer;
        void *display = (void *)0x1234;
        if (vaCreateConfig(display, 0, 0, NULL, 0, &config) ||
            vaCreateContext(display, config, 64, 64, 0, NULL, 0, &context) ||
            vaCreateSurfaces(display, 0, 64, 64, va_surf, 4, NULL, 0) ||
            vaCreateBuffer(display, context, 0, 16, 2, NULL, &buffer))
            return 7;
        volatile unsigned char *held_heap = NULL;
        if (i == 100) {
            held_heap = malloc(8 * 1024 * 1024);
            if (!held_heap)
                return 17;
            for (size_t byte = 0; byte < 8 * 1024 * 1024; byte += 4096)
                held_heap[byte] = 19;
            struct timespec delay = {1, 200000000};
            nanosleep(&delay, NULL);
        }
        free((void *)held_heap);
        if (hipHostUnregister(registered))
            return 16;
        free(registered);
        if (vaDestroyBuffer(display, buffer) || vaDestroySurfaces(display, va_surf, 4) ||
            vaDestroyContext(display, context) || vaDestroyConfig(display, config))
            return 8;
        if ((i % 2 ? release(a) : hipFree(a)) || hipHostFree(b) || hipEventDestroy(c) ||
            hipStreamDestroy(d) || hipGraphExecDestroy(f) || hipGraphDestroy(e) || hipFree(h) ||
            hipDestroyExternalMemory(g) || NvBufSurfaceDestroy(s))
            return 5;
    }
    if (argc == 3 && !strcmp(argv[2], "unknown")) {
        void *unobserved = malloc(16);
        *(unsigned char *)unobserved = 17;
        if (hipFree(unobserved))
            return 10;
    }
    if (argc == 3 && !strcmp(argv[2], "overflow")) {
        void **many = calloc(70000, sizeof(void *));
        if (!many)
            return 11;
        for (unsigned i = 0; i < 70000; i++)
            if (hipEventCreate(&many[i]))
                return 12;
        for (unsigned i = 0; i < 70000; i++)
            if (hipEventDestroy(many[i]))
                return 13;
        free(many);
    }
    if (argc == 4 && !strcmp(argv[2], "bindings")) {
        void *other = dlopen(argv[3], RTLD_NOW | RTLD_LOCAL);
        int (*other_alloc)(void **, size_t) = other ? dlsym(other, "hipMalloc") : NULL;
        int (*other_free)(void *) = other ? dlsym(other, "hipFree") : NULL;
        void *a = NULL, *b = NULL, *c = NULL;
        if (!other_alloc || !other_free || allocate(&a, 64) || other_alloc(&b, 64) ||
            hipMalloc(&c, 64))
            return 24;
        if (*(unsigned char *)a != 17 || *(unsigned char *)b != 29 || *(unsigned char *)c != 17)
            return 25;
        if (release(a) || other_free(b) || hipFree(c))
            return 26;
        dlclose(other);
    }
    dlclose(module);
    return 0;
}
