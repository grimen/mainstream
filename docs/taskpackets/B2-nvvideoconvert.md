# Packet B2 — `nvvideoconvert` Element (VA/VPP-backed)

**Model:** Codex/GLM · **Wave:** 2 · **Blocked by:** B1, A8 header freeze

## Objective
Reimplement the closed `libgstnvvideoconvert.so` element contract over B1 surfaces + VA VPP/HIP kernels. CLEANROOM Tier-2 #9. Contract = `docs/research/interop/DESIGN.md` §5 (13 properties + caps matrix) — captured from NVIDIA DS 9.1 docs.

## Inputs (read-only)
- DESIGN.md §5 (the frozen element contract) + §4 transform-op table
- `includes/nvbufsurface.h`, `nvbufsurftransform.h` (public APIs you call)
- GStreamer `va` plugin source (`refs/gst-plugins-bad/sys/va/`) — negotiation patterns (`memory:VAMemory` handling in gstvavpp.c:746+)

## Ownership
- `src/libs/gstelements/videoconvert/**`, matching tests

## Contract
- Element name `nvvideoconvert`; all 13 properties registered with NVIDIA types/ranges/defaults (`nvbuf-memory-type`, `src-crop`/`dest-crop` l:t:w:h, `interpolation-method` 0-6, `compute-hw`, `gpu-id`, `output-buffers`, `bl-output` no-op, `flip-method` 0-7, `allow-odd-crop`, `contiguous-buffers`, `disable-passthrough`, `copy-hw`).
- Caps: v1 formats NV12, I420, RGBA, BGRx, RGB, BGR, GRAY8 (+P010_10LE if free via VPP); NvDsBatchMeta passthrough (A9 lib); batch-preserving transform.
- Feature-bilingual negotiation: `memory:VAMemory` fast path + `memory:DMABuf` interop path (DESIGN.md §2).
- Passthrough when caps/format match and `disable-passthrough=false` (parity with NVIDIA default).

## Method
1. Property-parse unit tests first (string crops, enums, defaults — fixtures from DS docs table).
2. Transform dispatch: VPP-capable ops → VA VPP; compose/flip-odd-cases → HIP kernels; measure and record which path per op.
3. Negotiation tests with va caps features (CPU CI via fakesrc/fakesink caps negotiation only).

## Verification gate
Property table diff vs DESIGN.md §5 = zero; caps negotiation tests green; on-box: 1080p NV12→RGBA throughput ≥ muxer requirement (recorded); goldens pipeline (A6) unblocked for convert stages.

## Done means
`nvvideoconvert` is drop-in in forked pipelines on AMD.

## Forbidden
Renaming properties "for GStreamer idiom"; format support beyond v1 set (list as NOT_SUPPORTED cleanly); touching muxer/decoder elements.
