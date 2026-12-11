/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * LD_PRELOAD failure injection for the CPU action app run: with
 * SM_ACTION_FAIL_DISPLAY_META=1 the display meta pool reports exhaustion,
 * which BatchMetadata::acquire(DisplayMetadata&) passes to the app. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <cstdlib>
#include <cstring>

#include "nvdsmeta.h"

extern "C" NvDsDisplayMeta *nvds_acquire_display_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    const char *fail = std::getenv("SM_ACTION_FAIL_DISPLAY_META");
    if (fail && std::strcmp(fail, "1") == 0)
        return nullptr;
    using Fn = NvDsDisplayMeta *(*)(NvDsBatchMeta *);
    static Fn next = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "nvds_acquire_display_meta_from_pool"));
    return next ? next(batch_meta) : nullptr;
}
