# Packet #661 — Configurable real background gap for custom tile

Issue: https://github.com/grimen/mainstream/issues/661
Parent acceptance: #461; CPU draft PR: #660.
**Status:** Opt-in `--tiles id:x:y:w:h,...` leaves a nonempty complement on the 1280×720 canvas. The no-option rectangles are unchanged. `nvmultistreamtiler` honors `custom-tile-config` (transfer-none); pixels outside those rectangles stay the cleared background. AMD gate passed on RX 7900 XT (two CUDA_DEVICE runs, Y=200 inside the tile, Y=0 outside). #461 stays open.

## Ownership and decision

This is an owner decision packet. A8 must choose and record one public contract before implementation: either expose an opt-in layout/configuration input on the sample that leaves a genuine canvas gap while preserving its default behavior, or explicitly revise #461's background-pixel requirement. The former is the implementation route described below. If the decision is to revise #461 instead, A8 owns that contract change; do not silently weaken the verifier in this packet.

For the opt-in route, own only src/apps/reference_apps/deepstream-custom-tile-config/custom_tiler_cfg.c and its local configuration declaration if needed, tests/apps/issue_661/**, and the corresponding patches/ entry. Coordinate #461 harness changes with its owner. The shipped sample/config and public tiler API are inputs, not a license to change the frozen API.

## Contract

The current sample's N=1 rectangle covers the canvas, N=2 rectangles overlap at full size, and the first three rectangles for N>=3 partition the canvas. Therefore, the current layout has no pixel outside configured rectangles. Add a documented public opt-in input that selects explicit source rectangles within the 1280×720 canvas and leaves a nonempty complement. Validate rectangle count, source IDs, bounds, positive dimensions, overlap policy, and integer overflow before installing the layout. Keep the existing no-option layout byte-for-byte equivalent in behavior. The #461 harness must derive the complement from the actual configured rectangles and compare real output pixels there with the configured background, not sample a guessed margin.

The surface must be invocable by the real unchanged-at-runtime app binary; do not patch the source/config at test time. Capture the selected input, app binary/config hashes, rectangles, background color, source IDs, caps/memory identity, command, and direct EOS in evidence. A gap visible only in a synthetic image is insufficient.

## Tests first and local gate

First codify the current zero-complement failure and a valid opt-in gap from rectangle geometry. Add negative CPU cases for out-of-bounds, zero-area, duplicate/missing sources, overlap if forbidden by the chosen public contract, and geometry that covers the full canvas. Test default layout compatibility. Run local CPU tests, relevant sample build, formatting/lint, and boundary guard; record exact commands/results in the implementation PR.

The opt-in AMD gate runs the actual tiler with real source frames, verifies EOS and output provenance, then lets #461 sample every pixel outside the configured rectangles against the background. Missing runtime prerequisites fail explicitly. Defer GPU execution while #448 owns the device.

## Done and forbidden actions

Done when A8's decision is recorded, the chosen contract is implemented, and #461's AMD acceptance proves real background pixels (or A8 has explicitly revised that requirement). Open a draft implementation PR with Closes #661 and Refs #55. Keep #461 and draft #660 open until their separate complete gates pass.

Do not hand-edit rendered output, invent a gap in CPU evidence, change #461's packet/verifier without its owner, or modify frozen headers or closed-set code. Upstream sample changes require an in-file change notice and a patches/ entry. Do not claim that a full-canvas layout has background pixels.
