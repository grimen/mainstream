#ifndef MAINSTREAM_TRITON_ENSEMBLE_BACKEND_MODEL_H
#define MAINSTREAM_TRITON_ENSEMBLE_BACKEND_MODEL_H

#include "triton/backend/backend_common.h"

namespace triton { namespace backend {

class BackendModel {
  public:
    explicit BackendModel(TRITONBACKEND_Model *triton_model);
    virtual ~BackendModel() = default;

    common::TritonJson::Value &ModelConfig();
    TRITONSERVER_Error *SupportsFirstDimBatching(bool *supports);
    TRITONSERVER_MemoryManager *TritonMemoryManager();
    const std::string &Name() const { return name_; }

  private:
    std::string name_;
    int64_t max_batch_size_;
    common::TritonJson::Value config_;
};

}}  // namespace triton::backend

#endif
