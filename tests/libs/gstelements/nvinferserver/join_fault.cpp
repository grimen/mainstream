/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * -Wl,--wrap of the C++ ensemble_join for the processor-probe test. The
 * wrapped symbol is the Itanium-mangled name, so the wrapper and the real
 * function are bound through asm labels.
 */
#include "join_fault.h"

#include "ensemble_join.h"

#define JOIN_SYM "_Z13ensemble_joinmmPKmmPKimP18EnsembleJoinRecordmPm"

int real_ensemble_join(uint64_t, uint64_t, const uint64_t *, size_t, const int32_t *, size_t,
                       EnsembleJoinRecord *, size_t, size_t *) __asm__("__real_" JOIN_SYM);
int wrap_ensemble_join(uint64_t, uint64_t, const uint64_t *, size_t, const int32_t *, size_t,
                       EnsembleJoinRecord *, size_t, size_t *) __asm__("__wrap_" JOIN_SYM);

namespace {

int g_armed;

}  // namespace

int wrap_ensemble_join(uint64_t run_id, uint64_t batch_id, const uint64_t *stream_ids,
                       size_t n_streams, const int32_t *counts, size_t n_counts,
                       EnsembleJoinRecord *out, size_t cap, size_t *n_out)
{
    if (g_armed) {
        *n_out = 0;
        return ENSEMBLE_JOIN_LENGTH;
    }
    return real_ensemble_join(run_id, batch_id, stream_ids, n_streams, counts, n_counts, out, cap,
                              n_out);
}

extern "C" void join_fault_arm(int on)
{
    g_armed = on;
}
