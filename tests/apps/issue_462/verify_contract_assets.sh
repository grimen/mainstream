#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail
[[ $# -eq 2 ]] || { echo "usage: $0 CONTRACT ASSET_ROOT" >&2; exit 2; }
contract=$1
asset_root=$(realpath "$2")
[[ -r "$contract" ]] || { echo "contract is absent: $contract" >&2; exit 2; }

configs=0
models=0
inputs=0
verify_asset() {
  local kind=$1 relative=$2 expected=$3 full actual
  [[ "$expected" =~ ^[[:xdigit:]]{64}$ ]] || {
    echo "$kind has invalid SHA-256: $relative" >&2; exit 2;
  }
  if [[ "$relative" == /* ]]; then
    full=$(realpath -e "$relative") || { echo "$kind is absent: $relative" >&2; exit 2; }
  else
    [[ "$relative" != *'..'* ]] || { echo "$kind path escapes asset root: $relative" >&2; exit 2; }
    full=$(realpath -e "$asset_root/$relative") || {
      echo "$kind is absent: $relative" >&2; exit 2;
    }
    [[ "$full" == "$asset_root"/* ]] || { echo "$kind escapes asset root: $relative" >&2; exit 2; }
  fi
  actual=$(sha256sum "$full" | cut -d' ' -f1)
  [[ "$actual" == "$expected" ]] || { echo "$kind hash mismatch: $relative" >&2; exit 1; }
}

while IFS=$'\t' read -r -a fields; do
  [[ ${#fields[@]} -gt 0 && -n "${fields[0]}" && "${fields[0]}" != \#* ]] || continue
  case "${fields[0]}" in
    config)
      [[ ${#fields[@]} -eq 3 ]] || { echo "malformed config provenance row" >&2; exit 2; }
      verify_asset config "${fields[1]}" "${fields[2]}"; ((configs += 1)) ;;
    model)
      [[ ${#fields[@]} -eq 9 ]] || { echo "malformed model provenance row" >&2; exit 2; }
      verify_asset model "${fields[3]}" "${fields[4]}"; ((models += 1)) ;;
    input)
      [[ ${#fields[@]} -eq 6 ]] || { echo "malformed input provenance row" >&2; exit 2; }
      verify_asset input "${fields[2]}" "${fields[3]}"; ((inputs += 1)) ;;
  esac
done <"$contract"

[[ $configs -ge 2 ]] || { echo "contract must pin app and metamux/config dependencies" >&2; exit 2; }
[[ $models -ge 2 ]] || { echo "contract must pin at least two model files" >&2; exit 2; }
[[ $inputs -ge 1 ]] || { echo "contract must pin its input fixture" >&2; exit 2; }
echo "PASS: pinned $configs configs, $models models, and $inputs inputs"
