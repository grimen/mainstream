#!/bin/bash
# Two sequential CUDA_DEVICE runs of the shipped tiler gap. The lock is the
# same flock the other AMD gates use. A nested holder must unset it first.
set -euo pipefail
BIN=$(readlink -f "${1:?gap test binary}")
if [[ ! -e /dev/dri/renderD128 ]]; then
    echo "SKIP: /dev/dri/renderD128 is absent"
    exit 0
fi
for tool in rocm-smi timeout; do
    command -v "$tool" >/dev/null || {
        echo "FAIL: $tool is required" >&2
        exit 1
    }
done
if [[ -n "${MAINSTREAM_GPU_LOCK:-}" ]]; then
    exec 9>"$MAINSTREAM_GPU_LOCK"
    flock 9
fi
for _ in $(seq 1 60); do
    smi=$(rocm-smi --showpids 2>/dev/null || true)
    if [[ "$smi" == *"No KFD PIDs"* ]]; then
        break
    fi
    if [[ "$_" -eq 60 ]]; then
        echo "FAIL: a KFD process is still running" >&2
        exit 1
    fi
    sleep 2
done
run_once() {
    timeout --foreground 120 "$BIN" device
}
echo "=== run 1 ==="
run_once
echo "=== run 2 ==="
run_once
echo "AMD_OK issue=661"
