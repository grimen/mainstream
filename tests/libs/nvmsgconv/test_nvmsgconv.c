/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <stdio.h>
#include <string.h>

#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

int main(void)
{
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
    CHECK(ctx != NULL, "create");
    NvDsEventMsgMeta m;
    memset(&m, 0, sizeof m);
    m.objectId = (gchar *)"trk-7";
    m.objClassId = 0;
    m.frameId = 12;
    m.bbox.left = 10.5f;
    m.bbox.top = 20.f;
    m.bbox.width = 30.f;
    m.bbox.height = 40.f;
    NvDsEvent ev = {.eventType = 0, .metadata = &m};
    NvDsPayload *p = nvds_msg2p_generate(ctx, &ev, 1);
    CHECK(p != NULL && p->payload != NULL, "generate");
    CHECK(p->payloadSize == strlen((char *)p->payload), "size");
    CHECK(strstr((char *)p->payload, "trk-7") != NULL, "objectId");
    CHECK(strstr((char *)p->payload, "\"left\":10.5") != NULL, "bbox left");
    CHECK(strstr((char *)p->payload, "\"frameId\":12") != NULL, "frameId");
    nvds_msg2p_release(ctx, p);
    nvds_msg2p_ctx_destroy(ctx);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgconv: ok\n");
    return 0;
}
