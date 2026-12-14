/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * C++ IDSCustomLibrary adapter for the portable nvdsvideotemplate loader.
 *
 * CreateCustomAlgoCtx is called as IDSCustomLibrary *(*)(GObject *) with the
 * element, matching nvdscustomlib_factory.hpp. DSCustom_CreateParams reaches
 * the library only through SetInitParams. The frozen interface header names
 * cudaStream_t and GstBaseTransform without including them; those are
 * supplied here and the header is not edited.
 */
#include "customlib.h"

#include <dlfcn.h>
#include <string.h>

#include <exception>

typedef void *cudaStream_t;
#include "nvdscustomlib_interface.hpp"

static int map_result(BufferResult result)
{
    switch (result) {
        case BufferResult::Buffer_Ok:
            return NVDS_CUSTOM_BUFFER_OK;
        case BufferResult::Buffer_Drop:
            return NVDS_CUSTOM_BUFFER_DROP;
        case BufferResult::Buffer_Async:
            return NVDS_CUSTOM_BUFFER_ASYNC;
        case BufferResult::Buffer_Error:
            return NVDS_CUSTOM_BUFFER_ERROR;
    }
    return NVDS_CUSTOM_BUFFER_ERROR;
}

static void fill_ds_params(DSCustom_CreateParams *dst, NvDsCustomLibCreateParams *src)
{
    dst->m_element = src ? src->element : NULL;
    dst->m_inCaps = src ? src->in_caps : NULL;
    dst->m_outCaps = src ? src->out_caps : NULL;
    dst->m_gpuId = src ? src->gpu_id : 0;
    dst->m_cudaStream = NULL;
    dst->m_dummyMetaInsert = src ? src->dummy_meta_insert : FALSE;
    dst->m_fillDummyBatchMeta = src ? src->fill_dummy_batch_meta : FALSE;
}

extern "C" {

static void cxx_destroy(void *ctx)
{
    if (!ctx)
        return;
    /* IDSCustomLibrary::~IDSCustomLibrary() is implicitly noexcept. */
    delete static_cast<IDSCustomLibrary *>(ctx);
}

static int cxx_set_property(void *ctx, const char *key, const char *value)
{
    if (!ctx || !key)
        return 0;
    try {
        Property prop(key, value ? value : "");
        return static_cast<IDSCustomLibrary *>(ctx)->SetProperty(prop) ? 1 : 0;
    }
    catch (...) {
        return 0;
    }
}

static int cxx_set_init(void *ctx, NvDsCustomLibCreateParams *params)
{
    DSCustom_CreateParams ds;

    if (!ctx)
        return 0;
    memset(&ds, 0, sizeof(ds));
    fill_ds_params(&ds, params);
    try {
        return static_cast<IDSCustomLibrary *>(ctx)->SetInitParams(&ds) ? 1 : 0;
    }
    catch (...) {
        return 0;
    }
}

static int cxx_handle_event(void *ctx, GstEvent *event)
{
    if (!ctx)
        return 0;
    try {
        return static_cast<IDSCustomLibrary *>(ctx)->HandleEvent(event) ? 1 : 0;
    }
    catch (...) {
        return 0;
    }
}

static GstCaps *cxx_get_caps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                             GstCaps *other_caps)
{
    if (!ctx)
        return NULL;
    try {
        return static_cast<IDSCustomLibrary *>(ctx)->GetCompatibleCaps(direction, in_caps,
                                                                       other_caps);
    }
    catch (...) {
        return NULL;
    }
}

static int cxx_process(void *ctx, GstBuffer *inbuf)
{
    if (!ctx)
        return NVDS_CUSTOM_BUFFER_ERROR;
    try {
        return map_result(static_cast<IDSCustomLibrary *>(ctx)->ProcessBuffer(inbuf));
    }
    catch (...) {
        return NVDS_CUSTOM_BUFFER_ERROR;
    }
}

static char *cxx_query(void *ctx)
{
    if (!ctx)
        return NULL;
    try {
        /* Caller g_frees this. The library must have used g_malloc/g_strdup. */
        return static_cast<IDSCustomLibrary *>(ctx)->QueryProperties();
    }
    catch (...) {
        return NULL;
    }
}

gboolean nvds_customlib_bind_cxx(NvDsCustomLib *lib, NvDsCustomLibCreateParams *params,
                                 GError **err)
{
    typedef IDSCustomLibrary *(*CreateFn)(GObject *);
    CreateFn create;
    IDSCustomLibrary *obj = NULL;
    DSCustom_CreateParams ds;
    bool init_ok = true;

    if (!lib || !lib->dl) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "C++ custom library is not open");
        return FALSE;
    }
    create = (CreateFn)dlsym(lib->dl, "CreateCustomAlgoCtx");
    if (!create) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx missing in C++ custom library");
        return FALSE;
    }
    if (!params || !params->element) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "C++ CreateCustomAlgoCtx requires the element");
        return FALSE;
    }
    try {
        obj = create(G_OBJECT(params->element));
    }
    catch (const std::exception &ex) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx threw: %s", ex.what());
        return FALSE;
    }
    catch (...) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx threw");
        return FALSE;
    }
    if (!obj) {
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "CreateCustomAlgoCtx returned NULL");
        return FALSE;
    }

    memset(&ds, 0, sizeof(ds));
    fill_ds_params(&ds, params);
    /* Stock libraries start their worker inside SetInitParams. Open still
     * has null caps; set_caps is the call that carries both caps. Entering
     * the stock function here would pass null caps and then enter it again. */
    if (params->in_caps && params->out_caps) {
        try {
            init_ok = obj->SetInitParams(&ds);
        }
        catch (const std::exception &ex) {
            delete obj;
            g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                        "SetInitParams threw: %s", ex.what());
            return FALSE;
        }
        catch (...) {
            delete obj;
            g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                        "SetInitParams threw");
            return FALSE;
        }
    }
    if (!init_ok && params->in_caps && params->out_caps) {
        delete obj;
        g_set_error(err, g_quark_from_static_string("nvdsvideotemplate"), 1,
                    "SetInitParams returned false");
        return FALSE;
    }

    lib->ctx = obj;
    lib->destroy = cxx_destroy;
    lib->set_property = cxx_set_property;
    lib->set_init_params = cxx_set_init;
    lib->handle_event = cxx_handle_event;
    lib->get_compatible_caps = cxx_get_caps;
    lib->process = cxx_process;
    lib->cxx_abi = TRUE;
    lib->query = cxx_query;
    return TRUE;
}

} /* extern "C" */
