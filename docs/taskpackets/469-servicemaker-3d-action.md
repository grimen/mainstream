# Packet 469 — unmodified Service Maker temporal action apps

**Issue:** https://github.com/grimen/mainstream/issues/469
**Base/branch:** `integration/v0.1` → `packet/469` in its own worktree.
**Status:** two serial 7900 XT passes of the unmodified C++, Flow, and Pipeline apps agreed on per-ROI `walk` labels and one EOS each. The open ONNX forces class 2; it is not a real HMDB classifier.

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

## CPU-only draft evidence (2026-09-30)

- The unchanged x86 sample configs specify `4;3;32;224;224` NCDHW input, four
  source ROIs, `input-tensor-from-meta=1`, and classes
  `push;fall_floor;walk;run;ride_bike`. The contract oracle requires per-ROI
  tensor shape and `walk` classifier labels at frame 31 or later from each of
  C++, Python Flow, and Python Pipeline, plus one sink EOS per variant and
  matching maps across all three. Mutations for shape, label, window timing,
  EOS, and a missing variant fail. An empty-run log failed as expected before
  harness implementation.
- A CPU-generated 40-frame, 320×180, 8 fps walking silhouette is pinned in
  `tests/fixtures/issue_469/manifest.json` with SHA-256
  `8e09286530a038464e713d6258c8cb8cdc6e90754127898fb43f328dacd3bf9a`.
  The source/config hashes and exact oracle dimensions/classes are pinned in
  the same manifest. The silhouette depicts walking; its actual prediction by
  the unavailable action model has not been validated. If the pinned model
  does not classify it as `walk`, update the fixture provenance through review
  using an independently verified known-action clip before acceptance.
- The external `LD_PRELOAD` probe observes the GStreamer preprocess and PGIE
  output metadata using open headers and substitutes only the display sink
  with `fakesink` for headless EOS capture. It leaves all three app sources
  and the preprocess/infer graph unchanged. The opt-in runner requires exact
  SHA-256 pins for the real C++ executable, ONNX model, sequence-preprocess
  library and labels before launching any variant. The library must have
  separately reviewed open source under `src/libs/gstelements/nvdspreprocess/`,
  a pinned source SHA-256, and a review PR URL. The runner rejects every
  `/opt/nvidia/deepstream/` library input before filesystem access. It creates
  config copies from pinned open source, remaps the unchanged Flow app's two
  literal config arguments to those copies, and puts the open library path
  in the generated preprocess config. At the time of this CPU draft the
  artifact pins were still null. The reviewed sequence bridge is PR #723;
  the AMD section below records the pinned library and the two counted runs.
- Standalone Ninja/CMake build and focused serial CTest passed: three CPU
  tests passed and four AMD acceptance/agreement cases named their explicit
  opt-in skip. The unchanged C++ app passed syntax compile with public
  headers; both unchanged Python variants passed syntax compile. No device
  access or workload was performed. Existing Service Maker binding/sample
  tests do not cover the three action app variants, tensor shape, labels, or
  end-to-end EOS.
- A0/build-owner handoff: add `tests/apps/issue_469/CMakeLists.txt` to the
  shared `tests/CMakeLists.txt`. This packet does not edit that shared file.
  Full-tree CTest registration, runtime-dependent linker oracle, and AMD
  acceptance remain pending; #448 owns the active GPU lane.

## Exact deferred AMD acceptance commands

Build an independently reviewed open temporal sequence-preprocess library
from an owner change under `src/libs/gstelements/nvdspreprocess/`. Place that
library outside `/opt/nvidia/deepstream/`, and place the pinned ONNX model and
labels in the model working directory. Update the null artifact and open-source
provenance pins only after independent verification. The packet runner remaps
the unchanged apps' literal config paths to generated open config copies; no
closed NVIDIA config or library path is read or staged.
With A0 registration completed and #448 GPU lane clear, use an approved AMD
execution environment:

```bash
export ISSUE469_AMD_ACCEPTANCE=1
export ISSUE469_CPP_APP=/absolute/path/to/real/deepstream-3d-action-recognition-app
export ISSUE469_MODEL_DIR=/absolute/path/to/pinned/action-model-dir
export ISSUE469_PLUGIN_DIR=/absolute/path/to/real/gst-plugins
export ISSUE469_PYTHONPATH=/absolute/path/to/real/pyservicemaker-python-package
export ISSUE469_OPEN_SEQUENCE_LIB=/absolute/path/outside/opt/nvidia/to/reviewed/open/libsequence_preprocess.so
cmake -S tests/apps/issue_469 -B build/issue_469 -G Ninja
cmake --build build/issue_469
ctest --test-dir build/issue_469 -R '^issue_469_(cpp|flow|pipeline|agreement)$' --output-on-failure -j1
cmake -S src -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure -j1
sh tools/linker-oracle.sh build
just boundary
nix develop --command just lint
```

The runner prints exact input hashes, each unmodified command, metadata and
EOS evidence. The generated fixture's model label is unverified against a
real HMDB network (`model_prediction_unverified` stays true). The open graph
emits constant scores whose argmax is class 2, `walk`.

## AMD acceptance (2026-10-05)

PR #723 reviewed `src/libs/gstelements/nvdspreprocess/preprocess_sequence.cpp`
(`source_sha256` `b16ad997d811babf6edecdeb844c0d3bb82665b0a7549c16c6464f492719f65b`).
That bridge is the sequence-preprocess provenance. Issue #330 does not block
this packet. The custom sequence library exercised here is the sample
`custom_sequence_preprocess` sources built with hipcc for gfx1100; its bytes
are pinned at `tests/fixtures/issue_469/libnvds_custom_sequence_preprocess.so`
(`3600d6eaf36b950111716d6ea56e7131e9ef35af5bcfc0d7c01968a53a1f434c`). The open
ONNX is `resnet18_3d_rgb_hmdb5_32.onnx`
(`cd6e002f9f47831646e835724f64e38a06eb3c6f24f39f66c71d6ee6500be709`).

Two serial counting passes on the 7900 XT (renderD128, vendor 0x1002, device
0x744c, gfx1100, Chip ID 0x744c) ran `issue_469_cpp`, `issue_469_flow`,
`issue_469_pipeline`, and `issue_469_agreement` with `HIP_VISIBLE_DEVICES=0`
only on the app child. Each variant printed NCDHW `4,3,32,224,224` and
`label=walk` for ROI 0–3 at frame 31 and later, then one EOS. The three label
maps agreed. A flow run that exited before the probe could see batch metadata
was not counted. No hash or expected label was retuned after those GPU runs.
