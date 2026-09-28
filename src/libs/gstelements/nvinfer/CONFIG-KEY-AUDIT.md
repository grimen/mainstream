# nvinfer config-key audit (#321)

Source of names: `docs/research/contracts/nvinfer-config-keys.txt`, the A2
union of the open DeepStream INI and YAML parsers (114 names). The portable
parser now gives every name one of three outcomes. This inventory concerns
config-file behavior; GObject properties have their own tests.

| Outcome | Count | Keys |
| --- | ---: | --- |
| Parsed into the portable configuration | 68 | `batch-size`, `bg-color`, `border-color`, `classifier-async-mode`, `classifier-threshold`, `classifier-type`, `clip-object-outside-roi`, `cluster-mode`, `crop-objects-to-roi-boundary`, `custom-lib-path`, `dbscan-min-score`, `detected-max-h`, `detected-max-w`, `detected-min-h`, `detected-min-w`, `dump-input-tensor`, `dump-output-tensor`, `eps`, `filter-out-class-ids`, `gie-unique-id`, `gpu-id`, `group-threshold`, `infer-dims`, `infer-on-class-ids`, `infer-on-gie-id`, `input-object-max-height`, `input-object-max-width`, `input-object-min-height`, `input-object-min-width`, `input-tensor-from-meta`, `input-tensor-meta`, `int8-calib-file`, `interval`, `ip-tensor-file`, `labelfile-path`, `maintain-aspect-ratio`, `model-color-format`, `model-engine-file`, `net-scale-factor`, `network-input-order`, `network-mode`, `network-type`, `nms-iou-threshold`, `num-detected-classes`, `offsets`, `onnx-file`, `op-tensor-files`, `operate-on-class-ids`, `operate-on-gie-id`, `output-blob-names`, `output-instance-mask`, `output-tensor-meta`, `overwrite-input-tensor`, `overwrite-output-tensor`, `parse-bbox-func-name`, `parse-bbox-instance-mask-func-name`, `parse-classifier-func-name`, `post-cluster-threshold`, `pre-cluster-threshold`, `process-mode`, `raw-output-file-write`, `roi-bottom-offset`, `roi-top-offset`, `secondary-reinfer-interval`, `stabilize-buffer-count`, `symmetric-padding`, `topk`, `unique-id` |
| Warned no-op | 23 | `all`, `class-attrs-`, `class-attrs-all`, `config-file-path`, `enable-dla`, `force-implicit-batch-dim`, `height`, `model-updated`, `nvinfer`, `nvinfer-input-queue-thread`, `nvinfer-output-thread`, `primary`, `property`, `raw-output-generated-callback`, `raw-output-generated-userdata`, `secondary`, `sink`, `src`, `strongly-typed`, `use-dla-core`, `w`, `width`, `workspace-size` |
| Rejected as unsupported | 23 | `auto-inc-mem`, `custom-network-config`, `disable-output-host-copy`, `dynamic-properties`, `engine-create-func-name`, `layer-device-precision`, `max-gpu-mem-per`, `mean-file`, `model-file`, `output-io-formats`, `parse-segmentation-func-name`, `proto-file`, `scaling-compute-hw`, `scaling-filter`, `segmentation-output-order`, `segmentation-threshold`, `tensor-meta-pool-size`, `tlt-encoded-model`, `tlt-model-key`, `uff-file`, `uff-input-blob-name`, `uff-input-order`, `warmup-engine` |

`int8-calib-file` is parsed but has no calibrator effect; the runtime warns and
uses the separate MIGraphX quantization path. `model-engine-file` works as an
ONNX/MXR alias or alongside `onnx-file`; a TensorRT `.engine` without ONNX is
rejected. `output-tensor-meta=true` attaches `NVDSINFER_TENSOR_OUTPUT_META`
to primary frames or secondary objects. The metadata owns FP32 host copies of
the selected output layers, including HIP device outputs, and has deep-copy
and release callbacks. A requested output tensor requires a loadable model;
secondary classifier inference runs synchronously when output tensor metadata
is enabled so its tensor remains on the corresponding object. `output-instance-mask`
still accepts only false. Per-class
`class-attrs-N` groups can override pre/post thresholds, detected size bounds,
box colors, and clustering thresholds/topk; keys outside that subset are rejected rather than applied
globally. `output-blob-names` selects and orders the provider outputs. Tensor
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
from changing the last valid configuration. It does **not** establish full
DeepStream config parity: the 23 rejected keys and remaining per-class settings remain
unimplemented. The tiny ONNX/YAML test verifies model load, inference, output
tensor metadata, and EOS when `NVINFER_STRICT_HARDWARE=1` forbids a skip. That
flag does not prove MIGraphX selected its GPU target: the provider can fall back
to its reference target. Separately, `nvinfer_migraphx_device` verifies HIP
allocation, device input and output tensors, device-to-host copy of the output,
and the numerical Add result on the RX 7900 XT host. It proves the HIP device
tensor path, but does not expose the selected MIGraphX compile target.
A tiny ONNX secondary check verifies distinct output tensors for two objects
and that their copies remain readable after the original batch and engine are
destroyed. Tensor metadata
currently requires FP32 output with a leading batch dimension of one and at
most eight per-sample dimensions; fixed batches greater than one and outputs
with a squeezed batch axis are rejected when metadata is requested.
Before interpreting a GPU test result, run `tools/gpu-access-preflight.sh` in
the same execution context. Exit 2 means that context could not verify GPU
access; it does not establish that the host lacks a GPU.

[#324](https://github.com/grimen/mainstream/issues/324) implements the six secondary
object/ROI keys: tracked-result history, async classifier attachment, secondary
detector children, and ROI bounds.

The remaining rejected keys are not independent factory/INI/YAML parsing work.
Issue #330 provides `input-tensor-from-meta` and `input-tensor-meta` through the
`nvdspreprocess` FP32 tensor metadata path on the portable backend:

| Runtime boundary | Keys | Tracked leaf / missing API |
| --- | --- | --- |
| Provider output and memory policy | `auto-inc-mem`, `disable-output-host-copy`, `layer-device-precision`, `max-gpu-mem-per`, `output-io-formats`, `tensor-meta-pool-size` | [#322](https://github.com/grimen/mainstream/issues/322) host and [#323](https://github.com/grimen/mainstream/issues/323) device tensor/provider contracts; tensor pool also needs actual output tensor metadata |
| Preprocessing behavior | `mean-file`, `scaling-compute-hw`, `scaling-filter`, `warmup-engine` | [#323](https://github.com/grimen/mainstream/issues/323) device path, including HIP/VA preprocessing; a CPU-only application would leave the live device path inconsistent |
| Segmentation parsing and metadata | `parse-segmentation-func-name`, `segmentation-output-order`, `segmentation-threshold` | [#331](https://github.com/grimen/mainstream/issues/331) `nvdspostprocess` segmentation output contract |
| Custom engine | `custom-network-config`, `engine-create-func-name` | [#327](https://github.com/grimen/mainstream/issues/327) plugin/factory leaf; the original engine-create callback takes TensorRT types |
| TensorRT/Caffe/UFF/TLT-only model paths | `dynamic-properties`, `model-file`, `proto-file`, `tlt-encoded-model`, `tlt-model-key`, `uff-file`, `uff-input-blob-name`, `uff-input-order` | No portable MIGraphX/ONNX loader or TensorRT dynamic-property API in this repo; #321 explicitly limits work to portable HIP/VA/MIGraphX/GStreamer/OSS |

The no-op bucket contains config section names, GObject-only pointer/signal
names, and NVIDIA-specific DLA/TensorRT execution controls. They still warn if
written in a config file. GObject properties are audited separately.
