# Packet 448 — unmodified GPU appsrc sample

**Issue:** https://github.com/grimen/mainstream/issues/448
**Base/branch:** `integration/v0.1` → `packet/448` in its own worktree.
**Status:** AMD acceptance landed in #728. A8 decision #710 records the config and residency boundary below.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/deepstream-appsrc-cuda-test/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #300 surface create, #306 HIP mapping, #347 device residency.
- Fixture: Generate bounded RGBA, NV12, and I420 raw inputs. AMD acceptance loads a pinned ONNX through a test-local `dstest_appsrc_config.txt` in the run directory. The shipped `dstest_appsrc_config.txt` stays the NVIDIA ResNet18 reference and is not rewritten. A fixture-config run is not literal shipped-config acceptance.
- Required behavior: For each format, appsrc negotiates truthful memory:NVMM caps, the appsink receives the expected frame count with object meta, and the appsink branch teed from the nvinfer buffer stays `NVBUF_MEM_CUDA_DEVICE`. The display branch through `nvdsosd` may download to system memory. The child log must name `onnx compiled backend=migraphx target=gpu`.

## A8 decision (#710)

Decided 2026-10-05. This resolves the two ownership conflicts without reopening #448.

1. Config. Permit the unmodified shipped config file plus the pinned test-local config the harness writes next to the app. Do not assign a shipped-config portability change. The NVIDIA `/opt/nvidia` paths are not this host's acceptance files.
2. Residency. The acceptance boundary is the appsink branch in `patches/issue-448-appsink-device-tee.patch`: `streammux -> nvinfer -> tee -> appsink` stays device-resident. The display branch `tee -> nvvideoconvert -> nvdsosd` may use system memory. That download is outside this packet. No new OSD owner issue is opened.
3. Registration and provider evidence. `tests/CMakeLists.txt` already contains `add_subdirectory(apps/issue_448)` from #728. The nvinfer element logs the backend and MIGraphX target it actually compiled, and `issue_448_amd_accept` fails unless that line is `migraphx` / `gpu`.

Leave #650, #654, and frozen headers untouched. Leave #55 open.
- Failure boundary: An unsupported CUDA-shim call or a device-to-host copy on the GPU path fails the test; it is not an optional-plugin skip.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_448/` and `tests/fixtures/issue_448/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #448, post the start comment, and create `packet/448` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_448/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #448; the implementation PR body contains `Closes #448`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.
