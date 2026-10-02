# CV-CUDA operator census (packet #388)

Source: public CV-CUDA 0.18 index
<https://cvcuda.github.io/CV-CUDA/> (operator table, retrieved 2026-10-02).
This is a name census for the portable v1 subset. It is not full CV-CUDA parity.
`*_into` overloads, `ImageBatchVarShape`, NHWC/NCHW/CHW, non-U8 dtypes, and
entry points that appear only on the operators page (including `findhomography`)
are not in the v1 subset.

Layout for every implemented op below is HWC. Backend is CPU, or HIP when the
backend is HIP (host tensors are staged) or the tensor is already on device.
HIP results are host-visible and match CPU for these integer ops (tolerance 0).

## Implemented

| Name | Scope | Notes |
| --- | --- | --- |
| `resize` | U8, prior packet | nearest/linear (cubic and area run as linear in the existing kernel) |
| `cvtcolor` | U8, prior packet | RGB/BGR/gray subset in `cvcuda.h` |
| `normalize` | U8/F32, prior packet | including scale-as-stddev |
| `customcrop` | U8/F32, prior packet | rectangle crop |
| `convertto` | U8/F32, prior packet | scale and offset |
| `gaussian` | U8, prior packet | odd kernel |
| `composite` | U8, prior packet | mask blend |
| `warp_affine` | U8, prior packet | 2×3, optional inverse map |
| `flip` | U8, channels 1..4 | flipCode 0 vertical, >0 horizontal, <0 both. Not varshape. |
| `rotate90` | U8, channels 1..4 | k = 1, 2, 3 CCW. k = 1 and 3 swap H/W. Not public `rotate`. |
| `threshold` | U8, channels 1..4 | binary only: `dst = src > thresh ? maxval : 0`. Scalar thresh/maxval. |
| `erode` | U8, channels 1 or 3 | 3×3 rectangle, one pass, replicate border (per-channel min) |
| `dilate` | U8, channels 1 or 3 | 3×3 rectangle, one pass, replicate border (per-channel max) |
| `pad` | U8, channels 1..4 | constant border, one value on every channel |

## Excluded (not in the v1 subset)

Public index names with no implementation here. Not claimed as done. No
per-name follow-up was filed by this packet; the exclusion is the v1 cut.

- `adaptivethreshold`
- `adjust_hue`
- `adjust_saturation`
- `adjust_sharpness`
- `adjust_contrast`
- `advcvtcolor`
- `autocontrast`
- `averageblur`
- `bilateral_filter`
- `bndbox`
- `boxblur`
- `brightness_contrast`
- `center_crop`
- `channelreorder`
- `clahe`
- `color_twist`
- `conv2d`
- `copymakeborder` (`pad` is not this operator)
- `crop_flip_normalize_reformat`
- `erase`
- `gamma_contrast`
- `gaussiannoise`
- `histogram`
- `histogrameq`
- `hq_resize`
- `inpaint`
- `invert`
- `joint_bilateral_filter`
- `jpeg_compression_distortion`
- `label`
- `laplacian`
- `median_blur`
- `minarearect`
- `min_max_loc`
- `morphology` (`erode` / `dilate` are not this operator)
- `nms`
- `osd`
- `padandstack`
- `match`
- `pillowresize`
- `posterize`
- `random_resized_crop`
- `reformat`
- `remap`
- `resize_crop_convert_reformat`
- `rotate` (angle, shift, interpolation, same canvas — not `rotate90`)
- `sift`
- `solarize`
- `stack`
- `warp_perspective`

`flip` and `threshold` are only the scalar HWC U8 subset above, not the public
varshape / per-batch-tensor overloads.
