# Packet #644 — same-frame OpenCV blur pixel probe

**Issue:** #644 · **Parent acceptance:** #455 · **Base:** `integration/v0.1`
**Status:** AMD gate passed on RX 7900 XT (two runs). Decode uses `MAINSTREAM_CPU_NVMM_ALIAS=1` because the #643 NVMM surface bridge is not on this tip. #455 stays open.

## Boundary and ownership

Own a new `tests/apps/issue_644/` probe/launcher tree. Coordinate any hook in portable `src/libs/gstelements/dsexample/` with its CODEOWNER, and build integration with A0. The #455 verifier/fixture tree, unchanged `deepstream-opencv-test` source and config, and upstream `src/gst-plugins/gst-dsexample/` are outside this packet. Do not edit frozen headers, seam headers, or inspect closed-set binaries. A pinned usable MIGraphX detector and hash are an explicit separate prerequisite.

## Evidence contract

Launch the real sample with `dsexample` built with OpenCV enabled and `blur-objects=1`. At its actual sink and source pads collect same-frame RGBA pixels, detector boxes, and metadata before and after processing. Emit JSON accepted by `tests/apps/issue_455/verify.py`, including source/frame/PTS, box coordinates, inside-box RGB statistics and variance, outside-box comparison, EOS, plugin binary/build identity, OpenCV-enabled flag, negotiated caps and memory type, AMD device identity, and model/media hashes. The probe must prove correspondence of both pad captures to the same buffer/frame; separate replay or merely logging detected boxes is insufficient.

The pixel oracle compares the changed inside-box region against the unblurred source, requires an independently justified variance drop and nontrivial changed pixels, and bounds changes outside boxes. Handle box clipping, stride, alpha, color order, and map/sync correctly so padding and format conversion do not create a false pass. A declared `blurred=true` field is not evidence.

## Verification gate, written before implementation

1. CPU contract tests feed the #455 verifier a known textured reference and pre/post samples. Reject identity output, altered outside pixels, mismatched frame/source, empty boxes, wrong caps/memory, OpenCV-disabled plugin, no EOS, and missing hashes.
2. Build/link and boundary checks prove the probe observes the unchanged sample and actual dsexample pads. No synthetic substitute may generate AMD acceptance JSON.
3. With pinned model/media and AMD runtime available, run the real app to EOS and require boxes plus the same-frame pixel oracle. An explicitly selected AMD gate fails on missing model/OpenCV/plugin/device; ordinary CPU checks report deferred evidence.

Use local CMake/CTest and boundary gates, then the relevant AMD CTest when the GPU lane is available. Do not use GitHub Actions as the referee.

## Done

The CPU negative oracle and real AMD pixel evidence pass and #455 accepts the JSON. The implementation PR uses `Closes #644` and `Refs #55`; keep #455 open until its own end-to-end gate passes.
