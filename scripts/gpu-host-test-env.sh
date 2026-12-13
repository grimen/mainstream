#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Provision the AMD GPU host for the tests that skip there for a missing
# library, service, display, option or asset. Idempotent; nothing is installed
# system-wide. Everything lands in the checkout (.venv, .cache/gpu-host-env) or in
# Docker images. scripts/gpu-host-test-run.sh starts the services and runs CTest.
#
# Usage (from the checkout, normal shell, not `nix develop`):
#   sh scripts/gpu-host-test-env.sh [--with-torch] [--with-savant] [--with-mv3dt]
#   sh scripts/gpu-host-test-env.sh --cmake-flags   # print the configure flags
#   sh scripts/gpu-host-test-env.sh --check         # report what is missing
#
# Profiles and disk (checkout filesystem + Docker root, checked before work):
#   base          ~3.5 GB  .venv (OpenCV, NumPy, kafka-python, ORT MIGraphX EP),
#                          redis-server, mosquitto, librabbitmq (source builds),
#                          Kafka, RabbitMQ, KServe-v2 and weston images, yolo11n,
#                          the pinned SSD parser checkout
#   --with-torch  +15 GB   ROCm PyTorch in .venv (+6.5 GB while downloading);
#                          pyservicemaker pipeline1 / flow_appsrc / pipeline_appsrc
#   --with-savant +2 GB    implies --with-torch and reuses that torch;
#                          tests/apps/savant_compat/setup_savant.sh and
#                          -DSAVANT_COMPAT_ENABLE_AMD=ON; savant_*_amd
#   --with-mv3dt  +0.6 GB  OpenCV 5.1.0 (videoio) when pkg-config has no opencv5,
#                          Kafka 3.9.1 tarball and a JRE 17 at the paths
#                          tests/apps/tracker_3d_multi_view/run_amd_acceptance.sh names
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
STATE="$ROOT/.cache/gpu-host-env"
PREFIX="$STATE/prefix"
SRC="$STATE/src"
VENV="$ROOT/.venv"
PY_APPS="$ROOT/examples/nvidia/deepstream_python_apps"
SSD_SHA=6fdeefb7128435873f7794d2242ed48a1471ad7e
SSD_TREE="$STATE/deepstream_python_apps_ssd"
ORT_VERSION=1.27.1
TORCH_INDEX=https://download.pytorch.org/whl/rocm7.0

KAFKA_IMAGE=apache/kafka:3.9.1
RABBITMQ_IMAGE=rabbitmq:4.1-alpine
# nvinferserver_triton only checks KServe v2 /v2/health/ready. MLServer serves
# that protocol in 1.6 GB; set TRITON_IMAGE to a tritonserver image (~19 GB) to
# use Triton itself.
KSERVE_IMAGE=${TRITON_IMAGE:-seldonio/mlserver:1.7.1-slim}
WESTON_IMAGE=mainstream-weston:local

REDIS_URL=https://download.redis.io/releases/redis-7.2.7.tar.gz
REDIS_SHA=72c081e3b8cfae7144273d26d76736f08319000af46c01515cad5d29765cead5
MOSQ_URL=https://mosquitto.org/files/source/mosquitto-2.0.22.tar.gz
MOSQ_SHA=2f752589ef7db40260b633fbdb536e9a04b446a315138d64a7ff3c14e2de6b68
RMQC_URL=https://github.com/alanxz/rabbitmq-c/archive/refs/tags/v0.15.0.tar.gz
RMQC_SHA=7b652df52c0de4d19ca36c798ed81378cba7a03a0f0c5d498881ae2d79b241c2
OPENCV_URL=https://github.com/opencv/opencv/archive/refs/tags/5.1.0.tar.gz
OPENCV_SHA=638c1dae7e37e45afea21aa217dc667ad7cf57acc66cdf652c074f1e0e5ad6d2
KAFKA_TGZ_URL=https://archive.apache.org/dist/kafka/3.9.1/kafka_2.13-3.9.1.tgz
KAFKA_TGZ_SHA=dd4399816e678946cab76e3bd1686103555e69bc8f2ab8686cda71aa15bc31a3
JRE_URL=https://github.com/adoptium/temurin17-binaries/releases/download/jdk-17.0.20.1%2B1/OpenJDK17U-jre_x64_linux_hotspot_17.0.20.1_1.tar.gz
# Paths tests/apps/tracker_3d_multi_view/run_amd_acceptance.sh hard-codes.
MV3DT_KAFKA_DIR=/tmp/tracker_3d_multi_view-kafka
MV3DT_JRE_DIR=/home/jonas/.local/share/jdk-17.0.20.1+1-jre

WITH_TORCH=0
WITH_SAVANT=0
WITH_MV3DT=0
MODE=setup
for arg in "$@"; do
    case "$arg" in
        --with-torch) WITH_TORCH=1 ;;
        --with-savant) WITH_SAVANT=1 WITH_TORCH=1 ;;
        --with-mv3dt) WITH_MV3DT=1 ;;
        --check) MODE=check ;;
        --cmake-flags) MODE=flags ;;
        -h | --help)
            sed -n '2,28p' "$0"
            exit 0
            ;;
        *)
            echo "unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done

log() { printf '== %s\n' "$*"; }
die() {
    printf 'gpu-host-test-env: %s\n' "$*" >&2
    exit 1
}

cmake_flags() {
    flags="-DPython3_EXECUTABLE=$VENV/bin/python -DMASKTRACKER_ENABLE_AMD=ON"
    flags="$flags -DPARALLEL_INFERENCE_ENABLE_AMD=ON -DOPTICAL_FLOW_ENABLE_AMD=ON"
    flags="$flags -DIPC_SUPER_RESOLUTION_ENABLE_AMD=ON -DBODYPOSE_3D_ENABLE_AMD=ON"
    flags="$flags -DACTION_RECOGNITION_3D_ENABLE_AMD=ON -DLIDAR_INFERENCE_ENABLE_AMD=ON"
    flags="$flags -DTRACKER_3D_ENABLE_AMD=ON"
    [ "$WITH_MV3DT" = 1 ] && flags="$flags -DTRACKER_3D_MULTI_VIEW_ENABLE_AMD=ON"
    [ "$WITH_SAVANT" = 1 ] && flags="$flags -DSAVANT_COMPAT_ENABLE_AMD=ON"
    echo "$flags"
}

# Profiles stick: a later call (or --cmake-flags) keeps what an earlier setup installed.
if [ -f "$STATE/env.sh" ]; then
    # shellcheck disable=SC1091
    installed=$(. "$STATE/env.sh" && echo "${GPU_HOST_WITH_TORCH:-0}${GPU_HOST_WITH_SAVANT:-0}${GPU_HOST_WITH_MV3DT:-0}")
    case "$installed" in 1??) WITH_TORCH=1 ;; esac
    case "$installed" in ?1?) WITH_SAVANT=1 WITH_TORCH=1 ;; esac
    case "$installed" in ??1) WITH_MV3DT=1 ;; esac
fi

if [ "$MODE" = flags ]; then
    echo "PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig:$PREFIX/lib64/pkgconfig:/usr/lib/pkgconfig:/usr/share/pkgconfig"
    cmake_flags
    exit 0
fi

# ---- disk budget ------------------------------------------------------------
free_gb() { df -Pk "$1" | awk 'NR == 2 { printf "%d", $4 / 1048576 }'; }
# Peak GB still to be written, plus a 5 GB floor left free. Profiles already
# installed (base done, torch importable) count zero, so adding a profile to
# an existing install is still checked.
need=5
[ -f "$STATE/done" ] || need=$((need + 4))
if [ "$WITH_TORCH" = 1 ] && ! "$VENV/bin/python" -c 'import torch, torchvision' >/dev/null 2>&1; then
    need=$((need + 22))
fi
[ "$WITH_SAVANT" = 1 ] && need=$((need + 3))
[ "$WITH_MV3DT" = 1 ] && need=$((need + 1))
docker_root=$(docker info -f '{{.DockerRootDir}}' 2>/dev/null || echo /var/lib/docker)
have=$(free_gb "$ROOT")
if [ "$MODE" = setup ]; then
    log "disk: need ~${need} GB free (peak), checkout filesystem has ${have} GB"
    [ "$have" -ge "$need" ] ||
        die "not enough disk: ${have} GB < ${need} GB; drop --with-torch/--with-savant"
    if [ -d "$docker_root" ] && [ "$(df -P "$docker_root" | awk 'NR==2{print $1}')" != "$(df -P "$ROOT" | awk 'NR==2{print $1}')" ]; then
        dhave=$(free_gb "$docker_root")
        [ "$dhave" -ge 4 ] || die "Docker root $docker_root has ${dhave} GB; images need ~4 GB"
    fi
fi

missing=0
check() {
    if eval "$2" >/dev/null 2>&1; then
        printf 'ok       %s\n' "$1"
    else
        printf 'MISSING  %s\n' "$1"
        missing=1
    fi
}

fetch() { # url sha256 dest
    if [ -f "$3" ] && echo "$2  $3" | sha256sum -c - >/dev/null 2>&1; then
        return
    fi
    curl -fL --retry 3 -o "$3.part" "$1"
    echo "$2  $3.part" | sha256sum -c - >/dev/null || die "sha256 mismatch: $1"
    mv "$3.part" "$3"
}

# ---- Python (skills/deepstream-python-apps) -------------------------------------
setup_python() {
    if [ ! -x "$VENV/bin/python" ]; then
        log ".venv: skills/deepstream-python-apps/scripts/setup-python.sh"
        sh "$ROOT/skills/deepstream-python-apps/scripts/setup-python.sh"
    fi
    log ".venv: NumPy, kafka-python, onnxruntime-migraphx $ORT_VERSION"
    if command -v uv >/dev/null 2>&1; then
        uv pip install --python "$VENV/bin/python" numpy kafka-python \
            opencv-python-headless "onnxruntime-migraphx==$ORT_VERSION"
    else
        "$VENV/bin/python" -m pip install --no-cache-dir numpy kafka-python \
            opencv-python-headless "onnxruntime-migraphx==$ORT_VERSION"
    fi
}

setup_torch() {
    if "$VENV/bin/python" -c 'import torch, torchvision' >/dev/null 2>&1; then
        return
    fi
    log ".venv: ROCm PyTorch from $TORCH_INDEX (~15 GB installed)"
    mkdir -p "$STATE/tmp"
    if command -v uv >/dev/null 2>&1; then
        TMPDIR="$STATE/tmp" uv pip install --no-cache --python "$VENV/bin/python" \
            torch torchvision --index-url "$TORCH_INDEX"
    else
        TMPDIR="$STATE/tmp" "$VENV/bin/python" -m pip install --no-cache-dir torch torchvision \
            --index-url "$TORCH_INDEX"
    fi
    rm -rf "$STATE/tmp"
}

# torch bundles its own ROCm. Native plugins in the same process must load the
# same libamdhip64 (tests/apps/savant_compat/setup_savant.sh, same aliases).
torch_runtime_aliases() {
    mkdir -p "$STATE/rocm-runtime"
    "$VENV/bin/python" - "$STATE/rocm-runtime" <<'PY'
import sys
from pathlib import Path
import torch

source = Path(torch.__file__).parent / "lib"
target = Path(sys.argv[1])
for alias, library in (
    ("libamdhip64.so.7", "libamdhip64.so"),
    ("libhsa-runtime64.so.1", "libhsa-runtime64.so"),
):
    link = target / alias
    link.unlink(missing_ok=True)
    link.symlink_to(source / library)
PY
}

# ---- pinned upstream Python apps ----------------------------------------------------
setup_python_apps() {
    log "submodule examples/nvidia/deepstream_python_apps"
    git -C "$ROOT" submodule update --init examples/nvidia/deepstream_python_apps
    if [ ! -d "$SSD_TREE/apps/deepstream-ssd-parser" ]; then
        log "SSD parser checkout at $SSD_SHA"
        git -C "$PY_APPS" worktree add --detach "$SSD_TREE" "$SSD_SHA"
    fi
}

# ---- source builds into $PREFIX ------------------------------------------------------
build_redis() {
    [ -x "$PREFIX/bin/redis-server" ] && return
    log "redis-server 7.2.7 -> $PREFIX/bin"
    fetch "$REDIS_URL" "$REDIS_SHA" "$SRC/redis.tar.gz"
    rm -rf "$SRC/redis" && mkdir -p "$SRC/redis"
    tar -xzf "$SRC/redis.tar.gz" -C "$SRC/redis" --strip-components 1
    make -C "$SRC/redis" -j"$(nproc)" MALLOC=libc BUILD_TLS=no >/dev/null
    make -C "$SRC/redis" PREFIX="$PREFIX" install >/dev/null
}

build_mosquitto() {
    [ -x "$PREFIX/sbin/mosquitto" ] && [ -f "$PREFIX/lib/pkgconfig/libmosquitto.pc" ] && return
    log "mosquitto 2.0.22 (broker, mosquitto_passwd, libmosquitto) -> $PREFIX"
    fetch "$MOSQ_URL" "$MOSQ_SHA" "$SRC/mosquitto.tar.gz"
    rm -rf "$SRC/mosquitto" && mkdir -p "$SRC/mosquitto"
    tar -xzf "$SRC/mosquitto.tar.gz" -C "$SRC/mosquitto" --strip-components 1
    # OpenSSL 4 makes ASN1_OCTET_STRING opaque; 2.0.22 still reads ->length.
    sed -i 's/nval->d\.iPAddress->length/ASN1_STRING_length(nval->d.iPAddress)/g' \
        "$SRC/mosquitto/lib/tls_mosq.c"
    cmake -S "$SRC/mosquitto" -B "$SRC/mosquitto/build" -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_BUILD_TYPE=Release -DDOCUMENTATION=OFF \
        -DWITH_CJSON=OFF -DWITH_STATIC_LIBRARIES=OFF -DWITH_SRV=OFF -DWITH_WEBSOCKETS=OFF \
        -DCMAKE_INSTALL_RPATH="$PREFIX/lib" >/dev/null
    cmake --build "$SRC/mosquitto/build" -j"$(nproc)" >/dev/null
    cmake --install "$SRC/mosquitto/build" >/dev/null
}

build_rabbitmq_c() {
    [ -f "$PREFIX/lib/pkgconfig/librabbitmq.pc" ] && return
    log "rabbitmq-c 0.15.0 (librabbitmq) -> $PREFIX"
    fetch "$RMQC_URL" "$RMQC_SHA" "$SRC/rabbitmq-c.tar.gz"
    rm -rf "$SRC/rabbitmq-c" && mkdir -p "$SRC/rabbitmq-c"
    tar -xzf "$SRC/rabbitmq-c.tar.gz" -C "$SRC/rabbitmq-c" --strip-components 1
    cmake -S "$SRC/rabbitmq-c" -B "$SRC/rabbitmq-c/build" -DCMAKE_INSTALL_PREFIX="$PREFIX" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_BUILD_TYPE=Release -DBUILD_EXAMPLES=OFF \
        -DBUILD_TOOLS=OFF -DBUILD_TESTING=OFF -DBUILD_STATIC_LIBS=OFF >/dev/null
    cmake --build "$SRC/rabbitmq-c/build" -j"$(nproc)" >/dev/null
    cmake --install "$SRC/rabbitmq-c/build" >/dev/null
}

build_opencv5() {
    pkg-config --exists opencv5 && return
    [ -f "$PREFIX/lib/pkgconfig/opencv5.pc" ] && return
    log "OpenCV 5.1.0 core/imgproc/imgcodecs/videoio -> $PREFIX (~10 min)"
    fetch "$OPENCV_URL" "$OPENCV_SHA" "$SRC/opencv.tar.gz"
    rm -rf "$SRC/opencv" && mkdir -p "$SRC/opencv"
    tar -xzf "$SRC/opencv.tar.gz" -C "$SRC/opencv" --strip-components 1
    cmake -S "$SRC/opencv" -B "$SRC/opencv/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_LIST=core,imgproc,imgcodecs,videoio -DOPENCV_GENERATE_PKGCONFIG=ON \
        -DWITH_FFMPEG=ON -DWITH_GSTREAMER=ON -DWITH_CUDA=OFF -DWITH_OPENCL=OFF \
        -DBUILD_TESTS=OFF -DBUILD_PERF_TESTS=OFF -DBUILD_opencv_python3=OFF \
        -DBUILD_JAVA=OFF -DBUILD_opencv_apps=OFF >/dev/null
    cmake --build "$SRC/opencv/build" >/dev/null
    cmake --install "$SRC/opencv/build" >/dev/null
    rm -rf "$SRC/opencv"
}

setup_mv3dt() {
    build_opencv5
    if [ ! -x "$MV3DT_KAFKA_DIR/kafka_2.13-3.9.1/bin/kafka-server-start.sh" ]; then
        log "Kafka 3.9.1 tarball -> $MV3DT_KAFKA_DIR"
        mkdir -p "$MV3DT_KAFKA_DIR"
        fetch "$KAFKA_TGZ_URL" "$KAFKA_TGZ_SHA" "$SRC/kafka.tgz"
        tar -xzf "$SRC/kafka.tgz" -C "$MV3DT_KAFKA_DIR"
    fi
    if [ ! -x "$MV3DT_JRE_DIR/bin/java" ]; then
        log "Temurin JRE 17.0.20.1+1 -> $MV3DT_JRE_DIR"
        mkdir -p "$(dirname "$MV3DT_JRE_DIR")"
        curl -fL --retry 3 "$JRE_URL" | tar -xz -C "$(dirname "$MV3DT_JRE_DIR")"
        [ -x "$MV3DT_JRE_DIR/bin/java" ] || die "JRE did not unpack to $MV3DT_JRE_DIR"
    fi
}

# ---- Docker services ----------------------------------------------------------------
setup_images() {
    command -v docker >/dev/null || die "docker is required for the broker/KServe/weston services"
    for image in "$KAFKA_IMAGE" "$RABBITMQ_IMAGE" "$KSERVE_IMAGE"; do
        docker image inspect "$image" >/dev/null 2>&1 || {
            log "docker pull $image"
            docker pull -q "$image" >/dev/null
        }
    done
    if ! docker image inspect "$WESTON_IMAGE" >/dev/null 2>&1; then
        log "docker build $WESTON_IMAGE (headless weston, ~590 MB)"
        mkdir -p "$STATE/weston-image"
        printf 'FROM debian:trixie-slim\nRUN apt-get update && apt-get install -y --no-install-recommends weston && rm -rf /var/lib/apt/lists/*\n' \
            >"$STATE/weston-image/Dockerfile"
        docker build -q -t "$WESTON_IMAGE" "$STATE/weston-image" >/dev/null
    fi
}

# ---- assets -------------------------------------------------------------------------
setup_models() {
    if sh "$ROOT/scripts/fetch-models.sh" --check --only yolo11n 2>/dev/null |
        grep -q '^OK *yolo11n.onnx'; then
        return
    fi
    cached="$HOME/Dev/mainstream/.cache/models-gpuverify/yolo11n.onnx"
    if [ -f "$cached" ]; then
        mkdir -p "$ROOT/tests/models"
        cp "$cached" "$ROOT/tests/models/yolo11n.onnx"
    fi
    sh "$ROOT/scripts/fetch-models.sh" --only yolo11n
}

write_env() {
    py=$("$VENV/bin/python" -c 'import sysconfig; print(sysconfig.get_path("purelib"))')
    ort=$(find "$py/onnxruntime/capi" -name "libonnxruntime.so.1.*" 2>/dev/null | head -1)
    cat >"$STATE/env.sh" <<EOF
# Written by scripts/gpu-host-test-env.sh; sourced by scripts/gpu-host-test-run.sh.
GPU_HOST_PREFIX='$PREFIX'
GPU_HOST_WITH_TORCH=$WITH_TORCH
GPU_HOST_WITH_SAVANT=$WITH_SAVANT
GPU_HOST_WITH_MV3DT=$WITH_MV3DT
GPU_HOST_KAFKA_IMAGE='$KAFKA_IMAGE'
GPU_HOST_RABBITMQ_IMAGE='$RABBITMQ_IMAGE'
GPU_HOST_KSERVE_IMAGE='$KSERVE_IMAGE'
GPU_HOST_WESTON_IMAGE='$WESTON_IMAGE'
GPU_HOST_ROCM_RUNTIME='$STATE/rocm-runtime'
DEEPSTREAM_PYTHON_APPS='$PY_APPS'
DEEPSTREAM_PYTHON_APPS_SSD='$SSD_TREE'
MAINSTREAM_ORT_LIB='$ort'
REDIS_SERVER='$PREFIX/bin/redis-server'
MOSQUITTO='$PREFIX/sbin/mosquitto'
EOF
}

do_check() {
    check ".venv python with gi" "'$VENV/bin/python' -c 'import gi'"
    check ".venv cv2 numpy kafka" "'$VENV/bin/python' -c 'import cv2, numpy, kafka'"
    check "onnxruntime-migraphx" "'$VENV/bin/python' -c 'import onnxruntime as o; assert \"MIGraphXExecutionProvider\" in o.get_available_providers()'"
    [ "$WITH_TORCH" = 1 ] && check "torch torchvision" "'$VENV/bin/python' -c 'import torch, torchvision'"
    check "pinned python apps" "test -f '$PY_APPS/apps/deepstream-test1/deepstream_test_1.py'"
    check "SSD parser checkout" "test -d '$SSD_TREE/apps/deepstream-ssd-parser'"
    check "redis-server" "test -x '$PREFIX/bin/redis-server'"
    check "mosquitto + libmosquitto" "test -x '$PREFIX/sbin/mosquitto' && test -f '$PREFIX/lib/pkgconfig/libmosquitto.pc'"
    check "librabbitmq" "test -f '$PREFIX/lib/pkgconfig/librabbitmq.pc'"
    for image in "$KAFKA_IMAGE" "$RABBITMQ_IMAGE" "$KSERVE_IMAGE" "$WESTON_IMAGE"; do
        check "image $image" "docker image inspect '$image'"
    done
    check "yolo11n.onnx" "test -f '$ROOT/tests/models/yolo11n.onnx' || test -f '$ROOT/docs/research/inference/models/yolo11n.onnx'"
    if grep -qil loopback /sys/devices/virtual/video4linux/*/name 2>/dev/null; then
        echo "ok       v4l2loopback (deepstream-test1-usbcam)"
    else
        echo "optional v4l2loopback absent: deepstream-test1-usbcam skips (needs root modprobe)"
    fi
    if [ "$WITH_MV3DT" = 1 ]; then
        check "opencv5" "PKG_CONFIG_PATH='$PREFIX/lib/pkgconfig' pkg-config --exists opencv5"
        check "MV3DT Kafka tarball" "test -x '$MV3DT_KAFKA_DIR/kafka_2.13-3.9.1/bin/kafka-server-start.sh'"
        check "MV3DT JRE" "test -x '$MV3DT_JRE_DIR/bin/java'"
    fi
    [ "$WITH_SAVANT" = 1 ] && check "savant_rs" "'$VENV/bin/python' -c 'import savant, savant_rs'"
    return "$missing"
}

if [ "$MODE" = check ]; then
    do_check
    exit $?
fi

mkdir -p "$STATE" "$PREFIX" "$SRC"
setup_python
setup_python_apps
build_redis
build_mosquitto
build_rabbitmq_c
setup_images
setup_models
# Savant shares the --with-torch install: setup_torch first, and
# setup_savant.sh keeps a torch that .venv already has.
[ "$WITH_TORCH" = 1 ] && setup_torch
if [ "$WITH_SAVANT" = 1 ]; then
    log "tests/apps/savant_compat/setup_savant.sh"
    git -C "$ROOT" submodule update --init examples/savant
    mkdir -p "$STATE/tmp"
    PIP_NO_CACHE_DIR=1 TMPDIR="$STATE/tmp" sh "$ROOT/tests/apps/savant_compat/setup_savant.sh"
    rm -rf "$STATE/tmp"
fi
[ "$WITH_TORCH" = 1 ] && torch_runtime_aliases
[ "$WITH_MV3DT" = 1 ] && setup_mv3dt
write_env
rm -rf "$SRC"/*/build
touch "$STATE/done"
do_check || true
log "disk now: $(free_gb "$ROOT") GB free. Configure with:"
# Ninja: the pinned tracker artifacts are Ninja builds; a Makefiles build of the
# same sources links different bytes. A private registry: a stale ~/.cache/gstreamer-1.0 registry hides plugins
# (h264parse) from the configure-time gst-inspect checks.
echo "  env GST_REGISTRY=$STATE/run/gst-registry.bin \\"
echo "    PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig:/usr/lib/pkgconfig:/usr/share/pkgconfig \\"
echo "    cmake -G Ninja -B build/host -S src -DCMAKE_BUILD_TYPE=Release $(cmake_flags)"
