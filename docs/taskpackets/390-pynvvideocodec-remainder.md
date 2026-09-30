# Packet #390 — PyNvVideoCodec remainder

**Issue:** [#390](https://github.com/grimen/mainstream/issues/390) · **Parent:** #180 · **Refs:** #55
**Base:** `integration/v0.1` · **Implementation branch:** `packet/390` · **Effort:** M
**Target:** PARITY §12, `import PyNvVideoCodec`, partial → full for the approved VA/VCN Python subset.

## Ownership and clean-room inputs

Own `src/bindings/pynvvideocodec/`, `src/bindings/PyNvVideoCodec.py` and `tests/bindings/test_pynvvideocodec.py` per CODEOWNERS. The existing MIT-style wrapper supplies H.264 host-frame decode/encode through the project’s `nvv4l2` GStreamer elements. Public PyNvVideoCodec 2.1 names, media container/codec specifications and clean-room generated clips are the contract. Do not read NVIDIA wheels, libraries or sample binaries.

## Contract to finish

1. Inventory public names against the declared v1 subset and record exact supported constructor arguments, methods, output format and error behavior. Preserve `import PyNvVideoCodec as nvc` and `import pynvvideocodec as nvc` where both are promised. The supported path accepts host NumPy frames; device-frame interop is a separate explicit decision.
2. Decode finite generated H.264 Annex B and MP4 fixtures to the expected number, dimensions, format and order of frames; flush at EOS without dropping the final frame. Encode a patterned host-frame sequence, flush once, then independently decode it and assert dimensions, count, timing/order and a bounded lossy-image error. Cover malformed input, unsupported codec/format and repeated close safely.
3. VA/VCN acceptance uses the project `nvv4l2decoder` and `nvv4l2h264enc` path on the AMD render node, with evidence of the selected hardware factory rather than a software-only success. A requested hardware gate fails when VA/VCN prerequisites are absent. The default CPU unit tests may use software-generated fixtures to validate argument and lifecycle behavior without touching the device.
4. Current module documentation lists CUDA device frames, `ThreadedDecoder`, statistics, HEVC and AV1 as out of v1. Do not label this leaf “done · full” until the architect reconciles those exclusions with the issue’s full-parity goal and assigns follow-up issues or changes the scoped acceptance. Keep the issue `incomplete` while that decision or hardware verification remains open.

## Verification gate

Write independent fixture/oracle tests before implementation. Use deterministic generated clips and `ffprobe`/independent decoder checks where available; do not merely compare output to the wrapper’s own output. Run local Python/unit, linker-oracle and boundary-guard gates. Provide an opt-in VA/VCN CTest that fails if explicitly requested prerequisites are missing and proves hardware decode and encode paths ran. Defer AMD device execution until #448 releases it, then run on the AMD host and report exact commands/results.

## Done / forbidden

Done after scoped API reconciliation, CPU and AMD gates, and independent review. Implementation PR uses `Closes #390` and `Refs #55`. Do not change other bindings, `includes/`, seam headers or upstream NVIDIA files without an in-file notice plus `patches/` entry. Do not link from `docs/audit/CLOSED-SET.md`.
