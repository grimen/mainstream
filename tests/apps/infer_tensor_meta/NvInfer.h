// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// Declaration-only compatibility types referenced by the open nvdsinfer_custom_impl.h.
// No TensorRT implementation is provided or loaded.
#pragma once
namespace nvinfer1 {
class INetworkDefinition;
class IBuilder;
class IBuilderConfig;
class ICudaEngine;
class IPluginFactory;
enum class DataType : int;
}  // namespace nvinfer1
