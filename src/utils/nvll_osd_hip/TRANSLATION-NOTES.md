# A3 — cuosd / nvll_osd CUDA→HIP translation notes

**Date:** 2026-09-19 · **Tool:** `hipify-perl` (ROCm 7.2.4). `hipify-clang` needs a CUDA SDK (`--cuda-path`); not present on this box.

## Procedure
1. Copied `src/utils/nvll_osd/` → `src/utils/nvll_osd_hip/` (original untouched).
2. `hipify-perl -inplace` on `*.cpp *.h *.hpp *.cu`.
3. Manual: `#include "cudaEGL.h"` is Jetson-only; gated on `__JETSON__`.
4. Kernel launches left as `<<<>>>` (HIP accepts this; `hipLaunchKernelGGL` not applied).
5. `*.prehip` backups from hipify-perl are gitignored.

## Converted (perl stats, representative)
- `cuda_runtime.h` → `hip/hip_runtime.h`
- `cudaStream_t` / `cudaMalloc*` / `cudaMemcpy*` / `cudaEvent*` / `cudaSuccess` → HIP
- `cudaSurfaceObject_t` → `hipSurfaceObject_t`

## Deferred
- `cuda/cuosd_kernel.cu`: CUDA `surf2Dread<T>(surf,x,y)` returns T; HIP is `surf2Dread(T*, surf, x, y)`. Not compiled in this PR.
- Full `libnvds_osd.so` link (pango/cairo/glib + `nvds_mask_utils` + EGL).
- `cudaEGL.h` surface-array path (Jetson).
- Fork-wide `-lcudart` → HIP sweep.

## Recipe for later `-lcudart` sweep
`hipify-perl -inplace` on each CUDA TU, then compile with `hipcc --offload-arch=gfx1100,gfx942`.
