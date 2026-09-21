/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract for the nvinfer IPlugin stand-in fixture (issue #190).
 * Derived from includes/nvdsinfer_custom_impl.h
 * NvDsInferPluginFactoryRuntimeGet / NvDsInferInitializeInputLayers and
 * nvinfer-config-keys.txt custom-lib-path BEFORE the engine caller existed.
 *
 * TensorRT IPluginFactory cannot exist here. The fixture exports the same
 * Get symbol with a HIP plugin vtable, plus NvDsInferHipPluginEnqueue.
 * Infer must invoke enqueue (hits >= 1). Named MGX op: nvinfer_iplugin.
 */
#ifndef NVINFER_TEST_PLUGIN_EXPECT_H
#define NVINFER_TEST_PLUGIN_EXPECT_H

#define NVINFER_TEST_PLUGIN_GET_NAME "NvDsInferPluginFactoryRuntimeGet"
#define NVINFER_TEST_PLUGIN_DESTROY_NAME "NvDsInferPluginFactoryRuntimeDestroy"
#define NVINFER_TEST_PLUGIN_ENQUEUE_NAME "NvDsInferHipPluginEnqueue"
#define NVINFER_TEST_PLUGIN_INIT_NAME "NvDsInferInitializeInputLayers"
#define NVINFER_TEST_PLUGIN_OP_NAME "nvinfer_iplugin"
#define NVINFER_TEST_PLUGIN_ENQUEUE_HITS_NAME "nvinfer_test_plugin_enqueue_hits"
#define NVINFER_TEST_PLUGIN_MGX_HITS_NAME "nvinfer_test_plugin_mgx_hits"
#define NVINFER_TEST_PLUGIN_INIT_HITS_NAME "nvinfer_test_plugin_init_hits"
#define NVINFER_TEST_PLUGIN_RESET_NAME "nvinfer_test_plugin_reset_hits"

#endif
