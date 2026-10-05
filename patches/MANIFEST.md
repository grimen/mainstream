# Mainstream upstream patch inventory

| Entry | Owner | Reason |
| --- | --- | --- |
| `0001-agent-guidance.md` | A8 | Replace upstream agent guidance with the mainstream workflow; the original is preserved as `AGENTS.nvidia.md`. |
| `0002-appsrc-appsink-eos.patch` | #432 | The upstream app checked appsink EOS only during `new-sample`, so it never reported EOS. Subscribe to the `eos` signal while keeping the sample path unchanged. |
| `0003-dynamicsrcbin-sample.patch` | #435 | Accept generated clip paths and observe bin-managed source switching in the sample app. |
| `0004-testsr-graceful-eos.patch` | #431 | Let Ctrl-C send EOS down the RTSP source pad after a recording completes, so the sample can drain and exit cleanly. |
| `0006-custom-tile-gap.patch` | #661 | Opt-in `--tiles` layout that leaves a canvas gap. The no-option rectangles stay the same. |
| `issue-448-appsink-device-tee.patch` | #448 | On dGPU, tee the appsink from the nvinfer NVMM buffer and subscribe to appsink EOS. Replay with `git apply patches/issue-448-appsink-device-tee.patch`. |
| `issue-449-file-loop-eos.patch` | #449 | Turn off file-loop so a finite clip reaches EOS on both the IPC server and the client. Replay with `git apply patches/issue-449-file-loop-eos.patch`. |
| `issue-450-vamemory-pad.patch` | #450 | Ask nvv4l2decoder for va-memory and accept the VA pad so the dewarper sample links into nvvideoconvert. Replay with `git apply patches/issue-450-vamemory-pad.patch`. |
| `issue-451-jpeg-pad.patch` | #451 | Link nvjpegdec's system-memory video pad into nvvideoconvert. Replay with `git apply patches/issue-451-jpeg-pad.patch`. |
| `issue-659-bodypose-payload-schema.patch` | #659 | Private pose structs no longer reuse NvDsJoint. Replay with `git apply patches/issue-659-bodypose-payload-schema.patch`. |
| `issue-465-file-loop-eos.patch` | #465 | Turn off file-loop so the pinned IPC super-resolution clip reaches EOS. Replay with `git apply patches/issue-465-file-loop-eos.patch`. |
| `issue-465-sr-customlib-runtime.patch` | #465 | Open the SR custom library when caps are still null, copy caps before truncate so the caller keeps its ref, and hold a buffer ref across the async push. Replay with `git apply patches/issue-465-sr-customlib-runtime.patch`. |
| `issue-464-amd-source.patch` | #464 | Link uridecodebin through nvvideoconvert so nvstreammux gets memory:NVMM, and honor MAINSTREAM_BODYPOSE_TRACKER_LIB / _CONFIG. Replay with `git apply patches/issue-464-amd-source.patch`. |
| `issue-457-amd-source.patch` | #457 | Link uridecodebin through nvvideoconvert so VAMemory reaches nvstreammux as raw or memory:NVMM. Replay with `git apply patches/issue-457-amd-source.patch`. |
| `issue-457-nvinfer-sequence-compile.patch` | #457 | Compile a rank-5 input-tensor-meta ONNX at engine open instead of deferring into the 4D first-tensor path. Replay with `git apply patches/issue-457-nvinfer-sequence-compile.patch`. |
| `issue-458-ds3d-lidar.patch` | #458 | Build the open DS3D datamap and appsrc bridge, and run a pinned ONNX on `nvds3dfilter` when `onnx_file` is set. The empty-onnx XYZ path stays. Replay with `git apply patches/issue-458-ds3d-lidar.patch`. |
| `issue-459-triton-ensemble.patch` | #459 | Schedule `Primary_Detector` and `triton_custom_backend_ensemble` inside `nvinferserver`, and let `deepstream-app` remap `/opt/nvidia/deepstream/deepstream` plus use fakesink when no display is set. Replay with `git apply patches/issue-459-triton-ensemble.patch`. |
| `issue-460-triton-onnx-yolo.patch` | #460 | Schedule `yolov3-10_onnx` through the unmodified Triton YOLO processor, pass `image_shape` into nvinfer for the unmodified parser, and trace `ISSUE460_DET` boxes. Replay with `git apply patches/issue-460-triton-onnx-yolo.patch`. |
| `issue-656-kitti-output.patch` | #656 | Write `gie-kitti-output-dir` KITTI files from the post-gie probe, one file per source and frame. Replay with `git apply patches/issue-656-kitti-output.patch`. |
| `issue-462-parallel-infer.patch` | #462 | Balance a no-config nvstreammux across producers that have already delivered a buffer, and do not let nvdsmetamux omit a source it has already seen. Also opens the parallel-infer ONNX graphs and emits stream-reset. Replay with `git apply patches/issue-462-parallel-infer.patch`. |
| `issue-466-masktracker.patch` | #466 | Run the open SAM2 image, memory, and mask-decoder graphs from MaskTracker when `ISSUE466_SAM2_*_ONNX` is set, and copy that bbox mask onto the tracked object. Replay with `git apply patches/issue-466-masktracker.patch`. |
| `issue-467-tracker3d.patch` | #467 | Map the unmodified 3D tracker config onto the open HIP/CPU NvDCF: rewrite `/opt/nvidia/deepstream/deepstream` through `MAINSTREAM_SAMPLE_ROOT`, project the camera cylinder (convex hull stays enabled while the pinned YAML keeps `outputConvexHull: 0`), and do not call CUDA or VPI. Replay with `git apply patches/issue-467-tracker3d.patch`. |
| `issue-468-mv3dt.patch` | #468 | Run the unmodified four-camera MV3DT sample: ignore `tlt-model-key` beside an ONNX file, pad nvinfer's one-frame run up to the compiled batch, fuse cross-camera feet, and publish `schema_pb2.Frame` on local Kafka. Replay with `git apply patches/issue-468-mv3dt.patch`. |
| `issue-469-servicemaker-3d-action.patch` | #469 | Run the unmodified Service Maker 3D action apps. Service Maker gains the ROI, classifier, and display metadata the C++ sample calls, and the three variants share one pinned open sequence library and ONNX graph. Replay with `git apply patches/issue-469-servicemaker-3d-action.patch`. |

The appsrc patch is a zero-context diff to keep the patch inventory whitespace-clean. Replay it with `git apply --unidiff-zero patches/0002-appsrc-appsink-eos.patch` after refreshing the upstream source tree.

Replay the smart-record sample patch with `git apply --unidiff-zero patches/0004-testsr-graceful-eos.patch` after refreshing the upstream source tree.
