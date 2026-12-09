#ifndef MAINSTREAM_TRITON_ENSEMBLE_BACKEND_MODEL_INSTANCE_H
#define MAINSTREAM_TRITON_ENSEMBLE_BACKEND_MODEL_INSTANCE_H

#include "triton/backend/backend_model.h"

namespace triton { namespace backend {

class BackendModelInstance {
  public:
    BackendModelInstance(BackendModel *model, TRITONBACKEND_ModelInstance *instance);
    virtual ~BackendModelInstance() = default;
    TRITONBACKEND_ModelInstance *TritonModelInstance() { return instance_; }

  private:
    TRITONBACKEND_ModelInstance *instance_;
};

}}  // namespace triton::backend

#endif
