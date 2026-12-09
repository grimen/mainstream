/* SPDX-License-Identifier: Apache-2.0 */
/* Frame source -> metadata emission contract, independent of GPU execution. */
#include "latency_state.h"
#include <math.h>
#include <stdio.h>

static int failures;
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL latency contract line %d\n", __LINE__);                          \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void)
{
    LatencyState state;
    CHECK(latency_init(&state, 2, 128));
    CHECK(isnan(latency_percentile(&state, 0.99)));
    CHECK(!latency_complete(&state));
    CHECK(latency_offer(&state, 0, 0, 100, 0));
    CHECK(latency_emit(&state, 0, 0, 10000));
    CHECK(state.record_count == 0); /* Warm-up must not fill the measured distribution. */
    for (unsigned i = 0; i < 100; i++) {
        unsigned source = i % 2;
        CHECK(latency_offer(&state, source, i, 1000, 1));
        CHECK(latency_emit(&state, source, i, 1001 + i));
    }
    CHECK(latency_complete(&state));
    CHECK(latency_percentile(&state, 0.50) == 50);
    CHECK(latency_percentile(&state, 0.99) == 99);
    CHECK(state.sources[0].measured_offered == 50 && state.sources[1].measured_emitted == 50);
    CHECK(latency_restart(&state));
    CHECK(latency_offer(&state, 0, 0, 20000, 1));
    CHECK(latency_emit(&state, 0, 0, 20100)); /* Repeated file PTS is valid after drain. */
    CHECK(latency_complete(&state));
    latency_destroy(&state);
    CHECK(latency_init(&state, 2, 2));
    CHECK(latency_observe_unpaced(&state, 0, 7, 100, 0));
    CHECK(state.record_count == 0);
    CHECK(latency_observe_unpaced(&state, 0, 7, 110, 1));
    CHECK(latency_observe_unpaced(&state, 1, 8, 120, 1));
    CHECK(state.record_count == 2 && state.pending_count == 0);
    CHECK(state.sources[0].measured_emitted == 1);
    CHECK(isnan(latency_percentile(&state, 0.99))); /* No source time, no latency. */
    CHECK(!latency_observe_unpaced(&state, 0, 9, 130, 1));
    CHECK(state.errors == 1);
    latency_destroy(&state);

    CHECK(latency_init(&state, 1, 4));
    CHECK(latency_offer(&state, 0, 7, 100, 1));
    CHECK(!latency_offer(&state, 0, 7, 101, 1)); /* Never relabel an in-flight frame. */
    CHECK(latency_emit(&state, 0, 7, 110));
    CHECK(!latency_emit(&state, 0, 7, 111)); /* Duplicate output is an error. */
    CHECK(!latency_complete(&state));
    latency_destroy(&state);

    CHECK(latency_init(&state, 1, 4));
    CHECK(latency_offer(&state, 0, 1, 100, 1));
    CHECK(!latency_restart(&state)); /* EOS cannot erase an unmatched measured frame. */
    CHECK(!latency_complete(&state));
    CHECK(!latency_emit(&state, 1, 1, 120));
    CHECK(!latency_emit(&state, 0, 1, 99)); /* Invalid clock ordering remains a failed sample. */
    CHECK(!latency_complete(&state));
    latency_destroy(&state);

    CHECK(latency_init(&state, 1, 2));
    for (unsigned i = 0; i < 3; i++) {
        CHECK(latency_offer(&state, 0, i, 0, 1));
        CHECK(latency_emit(&state, 0, i, 10) == (i < 2));
    }
    CHECK(state.record_count == 2 && !latency_complete(&state));
    CHECK(isnan(latency_percentile(&state, NAN)));
    latency_destroy(&state);
    CHECK(!latency_init(&state, 0, 10));
    CHECK(!latency_init(&state, 17, 10));
    CHECK(!latency_init(&state, 1, 0));
    printf("latency contract failures=%d\n", failures);
    return failures ? 1 : 0;
}
