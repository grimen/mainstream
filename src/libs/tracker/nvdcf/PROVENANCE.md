# NvDCF provenance (#195)

Open DCF-class stand-in behind NvMOT. `libnvds_nvmultiobjecttracker.so` is CLOSED-SET
and is replaced, not ported. No NVIDIA tracker blob or EULA binary was read.

| Element | Source |
| --- | --- |
| MOSSE correlation filter | Bolme et al., CVPR 2010 “Visual Object Tracking using Adaptive Correlation Filters” (FFT-domain H = A/B, EMA `filterLr`) |
| NCC on grayscale patch | textbook normalized cross-correlation (HIP or CPU) |
| Coarse color | 4×4×4 RGB histogram (ColorNames-class stand-in; not NVIDIA 10-ch ColorNames) |
| HOG | Dalal & Triggs, CVPR 2005; 9 unsigned orientation bins on the 32×32 patch |
| Kalman 8-state `[cx,cy,w,h,vx,vy,vw,vh]` | SORT paper arXiv:1602.00763 §3; shared `MotKalman` (not the GPL SORT repo) |
| Hungarian | textbook Kuhn–Munkres; cost `1 - (w_iou·IoU + visual)` |
| Combined association | public DS gst-nvtracker NvDCF docs: correlation response + bbox proximity |
| Config keys | public `config_tracker_NvDCF_*.yml` names (`filterLr`, `useColorNames`, `useHog`, …) |

HIP: batched RGBA crop-to-gray + NCC (`gfx1100;gfx1103`). CPU path always present.
