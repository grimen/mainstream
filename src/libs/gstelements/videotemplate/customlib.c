/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "customlib.h"

#include <dlfcn.h>
#include <string.h>

static void open_fail(NvDsCustomLib *lib)
{
    if (lib->dl)
        dlclose(lib->dl);
    memset(lib, 0, sizeof(*lib));
}

gboolean nvds_customlib_open(NvDsCustomLib *lib, const char *path,
                             NvDsCustomLibCreateParams *params, GError **err)
{
    void *process_sym;
    void *destroy_sym;
    int abi;
    int want;
    NvDsCustomLibCreateFn create;

    if (!lib)
        return FALSE;
    memset(lib, 0, sizeof(*lib));
    if (!path || path[0] == '\0')
        return TRUE;

    lib->dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib->dl) {
        const char *dle = dlerror();
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1, "%s",
                    dle ? dle : "dlopen failed");
        return FALSE;
    }
    /* Markers for the C callback ABI. CreateCustomAlgoCtx's name is not one:
     * the C++ factory and the C callbacks export that same string with
     * different argument types. */
    process_sym = dlsym(lib->dl, "ProcessBuffer");
    destroy_sym = dlsym(lib->dl, "DestroyCustomAlgoCtx");
    dlerror();

    abi = params ? params->abi : NVDS_CUSTOMLIB_ABI_AUTO;
    if (abi == NVDS_CUSTOMLIB_ABI_AUTO) {
        if (process_sym && destroy_sym)
            want = NVDS_CUSTOMLIB_ABI_C;
        else if (!process_sym && !destroy_sym)
            want = NVDS_CUSTOMLIB_ABI_CXX;
        else {
            g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                        "incomplete C callback ABI");
            open_fail(lib);
            return FALSE;
        }
    }
    else if (abi == NVDS_CUSTOMLIB_ABI_C) {
        if (!process_sym || !destroy_sym) {
            g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                        "ProcessBuffer/DestroyCustomAlgoCtx are absent");
            open_fail(lib);
            return FALSE;
        }
        want = NVDS_CUSTOMLIB_ABI_C;
    }
    else if (abi == NVDS_CUSTOMLIB_ABI_CXX) {
        if (process_sym || destroy_sym) {
            g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                        "C callback symbols are present");
            open_fail(lib);
            return FALSE;
        }
        want = NVDS_CUSTOMLIB_ABI_CXX;
    }
    else {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "customlib-abi must be auto, c, or cxx");
        open_fail(lib);
        return FALSE;
    }

    if (want == NVDS_CUSTOMLIB_ABI_CXX) {
        if (!nvds_customlib_bind_cxx(lib, params, err)) {
            open_fail(lib);
            return FALSE;
        }
        return TRUE;
    }

    create = (NvDsCustomLibCreateFn)dlsym(lib->dl, "CreateCustomAlgoCtx");
    if (!create) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx missing in %s", path);
        open_fail(lib);
        return FALSE;
    }
    lib->ctx = create(params);
    if (!lib->ctx) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx returned NULL");
        open_fail(lib);
        return FALSE;
    }
    lib->destroy = (NvDsCustomLibDestroyFn)dlsym(lib->dl, "DestroyCustomAlgoCtx");
    lib->set_property = (NvDsCustomLibSetPropertyFn)dlsym(lib->dl, "SetProperty");
    lib->set_init_params = (NvDsCustomLibSetInitParamsFn)dlsym(lib->dl, "SetInitParams");
    lib->handle_event = (NvDsCustomLibHandleEventFn)dlsym(lib->dl, "HandleEvent");
    lib->get_compatible_caps =
        (NvDsCustomLibGetCompatibleCapsFn)dlsym(lib->dl, "GetCompatibleCaps");
    lib->process = (NvDsCustomLibProcessFn)dlsym(lib->dl, "ProcessBuffer");
    lib->query = (NvDsCustomLibQueryFn)dlsym(lib->dl, "QueryProperties");
    return TRUE;
}

void nvds_customlib_close(NvDsCustomLib *lib)
{
    if (!lib)
        return;
    if (lib->destroy && lib->ctx)
        lib->destroy(lib->ctx);
    lib->ctx = NULL;
    if (lib->dl)
        dlclose(lib->dl);
    memset(lib, 0, sizeof(*lib));
}

int nvds_customlib_process(NvDsCustomLib *lib, GstBuffer *inbuf)
{
    if (!lib || !lib->process)
        return NVDS_CUSTOM_BUFFER_OK;
    return lib->process(lib->ctx, inbuf);
}

int nvds_customlib_set_property(NvDsCustomLib *lib, const char *key, const char *value)
{
    if (!lib || !lib->set_property)
        return 1;
    return lib->set_property(lib->ctx, key, value);
}

int nvds_customlib_set_init_params(NvDsCustomLib *lib, NvDsCustomLibCreateParams *params)
{
    if (!lib || !lib->set_init_params)
        return 1;
    return lib->set_init_params(lib->ctx, params);
}

int nvds_customlib_handle_event(NvDsCustomLib *lib, GstEvent *event)
{
    if (!lib || !lib->handle_event)
        return 1;
    return lib->handle_event(lib->ctx, event);
}

GstCaps *nvds_customlib_get_compatible_caps(NvDsCustomLib *lib, GstPadDirection direction,
                                            GstCaps *in_caps, GstCaps *other_caps)
{
    if (!lib || !lib->get_compatible_caps)
        return NULL;
    return lib->get_compatible_caps(lib->ctx, direction, in_caps, other_caps);
}

char *nvds_customlib_query(NvDsCustomLib *lib)
{
    if (!lib || !lib->query)
        return NULL;
    return lib->query(lib->ctx);
}

char *nvds_customlib_query_path(const char *path)
{
    void *dl;
    NvDsCustomLibQueryFn query;
    char *s;

    if (!path || path[0] == '\0')
        return NULL;
    dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!dl)
        return NULL;
    query = (NvDsCustomLibQueryFn)dlsym(dl, "QueryProperties");
    s = query ? query(NULL) : NULL;
    dlclose(dl);
    return s;
}
