#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Double-run the unmodified deepstream-preprocess-test on the discrete GPU.
# The shipped configs name absolute NVIDIA paths. A user namespace mounts an
# open custom library and a generated ONNX there without hiding /opt/rocm.
# Missing model, library, or media on this gate is a failure, not a skip.
set -euo pipefail
export LC_ALL=C

APP=${1:?app}
PLUGIN_DIR=${2:?plugin dir}
CUSTOM=${3:?custom so}
ROOT=${4:?repo root}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PRE="$ROOT/src/apps/sample_apps/deepstream-preprocess-test/config_preprocess.txt"
INF="$ROOT/src/apps/sample_apps/deepstream-preprocess-test/config_infer.txt"

if [[ ! -e /dev/dri/renderD128 ]]; then
    echo "SKIP: /dev/dri/renderD128 is absent"
    exit 0
fi
for bin in python3 ffmpeg unshare rocm-smi; do
    if ! command -v "$bin" >/dev/null 2>&1; then
        echo "FAIL: $bin is required for the AMD preprocess gate" >&2
        exit 1
    fi
done
if [[ ! -x /opt/rocm/bin/hipcc ]]; then
    echo "FAIL: /opt/rocm/bin/hipcc is required" >&2
    exit 1
fi

if [[ -n "${MAINSTREAM_GPU_LOCK:-}" ]]; then
    exec 8>"$MAINSTREAM_GPU_LOCK"
    flock 8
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

draw() {
    local out=$1
    shift
    local vf=""
    local spec
    for spec in "$@"; do
        vf+="${vf:+,}$spec"
    done
    ffmpeg -y -loglevel error -f lavfi -i "color=c=black:s=1920x1080:r=30" -frames:v 1 \
        -vf "$vf" -c:v libx264 -pix_fmt yuv420p -g 1 "$out"
}
white='color=white:t=fill'
red='drawbox=x=0:y=0:w=40:h=40:color=red:t=fill'
draw "$WORK/src0.mp4" \
    "drawbox=x=610:y=560:w=80:h=80:$white" \
    "drawbox=x=1560:y=610:w=80:h=80:$white" \
    "$red"
draw "$WORK/src1.mp4" \
    "drawbox=x=1270:y=510:w=80:h=80:$white" \
    "drawbox=x=260:y=610:w=80:h=80:$white" \
    "$red"
draw "$WORK/src2.mp4" \
    "drawbox=x=260:y=610:w=80:h=80:$white" \
    "drawbox=x=860:y=510:w=80:h=80:$white" \
    "drawbox=x=1560:y=610:w=80:h=80:$white" \
    "$red"
draw "$WORK/src3.mp4" \
    "drawbox=x=920:y=500:w=80:h=80:$white" \
    "$red"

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
grep -E '7900|gfx1100' "$WORK/device.txt" >/dev/null

cat >"$WORK/inner.sh" <<EOF
#!/bin/bash
set -euo pipefail
export LC_ALL=C
bind=\$(mktemp -d)
mount --bind /opt/rocm "\$bind"
mount -t tmpfs tmpfs /opt
mkdir -p /opt/rocm \\
    /opt/nvidia/deepstream/deepstream/lib/gst-plugins \\
    /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector
mount --bind "\$bind" /opt/rocm
cp "$CUSTOM" /opt/nvidia/deepstream/deepstream/lib/gst-plugins/libcustom2d_preprocess.so
cp "$WORK/detector.onnx" /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector/resnet18_trafficcamnet_pruned.onnx
printf 'Vehicle\nTwoWheeler\nPerson\nRoadSign\n' > /opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector/labels.txt
export LD_LIBRARY_PATH="/opt/rocm/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}"
export HIP_VISIBLE_DEVICES="\${HIP_VISIBLE_DEVICES:-0}"
export GST_PLUGIN_PATH="$PLUGIN_DIR"
export MAINSTREAM_MXR_CACHE="$WORK/mxr"
export MAINSTREAM_643_EVIDENCE="\$1"
exec "$APP" "$PRE" "$INF" \\
    "file://$WORK/src0.mp4" "file://$WORK/src1.mp4" \\
    "file://$WORK/src2.mp4" "file://$WORK/src3.mp4"
EOF
chmod +x "$WORK/inner.sh"

fail=0
for n in 1 2; do
    ev="$WORK/evidence-$n.jsonl"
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
    if ! python3 - "$HERE/verify_evidence.py" "$ev" "$out" "$err" "$rc" "$WORK/device.txt" \
        "$PRE" "$INF" "$CUSTOM" "$WORK/detector.onnx" \
        "$WORK/src0.mp4" "$WORK/src1.mp4" "$WORK/src2.mp4" "$WORK/src3.mp4" <<'PY'
import importlib.util
import sys
from pathlib import Path

spec = importlib.util.spec_from_file_location("verify_evidence", sys.argv[1])
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
ev_path, out_path, err_path = sys.argv[2:5]
rc = int(sys.argv[5])
device = Path(sys.argv[6]).read_text()
pre, infer, custom, model = sys.argv[7:11]
media = sys.argv[11:]
manifest = {
    "tensor_shape": [8, 3, 544, 960],
    "tensor_name": "input_1:0",
    "preprocess_unique_id": 5,
    "target_gie_id": 1,
    "box_tolerance_px": 2.0,
    "rois": {
        0: [[300, 200, 700, 800], [1300, 300, 600, 700]],
        1: [[860, 300, 900, 500], [50, 300, 500, 700]],
        2: [[50, 300, 500, 700], [650, 300, 500, 500], [1300, 300, 600, 700]],
        3: [[0, 0, 1920, 1080]],
    },
    "expected_sources": [0, 1, 2, 3],
    "minimum_inside_detections": 1,
    "max_outside_detections": 0,
}
stdout = Path(out_path).read_text(errors="replace")
stderr = Path(err_path).read_text(errors="replace")
text = Path(ev_path).read_text(errors="replace") if Path(ev_path).exists() else ""
shapes = sorted({line for line in text.splitlines() if '"shape"' in line})
print(f"evidence_lines={len([ln for ln in text.splitlines() if ln.strip()])}")
print("evidence_shapes_begin")
print("\n".join(shapes[:12]))
print("evidence_shapes_end")
try:
    evidence = mod.assemble(
        ev_path, stdout, stderr, rc, manifest,
        {
            "media": media,
            "model": model,
            "preprocess_config": pre,
            "infer_config": infer,
            "custom_lib": custom,
        },
        device,
    )
    manifest["input_sha256"] = evidence["input_sha256"]
    manifest["model_sha256"] = evidence["model_sha256"]
    manifest["config_sha256"] = evidence["header"]["config_sha256"]
    manifest["infer_sha256"] = evidence["header"]["infer_sha256"]
    manifest["custom_lib_sha256"] = evidence["header"]["custom_lib_sha256"]
    mod.verify(manifest, evidence, require_device=True)
except ValueError as exc:
    print(f"VERIFY_FAIL: {exc}", file=sys.stderr)
    sys.exit(1)
print(f"inside={evidence['inside_detections']} outside={evidence['outside_detections']} "
      f"records={len(evidence['records'])} device={evidence['header']['device'].strip()}")
print("VERIFY_OK")
PY
    then
        echo "--- evidence $n ---"
        cat "$ev"
        fail=1
    fi
done
if [[ "$fail" -ne 0 ]]; then
    echo "FAIL: AMD preprocess consumption gate" >&2
    exit 1
fi
echo "AMD_OK" 
