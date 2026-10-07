# Project Status — 2026-10-07

**One-page state of the world.** Read this first if you're landing on the repo cold.
Maintained by A8. Update on every milestone.

**Living DeepStream feature-parity checklist:** [`docs/PARITY.md`](PARITY.md) (dump/update via `/deepstream-parity`).

## Where we are

**Phase: hardware week on this RX 7900 XT.** `main` is the merge bar.
On 2026-10-07 `integration/v0.1` was fast-forwarded onto `main` at `5c90e346`.
New packet branches and pull requests target `main`. `integration/v0.1` stays
at that commit and is not the pull-request base. Local `cmake` / `ctest` on
this AMD box is the pre-1.0 referee — GitHub `cpu-ci` is not.

Dev box: Minisforum UM890 Pro (Ryzen 9 8945HS, Radeon 780M gfx1103) + **XFX RX 7900 XT**
eGPU on OCuLink/GPP (gfx1100). ROCm 7.2.4, HIP 7.2, Mesa 26.2.2, libva 1.24,
MIGraphX 7.2.3. Dual render nodes (`renderD128` / `renderD129`).

## What's done

| Layer | State | PRs (SHA) |
|---|---|---|
| Specification | v0.2 — architecture, phases, hardware matrix, AI-assisted strategy (§1–16) | docs/SPEC.md |
| EULA boundary audit | Executed: fork-and-transplant confirmed, closed set bounded | docs/audit/ |
| Research / packets / legal | contracts, porting matrix, 19 packets (A0–A11, S, B1–B6), Apache-2.0 workup | docs/ |
| Seam headers frozen | `nvbufsurface_va.h` + `provider.h` (do not edit; `includes/` frozen) | #22 |
| **Tier-0 CPU core** | `libnvds_meta`, `libnvdsgst_meta`, goldens core, NvMOT IOU, `pyds_lite`, MIGraphX provider, `gst_helper`, ABI oracle, cpu-ci, dotfiles | #20–#32, #35–#40 |
| **nvinfer config corpus** | 142 fixtures + parser-execution harness (fork parsers unmodified) | #24, #54 |
| Tier-0 follow-ups | A1/A9/A2/A4/A6/A7/A10 contract fixes | #57–#63 |
| **S VA↔HIP spike** | zero-copy 1.497 ms/frame @1080p on 7900 XT; LINEAR; PCI guard; import-once | #41 |
| **`libnvbufsurface`** | SYSTEM + VA/HIP device path | #42 |
| **`nvvideoconvert`** | DS 9.1 properties + host convert + VA VPP + **HIP RGBA↔NV12/scale** (NV12→RGBA ≈5 ms, RGBA→NV12 ≈6 ms @1080p→720p on this 7900 XT) | #43, #64, **#108 `73841fd`** |
| **SORT + ByteTrack** | NvMOT ABI | #44 |
| **`nvdsosd`** | CPU in-place + **HIP bbox draw** `process-mode=1` + `HIP_ARCHITECTURES` hotfix | #45, #51, **#90 `f858504`**, **#120 `25d1685`** |
| **`pyds_lite` p2** | NvBufSurface map views + gst plugin `.so` | #50 |
| **mux + VA encode** | GstVideoMeta SYSTEM frames; `nvstreammux`/`demux`; `nvv4l2h264/h265enc` | #47, #48, #53 |
| **MIGraphX functional** | tiny Add ONNX compile/cache/run on 7900 XT | #46 |
| **`nvv4l2decoder`** | VA / avdec / dummy fallback | #70 |
| **nvinfer** | MIGraphX dummy fallback; e2e mux/nvinfer/osd/enc; **secondary ROI**; **HIP `nvds_roi_gather` RGBA**; **DBScan cluster-mode 1/3** (mode 0/2 = NMS) | #72, #82, **#87 `34247b1`**, **#112 `26f3459`**, **#124 `7a3f285`** |
| **inferutils** | `NvDsInfer` DBScan clustering | #77 |
| **nvtracker element** | NvMOT IOU/SORT/ByteTrack + NvDCF + MaskTracker (`libnvds_masktracker.so`) | #78 #195 #197 |
| **models fetch** | script + hashes for the 4-model matrix | #80 |
| **roi-gather** | fused HIP crop/resize for secondary ROI | **#100 `67a2046`** |
| **yml-parser** | `NvDsYamlParser` from frozen header | **#92 `ff73335`** |
| **test1-yml** | deepstream-test1 shape via yaml parser (dummy EOS; YOLO SKIP without onnx/MGX) | **#122 `5031433`** |
| **surftransform** | HIP/host `NvBufSurfTransform` (VIC/blend/normalize Unsupported) | **#94 `6aa6b9a`** |
| **mem-allocator** | `NvDsMemoryAllocator` HIP/host | **#96 `5e4aba0`** |
| **logger** | `nvds_log` syslog API | **#98 `2789587`** |
| **fdmap** | DMABUF fd → `NvBufSurface` (VA/HIP) | **#110 `b36a393`** |
| **nvdsanalytics** | GREEN CPU ROI/overcrowd + gst element | **#104 `066ed1b`** |
| **nvmsgconv / broker** | minimal JSON + mem/file (optional kafka/redis); dummy-payload live EOS | **#114 `ce6576b`**, **#116 `e2edd56`**, #118 |
| **nvmsg payload meta** | nvmsgconv attaches `NvDsPayload` as `NVDS_PAYLOAD_META`; broker `dummy=false` publishes those bytes; `dummy=true` still sends the stub `"dummy"` token | **#128 `a6d4222`** |
| **pyds-lite live** | mux → nvinfer → osd probe on this 7900 XT | **#106 `d360946`** |
| **test2-e2e** | nvinfer + nvtracker + osd | **#86 `e15a98d`** |
| **pipeline-live** | HIP convert + secondary ROI + msgconv/broker (test-only dir) | **#126 `44cfd5e`** |
| **Nix / direnv** | CPU flake + `install-cpu-deps`; HIP/ROCm stay on host `/opt/rocm` | **#102 `eb40360`** |
| sample-app host compile | test1-shape e2e through mux/convert/osd/enc; CUDA stub + nveglglessink host fallback | #66, #79 |
| ABI goldens + linker-oracle | 9 `abi/*.sym` goldens, 128 symbols | #32 + later packets |

## What's next (and what blocks it)

| Item | Blocked by | Issue |
|---|---|---|
| Unmodified `deepstream-test1` host EOS | skip until dummy EOS actually holds locally | PR **#88** / **#85** |
| Claude-lane deep reviews (Tier-0 GLM PRs) | review lane; follow-ups tracked separately | **#33**, **#55** |
| A6 T4 NVIDIA golden corpus | not this GPU; do not block AMD work | **#7** |
| A8 architect / reviewer | continuous role | **#9** |
| go-public flip | counsel L2-2 + L2-3 (DR-001) — **not claimed** | docs/GO-PUBLIC.md |

Do not edit `includes/`, `nvbufsurface_va.h`, or `provider.h`. Do not close #9 or #55.

## Key decisions (full trail in spec + decision records)

| Decision | Where |
|---|---|
| Fork-and-transplant (not clean-room, not translation layers) | SPEC §1 |
| DS 9.1 API baseline | SPEC §2 |
| ROCm-first, Intel-ready (VA-API core + provider interfaces) | SPEC §2 |
| `main` is the merge bar on this 7900 XT (was `integration/v0.1` through 2026-10-07) | AGENTS.md |
| Local cmake/ctest is the pre-1.0 referee (not GitHub cpu-ci) | AGENTS.md session rules 5, 7 |
| Frozen: `includes/`, `nvbufsurface_va.h`, `provider.h` | CODEOWNERS + #22 |
| Project name: `mainstream` (pending legal) | SPEC §16 / ecosystem NOTES §3 |
| Private until DR-001 gate | docs/GO-PUBLIC.md |
| BMAD assessed — not adopted (story-template borrowings noted) | conversation (not committed — see note) |
| Herdr + GitHub fleet (§15.3) | SPEC + SETUP.md |
| Cloud thinks, M5 verifies (no local inference) | conversation (not committed — see note) |

**Note:** the last conversation-trail decisions are not in a committed doc.
If they matter for continuity, cut them into decision records (A8's call).

## Repository state

```
main              = merge bar; former integration/v0.1 history through 5c90e346 (#785)
integration/v0.1  = previous merge bar, same history through 5c90e346; do not open new PRs against it
abi/              = 9 symbol goldens (128 symbols; linker-oracle). No nvbufsurface.sym yet.
docs/             = spec, audit, research, packets, legal, plans, decision records
tools/            = boundary-guard, linker-oracle, goldens, spawn-packet, generators, spike/interop
.github/          = cpu-ci (not the pre-1.0 merge bar), nv-reference (manual until T4), CODEOWNERS
```

## Scoreboard

- **2026-09-20 snapshot:** 72 PRs had been squash-merged onto `integration/v0.1` (hardware week on this **RX 7900 XT**)
- **1 open PR:** #88 test1-run (unmodified deepstream-test1 EOS) — parked until dummy EOS holds
- Open tracking: #85 (test1-run), #33 + #55 (Claude-lane reviews), #7 (T4 goldens), #9 (A8 continuous)
- Local cmake/ctest on this box is the pre-1.0 referee; do not wait on GitHub `cpu-ci`
- HIP convert (RGBA+NV12), HIP OSD, roi-gather, nvinfer ROI+HIP gather+DBScan, yaml parser, nvmsgconv/broker/payload, pipeline-live, fdmap, logger, mem-allocator, surftransform, nvdsanalytics, pyds-lite live, test2-e2e, Nix/direnv — **landed**
- Frozen: `includes/`, `nvbufsurface_va.h`, `provider.h`
- **T4 goldens not captured. Go-public not flipped.**
