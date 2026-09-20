# DeepStream-Compatible Runtime on ROCm: Technical Specification

**Working title:** TBD (neutral project name required — see §13)
**Version:** 0.2-draft
**Date:** September 2026
**Status:** Architectural Specification
**Supersedes:** `savant-amd-spec.md` (v0.1, Feb 2026) — premise inverted; see §14

---

## 1. Executive Summary

This document specifies a **hardware-neutral runtime implementing the NVIDIA DeepStream API/SDK surface**, running on AMD GPUs (ROCm) first, with Intel as a second backend and NVIDIA (TensorRT passthrough) as a later option.

This is **not** a Savant port. Existing DeepStream applications, ISV tools, and frameworks — including Savant — must run against this runtime with minimal or no changes. **Savant support is a validation target and flagship conformance test, not the product.**

**Core strategy — Fork-and-Transplant.** NVIDIA publishes DeepStream 9.1 sources in the [`NVIDIA/DeepStream`](https://github.com/nvidia/deepstream) monorepo under **Apache-2.0** (documentation CC-BY-4.0; the prebuilt `deepstream-binaries-*` runtime remains under NVIDIA EULA). We fork the open components, **keep the API surface exactly as-is**, and replace only the backend layers — precisely the proprietary/CUDA-specific parts we would have to write anyway:

| Layer | NVIDIA (replaced) | Portable replacement |
|---|---|---|
| Video memory | `NvBufSurface` on CUDA | Same API over **VA-API/DMABUF** (AMD **and** Intel) |
| Compute | CUDA runtime | **HIP** now; SYCL/Level-Zero reserved (Intel) |
| Inference | TensorRT (proprietary) | **MIGraphX** (native) + **ONNX Runtime w/ MIGraphX EP** (compat); OpenVINO (Intel); TRT passthrough (hook only, later) |
| Decode | NVDEC | GStreamer `va` plugin / rocDecode |
| Encode | NVENC | VA-API encode or SW fallback (pending validation, §7.3) |

**Why not alternatives:**
- *Clean-room clone* — the hard-to-replicate parts (nvstreammux batching semantics, metadata lifetime rules, nvinfer config parsing) are now readable, forkable source; abandoning that advantage would only add fidelity risk.
- *CUDA translation layers* (ZLUDA, SCALE, CuPBoP) — moot: DeepStream's closed components sit below the CUDA API surface. (Both projects are alive and healthy as of Sep 2026; they are simply irrelevant to this strategy.)

**Target hardware:** AMD Instinct MI2xx/MI3xx (CDNA, primary), Radeon RX 7900 series (RDNA3, development/encode). See §12 for the corrected hardware matrix, including RDNA4 and codec caveats.

---

## 2. Architecture

### 2.1 Layer Diagram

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

### 2.2 Design Rules

1. **The only new abstractions are the provider interfaces.** Everything above them stays DeepStream-shaped. No new element names, no new metadata types, no `AmdBufSurface` (v0.1's design is dropped).
2. **VA-API is the portable video layer.** AMD and Intel both speak VA-API on Linux (decode, encode, VPP, DMABUF export). The memory core is VA/DMABUF-native from day 1, so "Intel later" means *adding* an inference provider and a compute import path — not a redesign.
3. **Keep `nv*` element names** as functional compatibility identifiers (pipelines and configs reference them literally). Project branding is neutral; see §13 for trademark notes.
4. **Never name anything `amdinfer`** — collides with AMD's existing inference server project (`Xilinx/inference-server`, which has its own MIGraphX backend).

### 2.3 API Compatibility Surface (v1 target)

| Surface | Compatibility goal |
|---|---|
| GStreamer elements (`nvstreammux`, `nvinfer`, `nvtracker`, `nvvideoconvert`, `nvdsosd`, decode/encode sinks & sources) | Same names, properties, caps, and behavioral semantics |
| `NvDs*` metadata C API (batch/frame/object/classifier/user meta, acquire/add/copy/release chains) | Source-compatible; unchanged headers |
| `NvBufSurface` API | Source-compatible; reimplemented over VA/DMABUF |
| nvinfer config-file format (INI `[property]`/`[class-attrs-*]`) | Parses as DeepStream does (forked parser reused) |
| `nvtracker` NvMOT ABI (`ll-lib-file` loadable tracker .so) | ABI-compatible; we ship open tracker implementations |
| pyds Python bindings | pyds-lite subset first, expanding with conformance samples |

**Conformance suite:** unmodified `src/apps/` sample apps and `deepstream_python_apps` from the fork, golden-diffed (metadata equality) against native DeepStream on a CUDA reference host. `deepstream-app` full-config compatibility is a Phase 4 exit criterion.

Living feature-parity checklist (status vs this tree): [`docs/PARITY.md`](PARITY.md).

---

## 3. Memory Management — `NvBufSurface` over VA-API/DMABUF

The most critical component. The `NvBufSurface` **API is preserved**; its implementation moves to VA surfaces:

- **Planar layout** — per-plane pointers and strides (NV12 = 2 planes, etc.); v0.1's single-pointer-plus-pitch struct was insufficient and is obsolete.
- **DRM modifiers** — VA decode may produce tiled surfaces; the implementation records modifiers and handles detiling cost or forces linear allocations where possible.
- **HIP import path** — `vaExportSurfaceHandle()` → DMA-BUF fd → `hipImportExternalMemory()`. This is the zero-copy spine of the runtime.
- **DRM device matching** — the VA display must be created on the render node corresponding to the same GPU as the HIP context (multi-GPU correctness).
- **Pooling** — surface pools sized after DeepStream's buffer-pool semantics.

**Interop engineering notes** (validated in Phase 0): GStreamer's `va` plugin uses its own surface pools and memory features; our elements must negotiate caps/caps-features with it or risk silent system-memory copies. Fallback path: explicit memcpy (correct, slower) if import fails on any format/modifier.

---

## 4. Inference — `nvinfer` on MIGraphX / ONNX Runtime

The forked `nvinfer` plugin wrapper and config parser are retained; the backend implements a new `InferenceProvider` interface with two AMD providers and two reserved slots:

| Provider | Role | Status |
|---|---|---|
| **MIGraphX (native)** | Highest performance; loads `.onnx` or pre-compiled `.mxr` (FP32/FP16/INT8) | v1 |
| **ONNX Runtime + MIGraphX EP** | Broader model compatibility; unsupported ops fall back | v1 |
| OpenVINO | Intel backend | Phase 4 |
| TensorRT passthrough | NVIDIA hosts (one runtime, any GPU) | hook only |

**Operational policies:**
- **Fixed shapes:** `.mxr` files compile per input shape. Runtime maintains a compile-per-batch-size cache with `.mxr` persistence, or pads to a fixed batch (policy decision in Phase 2). This interacts directly with `nvstreammux` batching.
- **INT8:** MIGraphX quantization tooling is materially less turnkey than TensorRT's entropy calibrator. v1 documents a manual quantization workflow; automated calibration is out of scope.
- **Secondary/ROI inference:** DeepStream's per-object crop→resize→batch (GPU ROI-gather) is required for classifier/attribute/reID pipelines — custom HIP kernels + per-object tensor batching. This workstream is explicit in Phase 3 (it was missing from v0.1).
- **Model format:** ONNX as the universal interchange (a strategic advantage over TensorRT `.engine`). TAO/PeopleNet-class models enter via ONNX export; conversion validation is a Phase 1 activity.

**Packaging (verified Sep 2026):** ORT's ROCm EP is deprecated (last included in ROCm 7.0). Use **MIGraphX EP** via AMD-hosted wheels — `onnxruntime-migraphx` / `onnxruntime-ep-migraphx` from `repo.radeon.com` / `rocm.frameworks.amd.com` (e.g. `1.23.2+rocm7.14.1`, pinned per Python version). There is **no** `onnxruntime-rocm` on PyPI.

---

## 5. Tracking — `nvtracker` with Open Implementations

The `nvtracker` element contract (`ll-lib-file`, `ll-config-file`) and the **NvMOT ABI are preserved**, so existing tracker libraries recompile against our headers. We ship open implementations:

| Algorithm | Source | Phase |
|---|---|---|
| IOU | Own implementation (NvMOT ABI) | 3 |
| SORT / DeepSORT | Open algorithms; ReID via `InferenceProvider` | 3–4 |
| ByteTrack | Open implementations available (e.g. boxmot) | 3 |

Note: v0.1's "port Savant's existing IOU impl" was wrong — Savant pipelines use NVIDIA's closed `libnvds_nvmultiobjecttracker.so`. There is nothing to port; open implementations replace it. (NvDCF remains NVIDIA-proprietary and is out of scope.)

---

## 6. Video Decode

**Primary path (v1):** GStreamer `va` plugin elements (`vah264dec`, `vah265dec`, `vavp9dec`, `vaav1dec`) wrapped to the DS decoder contract. Note the `gstreamer-vaapi` plugin (`vaapidecodebin`, `vaapih264enc`) has been **deprecated since GStreamer 1.24** — v0.1's element names were outdated.

**High-performance path (later):** direct rocDecode integration for tightest HIP interop.

**rocDecode capability matrix (v1.9.0, verified Aug 2026)** — corrects v0.1 Appendix B:

| Architecture | VCN instances | H.264 | H.265 | VP9 | AV1 |
|---|---|---|---|---|---|
| MI1xx (gfx908) | 2 | 8-bit | 8/10-bit | ✔ | ✘ |
| MI2xx (gfx90a) | 2 | 8-bit | 8/10-bit | ✔ | ✘ |
| MI3xx (gfx942) | 3–4 | 8-bit | 8/10-bit | ✔ | ✔ |
| Navi2x (gfx103x) | 2 | 8-bit | 8/10-bit | ✔ | ✔ |
| Navi3x (gfx110x) | 1–2 | 8-bit | 8/10-bit | ✔ | ✔ |
| Navi4x (gfx120x) | **not in rocDecode supported table** | — | — | — | — |

Implications: decode-throughput estimates scale with the corrected VCN counts (MI2xx has *two*, not one); **RDNA4 is not rocDecode-supported** — VA-API/mesa remains the decode path there; AV1 decode requires MI3xx or RDNA2+.

---

## 7. Video Encode & Sinks

### 7.1 Path
`vah264enc` / `vah265enc` under the DS sink contract.

### 7.2 Risk: HW encode on Instinct is unverified
VA-API encode on CDNA (MI2xx/MI3xx) depends on driver entrypoints that are developed and battle-tested for Radeon consumer parts. `vainfo` entrypoint enumeration on Instinct hardware is a **Phase 0 checklist item**. Fallbacks, decided early: software x264/x265 encode (often acceptable for metadata-heavy pipelines) or RDNA-only encoded output.

### 7.3 Output/sink ecosystem
`nvmsgconv`/`nvmsgbroker` ported sans NVIDIA dependencies (Kafka/Redpanda/AMQP adaptors — historically closed binaries; reimplemented against the DS public contract).

---

## 8. OSD & Rendering

`nvdsosd` v1 uses the fork's **CPU Cairo path** (as current DeepStream does for many workloads). GPU text rendering (glyph atlas/SDF) is explicitly deferred — v0.1's "HIP kernels for GPU-accelerated drawing" glossed over font rendering, which is a project in itself. DrawSpec-style configuration surfaces are preserved by the fork.

---

## 9. Python Integration

- **pyds-lite:** a minimal pyds-compatible surface (FrameMeta/ObjectMeta access, probe wrappers) in Phase 2, expanding per conformance-sample demand in Phase 3. The full pyds API is large; tiering is a scope control, not a limitation of the design.
- **GPU frame access:** CuPy wrapping raw HIP pointers (`amd-cupy` wheels from `pypi.amd.com`, or `cupy-rocm-7-0` pre-release wheels); PyTorch ROCm is source-compatible (`torch.cuda` API maps to HIP).
- **Metadata bridging:** `savant-rs` operates as an adapter at pipeline boundaries — exactly as it does on native DeepStream. (v0.1's "make savant-rs the native in-pipeline metadata" is dropped: the NvDs API *is* the product.)
- **GstAnalytics:** GStreamer ≥1.24's vendor-neutral analytics metadata (`GstAnalyticsRelationMeta`, OD/Tracking/Cls Mtd) is an optional bridge target for upstream friendliness — not a replacement for the NvDs surface.

---

## 10. Containers & CI

```dockerfile
FROM rocm/dev-ubuntu-24.04:7.14-complete   # multi-stage; dev image is huge
# GStreamer (va plugin ships in plugins-bad)
RUN apt-get update && apt-get install -y \
    gstreamer1.0-tools gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
    gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly \
    libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev
# MIGraphX, rocDecode from ROCm repos; Python: MIGraphX needs PYTHONPATH=/opt/rocm/lib
# ONNX Runtime from AMD index (NOT PyPI):
#   pip install onnxruntime-migraphx -f https://repo.radeon.com/rocm/manylinux/rocm-rel-7.14.1/
```

```bash
docker run --device=/dev/kfd --device=/dev/dri \
    --group-add video --group-add render \
    -v /path/to/models:/models <runtime-image>
```

(No `--gpus all`/`--runtime=nvidia`; `seccomp=unconfined` no longer required on current ROCm stacks.)

**CI:** AMD GPU runners from Phase 1 (not Phase 4 as v0.1 had it) plus a CUDA reference runner producing golden metadata diffs. A **CI boundary guard** forbids new link edges into the proprietary closed set (see the EULA audit plan).

---

## 11. Implementation Phases

Full detail in `~/.opencode/plan/deepstream-rocm-clone-plan.md`; summary:

| Phase | Window | Goal | Exit criterion |
|---|---|---|---|
| **0 — De-risk & audit** | 4–6 weeks | EULA boundary audit; CUDA-host baseline build; AMD spikes (VA→HIP zero-copy, vainfo encode matrix, MIGraphX benchmarks, VCN throughput); CI skeleton; name/legal | Boundary map + clean-room list sized; go/no-go on hybrid fallback |
| **1 — Portable core** | months 2–4 | `NvBufSurface` on VA/DMABUF; `libnvdsmeta` port; provider interfaces | Unit + conformance harness with golden metadata |
| **2 — First end-to-end** | months 4–7 | Decoder contract; `nvstreammux` MVP; `nvinfer` detector (MIGraphX + ORT); minimal `nvvideoconv`; pyds-lite | Sample app runs on AMD; metadata golden-diff ≈ NVIDIA reference |
| **3 — Parity expansion** | months 7–11 | Muxer behavioral parity; NvMOT + open trackers; secondary/ROI inference; `nvdsosd`; broader pyds | deepstream-test2/3 + `deepstream_python_apps` samples pass |
| **4 — I/O, Intel, Savant** | months 11–15 | Encode; msgconv/broker; OpenVINO provider + Intel validation; TRT hook; **Savant bring-up** | `deepstream-app` full-config run; Savant pipelines functional |
| **5 — Hardening** | months 15–18 | 100+ stream stress; leak hunting; ROCm 7.x/10.x matrix; docs & migration guide; benchmarks | Production-ready release |

### 11.1 Parallel Execution Plan (agent concurrency)

The serial phase table above is the logical roadmap; the *wall-clock* plan exploits three structural properties established by the audit: (1) the interface contract pre-exists and is frozen (NVIDIA's Apache-2.0 headers — agents never negotiate interfaces), (2) verification is mechanical (compiler, linker-oracle, boundary-guard, goldens diff), (3) ownership partitions were enumerated by the audit. Phase 0 compresses to ~1 week (audit/research already done); end-of-Phase-2 PoC in **~6–8 weeks** with ~10 concurrent agents + 1 AMD box + T4 CI.

```
WEEK 1 — no hardware, ~9 agents (packets in repo docs/taskpackets/)
A0 repo+CI bootstrap · A1 libnvds_meta · A2 NvMOT IOU · A3 cuosd→HIP (compile-verified)
A4 MIGraphX provider skeleton · A5 config fixtures (114 keys) · A6 goldens harness
A7 pyds-lite skeleton · A8 architect/reviewer (continuous; freezes the 2 new headers)
   after A1 lands → A9 libnvdsgst_meta, A10 bufferpool+helper (second wave, still wk 1–2)
WEEK 2 — AMD box: interop spike (DESIGN.md §6) → B1 NvBufSurface-over-VA (critical path)
   → B2 nvvideoconvert · B3 muxer bring-up · B4 MIGraphX functional (RDNA3)
WEEK 3–5 — integration; T4 goldens ⇄ AMD runs → automated parity report
```

**Serial chains (the true critical path):** `nvds_meta → gst-meta/bufferpool` (~1 wk) · `spike → NvBufSurface-over-VA` (~3–4 wk, hardware-gated) · final integration (~2 wk). Everything else hides inside those windows. Beyond ~10 concurrent generators, review becomes the bottleneck — scale reviewers (fast-pass on Groq/Kimi for low-risk work, frontier review only for Tier-1 + interop), not generators.

**Six concurrency-safety rules:**
1. **Contract-first; headers read-only.** New seams (`NvBufSurface`-over-VA backend, `InferenceProvider`) are frozen by the architect *before* dependents spawn; dependents build against header-exact stubs only.
2. **Exclusive file ownership; single build-system owner.** One agent owns `Makefile`/CMake churn; merges become near-trivial; architect merges on fixed cadence.
3. **CI gates every merge, four layers:** contract-derived unit tests (written before implementation), linker-oracle, boundary-guard, cross-family AI review (generator ≠ reviewer).
4. **Bounded blast radius.** No cross-lib "helpful fixes" — file an issue; owner applies. Integration only at scheduled milestones.
5. **Verification depth ∝ risk:** compiler+units for mechanical work; +linker-oracle+frontier-review for clean-room; +spike exit criteria for interop.
6. **Reviews scale, generators don't:** fast-pass review for ~80% of work; frontier review budget concentrated on Tier-1 + interop.

**Anti-patterns (auto-reject in review):** concurrent agents on muxer/surface-allocator; refactoring frozen headers; tests validated against stubs instead of contracts; deferring the linker-oracle gate; starting B2/B3 before the surface header freezes.

---

## 12. Hardware Targets (corrected)

| GPU | Arch | gfx | Notes |
|---|---|---|---|
| MI210/MI250/MI250X | CDNA2 | gfx90a | **MI250X enumerates as two GPUs** (dual GCD) — benchmarks & multi-GPU design must define per-die vs per-package |
| MI300X/MI325X | CDNA3 | gfx942 | Primary data-center target; 3–4 VCNs; AV1 decode ✔ |
| MI350X/MI355X | CDNA4 | gfx950 | Follow MI300 bring-up |
| RX 7900 XTX/XT | RDNA3 | gfx1100 | Development + HW encode; 2 VCNs |
| RX 9070 XT / 9060 XT | RDNA4 | gfx1201 / **gfx1200** (v0.1 had both as gfx1201) | rocDecode unsupported; VA-API/mesa path only |

**Performance targets:** v0.1's table (YOLOv8m ~250 FPS on MI250X etc.) is retained as *unvalidated estimates* only, to be replaced by Phase 0/2 measurements. Note A100's 5 NVDECs vs MI250X's 2 VCNs when re-deriving decode-stream comparisons.

### 12.1 Test–Hardware Matrix

**No NVIDIA hardware is purchased at any phase.** NVIDIA access exists only as the free conformance oracle (GitHub-hosted T4 GPU runners, public repo). The EULA'd DeepStream runtime is installed on those CI machines for the stock reference build only — never linked into shipped artifacts.

| Tier | Hardware | Tests gated | Notes |
|---|---|---|---|
| **0 — none** | This Mac / any Linux container | Tier-1 clean-room libs (platform-neutral C, unit tests), NvMOT trackers (CPU), pyds-lite bindings, boundary-guard CI, config-fixture tests | Final plugin *linking* needs x86-64 Linux — CI suffices (compile-only). All `research/` items already done at this tier |
| **1 — NVIDIA T4, $0** | GitHub-hosted GPU runners | Stock fork reference build; golden-metadata corpus generation; negative-build boundary assertion (failure set vs `CLOSED-SET.md`); `ldd` evidence; (later) TensorRT-passthrough validation | Free for **public** repos — private/stealth development requires paid runners, a runner service, or deferring goldens. T4 (Turing) covers correctness only — no FP8/newer-format claims from it |
| **2 — any AMD GPU** | RX 7900 XTX dev box (best coverage/$) → unlocks ~70% of remaining work | VA→HIP zero-copy spike (`research/interop/DESIGN.md` §6); linear-vs-tiled modifier A/B; VA decode/VPP transform correctness; HIP transform kernels + batch compose; RDNA encode path (`vah264enc/h265enc`); MIGraphX *functional* (compile, `.mxr` cache, op coverage); full pipeline bring-up + AMD-side msgconv goldens; Savant trial; AV1 decode; multi-GPU DRM guard (needs any 2nd GPU) | Modifier results re-verified on Instinct (different VCN generation) |
| **3 — AMD Instinct** | MI210 (used, cheapest) or MI300X rental — days of machine time | vainfo **encode entrypoint matrix** (risk: CDNA may be decode-only); AV1 decode validation (MI3xx only); final perf baselines (YOLOv8 bs=1/8, VCN throughput); MI250X dual-GCD behavior; multi-VCN decode saturation; INT8 validation (FP8 = MI300+) | Joined only when Tier-2 work is exhausted |

**Acquisition order:** Tier 0 now (≈6–10 weeks of startable work exists) → one RX 7900 XTX box → free T4 CI (public repo) → MI210/MI300X rental for CDNA gates.

**Design implication:** Tier-2 encode validation *passes* on RDNA while the Tier-3 Instinct check may still fail — therefore the software-encode fallback (§7.2) is designed in from day one, not treated as an exception.

---

## 13. Legal & Naming

- **Fork license:** Apache-2.0 with NVIDIA NOTICE/attribution preserved; our contributions Apache-2.0.
- **Closed set:** `deepstream-binaries-*` components (NVIDIA EULA) are never forked, linked, or copied. Reimplementation against public headers only, where needed — enumerated by the Phase 0 audit (`~/.opencode/plan/phase0-eula-boundary-audit.md`).
- **Trademark:** the project cannot be named "DeepStream" and must carry a "not affiliated with NVIDIA" notice. Keeping `nv*` element names as functional identifiers inside pipelines is defensible but requires legal sign-off.
- **Naming collisions:** `amdinfer` is taken (AMD Inference Server).

---

## 14. Disposition of v0.1 (`savant-amd-spec.md`)

| v0.1 section | v0.2 disposition |
|---|---|
| Premise (Savant port) | Inverted: SDK-first; Savant = consumer/validation |
| §2 NVIDIA dependency inventory | Superseded by fork-and-transplant (§1) |
| §4.1 GStreamer-native approach, `amd*` elements | Dropped — forked `nv*` elements replace |
| §4.3 `AmdBufSurface` | Dropped — `NvBufSurface` API preserved over VA/DMABUF (§3) |
| §5 component specs (`amdstreammux` etc.) | Replaced by forked-element contracts + provider backends |
| §6 savant-rs-native metadata | Dropped — NvDs API is the product; savant-rs as adapter (§9) |
| §12 SCALE/ZLUDA/CuPBoP | Dropped — moot under fork strategy |
| §13 DL Streamer comparison | Retained informally (architecture validated) |
| §14 performance table | Kept as estimates; corrections per §12 |
| §15 open questions (v0.1) | Resolved or folded into §11/§13; new open items in §16 |

---

## 15. AI-Assisted Development Strategy

The project's work is decomposed by the audit/research artifacts into task packets with contract files (`research/contracts/api-*.txt`, `research/interop/DESIGN.md`, `deliverables/CLOSED-SET.md`) — these double as self-contained prompts for AI coding agents.

### 15.1 Model assignment by workstream

| Workstream | Assigned model(s) | Rationale |
|---|---|---|
| Architecture, spec/plan upkeep, merges | **One architect model only** (single point of consistency; multi-model architecture drifts) | GLM (holds project context) or Claude |
| Tier-1 clean-room libs (meta pair, helper, bufferpool) — parallel, no interdependencies | Implement: **GLM + Kimi** (one lib each) · Review: **Claude + Codex** | Header-specified C; volume + parallelism; cross-family review catches pool/lifetime bugs |
| CUDA→HIP translation (cuosd/nvll_osd kernels, fork-wide runtime swaps) | **Codex** (parallel tasks) + **Kimi** (bulk), after `hipify` first pass | Mechanical, compiler-verifiable |
| VA↔HIP interop + `NvBufSurface`-over-VA | **Claude Opus** (or Codex) *running on the AMD box* | Hardest debugging; hardware-in-the-loop; `DESIGN.md` is the spec |
| Muxer behavioral parity | **Claude or Codex**, long-horizon session | Subtle batching/timing semantics; goldens-driven over days |
| MIGraphX provider (`nvdsinfer_backend` seam) | **GLM** or **Codex** | API-heavy, fully specified (saved `migraphx.h`, 251 fns) |
| NvMOT trackers (IOU→SORT→ByteTrack) | **Kimi** (or GLM) | Textbook CPU code against ABI header + unit tests |
| pyds-lite bindings | **Claude** or GLM | Binding ergonomics = design taste, not volume |
| Config-fixture generation (114 keys), boundary-guard, CI YAML | **Kimi / Groq-hosted** | Pure volume |
| Repo-wide consistency sweeps (all linkers vs our libs) | **Kimi (1M context)** | Whole-fork reasoning in one window |
| CI log triage, golden-diff first pass | **Groq** | Speed-optimized inference for high-volume log analysis |

### 15.2 Orchestration rules

1. **Generator ≠ reviewer, always** — cross-family review (Claude↔GLM, Codex↔Kimi); deep frontier review reserved for Tier-1 clean-room and interop; fast-pass review (Groq) for the rest.
2. **Exclusive file ownership** — parallel agents never touch shared headers concurrently; Tier-1 libs are separable by design and each is independently verifiable via the **linker-as-oracle** step (link forked plugins against our libs; undefined symbols enumerate the true API).
3. **Task packets = existing artifacts** — each packet cites its contract file + test requirement; zero extra context needed.
4. **Clean-room discipline extends to prompts** — only Apache-2.0 headers and open call-site code may be given to agents; never anything derived from EULA binaries.
5. **Hardware-in-the-loop lives in one harness** — the agent CLI installed on the AMD box owns interop/muxer work; cloud-parallel agents own Tier-0 work only.

### 15.3 Fleet Tooling (Herdr + GitHub)

**Fleet runtime: Herdr** (terminal multiplexer built for coding agents; single Rust binary; client/server with persistent PTYs). Chosen because its native concepts map 1:1 onto §11.1:

| §11.1 element | Herdr feature |
|---|---|
| Worktree + branch per packet, exclusive ownership | `herdr worktree create --branch agent/<id>` → checkout = sidebar workspace; `worktree-bootstrap` plugin auto-setup |
| A8 coordinator drives the fleet | Agent automation API: `agent start --kind <claude/codex/opencode/kimi>`, `agent prompt --wait`, `agent wait --until blocked` (stable JSON IDs) |
| Attention triage across ~10 agents | Lifecycle states (`working/blocked/done/idle`) with sidebar rollup |
| Two-machine reality (Mac Tier-0 + AMD Tier-2/3) | v0.9 multi-machine client — AMD box agents in the same sidebar, states visible from the Mac |
| All four plan lanes | Detects Codex, Claude Code, OpenCode (→ GLM/Kimi via Anthropic-compatible endpoints), Kimi natively; integrations give session resume |

**Coordination substrate (unchanged): GitHub.** Issues = packet queue; CODEOWNERS = ownership enforcement; branch protection + the four CI gates = merge referee; merges belong to A8 only. Herdr's lack of auto-merge/isolation is a feature here, not a gap.

**Deployment:** `spawn-packet` script maps each packet to its lane's agent kind (per §15.1/BUDGET.md), creates the worktree, and injects the packet file as the prompt. AMD box joined via `herdr machine add`. Optional done-event plugin: agent `done` → `gh pr create` → CI gates → A8 review.

**Caveats:** CLI is per-machine (automation runs on the box owning the agents until Herdr Cloud relay ships); agent-state detection is heuristic — CI gates, not sidebar states, decide merges. vibe-kanban may sit above Herdr for a visual backlog; not required at ~11 packets.

---

## 16. Open Questions

1. **Project name** — **DECIDED 2026-09-17: `mainstream`** (repo: github.com/grimen/mainstream). Remaining: counsel L2-3 clearance + domain/handle reservation. Related decision records: [`docs/GO-PUBLIC.md`](GO-PUBLIC.md) (visibility + flip gate, DR-001), [`docs/legal/COUNSEL-BRIEF.md`](legal/COUNSEL-BRIEF.md) (L1–L3 workup).
2. **EULA boundary extent** — how much of the inference backend / surface-transform / broker layer is closed? (Phase 0 audit; gates hybrid-strategy fallback.)
3. **VA encode on Instinct** — vainfo matrix decides HW encode vs SW fallback (Phase 0).
4. **MIGraphX batch policy** — compile-per-batch cache vs padding (Phase 2).
5. **Upstream cadence** — rebase policy for DS 9.2+; API baseline discipline stays on 9.1.
6. **pyds tier boundary** — which binding subset ships in pyds-lite (driven by conformance samples).

---

*End of specification.*
