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

Segmentation metadata follows the public `gstnvdsinfer.h` class-major layout:
probability `(c,x,y)` is at `c*width*height+y*width+x`. The requested detection
class must be in `[0, classes)`. Class zero is a real class ID, not an implicit
foreground/background switch. Integer class maps compare exact class IDs;
probability maps select that class's plane before thresholding. The producer
owns these borrowed arrays and must provide the full public-layout extent for
the declared dimensions/classes; the frozen segmentation metadata has no byte
length field with which to validate a truncated allocation.
