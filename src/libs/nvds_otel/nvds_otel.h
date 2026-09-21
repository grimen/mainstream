/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_otel — Prometheus scrape + OTel-shaped export API.
 *
 * Metric names from DeepStream 9.0/9.1 DS_OpenTelemetry.html
 * ("Supported Prometheus Metrics"), not from NVIDIA binaries:
 *   stream_fps, stream_latency_milliseconds, stream_frame_number, stream_count
 *   cpu_utilization, gpu_utilization, ram_memory_gb, gpu_memory_gb
 *
 * C stand-in for DS GET_OPENTELEMETRY / GET_PROMETHEUS. Does not start
 * nvds_rest_server or serve /api/v1 (that is packet #203).
 */
#ifndef NVDS_OTEL_H
#define NVDS_OTEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NvDsOtel NvDsOtel;

typedef struct NvDsOtelConfig {
    const char *bind_host;     /* NULL → 127.0.0.1 */
    int bind_port;             /* 0 → ephemeral */
    const char *otlp_endpoint; /* NULL → Prometheus scrape only */
    const char *service_name;  /* NULL → "deepstream" (OTEL_SERVICE_NAME) */
} NvDsOtelConfig;

/* Bind Prometheus GET /metrics. Returns 0 and a ctx; -1 on error. */
int nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out);

void nvds_otel_stop(NvDsOtel *ctx);

/* Bound TCP port after start (for ephemeral bind_port=0). */
int nvds_otel_port(const NvDsOtel *ctx);

void nvds_otel_set_stream_fps(NvDsOtel *ctx, int source_id, double fps);
void nvds_otel_inc_stream_frames(NvDsOtel *ctx, int source_id, uint64_t n);
void nvds_otel_set_stream_frame_number(NvDsOtel *ctx, int source_id, int64_t n);
void nvds_otel_set_stream_count(NvDsOtel *ctx, int count);
void nvds_otel_set_stream_latency_ms(NvDsOtel *ctx, int source_id, double ms);

void nvds_otel_set_cpu_utilization(NvDsOtel *ctx, double pct);
void nvds_otel_set_gpu_utilization(NvDsOtel *ctx, double pct);
void nvds_otel_set_ram_memory_gb(NvDsOtel *ctx, double gb);
void nvds_otel_set_gpu_memory_gb(NvDsOtel *ctx, double gb);

/*
 * OTLP/HTTP JSON POST to otlp_endpoint (/v1/metrics).
 * Returns 0 on 2xx, -1 if unset/unreachable (no SDK; no remote collector required).
 */
int nvds_otel_export_otlp(NvDsOtel *ctx);

#ifdef __cplusplus
}
#endif
#endif
