# nvinfer config-key audit (#321)

Source of names: `docs/research/contracts/nvinfer-config-keys.txt`, the A2
union of the open DeepStream INI and YAML parsers (114 names). The portable
parser now gives every name one of three outcomes. Two upstream class keys are
absent from that dump and are parsed in addition to it: `minBoxes` (DBSCAN
minimum cluster size, also accepted in `[property]` as the default) and
`threshold` (deprecated alias of `pre-cluster-threshold` inside `class-attrs-*`).
This inventory concerns config-file behavior; GObject properties have their own tests.

| Outcome | Count | Keys |
| --- | ---: | --- |
| Parsed into the portable configuration | 79 | `auto-inc-mem`, `batch-size`, `bg-color`, `border-color`, `classifier-async-mode`, `classifier-threshold`, `classifier-type`, `clip-object-outside-roi`, `cluster-mode`, `crop-objects-to-roi-boundary`, `custom-lib-path`, `dbscan-min-score`, `detected-max-h`, `detected-max-w`, `detected-min-h`, `detected-min-w`, `disable-output-host-copy`, `dump-input-tensor`, `dump-output-tensor`, `eps`, `filter-out-class-ids`, `gie-unique-id`, `gpu-id`, `group-threshold`, `infer-dims`, `infer-on-class-ids`, `infer-on-gie-id`, `input-object-max-height`, `input-object-max-width`, `input-object-min-height`, `input-object-min-width`, `input-tensor-from-meta`, `input-tensor-meta`, `int8-calib-file`, `interval`, `ip-tensor-file`, `labelfile-path`, `maintain-aspect-ratio`, `max-gpu-mem-per`, `mean-file`, `model-color-format`, `model-engine-file`, `net-scale-factor`, `network-input-order`, `network-mode`, `network-type`, `nms-iou-threshold`, `num-detected-classes`, `offsets`, `onnx-file`, `op-tensor-files`, `operate-on-class-ids`, `operate-on-gie-id`, `output-blob-names`, `output-instance-mask`, `output-tensor-meta`, `overwrite-input-tensor`, `overwrite-output-tensor`, `parse-bbox-func-name`, `parse-bbox-instance-mask-func-name`, `parse-classifier-func-name`, `parse-segmentation-func-name`, `post-cluster-threshold`, `pre-cluster-threshold`, `process-mode`, `raw-output-file-write`, `roi-bottom-offset`, `roi-top-offset`, `scaling-compute-hw`, `scaling-filter`, `secondary-reinfer-interval`, `segmentation-output-order`, `segmentation-threshold`, `stabilize-buffer-count`, `symmetric-padding`, `tensor-meta-pool-size`, `topk`, `unique-id`, `warmup-engine` |
| Warned no-op | 24 | `all`, `class-attrs-`, `class-attrs-all`, `config-file-path`, `enable-dla`, `force-implicit-batch-dim`, `height`, `model-updated`, `nvinfer`, `nvinfer-input-queue-thread`, `nvinfer-output-thread`, `primary`, `property`, `raw-output-generated-callback`, `raw-output-generated-userdata`, `secondary`, `sink`, `src`, `strongly-typed`, `uff-input-blob-name`, `use-dla-core`, `w`, `width`, `workspace-size` |
| Rejected as unsupported | 11 | `custom-network-config`, `dynamic-properties`, `engine-create-func-name`, `layer-device-precision`, `model-file`, `output-io-formats`, `proto-file`, `tlt-encoded-model`, `tlt-model-key`, `uff-file`, `uff-input-order` |

`int8-calib-file` is parsed but has no calibrator effect; the runtime warns and
uses the separate MIGraphX quantization path. `model-engine-file` works as an
ONNX/MXR alias or alongside `onnx-file`; a TensorRT `.engine` without ONNX is
rejected. `output-tensor-meta=true` attaches `NVDSINFER_TENSOR_OUTPUT_META`
to primary frames or secondary objects. The metadata owns FP32 host copies of
the selected output layers, including HIP device outputs, and has deep-copy
and release callbacks. A requested output tensor requires a loadable model;
secondary classifier inference runs synchronously when output tensor metadata
is enabled so its tensor remains on the corresponding object. `output-instance-mask=true`
copies `NvDsInferInstanceMaskInfo` onto `NvDsObjectMeta.mask_params` when
`parse-bbox-instance-mask-func-name` is loaded. Per-class `class-attrs-N`
groups can override pre/post thresholds (including the deprecated `threshold`
alias of `pre-cluster-threshold`), detected size bounds, box colors, clustering
thresholds/topk, and `minBoxes`. A property-group `minBoxes` sets the DBSCAN
default (`-1` means unset, which uses 1). Keys outside that subset are rejected
rather than applied globally. `output-blob-names` selects and orders the provider outputs. Tensor
dump/overwrite keys use binary float files; overwrite files must be configured,
and a short read fails inference without partially replacing a host tensor.
`parse-classifier-func-name` loads the open classifier-parser ABI and attaches
returned labels on secondary objects or full-frame results.
`raw-output-file-write` writes all model output layers as
per-batch binary files using the upstream naming pattern. Unknown keys retain the fork's warn-and-ignore
behavior.

Defined numeric mode ranges are validated before a config replaces the last
working one: cluster mode 0–4, process mode 1–2, network mode 0–2, network
type 0–3 or 100, color format 0–2, and input order 0–1. The upstream
`network-mode=3` BEST choice has no equivalent portable provider selection
here, so it is rejected instead of silently becoming FP32. Class ID filters
reject malformed or negative members instead of silently dropping them. The
same validation applies to INI and YAML reloads.

This makes unsupported config behavior visible and prevents a rejected reload
from changing the last valid configuration. Eleven keys stay rejected on
purpose: seven proprietary Caffe/UFF/TLT/TensorRT loaders, plus
`custom-network-config`, `engine-create-func-name`, `layer-device-precision`,
and `output-io-formats` (TensorRT builder and tensor-format controls with no
portable mapping). `nvinfer_migraphx_device` prints `migraphx_target=gpu` after
a successful compile and fails if the target that compiled is `ref` while
`/dev/kfd` is present. The ref fallback inside the provider is unchanged.
`mean-file` is a raw float32 NCHW blob of `C*H*W` values, subtracted on both
the HIP and CPU preprocess paths. `scaling-compute-hw=2` is the non-HIP scaler
(CPU on this build; there is no VIC). `scaling-filter=1` is bilinear.
`warmup-engine` runs one zero-filled inference during open and fails the open
if that run does not happen. Tensor metadata accepts a leading batch equal to
`batch-size` (including values other than 1) and squeezed outputs whose shape
has no batch axis. `disable-output-host-copy` keeps an owned device buffer and
a NULL host pointer. `tensor-meta-pool-size` with `auto-inc-mem` bounds or
grows the tensor-meta shell pool. `max-gpu-mem-per` refuses a HIP allocation
above that percent of `hipMemGetInfo` total.
Before interpreting a GPU test result, run `tools/gpu-access-preflight.sh` in
the same execution context. Exit 2 means that context could not verify GPU
access; it does not establish that the host lacks a GPU.

[#324](https://github.com/grimen/mainstream/issues/324) implements the six secondary
object/ROI keys: tracked-result history, async classifier attachment, secondary
detector children, and ROI bounds.

Issue #330 provides `input-tensor-from-meta` and `input-tensor-meta` through the
`nvdspreprocess` FP32 tensor metadata path on the portable backend.

`tlt-model-key` is the exception inside that proprietary group. Shipped ONNX
configs (PeopleNet transformer) keep the TAO decryption key beside `onnx-file`.
The key is ignored with a warning when `onnx-file` or an `.onnx`/`.mxr`
`model-engine-file` is present. A file that sets `tlt-model-key` and no
portable model is still rejected, and `tlt-encoded-model` stays rejected.

`uff-input-blob-name` is a warned no-op. Savant writes the ONNX input layer
name on that key. The portable engine uses the ONNX graph input, so the name
is not stored. `uff-file` and `uff-input-order` stay rejected.

An empty `layer-device-precision` is ignored. Savant writes that when the
precision list is empty. A non-empty value stays rejected.

These eleven keys stay explicit rejections. They are not parsed as no-ops:

| Runtime boundary | Keys | Why they stay rejected |
| --- | --- | --- |
| TensorRT engine create | `custom-network-config`, `engine-create-func-name` | The callback takes TensorRT `IBuilder` / `IRuntime` types |
| TensorRT layer controls | `layer-device-precision`, `output-io-formats` | A non-empty `layer-device-precision` and tensor IO formats have no portable mapping (`network-mode` selects FP32/FP16/INT8). An empty `layer-device-precision` is ignored |
| Proprietary loaders | `dynamic-properties`, `model-file`, `proto-file`, `tlt-encoded-model`, `tlt-model-key`, `uff-file`, `uff-input-order` | Caffe, UFF, TLT, and TensorRT dynamic properties are not implemented |

The no-op bucket contains config section names, GObject-only pointer/signal
names, and NVIDIA-specific DLA/TensorRT execution controls. They still warn if
written in a config file. GObject properties are audited separately.

Bring-up notes for this packet:

- `cmake --build` does not add a target that was inserted into `CMakeLists.txt`
  after the last configure. Refresh the existing cache in place
  (`cmake -B build -S src`) before building `test_nvinfer_config_remainder`.
  Do not delete `build/`; `build/BUILD.md` and `build/build.sh` are tracked.
- `includes/gstnvdsinfer.h` has no include guard and is the only definition of
  `NvDsInferTensorMeta`. `nvinfer_gst_infer.h` includes it once. C++ tests
  compiled with `-Werror` need the missing-field and non-C-typedef diagnostics
  suppressed around that include; `nvdsinfer.h` uses default member initializers.
- `minBoxes` and class-attrs `threshold` are upstream keys that are absent from
  the 114-name contract dump. Until they were added to the parser's known-key
  table, a property `minBoxes` warned and was ignored, so an explicit `0` never
  replaced the unset default. The contract file is unchanged so the corpus key
  list stays 114 names.
