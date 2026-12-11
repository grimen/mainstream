/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Test-only custom processor (CreateInferServerCustomProcess). nvinferserver
 * hands a custom processor IOptions, IBatchBuffer and IBatchArray objects;
 * this one checks them against the public contract and appends one line per
 * broken rule to $PROBE_REPORT ("FAIL <rule>"), plus "RAN extra" / "RAN done".
 *
 * Contract inputs: includes/nvdsinferserver/infer_ioptions.h,
 * infer_datatypes.h, infer_custom_process.h, and the open reference
 * implementation BufOptions in infer_options.h:
 *   - an array option has type oArray; a scalar query on it fails;
 *   - getArraySize on a missing or non-array key fails;
 *   - an array query whose element type differs from the stored one fails;
 *   - a scalar query whose type differs from the stored one fails.
 *
 * Environment switches (all optional):
 *   PROBE_CREATE=null   CreateInferServerCustomProcess returns NULL
 *   PROBE_EXTRA=fail    extraInputProcess returns NVDSINFER_CUSTOM_LIB_FAILED
 *   PROBE_EXTRA=throw   extraInputProcess throws std::runtime_error
 *   PROBE_DONE=fail     inferenceDone returns NVDSINFER_CUSTOM_LIB_FAILED
 *   PROBE_STREAM=dup    every STREAM_ID slot gets the first stream id
 * extraInputProcess also reports "STREAM_IDS a,b,..." (OPTION_NVDS_SREAM_IDS),
 * and probe_live_processors() counts processors created and not yet deleted.
 */
#include "infer_custom_process.h"
#include "infer_datatypes.h"
#include "infer_ioptions.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace dsis = nvdsinferserver;

namespace {

const char *kAbsent = "probe.absent.key";

void report(const char *line)
{
    const char *path = getenv("PROBE_REPORT");
    if (!path || !path[0])
        return;
    FILE *f = fopen(path, "a");
    if (!f)
        return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

void expect(bool ok, const char *rule)
{
    if (ok)
        return;
    std::string line = std::string("FAIL ") + rule;
    report(line.c_str());
}

bool env_is(const char *name, const char *value)
{
    const char *v = getenv(name);
    return v && strcmp(v, value) == 0;
}

/* The three protected accessors are virtual members of the public interface.
 * A pointer to member formed through a derived class reaches them directly,
 * so the checks below can hand them arguments the inline templates never do. */
struct Peek : dsis::IOptions {
    static NvDsInferStatus value_ptr(const dsis::IOptions *o, const std::string &key,
                                     dsis::OptionType t, void *&ptr)
    {
        auto fn = &Peek::getValuePtr;
        return (o->*fn)(key, t, ptr);
    }
    static NvDsInferStatus array_size(const dsis::IOptions *o, const std::string &key,
                                      uint32_t &size)
    {
        auto fn = &Peek::getArraySize;
        return (o->*fn)(key, size);
    }
    static NvDsInferStatus raw_ptrs(const dsis::IOptions *o, const std::string &key,
                                    dsis::OptionType t, void **base, uint32_t size)
    {
        auto fn = &Peek::getRawPtrArray;
        return (o->*fn)(key, t, base, size);
    }
};

bool failed(NvDsInferStatus s)
{
    return s != NVDSINFER_SUCCESS;
}

void check_array_key(const dsis::IOptions *o, const char *key, dsis::OptionType elem, uint32_t want)
{
    std::string k(key);
    expect(o->getType(k) == dsis::OptionType::oArray, (k + " type is oArray").c_str());

    /* A scalar query on an array fails, whatever the scalar type. */
    uint64_t u = 0;
    int64_t i = 0;
    void *obj = nullptr;
    expect(failed(o->getUInt(k, u)), (k + " getUInt on an array fails").c_str());
    expect(failed(o->getInt(k, i)), (k + " getInt on an array fails").c_str());
    expect(failed(o->getObj(k, obj)), (k + " getObj on an array fails").c_str());
    void *ptr = nullptr;
    expect(failed(Peek::value_ptr(o, k, dsis::OptionType::oArray, ptr)),
           (k + " getValuePtr(oArray) yields no scalar").c_str());

    uint32_t size = 0;
    expect(!failed(Peek::array_size(o, k, size)) && size == want, (k + " array size").c_str());
    std::vector<void *> base(size + 1, nullptr);
    expect(failed(Peek::raw_ptrs(o, k, elem, nullptr, size)), (k + " NULL ptrBase fails").c_str());
    expect(failed(Peek::raw_ptrs(o, k, elem, base.data(), size + 1)),
           (k + " size beyond the array fails").c_str());

    /* Element type must match. */
    if (elem == dsis::OptionType::oUint) {
        std::vector<uint64_t> ok;
        std::vector<void *> wrong;
        std::vector<double> wrong_d;
        expect(!failed(o->getValueArray(k, ok)) && ok.size() == want, (k + " uint array").c_str());
        expect(failed(o->getValueArray(k, wrong)), (k + " as pointer array fails").c_str());
        expect(failed(o->getValueArray(k, wrong_d)), (k + " as double array fails").c_str());
    }
    else {
        std::vector<void *> ok;
        std::vector<uint64_t> wrong;
        std::vector<int64_t> wrong_i;
        expect(!failed(o->getValueArray(k, ok)) && ok.size() == want,
               (k + " pointer array").c_str());
        for (void *p : ok)
            expect(p != nullptr, (k + " entries are set").c_str());
        expect(failed(o->getValueArray(k, wrong)), (k + " as uint array fails").c_str());
        expect(failed(o->getValueArray(k, wrong_i)), (k + " as int array fails").c_str());
    }
}

void check_object_key(const dsis::IOptions *o, const char *key)
{
    std::string k(key);
    expect(o->getType(k) == dsis::OptionType::oObject, (k + " type is oObject").c_str());
    void *obj = nullptr;
    expect(!failed(o->getObj(k, obj)) && obj, (k + " getObj").c_str());
    int64_t i = 0;
    uint64_t u = 0;
    double d = 0;
    expect(failed(o->getInt(k, i)), (k + " getInt on an object fails").c_str());
    expect(failed(o->getUInt(k, u)), (k + " getUInt on an object fails").c_str());
    expect(failed(o->getDouble(k, d)), (k + " getDouble on an object fails").c_str());
    uint32_t size = 0;
    std::vector<void *> arr;
    expect(failed(Peek::array_size(o, k, size)), (k + " array size of a scalar fails").c_str());
    expect(failed(o->getValueArray(k, arr)), (k + " array query on a scalar fails").c_str());
    void *base[1] = {nullptr};
    expect(failed(Peek::raw_ptrs(o, k, dsis::OptionType::oObject, base, 1)),
           (k + " raw array of a scalar fails").c_str());
}

void check_options(const dsis::IOptions *o)
{
    if (!o) {
        expect(false, "options present");
        return;
    }
    const uint32_t count = o->getCount();
    expect(count >= 7, "getCount covers the nvds keys");
    for (uint32_t idx = 0; idx < count; idx++) {
        std::string key = o->getKey(idx);
        expect(!key.empty(), "getKey in range is a key");
        expect(o->hasValue(key), "getKey names a present key");
        expect(o->getType(key) != dsis::OptionType::oNone, "a present key has a type");
    }
    expect(o->getKey(count).empty(), "getKey past getCount is empty");

    /* Missing keys. */
    expect(!o->hasValue(kAbsent), "absent key: hasValue false");
    expect(o->getType(kAbsent) == dsis::OptionType::oNone, "absent key: oNone");
    int64_t i = 0;
    void *obj = nullptr;
    std::vector<uint64_t> arr;
    uint32_t size = 0;
    void *base[1] = {nullptr};
    expect(failed(o->getInt(kAbsent, i)), "absent key: getInt fails");
    expect(failed(o->getObj(kAbsent, obj)), "absent key: getObj fails");
    expect(failed(o->getValueArray(kAbsent, arr)), "absent key: getValueArray fails");
    expect(failed(Peek::array_size(o, kAbsent, size)), "absent key: getArraySize fails");
    expect(failed(Peek::raw_ptrs(o, kAbsent, dsis::OptionType::oUint, base, 1)),
           "absent key: getRawPtrArray fails");

    /* Scalars. */
    expect(o->getType(OPTION_NVDS_UNIQUE_ID) == dsis::OptionType::oInt, "unique id type is oInt");
    expect(!failed(o->getInt(OPTION_NVDS_UNIQUE_ID, i)), "unique id getInt");
    uint64_t u = 0;
    double d = 0;
    bool b = false;
    expect(failed(o->getUInt(OPTION_NVDS_UNIQUE_ID, u)), "unique id getUInt fails");
    expect(failed(o->getDouble(OPTION_NVDS_UNIQUE_ID, d)), "unique id getDouble fails");
    expect(failed(o->getBool(OPTION_NVDS_UNIQUE_ID, b)), "unique id getBool fails");
    expect(failed(o->getObj(OPTION_NVDS_UNIQUE_ID, obj)), "unique id getObj fails");
    check_object_key(o, OPTION_NVDS_BATCH_META);
    check_object_key(o, OPTION_NVDS_GST_BUFFER);
    check_object_key(o, OPTION_NVDS_BUF_SURFACE);

    /* Arrays: one entry per batch slot. */
    std::vector<uint64_t> ids;
    if (failed(o->getValueArray(OPTION_NVDS_SREAM_IDS, ids)) || ids.empty()) {
        expect(false, "stream ids present");
        return;
    }
    const uint32_t n = static_cast<uint32_t>(ids.size());
    check_array_key(o, OPTION_NVDS_SREAM_IDS, dsis::OptionType::oUint, n);
    check_array_key(o, OPTION_NVDS_FRAME_META_LIST, dsis::OptionType::oObject, n);
    check_array_key(o, OPTION_NVDS_BUF_SURFACE_PARAMS_LIST, dsis::OptionType::oObject, n);
    if (o->hasValue(OPTION_NVDS_OBJ_META_LIST))
        check_array_key(o, OPTION_NVDS_OBJ_META_LIST, dsis::OptionType::oObject, n);
}

void check_buffer(const dsis::IBatchBuffer *buf)
{
    if (!buf) {
        expect(false, "buffer present");
        return;
    }
    const dsis::InferBufferDescription &desc = buf->getBufDesc();
    expect(buf->getBufPtr(0) != nullptr, (desc.name + " getBufPtr(0)").c_str());
    expect(buf->getBufOffset(0) == 0, (desc.name + " batch 0 starts at offset 0").c_str());
    expect(desc.elementSize > 0, (desc.name + " element size").c_str());
    /* Batch size 0 means the dims carry the whole tensor. */
    uint64_t slots = buf->getBatchSize() ? buf->getBatchSize() : 1;
    expect(buf->getTotalBytes() == slots * desc.dims.numElements * desc.elementSize,
           (desc.name + " total bytes = elements * element size").c_str());
}

class ProbeBuf final : public dsis::IBatchBuffer {
  public:
    ProbeBuf()
    {
        desc.name = "probe";
        desc.dataType = dsis::InferDataType::kFp32;
        desc.elementSize = sizeof value;
        desc.dims.numDims = 1;
        desc.dims.d[0] = 1;
        desc.dims.numElements = 1;
    }
    const dsis::InferBufferDescription &getBufDesc() const override
    {
        return desc;
    }
    void *getBufPtr(uint32_t) const override
    {
        return const_cast<float *>(&value);
    }
    uint32_t getBatchSize() const override
    {
        return 0;
    }
    uint64_t getTotalBytes() const override
    {
        return sizeof value;
    }
    size_t getBufOffset(uint32_t) const override
    {
        return 0;
    }

  private:
    dsis::InferBufferDescription desc{};
    float value = 0.f;
};

class ProbeOptions final : public dsis::IOptions {
  public:
    bool hasValue(const std::string &) const override
    {
        return false;
    }
    dsis::OptionType getType(const std::string &) const override
    {
        return dsis::OptionType::oNone;
    }
    uint32_t getCount() const override
    {
        return 0;
    }
    std::string getKey(uint32_t) const override
    {
        return {};
    }

  protected:
    NvDsInferStatus getValuePtr(const std::string &, dsis::OptionType, void *&) const override
    {
        return NVDSINFER_INVALID_PARAMS;
    }
    NvDsInferStatus getArraySize(const std::string &, uint32_t &) const override
    {
        return NVDSINFER_INVALID_PARAMS;
    }
    NvDsInferStatus getRawPtrArray(const std::string &, dsis::OptionType, void **,
                                   uint32_t) const override
    {
        return NVDSINFER_INVALID_PARAMS;
    }
};

void check_array(const dsis::IBatchArray *outputs)
{
    if (!outputs) {
        expect(false, "outputs present");
        return;
    }
    const uint32_t n = outputs->getSize();
    expect(n > 0, "outputs not empty");
    for (uint32_t i = 0; i < n; i++) {
        const dsis::IBatchBuffer *buf = outputs->getBuffer(i);
        expect(buf != nullptr, "getBuffer in range");
        expect(outputs->getSafeBuf(i).get() == buf, "getSafeBuf matches getBuffer");
        check_buffer(buf);
    }
    expect(outputs->getBuffer(n) == nullptr, "getBuffer past getSize is NULL");
    expect(!outputs->getSafeBuf(n), "getSafeBuf past getSize is empty");

    /* The add-values half of the interface: what is added is what is read. */
    auto *mutable_outputs = const_cast<dsis::IBatchArray *>(outputs);
    auto extra = std::make_shared<ProbeBuf>();
    mutable_outputs->appendIBatchBuf(extra);
    expect(outputs->getSize() == n + 1, "appendIBatchBuf grows the array");
    expect(outputs->getBuffer(n) == extra.get(), "appended buffer is last");
    expect(outputs->getSafeBuf(n) == extra, "appended buffer is shared");
    auto opts = std::make_shared<ProbeOptions>();
    mutable_outputs->setIOptions(opts);
    expect(outputs->getOptions() == opts.get(), "setIOptions is what getOptions returns");
}

int g_live_processors;

class ProbeProcessor final : public dsis::IInferCustomProcessor {
  public:
    ProbeProcessor()
    {
        g_live_processors++;
    }
    ~ProbeProcessor() override
    {
        g_live_processors--;
    }
    NvDsInferStatus extraInputProcess(const std::vector<dsis::IBatchBuffer *> &primaryInputs,
                                      std::vector<dsis::IBatchBuffer *> &extraInputs,
                                      const dsis::IOptions *options) override
    {
        report("RAN extra");
        check_options(options);
        for (const dsis::IBatchBuffer *buf : primaryInputs)
            check_buffer(buf);
        for (const dsis::IBatchBuffer *buf : extraInputs)
            check_buffer(buf);
        std::vector<uint64_t> ids;
        if (options)
            options->getValueArray(OPTION_NVDS_SREAM_IDS, ids);
        {
            std::string line = "STREAM_IDS ";
            for (size_t i = 0; i < ids.size(); i++)
                line += (i ? "," : "") + std::to_string(ids[i]);
            report(line.c_str());
        }
        for (dsis::IBatchBuffer *buf : extraInputs) {
            if (buf->getBufDesc().name != "STREAM_ID")
                continue;
            auto *slots = static_cast<int32_t *>(buf->getBufPtr(0));
            for (size_t i = 0; i < ids.size(); i++)
                slots[i] = static_cast<int32_t>(env_is("PROBE_STREAM", "dup") ? ids[0] : ids[i]);
        }
        if (env_is("PROBE_EXTRA", "throw"))
            throw std::runtime_error("probe extraInputProcess");
        return env_is("PROBE_EXTRA", "fail") ? NVDSINFER_CUSTOM_LIB_FAILED : NVDSINFER_SUCCESS;
    }

    NvDsInferStatus inferenceDone(const dsis::IBatchArray *outputs,
                                  const dsis::IOptions *inOptions) override
    {
        report("RAN done");
        expect(inOptions != nullptr, "inferenceDone options present");
        check_array(outputs);
        return env_is("PROBE_DONE", "fail") ? NVDSINFER_CUSTOM_LIB_FAILED : NVDSINFER_SUCCESS;
    }

    void notifyError(NvDsInferStatus) override
    {
    }
};

}  // namespace

extern "C" int probe_live_processors(void)
{
    return g_live_processors;
}

extern "C" dsis::IInferCustomProcessor *CreateInferServerCustomProcess(const char *, uint32_t)
{
    if (env_is("PROBE_CREATE", "null"))
        return nullptr;
    return new ProbeProcessor();
}
