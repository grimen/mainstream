/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDS_EVENT_MSG_PB_C_H
#define NVDS_EVENT_MSG_PB_C_H

#include "nvdsmeta_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Proto3 pack of NvDsEventMsgMeta per nvds_event_msg.proto (protobuf-c layout). */
gchar *nvds_event_msg_pb_pack(const NvDsEventMsgMeta *meta, guint *payload_size);

#ifdef __cplusplus
}
#endif
#endif
