# Packet 459 — unmodified Triton backend ensemble sample

**Issue:** https://github.com/grimen/mainstream/issues/459
**Base/branch:** `integration/v0.1` → `packet/459` in its own worktree.
**Status:** AMD acceptance passed on the 7900 XT. Two serial runs of `issue459_acceptance` reached EOS with independent per-stream backend counts and vehicle classifier labels.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/TritonBackendEnsemble/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #329 nvinferserver/Triton ensemble and custom backend APIs.
- Fixture: Use shipped ensemble config/repository and pinned ONNX vehicle/classifier models, invoking the unmodified custom processor/backend through deepstream-app.
- Required behavior: Vehicle objects receive classifier labels and the backend request-count output increases independently for each stream ID; app reaches EOS.
- Failure boundary: A direct ORT single-model call cannot replace Triton ensemble scheduling or the custom-backend count output.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_459/` and `tests/fixtures/issue_459/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #459, post the start comment, and create `packet/459` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_459/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #459; the implementation PR body contains `Closes #459`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

### AMD acceptance (2026-10-05)

Triton is not installed. `nvinferserver` schedules `Primary_Detector` and `triton_custom_backend_ensemble` itself: one MIGraphX primary, then the unmodified `recommended.cc` count backend and the two classifier graphs joined by the unmodified custom processor. `patches/issue-459-triton-ensemble.patch` records that source change. `secondary_reinfer_interval` stays unparsed, so every qualifying vehicle is counted. A direct ONNX Runtime call is not the acceptance path.

The three ONNX files are generated locally by `tests/fixtures/issue_459/make_open_model.py` (onnx 1.22, no torch, no download). Primary input is `input_1:0` `[1,3,32,32]`; class 0 coverage is 0.90 and the box fractions are 0.50. Make peak index 6 and type peak index 0 are 0.80. Those constants were fixed before any GPU ctest. The clip is a local 4-frame 1280×720 H.264 file. Built backend and processor `.so` files are not committed; their hashes are pinned.

Pins frozen before the counting runs:

- config `efbf14360fec1604bb9233ebf546d1ba5bebed6775ca703598f86a172e39eeea`
- primary cfg `17db9f41f9143d7299c14ba5e3a6c180ced5f49c8022b361752301f03e4419ff`
- secondary cfg `cf6869c954af84ee818ee40bfc21a8e43121ce1886365e03707af15f84bd72f5`
- ensemble pbtxt `fac7c5fe78a03f3901d4d5105b93bc395eb08c0071b5a1e9ccc2266b10750630`
- backend pbtxt `50cb975255084fdf366df2d371026b3294a3bdc6d2d950c053e3cf632cfe3583`
- processor `a0bc3c1cc91a2aa6828070eb67f4b9e058b51a8f8c6e8babbaaae1784efe0513`
- recommended.cc `a40ba04eff44c02d371364e97bc09a7784b87c6a89910fa128d99262f64b186a`
- media `4ddc24fc9692847cee74aa9d14127509a7c1ba69d1443b7ff3b9b9f5885c7c68`
- primary.onnx `7ad3a4b697c62eefa507460a22df8a192ed69f3c16106d7947e0ca341774f0bd`
- vehicle_make.onnx `536e56134040bbcc8f502be3741a68dc31018a568ff1444cb0e855daa1476b7d`
- vehicle_type.onnx `9b6a4b1ec4acf28043ef1b60e7b54f4197bf49ae70b22dfe3d7d749e2e4cba0c`
- backend `.so` `c93b4b053cfa438e54ce3964a78a726c706d92e3184d3ead0848c4cdf96a2143`
- processor `.so` `ed4f3461b4ef593cc9f3838c89cee342b2da27a817c682c39553ccd1483e28f5`
- observer `9e01c705b0acee0b77c9349a594a93601bc91d667c9d6d4643a6277622d4abda`

Host build: `CC=/usr/bin/gcc CXX=/usr/bin/g++ cmake -S src -B build/host -G Ninja`, then `ninja -C build/host -j8 issue459_runtime`. CPU `ctest -j1 -R '^issue459_'`: trace contract passed, acceptance skipped, backend counts passed (batch 0,1,2,3 then a second execute).

Two serial runs, parent `env -u HIP_VISIBLE_DEVICES ISSUE459_ENABLE_GPU=1 ISSUE459_TRACE_JSON=<new file> ctest --test-dir build/host -V -j1 -R '^issue459_acceptance$'`, both `CTEST_EXIT:0` (2.20s and 2.21s). `/dev/kfd` was idle before and after each run. The child alone set `HIP_VISIBLE_DEVICES=0`. GPU: renderD128 vendor 0x1002 device 0x744c pci 0000:03:00.0 gfx1100 Chip ID 0x744c, display device 0x1900. Each run printed streams 0–3 with distinct advancing counts through 4, `vehicle_make=ford` and `vehicle_type=coupe` at 0.80000001, `Received EOS`, and `PASS: independent stream counts, vehicle labels, and EOS`. Full-suite ctest, linker-oracle, `just boundary`, and `just lint` were not run.
