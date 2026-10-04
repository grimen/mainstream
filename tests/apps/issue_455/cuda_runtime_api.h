/* CPU compile-only declarations for the unmodified app; never a runtime shim. */
#ifndef ISSUE_455_CUDA_DECLARATIONS_H
#define ISSUE_455_CUDA_DECLARATIONS_H
struct cudaDeviceProp { int integrated; };
int cudaGetDevice(int *device);
int cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device);
#endif
