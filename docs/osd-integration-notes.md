# nvdsosd integration notes (packet B6)

v1 of `nvdsosd` is a clean-room **in-place GstVideoFilter** (GstBaseTransform
subclass) that draws CPU rectangles onto host `video/x-raw` frames. It does
not rewrite the forked `gst-nvdsosd` plugin and does not call `nvll_osd_*`.

## Caps

`video/x-raw`, formats **RGBA, NV12, BGRx**. Same caps on sink and src.
Buffers are drawn in place; if there is no `NvDsBatchMeta` on the buffer,
pixels are left unchanged (identity).

NVMM / DMABuf surfaces and HIP-mapped planes wait on B1+A3.

## Properties

Names match fork `src/gst-plugins/gst-nvdsosd/gstnvdsosd.c`. Runtime defaults
match that file's `gst_nvds_osd_init`, except **process-mode**.

| Property | Type | v1 default | Notes |
|---|---|---|---|
| `display-bbox` | boolean | true | Draw object + display-meta rects |
| `display-text` | boolean | true | Accepted; text not drawn in v1 |
| `display-clock` | boolean | false | Accepted; clock not drawn in v1 |
| `display-mask` | boolean | **false** (init) | Pspec in the fork says true; constructed value is false. Masks not drawn in v1 |
| `clock-font` | string | `"Serif"` | Font name for a future clock path (`font` in the packet brief) |
| `clock-font-size` | uint | 12 | 0..60 |
| `x-clock-offset` / `y-clock-offset` | uint | 0 | |
| `clock-color` | uint | `G_MAXUINT` | Stored; clock not drawn in v1 |
| `process-mode` | enum | **0 (CPU)** | Fork default is GPU (`MODE_GPU`). v1 defaults to CPU |
| `gpu-id` | uint | 0 | Stored; unused until HIP path |
| `blur-bbox` | uint | 0 | Stored; blur not implemented in v1 |
| `blur-on-gie-class-ids` | string | NULL | Stored; unused in v1 |

`process-mode` nicknames: `MODE_CPU` (0), `MODE_GPU` (1). Setting `1` **does
not fail**: a warning is emitted and drawing stays on CPU. Packet A3's HIP
`nvll_osd` / cuosd tree is not in this repo yet.

## Drawing (CPU)

Sources, read-only:

- `NvDsFrameMeta.obj_meta_list` → `NvDsObjectMeta.rect_params` when `display-bbox=true`
- `NvDsFrameMeta.display_meta_list` → `NvDsDisplayMeta.rect_params[0..num_rects)` when `display-bbox=true`

`NvDsDisplayMeta.num_rects` is authoritative (META-MODEL §3). Rectangles are
clipped to the frame. `has_bg_color` fills the interior; `border_width` strokes
the border in `border_color` (RGBA 0..1, alpha-blended). NV12 uses BT.601-style
full-range YUV (`Y=0.299R+0.587G+0.114B`).

**Batch meta is never written.** OSD does not clip or rewrite `rect_params`,
counts, ids, or lists.

v1 does **not** draw text, clock, masks, lines, arrows, circles, or blur.

## GPU / Cairo

SPEC §8 describes a CPU Cairo path and deferred GPU text. v1 is a host
rasterizer for rectangles only — no libcairo dependency (not in CPU CI). GPU
rect/mask kernels belong to A3; this element will call them later when
`process-mode=1` and that tree exists. Until then GPU mode is a CPU fallback
with a warning.

## Tests

`tests/libs/gstelements/osd/test_nvdsosd.c`: factory, property names/defaults
(including `process-mode==0`), caps, identity without meta, RGBA/NV12/BGRx bbox
pixel change, display-meta rects, `display-bbox=false` identity, GPU-mode
fallback still draws, meta fields unchanged after draw.
