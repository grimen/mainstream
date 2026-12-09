# Savant sample application conformance

Issues: #911 and #890–#904, #912–#917, #919–#939, under example-conformance
epic #803. The catalog contains all 42 child issues.

## Canonical source

- Repository: https://github.com/grimen/Savant
- Branch: `mainstream/amd`
- Revision: `e8baaeb358996420f830eacb72ad66ab9f344719`
- Submodule: `examples/savant`

```sh
git submodule update --init examples/savant
```

The acceptance harness does not modify application YAML or Python files. The fork
contains framework compatibility fixes, per-crop batch sizes, FP32 LPD/OCRNet
configurations, an OCR crop inset, and gallery completion handling required for
correct ROCm inference. Mainstream supplies the plugins and portable bindings;
there are no per-test CUDA/TensorRT substitutes, `LD_PRELOAD` hooks, or process
hooks. `tests/apps/savant_compat/test_source_contract.py` verifies the exact pin,
clean checkout, complete issue catalog, launcher, and concrete oracle for every
application. The 300-frame `shuffle_dance` fixture preserves the canonical
media's fade-in and subsequent people; the initial 60-frame excerpt was mostly
black and could not satisfy person-model oracles. Scene-change acceptance uses
the canonical camera-rotation clip transcoded to H.264 for Savant ingest.
Completion waits for the catalog's required objects, attributes, dimensions,
and controls, not merely a frame count. Configured image dimensions are checked
by decoding the actual JPEG artifacts. The harness then closes the sink
gracefully and validates the flushed per-source metadata, including auxiliary
streams whose custom EOS does not flush the host JPEG encoder and parser.

## Acceptance bar

Every supported application must produce its named output on the AMD RX 7900 XT:
real metadata, decoded images/video, independent adapter responses, or service
output as appropriate. EOS alone, stale artifacts, empty files, failed modules,
and SKIP are not PASS. Multi-source applications must produce every configured
source independently. Video artifacts are decoded with `ffprobe`. The metadata
merge sample must pass its own independent IoU sink. Unsupported entries are
not registered as skipped tests and are not counted as passes.

The Kinesis sample uses a local Kinesis Video Streams simulator with real
CreateStream/DescribeStream/GetDataEndpoint, chunked PutMedia, fragment ACKs,
and GetMedia. The stock exporter/importer and MongoDB metadata path run without
AWS credentials; no Kinesis Data Streams simulator is involved.
- **#917 NanoSAM:** unsupported because the canonical mask decoder requires a
  TensorRT engine through Torch-TensorRT; Mainstream has no HIP implementation
  of that decoder.
- **NVIDIA:** unsupported and unverified. Mainstream has no NVIDIA backend;
  having an RTX card elsewhere does not provide an NVIDIA inference/video
  backend for this runtime.

The USB sample uses the host's physical Logitech BRIO MJPEG camera. RTSP samples
use local MediaMTX instances and Savant's actual RTSP adapters. Etcd, Kafka,
KeyDB, Telegraf, OpenTelemetry, router, and metadata-merge services run locally.
Rootless Podman is installed in the user account; the system Docker socket is
not required. Proot maps service hostnames and the face ReID `/index` volume
without hiding `/dev/kfd`. The output-converter module instead uses the direct
local-etcd override because `proot` syscall interception intermittently blocks
its GPU work.

## Commands

```sh
sh tests/apps/savant_compat/setup_savant.sh
export PATH="$HOME/.local/bin:/opt/rocm/bin:/usr/local/bin:/usr/bin:/bin"
export CPATH=/opt/rocm/include
export LIBRARY_PATH=/opt/rocm/lib
export LD_LIBRARY_PATH=/opt/rocm/lib
cmake -B build -S src -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
  -DPython3_EXECUTABLE="$PWD/.venv/bin/python" -DSAVANT_COMPAT_ENABLE_AMD=ON
cmake --build build --target savant_compat_apps -j8
ctest --test-dir build --output-on-failure -j1 -R '^savant_compat_'
```

The setup pins OpenCV, CuPy, and PyTorch to ROCm 7.0 and creates build-local
SONAME aliases in `build/rocm-runtime`. Native plugins and Python frameworks
must share that runtime; loading the host's ROCm 7.2 libraries alongside the
wheel's ROCm 7.0 libraries breaks HIP initialization. Panoptic inference runs
on the RX 7900 XT with software video decoding because the wheel's bundled
`libdrm_amdgpu` does not satisfy the host VA driver's newer symbols. Keep
application runs serial (`ctest -j1`), especially during first-use MIGraphX
compilation. Do not launch a second compiler against the same model cache.
Harness children receive `SIGTERM` if the acceptance parent dies, preventing
orphaned compilers after an outer SSH timeout.

Run one application with logs and retained evidence:

```sh
env -i HOME="$HOME" PATH="$PATH" LD_LIBRARY_PATH=/opt/rocm/lib \
  .venv/bin/python tests/apps/savant_compat/run_acceptance.py \
  --variant area_object_counting --build build --keep
```

## Current result on 2026-11-16

**41 of 42 cataloged samples have functional AMD evidence.** Kinesis (#894) and
multiple GigE (#915) are now supported and verified. NanoSAM (#917) is the only
unsupported application; its TensorRT/Torch-TensorRT decoder requirement is described
above. No unsupported entry is counted as a pass.

## Kinesis local-KVS result on 2026-11-16

`kvs_local_kvs_local` and the `kvs_local_frame_buffer` native regression passed.
Two consecutive full stock-app runs passed with real media and Mongo metadata,
no allocator failures, and clean stream shutdown. The producer wrapper exposes
`CONTROL_PLANE_URI`; `FrameBuffer::clear()` relies on the `VideoFrame` destructor
to release frame data once. The exact local SDK and adapter build commands follow.

### Local Kinesis setup

```sh
export KVS_SDK_BASE_DIR=$HOME/mainstream-kvs-sdk
export KVS_DEPS_DIR=$HOME/mainstream-kvs-deps
mkdir -p "$KVS_DEPS_DIR"
curl -fL "$(pacman -Sp log4cplus)" -o /tmp/log4cplus.pkg.tar.zst
tar -xf /tmp/log4cplus.pkg.tar.zst -C "$KVS_DEPS_DIR"
git clone --depth 1 --branch v3.4.1 \
  https://github.com/awslabs/amazon-kinesis-video-streams-producer-sdk-cpp.git \
  "$KVS_SDK_BASE_DIR"
cmake -S "$KVS_SDK_BASE_DIR" -B "$KVS_SDK_BASE_DIR/build" \
  -DBUILD_GSTREAMER_PLUGIN=OFF -DBUILD_DEPENDENCIES=OFF -DBUILD_JNI=OFF \
  -DCMAKE_INSTALL_PREFIX="$KVS_SDK_BASE_DIR/dist" \
  -DCMAKE_PREFIX_PATH="$KVS_DEPS_DIR/usr" \
  -DCMAKE_INCLUDE_PATH="$KVS_DEPS_DIR/usr/include" \
  -DCMAKE_LIBRARY_PATH="$KVS_DEPS_DIR/usr/lib" \
  "-DCMAKE_C_FLAGS=-D_GNU_SOURCE -Wno-error=int-conversion -Wno-error=incompatible-pointer-types" \
  -DCMAKE_CXX_FLAGS=-D_GNU_SOURCE
cmake --build "$KVS_SDK_BASE_DIR/build" -j2
cmake --install "$KVS_SDK_BASE_DIR/build"
```

The SDK's dependent shared libraries were copied from its build tree into `dist/lib`, matching Savant's Dockerfile. Savant's real `pykvssdk` wheel was built with `CPATH="$KVS_DEPS_DIR/usr/include"`, `LIBRARY_PATH="$KVS_SDK_BASE_DIR/dist/lib:$KVS_DEPS_DIR/usr/lib"`, and `-DKVS_SDK_BASE_DIR="$KVS_SDK_BASE_DIR"`. The consumer checkout is pinned at `c97c13029163fe83b6904b5a594d6d7f697bdcb8`; its code is added directly to `PYTHONPATH`. The Savant venv has `pymongo~=4.6.3`, current PyAV, imageio, and the wrapper's declared build requirements.

`SAVANT_VENV` is the Savant virtualenv used for the #911 acceptance. Register the focused tests with `PKG_CONFIG_PATH="$KVS_DEPS_DIR/usr/lib/pkgconfig"` and the two variables above, then run:

```sh
cmake -B build -S src -DSAVANT_COMPAT_ENABLE_AMD=ON \
  -DPython3_EXECUTABLE="$SAVANT_VENV/bin/python"
cmake --build build --target kvs_local_frame_buffer savant_compat_apps -j2
ctest --test-dir build --output-on-failure -R '^kvs_local_'
"$SAVANT_VENV/bin/python" \
  tests/apps/savant_compat/run_acceptance.py --variant aws_kinesis --build build --keep
```

## Multiple GigE fake-camera result on 2026-11-16

`multiple_gige` passed on the RX 7900 XT with the canonical application and stock
GigE source adapters. Sequential Aravis fake cameras provided unambiguous raw
RGBA and HEVC inputs; each adapter selected its expected camera serial. MediaMTX
and Always-On-RTSP published independent `gige-raw` and `gige-encoded` outputs,
and `ffprobe`/`ffmpeg` verified 1280×720 H.264 and decoded eight frames from each.
Every decoded camera image differed substantially from its pre-input stub (mean
absolute channel difference about 143/255). The retained evidence is
`/tmp/savant_compat-multiple_gige-ml0xnvtk` on the AMD host.

## Historical serial result on 2026-11-14

Final serial acceptance passed 42 of 44 checks, followed by `ctest --rerun-failed`
for the remaining two. Intersection traffic metering and multi-RTSP then passed
in 55.89 s and 33.43 s respectively. No test was skipped. The 44 checks comprise
39 supported applications and five source/oracle/binding/interoperability tests.
At that time, the three unsupported applications above were not registered as
skipped tests; #915 subsequently passed as recorded above.

| Issue | Application | AMD result | Required evidence |
|---|---|---|---|
| #890 | age_gender_recognition | **PASS** | 243 frames, 36 faces with age/gender attributes and JPEG |
| #891 | animegan | **PASS** | 61 frames and 60 decoded frame pairs; transformed output differs from source (measured mean difference 126.4) |
| #892 | area_object_counting | **PASS** | 20 frames, 260 person objects, zone attributes and JPEG |
| #893 | auxiliary_streams | **PASS** | 227 flushed frames at 640×360, 856×480, and 1280×720 |
| #894 | aws_kinesis | **PASS** | Two local-KVS runs: 13/15 frames, 117/130 person objects, Mongo fragment metadata, play control, and decoded JPEG |
| #895 | buffer_adapter | **PASS** | 890 frames, lag/pass transitions, buffer statistics and decodable video |
| #896 | bypass_model | **PASS** | 93 frames across original and preprocessed streams |
| #897 | conditional_video_processing | **PASS** | 61 frames, 182 person objects, live off/on controls and JPEG |
| #898 | face_reid | **PASS** | All 12 gallery faces indexed; 225 frames, 233 faces, embeddings and ReID matches with distances near 1e-05 |
| #899 | file_processing | **PASS** | 396 person objects and decodable video |
| #900 | fisheye_line_crossing | **PASS** | 61 frames, 173 rotated person detections on canonical `lab1` source and JPEG |
| #901 | intersection_traffic_meter | **PASS** | 40 frames, 434 transport objects, entry counters and JPEG on canonical Leeds media |
| #902 | kafka_redis_adapter | **PASS** | 83 frames, 296 person detections through Kafka/Redis and JPEG |
| #903 | key_value_api | **PASS** | 301 frames, both API directions, decodable video |
| #904 | keypoint_detection | **PASS** | 201 frames, 187 keypoint-converter person objects and JPEG |
| #912 | license_plate_recognition | **PASS** | 32 frames, 1,086 objects, OCR attributes including `19A088` at 0.9885 confidence and JPEG output |
| #913 | meta_merge | **PASS** | Canonical independent sink: all 10 frames matched expected boxes by IoU |
| #914 | mjpeg_usb_cam | **PASS** | 12 frames and JPEG images from the physical Logitech BRIO `/dev/video0` |
| #915 | multiple_gige | **PASS** | Correct raw/HEVC selection; eight non-stub RTSP images decoded from each output |
| #916 | multiple_rtsp | **PASS** | 24 frames, 216 person detections across both RTSP source IDs and JPEG |
| #917 | nanosam | Unsupported | TensorRT-only mask decoder |
| #919 | opencv_cuda_bg_remover_mog2 | **PASS** | Real OpenCV/CuPy MOG2 output |
| #920 | original_resolution_processing | **PASS** | Independent 720p/1080p outputs and people |
| #921 | output_converter_metadata | **PASS** | 40 frames, 437 person objects from etcd-configured converter and JPEG |
| #922 | panoptic_driving_perception | **PASS** | 61 frames, 209 YOLOP car objects and scene-mask JPEG output |
| #923 | pass_through_processing | **PASS** | People and decodable pass-through video |
| #924 | peoplenet_detector | **PASS** | 70 person/face objects and tracking |
| #925 | pipeline_watchdog | **PASS** | Canonical watchdog restarted the stalled client; buffered delivery resumed |
| #926 | pygroup | **PASS** | Primary, horizontal, and vertical overlays |
| #927 | retina_rtsp_rtcp_sr | **PASS** | RTCP sender reports synchronize both sources; 502 composition frames and decodable video |
| #928 | router | **PASS** | 306 archived frames, decodable video and routed screenshot JPEG |
| #929 | rtdetr | **PASS** | 15 frames, 431 car/person detections and JPEG output |
| #930 | rtsp_cam_compatibility_test | **PASS** | Re-broadcast RTSP stream probes as H.264, 1280×720 |
| #931 | scene_change | **PASS** | 730 frames with `changed`, `distance` and ReID attributes; real rotation event and JPEG output |
| #932 | source_adapter_with_json_metadata | **PASS** | 16 frames, 17 person objects, JPEG output and IoU metrics up to 0.980 |
| #933 | source_shaper_sample | **PASS** | Custom source shape and JPEG |
| #934 | super_resolution | **PASS** | Original and 3840×1080 super-resolution streams, 60 decodable HEVC frames each |
| #935 | telemetry | **PASS** | OTLP spans including the intentional traced exception and Prometheus metrics |
| #936 | template | **PASS** | Person and face on the canonical test image |
| #937 | traffic_meter | **PASS** | 31 frames, 400 person objects, entry/exit counters and JPEG |
| #938 | uridecodebin | **PASS** | 61 URI-decoded frames and decodable video with source ID `video-source-1` |
| #939 | yolov11_seg | **PASS** | 221 frames, 146 person objects from CuPy mask conversion, decodable HEVC |
