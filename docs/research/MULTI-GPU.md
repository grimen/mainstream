# Multi-GPU Design Note (spec §16 open question — resolved on paper)

## gpu-id semantics (element property)

`gpu-id` (UINT, default 0) = index into our device registry, populated at init from HIP enumeration (hipGetDeviceCount/hipDeviceGet). Valid range validated at construct time (NVIDIA behavior: fails at state change — we match). Semantics per component:

| Component | gpu-id effect |
|---|---|
| Decode (VA-backed) | VA display opened on the render node whose PCI busid matches HIP device[gpu-id] (devmatch guard, DESIGN.md §3) |
| B1 surfaces | backend bound to (gpu_id, render node) pair; **cross-device surface use = hard error**, not implicit copy (fail loud; implicit PCIe copies are the perf traps NVIDIA users hit) |
| nvinfer/provider | HIP device set in provider ctx (provider.h `gpu_id`) |
| OSD/transforms | kernels launch on the bound device's stream |
| nvtracker | CPU-only (A2) — gpu-id accepted, unused |

## Context & stream policy

- One HIP context per (process, gpu-id); GStreamer streaming thread affinity documented: all pads of an element share its gpu-id; batch buffers crossing elements with differing gpu-id is a pipeline-authoring error detected at PAUSED→PLAYING (caps + meta carry the device id in `NvDsBatchMeta` misc info → negotiation-time check).
- Streams: per-element HIP stream (transform async API maps to it); syncobj = hipEvent wrappers (PORTING-MATRIX).

## MI250X / multi-GCD & XGMI

- MI250X enumerates as **two** gfx90a devices — treat as 2 GPUs (gpu-id 0,1); no special casing beyond docs ("per-die" benchmark labeling per BENCHMARK-SPEC §3).
- XGMI peer: v1 = no cross-device surface sharing (per above); P2P copy path deferred (post-v1, only if a workload demands split-GPU batch inference).

## nvstreammux distribution (spec §16 Q2 remainder)

v1: single-device pipelines only (matching DS classic behavior for gpu-id-uniform pipelines). Multi-GPU scale-out uses the fork's own multi-GPU app patterns (separate pipelines per device + nvmsgbroker fan-in). Distributed-mux (work stealing across devices) is explicitly post-v1 and tracked as an open enhancement.
