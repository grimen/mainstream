/* Declarations-only CPU compile shim; never a TensorRT or device runtime. */
#ifndef TRITON_YOLO_NVINFER_DECLARATIONS_H
#define TRITON_YOLO_NVINFER_DECLARATIONS_H
namespace nvinfer1 {
class INetworkDefinition;
class IBuilder;
class IBuilderConfig;
class ICudaEngine;
class IPluginFactory;
enum class DataType : int;
}
#endif
