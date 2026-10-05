# Packet #656 — Two-variant YOLO runtime box capture

Issue: https://github.com/grimen/mainstream/issues/656
Parent acceptance: #460; nvinferserver prerequisite: #329.

## Ownership and inputs

Own tests/apps/issue_656/**: a real-run launcher, KITTI collector, evidence schema, and tests. Coordinate any shared test registration with its owner. The shipped TritonOnnxYolo sample source and configuration, deepstream-app, nvinfer custom parser, and nvinferserver custom processor are read-only inputs. Use the same pinned clip and usable yolov3-10.onnx artifact (paths and SHA-256) in both runs.

`tests/apps/issue_460/verify.py` and the pinned `yolov3-10.onnx` landed with #460 (#736). #656 does not copy that verifier.

## AMD result (2026-10-05)

`deepstream-app` now writes `gie-kitti-output-dir` in the sample KITTI layout. Two serial runs on the 7900 XT (`renderD128`, `0000:03:00.0`, `1002:744c`, gfx1100), parent environment without `HIP_VISIBLE_DEVICES`, child `HIP_VISIBLE_DEVICES=0`:

```sh
ISSUE656_ENABLE_AMD=1 ctest --test-dir build -V -j1 -R '^issue_656_kitti_acceptance$'
```

Both runs: nvinferserver and nvinfer `exit=0 eos=True frames=8 detections=16`, KITTI labels `person`/`car` and `0`/`2` for the same boxes (person `480,270,480,360`, car `240,540,360,270`), `verify.py` accepted the evidence, `CTEST_EXIT:0`. The shipped sample config is unchanged. #55 and #460 stay as they were after #736.

The shipped deepstream-app config already sets gie-kitti-output-dir. It does not itself prove that both backends emitted fresh comparable detections.

## Contract

Run the two unchanged configurations in separate clean output directories: nvinferserver/custom-processor and nvinfer/custom-parser. Capture the exact command, process exit, direct EOS/error, backend and component identity, clip/model/config/binary paths and hashes, device/caps/memory identity, and the newly created KITTI files. Parse per-frame class and xywh boxes from the runtime output into machine-readable evidence with the fields below; after #658 lands, adapt it to #460's verifier under #656 ownership. Reject stale files, cross-run mixing, non-finite or non-positive boxes, invalid classes, missing frames, absent EOS, and an unproven backend identity.

Pair detections by source and frame, then class, with one-to-one matching at IoU >= 0.5. A detection cannot satisfy more than one partner. Record unmatched detections and parser errors. Both variants must pass on the same clip/model; one good variant cannot close #460. If KITTI output lacks a required identity field, request the separately owned metadata probe instead of inventing it from the launcher.

## Tests first and local gate

Derive CPU tests from the KITTI format and this packet before code: accepted pair, shifted box below IoU threshold, class mismatch, duplicate match, bad xywh, missing frame, mixed backend, stale output, missing EOS, and wrong model hash. Exercise the launcher/collector boundary, not copies of implementation decisions. After #658 lands, add a compatibility run against its verifier; until then, report that check as a pending dependency rather than passed. Run local CPU tests and relevant lint, formatting, and boundary guard; document exact commands/results in the implementation PR.

After #658 lands, the opt-in AMD gate launches both actual backends with pinned artifacts and compares their fresh outputs through #460's verifier. A missing usable ONNX model or #329 runtime is an explicit failed/blocked prerequisite, not an accepted skip. Defer GPU execution while #448 owns the device.

## Done and forbidden actions

Done when #658 has landed, both real variants produce hash-bound, EOS-backed evidence and one-to-one class/box parity at IoU >= 0.5, and #460's verifier accepts the fresh evidence. Open a draft implementation PR with Closes #656 and Refs #55, and leave #460 open until its own complete gate passes.

Do not edit sample source/config, frozen headers, or #460's verifier without its owner. Do not substitute direct ORT, a mock backend, a hand-authored KITTI trace, or output from different clips/models. Do not infer AMD acceptance from CPU parser tests.
