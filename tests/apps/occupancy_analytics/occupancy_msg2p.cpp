/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <glib.h>

#include <cstdio>
#include <cstring>

#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

extern "C" NvDsMsg2pCtx *nvds_msg2p_ctx_create(const gchar *, NvDsPayloadType)
{
    return g_new0(NvDsMsg2pCtx, 1);
}

extern "C" void nvds_msg2p_ctx_destroy(NvDsMsg2pCtx *ctx)
{
    g_free(ctx);
}

extern "C" NvDsPayload *nvds_msg2p_generate(NvDsMsg2pCtx *, NvDsEvent *events, guint size)
{
    if (!events || !size || !events[0].metadata)
        return nullptr;
    const auto *meta = static_cast<const NvDsEventMsgMeta *>(events[0].metadata);
    std::fprintf(stderr, "OCCUPANCY_ANALYTICS_MSG2P source=%u entry=%u exit=%u occupancy=%u\n",
                 meta->source_id, meta->lccum_cnt_entry, meta->lccum_cnt_exit, meta->occupancy);
    auto *payload = g_new0(NvDsPayload, 1);
    payload->payload = g_strdup_printf(
        "{\"source\":%u,\"entry\":%u,\"exit\":%u,\"occupancy\":%u,\"event\":\"%s\"}",
        meta->source_id, meta->lccum_cnt_entry, meta->lccum_cnt_exit, meta->occupancy,
        meta->type == NVDS_EVENT_ENTRY  ? "entry"
        : meta->type == NVDS_EVENT_EXIT ? "exit"
                                        : "other");
    payload->payloadSize =
        static_cast<guint>(std::strlen(static_cast<const gchar *>(payload->payload)));
    return payload;
}

extern "C" NvDsPayload **nvds_msg2p_generate_multiple(NvDsMsg2pCtx *ctx, NvDsEvent *events,
                                                      guint size, guint *payloadCount)
{
    if (!payloadCount)
        return nullptr;
    *payloadCount = 0;
    auto **payloads = g_new0(NvDsPayload *, size);
    for (guint i = 0; i < size; ++i) {
        NvDsPayload *payload = nvds_msg2p_generate(ctx, events + i, 1);
        if (payload)
            payloads[(*payloadCount)++] = payload;
    }
    return payloads;
}

extern "C" NvDsPayload *nvds_msg2p_generate_new(NvDsMsg2pCtx *ctx, void *metadataInfo)
{
    const auto *info = static_cast<const NvDsMsg2pMetaInfo *>(metadataInfo);
    const auto *frame = info ? static_cast<const NvDsFrameMeta *>(info->frameMeta) : nullptr;
    if (!frame)
        return nullptr;
    for (NvDsMetaList *item = frame->frame_user_meta_list; item; item = item->next) {
        const auto *user = static_cast<const NvDsUserMeta *>(item->data);
        if (user && user->base_meta.meta_type == NVDS_EVENT_MSG_META) {
            NvDsEvent event{};
            event.metadata = static_cast<NvDsEventMsgMeta *>(user->user_meta_data);
            return nvds_msg2p_generate(ctx, &event, 1);
        }
    }
    return nullptr;
}

extern "C" NvDsPayload **nvds_msg2p_generate_multiple_new(NvDsMsg2pCtx *ctx, void *metadataInfo,
                                                          guint *payloadCount)
{
    if (!payloadCount)
        return nullptr;
    NvDsPayload *payload = nvds_msg2p_generate_new(ctx, metadataInfo);
    *payloadCount = payload ? 1 : 0;
    auto **payloads = g_new0(NvDsPayload *, 1);
    payloads[0] = payload;
    return payloads;
}

extern "C" void nvds_msg2p_release(NvDsMsg2pCtx *, NvDsPayload *payload)
{
    if (!payload)
        return;
    g_free(payload->payload);
    g_free(payload);
}
