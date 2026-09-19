# Project Status — 2026-09-19

**One-page state of the world.** Read this first if you're landing on the repo cold.
Maintained by A8. Update on every milestone.

## Where we are

**Phase: hardware week v1 on the UM890 Pro is on `integration/v0.1`; A5 parser harness landed; NVIDIA goldens deferred to RTX 3090.**

Dev box: Minisforum UM890 Pro (Ryzen 9 8945HS, Radeon 780M gfx1103) + **XFX RX 7900 XT**
eGPU on OCuLink/GPP (PCIe 4.0 x4 @ 16 GT/s, gfx1100). ROCm 7.2.4, Mesa 26.2.2, libva 1.24,
MIGraphX 7.2.3. Dual render nodes (`renderD128` / `renderD129`).

## What's done

| Layer | State | PRs |
|---|---|---|
| Specification | v0.2 — architecture, phases, hardware matrix, AI-assisted strategy (§1–16) | docs/SPEC.md |
| EULA boundary audit | Executed: fork-and-transplant confirmed, closed set bounded (14 libs + 3 element families) | docs/audit/ |
| Research corpus | ~30 artifacts: interop design, contracts, porting matrix, meta model, ROI design, policies | docs/research/ |
| Task packets | 19 (A0–A11, S, B1–B6) — self-contained, with budget + fleet setup | docs/taskpackets/ |
| Legal workup | Apache-2.0 compliance verified; trademark pre-screen; EULA boundary review; counsel brief | docs/legal/ |
| **`libnvds_meta`** | 63 functions, 57-symbol ABI, 11 test groups green | #20 |
| Seam headers frozen | `nvbufsurface_va.h` + `provider.h` | #22 |
| **`libnvdsgst_meta`** | GstMeta registration/transform/extract | #21 |
| **Goldens harness** | normalizer + tolerant parity diff (core) | #23 |
| **nvinfer config corpus** | 142 fixtures + parser-execution harness (fork INI/YAML, CPU, parsers unmodified) | #24, #54 |
| **NvMOT IOU tracker** | full ABI, 8 test groups | #25 |
| **`pyds_lite` v0** | ctypes bindings over accessor shim | #26 |
| **MIGraphX provider core** | cache/policy/lifecycle, mockable boundary | #27 |
| **`gst_helper`** | bufferpool + hidden symbols + latency family (ported, not clean-room — audit correction) | #28, #31 |
| ABI goldens + linker-oracle | 81 symbols across 5 libs, CI-enforced | #32 |
| cpu-ci green | all four gates pass on GitHub runners | #35 |
| Dev environment | `.editorconfig`, `.clang-format`, `Justfile`, `.gitattributes`, `.env.example` | #37 |
| Format/lint | clang-format + ruff + shellcheck on additive paths (`just fmt` / `just lint`) | |
| Branch protection | `integration/v0.1`: no force-push, PR-required | — |
| **S VA↔HIP spike** | zero-copy 1.497 ms/frame @1080p on 7900 XT; LINEAR policy; PCI guard; import-once cache | #41 |
| **`libnvbufsurface`** | SYSTEM + VA/HIP device path (LINEAR, PCI match, import-once) | #42 |
| **`nvvideoconvert`** | 13 DS 9.1 properties, v1 caps, host convert | #43 |
| **SORT + ByteTrack** | NvMOT ABI, 0.013 ms/frame @64 tracks | #44 |
| **`nvdsosd`** | CPU in-place bbox draw | #45 |
| **A3 HIP `nvll_osd`** | hipify-perl tree; kernels gfx1100/gfx1103 | #51 |
| **`pyds_lite` p2** | NvBufSurface map views + gst plugin `.so` | #50 |
| **local mux+osd+VA encode** | GstVideoMeta SYSTEM frames; gst-launch pass on 7900 XT | #53 |
| **MIGraphX functional** | tiny Add ONNX compile/cache/run on 7900 XT; cpu-ci SKIP if no lib | #46 |
| **`nvstreammux`/`nvstreamdemux`** | property contract + host batch v1 | #47 |
| **`nvv4l2h264/h265/h26xenc`** | property/caps + VA/x264/dummy fallback | #48 |

## What's next (and what blocks it)

| Item | Blocked by | Issue |
|---|---|---|
| Deep reviews (Tier-0 GLM PRs; in flight) | review lane | #33 |
| A6 T4 NVIDIA golden corpus | deferred to RTX 3090 (do not block AMD work) | #7 |
| VA VPP / HIP kernels inside `nvvideoconvert` (host path is ~56 ms @1080p) | rate path, not contract | — |
| 4-model MIGraphX matrix (YOLOv8/ResNet/seg/OMZ) | weights not on box | B4-RESULTS.md |
| Sample-app e2e on AMD (`deepstream-test1` shape) | mux+convert+osd+enc v1 are in; glue + models | — |
| go-public flip | counsel L2-2 + L2-3 (DR-001) | docs/GO-PUBLIC.md |

## Key decisions (full trail in spec + decision records)

| Decision | Where |
|---|---|
| Fork-and-transplant (not clean-room, not translation layers) | SPEC §1 |
| DS 9.1 API baseline | SPEC §2 |
| ROCm-first, Intel-ready (VA-API core + provider interfaces) | SPEC §2 |
| Project name: `mainstream` (pending legal) | SPEC §16 / ecosystem NOTES §3 |
| Private until DR-001 gate | docs/GO-PUBLIC.md |
| BMAD assessed — not adopted (story-template borrowings noted) | conversation (not committed — see note) |
| Herdr + GitHub fleet (§15.3) | SPEC + SETUP.md |
| Cloud thinks, M5 verifies (no local inference) | conversation (not committed — see note) |

**Note:** the last two decisions are in the conversation trail but not in a committed doc.
If they matter for continuity, cut them into decision records (A8's call).

## Repository state

```
main              = NVIDIA v9.1.0 (full history) + our commits (linear, replayable)
integration/v0.1  = Tier-0 + hardware-week + A5 parser harness (#54 @ ea60beb)
abi/              = 5 symbol goldens (CI-enforced; nvbufsurface golden still A8 abi-bump)
docs/             = spec, audit, research, packets, legal, plans, decision records
tools/            = boundary-guard, linker-oracle, goldens, spawn-packet, generators, spike/interop
.github/          = cpu-ci (green), nv-reference (manual until T4), CODEOWNERS, PR template
```

## Scoreboard

- Hardware week v1 elements merged on `integration/v0.1` (S, B1–B6, A11, A3 HIP, A7 p2, local encode pass)
- A5 parser-execution harness merged (#54); issue #6 closed
- NVIDIA T4 goldens deferred to RTX 3090 (#7)
- **81 exported ABI symbols** frozen and CI-gated (pre-B1 goldens)
- Zero-copy VA↔HIP holds on the 7900 XT (1.497 ms/frame @1080p)
- Deep-review debt (#33) in flight — no release branch until cleared
