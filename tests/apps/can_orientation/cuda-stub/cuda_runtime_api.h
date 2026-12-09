// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#ifndef CAN_ORIENTATION_CUDA_COMPILE_STUB_H
#define CAN_ORIENTATION_CUDA_COMPILE_STUB_H
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
extern "C" int cudaGetDevice(int *);
extern "C" int cudaGetDeviceProperties(cudaDeviceProp *, int);
#endif
