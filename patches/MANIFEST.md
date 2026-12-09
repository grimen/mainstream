# Mainstream upstream patch inventory

| Entry | Owner | Reason |
| --- | --- | --- |
| `0001-agent-guidance.md` | A8 | Replace upstream agent guidance with the mainstream workflow; the original is preserved as `AGENTS.nvidia.md`. |
| `0002-appsrc-appsink-eos.patch` | #432 | The upstream app checked appsink EOS only during `new-sample`, so it never reported EOS. Subscribe to the `eos` signal while keeping the sample path unchanged. |
| `0003-dynamicsrcbin-sample.patch` | #435 | Accept generated clip paths and observe bin-managed source switching in the sample app. |
| `0004-testsr-graceful-eos.patch` | #431 | Let Ctrl-C send EOS down the RTSP source pad after a recording completes, so the sample can drain and exit cleanly. |
| `0006-custom-tile-gap.patch` | #661 | Opt-in `--tiles` layout that leaves a canvas gap. The no-option rectangles stay the same. |
| `bodypose-payload-schema.patch` | #659 | Private pose structs no longer reuse NvDsJoint. The frozen schema header already typedefs that name. Replay with `git apply patches/bodypose-payload-schema.patch`. |
| `nvinfer-sequence-compile.patch` | #457 | Compile a rank-5 input-tensor-meta ONNX at engine open instead of deferring into the 4D first-tensor path. Replay with `git apply patches/nvinfer-sequence-compile.patch`. |
| `ds3d-lidar.patch` | #458 | Build the open DS3D datamap and appsrc bridge, and run a pinned ONNX on `nvds3dfilter` when `onnx_file` is set. The empty-onnx XYZ path stays. Replay with `git apply patches/ds3d-lidar.patch`. |
| `triton-ensemble.patch` | #459 | Schedule `Primary_Detector` and `triton_custom_backend_ensemble` inside `nvinferserver`, and let `deepstream-app` remap `/opt/nvidia/deepstream/deepstream` plus use fakesink when no display is set. Replay with `git apply patches/triton-ensemble.patch`. |
| `triton-onnx-yolo.patch` | #460 | Schedule `yolov3-10_onnx` through the unmodified Triton YOLO processor, pass `image_shape` into nvinfer for the unmodified parser, and trace `TRITON_YOLO_DET` boxes. Replay with `git apply patches/triton-onnx-yolo.patch`. |
| `kitti-output.patch` | #656 | Write `gie-kitti-output-dir` KITTI files from the post-gie probe, one file per source and frame. Replay with `git apply patches/kitti-output.patch`. |
| `parallel-infer.patch` | #462 | Balance a no-config nvstreammux across producers that have already delivered a buffer, and do not let nvdsmetamux omit a source it has already seen. Also opens the parallel-infer ONNX graphs and emits stream-reset. Replay with `git apply patches/parallel-infer.patch`. |
| `masktracker.patch` | #466 | Run the open SAM2 image, memory, and mask-decoder graphs from MaskTracker when `MASKTRACKER_SAM2_*_ONNX` is set, and copy that bbox mask onto the tracked object. Replay with `git apply patches/masktracker.patch`. |
| `tracker3d.patch` | #467 | Map the unmodified 3D tracker config onto the open HIP/CPU NvDCF: rewrite `/opt/nvidia/deepstream/deepstream` through `MAINSTREAM_SAMPLE_ROOT`, project the camera cylinder (convex hull stays enabled while the pinned YAML keeps `outputConvexHull: 0`), and do not call CUDA or VPI. Replay with `git apply patches/tracker3d.patch`. |
| `mv3dt.patch` | #468 | Run the unmodified four-camera MV3DT sample: ignore `tlt-model-key` beside an ONNX file, pad nvinfer's one-frame run up to the compiled batch, fuse cross-camera feet, and publish `schema_pb2.Frame` on local Kafka. Replay with `git apply patches/mv3dt.patch`. |
| `servicemaker-3d-action.patch` | #469 | Run the unmodified Service Maker 3D action apps. Service Maker gains the ROI, classifier, and display metadata the C++ sample calls, and the three variants share one pinned open sequence library and ONNX graph. Replay with `git apply patches/servicemaker-3d-action.patch`. |
| `yolo-gpu.patch` | #1003 | Let the open reference YOLO parser library advertise, through one optional export, that `NvDsInferParseYoloV11` has the canonical decode nvinfer may run on the GPU. The CPU callbacks stay the same. The patched file includes the additive header `mainstream_yolo_gpu_abi.h` from the same directory, which this patch does not carry: keep that header when refreshing the upstream tree. Replay with `git apply patches/yolo-gpu.patch`. |

The appsrc patch is a zero-context diff to keep the patch inventory whitespace-clean. Replay it with `git apply --unidiff-zero patches/0002-appsrc-appsink-eos.patch` after refreshing the upstream source tree.

Replay the smart-record sample patch with `git apply --unidiff-zero patches/0004-testsr-graceful-eos.patch` after refreshing the upstream source tree.
