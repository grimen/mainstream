# Packet 455 — unmodified OpenCV dsexample sample

**Issue:** https://github.com/grimen/mainstream/issues/455
**Base/branch:** `integration/v0.1` → `packet/455` in its own worktree.
**Status:** contract and CPU-side test authoring ready; AMD execution and final acceptance pending usable GPU hardware.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-opencv-test/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #269/#358 dsexample with WITH_OPENCV=1.
- Fixture: Use a known clip and pinned MIGraphX detector; build the upstream gst-dsexample OpenCV variant.
- Required behavior: The app reaches EOS; detected-box pixels show the expected blur/variance drop against an unblurred reference while pixels outside boxes remain unchanged within a declared tolerance.
- Failure boundary: A test that merely sees detections or EOS without checking altered pixels is insufficient.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_455/` and `tests/fixtures/issue_455/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #455, post the start comment, and create `packet/455` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_455/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #455; the implementation PR body contains `Closes #455`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft record (2026-09-30)

The additive `tests/apps/issue_455/` harness compiles the unchanged app to an object, verifies manifest hashes, and tests an independent evidence oracle. A deterministic textured clip is committed under `tests/fixtures/issue_455/`. No AMD path was run. The AMD acceptance CTest is a named default SKIP, and explicit opt-in fails before launching an app because a pinned MIGraphX detector and real same-frame RGBA pad probe (#644) are not yet available. A0 registration is handed off as a one-line `add_subdirectory(apps/issue_455)` change; shared CMake is untouched here. The issue and draft PR remain open/incomplete pending the exact deferred commands in the harness README.
