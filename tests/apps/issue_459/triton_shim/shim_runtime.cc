/* Runtime behind the unmodified recommended.cc count loop.
 * Request bytes in, end-of-batch counts out. The map lives in recommended.cc. */
#include "triton/backend/backend_input_collector.h"
#include "triton/backend/backend_model.h"
#include "triton/backend/backend_model_instance.h"
#include "triton/backend/backend_output_responder.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>

namespace {

using Node = triton::common::TritonJson::Node;

struct Parser {
    const std::string &text;
    size_t i = 0;

    void skip()
    {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
            i++;
    }

    bool consume(char c)
    {
        skip();
        if (i < text.size() && text[i] == c) {
            i++;
            return true;
        }
        return false;
    }

    std::shared_ptr<Node> parse_value()
    {
        skip();
        auto node = std::make_shared<Node>();
        if (i >= text.size())
            return nullptr;
        if (text[i] == '"') {
            node->kind = Node::STRING;
            i++;
            while (i < text.size() && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < text.size()) {
                    node->str.push_back(text[i + 1]);
                    i += 2;
                    continue;
                }
                node->str.push_back(text[i++]);
            }
            if (i >= text.size() || text[i] != '"')
                return nullptr;
            i++;
            return node;
        }
        if (text[i] == '{') {
            node->kind = Node::OBJECT;
            i++;
            skip();
            if (consume('}'))
                return node;
            for (;;) {
                auto key = parse_value();
                if (!key || key->kind != Node::STRING || !consume(':'))
                    return nullptr;
                auto value = parse_value();
                if (!value)
                    return nullptr;
                node->fields.emplace_back(key->str, value);
                skip();
                if (consume('}'))
                    return node;
                if (!consume(','))
                    return nullptr;
            }
        }
        if (text[i] == '[') {
            node->kind = Node::ARRAY;
            i++;
            skip();
            if (consume(']'))
                return node;
            for (;;) {
                auto value = parse_value();
                if (!value)
                    return nullptr;
                node->items.push_back(value);
                skip();
                if (consume(']'))
                    return node;
                if (!consume(','))
                    return nullptr;
            }
        }
        size_t start = i;
        if (text[i] == '-' || std::isdigit(static_cast<unsigned char>(text[i]))) {
            if (text[i] == '-')
                i++;
            while (i < text.size() &&
                   (std::isdigit(static_cast<unsigned char>(text[i])) || text[i] == '.'))
                i++;
            node->kind = Node::NUMBER;
            node->number = std::strtod(text.c_str() + start, nullptr);
            return node;
        }
        return nullptr;
    }
};

TRITONSERVER_Error *fail(const char *message)
{
    return TRITONSERVER_ErrorNew(TRITONSERVER_ERROR_INVALID_ARG, message);
}

}  // namespace

struct TRITONSERVER_Error {
    TRITONSERVER_Error_Code code;
    std::string message;
};

struct TRITONSERVER_Message {
    std::string json;
};

extern "C" {

TRITONSERVER_Error *TRITONSERVER_ErrorNew(TRITONSERVER_Error_Code code, const char *message)
{
    auto *error = new TRITONSERVER_Error;
    error->code = code;
    error->message = message ? message : "";
    return error;
}

void TRITONSERVER_ErrorDelete(TRITONSERVER_Error *error)
{
    delete error;
}

TRITONSERVER_Error *TRITONSERVER_MessageSerializeToJson(TRITONSERVER_Message *message,
                                                       const char **buffer, size_t *byte_size)
{
    if (!message || !buffer || !byte_size)
        return fail("message serialize");
    *buffer = message->json.c_str();
    *byte_size = message->json.size();
    return nullptr;
}

bool TRITONSERVER_LogIsEnabled(TRITONSERVER_LogLevel level)
{
    (void)level;
    return false;
}

TRITONSERVER_Error *TRITONBACKEND_BackendName(TRITONBACKEND_Backend *backend, const char **name)
{
    if (!backend || !name)
        return fail("backend name");
    *name = backend->name.c_str();
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ApiVersion(uint32_t *major, uint32_t *minor)
{
    if (!major || !minor)
        return fail("api version");
    *major = TRITONBACKEND_API_VERSION_MAJOR;
    *minor = TRITONBACKEND_API_VERSION_MINOR;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_BackendConfig(TRITONBACKEND_Backend *backend,
                                               TRITONSERVER_Message **message)
{
    if (!backend || !message)
        return fail("backend config");
    auto *msg = new TRITONSERVER_Message;
    msg->json = backend->config_json.empty() ? "{}" : backend->config_json;
    *message = msg;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_BackendSetState(TRITONBACKEND_Backend *backend, void *state)
{
    if (!backend)
        return fail("backend set state");
    backend->state = state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_BackendState(TRITONBACKEND_Backend *backend, void **state)
{
    if (!backend || !state)
        return fail("backend state");
    *state = backend->state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelSetState(TRITONBACKEND_Model *model, void *state)
{
    if (!model)
        return fail("model set state");
    model->state = state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelState(TRITONBACKEND_Model *model, void **state)
{
    if (!model || !state)
        return fail("model state");
    *state = model->state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceModel(TRITONBACKEND_ModelInstance *instance,
                                                    TRITONBACKEND_Model **model)
{
    if (!instance || !model || !instance->model)
        return fail("instance model");
    *model = instance->model;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceSetState(TRITONBACKEND_ModelInstance *instance,
                                                       void *state)
{
    if (!instance)
        return fail("instance set state");
    instance->state = state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ModelInstanceState(TRITONBACKEND_ModelInstance *instance,
                                                    void **state)
{
    if (!instance || !state)
        return fail("instance state");
    *state = instance->state;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ResponseNew(TRITONBACKEND_Response **response,
                                             TRITONBACKEND_Request *request)
{
    if (!response || !request)
        return fail("response new");
    auto *created = new TRITONBACKEND_Response;
    created->request = request;
    created->sent = 0;
    request->output_i32.clear();
    *response = created;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_ResponseSend(TRITONBACKEND_Response *response, uint32_t flags,
                                              TRITONSERVER_Error *error)
{
    (void)flags;
    (void)error;
    if (!response)
        return fail("response send");
    response->sent = 1;
    delete response;
    return nullptr;
}

TRITONSERVER_Error *TRITONBACKEND_RequestRelease(TRITONBACKEND_Request *request, uint32_t flags)
{
    (void)request;
    (void)flags;
    return nullptr;
}

}  // extern "C"

namespace triton { namespace common {

TritonJson::Value TritonJson::Value::Parse(const std::string &text, TRITONSERVER_Error **error)
{
    Parser parser{text, 0};
    auto node = parser.parse_value();
    if (!node) {
        if (error)
            *error = fail("model config json");
        return Value();
    }
    if (error)
        *error = nullptr;
    return Value(node);
}

TRITONSERVER_Error *TritonJson::Value::MemberAsArray(const char *key, Value *out) const
{
    if (!node_ || !out)
        return fail("member array");
    auto child = node_->field(key);
    if (!child || child->kind != Node::ARRAY)
        return fail("expected json array");
    *out = Value(child);
    return nullptr;
}

size_t TritonJson::Value::ArraySize() const
{
    return node_ && node_->kind == Node::ARRAY ? node_->items.size() : 0;
}

TRITONSERVER_Error *TritonJson::Value::IndexAsObject(size_t index, Value *out) const
{
    if (!node_ || node_->kind != Node::ARRAY || index >= node_->items.size() || !out)
        return fail("index object");
    if (node_->items[index]->kind != Node::OBJECT)
        return fail("expected json object");
    *out = Value(node_->items[index]);
    return nullptr;
}

TRITONSERVER_Error *TritonJson::Value::IndexAsInt(size_t index, int64_t *out) const
{
    if (!node_ || node_->kind != Node::ARRAY || index >= node_->items.size() || !out)
        return fail("index int");
    if (node_->items[index]->kind != Node::NUMBER)
        return fail("expected json number");
    *out = static_cast<int64_t>(node_->items[index]->number);
    return nullptr;
}

TRITONSERVER_Error *TritonJson::Value::MemberAsString(const char *key, const char **value,
                                                     size_t *length) const
{
    if (!node_ || !value || !length)
        return fail("member string");
    auto child = node_->field(key);
    if (!child || child->kind != Node::STRING)
        return fail("expected json string");
    *value = child->str.c_str();
    *length = child->str.size();
    return nullptr;
}

TRITONSERVER_Error *TritonJson::Value::MemberAsString(const char *key, std::string *value) const
{
    const char *text = nullptr;
    size_t length = 0;
    TRITONSERVER_Error *error = MemberAsString(key, &text, &length);
    if (error)
        return error;
    if (value)
        value->assign(text, length);
    return nullptr;
}

bool TritonJson::Value::Find(const char *key, Value *out) const
{
    if (!node_)
        return false;
    auto child = node_->field(key);
    if (!child)
        return false;
    if (out)
        *out = Value(child);
    return true;
}

TRITONSERVER_Error *TritonJson::Value::PrettyWrite(WriteBuffer *buffer) const
{
    if (!buffer)
        return fail("pretty write");
    buffer->text() = node_ && node_->kind == Node::STRING ? node_->str : "{}";
    return nullptr;
}

int64_t TritonJson::Value::AsInt() const
{
    return node_ && node_->kind == Node::NUMBER ? static_cast<int64_t>(node_->number) : 0;
}

}}  // namespace triton::common

namespace triton { namespace backend {

TRITONSERVER_DataType ModelConfigDataTypeToTritonServerDataType(const std::string &dtype)
{
    if (dtype == "TYPE_INT32")
        return TRITONSERVER_TYPE_INT32;
    if (dtype == "TYPE_FP32")
        return TRITONSERVER_TYPE_FP32;
    return TRITONSERVER_TYPE_INVALID;
}

TRITONSERVER_Error *ParseShape(common::TritonJson::Value &tensor, const char *key,
                               std::vector<int64_t> *shape)
{
    if (!shape)
        return fail("parse shape");
    common::TritonJson::Value dims;
    TRITONSERVER_Error *error = tensor.MemberAsArray(key, &dims);
    if (error)
        return error;
    shape->clear();
    for (size_t i = 0; i < dims.ArraySize(); i++) {
        int64_t value = 0;
        error = dims.IndexAsInt(i, &value);
        if (error)
            return error;
        shape->push_back(value);
    }
    return nullptr;
}

std::string ShapeToString(const std::vector<int64_t> &shape)
{
    std::string text = "[";
    for (size_t i = 0; i < shape.size(); i++) {
        if (i)
            text += ",";
        text += std::to_string(shape[i]);
    }
    text += "]";
    return text;
}

TRITONSERVER_Error *BufferAsTypedString(std::string &out, const char *buffer, size_t byte_size,
                                        TRITONSERVER_DataType dtype)
{
    out.clear();
    if (dtype != TRITONSERVER_TYPE_INT32 || !buffer)
        return nullptr;
    size_t count = byte_size / sizeof(uint32_t);
    const auto *values = reinterpret_cast<const uint32_t *>(buffer);
    for (size_t i = 0; i < count; i++) {
        if (i)
            out += ",";
        out += std::to_string(values[i]);
    }
    return nullptr;
}

BackendModel::BackendModel(TRITONBACKEND_Model *triton_model) : max_batch_size_(0)
{
    if (!triton_model)
        throw BackendModelException(fail("null model"));
    name_ = triton_model->name;
    TRITONSERVER_Error *error = nullptr;
    config_ = common::TritonJson::Value::Parse(triton_model->config_json, &error);
    if (error)
        throw BackendModelException(error);
    common::TritonJson::Value max_batch;
    if (config_.Find("max_batch_size", &max_batch))
        max_batch_size_ = max_batch.AsInt();
}

common::TritonJson::Value &BackendModel::ModelConfig()
{
    return config_;
}

TRITONSERVER_Error *BackendModel::SupportsFirstDimBatching(bool *supports)
{
    if (!supports)
        return fail("batching flag");
    *supports = max_batch_size_ > 0;
    return nullptr;
}

TRITONSERVER_MemoryManager *BackendModel::TritonMemoryManager()
{
    return nullptr;
}

BackendModelInstance::BackendModelInstance(BackendModel *model, TRITONBACKEND_ModelInstance *instance)
    : instance_(instance)
{
    (void)model;
}

BackendInputCollector::BackendInputCollector(TRITONBACKEND_Request **requests,
                                             uint32_t request_count,
                                             std::vector<TRITONBACKEND_Response *> *responses,
                                             TRITONSERVER_MemoryManager *manager,
                                             bool pinned_disabled, void *stream)
    : requests_(requests), request_count_(request_count)
{
    (void)responses;
    (void)manager;
    (void)pinned_disabled;
    (void)stream;
}

TRITONSERVER_Error *BackendInputCollector::ProcessTensor(
    const char *name, char *existing_buffer, size_t existing_buffer_byte_size,
    const std::vector<std::pair<TRITONSERVER_MemoryType, int64_t>> &allowed, const char **buffer,
    size_t *byte_size, TRITONSERVER_MemoryType *memory_type, int64_t *memory_type_id)
{
    (void)existing_buffer;
    (void)existing_buffer_byte_size;
    if (!name || !buffer || !byte_size || !memory_type || !memory_type_id || !requests_)
        return fail("process tensor");
    bool cpu_allowed = false;
    for (const auto &entry : allowed) {
        if (entry.first == TRITONSERVER_MEMORY_CPU)
            cpu_allowed = true;
    }
    if (!cpu_allowed)
        return fail("CPU input is required");
    gathered_.clear();
    for (uint32_t r = 0; r < request_count_; r++) {
        TRITONBACKEND_Request *request = requests_[r];
        if (!request || request->input_name != name)
            return fail("request is missing the named input");
        if (request->memory_type != TRITONSERVER_MEMORY_CPU)
            return fail("request input is not CPU memory");
        gathered_.insert(gathered_.end(), request->input_i32.begin(), request->input_i32.end());
    }
    *buffer = reinterpret_cast<const char *>(gathered_.data());
    *byte_size = gathered_.size() * sizeof(uint32_t);
    *memory_type = TRITONSERVER_MEMORY_CPU;
    *memory_type_id = 0;
    return nullptr;
}

bool BackendInputCollector::Finalize()
{
    return false;
}

BackendOutputResponder::BackendOutputResponder(TRITONBACKEND_Request **requests,
                                               uint32_t request_count,
                                               std::vector<TRITONBACKEND_Response *> *responses,
                                               TRITONSERVER_MemoryManager *manager,
                                               bool supports_first_dim_batching, bool pinned_enabled,
                                               void *stream)
    : requests_(requests), request_count_(request_count), responses_(responses),
      supports_batching_(supports_first_dim_batching)
{
    (void)manager;
    (void)pinned_enabled;
    (void)stream;
}

TRITONSERVER_Error *BackendOutputResponder::ProcessTensor(const char *name,
                                                         TRITONSERVER_DataType datatype,
                                                         const std::vector<int64_t> &shape,
                                                         const char *buffer,
                                                         TRITONSERVER_MemoryType memory_type,
                                                         int64_t memory_type_id)
{
    (void)name;
    (void)memory_type;
    (void)memory_type_id;
    if (!requests_ || !responses_ || datatype != TRITONSERVER_TYPE_INT32 || !buffer)
        return fail("output tensor");
    int64_t tail = 1;
    for (int64_t dim : shape) {
        if (dim > 0)
            tail *= dim;
    }
    if (tail <= 0)
        tail = 1;
    const auto *values = reinterpret_cast<const int32_t *>(buffer);
    size_t cursor = 0;
    for (uint32_t r = 0; r < request_count_; r++) {
        TRITONBACKEND_Response *response = (*responses_)[r];
        int64_t batch = 1;
        if (supports_batching_ && requests_[r] && requests_[r]->batch_size > 0)
            batch = requests_[r]->batch_size;
        size_t count = static_cast<size_t>(batch * tail);
        if (!response) {
            cursor += count;
            continue;
        }
        response->request->output_i32.assign(values + cursor, values + cursor + count);
        cursor += count;
    }
    return nullptr;
}

bool BackendOutputResponder::Finalize()
{
    return false;
}

}}  // namespace triton::backend
