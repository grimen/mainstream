/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDS_CUSTOMLIB_H
#define NVDS_CUSTOMLIB_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

/* ProcessBuffer return codes (DS plugin doc Buffer_Ok / Drop / Async / Error).
 * Mapped explicitly from IDSCustomLibrary::BufferResult. Do not assume the
 * C++ enum's ordinal matches these values. */
enum {
    NVDS_CUSTOM_BUFFER_OK = 0,
    NVDS_CUSTOM_BUFFER_DROP = 1,
    NVDS_CUSTOM_BUFFER_ASYNC = 2,
    NVDS_CUSTOM_BUFFER_ERROR = 3
};

/* Which CreateCustomAlgoCtx signature open() may call.
 * AUTO (0) is the zero default so a memset caller's struct stays on auto
 * and dsexample does not need a source change. */
enum {
    NVDS_CUSTOMLIB_ABI_AUTO = 0,
    NVDS_CUSTOMLIB_ABI_C = 1,
    NVDS_CUSTOMLIB_ABI_CXX = 2
};

/*
 * Constructor contract.
 *
 * nvdscustomlib_factory.hpp resolves CreateCustomAlgoCtx as
 * IDSCustomLibrary *(*)(GObject *) and calls it with the element. The bundled
 * sample declares IDSCustomLibrary *(*)(DSCustom_CreateParams *) and ignores
 * the pointer. Those are different functions that happen to share a symbol
 * name. This loader never casts one signature onto the other and never picks
 * one because of that symbol's name.
 *
 * Selection uses the rest of the ABI:
 *   ProcessBuffer and DestroyCustomAlgoCtx both exported
 *     -> C callback ABI. CreateCustomAlgoCtx(NvDsCustomLibCreateParams *).
 *   neither exported
 *     -> C++ IDSCustomLibrary. CreateCustomAlgoCtx(GObject *element).
 *        DSCustom_CreateParams is delivered only by the virtual SetInitParams.
 *   exactly one exported
 *     -> error "incomplete C callback ABI". CreateCustomAlgoCtx is not called.
 * Explicit C without both markers, or explicit C++ when either marker is
 * present, fails before the call.
 *
 * A C++ QueryProperties() return is g_free'd by the existing query path.
 * Implementations must return g_malloc/g_strdup memory, not new[].
 * GetCompatibleCaps owns the other_caps it is given, as in DeepStream, which
 * calls it from fixate_caps (sources/gst-plugins/gst-nvdsvideotemplate), and
 * returns a caller-owned caps reference.
 */
typedef struct NvDsCustomLibCreateParams {
    GstBaseTransform *element;
    GstCaps *in_caps;
    GstCaps *out_caps;
    guint gpu_id;
    gboolean dummy_meta_insert;
    gboolean fill_dummy_batch_meta;
    int abi;
} NvDsCustomLibCreateParams;

typedef void *(*NvDsCustomLibCreateFn)(NvDsCustomLibCreateParams *params);
typedef void (*NvDsCustomLibDestroyFn)(void *ctx);
typedef int (*NvDsCustomLibSetPropertyFn)(void *ctx, const char *key, const char *value);
typedef int (*NvDsCustomLibSetInitParamsFn)(void *ctx, NvDsCustomLibCreateParams *params);
typedef int (*NvDsCustomLibHandleEventFn)(void *ctx, GstEvent *event);
/* Returns a full-reference caps; the caller owns it. Input caps are borrowed. */
typedef GstCaps *(*NvDsCustomLibGetCompatibleCapsFn)(void *ctx, GstPadDirection direction,
                                                     GstCaps *in_caps, GstCaps *other_caps);
typedef int (*NvDsCustomLibProcessFn)(void *ctx, GstBuffer *inbuf);
typedef char *(*NvDsCustomLibQueryFn)(void *ctx);

typedef struct NvDsCustomLib {
    void *dl;
    void *ctx;
    NvDsCustomLibDestroyFn destroy;
    NvDsCustomLibSetPropertyFn set_property;
    NvDsCustomLibSetInitParamsFn set_init_params;
    NvDsCustomLibHandleEventFn handle_event;
    NvDsCustomLibGetCompatibleCapsFn get_compatible_caps;
    NvDsCustomLibProcessFn process;
    NvDsCustomLibQueryFn query;
    gboolean cxx_abi;
} NvDsCustomLib;

/* path NULL/empty: builtin identity (no dlopen). Otherwise require CreateCustomAlgoCtx. */
gboolean nvds_customlib_open(NvDsCustomLib *lib, const char *path,
                             NvDsCustomLibCreateParams *params, GError **err);
void nvds_customlib_close(NvDsCustomLib *lib);
int nvds_customlib_process(NvDsCustomLib *lib, GstBuffer *inbuf);
int nvds_customlib_set_property(NvDsCustomLib *lib, const char *key, const char *value);
int nvds_customlib_set_init_params(NvDsCustomLib *lib, NvDsCustomLibCreateParams *params);
int nvds_customlib_handle_event(NvDsCustomLib *lib, GstEvent *event);
GstCaps *nvds_customlib_get_compatible_caps(NvDsCustomLib *lib, GstPadDirection direction,
                                            GstCaps *in_caps, GstCaps *other_caps);
char *nvds_customlib_query(NvDsCustomLib *lib);
char *nvds_customlib_query_path(const char *path);

/* dl is already open. Resolves CreateCustomAlgoCtx as IDSCustomLibrary *(*)(GObject *),
 * calls it with the element, then SetInitParams. Does not dlclose. */
gboolean nvds_customlib_bind_cxx(NvDsCustomLib *lib, NvDsCustomLibCreateParams *params,
                                 GError **err);

G_END_DECLS

#endif
