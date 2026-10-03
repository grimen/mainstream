# Packet 454 — unmodified optical flow sample

**Issue:** https://github.com/grimen/mainstream/issues/454
**Base/branch:** `integration/v0.1` → `packet/454` in its own worktree.
**Status:** AMD acceptance passed on the RX 7900 XT. The registered ctest builds and launches the unmodified app.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-nvof-test/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #188/#357 optical flow and #320 flow metadata.
- Fixture: Generate a deterministic translated-pattern clip with known displacement and run HIP optical flow.
- Required behavior: Each frame after the first carries NvDsOpticalFlowMeta; mean motion vector matches the known translation within a tolerance set before implementation; visual output has configured dimensions and reaches EOS.
- Failure boundary: A visual-only output or flow metadata without a direction/magnitude check is insufficient.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_454/` and `tests/fixtures/issue_454/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #454, post the start comment, and create `packet/454` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_454/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #454; the implementation PR body contains `Closes #454`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU draft evidence (2026-09-30)

- Contract oracle was written first; running it against `/dev/null` failed because no flow frames were present. Its self-check rejects visual-only output and reversed flow.
- The fixture is a seeded 1280×720, eight-frame H.264 clip translated +2 pixels per frame. `tests/fixtures/issue_454/manifest.json` records its SHA-256, seed, dimensions, and tolerances. No model is used.
- The unchanged upstream app compiles and links with existing CPU test stand-ins. That binary is compile evidence only. `flow_probe.c` observes the named optical-flow and visualization elements through pad probes and checks the open metadata ABI without changing the app. The opt-in runner rejects the stand-in binary and requires a separately built real-runtime app.
- CPU checks passed: standalone Ninja/CMake configuration and serial CTest (2/2), root Ninja/CMake configuration, `nvdsgst_meta` build, unchanged app compile/link, probe compile with `-Werror`, focused `scaffold_smoke` CTest (1/1), `just lint`, `just boundary`, and `git diff --check`. The acceptance runner returned its named opt-in SKIP. No device workload was run.
- The 2026-09-30 draft stopped at a named opt-in SKIP and a caller-supplied binary. The AMD section below replaces that path: the shared `tests/CMakeLists.txt` line registers this directory, and the ctest builds the unmodified app itself.

### AMD acceptance

`tests/CMakeLists.txt` registers this directory. `issue_454_amd_accept` is off unless `ISSUE_454_ENABLE_AMD=ON`, so a CPU configure does not SKIP it. The test compiles `src/apps/sample_apps/deepstream-nvof-test/deepstream_nvof_test.c` unchanged, links the HIP `cudaGetDevice` calls, and launches that binary on `tests/fixtures/issue_454/translated_pattern.mp4`. `run_acceptance.py` is not the acceptance test.

Host configure and the serial runs, with `/usr/bin/gcc` and `/usr/bin/pkg-config`:

```sh
cmake -G Ninja -S src -B build/host \
  -DCMAKE_C_COMPILER=/usr/bin/gcc -DCMAKE_CXX_COMPILER=/usr/bin/g++ \
  -DISSUE_454_ENABLE_AMD=ON
cmake --build build/host --target gstnvof gstnvmultistream gstnvmultistreamtiler \
  gstnvvideoconvert gstnveglglessink gstnvv4l2dec
ctest --test-dir build/host -R '^issue_454_amd_accept$' -j1 -V
```

On 2026-10-04 that ctest passed twice in a row on the RX 7900 XT (PCI 1002:744c, gfx1100, renderD128, HIP ordinal 0). Each run printed `ISSUE_454_DEVICE: name=AMD Radeon RX 7900 XT integrated=0`, eight flow lines on `cuda_device` with increasing HIP hits, visual frames at 1280×720, and one `End of stream`. Frames 1–7 had mean horizontal motion inside the manifest tolerance of 2.0±1.0 and vertical motion inside 0.0±0.75. The contract oracle still rejects visual-only output and a reversed flow.
