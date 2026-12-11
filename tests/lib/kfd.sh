# shellcheck shell=bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# Shared by the AMD gate scripts (source it from bash). amdgpu lists each
# process that holds /dev/kfd as /sys/class/kfd/kfd/proc/<pid>; that is the
# list rocm-smi --showpids prints. Reading it directly means the gates need
# neither rocm-smi on PATH nor its deprecated CLI.

KFD_DEV=${MAINSTREAM_KFD_DEV:-/dev/kfd}
KFD_PROC=${MAINSTREAM_KFD_PROC:-/sys/class/kfd/kfd/proc}

# Skip the calling gate when there is no KFD to run on.
kfd_require() {
    if [[ ! -e "$KFD_DEV" ]]; then
        echo "SKIP: /dev/kfd is absent ($KFD_DEV)"
        exit 0
    fi
    if [[ ! -d "$KFD_PROC" ]]; then
        echo "SKIP: KFD process list $KFD_PROC is absent"
        exit 0
    fi
}

# PIDs that hold /dev/kfd, space separated.
kfd_pids() {
    local entry pids=""
    for entry in "$KFD_PROC"/*; do
        entry=${entry##*/}
        [[ "$entry" =~ ^[0-9]+$ ]] && pids+="${pids:+ }$entry"
    done
    echo "$pids"
}

# Wait up to $1 seconds for no process to hold /dev/kfd.
kfd_wait_idle() {
    local limit=${1:?seconds} pids i
    for ((i = 0; i < limit; i++)); do
        pids=$(kfd_pids)
        [[ -z "$pids" ]] && return 0
        sleep 1
    done
    pids=$(kfd_pids)
    [[ -z "$pids" ]] && return 0
    echo "FAIL: a KFD process is still using the GPU: $pids" >&2
    return 1
}
