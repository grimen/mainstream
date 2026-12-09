/* SPDX-License-Identifier: Apache-2.0 */
/* Each child verifies a fresh process configuration snapshot, including false. */
#include <gst/gst.h>
#include "nvdsmeta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include <assert.h>
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
static const char *names[] = {"NVDS_ENABLE_LATENCY_MEASUREMENT",
                              "NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT",
                              "NVDS_LATENCY_MEASUREMENT_SILENT"};
static void configure(unsigned mask)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (mask & (1u << i))
            assert(g_setenv(names[i], "1", TRUE));
        else
            g_unsetenv(names[i]);
    }
}
static void check(unsigned mask)
{
    assert(!!nvds_get_enable_latency_measurement() == !!(mask & 1));
    assert(!!nvds_get_enable_per_component_latency_measurement() == !!(mask & 2));
    assert(!!nvds_get_latency_measurement_silent() == !!(mask & 4));
}
static void *reader(void *data)
{
    unsigned mask = *(unsigned *)data;
    for (unsigned i = 0; i < 1000; ++i)
        check(mask);
    return NULL;
}
int main(void)
{
    const unsigned masks[] = {0, 5, 2, 7};
    for (unsigned c = 0; c < 4; ++c) {
        pid_t child = fork();
        assert(child >= 0);
        if (!child) {
            unsigned mask = masks[c];
            configure(mask);
            pthread_t threads[16];
            for (unsigned i = 0; i < 16; ++i)
                assert(!pthread_create(threads + i, NULL, reader, &mask));
            for (unsigned i = 0; i < 16; ++i)
                assert(!pthread_join(threads[i], NULL));
            configure(mask ^ 7u);
            check(mask);
            _exit(0);
        }
        int status;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
}
