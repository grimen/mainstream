/* Declarations-only CPU compile shim; never a TensorRT or device runtime. */
#ifndef ISSUE_460_NVINFER_DECLARATIONS_H
#define ISSUE_460_NVINFER_DECLARATIONS_H
namespace nvinfer1 {
class INetworkDefinition;
class IBuilder;
class IBuilderConfig;
class ICudaEngine;
class IPluginFactory;
enum class DataType : int;
}
#endif
