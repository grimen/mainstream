/* SPDX-License-Identifier: Apache-2.0 */
/* Total lifecycle timing guards against shifting reset work out of acquire. */
#include "nvdsmeta.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "cpu_warm.h"
static unsigned long long now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC_RAW, &t));
    return (unsigned long long)t.tv_sec * 1000000000 + t.tv_nsec;
}
int main(void)
{
    NvDsBatchMeta *b = nvds_create_batch_meta(4);
    NvDsFrameMeta *f = nvds_acquire_frame_meta_from_pool(b);
    nvds_add_frame_meta_to_batch(b, f);
    unsigned n = 100000;
    unsigned long long warmed = cpu_warm();
    unsigned long long start = now();
    for (unsigned i = 0; i < n; ++i) {
        NvDsDisplayMeta *d = nvds_acquire_display_meta_from_pool(b);
        assert(d && !d->num_rects && !d->rect_params[0].left && !d->misc_osd_data[0]);
        d->num_rects = 1;
        d->rect_params[0].left = 123;
        d->misc_osd_data[0] = 77;
        nvds_add_display_meta_to_frame(f, d);
        nvds_remove_display_meta_from_frame(f, d);
    }
    unsigned long long elapsed = now() - start;
    /* One clock pair spans the whole cycle, so no calibration is recorded. */
    printf("CYCLE_JSON {\"operations\":%u,\"elapsed_ns\":%llu,\"cpu_warmup_ns\":%llu}\n", n,
           elapsed, warmed);
    nvds_destroy_batch_meta(b);
}
