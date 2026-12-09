#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail
[[ $# -eq 1 ]] || { echo "usage: $0 TEST_ROOT" >&2; exit 2; }
verifier=$(realpath "$(dirname "$0")/verify_plugin_evidence.py")
work=$(realpath "$(mktemp -d "$1/plugin-evidence-XXXXXXXX")")
trap 'chmod -R u+rwX "$work"; rm -rf "$work"' EXIT
mkdir "$work/reports"
binary="$work/libnvdsgst_osd.so.1"
printf 'deterministic plugin fixture\n' >"$binary"

write_report() {
  local name=$1 filename=$2
  cat >"$work/reports/nvdsosd.txt" <<EOF
Plugin Details:
  Name                     $name
  Filename                 $filename
EOF
}
expect_rejection() {
  local expected=$1
  shift
  if "$@" >"$work/rejected.out" 2>&1; then
    echo "expected plugin evidence rejection: $expected" >&2
    exit 1
  fi
  grep -F "$expected" "$work/rejected.out" >/dev/null
}

write_report nvds_osd "$work/missing/libnvdsgst_osd.so"
expect_rejection "plugin binary is missing" "$verifier" attest "$work/reports" nvdsosd

unreadable="$work/libnvdsgst_osd.so.unreadable"
printf 'unreadable\n' >"$unreadable"
chmod 000 "$unreadable"
write_report nvds_osd "$unreadable"
expect_rejection "not a readable regular file" "$verifier" attest "$work/reports" nvdsosd
chmod 600 "$unreadable"

wrong="$work/libunrelated.so"
printf 'unrelated\n' >"$wrong"
write_report nvds_osd "$wrong"
expect_rejection "plugin binary path does not match" "$verifier" attest "$work/reports" nvdsosd

write_report nvds_osd "$binary"
"$verifier" attest "$work/reports" nvdsosd >"$work/attestation.tsv"
printf 'RUNTIME\tPLUGIN\tnvdsosd;plugin=not_attested\n' >"$work/trace.tsv"
expect_rejection "unattested plugin identities" \
  "$verifier" check-trace "$work/attestation.tsv" "$work/trace.tsv"
printf 'RUNTIME\tPLUGIN\tnvdsosd;plugin=nvds_osd\n' >"$work/trace.tsv"
"$verifier" check-trace "$work/attestation.tsv" "$work/trace.tsv"
echo "PASS: plugin evidence parser rejects missing, unreadable, mismatched, and unattested paths"
