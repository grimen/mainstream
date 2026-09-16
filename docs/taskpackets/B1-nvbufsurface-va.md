# Packet B1 — `NvBufSurface`-over-VA Implementation

**Model:** Claude + Codex assist · **Wave:** 2 · **Blocked by:** S (spike results), A8 header freeze · **Critical path item**

## Objective
Implement the closed `libnvbufsurface.so` API (22 functions, `includes/nvbufsurface.h` frozen) over VA-API surfaces / DMABUF / HIP per `docs/research/contracts/PORTING-MATRIX.md`. CLEANROOM Tier-2 #7.

## Inputs (read-only)
- `includes/nvbufsurface.h` (public contract) + `docs/research/contracts/api-nvbufsurface.h.txt`
- **`PORTING-MATRIX.md`** — per-function implementation assignment (VA allocator / DMABUF import / hipMemcpy / NOT_SUPPORTED-v1)
- Spike results (modifier policy, import-cache, devmatch guard) from S
- rocDecode interop code (reference patterns only)

## Ownership
- `src/libs/surface/**`, `tests/libs/surface/**`

## Contract highlights
- Struct layouts/semantics from the public header are ABI — no deviation.
- `memType` mapping: `NVBUF_MEM_CUDA_DEVICE`→VA-surface-backed HIP; `NVBUF_MEM_CUDA_PINNED`→host-pinned + hipHostRegister; `NVBUF_MEM_CUDA_UNIFIED`→hipMallocManaged; `NVBUF_MEM_DEFAULT`→VA; `NVBUF_MEM_SURFACE_ARRAY`→NOT_SUPPORTED (Jetson-only).
- Map/UnMap family: host mapping via mmap of DMABUF; device access via cached `hipExternalMemory` per surface (import once, destroy on release — S quantifies the win).
- SyncForCpu/Device → hipDeviceSynchronize/flush semantics + cache ops where applicable; EGL/NvMM/CudaIpc map fns → NOT_SUPPORTED-v1 with correct error codes (documented in matrix).
- `FromFd`/`Import` → DMABUF import (our native format — this becomes the *fast* path).

## Method
1. Conformance tests per matrix row first (incl. ABI layout asserts).
2. VA display cached per `gpu-id`, bound to matching HIP device (devmatch guard from S).
3. Valgrind/ASAN clean map/unmap cycles.

## Verification gate (CI + on-box)
All matrix "supported-v1" rows pass on RDNA3; linker-oracle vs forked consumers clean; ASAN clean.

## Done means
B2/B3/muxer can allocate, map, transform, and free surfaces entirely on our stack.

## Forbidden
Public API changes; tiled-surface paths beyond spike-chosen policy; touching B2/B3 code.
