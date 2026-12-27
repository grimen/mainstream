# Savant sample applications

This is the full acceptance suite. To try Savant on mainstream, start with the
one-command flagship demo instead: `just savant-setup && just savant-demo`
([`tools/savant_demo`](../../tools/savant_demo/README.md)). It needs no
PyTorch, Podman or service containers.

## Canonical source

- Repository: https://github.com/grimen/Savant
- Branch: `mainstream/amd`
- Revision: `bfc946e07fce053882528c641863a8614c0e6087`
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
clean checkout, complete catalog, launcher, and concrete oracle for every
application. The 300-frame `shuffle_dance` fixture preserves the canonical
media's fade-in and subsequent people; the initial 60-frame excerpt was mostly
black and could not satisfy person-model oracles. Scene-change acceptance uses
the canonical camera-rotation clip transcoded to H.264 for Savant ingest.
License plate recognition verifies the canonical clip's digest and converts its
first 60 frames from 10-bit HEVC to 8-bit H.264 for the native decoder path.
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

NanoSAM is marked unsupported in the catalog: its canonical mask decoder
requires a TensorRT engine through Torch-TensorRT, and Mainstream has no HIP
implementation of that decoder.

The `uridecodebin` sample encodes HEVC on the VCN. Savant first checks the
encoder with a one-frame session, and on the RX 7900 XT (Mesa 26.3.1) a VA encode
session begun after the process's last one was closed resets the VCN ring, with
stock GStreamer VA elements too. Mainstream's encoder keeps the last session open
until the next one has coded a frame, which avoids the reset.
[Hardware failure #1214](https://github.com/grimen/mainstream/issues/1214)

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
SONAME aliases in `build/rocm-runtime`. The panoptic sample loads the bundled
Torch HIP runtime for its module. MIGraphX samples use the host ROCm runtime.
Panoptic inference runs on the RX 7900 XT with software video decoding because
the wheel's bundled `libdrm_amdgpu` lacks symbols required by the host VA driver. Keep
application runs serial (`ctest -j1`), especially during first-use MIGraphX
compilation. Do not launch a second compiler against the same model cache.
Harness children receive `SIGTERM` if the acceptance parent dies. A manual
timeout can use `SIGINT` to let the harness unwind and stop its children.

Run one application with logs and retained evidence:

```sh
env -i HOME="$HOME" PATH="$PATH" LD_LIBRARY_PATH=/opt/rocm/lib \
  .venv/bin/python tests/apps/savant_compat/run_acceptance.py \
  --variant area_object_counting --build build --keep
```


## Local Kinesis setup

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

Copy the SDK's dependent shared libraries from its build tree into `dist/lib`, following Savant's Dockerfile. Set `KVS_CONSUMER_DIR` to the consumer checkout at `c97c13029163fe83b6904b5a594d6d7f697bdcb8`. The Savant requirements include PyAV, imageio, and pymongo. The profile builds the Savant wrapper when it finds the SDK and log4cplus headers. To build it separately, run `sh tests/apps/savant_compat/setup_kvs.sh` with the same SDK and dependency variables.

`SAVANT_VENV` is the Savant virtualenv used for the acceptance runs. Register the focused tests with `PKG_CONFIG_PATH="$KVS_DEPS_DIR/usr/lib/pkgconfig"` and the two variables above, then run:

```sh
cmake -B build -S src -DSAVANT_COMPAT_ENABLE_AMD=ON \
  -DPython3_EXECUTABLE="$SAVANT_VENV/bin/python"
cmake --build build --target kvs_local_frame_buffer savant_compat_apps -j2
ctest --test-dir build --output-on-failure -R '^kvs_local_'
"$SAVANT_VENV/bin/python" \
  tests/apps/savant_compat/run_acceptance.py --variant aws_kinesis --build build --keep
```
