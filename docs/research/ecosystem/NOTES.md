# Ecosystem Notes — Savant/pyds gap, naming, CI, benchmarks (no-GPU research)

**Date:** 2026-09-16 · refs: `../../refs/Savant` (insight-platform/Savant @ HEAD), `../../refs/deepstream_python_apps`

## 1. Savant dependency analysis (Phase-4 contract)

- **pyds throughout**: `savant/deepstream/metadata.py`, `meta/{frame,object}.py`, `pyfunc.py`, `opencv_utils.py`, `source_output.py`, `utils/stat_logger.py` — frame/object meta access, user meta, and GPU frame mapping (OpenCV/CuPy paths).
- **Elements referenced in code**: `nvvideoconvert` (sink path), `nvv4l2h26xenc` (encoder — note the *combined* h26x element, not just h264/h265 separately — our encode contract must include it).
- Pipeline elements come from YAML via their element factory — full inventory at bring-up time; expected set: `nvinfer`, `nvtracker`, `nvstreammux(+demux)`, `nvdsosd`, `nvvideoconvert`, `nvv4l2h26xenc`, `nvmultiurisrcbin`/`nvurisrcbin`, `nvmsgconv/broker` (adapters), `nvdsanalytics`, pyfunc (their own).
- **Version pin:** Savant images track DeepStream 7.1 (0.6.0-7.1 tags). Gap DS 7.1 → 9.1: primarily additive (nvstreammux new muxer default, encoder element names, service-maker additions). Mitigation: our API baseline is 9.1 but keep 7.1-era names/props alive where cheap (`nvv4l2h264enc`+`nvv4l2h265enc`+`nvv4l2h26xenc` all registered).
- **savant-rs**: pure Rust, metadata conversion at boundaries — unaffected by our runtime (it consumes pyds/NvDs API we preserve).

## 2. pyds surface (from deepstream_python_apps, cloned)

- Bindings: 13 `bind*.cpp` modules (meta, gstnvdsmeta, nvbufsurface, nvdsinfer, osd, analytics, roi, tracker, opticalflow, preprocess, schema, functions, meta360).
- Deprecated officially in DS 9.x docs ("Python Sample Apps and Bindings Source Details (Deprecated)") — pinned by `deepstream_libraries` wheel now; our pyds-lite targets the classic pyds API regardless (that's what the installed base uses).
- Hot-function census (from apps usage) recorded in contracts/README.md §A6.

## 3. Project naming — DECIDED 2026-09-17: `mainstream` (pending legal pass)

Chosen from the checked set: free on PyPI + GitHub at decision time; tagline "DeepStream for mainstream hardware" — vendor-free by construction (spec §2 multi-vendor architecture). Historical survey below.

Free on **both** PyPI and GitHub org (HTTP 404 on both):

- `streamds` ← strongest short candidate (used as interim repo name 2026-09-16→17)
- `opendstream`
- `openvideostream`
- `gstopenanalytics`
- `nvds-open`

Taken: `opends`, `streamforge`, `dsopen` (GitHub). Final pick needs trademark counsel (esp. anything echoing "DeepStream"); `nvds-open` probably too close to NVIDIA marks. **Superseded:** `mainstream` selected 2026-09-17; remaining action = counsel screening + domain/handle reservation (TIER3-NOTES §6).

## 4. CI topology (decided)

- **NVIDIA reference side:** GitHub-hosted GPU runners (T4, free for public repos, Linux) — run the fork's stock build (reference behavior), golden-metadata corpus generation, and the **negative-build test** (build with `deepstream-binaries` absent → assert failure set == CLOSED-SET.md list). Workflow draft: `../ci/nv-reference.yml`.
- **AMD side:** no GitHub-hosted AMD GPU; use Namespace or RunsOn AMD runners, or a single self-hosted MI210/RX 7900. Start self-hosted-cheap (one RX 7900 XTX dev box + rent MI300X hours for perf milestones).
- **Boundary guard:** CI job greps link lines of all built artifacts against CLOSED-SET.md names — fails PR on any new closed-lib edge.

## 5. Benchmark literature

Public MI300X benchmarks are LLM-centric (vLLM etc.; MI300X ≈ H100-competitive memory-bound; FP16 GEMM ~85% software efficiency — arXiv 2510.27583). **No public MIGraphX vs TensorRT detection-model head-to-head** → our Phase 0/2 measurements are the source of truth; cite NVIDIA's published DS perf guide for the reference side.
