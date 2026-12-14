/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Test fixture: a custom payload-conversion library for nvmsgconv's msg2p-lib
 * property. It exports the nvds_msg2p_* entry points of nvmsgconv.h (the same
 * names the DeepStream 9.1 element resolves with dlsym) and encodes in each
 * payload which entry point produced it and what it was given, so the element
 * tests can observe the element's dispatch without depending on the JSON
 * schema of the built-in library.
 *
 * Payload text (one line, NUL-terminated, payloadSize excludes the NUL):
 *   generate:              "CUSTOM api=generate cfg=<file> type=<t> n=<size>
 *                           ids=<objectId,...> frame=<frameId> sensor=<sensorId>
 *                           comp=<componentId>"   (frame/sensor/comp from events[0])
 *   generate_multiple:     three payloads "CUSTOM api=generate_multiple i=<k> n=<size>"
 *   generate_new:          "CUSTOM api=generate_new cfg=<file> type=<t>
 *                           frame=<frame_num> obj=<object_id|-> media=<mediaType>"
 *   generate_multiple_new: three payloads "CUSTOM api=generate_multiple_new i=<k>"
 *
 * nvds_msg2p_ctx_create returns NULL for a config path containing "reject".
 * nvds_msg2p_release appends "release\n" to $CUSTOM_MSG2P_RELEASE_LOG when set.
 */
#include <glib.h>
#include <stdio.h>
#include <string.h>

#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

#define EXPORT __attribute__((visibility("default")))

static NvDsPayload *text_payload(gchar *s)
{
    NvDsPayload *p = g_new0(NvDsPayload, 1);
    p->payload = s;
    p->payloadSize = (guint)strlen(s);
    return p;
}

EXPORT NvDsMsg2pCtx *nvds_msg2p_ctx_create(const gchar *file, NvDsPayloadType type)
{
    if (file && strstr(file, "reject"))
        return NULL;
    NvDsMsg2pCtx *ctx = g_new0(NvDsMsg2pCtx, 1);
    ctx->payloadType = type;
    ctx->privData = g_strdup(file ? file : "-");
    return ctx;
}

EXPORT void nvds_msg2p_ctx_destroy(NvDsMsg2pCtx *ctx)
{
    if (!ctx)
        return;
    g_free(ctx->privData);
    g_free(ctx);
}

EXPORT NvDsPayload *nvds_msg2p_generate(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size)
{
    if (ctx && ctx->privData) {
        if (strstr((const char *)ctx->privData, "ret_null"))
            return NULL;
        if (strstr((const char *)ctx->privData, "ret_empty"))
            return g_new0(NvDsPayload, 1);
    }
    GString *ids = g_string_new(NULL);
    const NvDsEventMsgMeta *first = NULL;
    for (guint i = 0; events && i < size; i++) {
        const NvDsEventMsgMeta *m = events[i].metadata;
        if (i == 0)
            first = m;
        if (ids->len)
            g_string_append_c(ids, ',');
        g_string_append(ids, m && m->objectId ? m->objectId : "-");
    }
    gchar *s = g_strdup_printf(
        "CUSTOM api=generate cfg=%s type=%d n=%u ids=%s frame=%d sensor=%d comp=%d",
        (const char *)ctx->privData, (int)ctx->payloadType, size, ids->str,
        first ? first->frameId : -1, first ? first->sensorId : -1, first ? first->componentId : -1);
    g_string_free(ids, TRUE);
    return text_payload(s);
}

EXPORT NvDsPayload **nvds_msg2p_generate_multiple(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size,
                                                  guint *payloadCount)
{
    (void)ctx;
    (void)events;
    NvDsPayload **arr = g_new0(NvDsPayload *, 3);
    for (guint i = 0; i < 3; i++)
        arr[i] = text_payload(g_strdup_printf("CUSTOM api=generate_multiple i=%u n=%u", i, size));
    *payloadCount = 3;
    return arr;
}

EXPORT NvDsPayload *nvds_msg2p_generate_new(NvDsMsg2pCtx *ctx, void *metadataInfo)
{
    NvDsMsg2pMetaInfo *info = (NvDsMsg2pMetaInfo *)metadataInfo;
    NvDsFrameMeta *fm = (NvDsFrameMeta *)info->frameMeta;
    NvDsObjectMeta *om = (NvDsObjectMeta *)info->objMeta;
    gchar obj[32];
    if (om)
        g_snprintf(obj, sizeof obj, "%" G_GUINT64_FORMAT, om->object_id);
    else
        g_strlcpy(obj, "-", sizeof obj);
    return text_payload(g_strdup_printf(
        "CUSTOM api=generate_new cfg=%s type=%d frame=%d obj=%s media=%s",
        (const char *)ctx->privData, (int)ctx->payloadType, fm ? (int)fm->frame_num : -1, obj,
        info->mediaType ? info->mediaType : "-"));
}

EXPORT NvDsPayload **nvds_msg2p_generate_multiple_new(NvDsMsg2pCtx *ctx, void *metadataInfo,
                                                      guint *payloadCount)
{
    (void)ctx;
    (void)metadataInfo;
    NvDsPayload **arr = g_new0(NvDsPayload *, 3);
    for (guint i = 0; i < 3; i++)
        arr[i] = text_payload(g_strdup_printf("CUSTOM api=generate_multiple_new i=%u", i));
    *payloadCount = 3;
    return arr;
}

EXPORT void nvds_msg2p_release(NvDsMsg2pCtx *ctx, NvDsPayload *payload)
{
    (void)ctx;
    const char *log = g_getenv("CUSTOM_MSG2P_RELEASE_LOG");
    if (log) {
        FILE *f = fopen(log, "a");
        if (f) {
            fputs("release\n", f);
            fclose(f);
        }
    }
    if (!payload)
        return;
    g_free(payload->payload);
    g_free(payload);
}
