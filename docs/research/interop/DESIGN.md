# Interop Design — VA-API ↔ GStreamer ↔ HIP (Pre-Implementation Research)

**Date:** 2026-09-16 · **Status:** spike-validated 2026-09-19 (packet S, UM890 Pro + XFX RX 7900 XT eGPU). B1 unblocked.
**Sources:** GStreamer `va` plugin source (gst-plugins-bad @ shallow clone), rocDecode source (`ROCm/rocm-systems` @ shallow clone), DeepStream fork source, libva/HIP API surfaces

---

## 1. The zero-copy path (validated by rocDecode's own implementation)

rocDecode implements **exactly** the pipeline we need, in readable Apache-2.0/MIT source:

```
VA surface (decoded frame)
  │  vaExportSurfaceHandle(display, surface_id,
  │      VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2, &desc)          [vaapi_videodecoder.cpp:448]
  ▼
VADRMPRIMESurfaceDescriptor { width, height, drm_format_OBJECTS, layers[{object_index, pitch, offset}...] }
  │  build hipExternalMemoryHandleDesc { .type = hipExternalMemoryHandleTypeOpaqueFd,
  │                                       .fd = dmabuf_fd }       [roc_decoder.cpp:164]
  ▼
hipImportExternalMemory() → hipDeviceptr_t per plane              [roc_decoder.cpp:168]
```

**Design facts extracted (each one saves implementation guesswork):**

| Fact | Evidence | Implication for us |
|---|---|---|
| The export yields **per-plane** fds/offsets/pitches via `layers[]` | `VADRMPRIMESurfaceDescriptor` layout | `NvBufSurface` mapping is per-plane by construction — matches our planar design |
| rocDecode **requests linear modifiers** at surface creation (`VADRMFormatModifierList{ .modifiers = &mod_linear }`) when `supports_modifiers_` | vaapi_videodecoder.cpp:681-688 | **Adopt the same**: request linear surfaces from the VA allocator → HIP import is trivial, no detile. Cost: possibly higher decode-output bandwidth (VCN may detile internally). Spike must measure both paths |
| HIP import uses `OpaqueFd` (DMA-BUF) handle type | roc_decoder.cpp:164 | Confirms handle type; `D3D12Resource` branch is Windows-only |
| One `hipExternalMemory` per picture, cached per decode buffer index | `hip_interop_[pic_idx]` array | Mirror the pattern: import once per surface, keep alive with surface lifetime, destroy on release — avoids per-frame import cost |
| VA-API functions are loaded through a **loader table** (`g_va_loader->fn.vaExportSurfaceHandle(...)`) | vaapi_loader.cpp/h | Good pattern for driver-version resilience; adopt |

## 2. GStreamer `va` plugin — negotiation contract (from gst-plugins-bad source)

Our elements live downstream of `vah264dec` etc., so their negotiation rules are our rules:

| Fact | Evidence | Design consequence |
|---|---|---|
| Caps feature is **`memory:VAMemory`** | gstvadeinterlace.c:118, gstvavpp.c:746,777 | Downstream caps must accept/offer `memory:VAMemory` to stay in VA surfaces |
| `GstVaDmabufAllocator` exists alongside VAMemory allocator | gstvaallocator.h:30-47 | Alternate path: negotiate **`memory:DMABuf`** so any DMABUF-aware consumer (including our HIP importer) composes with standard GStreamer machinery |
| Surface extraction API: `gst_va_memory_get_surface(GstMemory*)`, `gst_va_buffer_get_surface(GstBuffer*)` (+ aux surface) | gstvaallocator.h:77-81 | This is how our transform/infer elements obtain the `VASurfaceID` from any incoming VA buffer — public-ish API, no hacks |
| Decoders/postproc (vapostproc = gstvavpp.c) are full GstVideoDecoder/GstBaseTransform subclasses with their own pools | sys/va inventory | Our `nvvideoconvert`-contract element wraps **vapostproc-equivalent** logic or sits after it |
| `vavpp.c` checks `gst_caps_features_contains(features, "memory:VAMemory")` in fixate/transform | gstvavpp.c:746,777 | Template: copy this negotiation pattern for feature-aware transform |

**Negotiation strategy (design decision):** implement our elements as **feature-bilingual**: accept `memory:VAMemory` (fast path, surface ID direct) *and* `memory:DMABuf` (interop path, export-per-surface cached). Prefer DMABuf on the pad that feeds HIP compute; prefer VAMemory on pads that feed VA VPP/encode. This composes with both worlds and is exactly what GstCapsFeatures were designed for.

## 3. DRM device / multi-GPU correctness

- VA display must be opened on the **render node matching the HIP device ordinal** (`/dev/dri/renderD<N>` ↔ `hipGetDeviceProperties` PCI bus ID). GstVaDisplayDRM exposes the device path; HIP exposes busid.
- Store the mapping in the `ComputeContext` at element construction; **fail loudly** on mismatch instead of silently crossing GPUs (NvDs `gpu-id` property maps to this).

## 4. Transform op coverage (item 11 matrix)

`nvbufsurftransform` op families required by open DS code (call-site evidence: `NvBufSurfTransform*` — 5 API functions used: `Transform`, `TransformAsync`, `SetSessionParams`, `SyncObjWait`, `SyncObjDestroy`):

| v1 op (required) | Implementation | Notes |
|---|---|---|
| Colorspace convert NV12↔RGBA/BGRx/I420 (+10-bit variants later) | VA VPP (`vaMapBuffer`/VADisplayVideoPostProc pipeline via vapostproc-style) or HIP kernel | VPP first; HIP fallback |
| Scale (bilinear default; nearest; 5-tap/10-tap map to VPP filters) | VA VPP `VAFilterScale` / interpolation props | nvvideoconvert `interpolation-method` enum maps cleanly |
| Crop (src-crop/dest-crop rects) | VPP crop rect or kernel | Property strings parsed per contract |
| Flip/rotate (8 methods) | VPP `VAFilterRotation`/`VAFilterMirroring` (subset) + HIP kernel for remainder | flip-method 0-7 |
| Batch compose (muxer surface assembly) | custom HIP kernel (scatter-scale into batch surface) | This is muxer-critical, VPP can't do it |
| Copy host↔device | hipMemcpy paths | COPY_GPU/COMPUTE_GPU flags seen in open code |

Deferred (post-v1): fisheye/warp (dewarper), LUT, NVMM→surf-array specifics.

## 5. nvvideoconvert element contract (from NVIDIA DS 9.1 docs — recorded for reimplementation)

> Extracted from https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvvideoconvert.html (attribution as per contracts/nvv4l2-properties.md).

Properties (13): `nvbuf-memory-type` (enum: default/cuda-pinned/cuda-device/cuda-unified — we map to VA-surface/DMABUF/host-pinned/HIP-unified), `src-crop`, `dest-crop` (`l:t:w:h` strings), `interpolation-method` (0-6), `compute-hw` (0 default/1 GPU/2 VIC→we accept, map GPU=HIP), `gpu-id`, `output-buffers`, `bl-output` (accepted, no-op on dGPU semantics), `flip-method` (0-7), `allow-odd-crop`, `contiguous-buffers`, `disable-passthrough`, `copy-hw`.
Caps: passthrough of NvDsBatchMeta; dGPU format set NV12, I420, P010_10LE, BGRx, RGBA, GRAY8, RGB, BGR, Y444(+10/12LE), BGR10A2_LE, UYVP, I420_12LE, RGB10A2_LE, GRAY16_LE, BGRA64_LE. v1 subset: NV12, I420, RGBA, BGRx, RGB, BGR, GRAY8 (+P010_10LE if VCN path is free).
`nvv4l2decoder`/`nvv4l2h264enc`/`h265enc`/`h26xenc` property tables: extract from `DS_plugin_gst-nvvideo4linux2.html` at implementation time (URL recorded in README).

## 6. Spike plan (first week on AMD hardware) — exit criteria

1. `vah264dec → fakesink` with probe: `gst_va_buffer_get_surface()` → `vaExportSurfaceHandle` → `hipImportExternalMemory` → HIP kernel writes gradient into plane 0 → export back → `vah264enc` round trip, **zero system-memory copies**, < 2 ms/frame overhead @1080p.
2. Same with **tiled** (default modifier) surfaces — measure detile penalty vs linear-forced path; pick default.
3. Multi-GPU: two render nodes, verify device-match guard trips correctly.
4. Measure import-cache hit path (import once per surface, reuse across N frames).

Programs live in `tools/spike/interop/` (`run.sh`). Packet S allowed the standalone VA-allocator path in lieu of `gst-launch` (`gst-plugin-va` is not installed on this box); the export→import→kernel sequence is the same.

### 6.1 Results — 2026-09-19

**Box:** Minisforum UM890 Pro (Ryzen 9 8945HS, 60 GiB RAM, Omarchy/Arch, kernel 7.2.5-3) + **XFX RX 7900 XT** in an eGPU adapter on the host GPP/OCuLink port (`00:01.1` Phoenix GPP → Navi 10 XL switch → `0000:03:00.0`). Host link **PCIe 4.0 x4 @ 16 GT/s**; GPU-side slot x16. iGPU **Radeon 780M** (`0000:c8:00.0`, gfx1103) also present. ROCm **7.2.4**, HIP **7.2.53211**, Mesa **26.2.2**, libva **1.24**. VA on the 7900 XT advertises H264/HEVC/AV1 **decode and encode** plus VPP.

USB4 tunnels (`00:03.1`, `00:04.1`) are empty — this is not a Thunderbolt eGPU.

| # | Criterion | 7900 XT (gfx1100, `renderD128`) | 780M (gfx1103, `renderD129`) | Verdict |
|---|---|---|---|---|
| 1 | Round-trip < 2 ms/frame @1080p, zero copies | **1.497 ms/frame** kernel+sync (300 frames). HIP import of PRIME-2 dmabuf succeeded (`OpaqueFd`). CPU mmap of the same fd sees the HIP gradient (**mismatches=0**). No `hipMemcpy`, no `vaMapBuffer`. | 8.829 ms/frame, also zero-copy / mmap-verified | **PASS on 7900 XT.** iGPU is zero-copy but misses the latency budget — B1 default `gpu-id` is the dGPU. |
| 2 | Tiled vs linear | Default export: `AMD_FMT tile_ver=4 tile=31 dcc=0` (GFX11 256K_R_X). Forced-linear: `DRM_FORMAT_MOD_LINEAR` (create succeeds). HIP kernel+sync 1080p: 1.453 vs 1.448 ms; 4K: 5.615 vs 5.617 ms. Pitch at 4K: tiled 4096 vs linear 3840. | Default `tile_ver=4 tile=27` (GFX11 64K_R_X). Linear request succeeds. ~8.6 ms @1080p either way. | Throughput is not the cost — both are a single BO. Linear addressing is only image-correct when the modifier is `LINEAR`. **Policy: request LINEAR at alloc.** |
| 3 | Multi-GPU guard | 2 HIP devices × 2 render nodes. `nv_va_pci_devices_match`: 2 BIND + 2 MISMATCH-REJECT, `false_accept=0`, `false_reject=0`. 7900↔`renderD128` (`0000:03:00.0`); 780M↔`renderD129` (`0000:c8:00.0`). | (same table) | **PASS.** B1 `nv_va_backend_create` must call this guard and return `NV_VA_ERR_DEVICE_MISMATCH` on reject. |
| 4 | Import-once cache | Pool import 0.40 ms for 16 surfaces; steady 1.437 ms/frame (kernel+sync, cached). Re-import+destroy: **0.111 ms/frame**. | not required | **Cache REQUIRED** (re-import ≫ 0.05 ms). Import once per surface; destroy on unref. |

Raw logs: `tools/spike/interop/RESULTS.md`. Guard source: `nv_va_pci_devices_match()` in `tools/spike/interop/va_hip_common.cpp` (B1 copies this).

### 6.2 B1 policy (locked by this spike)

1. **Modifier:** `vaCreateSurfaces` with `VASurfaceAttribMemoryType = DRM_PRIME_2` and `VASurfaceAttribDRMFormatModifiers = {DRM_FORMAT_MOD_LINEAR}`. Do **not** pass `ExternalBuffers` on the alloc path. If the driver refuses linear, fail alloc rather than silently accepting tiled — HIP kernels in v1 are pitch-linear. Decoder-produced tiled surfaces (future gst `vah264dec` path) are a separate import case: either VPP to linear or a detile kernel; do not run linear kernels on `AMD_FMT` modifiers.
2. **Device bind:** HIP `gpu_id` PCI BDF must equal the VA render node's PCI BDF (`hipDeviceGetPCIBusId` vs `drmGetDevice`). Full domain:bus:dev.func, not bus-only. This box proves the reject path is reachable (iGPU + eGPU).
3. **Import cache:** one `hipImportExternalMemory` per drm object, held for the surface lifetime. `dup()` the fd; HIP takes ownership of the duplicate. Object `size` comes from `VADRMPRIMESurfaceDescriptor.objects[i].size`, not `pitch*height`.
4. **Memcpy fallback:** **not required** on Mesa 26.2.2 + ROCm 7.2.4 + this 7900 XT. Keep `NV_VA_ERR_IMPORT` as a hard error for v1; do not silently copy. Revisit only if a future driver fails `hipImportExternalMemory` on the VA dmabuf.

Zero-copy thesis: **held** for the 7900 XT. eGPU host-link bandwidth is irrelevant to this path (VA and HIP stay on the same device). Cross-device (VA on 780M, HIP on 7900) is what the guard exists to forbid.
