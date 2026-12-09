/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define STACK_CAP 1024
struct frame {
    uint64_t start, children;
};
struct event {
    void *fn;
    uint64_t start, duration, self;
    long tid;
    unsigned depth;
};
static _Thread_local struct frame stack[STACK_CAP];
static _Thread_local unsigned depth;
static _Thread_local volatile sig_atomic_t busy;
/* Looked up once per thread, so a recorded span does not pay for a system call. */
static _Thread_local long thread_id;
static struct event *events;
static size_t count, capacity;
static unsigned limit;
static uint64_t dropped, overflow;
static pid_t owner;
static atomic_int enabled;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char *prefix;
static uint64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_RAW, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}
static unsigned long number(const char *key, unsigned long fallback, unsigned long max)
{
    const char *s = getenv(key);
    char *end;
    if (!s || !*s)
        return fallback;
    if (*s == '-')
        return 0;
    unsigned long n = strtoul(s, &end, 10);
    return *end || n > max ? 0 : n;
}
static void after_fork(void)
{
    atomic_store(&enabled, 0);
}
__attribute__((constructor)) static void init(void)
{
    const char *s = getenv("MAINSTREAM_TRACE_FILE");
    if (!s || !*s)
        return;
    limit = (unsigned)number("MAINSTREAM_TRACE_DEPTH", 16, 128);
    capacity = number("MAINSTREAM_TRACE_MAX_EVENTS", 1000000, 10000000);
    if (!limit || !capacity)
        return;
    prefix = strdup(s);
    events = calloc(capacity, sizeof(*events));
    if (!prefix || !events)
        return;
    pthread_atfork(NULL, NULL, after_fork);
    owner = getpid();
    atomic_store(&enabled, 1);
}
static void enter(void *fn, void *caller)
{
    (void)fn;
    (void)caller;
    if (!atomic_load_explicit(&enabled, memory_order_relaxed))
        return;
    if (depth < STACK_CAP)
        stack[depth] = (struct frame){now(), 0};
    ++depth;
}
static void leave(void *fn, void *caller)
{
    (void)caller;
    if (!atomic_load_explicit(&enabled, memory_order_relaxed) || !depth)
        return;
    --depth;
    if (depth >= STACK_CAP) {
        pthread_mutex_lock(&lock);
        ++overflow;
        pthread_mutex_unlock(&lock);
        return;
    }
    struct frame f = stack[depth];
    uint64_t duration = now() - f.start;
    if (depth)
        stack[depth - 1].children += duration;
    /* The process id is not cached: a vfork child shares this memory and skips after_fork. */
    if (depth >= limit || getpid() != owner)
        return;
    if (!thread_id)
        thread_id = syscall(SYS_gettid);
    struct event e = {fn,        f.start,
                      duration,  duration >= f.children ? duration - f.children : 0,
                      thread_id, depth + 1};
    pthread_mutex_lock(&lock);
    if (atomic_load_explicit(&enabled, memory_order_relaxed)) {
        if (count < capacity)
            events[count++] = e;
        else
            ++dropped;
    }
    pthread_mutex_unlock(&lock);
}
/* Ignore hook reentry, including a signal interrupting this thread's recorder lock. */
__attribute__((visibility("default"))) void __cyg_profile_func_enter(void *fn, void *caller)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed) || busy)
        return;
    busy = 1;
    enter(fn, caller);
    busy = 0;
}
__attribute__((visibility("default"))) void __cyg_profile_func_exit(void *fn, void *caller)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed) || busy)
        return;
    busy = 1;
    leave(fn, caller);
    busy = 0;
}
static void quoted(FILE *out, const char *s)
{
    fputc('"', out);
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fputc('\\', out);
            fputc(c, out);
        }
        else if (c < 32)
            fprintf(out, "\\u%04x", c);
        else
            fputc(c, out);
    }
    fputc('"', out);
}
__attribute__((destructor)) static void finish(void)
{
    if (!atomic_exchange(&enabled, 0) || getpid() != owner)
        return;
    pthread_mutex_lock(&lock);
    char *path = NULL;
    if (asprintf(&path, "%s.%ld.jsonl", prefix, (long)owner) < 0)
        goto done;
    FILE *out = fopen(path, "wx");
    if (!out) {
        perror("mainstream trace output");
        free(path);
        goto done;
    }
    for (size_t i = 0; i < count; ++i) {
        struct event *e = &events[i];
        Dl_info info = {0};
        dladdr(e->fn, &info);
        fprintf(
            out,
            "{\"type\":\"span\",\"pid\":%ld,\"tid\":%ld,\"depth\":%u,\"start_ns\":%llu,\"duration_"
            "ns\":%llu,\"self_ns\":%llu,\"address\":%llu,\"offset\":%llu,\"module\":",
            (long)owner, e->tid, e->depth, (unsigned long long)e->start,
            (unsigned long long)e->duration, (unsigned long long)e->self,
            (unsigned long long)(uintptr_t)e->fn,
            (unsigned long long)((uintptr_t)e->fn - (uintptr_t)info.dli_fbase));
        quoted(out, info.dli_fname ? info.dli_fname : "");
        fputs("}\n", out);
    }
    fprintf(out, "{\"type\":\"summary\",\"events\":%zu,\"dropped\":%llu,\"stack_overflow\":%llu}\n",
            count, (unsigned long long)dropped, (unsigned long long)overflow);
    if (fclose(out))
        perror("mainstream trace flush");
    free(path);
done:
    /* Writers recheck enabled under this lock before accessing event storage. */
    free(events);
    events = NULL;
    free(prefix);
    prefix = NULL;
    pthread_mutex_unlock(&lock);
}
