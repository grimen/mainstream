# mainstream

**DeepStream for mainstream hardware.**

An experimental, hardware-neutral runtime implementing the NVIDIA DeepStream
9.1 API surface — nv\* elements, NvDs metadata, NvBufSurface, nvinfer configs,
NvMOT, pyds — on AMD ROCm first, Intel next.

> ⚠️ **This is an experiment — nothing works yet.**
> What exists today is groundwork: a specification, an EULA boundary audit of
> NVIDIA's Apache-2.0 sources, interop designs, contracts, and 19 agent task
> packets. No code has been written. Expect churn, breaking changes, and
> course corrections.

| | |
|---|---|
| **Status** | pre-implementation (spec & audit complete) |
| **Approach** | fork-and-transplant: NVIDIA's Apache-2.0 sources (upstream history preserved, `v9.1.0`) + portable backends — VA-API/DMABUF memory, HIP compute, MIGraphX/ORT inference |
| **Queue** | [task packets](docs/taskpackets/README.md) · [issues](../../issues) |

**Start reading:** [Specification](docs/SPEC.md) → [Boundary audit](docs/audit/BOUNDARY.md) → [Research index](docs/research/README.md)

---

Apache-2.0 (see [NOTICE](NOTICE)). Contains NVIDIA DeepStream sources
(Apache-2.0, © NVIDIA). **Not affiliated with or endorsed by NVIDIA** —
"DeepStream" and "NVIDIA" are trademarks of NVIDIA Corporation; API
compatibility is an engineering goal, not a relationship.
