# Packet 465 — unmodified IPC super-resolution sample

**Issue:** https://github.com/grimen/mainstream/issues/465
**Base/branch:** `integration/v0.1` → `packet/465` in its own worktree.
**Status:** contract and CPU-side test authoring ready; AMD execution and final acceptance pending usable GPU hardware.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/reference_apps/deepstream-ipc-test-sr/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #345 Unix-fd IPC and #358 video-template SR custom library; #343 smart-record is unrelated.
- Fixture: Generate a short clip; run server and client over an isolated Unix socket using pinned super_resolution.onnx.
- Required behavior: Client imports DMABUF fds without per-frame copy; client frame count equals server count; output dimensions equal input dimensions times the configured SR scale; both ends reach EOS.
- Failure boundary: The SR suffix means super-resolution, not smart record; a smart-record test cannot satisfy this packet.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_465/` and `tests/fixtures/issue_465/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #465, post the start comment, and create `packet/465` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_465/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #465; the implementation PR body contains `Closes #465`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft evidence (2026-09-30)

- The source/config tree above remains unchanged. The seeded fixture generator creates eight
  H.264 frames at 224×224 and 8 fps; `tests/fixtures/issue_465/manifest.json` pins its
  SHA-256, seed, codec, count, dimensions and the five read-only source/config hashes.
  The oracle expects eight server and client frames, 672×672 SR output (configured 3×),
  one EOS at each end, DMABUF on every client buffer, one additional import hit per
  frame, and zero host-copy hits. Mutations for a copy, absent import counter, wrong
  width and missing EOS fail the oracle.
- `cmake -S tests/apps/issue_465 -B /home/jonas/Dev/mainstream-465-cpu -G Ninja`,
  `cmake --build /home/jonas/Dev/mainstream-465-cpu`, and focused `ctest --test-dir
  /home/jonas/Dev/mainstream-465-cpu --output-on-failure -j1` passed: three CPU
  cases passed and `issue_465_amd_acceptance` named its explicit opt-in skip.
  The unchanged app passed `cc -std=gnu11 -fsyntax-only` with the repository's
  public include path, CPU test stubs and GStreamer C flags. `nix develop --command
  just lint` and `just boundary` passed. No device workload was run.
- The acceptance runner verifies SHA-256 pins for the real app, SR custom library,
  ONNX model and data, Unix-fd plugin and all three configs before launch. These
  acceptance pins are deliberately null until the real runtime owner supplies and
  reviews those artifacts. With opt-in enabled, missing or changed pins fail.
  The external probe requires observable DMABUF memory and runtime-exported
  `gst_nv_unixfd_import_hits` and `gst_nv_unixfd_host_copy_hits` counters. The
  current open Unix-fd implementation does not expose the counters, so the
  no-copy oracle cannot pass on it. Runtime owner follow-up: #654. Its scope and
  any required counter exports need confirmation by that owner.
- A0/build-owner handoff: register `tests/apps/issue_465/CMakeLists.txt` from the
  shared `tests/CMakeLists.txt`. This packet leaves shared registration untouched;
  full-tree CTest registration remains pending. Full local Ninja/CMake, relevant
  CTest, linker oracle and AMD execution remain deferred under the CPU-only
  direction for this draft.

## Exact deferred AMD acceptance commands

After the runtime owner supplies a real unmodified app build, a DMABUF-capable
Unix-fd plugin with the two probe counters, pinned model/data/configs, and A0
registers this directory, update every null `acceptance_sha256` entry from
independently verified artifacts. In the approved AMD execution environment:

```bash
export ISSUE465_AMD_ACCEPTANCE=1
export ISSUE465_APP_WORKDIR=/absolute/path/to/unmodified/deepstream-ipc-test-sr
export ISSUE465_REAL_APP="$ISSUE465_APP_WORKDIR/deepstream_ipc_test_app"
export ISSUE465_UNIXFD_PLUGIN=/absolute/path/to/real/libgstnvunixfd.so
export ISSUE465_PLUGIN_DIR=/absolute/path/to/real/gst-plugins
export ISSUE465_TMP_ROOT=/absolute/path/to/home-backed/tmp
cmake -S tests/apps/issue_465 -B build/issue_465 -G Ninja
cmake --build build/issue_465
ctest --test-dir build/issue_465 -R '^issue_465_amd_acceptance$' --output-on-failure -j1
cmake -S src -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure -j1
sh tools/linker-oracle.sh build
just boundary
nix develop --command just lint
```

The environment paths above must resolve to independently pinned real artifacts.
Until the observed frame, memory, import/copy and EOS assertions pass, this packet
remains an incomplete CPU-only draft and issue #465 stays open.
