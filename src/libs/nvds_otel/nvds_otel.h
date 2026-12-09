/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_otel — Prometheus scrape + OTLP/HTTP JSON metrics export.
 *
 * Metric names from DeepStream 9.0/9.1 DS_OpenTelemetry.html
 * ("Supported Prometheus Metrics"), not from NVIDIA binaries:
 *   stream_fps, stream_latency_milliseconds, stream_frame_number, stream_count
 *   cpu_utilization, gpu_utilization, ram_memory_gb, gpu_memory_gb
 *
 * OTLP instruments follow the Apache-2.0 DS 9.1 OpenTelemetryClient
 * (src/utils/nvds_rest_server/opentelemetry_client.cpp). All are gauges:
 *   stream_fps           double  unit "fps"     per stream
 *   stream_latency       double  unit "ms"      per stream
 *   stream_frame_number  int     unit ""        per stream
 *   stream_count         int     unit "count"   metric_type="stream_count"
 *   system_metrics       double  unit "metrics" metric_type=ram_memory_gb |
 *                                  cpu_utilization | gpu_memory_gb | gpu_utilization
 * Per-stream attributes: source_id="source_<N>", sensor_name, sensor_id.
 * Resource: service.name. Scope: OTEL_SERVICE_NAME (else "app-meter"), "1.0.0".
 * A removed stream is exported once with -1 for its three per-stream
 * gauges, then dropped (so collector filters can drop it).
 *
 * Environment (read at nvds_otel_start; only when cfg->otlp_endpoint is NULL):
 *   RTVI_ENABLE_OTEL=true|1 or OTEL_SDK_DISABLED=false|0  enable OTLP export
 *   OTEL_METRICS_EXPORTER=none                            keep it disabled
 *   OTEL_EXPORTER_OTLP_METRICS_ENDPOINT                   URL used as-is
 *   OTEL_EXPORTER_OTLP_ENDPOINT                           base URL + /v1/metrics
 *     (default http://localhost:4318/v1/metrics)
 *   OTEL_METRIC_EXPORT_INTERVAL                           ms, default 60000
 * Always read:
 *   OTEL_SERVICE_NAME                                     when cfg->service_name is NULL
 *   OTEL_EXPORTER_OTLP_HEADERS, OTEL_EXPORTER_OTLP_METRICS_HEADERS
 *     "k=v,k2=v2", values percent-decoded; the METRICS_ variant wins per key.
 *
 * No retry: a failed export is dropped and the next interval exports fresh
 * values (DS builds opentelemetry-cpp without WITH_OTLP_RETRY_PREVIEW).
 * https:// is TLS (OpenSSL), not plaintext. Trust is the PEM file
 * OTEL_EXPORTER_OTLP_METRICS_CERTIFICATE, else OTEL_EXPORTER_OTLP_CERTIFICATE,
 * else the default CA store. A certificate path that does not load, or a
 * peer that fails verification, fails the export before any HTTP bytes are
 * written. OTEL_METRICS_EXPORTER=console writes one OTLP JSON document to
 * stdout per export. OTEL_METRICS_EXPORTER=none still disables export.
 * Bring-up: G9 refused https so a collector would see nothing; sending the
 * same bytes on a TCP socket would have been plaintext. Console used to
 * return before an endpoint was resolved, which also left export off.
 *
 * C stand-in for DS GET_OPENTELEMETRY / GET_PROMETHEUS. Does not start
 * nvds_rest_server or serve /api/v1 (that is nvds_rest_server's job).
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
    const char *otlp_endpoint; /* "host:port" or http:// URL; /v1/metrics appended if
                                  missing. NULL → env (above), else Prometheus only */
    const char *service_name;  /* NULL → OTEL_SERVICE_NAME, else "deepstream" */
    int export_interval_ms;    /* >0: export every N ms and once more on stop.
                                  0: OTEL_METRIC_EXPORT_INTERVAL when env-enabled,
                                  else only on nvds_otel_export_otlp() */
} NvDsOtelConfig;

/* Bind Prometheus GET /metrics. Returns 0 and a ctx; -1 on error. */
int nvds_otel_start(const NvDsOtelConfig *cfg, NvDsOtel **out);

/* Stops the periodic exporter (after one final export), then the server. */
void nvds_otel_stop(NvDsOtel *ctx);

/* Bound TCP port after start (for ephemeral bind_port=0). */
int nvds_otel_port(const NvDsOtel *ctx);

/* Resolved OTLP metrics URL, e.g. "http://localhost:4318/v1/metrics";
 * "" when OTLP export is disabled. */
const char *nvds_otel_otlp_endpoint(const NvDsOtel *ctx);

void nvds_otel_set_stream_fps(NvDsOtel *ctx, int source_id, double fps);
void nvds_otel_inc_stream_frames(NvDsOtel *ctx, int source_id, uint64_t n);
void nvds_otel_set_stream_frame_number(NvDsOtel *ctx, int source_id, int64_t n);
void nvds_otel_set_stream_count(NvDsOtel *ctx, int count);
void nvds_otel_set_stream_latency_ms(NvDsOtel *ctx, int source_id, double ms);

/* sensor_name / sensor_id attributes of a stream (NULL → ""). */
void nvds_otel_set_stream_sensor(NvDsOtel *ctx, int source_id, const char *sensor_name,
                                 const char *sensor_id);

/* Stream ended: gone from /metrics now; exported once more via OTLP with -1. */
void nvds_otel_remove_stream(NvDsOtel *ctx, int source_id);

void nvds_otel_set_cpu_utilization(NvDsOtel *ctx, double pct);
void nvds_otel_set_gpu_utilization(NvDsOtel *ctx, double pct);
void nvds_otel_set_ram_memory_gb(NvDsOtel *ctx, double gb);
void nvds_otel_set_gpu_memory_gb(NvDsOtel *ctx, double gb);

/*
 * One OTLP/HTTP JSON POST to the resolved endpoint.
 * Returns 0 on 2xx; -1 if disabled, unreachable or non-2xx (no SDK; no remote
 * collector required).
 */
int nvds_otel_export_otlp(NvDsOtel *ctx);

/* Mark every current stream removed. The next export sends -1 for a row
 * that is not written again; a setter for that source_id revives it. */
void nvds_otel_mark_streams_stale(NvDsOtel *ctx);

/* Replace the OTLP target and the periodic interval.
 * refresh_ms < 0 disables export (REST X-Refresh-Period: -1).
 * url NULL keeps the current target; a non-empty url is resolved the same
 * way as NvDsOtelConfig.otlp_endpoint (/v1/metrics appended unless present).
 * An empty target with refresh_ms >= 0 uses the default OTLP URL.
 * Returns 0, or -1 when url is unusable (including an https certificate
 * file that does not load). */
int nvds_otel_reconfigure(NvDsOtel *ctx, int refresh_ms, const char *url);

#ifdef __cplusplus
}
#endif
#endif
