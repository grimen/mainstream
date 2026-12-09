/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Drive the unmodified recommended.cc count loop. No GPU and no KFD. */
#include "triton/core/tritonbackend.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <vector>

namespace {

using InitFn = TRITONSERVER_Error *(*)(TRITONBACKEND_Backend *);
using ModelInitFn = TRITONSERVER_Error *(*)(TRITONBACKEND_Model *);
using InstanceInitFn = TRITONSERVER_Error *(*)(TRITONBACKEND_ModelInstance *);
using ExecuteFn = TRITONSERVER_Error *(*)(TRITONBACKEND_ModelInstance *, TRITONBACKEND_Request **,
                                         uint32_t);

int fail(const char *message)
{
    fprintf(stderr, "FAIL: %s\n", message);
    return 1;
}

int run_batch(ExecuteFn execute_fn, TRITONBACKEND_ModelInstance *instance, const unsigned *streams,
             int count, const int *want)
{
    std::vector<TRITONBACKEND_Request> storage(static_cast<size_t>(count));
    std::vector<TRITONBACKEND_Request *> requests(static_cast<size_t>(count));
    for (int i = 0; i < count; i++) {
        storage[static_cast<size_t>(i)].input_name = "INPUT";
        storage[static_cast<size_t>(i)].input_i32 = {static_cast<int32_t>(streams[i])};
        storage[static_cast<size_t>(i)].batch_size = 1;
        storage[static_cast<size_t>(i)].memory_type = TRITONSERVER_MEMORY_CPU;
        storage[static_cast<size_t>(i)].memory_type_id = 0;
        requests[static_cast<size_t>(i)] = &storage[static_cast<size_t>(i)];
    }
    TRITONSERVER_Error *error = execute_fn(instance, requests.data(), static_cast<uint32_t>(count));
    if (error)
        return fail("ModelInstanceExecute returned an error");
    for (int i = 0; i < count; i++) {
        const std::vector<int32_t> &out = storage[static_cast<size_t>(i)].output_i32;
        if (out.size() != 1 || out[0] != want[i]) {
            fprintf(stderr, "FAIL: stream %u count %d want %d\n", streams[i],
                    out.empty() ? -1 : out[0], want[i]);
            return 1;
        }
        printf("count stream=%u value=%d\n", streams[i], out[0]);
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
        return fail("usage: triton_ensemble_backend_counts <backend.so>");
    void *so = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!so)
        return fail(dlerror());
    auto initialize = reinterpret_cast<InitFn>(dlsym(so, "TRITONBACKEND_Initialize"));
    auto model_initialize = reinterpret_cast<ModelInitFn>(dlsym(so, "TRITONBACKEND_ModelInitialize"));
    auto instance_initialize =
        reinterpret_cast<InstanceInitFn>(dlsym(so, "TRITONBACKEND_ModelInstanceInitialize"));
    auto execute_fn = reinterpret_cast<ExecuteFn>(dlsym(so, "TRITONBACKEND_ModelInstanceExecute"));
    if (!initialize || !model_initialize || !instance_initialize || !execute_fn)
        return fail("backend is missing TRITONBACKEND entry points");

    TRITONBACKEND_Backend backend;
    backend.name = "recommended";
    backend.config_json = "{}";
    TRITONBACKEND_Model model;
    model.backend = &backend;
    model.name = "deepstream_triton_custom_cpp_backend";
    model.config_json =
        "{\"name\":\"deepstream_triton_custom_cpp_backend\",\"max_batch_size\":16,"
        "\"input\":[{\"name\":\"INPUT\",\"data_type\":\"TYPE_INT32\",\"dims\":[1]}],"
        "\"output\":[{\"name\":\"OUTPUT\",\"data_type\":\"TYPE_INT32\",\"dims\":[1]}]}";
    TRITONBACKEND_ModelInstance instance;
    instance.model = &model;
    instance.name = "recommended0";
    TRITONSERVER_Error *error = initialize(&backend);
    if (!error)
        error = model_initialize(&model);
    if (!error)
        error = instance_initialize(&instance);
    if (error)
        return fail("backend init failed");

    const unsigned streams[] = {0, 1, 2, 3};
    const int first[] = {1, 1, 1, 1};
    const int second[] = {2, 2, 2, 2};
    const unsigned same[] = {0, 0};
    const int end_count[] = {4, 4};
    if (run_batch(execute_fn, &instance, streams, 4, first) ||
        run_batch(execute_fn, &instance, streams, 4, second) ||
        run_batch(execute_fn, &instance, same, 2, end_count))
        return 1;
    printf("PASS: unmodified backend counts streams 0,1,2,3 independently\n");
    return 0;
}
