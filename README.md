# streamds *(working name — pending trademark review; not affiliated with NVIDIA)*

A hardware-neutral, **DeepStream-compatible runtime**: the NVIDIA DeepStream 9.1
API surface (nv* elements · NvDs metadata C API · NvBufSurface · nvinfer config
format · NvMOT tracker ABI · pyds) running on **AMD ROCm** first, Intel next,
with a TensorRT passthrough hook for NVIDIA hosts.

Built by **fork-and-transplant**: this repo carries NVIDIA's Apache-2.0
DeepStream sources (upstream history preserved) plus our portable backends —
VA-API/DMABUF memory, HIP compute, MIGraphX/ONNX-Runtime inference.

**Status:** pre-implementation complete — specification, EULA boundary audit,
interop design, contracts, test/ABI/release policies, and 19 agent task packets
are done. Execution begins with `docs/taskpackets/`.

## Start here

| Doc | What |
|---|---|
| [`docs/SPEC.md`](docs/SPEC.md) | The specification (architecture, phases, hardware matrix, AI-assisted dev strategy) |
| [`docs/audit/`](docs/audit/) | EULA boundary audit — what's forked vs clean-roomed |
| [`docs/research/README.md`](docs/research/README.md) | Research index (interop design, contracts, policies) |
| [`docs/taskpackets/README.md`](docs/taskpackets/README.md) | **Agent task packets — the work queue** |
| [`docs/taskpackets/BUDGET.md`](docs/taskpackets/BUDGET.md) / [`SETUP.md`](docs/taskpackets/SETUP.md) | Model budget & fleet tooling |
| [`docs/plans/`](docs/plans/) | Project plan & Phase-0 audit plan |

## Working on it (agents)

One packet = one agent = one worktree: see `docs/taskpackets/SETUP.md`.
CI is the referee: units → linker-oracle → boundary-guard → review.
Never link or copy anything from `docs/audit/CLOSED-SET.md`.

## License & attribution

Apache-2.0. Contains NVIDIA DeepStream sources (Apache-2.0, © NVIDIA),
with NOTICE preserved. DeepStream is a trademark of NVIDIA — this project is
not affiliated with or endorsed by NVIDIA.
