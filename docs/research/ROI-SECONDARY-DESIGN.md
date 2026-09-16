# ROI / Secondary Inference Design (Phase-3 gap, now closed)

**Fills:** spec §4 "Secondary/ROI inference… explicit workstream" — the v0.1 blind spot. **Grounding:** fork `src/utils/nvdsinfer/` is open — `nvdsinfer_conversion.cu` (preprocess color-convert kernels), context impl drives batching; element semantics from `gstnvinfer.cpp` + config keys (A5 corpus).

## 1. Semantics to reproduce (from fork + docs)

| Mechanism | Behavior |
|---|---|
| `process-mode=1` (primary) | Full-frame inference on muxer batch surface (v1 path, done in Phase 2) |
| `process-mode=2` (secondary) | Per-**object** inference: input frames = crops of `obj_meta.rect_params.bbox` from the source frame |
| `operate-on-gie-id` | Only objects produced by GIE `N` are cropped (default: all) |
| `operate-on-class-ids` | Class-id filter list for candidate objects |
| `input-object-min/max-width/height` | Crop size gates (too-small/large objects skipped) |
| `classifier-async-mode` | Results attached when probe runs vs next frame (attach semantics documented in impl) |
| `interval` | Skip N frames between secondary runs per object stream |
| Re-probe triggers | Tracker-updated bboxes re-crop each interval; results land as `NvDsClassifierMeta` (+`NvDsLabelInfo`) on the object via `nvds_add_classifier_meta_to_object` |

## 2. Implementation design (our stack)

```
batch surface (NvVaSurface, HIP ptrs per plane)
   │  ①  ROI gather kernel (HIP): for each candidate object (frame_idx, bbox):
   │      crop + bilinear resize → network dims, NV12→RGB(A) convert fused
   │      (single kernel; per-object write into packed batch tensor)
   ▼
packed input tensor [num_rois, C, H, W]  ── provider.run(batch=num_rois)
   │  ②  outputs parsed by model output converter (fork's custom parser
   │      interface unchanged: libnvdsinfer_custom_impl_* .so's work as-is)
   ▼
③ attach: classifier/label metas onto NvDsObjectMeta (A1/A9 APIs)
```

- **Kernel ①** is the only new GPU code: a fused crop-convert-resize-scatter HIP kernel, lane-per-ROI, reading via `nv_va_surface_hip_acquire` pointers; clamp-to-bounds matches nvvideoconvert semantics (SECURITY-FUZZ §runtime). Padding case: `network-input-shape` fixed → ROI count padded to compile-batch (provider batch_mode=1) — padding rows zeroed, outputs sliced.
- **Scheduling**: gather + inference on the frame's HIP stream (MULTI-GPU.md policy), syncobj-composed with upstream transform (PORTING-MATRIX sync family).
- **Forked-plugin reuse**: gst-nvinfer's object-candidate selection, GIE filtering, interval logic, and `NvDsInferContext` plumbing stay NVIDIA-source — we implement the backend `NvDsInferContextBatchInput` path where it consumed CUDA-specific helpers.

## 3. Packet (cut when Phase 3 starts)

Owner lane: GLM (kernel) + Claude review. Exit criteria: secondary-classifier sample (deepstream-test2 shape) goldens-pass vs T4; ROI kernel µbench ≥ naive two-pass (crop-then-resize) baseline; padding-mode output correctness test.
