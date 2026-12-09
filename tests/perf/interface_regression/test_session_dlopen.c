/* SPDX-License-Identifier: Apache-2.0 */
/* Load after threads exist; configurations must remain local to each caller. */
#include "nvbufsurftransform.h"
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
static NvBufSurfTransform_Error (*set_session)(NvBufSurfTransformConfigParams *);
static NvBufSurfTransform_Error (*get_session)(NvBufSurfTransformConfigParams *);
static NvBufSurfTransform_Error (*reset_session)(void);
static pthread_barrier_t started, configured;
static atomic_int loaded;
static void *worker(void *data)
{
    intptr_t id = (intptr_t)data;
    pthread_barrier_wait(&started);
    while (!atomic_load_explicit(&loaded, memory_order_acquire)) {
    }
    NvBufSurfTransformConfigParams mine = {.compute_mode = NvBufSurfTransformCompute_GPU,
                                           .gpu_id = (int)id,
                                           .cuda_stream = (void *)id};
    assert(!set_session(&mine));
    pthread_barrier_wait(&configured);
    NvBufSurfTransformConfigParams actual;
    assert(!get_session(&actual));
    assert(actual.gpu_id == mine.gpu_id && actual.cuda_stream == mine.cuda_stream);
    assert(!reset_session());
    assert(!get_session(&actual));
    assert(actual.compute_mode == NvBufSurfTransformCompute_Default && !actual.gpu_id &&
           !actual.cuda_stream);
    return NULL;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    for (unsigned round = 0; round < 8; ++round) {
        pthread_t threads[8];
        atomic_store(&loaded, 0);
        assert(!pthread_barrier_init(&started, NULL, 9));
        assert(!pthread_barrier_init(&configured, NULL, 8));
        for (intptr_t i = 0; i < 8; ++i)
            assert(!pthread_create(&threads[i], NULL, worker, (void *)(i + 1)));
        pthread_barrier_wait(&started);
        void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        assert(library);
        set_session = dlsym(library, "NvBufSurfTransformSetSessionParams");
        get_session = dlsym(library, "NvBufSurfTransformGetSessionParams");
        reset_session = dlsym(library, "NvBufSurfTransformSetDefaultSession");
        assert(set_session && get_session && reset_session);
        atomic_store_explicit(&loaded, 1, memory_order_release);
        for (unsigned i = 0; i < 8; ++i)
            assert(!pthread_join(threads[i], NULL));
        assert(!dlclose(library));
        pthread_barrier_destroy(&started);
        pthread_barrier_destroy(&configured);
    }
}
