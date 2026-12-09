/* CPU compile-only declarations for the unmodified app; never a runtime shim. */
#ifndef OPENCV_DSEXAMPLE_CUDA_DECLARATIONS_H
#define OPENCV_DSEXAMPLE_CUDA_DECLARATIONS_H
struct cudaDeviceProp { int integrated; };
int cudaGetDevice(int *device);
int cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device);
#endif
