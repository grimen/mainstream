# Packet 464 — unmodified 3D body pose sample

**Issue:** https://github.com/grimen/mainstream/issues/464
**Base/branch:** `integration/v0.1` → `packet/464` in its own worktree.
**Status:** AMD acceptance passed on the 7900 XT. The recorded source patch links uridecodebin through nvvideoconvert and selects the open tracker.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/reference_apps/deepstream-bodypose-3d/`
- Existing runtime prerequisites to check, not reimplement inside this packet: PeopleNet and BodyPose3DNet ONNX through MIGraphX, tracker, pose msgconv path.
- Fixture: Use a short known-person clip and pinned models; use file/memory broker output to avoid an external service.
- Required behavior: At least one tracked person has 34 finite 3D keypoints, an overlay/skeleton, and a pose JSON payload; tracking IDs remain stable over the sampled sequence and EOS occurs.
- Failure boundary: Nonzero detections without keypoints or payload do not satisfy the app contract.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_464/` and `tests/fixtures/issue_464/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #464, post the start comment, and create `packet/464` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_464/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #464; the implementation PR body contains `Closes #464`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.


## CPU-only draft record (2026-09-30)

The packet-owned harness checks the contract independently of the app output. A seeded 320×180, 12-frame stylized person clip has SHA-256 `46a33b968bdeb227346290eb74f1083dd652b33f96abd112fc0832097f5c1474`. The manifest pins that clip and the unchanged app/config/source inputs, and records the 34×4 finite pose, inclusive 0–1 confidence, stable ID over three distinct frames, visible skeleton segment, broker payload, and EOS requirements. A geometric clip alone does not establish PeopleNet detection or BodyPose3DNet inference.

The local Ninja object target compiles the unchanged pose input-layer source against declaration-only test headers. The full app build needs Eigen on this host. A separate attempted compile of the unchanged event-message payload source exposed duplicate `NvDsJoint`/`NvDsJoints` declarations through open headers; linked owner follow-up: [#659](https://github.com/grimen/mainstream/issues/659). Neither source was modified. Seven verifier unit tests pass; focused CTest has two passes and the named AMD acceptance SKIP. Explicit `ISSUE464_ENABLE_AMD=1` fails before launching an app because both model hashes and a real capture probe are absent. No AMD/device validation is claimed.

A0 registration handoff: add `add_subdirectory(apps/issue_464)` to the shared `tests/CMakeLists.txt` after owner review. The packet does not edit that shared file.

Before AMD acceptance, pin the actual PeopleNet and BodyPose3DNet ONNX SHA-256 values in the manifest, make the real unchanged app buildable, and wire a probe that captures its saved JSON, overlay/skeleton, file or memory broker pose records matched to the same sampled track and pose values within 0.0001, track IDs, and EOS. Then run, on the approved AMD path:

```sh
sha256sum tests/fixtures/issue_464/person-12f.mp4 src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream_pose_estimation_app.cpp src/apps/reference_apps/deepstream-bodypose-3d/configs/config_infer_primary_peoplenet.txt src/apps/reference_apps/deepstream-bodypose-3d/configs/config_infer_secondary_bodypose3dnet.txt "$ISSUE464_PEOPLENET" "$ISSUE464_BODYPOSE3DNET"
cmake -S src -B build -G Ninja && cmake --build build
ISSUE464_ENABLE_AMD=1 ctest --test-dir build -R '^issue_464_' --output-on-failure -j1
ctest --test-dir build --output-on-failure -j1
sh tools/linker-oracle.sh build
just boundary
just lint
```

## AMD acceptance record (2026-10-05)

`patches/issue-464-amd-source.patch` is the unavoidable source change: uridecodebin does not advertise `memory:NVMM`, and `nvstreammux` accepts only that feature, so the source bin links the decoder into `nvvideoconvert`. `MAINSTREAM_BODYPOSE_TRACKER_LIB` and `MAINSTREAM_BODYPOSE_TRACKER_CONFIG` select `libnvds_nvdcf.so` when set; the NVIDIA tracker paths stay the default. Committed PeopleNet and BodyPose3DNet config bytes are unchanged. The registered test rewrites only its temporary copies (`network-mode=0`, `batch-size=1`, no engine file, no missing custom-lib path) and points them at locally generated ONNX graphs. Those graphs are not NGC downloads. PeopleNet's first output is `output_bbox/BiasAdd:0` shaped `[1,7,1]`. BodyPose3DNet's `pose25d` is 34 crop-space joints. Hashes were pinned before either GPU run.

Host build: `cmake -S src -B build/host -G Ninja -DISSUE_464_ENABLE_AMD=ON` with `/usr/bin/gcc` and `/usr/bin/g++`. Eigen 3.4.0 headers are fetched into the build directory. `issue_464_contract` and `issue_464_fixture` passed. `ctest -V -R '^issue_464_amd_acceptance$'` passed twice, serially, on renderD128 (`0000:03:00.0`, `1002:744c`, gfx1100, Chip ID `0x744c`). The child alone had `HIP_VISIBLE_DEVICES=0`. Each run reached `End of Stream` with exit 0, tracking id 1 on frames 0–11, 35 skeleton lines, and saved JSON matching the broker pose within 0.0001. `fuser /dev/kfd` was idle before each run.
