# Interop Design — VA-API ↔ GStreamer ↔ HIP (Pre-Implementation Research)

**Date:** 2026-09-16 · **Status:** research complete, design ready for spike-validation on AMD hardware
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
