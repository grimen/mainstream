#ifndef MAINSTREAM_TRITON_ENSEMBLE_BACKEND_INPUT_COLLECTOR_H
#define MAINSTREAM_TRITON_ENSEMBLE_BACKEND_INPUT_COLLECTOR_H

#include "triton/backend/backend_common.h"

namespace triton { namespace backend {

class BackendInputCollector {
  public:
    BackendInputCollector(TRITONBACKEND_Request **requests, uint32_t request_count,
                          std::vector<TRITONBACKEND_Response *> *responses,
                          TRITONSERVER_MemoryManager *manager, bool pinned_disabled, void *stream);
    TRITONSERVER_Error *ProcessTensor(
        const char *name, char *existing_buffer, size_t existing_buffer_byte_size,
        const std::vector<std::pair<TRITONSERVER_MemoryType, int64_t>> &allowed,
        const char **buffer, size_t *byte_size, TRITONSERVER_MemoryType *memory_type,
        int64_t *memory_type_id);
    bool Finalize();

  private:
    TRITONBACKEND_Request **requests_;
    uint32_t request_count_;
    std::vector<uint32_t> gathered_;
};

}}  // namespace triton::backend

#endif
