# NvDeepSORT provenance (#196)

| Element | Source |
| --- | --- |
| Kalman 8-state `[cx,cy,w,h,vx,vy,vw,vh]` | SORT paper arXiv:1602.00763 §3; same `MotKalman` as A11 (not the GPL SORT repo) |
| Hungarian | textbook Kuhn–Munkres; cost `1 - (w_iou·IoU + w_reid·cosine)` |
| Combined similarity | DeepSORT paper arXiv:1703.07402 §2.2; public DS `gst-nvtracker` config keys |
| Histogram ReID stand-in | original HSV-hue histogram on the bbox crop |
| MIGraphX ReID | `InferenceProvider` (`provider.h`); `onnxFile=` swap; no NVIDIA ReID weights |

No GPL/AGPL tracker source was read or copied (`nwojke/deep_sort` is GPL).
