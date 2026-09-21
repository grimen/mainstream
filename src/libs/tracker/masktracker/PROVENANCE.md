# MaskTracker provenance (#197)

Open instance-mask associator behind NvMOT. `libnvds_nvmultiobjecttracker.so` is
CLOSED-SET and is replaced, not ported. SAM2 / TensorRT segmenter weights are
not used; masks arrive on the detection (`NvOSD_MaskParams`,
`NvDsInferSegmentationMeta`, or tagged `MaskTrackerMask` via `pPreservedData`).
No NVIDIA tracker blob or EULA binary was read.

| Element | Source |
| --- | --- |
| Mask IoU | textbook intersection-over-union on thresholded instance masks, resized to a 32×32 canonical grid (bbox-relative, or bbox-cropped if the map is full-frame) |
| Bbox IoU + Kalman 8-state `[cx,cy,w,h,vx,vy,vw,vh]` | SORT paper arXiv:1602.00763 §3; shared `MotKalman` (not the GPL SORT repo) |
| Hungarian | textbook Kuhn–Munkres; cost `1 - (w_iou·IoU + w_mask·maskIoU)` |
| Combined association | public DS gst-nvtracker MaskTracker notes: segmentation mask + bbox proximity. Mask score vetoes a high bbox IoU when both sides have masks |
| Config keys | public `config_tracker_MaskTracker.yml` names (`minMatchingScore4Iou`, `probationAge`, …) plus `matchingScoreWeight4Mask` / `minMatchingScore4Mask` |
| `tracker_confidence` | public DS tracker doc: MaskTracker reports 1.0 |

HIP: batched pairwise mask IoU (`gfx1100;gfx1103`). CPU path always present.
