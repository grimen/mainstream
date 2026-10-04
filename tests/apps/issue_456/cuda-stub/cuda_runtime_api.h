// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#ifndef ISSUE456_CUDA_COMPILE_STUB_H
#define ISSUE456_CUDA_COMPILE_STUB_H
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
extern "C" int cudaGetDevice(int *);
extern "C" int cudaGetDeviceProperties(cudaDeviceProp *, int);
#endif
