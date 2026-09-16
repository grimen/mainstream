# Packet B3 — Muxer Bring-Up & Behavioral Parity

**Model:** Claude · **Wave:** 2 · **Blocked by:** B1 (surfaces), A1/A9 (meta libs landed) · **Long-horizon session**

## Objective
Bring the forked, open muxer stack (`gst-nvmultistream2` + `src/utils/nvstreammux`, registering classic `nvstreammux` + `nvstreamdemux`) up on our surface/meta stack, then drive it to behavioral parity against native DeepStream via the goldens harness. This is the largest open-code *port* (not clean-room): CUDA→HIP at the seams, NvBufSurface→B1.

## Inputs (read-only)
- Fork `src/gst-plugins/gst-nvmultistream2/**`, `src/utils/nvstreammux/**` (the code you port — read-only in fork, your tree is `src/libs/gstelements/mux/` as adapted copies)
- `docs/research/contracts/api-nvbufsurftransform.h.txt` (composite/sync API usage inside muxer)
- B1 surfaces; A6 goldens harness; T4 CI goldens corpus

## Ownership
- `src/libs/gstelements/mux/**`, `tests/libs/gstelements/mux/**` — and the `PORTING-NOTES.md` documenting every fork-file adaptation (feeds rebase policy §3).

## Contract
- Elements `nvstreammux`/`nvstreamdemux` (+ new-muxer property surface as in fork) with identical property names/defaults.
- v1 behavioral subset: batch-size, width/height scaling at mux surface, batched-push-timeout semantics, per-source pads, EOS-per-source, frame-number/source-id metadata population via A1/A9.
- Parity target: goldens diff vs T4 corpus — deterministic configs first (single-source, fixed frame counts); statistical mode for multi-source.

## Method
1. Port compile: swap `-lcudart`→HIP, NvBufSurface calls→B1 (matrix rows), CUDA kernels (batch compose)→HIP per S policy.
2. Single-source smoke → multi-source → timeout/adaptive batching → EOS/dynamic-pad.
3. Goldens loop: run → diff → fix → repeat; discrepancies logged in PARITY-LEDGER.md (each entry = what differed, root cause, fix).

## Verification gate
Single-source goldens 0-diff; multi-source statistical pass (count/ID-stability thresholds in A6 config); 4+ stream stability soak on RDNA3 box (1 hr, no leaks).

## Done means
Phase-2 exit ("sample app runs on AMD; metadata golden-diff ≈ reference") is reachable with muxer in the pipeline.

## Forbidden
Behavioral redesign of batching policy (port what the source does); editing fork originals; goldens-normalization tweaks to force passes (that's A6's integrity boundary).
