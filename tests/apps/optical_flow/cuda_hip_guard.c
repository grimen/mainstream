#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <string.h>

typedef int cudaError_t;
struct cudaDeviceProp {
    char name[256];
    int integrated;
};

cudaError_t cudaGetDevice(int *device)
{
    int id = 0;
    if (hipGetDevice(&id) != hipSuccess)
        return 1;
    if (device)
        *device = id;
    return 0;
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    hipDeviceProp_t hip_prop;
    if (!prop || hipGetDeviceProperties(&hip_prop, device) != hipSuccess) {
        fprintf(stderr, "OPTICAL_FLOW_CUDA_FAIL: hipGetDeviceProperties\n");
        return 1;
    }
    memset(prop, 0, sizeof *prop);
    snprintf(prop->name, sizeof prop->name, "%s", hip_prop.name);
    prop->integrated = hip_prop.integrated;
    fprintf(stderr, "OPTICAL_FLOW_DEVICE: name=%s integrated=%d id=%d\n", prop->name,
            prop->integrated, device);
    return 0;
}
