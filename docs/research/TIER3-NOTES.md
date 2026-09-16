# Tier-3 Notes (just-in-time specs, pre-cut)

Small artifacts bundled so each future packet links here instead of re-deriving.

## 1. GstAnalytics bridge (optional, post-v1)

Field-mapping draft `NvDsObjectMeta → GstAnalyticsODMtd` + tracker → `GstAnalyticsTrackingMtd`: obj `bbox`/`confidence`/`class_id`/`object_id` map 1:1; classifier metas → `GstAnalyticsClsMtd` (relationship "classified-by"). Value: our elements become consumable by vanilla-GStreamer analytics pipelines (upstream goodwill). Cost: one GstMeta copy at a boundary element (opt-in property `analytics-bridge=true`). **Decide post-v1** — no dual-write of NvDs metas.

## 2. Observability (nvds_logger shim + stats)

- `libnvds_logger` shim (A10) routes to GStreamer gst_debug categories by default; spdlog backend optional at build.
- Fork already carries OTel + Prometheus hooks (`includes/opentelemetry`, `prometheus`) — our images ship `deepstream-otelcol` equivalent config as docs; no new code.
- `misc_frame_info` latency plumbing via A10's shared-memory family → feeds `deepstream-app`-style perf tables and Savant's `stat_logger` (verified surface in SAVANT-CONTRACT §3).

## 3. Fuzz extension (beyond A5)

Same corpus+runner recipe as A5 applied to: `nvstreammux` mux-config parser, `nvtracker` NvMOT custom-config parsing (A2/A11), `nvdsanalytics` config, `nvdsmetamux` config. Seed corpora per parser; AFL++ persistent mode where parsers allow; coverage-growth gate in weekly CI job (not per-PR).

## 4. Migration guide outline ("from DeepStream to <name>")

1. Install map (`/opt/nvidia/deepstream/...` → our mirror path — identical layout, so most paths *don't* change).
2. What works unchanged: element names/properties, nvinfer config files, pyds imports (pyds-lite subset table), NvDs C API, msgconv/broker configs, Docker (device flags differ — table).
3. What differs: GPU selection semantics (MULTI-GPU.md), NVMM↔VA memory model notes, closed-set exclusions list (RELEASE-POLICY §4), Jetson-specific properties no-op'd (documented per nvv4l2-properties.md).
4. Validation: run your pipeline under goldens-diff harness — automated parity report.

## 5. deepstream-app conformance runbook (Phase 4 skeleton)

Steps (corpus generated on T4 first): stock `deepstream-app` build against our libs → sample configs in difficulty order (test1-style single source → source30_1080p multi → tracker configs w/ A2/A11 → msgconv/broker end-to-end) → known-substitution list (TAO models → OMZ/ONNX equivalents from inference NOTES §model-matrix) → each config's expected output captured on T4 as the local golden. Blocker taxonomy: missing-element / missing-property / behavior-diff / model-unavailable — each routed to its owning packet.

## 6. Naming decision doc (input for legal)

Criteria: trademark-clearable in US/EU (goods class 9/42), PyPI + GitHub org free (checked set in ecosystem/NOTES §3 — `streamds`, `opendstream`, `openvideostream` free at 2026-09-16), pronounceable, no `nv`/`cuda` echoes, .dev/.io domain available. Process: shortlist 5 → counsel screening → reserve handles same day. **Decision 2026-09-17: `mainstream`** (passes all criteria incl. free PyPI+GitHub; legal pass remains). Repo: github.com/grimen/mainstream.
