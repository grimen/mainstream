#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Double-run the #646 can-orientation shaped pipeline on the discrete GPU.
# The sample yaml names libnvds_vpicanmatch.so. That closed blob is not
# opened. A user namespace hides /opt, keeps /opt/rocm, and places the open
# IDSCustomLibrary at the yaml's absolute path.
# Missing the 7900 XT render node skips. A missing runtime fails.
set -euo pipefail
export LC_ALL=C

BIN=$(readlink -f "${1:?test binary}")
PLUGIN_DIR=$(readlink -f "${2:?plugin dir}")
ROOT=$(readlink -f "${3:?repo root}")
CXX_SO=$(readlink -f "${4:?open cxx library}")
APP_YAML="$ROOT/src/apps/sample_apps/deepstream-can-orientation-app/ds_can_orientation_raw.yaml"
MATCH_YAML="$ROOT/src/apps/sample_apps/deepstream-can-orientation-app/config_video_template_can_match.yaml"

if [[ ! -e /dev/dri/renderD128 ]]; then
    echo "SKIP: /dev/dri/renderD128 is absent"
    exit 0
fi
for bin in unshare rocm-smi timeout; do
    if ! command -v "$bin" >/dev/null 2>&1; then
        echo "FAIL: $bin is required for the AMD can-orientation gate" >&2
        exit 1
    fi
done
if [[ ! -x /opt/rocm/bin/hipcc ]]; then
    echo "FAIL: /opt/rocm/bin/hipcc is required" >&2
    exit 1
fi
for so in gstnvdsvideotemplate.so gstnvvideoconvert.so gstnvmultistream.so; do
    if [[ ! -f "$PLUGIN_DIR/$so" ]]; then
        echo "FAIL: $PLUGIN_DIR/$so is missing" >&2
        exit 1
    fi
done
if [[ ! -f "$CXX_SO" || ! -f "$APP_YAML" || ! -f "$MATCH_YAML" ]]; then
    echo "FAIL: open library or sample yaml is missing" >&2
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
cp "$MATCH_YAML" "$WORK/config_video_template_can_match.yaml"
cmp -s "$MATCH_YAML" "$WORK/config_video_template_can_match.yaml"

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

cat >"$WORK/inner.sh" <<EOF
#!/bin/bash
set -euo pipefail
export LC_ALL=C
bind=\$(mktemp -d)
mount --bind /opt/rocm "\$bind"
mount -t tmpfs tmpfs /opt
mkdir -p /opt/rocm /opt/nvidia/deepstream/deepstream/lib
mount --bind "\$bind" /opt/rocm
cp "$CXX_SO" /opt/nvidia/deepstream/deepstream/lib/libnvds_vpicanmatch.so
export LD_LIBRARY_PATH="/opt/rocm/lib\${LD_LIBRARY_PATH:+:\$LD_LIBRARY_PATH}"
export HIP_VISIBLE_DEVICES="\${HIP_VISIBLE_DEVICES:-0}"
export GST_PLUGIN_PATH="$PLUGIN_DIR\${GST_PLUGIN_PATH:+:\$GST_PLUGIN_PATH}"
unset WAYLAND_DISPLAY DISPLAY
cd "$WORK"
exec stdbuf -oL -eL "$BIN" "$PLUGIN_DIR" "$APP_YAML"
EOF
chmod +x "$WORK/inner.sh"

run_once() {
    local n=$1
    echo "=== run ${n} ==="
    timeout --foreground 120 unshare --user --map-root-user --mount "$WORK/inner.sh"
}

run_once 1
run_once 2
echo "AMD_OK device=$(tr -d '\n' <"$WORK/device.txt")"
