/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// mainstream change (#501): getters return owned snapshots, and cleanup retains
// mutexes so concurrent readers/updaters can safely observe an empty store.
// Rebase record: patches/issue-501-rest-metrics-snapshots.patch.
#include "nvds_rest_metrics.h"
#include <string.h>

// ============================================================================
// Global shared data instances
// ============================================================================
NvDsFrameLatencySharedData g_shared_frame_latency_data = {};
NvDsCompLatencySharedData g_shared_comp_latency_data = {};

// Copy while the caller holds the corresponding shared-data mutex. Readers own
// the returned allocation, so updates and cleanup can replace the stored array.
template <typename T>
static T* nvds_copy_metrics(const T* data, guint count)
{
    T* snapshot = static_cast<T*>(g_try_malloc_n(count, sizeof(T)));
    if (snapshot) {
        memcpy(snapshot, data, sizeof(T) * count);
    }
    return snapshot;
}

// ============================================================================
// Frame Latency Functions
// ============================================================================

/**
 * Initialize the shared frame latency data structure
 */
__attribute__((constructor))
void nvds_init_shared_frame_latency_data(void)
{
    g_mutex_init(&g_shared_frame_latency_data.mutex);
    g_mutex_init(&g_shared_frame_latency_data.frame_metrics_mutex);

    g_shared_frame_latency_data.frame_latency_data = NULL;
    g_shared_frame_latency_data.fps_data = NULL;

    g_shared_frame_latency_data.frame_latency_count = 0;
    g_shared_frame_latency_data.fps_count = 0;

    g_shared_frame_latency_data.frame_latency_available = FALSE;
    g_shared_frame_latency_data.fps_data_available = FALSE;
}

/**
 * Cleanup the shared frame latency data structure
 */
void nvds_cleanup_shared_frame_latency_data(void)
{
    g_mutex_lock(&g_shared_frame_latency_data.mutex);

    if (g_shared_frame_latency_data.frame_latency_data) {
        g_free(g_shared_frame_latency_data.frame_latency_data);
        g_shared_frame_latency_data.frame_latency_data = NULL;
    }

    if (g_shared_frame_latency_data.fps_data) {
        g_free(g_shared_frame_latency_data.fps_data);
        g_shared_frame_latency_data.fps_data = NULL;
    }

    g_shared_frame_latency_data.frame_latency_count = 0;
    g_shared_frame_latency_data.fps_count = 0;
    g_shared_frame_latency_data.frame_latency_available = FALSE;
    g_shared_frame_latency_data.fps_data_available = FALSE;

    g_mutex_unlock(&g_shared_frame_latency_data.mutex);

    // These process-lifetime mutexes may still be used by concurrent callbacks.
    // Cleanup clears values, not synchronization primitives.
}

/**
 * Update shared frame latency data from nvdslogger
 */
void nvds_update_shared_frame_latency_data(NvDsMetricsFrameLatency* latency_data, guint count)
{
    if (!latency_data || count == 0) {
        return;
    }

    g_mutex_lock(&g_shared_frame_latency_data.mutex);

    // Free existing data
    if (g_shared_frame_latency_data.frame_latency_data) {
        g_free(g_shared_frame_latency_data.frame_latency_data);
        g_shared_frame_latency_data.frame_latency_data = NULL;
    }

    // Allocate new data
    g_shared_frame_latency_data.frame_latency_data =
        (NvDsMetricsFrameLatency*)g_malloc0(sizeof(NvDsMetricsFrameLatency) * count);

    if (g_shared_frame_latency_data.frame_latency_data) {
        memcpy(g_shared_frame_latency_data.frame_latency_data, latency_data,
               sizeof(NvDsMetricsFrameLatency) * count);
        g_shared_frame_latency_data.frame_latency_count = count;
        g_shared_frame_latency_data.frame_latency_available = TRUE;
    } else {
        g_shared_frame_latency_data.frame_latency_count = 0;
        g_shared_frame_latency_data.frame_latency_available = FALSE;
    }

    g_mutex_unlock(&g_shared_frame_latency_data.mutex);
}

/**
 * Get shared frame latency data
 */
NvDsMetricsFrameLatency* nvds_get_shared_frame_latency_data(guint* count)
{
    if (!count) {
        return NULL;
    }

    g_mutex_lock(&g_shared_frame_latency_data.mutex);

    NvDsMetricsFrameLatency* snapshot = NULL;
    *count = 0;
    if (g_shared_frame_latency_data.frame_latency_available &&
        g_shared_frame_latency_data.frame_latency_data &&
        g_shared_frame_latency_data.frame_latency_count) {
        snapshot = nvds_copy_metrics(g_shared_frame_latency_data.frame_latency_data,
                                     g_shared_frame_latency_data.frame_latency_count);
        if (snapshot) {
            *count = g_shared_frame_latency_data.frame_latency_count;
        }
    }
    g_mutex_unlock(&g_shared_frame_latency_data.mutex);
    return snapshot;
}

// ============================================================================
// Component Latency Functions
// ============================================================================

/**
 * Initialize the shared component latency data structure
 */
__attribute__((constructor))
void nvds_init_shared_comp_latency_data(void)
{
    g_mutex_init(&g_shared_comp_latency_data.mutex);
    g_mutex_init(&g_shared_comp_latency_data.comp_metrics_mutex);

    g_shared_comp_latency_data.comp_latency_data = NULL;
    g_shared_comp_latency_data.comp_latency_count = 0;
    g_shared_comp_latency_data.comp_latency_available = FALSE;
}

/**
 * Cleanup the shared component latency data structure
 */
void nvds_cleanup_shared_comp_latency_data(void)
{
    g_mutex_lock(&g_shared_comp_latency_data.mutex);

    if (g_shared_comp_latency_data.comp_latency_data) {
        g_free(g_shared_comp_latency_data.comp_latency_data);
        g_shared_comp_latency_data.comp_latency_data = NULL;
    }

    g_shared_comp_latency_data.comp_latency_count = 0;
    g_shared_comp_latency_data.comp_latency_available = FALSE;

    g_mutex_unlock(&g_shared_comp_latency_data.mutex);

    // These process-lifetime mutexes may still be used by concurrent callbacks.
    // Cleanup clears values, not synchronization primitives.
}

/**
 * Update shared component latency data
 */
void nvds_update_shared_comp_latency_data(NvDsMetricsCompLatency* latency_data, guint count)
{
    if (!latency_data || count == 0) {
        return;
    }

    g_mutex_lock(&g_shared_comp_latency_data.mutex);

    // Free existing data
    if (g_shared_comp_latency_data.comp_latency_data) {
        g_free(g_shared_comp_latency_data.comp_latency_data);
        g_shared_comp_latency_data.comp_latency_data = NULL;
    }

    // Allocate new data
    g_shared_comp_latency_data.comp_latency_data =
        (NvDsMetricsCompLatency*)g_malloc0(sizeof(NvDsMetricsCompLatency) * count);

    if (g_shared_comp_latency_data.comp_latency_data) {
        memcpy(g_shared_comp_latency_data.comp_latency_data, latency_data,
               sizeof(NvDsMetricsCompLatency) * count);
        g_shared_comp_latency_data.comp_latency_count = count;
        g_shared_comp_latency_data.comp_latency_available = TRUE;
    } else {
        g_shared_comp_latency_data.comp_latency_count = 0;
        g_shared_comp_latency_data.comp_latency_available = FALSE;
    }

    g_mutex_unlock(&g_shared_comp_latency_data.mutex);
}

/**
 * Get shared component latency data
 */
NvDsMetricsCompLatency* nvds_get_shared_comp_latency_data(guint* count)
{
    if (!count) {
        return NULL;
    }

    g_mutex_lock(&g_shared_comp_latency_data.mutex);

    NvDsMetricsCompLatency* snapshot = NULL;
    *count = 0;
    if (g_shared_comp_latency_data.comp_latency_available &&
        g_shared_comp_latency_data.comp_latency_data &&
        g_shared_comp_latency_data.comp_latency_count) {
        snapshot = nvds_copy_metrics(g_shared_comp_latency_data.comp_latency_data,
                                     g_shared_comp_latency_data.comp_latency_count);
        if (snapshot) {
            *count = g_shared_comp_latency_data.comp_latency_count;
        }
    }
    g_mutex_unlock(&g_shared_comp_latency_data.mutex);
    return snapshot;
}

// ============================================================================
// FPS Functions
// ============================================================================

/**
 * Update shared FPS data
 */
void nvds_update_shared_fps_data(NvDsMetricsFpsData* data, guint count)
{
    if (!data || count == 0) {
        return;
    }

    g_mutex_lock(&g_shared_frame_latency_data.mutex);

    // Free existing data
    if (g_shared_frame_latency_data.fps_data) {
        g_free(g_shared_frame_latency_data.fps_data);
        g_shared_frame_latency_data.fps_data = NULL;
    }

    // Allocate new data
    g_shared_frame_latency_data.fps_data =
        (NvDsMetricsFpsData*)g_malloc0(sizeof(NvDsMetricsFpsData) * count);

    if (g_shared_frame_latency_data.fps_data) {
        memcpy(g_shared_frame_latency_data.fps_data, data,
               sizeof(NvDsMetricsFpsData) * count);
        g_shared_frame_latency_data.fps_count = count;
        g_shared_frame_latency_data.fps_data_available = TRUE;
    } else {
        g_shared_frame_latency_data.fps_count = 0;
        g_shared_frame_latency_data.fps_data_available = FALSE;
    }

    g_mutex_unlock(&g_shared_frame_latency_data.mutex);
}

/**
 * Get shared FPS data
 */
NvDsMetricsFpsData* nvds_get_shared_fps_data(guint* count)
{
    if (!count) {
        return NULL;
    }

    g_mutex_lock(&g_shared_frame_latency_data.mutex);

    NvDsMetricsFpsData* snapshot = NULL;
    *count = 0;
    if (g_shared_frame_latency_data.fps_data_available &&
        g_shared_frame_latency_data.fps_data &&
        g_shared_frame_latency_data.fps_count) {
        snapshot = nvds_copy_metrics(g_shared_frame_latency_data.fps_data,
                                     g_shared_frame_latency_data.fps_count);
        if (snapshot) {
            *count = g_shared_frame_latency_data.fps_count;
        }
    }
    g_mutex_unlock(&g_shared_frame_latency_data.mutex);
    return snapshot;
}
