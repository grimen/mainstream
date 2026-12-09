/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Round-trip one nv.Frame through schema_pb2 before any GPU run. */
#include "nvmsgconv.h"

#include <stdio.h>
#include <string.h>

int main(void)
{
    NvDsEventMsgMeta meta;
    NvDsEvent event;
    NvDsMsg2pCtx *ctx;
    NvDsPayload *payload;
    memset(&meta, 0, sizeof meta);
    meta.frameId = 7;
    meta.trackingId = 3;
    meta.objectId = (gchar *)"Person";
    meta.sensorStr = (gchar *)"Camera1";
    meta.has3DTracking = 1;
    meta.singleView3DTracking.ptWorldFeet[0] = 1.25f;
    meta.singleView3DTracking.ptWorldFeet[1] = -2.5f;
    memset(&event, 0, sizeof event);
    event.metadata = &meta;
    ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF);
    payload = nvds_msg2p_generate(ctx, &event, 1);
    if (!ctx || !payload || !payload->payload || payload->payloadSize == 0)
        return 1;
    if (fwrite(payload->payload, 1, payload->payloadSize, stdout) != payload->payloadSize)
        return 1;
    nvds_msg2p_release(ctx, payload);
    nvds_msg2p_ctx_destroy(ctx);
    return 0;
}
