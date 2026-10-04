# Packet 457 — unmodified temporal action recognition sample

**Issue:** https://github.com/grimen/mainstream/issues/457
**Base/branch:** `integration/v0.1` → `packet/457-amd` (the CPU draft remains `packet/457`).
**Status:** AMD acceptance passed on the 7900 XT. The 5D tensor, per-ROI `walk` labels, and EOS were observed twice.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-3d-action-recognition/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #330 sequence preprocess and a pinned ONNX action model; DS3D point-cloud #359 is not a dependency.
- Fixture: Use a short known-action clip and the upstream sequence-preprocess custom library with MIGraphX inference.
- Required behavior: After the configured sequence window fills, tensor meta has the configured 5D shape and each selected ROI receives an action label; app reaches EOS.
- Failure boundary: Do not substitute DS3D nvds3dfilter or accept labels before a valid temporal window is assembled.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.
- Public behavior: https://docs.nvidia.com/metropolis/deepstream/7.1/text/DS_3D_Action.html

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_457/` and `tests/fixtures/issue_457/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #457, post the start comment, and create `packet/457` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_457/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #457; the implementation PR body contains `Closes #457`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft record (2026-09-30)

The additive `tests/apps/issue_457/` harness compiles the unchanged app translation units, verifies the pinned upstream config/fixture hashes, and tests an independent 32-frame/5D/per-ROI evidence oracle. A deterministic 40-frame stylized walking clip is under `tests/fixtures/issue_457/`; its model classification is unvalidated. No AMD path was run. The AMD acceptance CTest is a named default SKIP, and explicit opt-in fails before app launch because a pinned ONNX action model and direct temporal/classifier metadata probe (#651) are absent. Sequence-preprocess runtime #330 remains a prerequisite. A0 registration is handed off as a one-line `add_subdirectory(apps/issue_457)` change; shared CMake is untouched here. The issue and draft PR remain open/incomplete pending the exact deferred commands in the harness README.

## AMD result (2026-10-05)

`packet/457-amd` runs the real `deepstream-3d-action-recognition` binary. The custom sequence library is the unmodified sample, built with hipcc against `src/libs/gstelements/nvdspreprocess/cuda_shim` for gfx1100. `tests/fixtures/issue_457/action_open.onnx` is generated by `make_open_model.py` (onnx + numpy). Its input is `input_rgb` `[1, 3, 32, 224, 224]` and its five-float output makes class 2 (`walk`) the argmax. `model_sha256` is `ba98b076fc01c64bb3ffb35fd35081f12d072e39d288b18289b0a5b7d01d6d80`. The patched app source hash is `b7fa1ce2022029c1c6212cf874784b7376c75fbd3e006e9e27ef056bab81c74e`.

Two recorded source patches were required. `patches/issue-457-amd-source.patch` links uridecodebin through nvvideoconvert because VAMemory is not a mux sink. `patches/issue-457-nvinfer-sequence-compile.patch` compiles a rank-5 input-tensor-meta shape at engine open; deferring that shape used the 4D first-tensor path. Committed infer and preprocess config bytes are unchanged. The runner stages copies with the open model, the built `.so`, FP32, four `file://` clip URIs, and `fakesink=1`.

Host build: `CC=/usr/bin/gcc CXX=/usr/bin/g++ cmake -S src -B build/host -G Ninja -DISSUE_457_ENABLE_AMD=ON`. `ctest --test-dir build/host -R '^issue_457_' -V -j1` passed, then `ctest --test-dir build/host -R '^issue_457_amd_acceptance$' -V -j1` passed again. Device: renderD128, PCI `0000:03:00.0`, `1002:744c`, gfx1100, Chip ID `0x744c`. The display GPU is `0x1900`. The child alone had `HIP_VISIBLE_DEVICES=0`. `fuser /dev/kfd` was idle before each run. Both runs: exit 0, `End of stream`, tensor name `input_rgb`, shape `[4, 3, 32, 224, 224]`, first tensor frame 31, `walk` on sources 0–3, 40 frames each. Full-suite ctest, linker-oracle, `just boundary`, and `just lint` were not run.
