/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Declarations only for compiling unchanged sample; never linked or executed.
 */
#ifndef ROI_PREPROCESS_CUDA_RUNTIME_API_H
#define ROI_PREPROCESS_CUDA_RUNTIME_API_H
struct cudaDeviceProp {
    int integrated;
};
int cudaGetDevice(int *device);
int cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device);
#endif
