# Project Plan: DeepStream-Compatible Runtime on ROCm

**Version:** 0.2-draft (supersedes `~/Downloads/savant-amd-spec.md` premise)
**Date:** 2026-09-16
**Status:** Planning

---

## 1. Goal & Strategy

**Goal:** A hardware-neutral runtime implementing the NVIDIA DeepStream API/SDK surface, running on AMD GPUs (ROCm) first, with Intel as a second backend and NVIDIA (TensorRT passthrough) as a later option. Existing DeepStream applications, ISV tools, and frameworks — including Savant — should run against it with minimal or no changes. **Savant support is a validation target, not the product.**

**Strategy — Fork-and-Transplant.** NVIDIA publishes DeepStream 9.1 sources in the [`NVIDIA/DeepStream`](https://github.com/nvidia/deepstream) monorepo under **Apache-2.0** (docs CC-BY-4.0). We fork the open components, **keep the API surface exactly as-is** (nv* element names/properties, `NvDs*` metadata C API, `NvBufSurface`, nvinfer config-file format, NvMOT tracker ABI, pyds bindings), and replace only the backend layers — which are the proprietary/CUDA-specific parts:

| Layer | NVIDIA (replaced) | Portable replacement |
|---|---|---|
| Video memory | `NvBufSurface` on CUDA | Same API over **VA-API/DMABUF** (works on AMD **and** Intel) |
| Compute | CUDA runtime | **HIP** now; SYCL/Level-Zero reserved for Intel |
| Inference | TensorRT (proprietary) | **MIGraphX** (native) + **ONNX Runtime w/ MIGraphX EP** (compat); OpenVINO later; TRT passthrough hook |
| Decode | NVDEC | GStreamer `va` plugin / rocDecode |
| Encode | NVENC | VA-API encode (`vah264enc`/`vah265enc`) or SW fallback (pending hardware validation) |

**Why this beats a clean-room clone:** the hard-to-replicate parts (nvstreammux batching semantics, metadata lifetime rules, property behavior, nvinfer config parsing) are now readable, forkable source. API fidelity comes from the fork itself; our engineering goes into the backends.

**Not forked:** the prebuilt proprietary runtime (`deepstream-binaries-*` debs, NVIDIA EULA). Any component depending on it gets reimplemented against its public headers only (clean-room), enumerated by the Phase 0 audit.

## 2. Decision Log (agreed 2026-09-16)

| Decision | Choice | Alternatives rejected |
|---|---|---|
| Codebase strategy | **Fork-and-transplant** NVIDIA Apache-2.0 sources | Clean-room rebuild (slow, fidelity risk); hybrid (kept as fallback if audit forces it) |
| API baseline | **DS 9.1** (what we fork) | 7.x classic subset; versioned tiers |
| Backend scope | **ROCm-first, Intel-ready** — VA-API/DMABUF core + provider interfaces from day 1; only HIP + MIGraphX implemented initially | ROCm-only (refactor debt); both day one (test-matrix blowup) |
| TensorRT path | **Design hook now, implement later** (`-DWITH_TRT=OFF`) | Out of scope; in v1 |

## 3. Architecture

```
┌──────────────────────────────────────────────────────────┐
│ ISV apps, pyds, deepstream-app (unmodified)              │
│   → double as the conformance suite                      │
├──────────────────────────────────────────────────────────┤
│ DS 9.1 API surface (forked, Apache-2.0):                 │
│   nv* GStreamer elements · NvDsMeta C API · NvBufSurface │
│   nvinfer config format · NvMOT tracker ABI · pyds       │
├──────────────────────────────────────────────────────────┤
│ Portable backend interfaces (new, vendor-neutral):       │
│   Video memory: VA-API / DMABUF core (AMD + Intel)       │
│   ComputeContext: HIP (AMD) | SYCL-L0 (Intel, reserved)  │
│   InferenceProvider: MIGraphX | ORT(MGX EP) |            │
│                      OpenVINO (later) | TRT (hook only)  │
│   Codec: GStreamer va plugin | rocDecode                 │
├──────────────────────────────────────────────────────────┤
│ ROCm 7.x (HIP, MIGraphX, MIOpen, rocBLAS, rocDecode)     │
│ Intel oneAPI (later)                                     │
└──────────────────────────────────────────────────────────┘
```

Key design points:

- **NvBufSurface over VA/DMABUF** — planar (per-plane pointers/strides), DRM-modifier-aware, pooled; DMABUF import into HIP via `vaExportSurfaceHandle` → `hipImportExternalMemory`. No new `AmdBufSurface` type (the original spec's design is dropped).
- **Provider interfaces** are the only new abstractions; everything above them stays DeepStream-shaped.
- **Naming:** project needs a neutral name (cannot use "DeepStream" — trademark; not affiliated with NVIDIA). Keep `nv*` element names as functional compatibility identifiers (legal sign-off item). **Never use `amdinfer`** — collides with AMD's existing inference server (`Xilinx/inference-server`).

## 4. Phased Roadmap

### Phase 0 — De-risk & audit (4–6 weeks) — GATES EVERYTHING
- [x] **EULA boundary audit** of the monorepo: classify every component Apache-2.0 vs proprietary-binary-dependent (`deepstream-binaries-*`). Deliverable: boundary map + clean-room reimplementation list. Biggest scope unknown.
  → **DONE 2026-09-16** (`~/deepstream-audit/`): hybrid fallback NOT needed; net-new clean-room ≈ 15–25 wk; muxer/inference-glue/OSD/msg-stack all open. Residual: negative-build test on CUDA host.
- [ ] Build fork **unmodified on a CUDA host** → reference behavior + perf baseline for future diffs.
  → **Research complete 2026-09-16** (`research/` dir): all no-GPU research executed (contracts, interop design, inference prep, Savant/pyds gap, CI topology+workflow draft, naming, benchmarks). CUDA reference build itself → GitHub T4 runner workflow drafted in `research/ci/nv-reference.yml`. Remaining hardware items: AMD spikes below + negative-build on CI.
- [ ] AMD hardware spikes:
  - [ ] `vainfo` encode/decode entrypoint matrix on MI2xx/MI3xx (VA-API **encode on Instinct is unverified** — may be decode-only) and RDNA3
  - [ ] VA→HIP zero-copy round-trip incl. tiled modifiers + DRM device matching (multi-GPU correctness)
  - [ ] MIGraphX: compile YOLOv8 + one classifier to `.mxr`; measure bs=1/8 latency
  - [ ] VA-API decode throughput per VCN
- [ ] CI skeleton (AMD GPU + NVIDIA reference runners); repo, Apache-2.0, governance, project name.

### Phase 1 — Portable core (months 2–4)
- [ ] `NvBufSurface` on VA/DMABUF (planar, modifier-aware, pools)
- [ ] `libnvdsmeta` port (strip CUDA deps; source mostly portable)
- [ ] Provider interface definitions (`InferenceProvider`, `ComputeContext`, codec)
- [ ] Unit + conformance harness with golden metadata

### Phase 2 — First end-to-end: decode → primary inference → metadata out (months 4–7)
- [ ] Decoder element with DS contract (va plugin / rocDecode backed)
- [ ] `nvstreammux` MVP from forked source (round-robin batching first)
- [ ] `nvinfer` primary detector: MIGraphX + ORT(MGX EP) providers; config parser reused from fork; NMS/bbox parsers
- [ ] Minimal `nvvideoconv` (VA VPP + HIP kernels for the rest)
- [ ] pyds-lite bindings
- [ ] **Exit:** forked sample app runs on AMD; metadata golden-diff ≈ NVIDIA reference

### Phase 3 — Parity expansion (months 7–11)
- [ ] `nvstreammux` behavioral parity (fps controls, max-same-source-frames, dynamic sources, EOS semantics — source-guided)
- [ ] `nvtracker` NvMOT ABI + open trackers: IOU → SORT/ByteTrack (note: Savant's IOU tracker is NVIDIA's closed `libnvds_nvmultiobjecttracker.so` — nothing to port)
- [ ] **Secondary/ROI inference** incl. GPU ROI-gather (crop/resize/batch) kernels
- [ ] `nvdsosd` (CPU Cairo path from fork; GPU text rendering deferred)
- [ ] Broader pyds coverage
- [ ] **Exit:** deepstream-test2/3 + `deepstream_python_apps` samples pass

### Phase 4 — I/O, Intel, Savant (months 11–15)
- [ ] Encode under DS sink contract (`vah264enc`/`vah265enc` or SW fallback per Phase 0 findings)
- [ ] `nvmsgconv`/`nvmsgbroker` ported sans NVIDIA deps
- [ ] **OpenVINO provider + Intel VA validation** (Intel-ready core pays off)
- [ ] TensorRT passthrough hook (`-DWITH_TRT=OFF` by default)
- [ ] **Savant bring-up as flagship conformance target**
- [ ] `deepstream-app` full-config compatibility run

### Phase 5 — Hardening (months 15–18)
- [ ] 100+ stream stress, long-run stability, leak hunting
- [ ] ROCm version matrix (7.14.x / 10.x), containers, release engineering
- [ ] Docs + migration guide; published benchmarks vs native DS

## 5. Risk Register

| # | Risk | Impact | Mitigation |
|---|---|---|---|
| 1 | **EULA boundary larger than expected** (core libs closed → hybrid clean-room cost returns) | Scope | **RESOLVED 2026-09-16 by audit** (`~/deepstream-audit/`): closed set is small & header-specified; fork-and-transplant confirmed, no hybrid fallback. Net-new clean-room 15–25 wk |
| 2 | VA↔HIP interop perf / tiled modifiers | Zero-copy thesis | Phase 0 spike w/ exit criteria; fallback memcpy path |
| 3 | **No HW encode on Instinct** (VA encode on MI2xx/MI3xx unverified) | Phase 4 deliverable | vainfo matrix in Phase 0; fallback SW x264/x265 or RDNA-only encode |
| 4 | Fork maintenance vs upstream DS release cadence | Velocity | Set rebase cadence; API baseline discipline (9.1) |
| 5 | Trademark (project name, `nv*` element names) | Legal | Neutral name; "not affiliated" notice; legal review on element-name reuse |
| 6 | MIGraphX fixed shapes (.mxr per shape/batch) | nvinfer semantics | Compile-per-batch cache or pad policy; decide in Phase 2 |
| 7 | pyds surface size | Phase 3 scope | pyds-lite first; expand by conformance-sample demand |

## 6. Verified Ecosystem Facts (Sep 2026) — bake into the rewritten spec

- **ROCm:** 7.14.1 current on the 7.x line; new 10.0 major line shipped Aug 2026. Don't pin docs to point releases.
- **DeepStream:** 9.1 sources open, Apache-2.0, monorepo; prebuilt binaries remain EULA; project not accepting contributions (fork is fine).
- **ONNX Runtime:** ROCm EP deprecated (last in ROCm 7.0); use **MIGraphX EP** via AMD-hosted wheels (`onnxruntime-migraphx` / `onnxruntime-ep-migraphx` from repo.radeon.com / rocm.frameworks.amd.com; no `onnxruntime-rocm` on PyPI).
- **GStreamer:** `gstreamer-vaapi` deprecated since 1.24 → use the `va` plugin (`vah264dec`, `vah265dec`, `vavp9dec`, `vaav1dec`, `vapostproc`, `vah264enc`, `vah265enc`).
- **rocDecode (v1.9.0):** MI2xx = 2 VCNs, MI3xx = 3–4 (not 1 — old spec's Appendix B wrong); **no AV1 on MI1xx/MI2xx**; H.264 8-bit only; **RDNA4 (gfx120x) not in supported table**.
- **GstAnalytics** (GStreamer ≥1.24): vendor-neutral analytics metadata — optional bridge target, not a replacement for NvDs API.
- **ZLUDA:** active (v6, Jun 2026) but irrelevant to this strategy — drop those spec sections.
- **SCALE:** venture-backed, supports all CDNA — also irrelevant now.
- **`amdinfer` name taken** (AMD Inference Server).
- **MI250X enumerates as two GPUs** (dual GCD) — affects benchmarks & multi-GPU design.
- Docker: `--device=/dev/kfd --device=/dev/dri --group-add video --group-add render`; ORT wheels from AMD index; MIGraphX Python needs `PYTHONPATH=/opt/rocm/lib`.

## 7. Disposition of the Original Spec (`~/Downloads/savant-amd-spec.md`)

Needs a rewrite, not edits:
- Invert premise: SDK-first; Savant = consumer/validation target
- Drop: §12 (SCALE/ZLUDA), `amd*` element names, `AmdBufSurface` design, savant-rs-native metadata (§6.1 — metadata must stay NvDs-compatible; savant-rs becomes an adapter as on real DS)
- Replace with: fork-and-transplant strategy, provider architecture, this roadmap
- Fix stale facts per §6 above

## 8. Open Items

- [ ] Project name + domain
- [ ] Legal review: Apache-2.0 fork compliance (NOTICE/attribution), EULA boundary, `nv*` element-name reuse
- [ ] Phase 0 hardware access: MI2xx or MI3xx + RDNA3 test systems
- [ ] Verify which `deepstream_libraries` / pyds components are source vs binary
- [ ] Upstream rebase cadence policy (DS 9.2+)
