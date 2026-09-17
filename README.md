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

**Start reading:** [Specification](docs/SPEC.md) → [Boundary audit](docs/audit/BOUNDARY.md) → [Research index](docs/research/README.md)

**Dev loop:** `just gates` (build + tests + ABI oracle + boundary-guard + bindings). Style: `just fmt` / `just lint` (additive paths only). See [Justfile](Justfile).

---

Apache-2.0 (see [NOTICE](NOTICE)). Contains NVIDIA DeepStream sources
(Apache-2.0, © NVIDIA). **Not affiliated with or endorsed by NVIDIA** —
"DeepStream" and "NVIDIA" are trademarks of NVIDIA Corporation; API
compatibility is an engineering goal, not a relationship.
