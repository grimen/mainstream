/* CPU compile-only declarations for the app. The AMD executable pairs this
 * with amd_cuda_runtime_stub.cpp. It is not a HIP runtime. */
#ifndef ACTION_RECOGNITION_3D_CUDA_DECLARATIONS_H
#define ACTION_RECOGNITION_3D_CUDA_DECLARATIONS_H
#ifdef __cplusplus
extern "C" {
#endif
struct cudaDeviceProp { int integrated; };
int cudaGetDevice(int *device);
int cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device);
#ifdef __cplusplus
}
#endif
#endif
