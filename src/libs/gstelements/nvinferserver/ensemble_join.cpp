/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "ensemble_join.h"

#include <stdio.h>
#include <string.h>

namespace {

int append_text(char *dst, size_t cap, size_t *used, const char *text)
{
    size_t n; /* ensemble_observe checked dst and made nonce and label non-NULL */
    n = strlen(text);
    if (*used + n + 1 > cap)
        return -1;
    memcpy(dst + *used, text, n);
    *used += n;
    dst[*used] = '\0';
    return 0;
}

int append_json(char *dst, size_t cap, size_t *used, const char *text)
{
    const unsigned char *p;
    char hex[8];
    if (append_text(dst, cap, used, "\"") != 0)
        return -1;
    for (p = reinterpret_cast<const unsigned char *>(text); *p; ++p) {
        if (*p == '"' || *p == '\\') {
            hex[0] = '\\';
            hex[1] = static_cast<char>(*p);
            hex[2] = '\0';
            if (append_text(dst, cap, used, hex) != 0)
                return -1;
        }
        else if (*p < 0x20) {
            snprintf(hex, sizeof hex, "\\u%04x", *p);
            if (append_text(dst, cap, used, hex) != 0)
                return -1;
        }
        else {
            hex[0] = static_cast<char>(*p);
            hex[1] = '\0';
            if (append_text(dst, cap, used, hex) != 0)
                return -1;
        }
    }
    return append_text(dst, cap, used, "\"");
}

}  // namespace

int ensemble_join(uint64_t run_id, uint64_t batch_id, const uint64_t *stream_ids, size_t n_streams,
                  const int32_t *counts, size_t n_counts, EnsembleJoinRecord *out, size_t cap,
                  size_t *n_out)
{
    if (!n_out)
        return ENSEMBLE_JOIN_ABSENT;
    *n_out = 0;
    if (!stream_ids || !counts || n_streams == 0 || n_counts == 0)
        return ENSEMBLE_JOIN_ABSENT;
    /* As the DeepStream sample processor's inferenceDone: the count tensor has
     * one entry per batch entry. The join is positional; in object mode
     * entries of one frame repeat its stream id, and each keeps its own
     * result. */
    if (n_streams != n_counts)
        return ENSEMBLE_JOIN_LENGTH;
    if (!out || cap < n_streams)
        return ENSEMBLE_JOIN_NOSPACE;
    for (size_t i = 0; i < n_streams; ++i) {
        out[i].run_id = run_id;
        out[i].batch_id = batch_id;
        out[i].index = static_cast<uint32_t>(i);
        out[i].stream_id = stream_ids[i];
        out[i].inference_count = counts[i];
    }
    *n_out = n_streams;
    return ENSEMBLE_JOIN_OK;
}

int ensemble_observe(uint64_t run_id, uint64_t batch_id, int64_t pid, const char *nonce,
                     const uint64_t *stream_ids, size_t n_streams, const int32_t *counts,
                     size_t n_counts, const char *const *labels, char *dst, size_t dst_cap,
                     size_t *n_records)
{
    EnsembleJoinRecord recs[64];
    size_t n = 0;
    size_t used = 0;
    if (n_streams > 64)
        return ENSEMBLE_JOIN_NOSPACE;
    int status =
        ensemble_join(run_id, batch_id, stream_ids, n_streams, counts, n_counts, recs, 64, &n);
    if (status != ENSEMBLE_JOIN_OK)
        return status;
    if (!dst || dst_cap == 0)
        return ENSEMBLE_JOIN_NOSPACE;
    dst[0] = '\0';
    if (!nonce)
        nonce = "";
    for (size_t i = 0; i < n; ++i) {
        char line[768];
        const char *label = (labels && labels[i]) ? labels[i] : "";
        /* Both lines fit: 32 literal bytes + 20 digits, and 72 literal bytes +
         * 3 x 20 + 10 + 11 digits = 153, against 768. */
        snprintf(line, sizeof line,
                 "{\"kind\":\"joined\",\"pid\":%lld,\"nonce\":", static_cast<long long>(pid));
        if (append_text(dst, dst_cap, &used, line) != 0)
            return ENSEMBLE_JOIN_NOSPACE;
        if (append_json(dst, dst_cap, &used, nonce) != 0)
            return ENSEMBLE_JOIN_NOSPACE;
        snprintf(line, sizeof line,
                 ",\"run_id\":%llu,\"batch_id\":%llu,\"index\":%u,\"stream_id\":%llu,"
                 "\"inference_count\":%d,\"label\":",
                 static_cast<unsigned long long>(recs[i].run_id),
                 static_cast<unsigned long long>(recs[i].batch_id), recs[i].index,
                 static_cast<unsigned long long>(recs[i].stream_id), recs[i].inference_count);
        if (append_text(dst, dst_cap, &used, line) != 0)
            return ENSEMBLE_JOIN_NOSPACE;
        if (append_json(dst, dst_cap, &used, label) != 0)
            return ENSEMBLE_JOIN_NOSPACE;
        if (append_text(dst, dst_cap, &used, "}\n") != 0)
            return ENSEMBLE_JOIN_NOSPACE;
    }
    if (n_records)
        *n_records = n;
    return ENSEMBLE_JOIN_OK;
}
