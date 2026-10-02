#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Double-run the unmodified deepstream-opencv-test on the discrete GPU.
# The sample links a decodebin pad only when its caps contain memory:NVMM.
# On this integration tip the VA backend still advertises VAMemory (that
# surface bridge is #643 and is not merged). The in-tree software decoder
# plus its NVMM tag is the path that satisfies the check. Inference and the
# RGBA convert still use HIP device 0 when ROCm is present.
# Missing OpenCV, model, plugin, or the 7900 XT is a failure, not a skip.
set -euo pipefail
export LC_ALL=C

APP=${1:?app}
PLUGIN_DIR=${2:?plugin dir}
ROOT=${3:?repo root}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SAMPLE="$ROOT/src/apps/sample_apps/deepstream-opencv-test"
CFG="$SAMPLE/dsopencvtest_pgie_config.txt"

if [[ ! -e /dev/dri/renderD128 ]]; then
    echo "SKIP: /dev/dri/renderD128 is absent"
    exit 0
fi
for bin in python3 ffmpeg unshare rocm-smi; do
    if ! command -v "$bin" >/dev/null 2>&1; then
        echo "FAIL: $bin is required for the AMD OpenCV gate" >&2
        exit 1
    fi
done
if [[ ! -x /opt/rocm/bin/hipcc ]]; then
    echo "FAIL: /opt/rocm/bin/hipcc is required" >&2
    exit 1
fi
if ! ldd "$PLUGIN_DIR/gstdsexample.so" | grep -q libopencv_imgproc; then
    echo "FAIL: gstdsexample.so is not linked to OpenCV" >&2
    exit 1
fi

if [[ -n "${MAINSTREAM_GPU_LOCK:-}" ]]; then
    exec 9>"$MAINSTREAM_GPU_LOCK"
    flock 9
fi

gpu_busy() {
    rocm-smi --showpids 2>/dev/null | grep -E '^[[:space:]]*[0-9]+[[:space:]]' >/dev/null
}
for _ in $(seq 1 120); do
    if ! gpu_busy; then
        break
    fi
    sleep 1
done
if gpu_busy; then
    echo "FAIL: a KFD process is still using the GPU" >&2
    rocm-smi --showpids >&2 || true
    exit 1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/mxr"
python3 "$HERE/make_detector.py" "$WORK/detector.onnx"

python3 - "$WORK/frame.gray" <<'PY'
import sys
import numpy as np
h, w = 1080, 1920
y = np.full((h, w), 128, np.uint8)
ys, xs = np.mgrid[270:540, 480:1440]
y[270:540, 480:1440] = np.where(((xs // 16) + (ys // 16)) % 2 == 0, 235, 16)
y.astype(np.uint8).tofile(sys.argv[1])
PY
ffmpeg -y -loglevel error -f rawvideo -pix_fmt gray -s 1920x1080 -r 10 -i "$WORK/frame.gray" \
    -frames:v 4 -c:v libx264 -pix_fmt yuv420p -g 1 "$WORK/clip.mp4"

cat >"$WORK/hip_dev0.cpp" <<'CPP'
#include <hip/hip_runtime.h>
#include <stdio.h>
int main(void) {
    int n = 0;
    hipDeviceProp_t p;
    if (hipGetDeviceCount(&n) != hipSuccess || n < 1) return 1;
    if (hipGetDeviceProperties(&p, 0) != hipSuccess) return 1;
    printf("HIP device 0: %s pci %04x:%02x:%02x.0 gcn %s\n", p.name, p.pciDomainID, p.pciBusID,
           p.pciDeviceID, p.gcnArchName);
    return 0;
}
CPP
/opt/rocm/bin/hipcc -o "$WORK/hip_dev0" "$WORK/hip_dev0.cpp"
HIP_VISIBLE_DEVICES="${HIP_VISIBLE_DEVICES:-0}" "$WORK/hip_dev0" | tee "$WORK/device.txt"
grep -E '7900 XT' "$WORK/device.txt" >/dev/null
grep -E 'gfx1100' "$WORK/device.txt" >/dev/null
grep -E 'pci 0000:03:00.0' "$WORK/device.txt" >/dev/null

sha() { sha256sum "$1" | awk '{print $1}'; }
export MAINSTREAM_644_MODEL_SHA256=$(sha "$WORK/detector.onnx")
export MAINSTREAM_644_MEDIA_SHA256=$(sha "$WORK/clip.mp4")
export MAINSTREAM_644_APP_SHA256=$(sha "$APP")
export MAINSTREAM_644_CONFIG_SHA256=$(sha "$CFG")

cat >"$WORK/inner.sh" <<EOF
#!/bin/bash
set -euo pipefail
export LC_ALL=C
bind=\$(mktemp -d)
mount --bind /opt/rocm "\$bind"
mount -t tmpfs tmpfs /opt
mkdir -p /opt/rocm \\
    /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector
mount --bind "\$bind" /opt/rocm
cp "$WORK/detector.onnx" /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector/resnet18_trafficcamnet_pruned.onnx
printf 'Vehicle\nTwoWheeler\nPerson\nRoadSign\n' > /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector/labels.txt
export LD_LIBRARY_PATH="/opt/rocm/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}"
export HIP_VISIBLE_DEVICES="\${HIP_VISIBLE_DEVICES:-0}"
export GST_PLUGIN_PATH="$PLUGIN_DIR\${GST_PLUGIN_PATH:+:\$GST_PLUGIN_PATH}"
export MAINSTREAM_MXR_CACHE="$WORK/mxr"
export MAINSTREAM_CPU_NVMM_ALIAS=1
# Pixel evidence is the dsexample pads. A live Wayland/X sink rejects
# memory:NVMM; the element already falls back to fakesink without a display.
unset WAYLAND_DISPLAY DISPLAY
export MAINSTREAM_644_EVIDENCE="\$1"
export MAINSTREAM_644_MODEL_SHA256="$MAINSTREAM_644_MODEL_SHA256"
export MAINSTREAM_644_MEDIA_SHA256="$MAINSTREAM_644_MEDIA_SHA256"
export MAINSTREAM_644_APP_SHA256="$MAINSTREAM_644_APP_SHA256"
export MAINSTREAM_644_CONFIG_SHA256="$MAINSTREAM_644_CONFIG_SHA256"
cd "$SAMPLE"
exec stdbuf -oL -eL "$APP" "file://$WORK/clip.mp4"
EOF
chmod +x "$WORK/inner.sh"

verify_run() {
    python3 - "$HERE/verify_evidence.py" "$1" "$2" "$3" "$4" "$WORK/device.txt" \
        "$WORK/detector.onnx" "$WORK/clip.mp4" "$APP" "$CFG" "$PLUGIN_DIR/gstdsexample.so" <<'PY'
import hashlib
import importlib.util
import json
import sys
from pathlib import Path

spec = importlib.util.spec_from_file_location("verify_evidence", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
(
    ev_path,
    out_path,
    err_path,
    rc_s,
    device_path,
    model_path,
    media_path,
    app_path,
    config_path,
    plugin_path,
) = sys.argv[2:12]
rc = int(rc_s)
device = Path(device_path).read_text()
stdout = Path(out_path).read_text(errors="replace")
stderr = Path(err_path).read_text(errors="replace")
if rc != 0:
    raise SystemExit(f"app exit {rc}\n{stderr}")
if "End of stream" not in stdout:
    raise SystemExit("app did not report EOS")
if "7900 XT" not in device or "gfx1100" not in device or "pci 0000:03:00.0" not in device:
    raise SystemExit(f"unexpected device: {device}")
ev = json.loads(Path(ev_path).read_text())
ev["app_exit_code"] = rc
pre = Path(ev_path + ".pre").read_bytes()
post = Path(ev_path + ".post").read_bytes()

def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

manifest = {
    "maximum_inside_variance_ratio": 0.5,
    "minimum_inside_mean_abs_delta": 8,
    "maximum_outside_mean_abs_delta": 8,
    "memory_type": "NVMM",
    "minimum_detected_boxes": 1,
    "model_sha256": sha256_file(model_path),
    "media_sha256": sha256_file(media_path),
    "app_sha256": sha256_file(app_path),
    "config_sha256": sha256_file(config_path),
}
plugin_sha = sha256_file(plugin_path)
if ev.get("plugin_sha256") != plugin_sha:
    raise SystemExit("plugin hash does not match the built gstdsexample.so")
errors = mod.evaluate(ev, pre, post, manifest)
box = ev["boxes"][0]
exp = (480.0, 270.0, 960.0, 270.0)

def iou(a, b):
    ax0, ay0, aw, ah = a
    bx0, by0, bw, bh = b
    ax1, ay1 = ax0 + aw, ay0 + ah
    bx1, by1 = bx0 + bw, by0 + bh
    ix0, iy0 = max(ax0, bx0), max(ay0, by0)
    ix1, iy1 = min(ax1, bx1), min(ay1, by1)
    inter = max(0.0, ix1 - ix0) * max(0.0, iy1 - iy0)
    union = aw * ah + bw * bh - inter
    return inter / union if union else 0.0

got = (box["left"], box["top"], box["width"], box["height"])
if iou(got, exp) < 0.9:
    errors.append(f"detector box {got} is not the pinned frame rectangle")
if errors:
    raise SystemExit("\n".join(errors))
print(
    "VERIFY_OK",
    f"ratio={ev['inside_variance_ratio']:.4f}",
    f"inside={ev['inside_mean_abs_delta']:.2f}",
    f"outside={ev['outside_mean_abs_delta']:.2f}",
    f"boxes={ev['detected_boxes']}",
    f"frames={ev['frames']}",
    ev.get("memory_type"),
)
PY
}

fail=0
for n in 1 2; do
    ev="$WORK/evidence-$n.json"
    out="$WORK/stdout-$n.txt"
    err="$WORK/stderr-$n.txt"
    : >"$ev"
    echo "=== run $n ==="
    set +e
    timeout --foreground 240 unshare --user --map-root-user --mount "$WORK/inner.sh" "$ev" >"$out" 2>"$err"
    rc=$?
    set -e
    echo "app_exit_code=$rc"
    cat "$out"
    cat "$err" >&2
    if ! verify_run "$ev" "$out" "$err" "$rc"; then
        fail=1
        break
    fi
done
if [[ "$fail" != 0 ]]; then
    echo "FAIL: AMD OpenCV pixel gate" >&2
    exit 1
fi
echo "AMD_OK device=$(tr -d '\n' <"$WORK/device.txt")"
