// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// Declaration-only types so nvdsinfer_custom_impl.h compiles without TensorRT.
#pragma once
namespace nvinfer1 {
class INetworkDefinition;
class IBuilder;
class IBuilderConfig;
class ICudaEngine;
class IPluginFactory;
enum class DataType : int;
}
