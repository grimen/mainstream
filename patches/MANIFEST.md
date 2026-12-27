# Mainstream upstream patch inventory

| Entry | Owner | Reason |
| --- | --- | --- |
| `0001-agent-guidance.md` | A8 | Replace upstream agent guidance with the mainstream workflow; the original is preserved as `AGENTS.nvidia.md`. |
| `0002-appsrc-appsink-eos.patch` | #432 | The upstream app checked appsink EOS only during `new-sample`, so it never reported EOS. Subscribe to the `eos` signal while keeping the sample path unchanged. |
| `0003-dynamicsrcbin-sample.patch` | #435 | Accept generated clip paths and observe bin-managed source switching in the sample app. |
| `0004-testsr-graceful-eos.patch` | #431 | Let Ctrl-C send EOS down the RTSP source pad after a recording completes, so the sample can drain and exit cleanly. |
| `0006-custom-tile-gap.patch` | #661 | Opt-in `--tiles` layout that leaves a canvas gap. The no-option rectangles stay the same. |
| `0007-security-policy.md` | A8 | Send mainstream security reports to GitHub's private vulnerability reporting and conduct complaints to GitHub issues; NVIDIA's policy is preserved as `SECURITY.nvidia.md`. |
| `bodypose-payload-schema.patch` | #659 | Private pose structs no longer reuse NvDsJoint. The frozen schema header already typedefs that name. Replay with `git apply patches/bodypose-payload-schema.patch`. |
| `nvinfer-sequence-compile.patch` | #457 | Compile a rank-5 input-tensor-meta ONNX at engine open instead of deferring into the 4D first-tensor path. Replay with `git apply patches/nvinfer-sequence-compile.patch`. |
| `ds3d-lidar.patch` | #458 | Build the open DS3D datamap and appsrc bridge, and run a pinned ONNX on `nvds3dfilter` when `onnx_file` is set. The empty-onnx XYZ path stays. Replay with `git apply patches/ds3d-lidar.patch`. |
| `triton-ensemble.patch` | #459 | Schedule `Primary_Detector` and `triton_custom_backend_ensemble` inside `nvinferserver`, and let `deepstream-app` remap `/opt/nvidia/deepstream/deepstream` plus use fakesink when no display is set. Replay with `git apply patches/triton-ensemble.patch`. |
| `triton-onnx-yolo.patch` | #460 | Schedule `yolov3-10_onnx` through the unmodified Triton YOLO processor, pass `image_shape` into nvinfer for the unmodified parser, and trace `TRITON_YOLO_DET` boxes. Replay with `git apply patches/triton-onnx-yolo.patch`. |
| `kitti-output.patch` | #656 | Write `gie-kitti-output-dir` KITTI files from the post-gie probe, one file per source and frame. Replay with `git apply patches/kitti-output.patch`. |
| `parallel-infer.patch` | #462 | Collect a no-config nvstreammux batch round-robin across producers that have delivered a buffer, at most ceil(batch-size / live video pads) frames per source, so a source that runs ahead cannot fill a branch batch alone. The batch still leaves only at batch-size or batched-push-timeout, as in DS. Do not let nvdsmetamux omit a source it has already seen. Also opens the parallel-infer ONNX graphs and emits stream-reset. Replay with `git apply patches/parallel-infer.patch`. |
| `masktracker.patch` | #466 | Run the open SAM2 image, memory, and mask-decoder graphs from MaskTracker when `MASKTRACKER_SAM2_*_ONNX` is set, and copy that bbox mask onto the tracked object. Replay with `git apply patches/masktracker.patch`. |
| `tracker3d.patch` | #467 | Map the unmodified 3D tracker config onto the open HIP/CPU NvDCF: rewrite `/opt/nvidia/deepstream/deepstream` through `MAINSTREAM_SAMPLE_ROOT`, project the camera cylinder (convex hull stays enabled while the pinned YAML keeps `outputConvexHull: 0`), and do not call CUDA or VPI. Replay with `git apply patches/tracker3d.patch`. |
| `mv3dt.patch` | #468 | Run the unmodified four-camera MV3DT sample: ignore `tlt-model-key` beside an ONNX file, pad nvinfer's one-frame run up to the compiled batch, fuse cross-camera feet, and publish `schema_pb2.Frame` on local Kafka. Replay with `git apply patches/mv3dt.patch`. |
| `servicemaker-3d-action.patch` | #469 | Run the unmodified Service Maker 3D action apps. Service Maker gains the ROI, classifier, and display metadata the C++ sample calls, and the three variants share one pinned open sequence library and ONNX graph. Replay with `git apply patches/servicemaker-3d-action.patch`. |
| `yolo-gpu.patch` | #1003 | Let the open reference YOLO parser library advertise, through one optional export, that `NvDsInferParseYoloV11` has the canonical decode nvinfer may run on the GPU. The CPU callbacks stay the same. The patched file includes the additive header `mainstream_yolo_gpu_abi.h` from the same directory, which this patch does not carry: keep that header when refreshing the upstream tree. Replay with `git apply patches/yolo-gpu.patch`. |
| `0003-dynamicsrcbin-sample.md` | #435 | Notes for the dynamicsrcbin sample change: accept generated clip paths, queue each source once, and report the active path from the bin's stream-start event. The diff is `0003-dynamicsrcbin-sample.patch`. |
| `rest-metrics-snapshots.patch` | #501 | Release REST metrics snapshots after building the JSON response. Replay with `git apply patches/rest-metrics-snapshots.patch`. |
| `analytics-frame-order.patch` | #940 | Replace stale analytics frame metadata and put the current result first, before latency and other custom frame metadata. Replay with `git apply patches/analytics-frame-order.patch`. |
| `batched-push-timeout.patch` | #940 | Accept -1 as an infinite `batched-push-timeout` in nvstreammux. Replay with `git apply patches/batched-push-timeout.patch`. |
| `kitti-track-output.patch` | #940 | Write tracked KITTI output for the upstream config key. Replay with `git apply patches/kitti-track-output.patch`. |
| `native-osd-trace.patch` | #940 | Optional native metadata trace in nvdsosd for upstream apps. Replay with `git apply patches/native-osd-trace.patch`. |
| `nvds-version.patch` | #940 | Provide the public DeepStream version API alongside the metadata library. Replay with `git apply patches/nvds-version.patch`. |
| `osd-instance-mask.patch` | #940 | Synchronize CPU overlay writes to device surfaces when drawing instance masks. Replay with `git apply patches/osd-instance-mask.patch`. |
| `osd-pose-trace.patch` | #940 | Simplify the body-pose OSD trace signature. Replay with `git apply patches/osd-pose-trace.patch`. |
| `sam2-diagnostics.patch` | #940 | Report SAM2 model setup failures in MaskTracker. Replay with `git apply patches/sam2-diagnostics.patch`. |
| `tiler-square-seq-grid.patch` | #940 | Expose and honor `square-seq-grid` in the tiler for upstream apps. Replay with `git apply patches/tiler-square-seq-grid.patch`. |
| `unixfd-video-layout.patch` | #940 | Derive the imported video layout from pad caps when `GstVideoMeta` is absent, matching upstream IPC buffers. Replay with `git apply patches/unixfd-video-layout.patch`. |
| `unixfd-plane-layout-meta.patch` | #1189 | Send the exported plane layout as a custom meta as well, because GStreamer's `unixfdsrc` deserializes metas before it attaches memory and so drops `GstVideoMeta`; `nvunixfdsrc` restores it as `GstVideoMeta`. Replay with `git apply patches/unixfd-plane-layout-meta.patch`. |
| `kvs-local-endpoint.md` | #894 | Notes for the KVS adapter: pass the producer SDK's `CONTROL_PLANE_URI` through, and fix a double free in `FrameBuffer::clear()`. |
| `tracker-builtin-fallback.md` | #905 | Notes for nvtracker selecting the built-in NvMOT tracker when a hardcoded external tracker library cannot be loaded. |
| `ucx-nvmm-caps.md` | #905 | Notes for the UCX server advertising `memory:NVMM` only when downstream rejects the original caps. |
| `classifier-display-text.md` | #909 | Notes for nvinfer propagating classifier labels to `obj_label` and the OSD display text. |
| `nvvideoencfilesinkbin.md` | #909 | Notes for the production `nvvideoencfilesinkbin` element used by the TAO pose-classification app. |
| `savant-portable-binding.md` | #911 | Notes for the optional portable Savant binding added to `src/CMakeLists.txt`. |
| `packaging-mainstream-install.md` | #961 | Notes for the staged runtime install module included from `src/CMakeLists.txt`. |
| `dataset-fetch.md` | A8 | Download the MV3DT and nuScenes sample datasets from NVIDIA's public repository instead of storing them in Git LFS. |

The appsrc patch is a zero-context diff to keep the patch inventory whitespace-clean. Replay it with `git apply --unidiff-zero patches/0002-appsrc-appsink-eos.patch` after refreshing the upstream source tree.

Replay the smart-record sample patch with `git apply --unidiff-zero patches/0004-testsr-graceful-eos.patch` after refreshing the upstream source tree.
