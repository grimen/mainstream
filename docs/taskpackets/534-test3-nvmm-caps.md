# Packet 534 — unmodified deepstream-test3 portable NVMM caps

**Issue:** https://github.com/grimen/mainstream/issues/534
**Base/branch:** `integration/v0.1` → `packet/534` in its own worktree.
**Status:** contract and CPU-side test authoring ready; exact caps-path validation and any AMD device-path check remain for implementation.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-test3/deepstream_test3_app.c`
- Existing runtime prerequisites to check, not reimplement inside this packet: #282/#476 existing six-case N-URI suite; decoder/nvurisrcbin/convert caps path.
- Fixture: Use tests/apps/test3_multiuri/ existing generated clips/configs and the URI, YAML, and performance unmodified-app modes.
- Required behavior: Each of the three modes negotiates truthful memory:NVMM caps at cb_newpad, produces per-source frames in the expected count, and reaches EOS without editing deepstream_test3_app.c.
- Failure boundary: Do not advertise NVMM on host-only memory or hide this core caps failure behind an optional-plugin SKIP.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file and the existing `tests/apps/test3_multiuri/` harness/fixtures. For the narrow caps fix, this packet also owns `src/libs/gstelements/urisrcbin/`, `src/libs/gstelements/v4l2dec/`, and `src/libs/gstelements/videoconvert/` only where a test demonstrates that path must change; retain those paths' CODEOWNERS review. Audit existing tests first instead of duplicating them.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside the three named caps-path trees, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. The existing test3 harness is already registered in `tests/CMakeLists.txt`; A0/build owner reviews any necessary registration change. Do not edit the upstream test3 app.

## Test-first sequence

1. Self-assign issue #534, post the start comment, and create `packet/534` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/test3_multiuri/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP only when that component is actually absent; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On CPU and, when device caps are involved, AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified deepstream-test3 app builds and all three URI, YAML, and performance modes run to EOS with truthful NVMM caps and per-source frame assertions.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #534; the implementation PR body contains `Closes #534`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.
