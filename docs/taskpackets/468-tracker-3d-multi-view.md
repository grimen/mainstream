# Packet 468 — unmodified multi-view 3D tracker sample

**Issue:** https://github.com/grimen/mainstream/issues/468
**Base/branch:** `integration/v0.1` → `packet/468` in its own worktree.
**Status:** contract and CPU-side test authoring ready; AMD execution and final acceptance pending usable GPU hardware.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/reference_apps/deepstream-tracker-3d-multi-view/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #366 multi-view tracker, #383/#374 messaging adapters, calibrated four-camera fixture and local Kafka.
- Fixture: Use the shipped four-camera dataset/config generation and local Kafka broker; Inference Builder flow is outside this packet.
- Required behavior: Kafka receives 3D track messages and a person present in at least two camera views has one global ID; all four streams reach EOS.
- Failure boundary: Per-camera 2D IDs without cross-view fusion or messages are insufficient.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_468/` and `tests/fixtures/issue_468/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #468, post the start comment, and create `packet/468` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_468/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #468; the implementation PR body contains `Closes #468`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft record (2026-09-30)

The packet-owned oracle uses the sample's open protobuf `Frame` shape (`id`, `sensorId`, `objects[].id`, `objects[].type`, `objects[].bbox3d.coordinates`) and local Kafka topic. Seven unit tests pass, including negative 2D-only/no-message cases. The manifest pins hashes for the unchanged four-camera script, configurator, Kafka client/schema, and config templates. CPU source checks compile Python text in memory and verify four camera slots, sensor IDs, calibration paths, `MultiViewAssociator`, broker sink, and PeopleNet Transformer ONNX config. The shipped `assets/datasets.zip` binary was not read; the approved four-camera dataset and detector/pose ONNX hashes remain unset. The AMD opt-in fails before app launch while these inputs and the real collector are unavailable. No device or Kafka runtime validation is claimed.

A0 registration handoff: `add_subdirectory(apps/issue_468)` in shared `tests/CMakeLists.txt`. Do not claim root CTest coverage until that owner change is reviewed. The CPU focused CTest can be configured from a standalone wrapper without editing shared files.

The AMD owner must pin the approved four-camera video/calibration and PeopleNet Transformer/BodyPose3DNet model hashes; generate the sample's configs with the unchanged `utils/deepstream_auto_configurator.py --dataset-dir=... --enable-msg-broker --enable-osd --detector-config=config_pgie.txt --tracker-config=config_tracker.yml --config-overrides=override_tracker_4cam.yml --output-dir=...`; run the unmodified DeepStream-container flow with the mainstream tracker and local Kafka; capture raw protobuf payloads and decode them with the shipped schema; capture independent Camera1–Camera4 EOS events; then feed that evidence to `verify.py`. Inference Builder is outside this packet. Exact deferred AMD gates:

```sh
sha256sum "$ISSUE468_CAM1" "$ISSUE468_CAM2" "$ISSUE468_CAM3" "$ISSUE468_CAM4" "$ISSUE468_DETECTOR_ONNX" "$ISSUE468_POSE_ONNX"
cmake -S src -B build -G Ninja && cmake --build build
ISSUE468_ENABLE_AMD=1 ctest --test-dir build -R '^issue_468_' --output-on-failure -j1
ctest --test-dir build --output-on-failure -j1
sh tools/linker-oracle.sh build
just boundary
just lint
```
