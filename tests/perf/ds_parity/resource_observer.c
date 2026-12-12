/* SPDX-License-Identifier: Apache-2.0 */
/* Test-only Linux public API observer. Does not link HIP or vendor SDK libraries.
 * Opaque signatures follow the installed public HIP/NvBufSurface interfaces.
 * Both ELF bindings and explicit dlsym(handle, name) calls are observed. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <malloc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
#include <execinfo.h>
#define ALLOCATION_STACK_DEPTH 12
#endif
#if defined(MAINSTREAM_PERF_GST_POOL) || defined(MAINSTREAM_PERF_SURFACE_CREATE)
enum CallerKind { CALLER_MUX, CALLER_OTHER, CALLER_UNKNOWN, CALLER_COUNT };
static enum CallerKind caller_kind(void *caller)
{
    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname)
        return CALLER_UNKNOWN;
    const char *name = strrchr(info.dli_fname, '/');
    name = name ? name + 1 : info.dli_fname;
    return strcmp(name, "gstnvmultistream.so") == 0 ? CALLER_MUX : CALLER_OTHER;
}
#endif
#ifdef MAINSTREAM_PERF_GST_POOL
#include <gst/gst.h>
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;
static struct PoolCount {
    uint64_t calls, success, empty_misses, dontwait, flushing, other, elapsed_ns, max_elapsed_ns;
} pool_counts, pool_origins[CALLER_COUNT];
static _Atomic(void *) pool_acquire_pointer;
#endif

enum Kind {
    DEVICE,
    HOST,
    EVENT,
    STREAM,
    GRAPH,
    EXEC,
    EXTERNAL,
    MAPPING,
    SURFACE,
    VA_SURFACE,
    VA_CONTEXT,
    VA_CONFIG,
    VA_BUFFER,
    HOST_REGISTER,
    KIND_COUNT
};
static const char *names[KIND_COUNT] = {
    "hip_device",  "hip_host",     "hip_events",   "hip_streams",        "hip_graphs",
    "hip_execs",   "hip_external", "hip_mappings", "surfaces",           "va_surfaces",
    "va_contexts", "va_configs",   "va_buffers",   "hip_registered_host"};
static unsigned group_of(unsigned kind)
{
    return kind == MAPPING ? DEVICE : kind;
}
#define SLOT_COUNT 65536u
#define BUCKET_COUNT 8192u
struct Slot {
    uintptr_t key, owner;
    uint64_t units;
    unsigned kind, next;
    void *origin;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    uint64_t allocation_id;
    unsigned stack_depth;
    void *stack[ALLOCATION_STACK_DEPTH];
#endif
};
struct Count {
    uint64_t created, released, live, units;
};
static struct Slot slots[SLOT_COUNT];
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
static uint64_t allocation_sequence;
#endif
static struct Count counts[KIND_COUNT];
static unsigned buckets[BUCKET_COUNT], free_head;
static uint64_t overflows, untracked_releases;
static uint64_t untracked_release_groups[KIND_COUNT];
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;
#ifdef MAINSTREAM_PERF_SURFACE_CREATE
static struct {
    uint64_t success[CALLER_COUNT], slots[CALLER_COUNT], null_outputs;
} surface_creations;
/* Creation counts only: never retain the object or replace its release API. */
static void surface_created(void **output, unsigned batch, void *caller)
{
    enum CallerKind origin = caller_kind(caller);
    pthread_mutex_lock(&registry_lock);
    if (output && *output) {
        surface_creations.success[origin]++;
        surface_creations.slots[origin] += batch;
    }
    else
        surface_creations.null_outputs++;
    pthread_mutex_unlock(&registry_lock);
}
#endif
/* Copy aliases share a guard, separate from allocation ownership categories. */
#define COPY_GUARD KIND_COUNT
static _Thread_local unsigned depth[KIND_COUNT + 1];
static _Thread_local void *call_origin[KIND_COUNT + 1];
static uint64_t copy_calls[2], copy_bytes[6];
static atomic_int enabled;
static void copied(int kind, uint64_t bytes, unsigned async)
{
    if (kind == 1024) /* hipMemcpyDeviceToDeviceNoCU */
        kind = 3;
    pthread_mutex_lock(&registry_lock);
    copy_calls[async]++;
    copy_bytes[kind >= 0 && kind < 5 ? (unsigned)kind : 5] += bytes;
    pthread_mutex_unlock(&registry_lock);
}
static unsigned hash_key(unsigned group, uintptr_t owner, uintptr_t key)
{
    uint64_t value = key ^ ((uint64_t)group << 48) ^ (owner * UINT64_C(0x9e3779b97f4a7c15));
    value ^= value >> 33;
    value *= UINT64_C(0xff51afd7ed558ccd);
    value ^= value >> 33;
    return (unsigned)value & (BUCKET_COUNT - 1);
}
static void created_owner(unsigned kind, uintptr_t owner, void *pointer, uint64_t units)
{
    if (!pointer)
        return;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    /* Unwind outside the registry lock. This is diagnostic work only; keep it
     * out of the default observer and all throughput observations. */
    void *stack[ALLOCATION_STACK_DEPTH];
    unsigned stack_depth = kind == DEVICE ? backtrace(stack, ALLOCATION_STACK_DEPTH) : 0;
#endif
    uintptr_t key = (uintptr_t)pointer;
    unsigned bucket = hash_key(group_of(kind), owner, key);
    pthread_mutex_lock(&registry_lock);
    for (unsigned index = buckets[bucket]; index; index = slots[index - 1].next)
        if (slots[index - 1].key == key && slots[index - 1].owner == owner &&
            group_of(slots[index - 1].kind) == group_of(kind)) {
            pthread_mutex_unlock(&registry_lock);
            return;
        }
    if (!free_head) {
        overflows++;
        pthread_mutex_unlock(&registry_lock);
        return;
    }
    unsigned index = free_head;
    struct Slot *slot = &slots[index - 1];
    free_head = slot->next;
    *slot = (struct Slot){.key = key,
                          .owner = owner,
                          .units = units,
                          .kind = kind,
                          .next = buckets[bucket],
                          .origin = call_origin[group_of(kind)]};
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    if (kind == DEVICE)
        slot->allocation_id = ++allocation_sequence;
    slot->stack_depth = stack_depth;
    memcpy(slot->stack, stack, stack_depth * sizeof(stack[0]));
#endif
    buckets[bucket] = index;
    counts[kind].created++;
    counts[kind].live++;
    counts[kind].units += units;
    pthread_mutex_unlock(&registry_lock);
}
static void released_owner(unsigned group, uintptr_t owner, void *pointer)
{
    if (!pointer)
        return;
    uintptr_t key = (uintptr_t)pointer;
    unsigned bucket = hash_key(group, owner, key);
    pthread_mutex_lock(&registry_lock);
    unsigned *link = &buckets[bucket];
    while (*link) {
        unsigned index = *link;
        struct Slot *slot = &slots[index - 1];
        if (slot->key == key && slot->owner == owner && group_of(slot->kind) == group) {
            *link = slot->next;
            counts[slot->kind].released++;
            counts[slot->kind].live--;
            counts[slot->kind].units -= slot->units;
            slot->next = free_head;
            free_head = index;
            pthread_mutex_unlock(&registry_lock);
            return;
        }
        link = &slot->next;
    }
    untracked_releases++;
    untracked_release_groups[group]++;
    pthread_mutex_unlock(&registry_lock);
}
/* A backend may recycle a handle before its release wrapper returns. Detach
 * that generation before the call, but retire its counters only on success.
 * No registry lock is held while executing the real API. */
struct ReleaseToken {
    struct Slot slot;
    unsigned group;
    int found;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    struct ReleaseToken *pending_next;
#endif
};
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
/* Detached generations remain live until the real release returns. Keep them
 * visible to the sampler without changing the existing counter semantics. */
static struct ReleaseToken *pending_device_releases;
#endif
struct PendingRelease {
    struct ReleaseToken single, *tokens;
    unsigned count;
    int release, heap, failed;
};
static void detach_owner(unsigned group, uintptr_t owner, uintptr_t key, struct ReleaseToken *token)
{
    token->group = group;
    unsigned bucket = hash_key(group, owner, key);
    pthread_mutex_lock(&registry_lock);
    unsigned *link = &buckets[bucket];
    while (*link) {
        unsigned index = *link;
        struct Slot *slot = &slots[index - 1];
        if (slot->key == key && slot->owner == owner && group_of(slot->kind) == group) {
            token->slot = *slot;
            token->found = 1;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
            if (slot->kind == DEVICE) {
                token->pending_next = pending_device_releases;
                pending_device_releases = token;
            }
#endif
            *link = slot->next;
            slot->next = free_head;
            free_head = index;
            break;
        }
        link = &slot->next;
    }
    pthread_mutex_unlock(&registry_lock);
}
static void finish_release(struct PendingRelease *pending, int success)
{
    pthread_mutex_lock(&registry_lock);
    if (pending->failed && success)
        overflows++;
    for (unsigned i = 0; i < pending->count; ++i) {
        struct ReleaseToken *token = &pending->tokens[i];
        if (!token->found) {
            if (success) {
                untracked_releases++;
                untracked_release_groups[token->group]++;
            }
            continue;
        }
        const struct Slot *saved = &token->slot;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
        if (saved->kind == DEVICE) {
            struct ReleaseToken **link = &pending_device_releases;
            while (*link && *link != token)
                link = &(*link)->pending_next;
            if (*link)
                *link = token->pending_next;
            else
                overflows++;
        }
#endif
        if (success) {
            counts[saved->kind].released++;
            counts[saved->kind].live--;
            counts[saved->kind].units -= saved->units;
        }
        else if (free_head) {
            unsigned index = free_head;
            struct Slot *slot = &slots[index - 1];
            free_head = slot->next;
            unsigned bucket = hash_key(group_of(saved->kind), saved->owner, saved->key);
            *slot = *saved;
            slot->next = buckets[bucket];
            buckets[bucket] = index;
        }
        else
            overflows++;
    }
    pthread_mutex_unlock(&registry_lock);
    if (pending->heap)
        free(pending->tokens);
}
static void created(unsigned kind, void *pointer, uint64_t units)
{
    created_owner(kind, 0, pointer, units);
}
static void released(unsigned group, void *pointer)
{
    released_owner(group, 0, pointer);
}
static void va_created(unsigned kind, void *display, unsigned id, uint64_t units)
{
    created_owner(kind, (uintptr_t)display, (void *)((uintptr_t)id + 1), units);
}
static void va_released(unsigned kind, void *display, unsigned id)
{
    released_owner(kind, (uintptr_t)display, (void *)((uintptr_t)id + 1));
}
static void surfaces_created(void *display, unsigned *ids, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        va_created(VA_SURFACE, display, ids[i], 1);
}
static void surfaces_released(void *display, unsigned *ids, int n)
{
    for (int i = 0; i < n; i++)
        va_released(VA_SURFACE, display, ids[i]);
}

/* Same-category API aliases are counted once. Nested resources in other
 * categories remain observable, e.g. HIP storage owned by a surface. */
#ifdef MAINSTREAM_PERF_SURFACE_CREATE
#define SURFACE_OBSERVATION "false"
#define SURFACE_HOOKS(X)                                                                           \
    X(NvBufSurfaceCreate, (void **p, unsigned n, const void *params), (p, n, params), SURFACE,     \
      surface_created(p, n, __builtin_return_address(0)))                                          \
    X(NvBufSurfaceAllocate, (void **p, unsigned n, const void *params), (p, n, params), SURFACE,   \
      surface_created(p, n, __builtin_return_address(0)))
#elif defined(MAINSTREAM_PERF_NO_SURFACE)
#define SURFACE_HOOKS(X)
#define SURFACE_OBSERVATION "false"
#else
#define SURFACE_OBSERVATION "true"
#define SURFACE_HOOKS(X)                                                                           \
    X(NvBufSurfaceCreate, (void **p, unsigned n, const void *params), (p, n, params), SURFACE,     \
      created(SURFACE, *p, n))                                                                     \
    X(NvBufSurfaceAllocate, (void **p, unsigned n, const void *params), (p, n, params), SURFACE,   \
      created(SURFACE, *p, n))                                                                     \
    X(NvBufSurfaceDestroy, (void *p), (p), SURFACE, released(SURFACE, p))
#endif

#define HOOKS(X)                                                                                   \
    X(hipMemcpy, (void *d, const void *s, size_t n, int k), (d, s, n, k), COPY_GUARD,              \
      copied(k, n, 0))                                                                             \
    X(hipMemcpyAsync, (void *d, const void *s, size_t n, int k, void *stream),                     \
      (d, s, n, k, stream), COPY_GUARD, copied(k, n, 1))                                           \
    X(hipMemcpy2D, (void *d, size_t dp, const void *s, size_t sp, size_t w, size_t h, int k),      \
      (d, dp, s, sp, w, h, k), COPY_GUARD, copied(k, (uint64_t)w *h, 0))                           \
    X(hipMemcpy2DAsync,                                                                            \
      (void *d, size_t dp, const void *s, size_t sp, size_t w, size_t h, int k, void *stream),     \
      (d, dp, s, sp, w, h, k, stream), COPY_GUARD, copied(k, (uint64_t)w *h, 1))                   \
    X(hipMalloc, (void **p, size_t n), (p, n), DEVICE, created(DEVICE, *p, n))                     \
    X(hipMallocManaged, (void **p, size_t n, unsigned f), (p, n, f), DEVICE,                       \
      created(DEVICE, *p, n))                                                                      \
    X(hipExtMallocWithFlags, (void **p, size_t n, unsigned f), (p, n, f), DEVICE,                  \
      created(DEVICE, *p, n))                                                                      \
    X(hipMallocAsync, (void **p, size_t n, void *s), (p, n, s), DEVICE, created(DEVICE, *p, n))    \
    X(hipFree, (void *p), (p), DEVICE, released(DEVICE, p))                                        \
    X(hipFreeAsync, (void *p, void *s), (p, s), DEVICE, released(DEVICE, p))                       \
    X(hipHostMalloc, (void **p, size_t n, unsigned f), (p, n, f), HOST, created(HOST, *p, n))      \
    X(hipMallocHost, (void **p, size_t n), (p, n), HOST, created(HOST, *p, n))                     \
    X(hipHostFree, (void *p), (p), HOST, released(HOST, p))                                        \
    X(hipFreeHost, (void *p), (p), HOST, released(HOST, p))                                        \
    X(hipEventCreate, (void **p), (p), EVENT, created(EVENT, *p, 1))                               \
    X(hipEventCreateWithFlags, (void **p, unsigned f), (p, f), EVENT, created(EVENT, *p, 1))       \
    X(hipEventDestroy, (void *p), (p), EVENT, released(EVENT, p))                                  \
    X(hipStreamCreate, (void **p), (p), STREAM, created(STREAM, *p, 1))                            \
    X(hipStreamCreateWithFlags, (void **p, unsigned f), (p, f), STREAM, created(STREAM, *p, 1))    \
    X(hipStreamCreateWithPriority, (void **p, unsigned f, int priority), (p, f, priority), STREAM, \
      created(STREAM, *p, 1))                                                                      \
    X(hipStreamDestroy, (void *p), (p), STREAM, released(STREAM, p))                               \
    X(hipGraphCreate, (void **p, unsigned f), (p, f), GRAPH, created(GRAPH, *p, 1))                \
    X(hipStreamEndCapture, (void *s, void **p), (s, p), GRAPH, created(GRAPH, *p, 1))              \
    X(hipGraphDestroy, (void *p), (p), GRAPH, released(GRAPH, p))                                  \
    X(hipGraphInstantiate, (void **p, void *g, void **node, char *log, size_t size),               \
      (p, g, node, log, size), EXEC, created(EXEC, *p, 1))                                         \
    X(hipGraphInstantiateWithFlags, (void **p, void *g, unsigned long long f), (p, g, f), EXEC,    \
      created(EXEC, *p, 1))                                                                        \
    X(hipGraphExecDestroy, (void *p), (p), EXEC, released(EXEC, p))                                \
    X(hipImportExternalMemory, (void **p, const void *desc), (p, desc), EXTERNAL,                  \
      created(EXTERNAL, *p, 1))                                                                    \
    X(hipDestroyExternalMemory, (void *p), (p), EXTERNAL, released(EXTERNAL, p))                   \
    X(hipExternalMemoryGetMappedBuffer, (void **p, void *m, const void *desc), (p, m, desc),       \
      DEVICE, created(MAPPING, *p, 1))                                                             \
    SURFACE_HOOKS(X)                                                                               \
    X(vaCreateSurfaces,                                                                            \
      (void *d, unsigned f, unsigned w, unsigned h, unsigned *ids, unsigned n, void *attrs,        \
       unsigned na),                                                                               \
      (d, f, w, h, ids, n, attrs, na), VA_SURFACE, surfaces_created(d, ids, n))                    \
    X(vaDestroySurfaces, (void *d, unsigned *ids, int n), (d, ids, n), VA_SURFACE,                 \
      surfaces_released(d, ids, n))                                                                \
    X(vaCreateConfig, (void *d, int p, int e, void *attrs, int n, unsigned *id),                   \
      (d, p, e, attrs, n, id), VA_CONFIG, va_created(VA_CONFIG, d, *id, 1))                        \
    X(vaDestroyConfig, (void *d, unsigned id), (d, id), VA_CONFIG, va_released(VA_CONFIG, d, id))  \
    X(vaCreateContext,                                                                             \
      (void *d, unsigned config, int w, int h, int f, unsigned *targets, int n, unsigned *id),     \
      (d, config, w, h, f, targets, n, id), VA_CONTEXT, va_created(VA_CONTEXT, d, *id, 1))         \
    X(vaDestroyContext, (void *d, unsigned id), (d, id), VA_CONTEXT,                               \
      va_released(VA_CONTEXT, d, id))                                                              \
    X(vaCreateBuffer,                                                                              \
      (void *d, unsigned context, int type, unsigned size, unsigned n, void *data, unsigned *id),  \
      (d, context, type, size, n, data, id), VA_BUFFER,                                            \
      va_created(VA_BUFFER, d, *id, (uint64_t)size *n))                                            \
    X(vaDestroyBuffer, (void *d, unsigned id), (d, id), VA_BUFFER, va_released(VA_BUFFER, d, id))  \
    X(hipHostRegister, (void *p, size_t n, unsigned f), (p, n, f), HOST_REGISTER,                  \
      created(HOST_REGISTER, p, n))                                                                \
    X(hipHostUnregister, (void *p), (p), HOST_REGISTER, released(HOST_REGISTER, p))
/* Each explicit lookup keeps its original implementation. A lookup from one
 * local plugin must never redirect pointers previously returned to another. */
#define DECLARE(name, params, args, group, action)                                                 \
    int name params;                                                                               \
    static int observed_##name##_1 params;                                                         \
    static int observed_##name##_2 params;                                                         \
    static int observed_##name##_3 params;                                                         \
    static int observed_##name##_4 params;                                                         \
    static int observed_##name##_5 params;                                                         \
    static int observed_##name##_6 params;                                                         \
    static int observed_##name##_7 params;
HOOKS(DECLARE)
#define INDEX(name, params, args, group, action) IDX_##name,
enum HookIndex { HOOKS(INDEX) HOOK_COUNT };
struct Caller {
    _Atomic(uintptr_t) address;
    _Atomic(void *) target;
};
struct Hook {
    const char *name;
    void *replacement[8];
    _Atomic(void *) real[8];
    struct Caller callers[32];
};
#define ENTRY(name, params, args, group, action)                                                   \
    {#name,                                                                                        \
     {(void *)name, (void *)observed_##name##_1, (void *)observed_##name##_2,                      \
      (void *)observed_##name##_3, (void *)observed_##name##_4, (void *)observed_##name##_5,       \
      (void *)observed_##name##_6, (void *)observed_##name##_7},                                   \
     {NULL},                                                                                       \
     {{0, NULL}}},
static struct Hook hooks[] = {HOOKS(ENTRY)};
static _Atomic(void *) lookup_pointer;
static _Atomic(uint64_t) binding_overflows, resolution_failures;
static void *lookup(void *handle, const char *name)
{
    void *address = atomic_load(&lookup_pointer);
    if (!address) {
        address = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        if (!address)
            address = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        atomic_store(&lookup_pointer, address);
    }
    void *(*function)(void *, const char *) = address;
    return function ? function(handle, name) : NULL;
}
#ifdef MAINSTREAM_PERF_GST_POOL
static void pool_record(struct PoolCount *count, GstFlowReturn status, gboolean dontwait,
                        uint64_t elapsed)
{
    count->calls++;
    count->dontwait += dontwait;
    count->success += status == GST_FLOW_OK;
    count->empty_misses += dontwait && status == GST_FLOW_EOS;
    count->flushing += status == GST_FLOW_FLUSHING;
    count->other += status != GST_FLOW_OK && !(dontwait && status == GST_FLOW_EOS) &&
                    status != GST_FLOW_FLUSHING;
    count->elapsed_ns += elapsed;
    if (elapsed > count->max_elapsed_ns)
        count->max_elapsed_ns = elapsed;
}
/* Public ELF calls only. All outcomes are forwarded unchanged, including
 * exhausted DONTWAIT pools and inactive/flushing pools. */
GstFlowReturn gst_buffer_pool_acquire_buffer(GstBufferPool *pool, GstBuffer **buffer,
                                             GstBufferPoolAcquireParams *params)
{
    void *address = atomic_load(&pool_acquire_pointer);
    if (!address) {
        address = lookup(RTLD_NEXT, "gst_buffer_pool_acquire_buffer");
        atomic_store(&pool_acquire_pointer, address);
    }
    GstFlowReturn (*function)(GstBufferPool *, GstBuffer **, GstBufferPoolAcquireParams *) =
        address;
    if (!function) {
        atomic_fetch_add(&resolution_failures, 1);
        fputs("resource observer: unresolved gst_buffer_pool_acquire_buffer\n", stderr);
        abort();
    }
    if (!atomic_load(&enabled))
        return function(pool, buffer, params);
    gboolean dontwait = params && (params->flags & GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT);
    struct timespec begin, end;
    clock_gettime(CLOCK_MONOTONIC, &begin);
    GstFlowReturn status = function(pool, buffer, params);
    clock_gettime(CLOCK_MONOTONIC, &end);
    uint64_t elapsed =
        (uint64_t)((end.tv_sec - begin.tv_sec) * INT64_C(1000000000) + end.tv_nsec - begin.tv_nsec);
    enum CallerKind origin = caller_kind(__builtin_return_address(0));
    pthread_mutex_lock(&pool_lock);
    pool_record(&pool_counts, status, dontwait, elapsed);
    pool_record(&pool_origins[origin], status, dontwait, elapsed);
    pthread_mutex_unlock(&pool_lock);
    return status;
}
#endif
static int ours(struct Hook *hook, void *address)
{
    for (unsigned i = 0; i < 8; i++)
        if (address == hook->replacement[i])
            return 1;
    return 0;
}
static void *resolve_nested_alias(struct Hook *hook, unsigned group)
{
    /* A local API alias may tail-call another entry point, leaving this
     * observer as its return address. The outer API still supplies its scope. */
    Dl_info info;
    void *origin = call_origin[group];
    if (!depth[group] || !origin || !dladdr(origin, &info) || !info.dli_fname)
        return NULL;
    void *module = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    void *address = module ? lookup(module, hook->name) : NULL;
    if (module)
        dlclose(module);
    return address && !ours(hook, address) ? address : NULL;
}
static void *resolve_primary(struct Hook *hook, void *caller)
{
    void *address = atomic_load(&hook->real[0]);
    if (address)
        return address;
    address = lookup(RTLD_NEXT, hook->name);
    if (address && !ours(hook, address)) {
        atomic_store(&hook->real[0], address);
        return address;
    }
    if (!caller)
        return NULL;
    for (unsigned i = 0; i < 32; i++)
        if (atomic_load(&hook->callers[i].address) == (uintptr_t)caller)
            return atomic_load(&hook->callers[i].target);
    /* RTLD_NEXT cannot see dependencies of an RTLD_LOCAL plugin. Resolve in
     * the original caller's already-loaded dependency scope instead. */
    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname)
        return NULL;
    void *module = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    address = module ? lookup(module, hook->name) : NULL;
    if (module)
        dlclose(module);
    if (!address || ours(hook, address))
        return NULL;
    for (unsigned i = 0; i < 32; i++) {
        uintptr_t unused = 0;
        if (atomic_compare_exchange_strong(&hook->callers[i].address, &unused, 1)) {
            atomic_store(&hook->callers[i].target, address);
            atomic_store(&hook->callers[i].address, (uintptr_t)caller);
            return address;
        }
    }
    atomic_fetch_add(&binding_overflows, 1);
    return address;
}
/* Opaque release callbacks can be invoked by code outside the allocating
 * local module's dependency scope. Keep the allocation's actual API origin. */
static void *resolve_owned_release(struct Hook *hook, unsigned group, const void *pointer)
{
    void *origin = NULL;
    unsigned bucket = hash_key(group, 0, (uintptr_t)pointer);
    pthread_mutex_lock(&registry_lock);
    for (unsigned index = buckets[bucket]; index; index = slots[index - 1].next) {
        struct Slot *slot = &slots[index - 1];
        if (slot->key == (uintptr_t)pointer && slot->owner == 0 && group_of(slot->kind) == group) {
            origin = slot->origin;
            break;
        }
    }
    pthread_mutex_unlock(&registry_lock);
    Dl_info info;
    if (!origin || !dladdr(origin, &info) || !info.dli_fname)
        return NULL;
    void *module = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
    void *address = module ? lookup(module, hook->name) : NULL;
    if (module)
        dlclose(module);
    return address && !ours(hook, address) ? address : NULL;
}
#if !defined(MAINSTREAM_PERF_NO_SURFACE) && !defined(MAINSTREAM_PERF_SURFACE_CREATE)
/* NvBufSurfaceDestroy releases through the surface's own owner callback
 * (src/libs/surface/nvbufsurface.c: owner_destroy), so every loaded definition
 * forwards to the right one. That covers a destroy with no allocation record
 * (NvBufSurfaceImport, or the last of several references after the first
 * release) called from outside the owner's scope, e.g. a GStreamer qdata free
 * callback that tail-calls it from GLib. */
struct LoadedNames {
    char *names[512];
    unsigned count;
};
static int collect_loaded(struct dl_phdr_info *info, size_t size, void *data)
{
    struct LoadedNames *loaded = data;
    (void)size;
    if (!info->dlpi_name || !info->dlpi_name[0] || loaded->count == 512)
        return 0;
    char *name = strdup(info->dlpi_name);
    if (name)
        loaded->names[loaded->count++] = name;
    return 0;
}
static _Atomic(void *) owner_dispatch_pointer;
static void *resolve_owner_dispatch(struct Hook *hook, unsigned index)
{
    if (index != IDX_NvBufSurfaceDestroy)
        return NULL;
    void *address = atomic_load(&owner_dispatch_pointer);
    if (address)
        return address;
    /* dlopen is not called under dl_iterate_phdr's loader lock. */
    struct LoadedNames loaded = {{NULL}, 0};
    dl_iterate_phdr(collect_loaded, &loaded);
    for (unsigned i = 0; i < loaded.count; i++) {
        void *module = address ? NULL : dlopen(loaded.names[i], RTLD_NOW | RTLD_NOLOAD);
        void *candidate = module ? lookup(module, hook->name) : NULL;
        if (module)
            dlclose(module);
        if (candidate && !ours(hook, candidate))
            address = candidate;
        free(loaded.names[i]);
    }
    if (address)
        atomic_store(&owner_dispatch_pointer, address);
    return address;
}
#else
static void *resolve_owner_dispatch(struct Hook *hook, unsigned index)
{
    (void)hook, (void)index;
    return NULL;
}
#endif
static int pointer_release(unsigned hook)
{
    switch (hook) {
        case IDX_hipFree:
        case IDX_hipFreeAsync:
        case IDX_hipHostFree:
        case IDX_hipFreeHost:
        case IDX_hipEventDestroy:
        case IDX_hipStreamDestroy:
        case IDX_hipGraphDestroy:
        case IDX_hipGraphExecDestroy:
        case IDX_hipDestroyExternalMemory:
#if !defined(MAINSTREAM_PERF_NO_SURFACE) && !defined(MAINSTREAM_PERF_SURFACE_CREATE)
        case IDX_NvBufSurfaceDestroy:
#endif
        case IDX_hipHostUnregister:
            return 1;
        default:
            return 0;
    }
}
static void prepare_release(struct PendingRelease *pending, unsigned hook, unsigned group,
                            uintptr_t first, uintptr_t second, intptr_t third)
{
    if (pointer_release(hook)) {
        pending->release = 1;
        if (first) {
            pending->tokens = &pending->single;
            pending->count = 1;
            detach_owner(group, 0, first, &pending->single);
        }
        return;
    }
    switch (hook) {
        case IDX_vaDestroyBuffer:
        case IDX_vaDestroyConfig:
        case IDX_vaDestroyContext:
            pending->release = 1;
            pending->tokens = &pending->single;
            pending->count = 1;
            detach_owner(group, first, (uintptr_t)(unsigned)second + 1, &pending->single);
            return;
        case IDX_vaDestroySurfaces: {
            pending->release = 1;
            if (third <= 0)
                return;
            if (!second || third > SLOT_COUNT) {
                pending->failed = 1;
                return;
            }
            pending->tokens = calloc((size_t)third, sizeof(*pending->tokens));
            if (!pending->tokens) {
                pending->failed = 1;
                return;
            }
            pending->heap = 1;
            pending->count = (unsigned)third;
            const unsigned *ids = (const unsigned *)second;
            for (unsigned i = 0; i < pending->count; ++i)
                detach_owner(group, first, (uintptr_t)ids[i] + 1, &pending->tokens[i]);
            return;
        }
        default:
            return;
    }
}
#define FIRST_ARGUMENT(first, ...) ((const void *)(first))
#define VALUE_FIRST(a, ...) (a)
#define VALUE_SECOND(a, b, ...) (b)
#define VALUE_THIRD(a, b, c, ...) (c)
#define CAPTURE_VALUES(...)                                                                        \
    (uintptr_t)VALUE_FIRST(__VA_ARGS__, 0, 0), (uintptr_t)VALUE_SECOND(__VA_ARGS__, 0, 0),         \
        (intptr_t)VALUE_THIRD(__VA_ARGS__, 0, 0)
void *dlsym(void *handle, const char *name)
{
    void *address = lookup(handle, name);
    if (!address)
        return NULL;
    for (unsigned i = 0; i < HOOK_COUNT; i++) {
        struct Hook *hook = &hooks[i];
        if (strcmp(name, hook->name))
            continue;
        void *primary = resolve_primary(hook, NULL);
        if (ours(hook, address))
            return primary ? hook->replacement[0] : NULL;
        if (address == primary)
            return hook->replacement[0];
        for (unsigned slot = 1; slot < 8; slot++) {
            void *target = atomic_load(&hook->real[slot]);
            if (target == address)
                return hook->replacement[slot];
            if (!target && atomic_compare_exchange_strong(&hook->real[slot], &target, address))
                return hook->replacement[slot];
            if (target == address)
                return hook->replacement[slot];
        }
        atomic_fetch_add(&binding_overflows, 1);
        return address; /* Preserve behavior, report incomplete observation. */
    }
    return address;
}
#define BODY(name, slot, params, args, group, action)                                              \
    {                                                                                              \
        void *address = slot == 0                                                                  \
                            ? resolve_primary(&hooks[IDX_##name], __builtin_return_address(0))     \
                            : atomic_load(&hooks[IDX_##name].real[slot]);                          \
        if (!address && slot == 0)                                                                 \
            address = resolve_nested_alias(&hooks[IDX_##name], group);                             \
        if (!address && slot == 0 && pointer_release(IDX_##name))                                  \
            address = resolve_owned_release(&hooks[IDX_##name], group, FIRST_ARGUMENT args);       \
        if (!address && slot == 0)                                                                 \
            address = resolve_owner_dispatch(&hooks[IDX_##name], IDX_##name);                      \
        int(*function) params = address;                                                           \
        if (!function) {                                                                           \
            atomic_fetch_add(&resolution_failures, 1);                                             \
            fprintf(stderr, "resource observer: unresolved %s; stopping diagnostic\n", #name);     \
            abort();                                                                               \
        }                                                                                          \
        void *previous_origin = call_origin[group];                                                \
        call_origin[group] = address;                                                              \
        int outer = depth[group]++ == 0;                                                           \
        int observing = outer && atomic_load(&enabled);                                            \
        struct PendingRelease pending = {0};                                                       \
        if (observing)                                                                             \
            prepare_release(&pending, IDX_##name, group, CAPTURE_VALUES args);                     \
        int status = function args;                                                                \
        depth[group]--;                                                                            \
        if (observing) {                                                                           \
            if (pending.release)                                                                   \
                finish_release(&pending, status == 0);                                             \
            else if (status == 0) {                                                                \
                action;                                                                            \
            }                                                                                      \
        }                                                                                          \
        call_origin[group] = previous_origin;                                                      \
        return status;                                                                             \
    }
#define DEFINE(name, params, args, group, action)                                                  \
    int name params BODY(name, 0, params, args, group,                                             \
                         action) static int observed_##name##_1 params                             \
        BODY(name, 1, params, args, group, action) static int observed_##name##_2 params BODY(     \
            name, 2, params, args, group, action) static int observed_##name##_3 params            \
            BODY(name, 3, params, args, group, action) static int observed_##name##_4 params BODY( \
                name, 4, params, args, group, action) static int observed_##name##_5 params        \
                BODY(name, 5, params, args, group, action) static int observed_##name##_6 params   \
                    BODY(name, 6, params, args, group,                                             \
                         action) static int observed_##name##_7 params BODY(name, 7, params, args, \
                                                                            group, action)
HOOKS(DEFINE)

static FILE *output;
static pthread_t sampler;
static pthread_mutex_t wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake;
static int stopped;
#ifdef MAINSTREAM_PERF_GST_POOL
static void emit_pool(const char *name, const struct PoolCount *count)
{
    fprintf(output,
            ",\"%s\":{\"calls\":%llu,\"success\":%llu,\"empty_misses\":%llu,\"dontwait\":%llu,"
            "\"flushing\":%llu,\"other\":%llu,\"elapsed_ns\":%llu,\"max_elapsed_ns\":%llu}",
            name, (unsigned long long)count->calls, (unsigned long long)count->success,
            (unsigned long long)count->empty_misses, (unsigned long long)count->dontwait,
            (unsigned long long)count->flushing, (unsigned long long)count->other,
            (unsigned long long)count->elapsed_ns, (unsigned long long)count->max_elapsed_ns);
}
#endif
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
static void emit_process_maps(FILE *stream)
{
    /* Resolve only mappings here, never inspect mapped library contents. Do
     * this outside registry_lock to avoid lock inversion with the loader. */
    FILE *maps = fopen("/proc/self/maps", "re");
    fputs("\"process_maps\":[", stream);
    char line[8192];
    unsigned emitted = 0;
    while (maps && fgets(line, sizeof(line), maps)) {
        fprintf(stream, "%s\"", emitted++ ? "," : "");
        for (const unsigned char *p = (const unsigned char *)line; *p; p++) {
            if (*p == '"' || *p == '\\')
                fprintf(stream, "\\%c", *p);
            else if (*p < 32)
                fprintf(stream, "\\u%04x", *p);
            else
                fputc(*p, stream);
        }
        fputc('"', stream);
    }
    int complete = maps && !ferror(maps);
    if (maps)
        fclose(maps);
    fprintf(stream, "],\"process_maps_complete\":%s,", complete ? "true" : "false");
}

static void emit_device_allocation(const struct Slot *slot, const char *state, unsigned *emitted)
{
    fprintf(output,
            "%s{\"address\":\"0x%llx\",\"allocation_id\":%llu,\"state\":\"%s\","
            "\"bytes\":%llu,\"stack\":[",
            (*emitted)++ ? "," : "", (unsigned long long)slot->key,
            (unsigned long long)slot->allocation_id, state, (unsigned long long)slot->units);
    for (unsigned frame = 0; frame < slot->stack_depth; frame++)
        fprintf(output, "%s\"0x%llx\"", frame ? "," : "",
                (unsigned long long)(uintptr_t)slot->stack[frame]);
    fputs("]}", output);
}
#endif
static void emit(int final)
{
    struct mallinfo2 heap = mallinfo2();
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    fprintf(output, "{\"pid\":%ld,\"monotonic_us\":%llu,", (long)getpid(),
            (unsigned long long)now.tv_sec * 1000000 + now.tv_nsec / 1000);
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    emit_process_maps(output);
#endif
    pthread_mutex_lock(&registry_lock);
    fprintf(output,
            "\"final\":%s,\"overflows\":%llu,\"untracked_"
            "releases\":%llu,"
            "\"surface_observation\":%s,\"counts\":{",
            final ? "true" : "false", (unsigned long long)overflows,
            (unsigned long long)untracked_releases, SURFACE_OBSERVATION);
    for (unsigned i = 0; i < KIND_COUNT; i++) {
        struct Count *c = &counts[i];
        fprintf(
            output, "%s\"%s\":{\"created\":%llu,\"released\":%llu,\"live\":%llu,\"units\":%llu}",
            i ? "," : "", names[i], (unsigned long long)c->created, (unsigned long long)c->released,
            (unsigned long long)c->live, (unsigned long long)c->units);
    }
    fputs("},\"untracked_release_groups\":{", output);
    for (unsigned i = 0; i < KIND_COUNT; ++i)
        fprintf(output, "%s\"%s\":%llu", i ? "," : "", names[i],
                (unsigned long long)untracked_release_groups[i]);
    fprintf(output,
            "},\"copies\":{\"sync_calls\":%llu,\"async_calls\":%llu,\"h2h_bytes\":%llu,"
            "\"h2d_bytes\":%llu,\"d2h_bytes\":%llu,\"d2d_bytes\":%llu,"
            "\"default_bytes\":%llu,\"unknown_bytes\":%llu}",
            (unsigned long long)copy_calls[0], (unsigned long long)copy_calls[1],
            (unsigned long long)copy_bytes[0], (unsigned long long)copy_bytes[1],
            (unsigned long long)copy_bytes[2], (unsigned long long)copy_bytes[3],
            (unsigned long long)copy_bytes[4], (unsigned long long)copy_bytes[5]);
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    fputs(",\"device_allocations\":[", output);
    unsigned emitted = 0;
    /* Walk active and pending-release generations, never the free list. A
     * backend can reuse an address before a release wrapper returns; IDs keep
     * those generations distinct until the original counters retire them. */
    for (unsigned bucket = 0; bucket < BUCKET_COUNT; bucket++) {
        for (unsigned index = buckets[bucket]; index; index = slots[index - 1].next) {
            const struct Slot *slot = &slots[index - 1];
            if (slot->kind != DEVICE)
                continue;
            emit_device_allocation(slot, "active", &emitted);
        }
    }
    for (const struct ReleaseToken *token = pending_device_releases; token;
         token = token->pending_next)
        emit_device_allocation(&token->slot, "releasing", &emitted);
    fputs("]", output);
#endif
#ifdef MAINSTREAM_PERF_SURFACE_CREATE
    uint64_t successes = 0, batches = 0;
    for (unsigned i = 0; i < CALLER_COUNT; i++) {
        successes += surface_creations.success[i];
        batches += surface_creations.slots[i];
    }
    fprintf(output,
            ",\"surface_creation_observation\":true,\"surface_creations\":{\"success\":%llu,"
            "\"slots\":%llu,\"mux_success\":%llu,\"mux_slots\":%llu,\"other_success\":%llu,"
            "\"other_slots\":%llu,\"unknown_success\":%llu,\"unknown_slots\":%llu,\"null_outputs\":"
            "%llu}",
            (unsigned long long)successes, (unsigned long long)batches,
            (unsigned long long)surface_creations.success[CALLER_MUX],
            (unsigned long long)surface_creations.slots[CALLER_MUX],
            (unsigned long long)surface_creations.success[CALLER_OTHER],
            (unsigned long long)surface_creations.slots[CALLER_OTHER],
            (unsigned long long)surface_creations.success[CALLER_UNKNOWN],
            (unsigned long long)surface_creations.slots[CALLER_UNKNOWN],
            (unsigned long long)surface_creations.null_outputs);
#else
    fputs(",\"surface_creation_observation\":false,\"surface_creations\":null", output);
#endif
#ifdef MAINSTREAM_PERF_GST_POOL
    pthread_mutex_lock(&pool_lock);
    fputs(",\"gst_pool_observation\":true,\"gst_pool_origin_observation\":true", output);
    emit_pool("gst_pool", &pool_counts);
    emit_pool("gst_pool_mux", &pool_origins[CALLER_MUX]);
    emit_pool("gst_pool_other", &pool_origins[CALLER_OTHER]);
    emit_pool("gst_pool_unknown", &pool_origins[CALLER_UNKNOWN]);
    pthread_mutex_unlock(&pool_lock);
#else
    fputs(",\"gst_pool_observation\":false,\"gst_pool_origin_observation\":false,\"gst_pool\":null",
          output);
#endif
    fprintf(output,
            ",\"binding_overflows\":%llu,\"resolution_failures\":%llu,"
            "\"glibc_heap\":{\"arena_bytes\":%zu,\"in_use_bytes\":%zu,"
            "\"free_bytes\":%zu,\"mmap_bytes\":%zu}}\n",
            (unsigned long long)atomic_load(&binding_overflows),
            (unsigned long long)atomic_load(&resolution_failures), heap.arena, heap.uordblks,
            heap.fordblks, heap.hblkhd);
    fflush(output);
    pthread_mutex_unlock(&registry_lock);
}
static void *sample(void *unused)
{
    (void)unused;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
#endif
    pthread_mutex_lock(&wake_lock);
    while (!stopped) {
        pthread_mutex_unlock(&wake_lock);
        emit(0);
        pthread_mutex_lock(&wake_lock);
#ifndef MAINSTREAM_PERF_ALLOCATION_STACKS
        struct timespec next;
        clock_gettime(CLOCK_MONOTONIC, &next);
#endif
        next.tv_sec++;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
        /* Large snapshots must not add their write cost to every period.
         * Keep absolute deadlines; skip missed ticks rather than inventing
         * catch-up samples when an emission itself takes over a second. */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        while (next.tv_sec < now.tv_sec ||
               (next.tv_sec == now.tv_sec && next.tv_nsec <= now.tv_nsec))
            next.tv_sec++;
        int status = 0;
        while (!stopped && status == 0)
            status = pthread_cond_timedwait(&wake, &wake_lock, &next);
#else
        if (!stopped)
            pthread_cond_timedwait(&wake, &wake_lock, &next);
#endif
    }
    pthread_mutex_unlock(&wake_lock);
    return NULL;
}
__attribute__((constructor)) static void start(void)
{
    const char *path = getenv("MAINSTREAM_PERF_RESOURCES");
    if (!path || !*path)
        return;
#ifdef MAINSTREAM_PERF_ALLOCATION_STACKS
    /* Force libgcc's lazy unwinder initialization before measurement begins. */
    void *warm_stack[ALLOCATION_STACK_DEPTH];
    (void)backtrace(warm_stack, ALLOCATION_STACK_DEPTH);
#endif
    char *expanded = NULL;
    const char *marker = strstr(path, "%p");
    if (marker) {
        size_t prefix = (size_t)(marker - path), size = strlen(path) + 32;
        expanded = malloc(size);
        if (!expanded) {
            fputs("resource observer: cannot allocate scoped path\n", stderr);
            return;
        }
        memcpy(expanded, path, prefix);
        snprintf(expanded + prefix, size - prefix, "%ld%s", (long)getpid(), marker + 2);
        path = expanded;
    }
    output = fopen(path, "we");
    free(expanded);
    if (!output) {
        fputs("resource observer: cannot open output\n", stderr);
        return;
    }
    for (unsigned i = 0; i < SLOT_COUNT; i++)
        slots[i].next = i + 2;
    slots[SLOT_COUNT - 1].next = 0;
    free_head = 1;
    pthread_condattr_t attributes;
    pthread_condattr_init(&attributes);
    pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    pthread_cond_init(&wake, &attributes);
    pthread_condattr_destroy(&attributes);
    atomic_store(&enabled, 1);
    if (pthread_create(&sampler, NULL, sample, NULL)) {
        atomic_store(&enabled, 0);
        fclose(output);
        output = NULL;
    }
}
__attribute__((destructor)) static void finish(void)
{
    if (!output)
        return;
    pthread_mutex_lock(&wake_lock);
    stopped = 1;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&wake_lock);
    pthread_join(sampler, NULL);
    atomic_store(&enabled, 0);
    emit(1);
    fclose(output);
    pthread_cond_destroy(&wake);
}
