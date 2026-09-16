# CLEANROOM.md — Sized Reimplementation List

**Audit:** Phase 0 EULA boundary audit · 2026-09-16
**Rule:** RED components are reimplemented **from their open Apache-2.0 headers + documented semantics only**. No code, no disassembly-derived structure from the EULA'd binaries. Evidence debs were file-listed only.

## Tier 1 — Required for *anything* to link (do first)

| # | Target | API source (open) | Effort | Notes |
|---|---|---|---|---|
| 1 | `libnvds_meta` | `includes/nvdsmeta.h` | **2–4 wk** | 55 KB original. Batch/frame/object/classifier/label/user-meta free-lists + `nvds_acquire/add/copy/release` family + `NvDsUserMeta` copy/notify chains. Single-threaded-per-batch semantics; strong test surface via forked plugins |
| 2 | `libnvdsgst_meta` | `includes/gstnvdsmeta.h` | **1–2 wk** | 33 KB original. GstBuffer ↔ batch-meta attach/extract, probe helper API. Depends on #1 |
| 3 | `libnvdsgst_helper` | `includes/nvdsgstutils.h` | **2–3 wk** | 39 KB original but 67 linkers — API fidelity critical; GStreamer boilerplate (probe install, caps fixate, bus helpers) |
| 4 | `libnvds_utils` | `includes/nvds_utils.h` | **1 wk** | 21 KB; misc file/string/log helpers |
| 5 | `libnvds_logger` | `includes/nvds_logger.h` | **≤1 wk** | 15.5 KB shim; can back with GStreamer log or spdlog. (Original is Rust-based; our impl choice is free) |
| 6 | `libnvdsbufferpool` + `libnvdsgst_bufferpool` | `includes/gstnvdsbufferpool.h` | **2 wk** | GstBufferPool subclass over our surface pool |

**Tier 1 subtotal: ~8–13 person-weeks.** Everything in Tier 1 is platform-neutral (no CUDA) — pure GStreamer/glib code, testable on macOS/Linux CI without GPUs.

## Tier 2 — Backend transplantation (was always the plan; closed libs simply define the exact API to satisfy)

| # | Target | Replaced by | Effort | Notes |
|---|---|---|---|---|
| 7 | `libnvbufsurface` + `libnvbuf_fdmap` | `NvBufSurface` API over **VA-API surfaces / DMABUF** | **3–4 wk** | 55+small originals; planar, modifier-aware, `vaExportSurfaceHandle`→`hipImportExternalMemory` |
| 8 | `libnvbufsurftransform` (16 MB CUDA kernel lib) | VA-API VPP (`vapostproc` ops) + HIP kernels + rpp | **4–8 wk** for v1 op-set | v1 ops: NV12/I420/RGBA/BGR convert, bilinear scale, crop, flip, compose(batch). Defer: fisheye/warp/LUT |
| 9 | `libgstnvvideoconvert` element | `nvvideoconvert` element contract over #7/#8 | **2–3 wk** | Property parity incl. `nvbuf-memory-type`, `compute-hw`, `gpu-id` (accepted, mapped) |
| 10 | `libgstnvvideo4linux2` decode side | `nvv4l2decoder` element contract over GStreamer `va` decoders / rocDecode | **2–3 wk** | Element contract (caps, properties, batch-meta emission) — decode itself is VA/VCN |
| 11 | `libgstnvvideo4linux2` encode side | `nvv4l2h264enc/h265enc` contracts over `vah264enc/h265enc` | **1–2 wk** | Pending Instinct-encode validation (vainfo matrix); SW fallback |
| 12 | `libnvds_mem_allocator` | `INvDsAllocator` over HIP alloc | **1 wk** | |

**Tier 2 subtotal: ~13–21 person-weeks** — this *is* the AMD backend work, now with a precise API contract instead of a designed-from-scratch one.

## Tier 3 — Inference seam specifics

| # | Target | Approach | Effort |
|---|---|---|---|
| 13 | `libnvdsgst_inferbase` (453 KB) | Shared inference-element base. Options: (a) reimplement from usage in open `gst-nvinfer`/`gst-nvinferserver`, (b) refactor open plugins to not need it. Decide in Phase 2 spike | **2–4 wk** |
| 14 | `libnvds_inferutils` (139 KB) | Tensor/bbox helpers from `includes/` contracts | **1–2 wk** |
| 15 | TensorRT edges (`-lnvinfer*`) in open `nvdsinfer_backend.cpp` | **No clean-room needed**: MIGraphX/ORT providers implement `nvdsinfer_backend.h` interface (open) | **4–6 wk** (already planned) |

## Tier 4 — Deferred (not in v1 critical path)

- `libnvds_yml_parser` (568 KB) — YAML app-config for deepstream-app; INI configs work without it → Phase 4 (2–3 wk)
- Tracker: `libnvds_nvmultiobjecttracker` → open NvMOT trackers (IOU/SORT/ByteTrack), Phase 3 (planned, 3–4 wk)
- Tiler (`nvdsgst_multistreamtiler`), dewarper core, `nvjpeg` path — re-evaluate post-v1

## Totals (v1 critical path)

| Tier | Estimate |
|---|---|
| Tier 1 (platform-neutral core) | 8–13 wk |
| Tier 2 (AMD backend = planned transplant) | 13–21 wk |
| Tier 3 (inference seam) | 7–12 wk |
| **Clean-room/total beyond planned backend work** | **Tier 1 + Tier 3 ≈ 15–25 wk** |

## Verification hooks

- Every Tier-1/2 target ships with API-conformance tests compiled against the **open headers** (the headers are the contract — dual-compile tests where practical)
- CUDA-host reference build diffs (metadata golden tests) validate behavioral fidelity continuously in CI
- CI guard rejects any new link edge into CLOSED-SET.md names

## Clean-room protocol (for contributors)

1. Permitted inputs: Apache-2.0 monorepo sources/headers, NVIDIA public docs, observed *behavioral* semantics on reference hardware
2. Prohibited: reading/deriving structure from the EULA binaries (disassembly, symbol-derived layouts beyond public headers), copying SDK-installed code
3. Evidence debs stay quarantined in `evidence/` — listing only
