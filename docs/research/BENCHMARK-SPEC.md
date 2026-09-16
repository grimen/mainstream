# Benchmark Methodology Specification

**Replaces:** v0.1 §14 estimates · **Owner:** B4 seeds → Phase-5 release benchmark run

## 1. Metrics (fixed vocabulary, used in every report)

| Metric | Definition |
|---|---|
| `decode_streams_max(codec,res)` | Max parallel streams sustaining realtime (1.0×) decode w/o frame drops |
| `infer_fps(model,precision,bs)` | Sustained inference-only FPS (provider micro-bench, 3-run median) |
| `pipeline_fps(source_cfg)` | End-to-end batch throughput of the reference pipeline |
| `pipeline_latency_p50/p99` | Frame source→meta-emission latency |
| `zero_copy_ratio` | Frames through decode→infer with 0 system-memory copies (via `NvVaBackendStats`) |
| `gc_meta_overhead` | Batch-meta acquire/release cost (ns/op) |

## 2. Reference pipeline (frozen; any change = new baseline series)

`N sources (H.264 1080p/4K sample set, looped) → decoder → nvstreammux(bs=B) → nvinfer(YOLOv8s fp16) → [nvtracker] → fakesink-with-msgconv-probe` — `B ∈ {1,4,8}`, `N ∈ {1,4,16}` matrix; tracker on/off variants.

## 3. Hardware & baseline policy

- Every AMD number labels the GPU (RDNA3 dev box vs MI2xx vs MI3xx — MI250X reports per-die).
- NVIDIA comparison side: DS perf-guide published numbers (citable) *plus* T4-CI measured runs for pipeline-level shapes T4 can sustain.
- Perf runs pin: ROCm version, MIGraphX version, clocks via rocm-smi sampling, power; environment manifest committed with results.

## 4. Procedure

3-run median after 1 warmup run; 5-minute sustained window per cell; rocm-smi/telemetry sampled at 1 Hz; results as structured JSON → rendered tables (no hand-typed numbers). Regression tracking against previous series in CI artifacts (perf job optional-run, not per-PR).

## 5. Success thresholds (from spec §12 targets, now measurable)

v1 targets: infer_fps ≥ 0.8× NVIDIA same-class; pipeline_latency_p99 ≤ 1.5× NVIDIA; zero_copy_ratio ≥ 95% in the reference pipeline; no perf claim published without a committed manifest + reproducible command line.
