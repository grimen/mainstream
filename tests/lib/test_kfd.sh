#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# kfd.sh contract: the AMD gates find KFD users through sysfs, without
# rocm-smi. amdgpu lists each process holding /dev/kfd as
# /sys/class/kfd/kfd/proc/<pid>. A missing KFD is a clear SKIP.
set -euo pipefail
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
fails=0
check() {
    local name=$1 want_rc=$2 want_text=$3
    shift 3
    local out rc=0
    out=$(env -i PATH=/usr/bin:/bin bash -c "set -e; $*" 2>&1) || rc=$?
    if [[ "$rc" -ne "$want_rc" || "$out" != *"$want_text"* ]]; then
        echo "FAIL $name: rc=$rc (want $want_rc) output: $out"
        fails=$((fails + 1))
    else
        echo "ok $name"
    fi
}

mkdir -p "$WORK/proc" "$WORK/dev"
: >"$WORK/dev/kfd"
lib="$HERE/kfd.sh"
env_ok="MAINSTREAM_KFD_DEV=$WORK/dev/kfd MAINSTREAM_KFD_PROC=$WORK/proc"

# PATH has no rocm-smi: an idle KFD passes.
check idle 0 "idle" "export $env_ok; . '$lib'; kfd_require; kfd_wait_idle 1; echo idle"
# A process holding /dev/kfd is listed by PID and fails the wait.
mkdir "$WORK/proc/4242"
check busy 1 "FAIL: a KFD process is still using the GPU: 4242" \
    "export $env_ok; . '$lib'; kfd_require; kfd_wait_idle 1"
rmdir "$WORK/proc/4242"
# Missing /dev/kfd or its sysfs list skips clearly.
check no_dev 0 "SKIP: /dev/kfd is absent" \
    "export MAINSTREAM_KFD_DEV=$WORK/none MAINSTREAM_KFD_PROC=$WORK/proc; . '$lib'; kfd_require; echo ran"
check no_sysfs 0 "SKIP: KFD process list" \
    "export MAINSTREAM_KFD_DEV=$WORK/dev/kfd MAINSTREAM_KFD_PROC=$WORK/none; . '$lib'; kfd_require; echo ran"
# The skip stops the gate: nothing after kfd_require runs.
check skip_exits 0 "" \
    "export MAINSTREAM_KFD_DEV=$WORK/none MAINSTREAM_KFD_PROC=$WORK/proc; . '$lib'; kfd_require; echo RAN_AFTER_SKIP >&2; exit 3"

# No AMD gate may need rocm-smi any more.
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
for gate in tests/apps/preprocess_consumption/run_amd.sh tests/apps/opencv_blur_probe/run_amd.sh \
    tests/libs/gstelements/videotemplate/run_amd.sh tests/apps/custom_tile_gap/run_amd.sh; do
    if grep -q 'rocm-smi' "$ROOT/$gate"; then
        echo "FAIL $gate still calls rocm-smi"
        fails=$((fails + 1))
    else
        echo "ok $gate"
    fi
done
[[ "$fails" -eq 0 ]] || exit 1
echo "KFD_HELPER_OK"
