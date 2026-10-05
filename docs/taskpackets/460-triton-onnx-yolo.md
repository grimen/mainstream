# Packet 460 — unmodified Triton and nvinfer YOLO variants

**Issue:** https://github.com/grimen/mainstream/issues/460
**Base/branch:** `integration/v0.1` → `packet/460` in its own worktree.
**Status:** AMD acceptance passed on the 7900 XT (`renderD128`, PCI `0000:03:00.0`, `1002:744c`, gfx1100). Both variants reached EOS with 16 agreeing person/car detections. Model SHA-256 `56bb97be2788ed4e9acb461ccd6de3aa488723b938835835730455f75cf967c5`.

## Inputs and contract

- Upstream app/config under test (read-only): `src/apps/sample_apps/TritonOnnxYolo/`
- Existing runtime prerequisites to check, not reimplement inside this packet: #329 nvinferserver/Triton plus nvinfer custom parser path.
- Fixture: Use shipped configs, yolov3-10.onnx, and a known person/vehicle image clip through deepstream-app.
- Required behavior: One CTest per nvinferserver/custom-processor and nvinfer/custom-parser variant yields nonzero detections; boxes/classes agree across variants within a declared tolerance; both reach EOS.
- Failure boundary: A single passing variant does not close this two-variant issue.
- Contract provenance: the linked issue, open repository source/headers, and the project parity row. Derive expected values from these inputs before inspecting implementation output; record fixture/model hashes, dimensions, seeds, and numeric tolerances in the test manifest.

## Exclusive ownership and handoffs

- Own this packet file, `tests/apps/issue_460/` and `tests/fixtures/issue_460/` for additive harness, fixtures, and checks. Audit existing tests first and extend any overlapping coverage instead of duplicating it.
- Treat the upstream app/config tree above as an input. Preserve its source unchanged. If a source patch is genuinely unavoidable, stop and create a separately owned, reviewable `patches/` change with the required in-file notice; do not smuggle it into the harness.
- Runtime changes outside this tree, frozen headers, `includes/`, ABI goldens, and shared build files are outside ownership. File a linked, narrow owner follow-up for a proven runtime gap. A0/build owner registers a new local `CMakeLists.txt` in `tests/CMakeLists.txt`; coordinate that one-line handoff before claiming CTest coverage.

## Test-first sequence

1. Self-assign issue #460, post the start comment, and create `packet/460` from `integration/v0.1` in a fresh worktree.
2. Before implementation, add a contract-derived test in `tests/apps/issue_460/` that builds/runs the **unmodified** app, probes the exact output in Required behavior, and fails on the Failure boundary. State the expected numeric values/tolerance and capture a failing result for any uncovered gap. A fixed-parser or model fixture is acceptable only if it still exercises the named app path and metadata/output assertion.
3. Run CPU-safe compile/config/fixture checks now. CPU CI may report a named optional GPU/model/service SKIP; when the required hardware and dependencies are present, a regression or missing capability is a failure, not a SKIP.
4. On usable AMD hardware, run the app and its CTest with HIP/VA/MIGraphX as applicable. Capture device identity if used, model/media hashes, caps/memory type where relevant, the app output assertion, EOS, and exact command/result. Run the local Ninja/CMake build, relevant full CTest, `sh tools/linker-oracle.sh build`, and the boundary/lint checks. Local results are the pre-1.0 referee; GitHub Actions are not a merge gate.

## Done criteria

- The unmodified app/config builds against mainstream and runs to EOS on AMD hardware. The asserted output above passes; a green EOS-only smoke test is insufficient.
- The CTest is registered, runs on this machine with the required components present, and has a specific SKIP reason only for genuinely absent optional components. The PR records fixture provenance and local gate results.
- The diff stays within ownership or has separately reviewed owner changes; independent cross-family review is complete. Post the PR link on issue #460; the implementation PR body contains `Closes #460`. Update the parity/app-verification row only after these results are recorded.

## Forbidden actions

- Do not read or derive behavior from EULA binaries or anything in `docs/audit/CLOSED-SET.md`; use open headers, Apache call sites, and public documentation.
- Do not edit `includes/`, `src/libs/surface/nvbufsurface_va.h`, `src/libs/infer/providers/provider.h`, ABI goldens, upstream app source without the formal patch notice, or another packet's tree.
- Do not turn a missing required model/plugin, false caps, or an incorrect output into a permanent optional SKIP. Do not use an implementation-generated golden as its own oracle.

## CPU-only draft record (2026-09-30)

The additive `tests/apps/issue_460/` harness compiles both unchanged custom implementation sources, verifies shipped config/fixture hashes, and tests an independent two-variant box/class agreement oracle. A deterministic eight-frame person/car scene is under `tests/fixtures/issue_460/`. That clip does not itself establish detector output. The acceptance below is object meta attached by `deepstream-app`.

## AMD result (2026-10-05)

`tests/fixtures/issue_460/make_open_model.py` builds `yolov3-10.onnx` with the local `onnx` package. No torch and no download. The graph branches on `image_shape`: `[320, 320]` emits the network boxes the nvinfer parser expects, and any other shape emits the 1920×1080 frame boxes the Triton processor attaches. MIGraphX 2.15 compiles that graph only when the gate stays same-shaped (Unsqueeze and Concat). A rank-0 reduction multibroadcast aborts `fuse_reduce`.

`nvinferserver` runs `yolov3-10_onnx` through the unmodified `nvdsinferserver_custom_impl_yolo` processor. `nvinfer` runs the same ONNX through the unmodified `nvdsinfer_custom_impl_yolo` parser, with `plugin-type=0` only in a generated app config. The shipped app config stays `plugin-type=1`.

Two serial runs, parent environment without `HIP_VISIBLE_DEVICES`, child `HIP_VISIBLE_DEVICES=0`:

```sh
ISSUE460_ENABLE_AMD=1 ctest --test-dir build -V -j1 -R '^issue_460_(nvinferserver|nvinfer|compare)_acceptance$'
```

Both runs: `ISSUE460_SHAPE h=1080 w=1920`, 16 detections per variant (person `480,270,480,360` and car `240,540,360,270` on frames 0–7), `Received EOS`, compare `PASS`, `CTEST_EXIT:0`. Device identity on both variants: `renderD128`, `1002:744c`, gfx1100. CPU contract and fixture checks passed. Without `ISSUE460_ENABLE_AMD=1` the acceptance tests still skip. #656 remains the KITTI follow-up and is not closed by this packet.
