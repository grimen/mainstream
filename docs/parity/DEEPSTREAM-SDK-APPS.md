# DeepStream SDK application conformance (#905)

The 33 programs are the bundled DeepStream SDK 9.1 sources under
`src/apps/sample_apps`. The source snapshot is pinned to
`0e05420b3d0e90471b70ac544c8e275f390eccec`. `tests/apps/sdk_apps/test_source_contract.py`
rejects any other application-source change. The only recorded deltas are the
upstream sample fixes in patches 0002 (appsink EOS), 0003 (dynamic source bin),
and 0004 (smart-record finalization); these are source-level sample fixes, not
CUDA/TensorRT process hooks.

`tests/fixtures/sdk_apps/catalog.json` maps every child issue (#804–#806,
#808–#822, #824–#838) to its app-specific functional oracle. The collection
runner rejects CTest skips and missing tests. EOS alone is not an oracle:
outputs include detections, KITTI and image crops, tensor metadata, optical-flow
vectors, source switching, demuxed frames, REST/NMOS operations, and finalized
video. The deepstream-app and test5 runners use the stock NVIDIA main binaries,
the same pinned YOLO model, parser, and input as #908, and validate both
detections and the rendered MP4. Test3 likewise uses real YOLO inference on two
URI sources; fixed-box parsers do not satisfy its acceptance.

## Unsupported path

#808 (`deepstream-3d-lidar-sensor-fusion`) is not verified and is not counted as
a pass. On the RX 7900 XT the stock app aborts before `Play...` because the
video data bridge, lidar preprocess, multisensor mixer, alignment filter,
Triton inference filter, V2X custom preprocess, and GLES ensemble renderer
libraries are unavailable. The exact library names are retained in the catalog.
This is a missing DS3D capability, not a skipped successful test.

## RX 7900 XT command

Use the host ROCm/GStreamer environment, not a Nix library path. Initialize the
pinned example submodules, configure the existing app acceptance targets and
the collection, then build and run serially:

```sh
git submodule update --init examples/nvidia/deepstream_reference_apps \
  examples/nvidia/yolo_deepstream
export PATH=/opt/rocm/bin:/usr/local/bin:/usr/bin:/bin
cmake -S src -B build \
  -DCMAKE_HIP_COMPILER=/opt/rocm/lib/llvm/bin/clang++ \
  -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
  -DCMAKE_HIP_FLAGS=--rocm-path=/opt/rocm \
  -DAPPSRC_CUDA_ENABLE_AMD=ON -DIPC_DMABUF_ENABLE_AMD=ON \
  -DDEWARPER_ENABLE_AMD=ON -DIMAGE_DECODE_ENABLE_AMD=ON \
  -DINFER_TENSOR_META_ENABLE_AMD=ON -DROI_PREPROCESS_ENABLE_AMD=ON \
  -DOPTICAL_FLOW_ENABLE_AMD=ON -DOPENCV_DSEXAMPLE_ENABLE_AMD=ON \
  -DCAN_ORIENTATION_ENABLE_AMD=ON -DACTION_RECOGNITION_3D_ENABLE_AMD=ON \
  -DLIDAR_INFERENCE_ENABLE_AMD=ON -DIMAGE_META_ENABLE_AMD=ON \
  -DTRANSFER_LEARNING_ENABLE_AMD=ON -DYOLO_DEEPSTREAM_ENABLE_AMD=ON \
  -DSDK_APPS_ENABLE_AMD=ON
cmake --build build -j8 --target sdk_apps_apps
ctest --test-dir build --output-on-failure -j1 -R '^sdk_apps_'
```

Each delegated test retains its own exact command in CTest's verbose output.
AMD results are recorded only after that command passes. NVIDIA results are
not inferred from AMD; an RTX reference run remains a separate matrix entry.

## Verified result

On the AMD test host (RX 7900 XT, gfx1100), the exact
PR source passed all **34/34 tests in 845.49 seconds**: 32 supported app
acceptance cases plus the source and skip-oracle checks. The run used
`HIP_VISIBLE_DEVICES=0`, `MAINSTREAM_VA_RENDER_DEVICE=128`, and the aggregate
`sdk_apps_apps` target. #808 is the sole unsupported catalog entry and is not
included in that pass count. No NVIDIA result is claimed.
