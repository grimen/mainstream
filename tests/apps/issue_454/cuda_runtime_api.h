#pragma once
/* Test include so the unmodified app can call cudaGetDevice*. */
typedef int cudaError_t;
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);
