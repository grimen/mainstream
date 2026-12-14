/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injectable C++ IDSCustomLibrary module for customlib_cxx.cpp coverage:
 * VT_CXX_MODE controls whether CreateCustomAlgoCtx, SetInitParams, SetProperty,
 * HandleEvent, GetCompatibleCaps, ProcessBuffer, QueryProperties, or ~FaultLib
 * throw std::runtime_error, throw a non-std int, return false, or return an
 * unknown BufferResult enum value.
 */
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include <stdlib.h>
#include <string.h>

#include <stdexcept>

typedef void *cudaStream_t;
#include "nvdscustomlib_interface.hpp"

static const char *mode(void)
{
    const char *m = getenv("VT_CXX_MODE");
    return m ? m : "";
}

class FaultLib final : public IDSCustomLibrary {
  public:
    ~FaultLib() override = default;

    bool SetInitParams(DSCustom_CreateParams *) override
    {
        const char *m = mode();
        if (strcmp(m, "init_std_throw") == 0)
            throw std::runtime_error("init fail");
        if (strcmp(m, "init_unk_throw") == 0)
            throw 7;
        if (strcmp(m, "init_false") == 0)
            return false;
        return true;
    }

    bool SetProperty(Property &prop) override
    {
        if (strcmp(mode(), "prop_throw") == 0)
            throw std::runtime_error("prop throw");
        if (prop.key == "reject")
            return false;
        return true;
    }

    bool HandleEvent(GstEvent *) override
    {
        if (strcmp(mode(), "event_throw") == 0)
            throw std::runtime_error("event throw");
        if (strcmp(mode(), "event_false") == 0)
            return false;
        return true;
    }

    GstCaps *GetCompatibleCaps(GstPadDirection, GstCaps *, GstCaps *other) override
    {
        if (strcmp(mode(), "caps_throw") == 0)
            throw std::runtime_error("caps throw");
        return other ? gst_caps_ref(other) : nullptr;
    }

    BufferResult ProcessBuffer(GstBuffer *) override
    {
        if (strcmp(mode(), "proc_throw") == 0)
            throw std::runtime_error("proc throw");
        if (strcmp(mode(), "proc_unknown") == 0)
            return static_cast<BufferResult>(99);
        return BufferResult::Buffer_Ok;
    }

    char *QueryProperties() override
    {
        if (strcmp(mode(), "query_throw") == 0)
            throw std::runtime_error("query throw");
        return g_strdup("fault-props");
    }
};

extern "C" __attribute__((visibility("default"))) IDSCustomLibrary *CreateCustomAlgoCtx(GObject *)
{
    const char *m = mode();
    if (strcmp(m, "create_std_throw") == 0)
        throw std::runtime_error("create fail");
    if (strcmp(m, "create_unk_throw") == 0)
        throw 13;
    return new FaultLib();
}
