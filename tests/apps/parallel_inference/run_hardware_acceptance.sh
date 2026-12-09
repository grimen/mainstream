#!/usr/bin/env bash
# shellcheck shell=bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail
if [[ "${MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE:-}" != "I_UNDERSTAND_THIS_RUN_USES_HARDWARE" ]]; then
  echo "SKIP-REFUSED: set MAINSTREAM_PARALLEL_INFERENCE_HARDWARE_ACCEPTANCE=I_UNDERSTAND_THIS_RUN_USES_HARDWARE for an authorized device run" >&2
  exit 77
fi
if [[ $# -ne 6 ]]; then
  echo "usage: $0 VARIANT APP CONFIG CONTRACT ASSET_ROOT VERIFIER" >&2
  exit 2
fi
variant=$1; app=$2; config=$3; contract=$4; asset_root=$5; verifier=$6
case "$variant" in tritonclient|tritonserver) ;; *) echo "invalid variant: $variant" >&2; exit 2 ;; esac
[[ -r "$contract" ]] || { echo "contract is absent: $contract" >&2; exit 2; }
grep -Fx $'variant\t'"$variant" "$contract" >/dev/null || { echo "variant does not match contract" >&2; exit 2; }
grep -Fx $'mode\thardware' "$contract" >/dev/null || {
  echo "hardware runner requires a fully pinned mode=hardware contract" >&2; exit 2;
}

# The shipped CSV names a file under /opt. Cover only that tree with an overlay
# when the caller supplies the pinned clip, and do it before the results
# directory exists. The stale-results test does not set PARALLEL_INFERENCE_SAMPLE_MP4.
sample_mp4=/opt/nvidia/deepstream/deepstream/samples/streams/sample_1080p_h264.mp4
if [[ -n "${PARALLEL_INFERENCE_SAMPLE_MP4:-}" && ! -e "$sample_mp4" ]]; then
  [[ -r "$PARALLEL_INFERENCE_SAMPLE_MP4" ]] || {
    echo "PARALLEL_INFERENCE_SAMPLE_MP4 is not readable: $PARALLEL_INFERENCE_SAMPLE_MP4" >&2; exit 2;
  }
  if [[ -n "${PARALLEL_INFERENCE_OVERLAY_ACTIVE:-}" ]]; then
    echo "overlay namespace did not expose the sample mp4" >&2
    exit 2
  fi
  overlay_upper=$(mktemp -d)
  overlay_work=$(mktemp -d)
  exec unshare --user --map-root-user --mount bash -c '
    set -euo pipefail
    mount -t overlay overlay -o lowerdir=/opt,upperdir="$1",workdir="$2" /opt
    install -D -m 644 "$3" /opt/nvidia/deepstream/deepstream/samples/streams/sample_1080p_h264.mp4
    export PARALLEL_INFERENCE_OVERLAY_ACTIVE=1
    shift 3
    exec "$@"
  ' bash "$overlay_upper" "$overlay_work" "$PARALLEL_INFERENCE_SAMPLE_MP4" "$0" "$@"
fi

# A caller-selected directory is useful for archiving, but evidence is never reused.
if [[ -n "${PARALLEL_INFERENCE_RESULTS_DIR:-}" ]]; then
  [[ ! -e "$PARALLEL_INFERENCE_RESULTS_DIR" ]] || {
    echo "refusing stale evidence directory: $PARALLEL_INFERENCE_RESULTS_DIR" >&2; exit 2;
  }
  results_dir=$PARALLEL_INFERENCE_RESULTS_DIR
  mkdir -m 700 "$results_dir"
else
  repo_hint=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
  mkdir -p "$repo_hint/build"
  results_dir=$(mktemp -d "$repo_hint/build/parallel_inference-hardware-$variant-XXXXXXXX")
fi

for executable in "$app" "$verifier"; do
  [[ -x "$executable" ]] || { echo "required executable is absent: $executable" >&2; exit 2; }
done
[[ -r "$config" ]] || { echo "required input is absent: $config" >&2; exit 2; }
for utility in sha256sum lspci gst-inspect-1.0 timeout; do
  command -v "$utility" >/dev/null || { echo "required evidence utility is absent: $utility" >&2; exit 2; }
done

asset_root=$(realpath -e "$asset_root")
repo_root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
config=$(realpath -e "$config")
app=$(realpath -e "$app")
verifier=$(realpath -e "$verifier")
contract=$(realpath -e "$contract")

"$(dirname "$0")/verify_contract_assets.sh" "$contract" "$asset_root" >"$results_dir/assets.txt"
"$(dirname "$0")/verify_hardware_binding.py" \
  "$contract" "$asset_root" "$config" "$repo_root" >"$results_dir/source-binding.tsv"

# These files are produced by tools on this run. Operator-authored identity strings are not read.
lspci -D -nn >"$results_dir/pci.txt"
grep -F '[1002:' "$results_dir/pci.txt" >/dev/null || {
  echo "no runtime-observed AMD PCI identity in lspci evidence" >&2; exit 2;
}
plugins=(nvdsmetamux nvdsosd)
if [[ "$variant" == tritonclient ]]; then plugins+=(nvinfer); else plugins+=(nvinferserver); fi
mkdir "$results_dir/plugins"
for plugin in "${plugins[@]}"; do
  gst-inspect-1.0 "$plugin" >"$results_dir/plugins/$plugin.txt" || {
    echo "cannot inspect required runtime plugin: $plugin" >&2; exit 2;
  }
done
"$(dirname "$0")/verify_plugin_evidence.py" attest \
  "$results_dir/plugins" "${plugins[@]}" >"$results_dir/plugin-binaries.tsv"

trace="$results_dir/metadata.trace.tsv"
log="$results_dir/app.log"
: >"$trace"
kfd_text=$(fuser /dev/kfd 2>&1 || true)
if [[ "$kfd_text" =~ [0-9] ]]; then
  echo "refusing GPU run while /dev/kfd is busy: $kfd_text" >&2
  exit 2
fi
if [[ -n "${HIP_VISIBLE_DEVICES:-}" ]]; then
  echo "refusing GPU run: HIP_VISIBLE_DEVICES is set on the acceptance parent" >&2
  exit 2
fi
printf 'HIP_VISIBLE_DEVICES=0 PARALLEL_INFERENCE_TRACE_PATH=%q timeout 300 %q -c %q >%q 2>&1\n' \
  "$trace" "$app" "$config" "$log" >"$results_dir/exact-command.txt"
set +e
HIP_VISIBLE_DEVICES=0 PARALLEL_INFERENCE_TRACE_PATH="$trace" \
  timeout 300 "$app" -c "$config" >"$log" 2>&1
status=$?
set -e
[[ $status -eq 0 ]] || { echo "app exited with status $status; see $log" >&2; exit 1; }
grep -F 'End of Stream' "$log" >/dev/null || { echo "app did not report EOS" >&2; exit 1; }
grep -F 'App run successful' "$log" >/dev/null || { echo "app did not report success" >&2; exit 1; }
if grep -F 'ERROR from element' "$log" >/dev/null; then echo "app log contains a pipeline error" >&2; exit 1; fi
for observed in CAPS MEMORY PLUGIN DEVICE_PROPERTY; do
  grep -F $'RUNTIME\t'"$observed"$'\t' "$trace" >/dev/null || {
    echo "native OSD trace did not record runtime-observed $observed evidence" >&2; exit 1;
  }
done
grep -E $'^RUNTIME\tCAPS\t(unknown)?$' "$trace" >/dev/null && {
  echo "native OSD trace did not observe negotiated caps" >&2; exit 1;
}
grep -E $'^RUNTIME\tMEMORY\tblocks=[1-9][0-9]*' "$trace" >/dev/null || {
  echo "native OSD trace did not observe buffer memory" >&2; exit 1;
}
grep -E $'^RUNTIME\tPLUGIN\tunknown|;plugin=unknown$' "$trace" >/dev/null && {
  echo "native OSD trace did not resolve the merged-output plugin identity" >&2; exit 1;
}
grep -E $'^RUNTIME\tDEVICE_PROPERTY\t[0-9]+$' "$trace" >/dev/null || {
  echo "native OSD trace did not observe the output device property" >&2; exit 1;
}
"$(dirname "$0")/verify_plugin_evidence.py" check-trace \
  "$results_dir/plugin-binaries.tsv" "$trace"
printf 'EOS\n' >>"$trace"
"$verifier" "$contract" "$trace"

manifest="$results_dir/evidence-manifest.tsv"
{
  printf 'PARALLEL_INFERENCE_EVIDENCE_V1\n'
  printf 'run-id\t%s\n' "$(basename "$results_dir")"
  printf 'created-utc\t%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  printf 'variant\t%s\n' "$variant"
  printf 'exit-status\t%s\n' "$status"
  cat "$results_dir/source-binding.tsv"
  for artifact in "$app" "$config" "$contract" "$verifier" \
      "$trace" "$log" "$results_dir/exact-command.txt" "$results_dir/pci.txt"; do
    printf 'sha256\t%s\t%s\n' "$(sha256sum "$artifact" | cut -d' ' -f1)" "$artifact"
  done
  for plugin in "${plugins[@]}"; do
    artifact="$results_dir/plugins/$plugin.txt"
    printf 'plugin-sha256\t%s\t%s\t%s\n' "$plugin" \
      "$(sha256sum "$artifact" | cut -d' ' -f1)" "$artifact"
  done
  cat "$results_dir/plugin-binaries.tsv"
  while IFS=$'\t' read -r row generated_model; do
    [[ "$row" == GENERATED_MODEL ]] || continue
    [[ -f "$generated_model" ]] || {
      echo "app did not generate configured model engine: $generated_model" >&2; exit 1;
    }
    printf 'generated-model-sha256\t%s\t%s\n' \
      "$(sha256sum "$generated_model" | cut -d' ' -f1)" "$generated_model"
  done <"$results_dir/source-binding.tsv"
  grep -F $'RUNTIME\t' "$trace"
} >"$manifest"
echo "PASS: fresh hardware acceptance evidence is in $results_dir"
