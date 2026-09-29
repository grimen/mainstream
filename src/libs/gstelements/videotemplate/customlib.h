/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDS_CUSTOMLIB_H
#define NVDS_CUSTOMLIB_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

/* ProcessBuffer return codes (DS plugin doc Buffer_Ok / Drop / Async / Error). */
enum {
    NVDS_CUSTOM_BUFFER_OK = 0,
    NVDS_CUSTOM_BUFFER_DROP = 1,
    NVDS_CUSTOM_BUFFER_ASYNC = 2,
    NVDS_CUSTOM_BUFFER_ERROR = 3
};

typedef struct NvDsCustomLibCreateParams {
    GstBaseTransform *element;
    GstCaps *in_caps;
    GstCaps *out_caps;
    guint gpu_id;
    gboolean dummy_meta_insert;
    gboolean fill_dummy_batch_meta;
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

G_END_DECLS

#endif
