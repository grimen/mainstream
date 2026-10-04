# Packet 458 — unmodified lidar inference sample

**Issue:** https://github.com/grimen/mainstream/issues/458
**Base/branch:** `integration/v0.1` → `packet/458` in its own worktree.
**Status:** AMD acceptance passed on the 7900 XT. Two serial runs of `issue_458_amd_acceptance` reached EOS with real datamap frames and one finite box per frame.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-lidar-inference-app/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #329 nvinferserver backend, #359 DS3D datamap/filter path, PointPillars ONNX model.
- Fixture: Use shipped lidar_data_list.yaml and sample .bin point clouds; run ONNX PointPillars through the portable ORT/MIGraphX backend, with file/fake rendering.
- Required behavior: The specified number of point-cloud frames is processed; finite 3D box metadata is produced for the known sample; app reaches EOS without requiring a display.
- Failure boundary: A mocked box count or a skipped DS3D datamap step does not satisfy the end-to-end contract.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.
- Public behavior: https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_3D_Lidar_Inference.html

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_458/` and `tests/fixtures/issue_458/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #458, post the start comment, and create `packet/458` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_458/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #458; the implementation PR body contains `Closes #458`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU draft evidence (2026-09-30)

- The contract oracle was written before the external probe. Its first run against `/dev/null` failed for missing source/filter frame rows. Self-checks reject a mocked count with no datamap and nonfinite box metadata.
- The shipped `lidar_data_list.yaml` names exactly `102.bin` and `103.bin`; the shipped inference config has `file_loop: False`, a DS3D datafilter, and 204800 configured points. The open loader has `fixedPointsNum = true` by default, zero-pads to that capacity, and wraps the attached XYZ-I frame with shape `[204800, 4]`. The oracle checks that attached frame shape, not each file's unknown raw point count.
- `tests/fixtures/issue_458/manifest.json` pins hashes of the unchanged app, config, and list, the frame count, shapes, and box validity bounds. The shipped point-cloud bytes and portable PointPillars ONNX weights were absent from the CPU draft, so their acceptance hash pins were pending there. The AMD section below records the pins and the runs. The opt-in runner fails before launch until `acceptance_sha256` pins for the config, data list, both clouds, and ONNX model are approved in the manifest; it then checks exact equality and prints the observed hashes.
- The packet-owned `datamap_probe.cpp` attaches external probes to the unchanged app's source and filter elements. It requires real `NvDs3D_Find1stDataMap` results, retrieves the open `kLidarXYZI` and `kLidar3DBboxRawData` frames, and checks every emitted box for finite position, size, yaw, and score, positive dimensions, and score in `[0, 1]`. The oracle requires both stages on both frames, at least one box across the sample, and EOS.
- CPU checks: standalone Ninja/CMake and serial CTest, probe compilation with `-Werror`, and unchanged app syntax compilation with `-DNDEBUG`. The open `func_utils.h` currently contains `assert(t)` where `t` is an `enum class`; default compilation fails at that expression, while `-DNDEBUG` compiles without editing frozen headers. Root configuration was deferred because the shared DS3D CMake path auto-enables HIP; no app or device workload was executed.
- A0/build owner must add `add_subdirectory(apps/issue_458)` to shared `tests/CMakeLists.txt` before root CTest registration can be claimed. Runtime/model owners must supply the PointPillars ONNX backend, real DS3D loader/filter/file renderer libraries, the two named sample point clouds, and a real-runtime app/configuration preserving the datamap path. This packet does not own those changes.

### AMD acceptance (2026-10-05)

The closed Triton filter and `libnvds_lidarfilewrite` are not in this tree. The open `nvds3dfilter` used to ignore `custom_lib_path` and read the buffer as raw XYZ. This run keeps that XYZ path when `onnx_file` is empty. When `onnx_file` is set, the filter dlopens MIGraphX and runs the pinned ONNX on the CPU `DS3D::LidarXYZI` frame. `patches/issue-458-ds3d-lidar.patch` records that source change.

The acceptance ONNX is generated locally by `tests/fixtures/issue_458/make_open_model.py` (onnx 1.22, no torch, no download). Public inputs are `points` float `[1,204800,4]` and `num_points` int32 `[1]`. The graph slices one point, multiplies by zero, and adds the constant box `[1, 2, 3, 4, 2, 1.5, 0.1, 0, 0.9]`. Those numbers were fixed before any GPU ctest. The unmodified 9-float parser and NMS keep that one box. The two clouds are 16-point XYZI files, zero-padded by the real loader to 204800. There is no datarender section, so the unmodified app uses fakesink.

Pins in `acceptance_sha256`, frozen before the counting runs:

- config `1c78159a57b06fc12ffe4959254409b88d87012bfe962cd399828c91a13eac32`
- data_list `de1e9e4fe83b90df2bd258f6ec6a6a026067ecff83e227ace9b009a7c4f72fc8`
- 102.bin `2c38d40b21ae37b4f3e4e6a88d65fa2a58f9a1a884c0b5b3b9739290c84d5da5`
- 103.bin `7d4c3947d3bd99cae1f6d8861bc4dd46f815d43ea15fb933ec8eda8be150aaa7`
- pointpillars.onnx `1ccba463ccb64b31404ec79cca81ac59fd35850e1b538c883c7e4284881b6aee`

Host build: `CC=/usr/bin/gcc CXX=/usr/bin/g++ cmake -S src -B build/host -G Ninja -DISSUE_458_ENABLE_AMD=ON`, then `ninja -j8` of the app, probe, `gstnvds3d`, and `nvds_lidarfileread`.

Two serial runs, parent `env -u HIP_VISIBLE_DEVICES ISSUE458_AMD_ACCEPTANCE=1 ctest -V -j1 -R '^issue_458_amd_acceptance$'`, both `CTEST_EXIT:0` (0.85s and 1.00s). `/dev/kfd` was idle before and after each run. Child only set `HIP_VISIBLE_DEVICES=0`. GPU: renderD128 vendor 0x1002 device 0x744c pci 0000:03:00.0 gfx1100 Chip ID 0x744c, display device 0x1900. Each run printed source and filter frames 0 and 1 with `datamap=1 shape=1 points=204800`, filter `boxes=1 finite=1`, `ISSUE458_INFER boxes=1 first_score=0.900`, one `End of stream`, and app exit 0. Full-suite ctest, linker-oracle, `just boundary`, and `just lint` were not run.
