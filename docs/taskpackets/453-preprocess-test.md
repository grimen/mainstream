# Packet 453 — unmodified ROI preprocess sample

**Issue:** https://github.com/grimen/mainstream/issues/453
**Base/branch:** `integration/v0.1` → `packet/453` in its own worktree.
**Status:** contract and CPU-side test authoring ready; AMD execution and final acceptance pending usable GPU hardware.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-preprocess-test/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #191/#330 preprocess and input-tensor-meta path.
- Fixture: Use shipped config_preprocess.txt with generated clips containing known objects inside and outside configured ROIs.
- Required behavior: Preprocess tensor metadata matches configured shape, nonzero detections occur only inside configured ROIs, and nvinfer consumes input-tensor-meta before EOS.
- Failure boundary: A normal nvinfer preprocessing path that bypasses ROI tensor meta does not satisfy this sample.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_453/` and `tests/fixtures/issue_453/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #453, post the start comment, and create `packet/453` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_453/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #453; the implementation PR body contains `Closes #453`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft evidence (2026-09-30)

- The existing `tests/libs/gstelements/nvdspreprocess/` suite covers plugin-level
  tensor shape, ROI metadata, and HIP remap. No unchanged-app assertion overlaps
  this packet. `tests/apps/issue_453/` adds the sample-specific contract only.
- `python3 tests/fixtures/issue_453/generate.py` deterministically generates
  four 1920×1080, three-frame H.264 clips with geometric white targets at the
  centers of the shipped configured ROIs and red distractors outside them for
  sources 0–2. Source 3 has `process-on-roi=0`, so its single unit is the full
  frame. Seed 453 and all clip/config SHA-256 values are in `manifest.json`.
  These geometric targets do not establish TrafficCamNet detection accuracy;
  the required inside-detection count remains a measured AMD acceptance gate.
- Shipped preprocess shape is NCHW `8;3;544;960` with tensor name `input_1:0`,
  unique ID 5, target inference ID 1, and ROI unit counts 2+2+3+1. Acceptance
  requires `input-tensor-meta` consumption, at least one inside detection, and
  zero outside detections (2 px box tolerance). EOS alone and ordinary nvinfer
  preprocessing fail the verifier.
- The shipped configs reference `/opt/nvidia/deepstream/deepstream/lib/gst-plugins/libcustom2d_preprocess.so`
  and TrafficCamNet ONNX/labels/engine paths. They are runtime prerequisites,
  not packet-owned copies. `model_sha256` remains null until the clean model
  is supplied and hashed. The sample's nvinfer sink probe is compiled out, so
  an external metadata/infer probe is still required to prove consumption.
- Local CPU evidence: the unchanged sample compiled as a C++ object via the
  packet-local Ninja/CMake target (one warning in a frozen header). Serial
  packet-local CTest passed the contract test and named-skipped AMD acceptance.
  Explicit AMD opt-in without the real app/probe failed before launch. No GPU
  device probe or workload was run. Compiler temporary files used a home-backed
  `TMPDIR` because `/tmp` hit a disk quota.

### Deferred AMD gates (not executed in this CPU-only draft)

```bash
cmake -S src -B build -G Ninja
cmake --build build
MAINSTREAM_RUN_AMD_453=1 MAINSTREAM_453_REAL_APP=/path/to/real-runtime/deepstream-preprocess-test MAINSTREAM_453_EVIDENCE_PROBE=/path/to/preprocess-evidence.so ctest --test-dir build -R '^issue_453_amd_acceptance$' --output-on-failure -j1
ctest --test-dir build --output-on-failure -j1
sh tools/linker-oracle.sh build
just lint
just boundary
```

A0 must first register `add_subdirectory(apps/issue_453)` in
`tests/CMakeLists.txt`. The real-runtime binary must build from the unchanged
sample and use the shipped configs. The external probe must record preprocess
batch/tensor metadata, nvinfer's input-tensor-meta consumption, and every
object box classified against the source ROI before EOS. Record model hash,
AMD device identity, caps/memory type, exact commands and results. Keep this
issue open until that evidence passes.
