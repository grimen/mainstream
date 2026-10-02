/* Compile-only declarations so the unmodified sample can be turned into
 * an object file. This header is not linked. cudaGetDevice must stay
 * undefined in the acceptance link; libgst_helper provides the stream-EOS
 * symbols and nothing else from this file. */
#ifndef ISSUE640_CUDA_DECL_H
#define ISSUE640_CUDA_DECL_H
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
int cudaGetDevice(int *);
int cudaGetDeviceProperties(struct cudaDeviceProp *, int);
#endif
