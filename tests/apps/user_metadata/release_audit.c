/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * Link-time observation of the unmodified sample's user-meta release callback.
 * --wrap only redirects the sample's call to nvds_add_user_meta_to_frame.
 */
#include "nvdsmeta.h"

#include <stdio.h>
#include <stdlib.h>

static NvDsMetaReleaseFunc sample_release;
static unsigned attached_count;
static unsigned released_count;
static unsigned freed_count;
static unsigned failures;

void __real_nvds_add_user_meta_to_frame(NvDsFrameMeta *frame_meta, NvDsUserMeta *user_meta);

static void report(void)
{
    printf("METADATA_RELEASE_AUDIT attached=%u released=%u freed=%u failures=%u\n", attached_count,
           released_count, freed_count, failures);
    fflush(stdout);
}

static void observed_release(gpointer data, gpointer user_data)
{
    NvDsUserMeta *meta = data;
    released_count++;
    if (!meta || !meta->user_meta_data || !sample_release) {
        failures++;
        return;
    }
    sample_release(data, user_data);
    if (meta->user_meta_data == NULL)
        freed_count++;
    else
        failures++;
}

void __wrap_nvds_add_user_meta_to_frame(NvDsFrameMeta *frame_meta, NvDsUserMeta *user_meta)
{
    if (attached_count == 0)
        atexit(report);
    attached_count++;
    if (!user_meta || !user_meta->base_meta.release_func) {
        failures++;
    }
    else {
        if (!sample_release)
            sample_release = user_meta->base_meta.release_func;
        else if (sample_release != user_meta->base_meta.release_func)
            failures++;
        user_meta->base_meta.release_func = observed_release;
    }
    __real_nvds_add_user_meta_to_frame(frame_meta, user_meta);
}
