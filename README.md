# mainstream

**DeepStream for mainstream hardware.**

An experimental, hardware-neutral runtime implementing the NVIDIA DeepStream
9.1 API surface — nv\* elements, NvDs metadata, NvBufSurface, nvinfer configs,
NvMOT, pyds — on AMD ROCm first, Intel next.

> ⚠️ **This is an experiment — nothing runs on GPU yet.**
> Tier-0 is complete: all no-GPU work (metadata engine, tracker, provider core,
> bindings, CI gates) is implemented, tested, and merged. The B-wave (surfaces,
> inference, muxer, encode, OSD) requires AMD hardware and has not started.
> Expect churn, breaking changes, and course corrections.

| | |
|---|---|
| **Status** | Tier-0 complete (13 merged code PRs, CI green) → [STATUS.md](docs/STATUS.md) |
| **Approach** | fork-and-transplant: NVIDIA's Apache-2.0 sources (upstream history preserved, `v9.1.0`) + portable backends — VA-API/DMABUF memory, HIP compute, MIGraphX/ORT inference |
| **Queue** | [task packets](docs/taskpackets/README.md) · [issues](../../issues) |

**Dev loop:** `just gates` (build + tests + ABI oracle + boundary-guard + bindings). Style: `just fmt` / `just lint` (additive paths only). See [Justfile](Justfile).

## Roadmap

You are here: **Phase 0 done · Phase 1 CPU half done · GPU work blocked on AMD hardware.**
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
