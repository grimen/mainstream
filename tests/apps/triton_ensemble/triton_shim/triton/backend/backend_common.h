#ifndef MAINSTREAM_TRITON_ENSEMBLE_BACKEND_COMMON_H
#define MAINSTREAM_TRITON_ENSEMBLE_BACKEND_COMMON_H

#include <stdio.h>
#include <string.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "triton/core/tritonbackend.h"

#define RETURN_IF_ERROR(X)                                                                         \
    do {                                                                                           \
        TRITONSERVER_Error *err__ = (X);                                                           \
        if (err__ != nullptr)                                                                      \
            return err__;                                                                          \
    } while (false)

#define RETURN_ERROR_IF_TRUE(PRED, CODE, MSG)                                                      \
    do {                                                                                           \
        if ((PRED))                                                                                \
            return TRITONSERVER_ErrorNew((CODE), (MSG).c_str());                                   \
    } while (false)

#define RETURN_ERROR_IF_FALSE(PRED, CODE, MSG)                                                     \
    do {                                                                                           \
        if (!(PRED))                                                                               \
            return TRITONSERVER_ErrorNew((CODE), (MSG).c_str());                                   \
    } while (false)

#define LOG_MESSAGE(LEVEL, MSG)                                                                    \
    do {                                                                                           \
        (void)(LEVEL);                                                                             \
        fprintf(stdout, "triton-backend: %s\n", (MSG) ? (MSG) : "");                               \
        fflush(stdout);                                                                            \
    } while (false)

#define IGNORE_ERROR(X)                                                                            \
    do {                                                                                           \
        TRITONSERVER_Error *err__ = (X);                                                           \
        if (err__ != nullptr)                                                                      \
            TRITONSERVER_ErrorDelete(err__);                                                      \
    } while (false)

#define LOG_IF_ERROR(X, MSG)                                                                       \
    do {                                                                                           \
        TRITONSERVER_Error *err__ = (X);                                                           \
        if (err__ != nullptr) {                                                                    \
            fprintf(stderr, "triton-backend: %s\n", (MSG));                                        \
            TRITONSERVER_ErrorDelete(err__);                                                      \
        }                                                                                          \
    } while (false)

#define SET_TIMESTAMP(TS)                                                                          \
    do {                                                                                           \
        (TS) = 0;                                                                                  \
    } while (false)

#define THROW_IF_BACKEND_MODEL_ERROR(X)                                                            \
    do {                                                                                           \
        TRITONSERVER_Error *err__ = (X);                                                           \
        if (err__ != nullptr)                                                                      \
            throw triton::backend::BackendModelException(err__);                                   \
    } while (false)

#define RESPOND_ALL_AND_SET_NULL_IF_ERROR(RESPONSES, COUNT, X)                                     \
    do {                                                                                           \
        TRITONSERVER_Error *err__ = (X);                                                           \
        if (err__ != nullptr) {                                                                    \
            for (uint32_t i__ = 0; i__ < (uint32_t)(COUNT); ++i__) {                               \
                if ((RESPONSES)[i__] != nullptr) {                                                 \
                    TRITONBACKEND_ResponseSend((RESPONSES)[i__],                                   \
                                               TRITONSERVER_RESPONSE_COMPLETE_FINAL, err__);       \
                    (RESPONSES)[i__] = nullptr;                                                    \
                }                                                                                  \
            }                                                                                      \
            TRITONSERVER_ErrorDelete(err__);                                                      \
        }                                                                                          \
    } while (false)

namespace triton { namespace common {

struct TritonJson {
    struct Node {
        enum Kind { NUL, STRING, NUMBER, OBJECT, ARRAY } kind = NUL;
        std::string str;
        double number = 0;
        std::vector<std::pair<std::string, std::shared_ptr<Node>>> fields;
        std::vector<std::shared_ptr<Node>> items;
        std::shared_ptr<Node> field(const char *key) const
        {
            for (const auto &entry : fields) {
                if (entry.first == key)
                    return entry.second;
            }
            return nullptr;
        }
    };

    class WriteBuffer {
      public:
        const char *Contents() const { return text_.c_str(); }
        std::string &text() { return text_; }

      private:
        std::string text_;
    };

    class Value {
      public:
        Value() : node_(std::make_shared<Node>()) {}
        explicit Value(std::shared_ptr<Node> node) : node_(std::move(node)) {}

        static Value Parse(const std::string &text, TRITONSERVER_Error **error);

        TRITONSERVER_Error *MemberAsArray(const char *key, Value *out) const;
        size_t ArraySize() const;
        TRITONSERVER_Error *IndexAsObject(size_t index, Value *out) const;
        TRITONSERVER_Error *IndexAsInt(size_t index, int64_t *out) const;
        TRITONSERVER_Error *MemberAsString(const char *key, const char **value, size_t *length) const;
        TRITONSERVER_Error *MemberAsString(const char *key, std::string *value) const;
        bool Find(const char *key, Value *out) const;
        TRITONSERVER_Error *PrettyWrite(WriteBuffer *buffer) const;
        int64_t AsInt() const;

      private:
        std::shared_ptr<Node> node_;
    };
};

}}  // namespace triton::common

namespace triton { namespace backend {

struct BackendModelException : std::exception {
    TRITONSERVER_Error *err_;
    explicit BackendModelException(TRITONSERVER_Error *err) : err_(err) {}
};

struct BackendModelInstanceException : std::exception {
    TRITONSERVER_Error *err_;
    explicit BackendModelInstanceException(TRITONSERVER_Error *err) : err_(err) {}
};

TRITONSERVER_DataType ModelConfigDataTypeToTritonServerDataType(const std::string &dtype);
TRITONSERVER_Error *ParseShape(common::TritonJson::Value &tensor, const char *key,
                               std::vector<int64_t> *shape);
std::string ShapeToString(const std::vector<int64_t> &shape);
TRITONSERVER_Error *BufferAsTypedString(std::string &out, const char *buffer, size_t byte_size,
                                        TRITONSERVER_DataType dtype);

}}  // namespace triton::backend

#endif
