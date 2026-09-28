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
