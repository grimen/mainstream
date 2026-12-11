/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Join one inference batch's stream ids with that batch's INFERENCE_COUNT.
 * Both arrays are the values already in hand. This does not read log lines. */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum EnsembleJoinStatus {
    ENSEMBLE_JOIN_OK = 0,
    ENSEMBLE_JOIN_ABSENT = 1,
    ENSEMBLE_JOIN_LENGTH = 2,
    /* 3 was "stream id not unique": object mode repeats stream ids. */
    ENSEMBLE_JOIN_NOSPACE = 4
};

struct EnsembleJoinRecord {
    uint64_t run_id;
    uint64_t batch_id;
    uint32_t index;
    uint64_t stream_id;
    int32_t inference_count;
};

int ensemble_join(uint64_t run_id, uint64_t batch_id, const uint64_t *stream_ids, size_t n_streams,
                  const int32_t *counts, size_t n_counts, EnsembleJoinRecord *out, size_t cap,
                  size_t *n_out);

/* One JSON object per joined result. labels may be null. */
int ensemble_observe(uint64_t run_id, uint64_t batch_id, int64_t pid, const char *nonce,
                     const uint64_t *stream_ids, size_t n_streams, const int32_t *counts,
                     size_t n_counts, const char *const *labels, char *dst, size_t dst_cap,
                     size_t *n_records);
