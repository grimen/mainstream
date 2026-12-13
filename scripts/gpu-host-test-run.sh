#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Run the GPU-host tests that need provisioned software, services or a display,
# serially, under MAINSTREAM_REQUIRE_AMD=1, then tear the services down.
# Provision first: sh scripts/gpu-host-test-env.sh [--with-torch|--with-savant|--with-mv3dt]
#
# Usage: sh scripts/gpu-host-test-run.sh --build DIR [--keep-services] [-R REGEX]
# Exit status is non-zero if any test fails or any selected test is skipped.
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
STATE="$ROOT/.cache/gpu-host-env"
BUILD=
KEEP=0
ONLY=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --build) BUILD=$2; shift ;;
        --keep-services) KEEP=1 ;;
        -R) ONLY=$2; shift ;;
        -h | --help) sed -n '2,10p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done
[ -n "$BUILD" ] || { echo "--build DIR is required" >&2; exit 2; }
BUILD=$(CDPATH='' cd -- "$BUILD" && pwd)
# The acceptance manifests pin SHA-256 of Ninja-built tracker libraries
# (tests/tools/reproducible_pins builds with Ninja); Unix Makefiles links other bytes.
grep -q '^CMAKE_GENERATOR:INTERNAL=Ninja$' "$BUILD/CMakeCache.txt" ||
    { echo "$BUILD is not a Ninja build; configure with -G Ninja (see gpu-host-test-env.sh)" >&2; exit 2; }
[ -f "$STATE/env.sh" ] || { echo "run scripts/gpu-host-test-env.sh first" >&2; exit 2; }
# shellcheck disable=SC1091
. "$STATE/env.sh"
PREFIX=$GPU_HOST_PREFIX
RUN="$STATE/run"
LOGS="$STATE/logs/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$RUN" "$LOGS"

# The formerly skipped tests (#1189), with the AMD tests that replace the
# placeholders unregistered in AMD-enabled builds.
PYAPPS='deepstream_python_(test[1-4]|deepstream-.*|runtime_source_add_delete)'
BROKERS='nvmsgbroker_(kafka|redis|amqp|mqtt|azure)_live|nvmsgbroker_mqtt_api_live'
ACCEPT='ipc_super_resolution_amd_acceptance|bodypose_3d_amd_acceptance|action_recognition_3d_amd_acceptance|lidar_inference_amd_acceptance|triton_ensemble_acceptance|masktracker_(amd_)?acceptance|tracker_3d_(hardware|amd)_acceptance'
MAIN="^($PYAPPS|provider_migraphx_raw_hip_nodevice_(full|minimal)|nvinferserver_triton|nvinferserver_ort_ep_amd|pyds_lite_live_yolo|$BROKERS|nvunixfd_(dmabuf|surface)|pyds_ssd_parser|pyds_upstream_source_contract|$ACCEPT|pyservicemaker_sample_(pipeline_kafka|flow_sr_kafka|pipeline_sr_kafka)|tao_app_suite_.*|nvocdr_apps_nvocdr|tools_require_amd_gates)\$"
TORCH="^pyservicemaker_sample_(pipeline1|flow_appsrc|pipeline_appsrc)\$"
DISPLAY_TESTS='^nv3dsink_live$'
SAVANT='^savant_(parity|tracker)_amd$'
SAVANT_COMPAT='^(savant_compat_.*|savant_nvbufsurface_generator)$'
MV3DT='^tracker_3d_multi_view_(amd|hardware)_acceptance$'

log() { printf '== %s\n' "$*"; }

port_up() { timeout 1 bash -c "echo >/dev/tcp/127.0.0.1/$1" >/dev/null 2>&1; }
wait_port() {
    i=0
    until port_up "$1"; do
        i=$((i + 1))
        [ "$i" -lt "$2" ] || { echo "port $1 did not open" >&2; return 1; }
        sleep 1
    done
}

services_down() {
    docker rm -f ms1189-kafka ms1189-rabbitmq ms1189-kserve ms1189-weston >/dev/null 2>&1 || true
    if [ -f "$RUN/azure-mosquitto.pid" ]; then
        kill "$(cat "$RUN/azure-mosquitto.pid")" 2>/dev/null || true
        rm -f "$RUN/azure-mosquitto.pid"
    fi
}

services_up() {
    services_down
    for port in 9092 5672 8000 18883; do
        if port_up "$port"; then
            echo "port $port is already in use; stop that service first" >&2
            exit 2
        fi
    done
    log "Kafka 127.0.0.1:9092, RabbitMQ 127.0.0.1:5672, KServe v2 127.0.0.1:8000"
    docker run -d --rm --name ms1189-kafka -p 127.0.0.1:9092:9092 "$GPU_HOST_KAFKA_IMAGE" >/dev/null
    docker run -d --rm --name ms1189-rabbitmq -p 127.0.0.1:5672:5672 "$GPU_HOST_RABBITMQ_IMAGE" >/dev/null
    mkdir -p "$RUN/kserve-models"
    case "$GPU_HOST_KSERVE_IMAGE" in
        *tritonserver*)
            docker run -d --rm --name ms1189-kserve -p 127.0.0.1:8000:8000 \
                -v "$RUN/kserve-models:/models:ro" "$GPU_HOST_KSERVE_IMAGE" \
                tritonserver --model-repository=/models >/dev/null ;;
        *)
            docker run -d --rm --name ms1189-kserve -p 127.0.0.1:8000:8080 \
                -v "$RUN/kserve-models:/mnt/models:ro" "$GPU_HOST_KSERVE_IMAGE" \
                mlserver start /mnt/models >/dev/null ;;
    esac
    # Headless weston; the socket is shared through a 0700 directory.
    mkdir -p "$RUN/xdg" && chmod 700 "$RUN/xdg"
    rm -f "$RUN/xdg/wayland-ms1189" "$RUN/xdg/wayland-ms1189.lock"
    docker run -d --rm --name ms1189-weston --user "$(id -u):$(id -g)" \
        -e XDG_RUNTIME_DIR=/run/ms -v "$RUN/xdg:/run/ms" "$GPU_HOST_WESTON_IMAGE" \
        weston --backend=headless --renderer=pixman --socket=wayland-ms1189 --idle-time=0 >/dev/null
    # Azure IoT Hub has no emulator. The adapter's local-endpoint options
    # (azure-tls=0, azure-port, GatewayHostName) point it at a plain MQTT broker.
    printf 'listener 18883 127.0.0.1\nallow_anonymous true\npersistence false\n' >"$RUN/azure-mosquitto.conf"
    "$PREFIX/sbin/mosquitto" -c "$RUN/azure-mosquitto.conf" >"$RUN/azure-mosquitto.log" 2>&1 &
    echo $! >"$RUN/azure-mosquitto.pid"
    printf '[message-broker]\nazure-port=18883\nazure-tls=0\n' >"$RUN/cfg_azure.txt"
    wait_port 9092 90 && wait_port 5672 90 && wait_port 18883 20
    i=0
    until curl -fs -o /dev/null http://127.0.0.1:8000/v2/health/ready; do
        i=$((i + 1)); [ "$i" -lt 120 ] || { echo "KServe server not ready" >&2; exit 1; }; sleep 1
    done
    i=0
    until [ -S "$RUN/xdg/wayland-ms1189" ]; do
        i=$((i + 1)); [ "$i" -lt 30 ] || { echo "weston socket missing" >&2; exit 1; }; sleep 1
    done
}

[ "$KEEP" = 1 ] || trap services_down EXIT INT TERM

# TAO fixtures name build/host and /home/jonas/Dev/mainstream-474-amd.
if [ "$BUILD" != "$ROOT/build/host" ]; then
    if [ -e "$ROOT/build/host" ] && [ ! -L "$ROOT/build/host" ]; then
        echo "note: $ROOT/build/host exists and is not $BUILD; TAO tests use build/host" >&2
    else
        ln -sfn "$BUILD" "$ROOT/build/host"
    fi
fi
TAO_ROOT=/home/jonas/Dev/mainstream-474-amd
if [ ! -e "$TAO_ROOT" ]; then
    ln -s "$ROOT" "$TAO_ROOT"
elif [ "$(readlink -f "$TAO_ROOT")" != "$ROOT" ]; then
    echo "note: $TAO_ROOT is not this checkout; TAO configs read fixtures from it" >&2
fi

log "GPU check"
ls -l /dev/kfd /dev/dri/renderD128
rocminfo | grep -m1 -E 'gfx1100' >/dev/null || { echo "rocminfo: no gfx1100" >&2; exit 1; }

services_up

# Same private registry as the configure step, not ~/.cache/gstreamer-1.0.
export GST_REGISTRY="${GST_REGISTRY:-$RUN/gst-registry.bin}"
export MAINSTREAM_REQUIRE_AMD=1 MAINSTREAM_RUN_AMD_PYTHON_APPS=1
export DEEPSTREAM_PYTHON_APPS DEEPSTREAM_PYTHON_APPS_SSD REDIS_SERVER MOSQUITTO MAINSTREAM_ORT_LIB
export MAINSTREAM_REQUIRE_ORT_EP=1 TRITON_URL=http://127.0.0.1:8000
export TAO474_AMD_ACCEPT=1 TRITON_ENSEMBLE_ENABLE_GPU=1 UNIXFD_DMABUF_ENABLE_HARDWARE=1
export MAINSTREAM_AZURE_CONN_STR="HostName=mainstream-local.azure-devices.net;DeviceId=ms1189;SharedAccessKey=bWFpbnN0cmVhbS1sb2NhbC1rZXk=;GatewayHostName=127.0.0.1"
export MAINSTREAM_AZURE_CFG="$RUN/cfg_azure.txt"
# The pinned TAO and sample commands call python3; it must be the .venv one
# (OpenCV, NumPy, CuPy), not the host interpreter.
# setup_savant.sh puts git-lfs (the examples/savant checkout's lfs filter),
# podman and proot in ~/.local/bin.
export PATH="$ROOT/.venv/bin:$PREFIX/bin:$PREFIX/sbin:$PATH"
[ "$GPU_HOST_WITH_SAVANT" = 1 ] && PATH="$PATH:$HOME/.local/bin"
export LD_LIBRARY_PATH="/opt/rocm/lib:$PREFIX/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
unset HIP_VISIBLE_DEVICES DISPLAY WAYLAND_DISPLAY
for dev in /sys/devices/virtual/video4linux/*; do
    if [ -f "$dev/name" ] && grep -qi loopback "$dev/name"; then
        MAINSTREAM_V4L2LOOPBACK_DEVICE="/dev/$(basename "$dev")"
        export MAINSTREAM_V4L2LOOPBACK_DEVICE
        break
    fi
done

status=0
run_group() { # name regex [env...]
    name=$1 regex=$2
    shift 2
    [ -z "$ONLY" ] || regex="$ONLY"
    log "ctest $name: $regex"
    env "$@" ctest --test-dir "$BUILD" -j1 --output-on-failure -R "$regex" \
        --output-junit "$LOGS/$name.xml" 2>&1 | tee "$LOGS/$name.log" || true
    if grep -qE '\*\*\*(Failed|Skipped|Timeout|Exception)|Not Run|Errors while running' "$LOGS/$name.log" ||
        ! grep -q 'tests passed' "$LOGS/$name.log"; then
        status=1
    fi
}

run_group main "$MAIN"
run_group display "$DISPLAY_TESTS" XDG_RUNTIME_DIR="$RUN/xdg" WAYLAND_DISPLAY=wayland-ms1189
if [ "$GPU_HOST_WITH_TORCH" = 1 ]; then
    run_group torch "$TORCH" LD_LIBRARY_PATH="$GPU_HOST_ROCM_RUNTIME:$LD_LIBRARY_PATH"
fi
# The Savant detector runs on the host ROCm (MIGraphX). torch's bundled HIP in
# front of it breaks MIGraphX ("context is destroyed"), so no torch aliases here.
if [ "$GPU_HOST_WITH_SAVANT" = 1 ]; then
    run_group savant "$SAVANT" SAVANT_PARITY=1 SAVANT_CHECKOUT="$ROOT/examples/savant" \
        SAVANT_PYTHON="$ROOT/.venv/bin/python" SAVANT_ONNX="$ROOT/tests/models/yolo11n.onnx" \
        SAVANT_CLIP="$ROOT/tests/fixtures/savant_compat/media/road_traffic_60.mp4" SAVANT_GST_PYTHON="$HOME/.local/gst-python" \
        SAVANT_GST_META_LIB="$BUILD/savant"
fi
if [ "$GPU_HOST_WITH_MV3DT" = 1 ]; then
    # run_amd_acceptance.sh starts its own Kafka and refuses an open 9092.
    docker rm -f ms1189-kafka >/dev/null 2>&1 || true
    sleep 2
    run_group mv3dt "$MV3DT"
fi
if [ "$GPU_HOST_WITH_SAVANT" = 1 ]; then
    # tests/apps/savant_compat on the host ROCm (MIGraphX); the apps start
    # their own Kafka/Redis/etcd. savant_compat_opencv sets torch's HIP itself.
    docker rm -f ms1189-kafka >/dev/null 2>&1 || true
    run_group savant_compat "$SAVANT_COMPAT"
fi

log "logs: $LOGS"
if [ "$status" = 0 ]; then
    log "all selected tests passed"
else
    log "failures or skips; see $LOGS"
fi
exit "$status"
