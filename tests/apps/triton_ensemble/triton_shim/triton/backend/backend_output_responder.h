#ifndef MAINSTREAM_TRITON_ENSEMBLE_BACKEND_OUTPUT_RESPONDER_H
#define MAINSTREAM_TRITON_ENSEMBLE_BACKEND_OUTPUT_RESPONDER_H

#include "triton/backend/backend_common.h"

namespace triton { namespace backend {

class BackendOutputResponder {
  public:
    BackendOutputResponder(TRITONBACKEND_Request **requests, uint32_t request_count,
                           std::vector<TRITONBACKEND_Response *> *responses,
                           TRITONSERVER_MemoryManager *manager, bool supports_first_dim_batching,
                           bool pinned_enabled, void *stream);
    TRITONSERVER_Error *ProcessTensor(const char *name, TRITONSERVER_DataType datatype,
                                      const std::vector<int64_t> &shape, const char *buffer,
                                      TRITONSERVER_MemoryType memory_type, int64_t memory_type_id);
    bool Finalize();

  private:
    TRITONBACKEND_Request **requests_;
    uint32_t request_count_;
    std::vector<TRITONBACKEND_Response *> *responses_;
    bool supports_batching_;
};

}}  // namespace triton::backend

#endif
