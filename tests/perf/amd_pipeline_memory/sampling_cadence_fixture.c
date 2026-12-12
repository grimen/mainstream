/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t fake_ns, emit_cost_ns = 5000000;
static unsigned ticks, spurious, retry;
static int fake_clock_gettime(clockid_t clock, struct timespec *value);
static int fake_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                          const struct timespec *deadline);
static int fake_flush(FILE *stream);
#define MAINSTREAM_PERF_ALLOCATION_STACKS 1
#define clock_gettime fake_clock_gettime
#define pthread_cond_timedwait fake_timedwait
#define fflush fake_flush
#include "../ds_parity/resource_observer.c"
#undef clock_gettime
#undef pthread_cond_timedwait
#undef fflush

static int fake_clock_gettime(clockid_t clock, struct timespec *value)
{
    (void)clock;
    value->tv_sec = (time_t)(fake_ns / 1000000000);
    value->tv_nsec = (long)(fake_ns % 1000000000);
    return 0;
}
static int fake_flush(FILE *stream)
{
    fake_ns += emit_cost_ns;
    return fflush(stream);
}
static int fake_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                          const struct timespec *deadline)
{
    (void)cond;
    (void)mutex;
    uint64_t actual = (uint64_t)deadline->tv_sec * 1000000000 + deadline->tv_nsec;
    uint64_t expected = (ticks + 1) * (emit_cost_ns > 1000000000 ? 2000000000ULL : 1000000000ULL);
    if (actual != expected) {
        fprintf(stderr, "deadline drift: actual=%llu expected=%llu\n", (unsigned long long)actual,
                (unsigned long long)expected);
        abort();
    }
    if (spurious && !retry) {
        retry = 1;
        return 0;
    }
    retry = 0;
    fake_ns = actual;
    if (++ticks == 20)
        stopped = 1;
    return ETIMEDOUT;
}
int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    spurious = !strcmp(argv[1], "spurious");
    if (!strcmp(argv[1], "overrun"))
        emit_cost_ns = 1500000000;
    output = tmpfile();
    if (!output)
        return 3;
    sample(NULL);
    fclose(output);
    output = NULL;
    return ticks == 20 ? 0 : 4;
}
