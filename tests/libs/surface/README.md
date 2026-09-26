# Surface allocation contract tests (#300)

Build just this ownership tree (no full fork or HIP kernels):

```sh
cmake -S tests/libs/surface/standalone -B /tmp/surface-build
cmake --build /tmp/surface-build -j4
ctest --test-dir /tmp/surface-build --output-on-failure
/tmp/surface-build/tests/test_allocate_contract 0
/tmp/surface-build/tests/test_allocate_contract 1
```

The numeric arguments select HIP devices. These explicit hardware runs fail on
unavailable devices, allocation errors, wrong storage attributes, bad metadata,
failed HIP writes/readbacks, or descriptor growth; they never skip. Ordinary
CTest runs the device-free contract matrix. The older `nvbufsurface` test also
tries hardware opportunistically; its SKIPs are not hardware evidence.

Variants: configure with `-DMAINSTREAM_SURFACE_ENABLE_VA=OFF` for HIP-only storage,
or `-DMAINSTREAM_SURFACE_ENABLE_HIP=OFF` for host-only storage. The normal device
image path uses VA/DMABUF and matching HIP imports. Raw sizes, contiguous batches,
explicitly unpadded device images, and formats without an exact VA representation
use native HIP allocations. Such native device allocations expose `dataPtr` and
MapCudaBuffer, not a CPU mmap or a DMABUF. Pinned memory uses host registration;
unified memory uses `hipMallocManaged`. Chroma-subsampling allocation attributes
are SURFACE_ARRAY-only in the frozen header; SURFACE_ARRAY remains unsupported.
Memory tags are allocation hints and do not change ownership.

Tests derive expectations from `includes/nvbufsurface.h` and the VA/HIP API:

- size overrides image fields; input parameters remain unchanged;
- exact unpadded row pitches, rounded odd chroma dimensions, and checked extents;
- native pinned/managed memory attributes, batch contiguity, and usable device pointers;
- image formats NV12, I420, P010, GRAY8, RGB/BGR and supported four-channel layouts;
- per-plane sizes differ from shared DMABUF object extents;
- public unmap preserves the allocation's device pointer until Destroy;
- allocation failures leave the output unchanged and release partial batches;
- VA ID zero is valid; failed HIP mapping releases views before external objects;
- repeated complete sweeps retain no extra file descriptors;
- Allocate preserves scan format and interleaved second-field offsets;
- the header-derived symbol oracle checks all 22 public surface symbols.

`test_allocate_rollback` injects each allocation failure into Create and Allocate,
for four memory types and both contiguous modes (240 scenarios). It also checks
that caller device selection is restored. It is enabled with HIP on ELF/Linux;
no physical GPU is needed because the HIP allocation boundaries are wrapped.

## Validation on 2026-09-26

AMD Navi 31 (RX 7900 XT) and HawkPoint integrated graphics were exercised through
ROCm with `/dev/kfd` and both DRM render nodes available. VA+HIP and HIP-only
allocation and copy hardware matrices passed after rebasing onto the HIP copy
and map-ownership implementations. VA+HIP CTest passed 9/9, HIP-only 9/9,
and host-only 7/7.
Each repeated VA sweep kept the
process descriptor count at 11; before the fix each sweep leaked 14 descriptors.
The sandbox hides device nodes, so actual hardware runs used the approved host
execution environment.

Host-only ASan/UBSan passed 7/7 with leak detection enabled. The VA/HIP build's
six device-free contract/oracle/fault tests also passed with leak detection.
Both hardware allocation and copy matrices passed ASan/UBSan with
`detect_leaks=0`.
Unsuppressed hardware LeakSanitizer is **not clean**: a minimal HIP-only
allocate/memset/free executable reproduces the same 5,832 bytes in 102 allocations
seen in the allocation test. The older EGL-inclusive test additionally reports
Mesa/EGL allocations (53,685 bytes total in the recorded run). These results are
not counted as a clean GPU leak gate.

The repository linker-oracle and boundary guard were invoked. The former has no
surface golden and the latter scans no CMakeLists.txt files, so their success is
not sufficient coverage. The dedicated surface oracle checks the frozen header;
comparison with the integration base preserves all 26 adapter and 17 seam exports.
Direct link-line and ELF dependency inspection finds HIP, VA, DRM, EGL, GBM and
system runtime libraries, with no closed NVIDIA libraries. A full-project build
succeeded; an unfiltered CTest run on the preceding integration revision did not
pass in this sandbox because unrelated integration tests require unavailable
decoder/mux plugins, AMD device nodes, or local socket access. On the latest
integration revision, the selected surface and direct-consumer run passes 19/19
with AMD hardware access. `nvinfer_device_surface` and `gst_va_dmabuf_live` now
check that CUDA_DEVICE `dataPtr` agrees with the HIP import while retaining a
real DMABUF descriptor. Surface tests passed in all three build variants and
on both AMD GPUs in the approved host execution environment.

Clean-room lifecycle reference: ROCm's MIT-licensed
[HIP external-memory functions](https://github.com/ROCm/clr/blob/develop/hipamd/src/hip_memory.cpp)
and [ExternalMemory ownership](https://github.com/ROCm/clr/blob/develop/rocclr/platform/external_memory.hpp).
Mapped buffer views must be released before the external object; the ROCm
external-memory wrapper borrows the surface-owned descriptor.
