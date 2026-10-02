# Packet #643 — prove preprocess tensor consumption

**Issue:** #643 · **Parent acceptance:** #453 · **Base:** `integration/v0.1`
**Status:** AMD evidence on RX 7900 XT (gfx1100): unmodified sample, shape 8;3;544;960, producer 5, GIE 1, consumed tensor hashes, eight inside-ROI boxes, two runs.

## Boundary and ownership

Own a new, separately reviewable probe/launcher tree `tests/apps/issue_643/` and only the runtime integration explicitly delegated by its CODEOWNER. The existing #453 harness, fixture/config, and verifier remain #453-owned; coordinate its ingestion interface instead of changing it here. The unchanged `deepstream-preprocess-test` sample and shipped config are read-only. Do not alter `includes/`, seam headers, upstream source, or closed-set artifacts. Build-system edits require A0; preprocess/nvinfer runtime edits require their respective owners.

## Evidence contract

Run the actual sample with its shipped preprocess and infer configuration, custom preprocess library, and pinned model on AMD. Produce one machine-readable record per source/frame at the nvinfer boundary, plus a run header/trailer. The record must identify source ID, frame/PTS, preprocess producer ID **5**, target GIE ID **1**, tensor name `input_1:0`, configured shape `8;3;544;960`, ROI membership, nvinfer's `input-tensor-meta=1` setting, evidence that nvinfer consumed that same tensor rather than ordinary preprocessing, and resulting detection boxes with source IDs. An opaque `consumed=true` supplied by the launcher is insufficient: the probe must observe a runtime boundary or supported counter tied to tensor identity. Correlate records across stages by source/frame and tensor identity; reject mismatches and missing frames.

The run header records sample binary/plugin identities and commits, config/model/media paths and SHA-256 hashes, device identity, and probe version. The trailer records EOS for every source and any probe drops/errors. Avoid pointers, timestamps alone, or synthetic boxes as proof.

## Verification gate, written before implementation

1. CPU schema/contract tests feed `tests/apps/issue_453/verify.py` good evidence and independent negative fixtures: ordinary nvinfer preprocessing, wrong tensor name/shape/producer/target, wrong source/frame pairing, detections outside ROIs, missing EOS, and forged or absent consumption evidence. Each invalid case must fail.
2. A CPU build/link gate proves the probe attaches to the intended open runtime interfaces, with no EULA binary or upstream sample edit. Record how the actual consumption point is observed.
3. The optional AMD run must use real preprocess/custom-lib and nvinfer/MIGraphX paths, nonzero detections inside configured ROIs, per-source/frame evidence, hashes, and EOS. If that gate is explicitly selected and model/custom lib/media is missing, fail with the missing prerequisite; do not pass via SKIP or synthetic records.

Run local CMake/CTest, linker and boundary checks applicable to touched trees. GPU work waits for the assigned hardware gate; default sandbox device visibility is not a hardware verdict.

## Done

The independent negative oracles pass, a real AMD run emits accepted evidence without bypass, and #453 can consume it in its full acceptance gate. The implementation PR uses `Closes #643` and `Refs #55`; #453 remains open until its own gate passes.
