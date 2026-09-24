/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Shared constants + call record for the #326 custom-parser contract
 * fixture (nvinfer_test_parse_contract.cpp). Plain C so the C test reads it.
 */
#ifndef NVINFER_TEST_PARSE_CONTRACT_H
#define NVINFER_TEST_PARSE_CONTRACT_H

#define NVINFER_TEST_REC_MAX_LAYERS 4

/* Box in network-input pixels returned by NvDsInferParseCustomNetBox. */
#define NVINFER_TEST_NETBOX_CLASS 2u
#define NVINFER_TEST_NETBOX_LEFT 10.f
#define NVINFER_TEST_NETBOX_TOP 40.f
#define NVINFER_TEST_NETBOX_WIDTH 30.f
#define NVINFER_TEST_NETBOX_HEIGHT 40.f

#define NVINFER_TEST_MIX_KEEP_CLASS 3u
#define NVINFER_TEST_MIX_OOR_CLASS 80u
#define NVINFER_TEST_MIX_OBB_CLASS 5u
#define NVINFER_TEST_MIX_OBB_RAD 0.52359878f /* pi/6 = 30 degrees */
#define NVINFER_TEST_MIX_NEG_CLASS 6u

typedef struct {
    unsigned num_dims;
    unsigned d[8];
    unsigned num_elements;
    int is_input;
    int data_type;
    float first;
    char name[64];
} NvInferTestParseLayer;

typedef struct {
    int calls;
    int n_layers;
    NvInferTestParseLayer layers[NVINFER_TEST_REC_MAX_LAYERS];
    unsigned net_w, net_h, net_c;
    unsigned num_classes;
    unsigned n_pre;
    float pre0;
} NvInferTestParseRecord;

#endif
