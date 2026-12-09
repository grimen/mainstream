/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Test-owned stand-in for the sample's cudaGetDevice query. integrated=0
 * selects the discrete nveglglessink path. This is not a CUDA toolkit. */
#pragma once
struct cudaDeviceProp {
    int integrated;
};
int cudaGetDevice(int *device);
int cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);
