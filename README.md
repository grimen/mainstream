# mainstream

**DeepStream for mainstream hardware.**

An experimental, hardware-neutral runtime implementing the NVIDIA DeepStream
9.1 API surface — nv\* elements, NvDs metadata, NvBufSurface, nvinfer configs,
NvMOT, pyds — on AMD ROCm first, Intel next.

> ⚠️ **This is an experiment.** Tier-0 (CPU) and hardware-week v1 (VA/HIP surfaces,
> convert, mux, encode, OSD, MIGraphX smoke, SORT/ByteTrack) are on
> `integration/v0.1`. Full DeepStream sample apps are not drop-in yet.
> Expect churn, breaking changes, and course corrections.

| | |
|---|---|
| **Status** | Hardware week v1 on `integration/v0.1` → [STATUS.md](docs/STATUS.md) |
| **Approach** | fork-and-transplant: NVIDIA's Apache-2.0 sources (upstream history preserved, `v9.1.0`) + portable backends — VA-API/DMABUF memory, HIP compute, MIGraphX/ORT inference |
| **Queue** | [task packets](docs/taskpackets/README.md) · [issues](../../issues) |

**Dev loop:** `sh scripts/bootstrap-dev.sh`, then `sudo sh scripts/install-cpu-deps.sh` on a host that is missing GStreamer or Python packages (`gst-libav` / `avdec_h264`, `python-numpy`). Then `just test`. `just test` is serial when `/dev/kfd` exists. Style: `just fmt` / `just lint`. See [Justfile](Justfile). Roadbumps from the AMD bring-up, including the loader mistakes: [docs/devshell-rocm.md](docs/devshell-rocm.md).

## Roadmap

You are here: **Phase 0 done · hardware-week v1 on the UM890 Pro + 7900 XT eGPU.**
Wall-clock target: Phase-2 PoC in ~6–8 weeks once the box exists. Full plan: [SPEC §11](docs/SPEC.md#11-implementation-phases).

| Phase | Status | Goal / exit |
|---|---|---|
| **0 — De-risk & audit** | **done** | EULA boundary, spec, packets, CI skeleton |
| **1 — Portable core** | **CPU done** · GPU half next | `libnvds_meta`, tracker, provider core, goldens, pyds-lite. Remaining: `NvBufSurface` over VA ([#34](https://github.com/grimen/mainstream/issues/34)) |
| **2 — First end-to-end** | next (hardware-gated) | Decode → mux → nvinfer (MIGraphX) on AMD; metadata golden-diff vs NVIDIA T4 |
| **3 — Parity** | later | Muxer parity, SORT/ByteTrack, ROI/secondary infer, OSD, broader pyds |
| **4 — I/O, Intel, Savant** | later | Encode, msgbroker, OpenVINO, `deepstream-app`, Savant pipelines |
| **5 — Hardening** | later | Stress, leaks, ROCm matrix, docs, production-ready |

**Critical path from here:** AMD box → [S: VA↔HIP spike](docs/taskpackets/S-interop-spike.md) → [B1 NvBufSurface](docs/taskpackets/B1-nvbufsurface-va.md) → B2–B6. Parked: Claude reviews ([#33](https://github.com/grimen/mainstream/issues/33)). Go-public: counsel L2-2/L2-3 ([DR-001](docs/GO-PUBLIC.md)).

## Links

| | |
|---|---|
| **Start** | [Specification](docs/SPEC.md) · [Status](docs/STATUS.md) · [Task packets](docs/taskpackets/README.md) · [Issues](https://github.com/grimen/mainstream/issues) |
| **Audit / legal** | [Boundary](docs/audit/BOUNDARY.md) · [Closed set](docs/audit/CLOSED-SET.md) · [Counsel brief](docs/legal/COUNSEL-BRIEF.md) · [Go-public gate](docs/GO-PUBLIC.md) |
| **Design** | [Research index](docs/research/README.md) · [VA↔HIP interop](docs/research/interop/DESIGN.md) · [ABI rules](docs/research/TEST-ABI-SPEC.md) · [Review ledger](docs/REVIEWS.md) |
| **Ops** | [Agent guide](AGENTS.md) · [Justfile](Justfile) · [Fleet setup](docs/taskpackets/SETUP.md) · [AMD box](docs/research/AMD-BOX-SETUP.md) |
| **Upstream** | [NVIDIA/DeepStream `v9.1.0`](https://github.com/NVIDIA/DeepStream/tree/v9.1.0) (Apache-2.0 fork base) · [ROCm](https://rocm.docs.amd.com/) · [libva](https://github.com/intel/libva) · [MIGraphX](https://rocm.docs.amd.com/projects/AMDMIGraphX/en/latest/) |

---

Apache-2.0 (see [NOTICE](NOTICE)). Contains NVIDIA DeepStream sources
(Apache-2.0, © NVIDIA). **Not affiliated with or endorsed by NVIDIA** —
"DeepStream" and "NVIDIA" are trademarks of NVIDIA Corporation; API
compatibility is an engineering goal, not a relationship.
