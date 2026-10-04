/* Declarations-only CPU syntax shim; never a TensorRT/device runtime. */
#ifndef ISSUE_464_NVINFER_DECLARATIONS_H
#define ISSUE_464_NVINFER_DECLARATIONS_H
namespace nvinfer1 {
class INetworkDefinition;
class IBuilder;
class IBuilderConfig;
class ICudaEngine;
class IPluginFactory;
enum class DataType : int;
}
#endif
