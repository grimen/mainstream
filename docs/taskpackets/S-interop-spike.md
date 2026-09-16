# Packet S — VA↔HIP Interop Spike (hardware week, day 1)

**Model:** Claude (on-box, Mac-driven via Herdr machine) · **Wave:** 2 · **Blocked by:** AMD box present

## Objective
Retire interop risk #2 by *measurement*: validate the zero-copy path in `docs/research/interop/DESIGN.md` §1–3 on real hardware, and pick the modifier policy. **Programs are written and compile-verified on macOS+Docker before hardware arrival** (M5 → `linux/amd64` container with libva-dev + ROCm headers).

## Inputs (read-only)
- `docs/research/interop/DESIGN.md` (the spec — §6 = these exit criteria)
- rocDecode reference: `refs/rocm-systems/projects/rocdecode/src/rocdecode/vaapi/vaapi_videodecoder.cpp` (`ExportSurface`, linear-modifier request at :681), `roc_decoder.cpp` (:164 OpaqueFd import)
- Frozen header: `src/libs/surface/nvbufsurface_va.h` (A8)

## Ownership
- `tools/spike/interop/**` — self-contained CMake project; no library code changes.

## Test programs (write on M5 now; run on AMD)
1. `spike_roundtrip`: `gst-launch` off; standalone: VA decode (or VA allocator raw NV12) → export → HIP import → kernel gradient write → export-back/import into VA → vaPutSurface-to-file → verify checksums. Zero system-memory copies (assert via `perf`/page-fault counters or VA trace).
2. `spike_modifiers`: decode with default (tiled) vs forced-linear modifier; measure per-frame time + import cost over 1000 frames; report detile penalty.
3. `spike_devmatch`: two VA displays vs HIP device ordinals; assert our device-match guard trips on mismatch (build the guard function here; B1 adopts it).
4. `spike_importcache`: import once per surface, reuse N frames vs re-import per frame; quantify.

## Exit criteria (DESIGN.md §6 — all four must pass or fallback documented)
1. Round-trip < 2 ms/frame overhead @1080p, zero copies · 2. Tiled-vs-linear decision recorded with numbers · 3. Multi-GPU guard correct · 4. Import-cache hit path quantified. **Any failure ⇒ fallback memcpy path spec'd and B1 informed same day.**

## Done means
DESIGN.md §6 table filled with measured numbers + modifier policy decision committed; B1 unblocked with facts.

## Forbidden
Library implementations (this is measurement); touching fork code; benchmarking beyond the four criteria.
