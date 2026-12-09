/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Identity postprocess so the unmodified pose apps can start.
 * CreateCustomAlgoCtx is the symbol gstnvdspostprocess dlsyms. ProcessBuffer
 * returns Buffer_Ok, which asks the element to push the same buffer on.
 */
#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>

typedef void *cudaStream_t;
#include "nvdspostprocesslib_interface.hpp"

class OpenPostProcess : public IDSPostProcessLibrary {
  public:
    bool HandleEvent(GstEvent *) override
    {
        return true;
    }
    bool SetConfigFile(const gchar *) override
    {
        return true;
    }
    BufferResult ProcessBuffer(GstBuffer *) override
    {
        return BufferResult::Buffer_Ok;
    }
};

extern "C" IDSPostProcessLibrary *CreateCustomAlgoCtx(DSPostProcess_CreateParams *)
{
    return new OpenPostProcess();
}
