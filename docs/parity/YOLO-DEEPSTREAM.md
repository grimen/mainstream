# NVIDIA yolo_deepstream conformance

Issues: #908 and #874, under the example-conformance epic #803.

## Canonical source

- Repository: https://github.com/NVIDIA-AI-IOT/yolo_deepstream
- Revision: `e9b75770ea58713d1cb3902d67c36e11acb888d7`
- Submodule: `examples/nvidia/yolo_deepstream`
- Application: `deepstream_yolo`, using its stock `deepstream-app` configuration and YOLOv4 custom parser

Initialize the source with:

```sh
git submodule update --init examples/nvidia/yolo_deepstream
```

The application tree is unmodified. The build compiles the upstream CPU parser
`nvdsparsebbox_Yolo.cpp` directly, without CUDA/TensorRT substitutes or process
hooks. On AMD, the application uses Mainstream's MIGraphX backend; the optional
upstream CUDA post-processing variant is not an AMD path.

## Functional oracle

The test supplies a pinned open ONNX model with the YOLOv4 parser's documented
`boxes` (`1x2x1x4`) and `scores` (`1x2x80`) outputs, plus the pinned 1080p H.264
sample, through temporary copies of the upstream configuration. Both outputs
depend on a reduction of the live input, so a missing inference input cannot
produce detections. Regenerate the small fixture with
`python3 tests/fixtures/yolo_deepstream/make_open_model.py`. The test runs
`deepstream-app -c deepstream_app_config_yolo.txt` and requires:

- a successful application exit;
- valid person or car KITTI detections in at least three frames;
- finite confidence values and non-empty bounding rectangles; and
- a rendered H.264 MP4 with at least three frames decoded by `ffprobe`.

EOS alone, a non-empty MP4 without decodable frames, and stale output from a
failed application all fail the test. Model and input SHA-256 values are in
`tests/fixtures/yolo_deepstream/manifest.json`.

## Commands

```sh
git submodule update --init examples/nvidia/yolo_deepstream examples/nvidia/deepstream_reference_apps
export CPATH="$PWD/src/libs/gstelements/nvinfer:/opt/rocm/include${CPATH:+:$CPATH}"
export LIBRARY_PATH="/opt/rocm/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cmake -B build -S src -DYOLO_DEEPSTREAM_ENABLE_AMD=ON -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm
cmake --build build
ctest --test-dir build --output-on-failure -j1 -R '^yolo_deepstream_'
```

The AMD acceptance requires ROCm, an AMD GPU as render device 0, `ffprobe`, and
the Mainstream GStreamer plugins from the same build. It runs serially with
`HIP_VISIBLE_DEVICES=0`. NVIDIA is currently unsupported because Mainstream has
no NVIDIA inference/video backend for this application; that is not a PASS or a
hardware SKIP.

## Results

On 2026-11-10, the full Mainstream build passed on the um890pro with ROCm 7.2
and an AMD Radeon RX 7900 XT. `yolo_deepstream_source`, `yolo_deepstream_oracle`, and
`yolo_deepstream_amd_acceptance` all passed through CTest. The direct acceptance run
produced 16 detections across all eight input frames, including person and car
objects, and `ffprobe` decoded all eight frames of the rendered MP4.
