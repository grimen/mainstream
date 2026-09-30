# Task Packets — Complete Set

**Spec:** `~/Downloads/deepstream-rocm-runtime-spec.md` §11.1 · **Created:** 2026-09-17 (full ladder complete)
**Usage:** paste one packet into one agent session (`tools/fleet/spawn-packet <id>` once the repo exists; manual paste before that). Each is self-contained: inputs, ownership, contract, verification gate, done-criteria, forbidden actions. Do **not** give an agent more than its packet.

**Before any packet runs:** A0 imports the project artifacts into the repo:
`deliverables/{BOUNDARY,CLOSED-SET,CLEANROOM}.md`, `research/**` → `docs/` in the fork.

| Packet | Work | Model | Blocked by |
|---|---|---|---|
| [A0](A0-repo-ci-bootstrap.md) | Repo + CI + boundary guard + build ownership | GLM | — |
| [A1](A1-libnvds-meta.md) | `libnvds_meta` clean-room | GLM | — |
| [A2](A2-nvmot-iou.md) | NvMOT IOU tracker | Kimi | — |
| [A3](A3-cuosd-hip.md) | cuosd/nvll_osd CUDA→HIP | Codex | — |
| [A4](A4-migraphx-provider.md) | MIGraphX provider skeleton | GLM/Codex | A8 header freeze |
| [A5](A5-config-fixtures.md) | nvinfer config corpus (114 keys) | Kimi | A0 |
| [A6](A6-goldens-harness.md) | Goldens capture/diff harness | GLM | A0 |
| [A7](A7-pyds-lite.md) | pyds-lite bindings skeleton | Claude/GLM | — |
| [A8](A8-architect.md) | Architect/reviewer (continuous) | Claude | — |
| [A9](A9-libnvdsgst-meta.md) | `libnvdsgst_meta` clean-room | Kimi | A1 |
| [A10](A10-bufferpool-helper.md) | bufferpool + gst-helper clean-room | GLM | A1 |

**Budgets:** per-packet cost ranges, plan-share allocations, and enforcement rules in [BUDGET.md](BUDGET.md) (max-plan stack ≈ $475–555/mo; all-in model spend to PoC ≈ **$1.1–1.4 k**).
**Fleet runtime:** Herdr + GitHub coordination per [SETUP.md](SETUP.md) (spec §15.3): `spawn-packet <id>` = worktree + lane agent + packet-as-prompt.

Wave 2 (hardware week — packets cut 2026-09-17): [S spike](S-interop-spike.md) · [B1 NvBufSurface-over-VA](B1-nvbufsurface-va.md) · [B2 nvvideoconvert element](B2-nvvideoconvert.md) · [B3 muxer bring-up](B3-muxer-parity.md) · [B4 MIGraphX functional](B4-migraphx-functional.md) · [B5 encode elements + SW fallback](B5-encode-elements.md) · [B6 OSD bring-up](B6-osd-bringup.md). Phase-3 additions: [A11 SORT/ByteTrack trackers](A11-trackers-sort-bytetrack.md).

Current hardware acceptance packet: [#545 renderD128 VA decode plus HIP app stability](545-renderd128-va-hip-reset.md) (architect request #564; starts after this packet merges).

## Backlog app-verification packets (2026-09-30)

These packets turn the issue-specific contracts from [app verification epic #427](https://github.com/grimen/mainstream/issues/427) and the separate [test3 caps story #534](https://github.com/grimen/mainstream/issues/534) into one-agent briefs. CPU-side tests can be authored now; GPU acceptance is recorded when hardware is usable. Every implementation uses its own `packet/<id>` worktree and issue.

| Issue | Packet |
|---|---|
| [#448](https://github.com/grimen/mainstream/issues/448) | [448-appsrc-cuda-test.md](448-appsrc-cuda-test.md) |
| [#449](https://github.com/grimen/mainstream/issues/449) | [449-ipc-test.md](449-ipc-test.md) |
| [#450](https://github.com/grimen/mainstream/issues/450) | [450-dewarper-test.md](450-dewarper-test.md) |
| [#451](https://github.com/grimen/mainstream/issues/451) | [451-image-decode-test.md](451-image-decode-test.md) |
| [#452](https://github.com/grimen/mainstream/issues/452) | [452-infer-tensor-meta-test.md](452-infer-tensor-meta-test.md) |
| [#453](https://github.com/grimen/mainstream/issues/453) | [453-preprocess-test.md](453-preprocess-test.md) |
| [#454](https://github.com/grimen/mainstream/issues/454) | [454-nvof-test.md](454-nvof-test.md) |
| [#455](https://github.com/grimen/mainstream/issues/455) | [455-opencv-test.md](455-opencv-test.md) |
| [#456](https://github.com/grimen/mainstream/issues/456) | [456-can-orientation-app.md](456-can-orientation-app.md) |
| [#457](https://github.com/grimen/mainstream/issues/457) | [457-3d-action-recognition.md](457-3d-action-recognition.md) |
| [#458](https://github.com/grimen/mainstream/issues/458) | [458-lidar-inference-app.md](458-lidar-inference-app.md) |
| [#459](https://github.com/grimen/mainstream/issues/459) | [459-triton-backend-ensemble.md](459-triton-backend-ensemble.md) |
| [#460](https://github.com/grimen/mainstream/issues/460) | [460-triton-onnx-yolo.md](460-triton-onnx-yolo.md) |
| [#461](https://github.com/grimen/mainstream/issues/461) | [461-custom-tile-config.md](461-custom-tile-config.md) |
| [#462](https://github.com/grimen/mainstream/issues/462) | [462-parallel-inference-app.md](462-parallel-inference-app.md) |
| [#463](https://github.com/grimen/mainstream/issues/463) | [463-anomaly.md](463-anomaly.md) |
| [#464](https://github.com/grimen/mainstream/issues/464) | [464-bodypose-3d.md](464-bodypose-3d.md) |
| [#465](https://github.com/grimen/mainstream/issues/465) | [465-ipc-test-sr.md](465-ipc-test-sr.md) |
| [#466](https://github.com/grimen/mainstream/issues/466) | [466-masktracker.md](466-masktracker.md) |
| [#467](https://github.com/grimen/mainstream/issues/467) | [467-tracker-3d.md](467-tracker-3d.md) |
| [#468](https://github.com/grimen/mainstream/issues/468) | [468-tracker-3d-multi-view.md](468-tracker-3d-multi-view.md) |
| [#469](https://github.com/grimen/mainstream/issues/469) | [469-servicemaker-3d-action.md](469-servicemaker-3d-action.md) |
| [#474](https://github.com/grimen/mainstream/issues/474) | [474-tao-apps.md](474-tao-apps.md) |
| [#534](https://github.com/grimen/mainstream/issues/534) | [534-test3-nvmm-caps.md](534-test3-nvmm-caps.md) |

[#625 linker-oracle ABI packet](625-provider-migraphx-abi-bump.md) is a separate CPU-only blocker packet for #309/#626 and #355/#627.

App issues #470–#472 still require clean-room replacements for the closed-set object encoder/audio inference boundaries. #475 is tracking-only/out-v1. They are deliberately not implementation packets in this batch.
