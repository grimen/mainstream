# Packet 469 — unmodified Service Maker temporal action apps

**Issue:** https://github.com/grimen/mainstream/issues/469
**Base/branch:** `integration/v0.1` → `packet/469` in its own worktree.
**Status:** contract and CPU-side test authoring ready; AMD execution and final acceptance pending usable GPU hardware.

## Inputs and contract

- Upstream app/config under test (read-only): `src/service-maker/sources/apps/cpp/deepstream_3d_action_recognition_app/ and src/service-maker/sources/apps/python/{flow_api,pipeline_api}/deepstream_3d_action_recognition_app/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #330 sequence preprocess and #386 Service Maker runtime; DS3D point-cloud #359 is not a dependency.
- Fixture: Use one known-action clip, the upstream sequence preprocess library, and pinned ONNX action model for the C++, Python Flow, and Python Pipeline variants.
- Required behavior: One CTest per variant confirms sequence tensor shape and action labels per ROI after the window fills; labels agree across all three variants and each reaches EOS.
- Failure boundary: One variant or a 3D point-cloud pipeline cannot stand in for all three temporal-action apps.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.
- Public behavior: https://docs.nvidia.com/metropolis/deepstream/7.1/text/DS_3D_Action.html

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_469/` and `tests/fixtures/issue_469/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #469, post the start comment, and create `packet/469` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_469/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #469; the implementation PR body contains `Closes #469`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.
