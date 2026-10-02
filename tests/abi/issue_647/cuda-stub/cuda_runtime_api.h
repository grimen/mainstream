/* Compile-only declarations for the unmodified can sample.
 * This box has no CUDA toolkit headers. The sample sources are not edited.
 * These symbols match the two calls in deepstream_can_context_priv.hpp. */
#ifndef ISSUE647_CUDA_COMPILE_STUB_H
#define ISSUE647_CUDA_COMPILE_STUB_H
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
extern "C" int cudaGetDevice(int *);
extern "C" int cudaGetDeviceProperties(struct cudaDeviceProp *, int);
#endif
