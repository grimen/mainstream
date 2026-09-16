# Packet A3 — cuosd / nvll_osd CUDA→HIP Translation

**Model:** Codex · **Wave:** 1 (day 1) · **Blocked by:** —

## Objective
Translate the open OSD renderer (`src/utils/nvll_osd/`, incl. `cuosd.cpp` CUDA kernels) to HIP, compile-verified offline for gfx1100 (RDNA3) and gfx942 (MI300) — no GPU required this wave.

## Inputs (read-only)
- Fork `src/utils/nvll_osd/**` (Apache-2.0 — translation permitted)
- ROCm `hipify-perl` / `hipify-clang` (first pass), HIP runtime API docs

## Ownership
- `src/utils/nvll_osd_hip/**` (translated tree) — keep the original untouched for diffing.

## Method
1. Run hipify; then hand-fix: kernel launch syntax (`<<< >>>` → hipLaunchKernelGGL), texture/surface refs if any, `cudaMalloc`→`hipMalloc` families, streams, events, error enums.
2. Keep a public C API byte-identical to the original (`nvll_osd.h` contract unchanged — downstream `gst-nvdsosd` links it as-is).
3. Compile with `hipcc -std=c++17 --offload-arch=gfx1100` and `gfx942` in CI (no GPU needed for compilation).
4. Produce `TRANSLATION-NOTES.md`: every manual fix, every skipped/deferred feature (e.g., any CUDA-specific text rendering paths), and the recipe for the fork-wide `-lcudart→hip` sweep (to be executed later by integration, not this packet).

## Verification gate (CI)
Both arches compile clean (warnings documented); API symbol diff vs original (`nm -D` on original binary is NOT allowed — diff against header + source declarations instead); no CUDA toolkit includes remain (`grep -r cuda_` clean or justified in notes).

## Done means
On hardware week, a smoke test (launch one kernel, draw one rectangle to an NV12 plane) can run immediately on the RDNA3 box.

## Forbidden
Editing original `src/utils/nvll_osd/**`; behavioral redesign; touching any other component's CUDA code (document, don't sweep).
