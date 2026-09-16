# Porting Matrix — `libnvbufsurface` (22 fns) & `libnvbufsurftransform` (14 fns)

**Contract:** `includes/nvbufsurface.h` / `nvbufsurftransform.h` (frozen) · **Backend seam:** `nvbufsurface_va.h` (proposed freeze)
**Legend:** VA=VA-API allocator path · HIP=HIP kernel/copy · IMP=import-cache via seam · NS-v1=returns proper error, documented · DEF=deferred post-v1

## libnvbufsurface

| Function | Implementation | Notes |
|---|---|---|
| `NvBufSurfaceCreate` | VA alloc (device types) / posix memalign (raw types) | memType map per B1 packet |
| `NvBufSurfaceDestroy` | unref (refcount) | pool-aware |
| `NvBufSurfaceAllocate` | batch alloc over VA pool | array of N surfaces |
| `NvBufSurfaceCopy` | HIP D2D / D2H / H2D by src/dst memtype | hipMemcpy batch loop |
| `NvBufSurfaceFromFd` | **seam `from_dmabuf` — FAST PATH** | decoder output entry |
| `NvBufSurfaceImport` | same + external desc | |
| `NvBufSurfaceMap` | flags: host→mmap, device→IMP acquire | both maps may coexist |
| `NvBufSurfaceUnMap` | release both | refcount-safe |
| `NvBufSurfaceGetMapParams` | desc (pitch/size/offset per plane) | pure query |
| `NvBufSurfaceGetDeviceInfo` | HIP device props (name, mem, busid) | |
| `NvBufSurfaceMemSet` | HIP kernel (device) / memset (host) | |
| `NvBufSurfaceSyncForCpu` | hipDeviceSynchronize + cache flush | per spike findings |
| `NvBufSurfaceSyncForDevice` | hip flush/fence | |
| `NvBufSurfaceSyncGpuL2CacheForDevice` | **no-op, returns OK** | AMD L2 model differs — documented divergence |
| `NvBufSurface2Raw` | host-map extraction | |
| `NvBufSurfaceMapCudaBuffer` | IMP acquire → returns HIP dev ptr | CUDA==HIP here; our native path |
| `NvBufSurfaceUnMapCudaBuffer` | IMP release | |
| `NvBufSurfaceMapEglImage` | NS-v1 (`NV_VA_ERR_UNSUPPORTED`) | post-v1 if a sink needs it |
| `NvBufSurfaceUnMapEglImage` | NS-v1 | |
| `NvBufSurfaceMapNvmmBuffer` | NS-v1 (Jetson-only) | |
| `NvBufSurfaceUnMapNvmmBuffer` | NS-v1 | |
| `NvBufferDestroy` | alias → Destroy | legacy compat |

## libnvbufsurftransform

| Function | Implementation | Notes |
|---|---|---|
| `NvBufSurfTransform` | dispatch: VPP-capable ops → VA VPP; else HIP kernel | op flags from `NvBufSurfTransformParams` |
| `NvBufSurfTransformAsync` | same on hipStream → syncobj | |
| `NvBufSurfTransformComposite` | **HIP compose kernel** (batch scatter-scale) | muxer-critical; VPP cannot |
| `NvBufSurfTransformCompositeAsync` | async variant | |
| `NvBufSurfTransformCompositeBlend` | HIP blend kernel | v1.1 if time-boxed out |
| `NvBufSurfTransformMultiInputBufCompositeBlend` | DEF (tiler territory) | tiler is OUT-v1 |
| `NvBufSurfTransformMultiInputBufCompositeBlendAsync` | DEF | |
| `NvBufSurfTransformSetSessionParams` | session config (engine=GPU-only; accept+record VIC) | 14 fork call sites |
| `NvBufSurfTransformGetSessionParams` | query | |
| `NvBufSurfTransformSetDefaultSession` | defaults | |
| `NvBufSurfTransformSyncObjDestroy` | hipEvent/stream wrapper | |
| `NvBufSurfTransformSyncObjWait` | event wait | |
| `NvBufSurfTransfromSyncObjWait` | **typo'd upstream symbol — keep as alias** | ABI compatibility |
| `NvBufSurfTransformSyncObjFromFile` | DEF/NS-v1 | debug aid only |

## Conformance obligations

- Every NS-v1 row: exact upstream error code + log line parity (test asserts it).
- Every supported row: unit test named after the matrix row; ABI struct-layout asserts separate.
- The typo-alias row is a reminder: **ABI is whatever callers link, typos included.**
