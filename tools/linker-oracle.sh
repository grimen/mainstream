#!/bin/sh
# Tier-3 gate: exported-symbol goldens vs live build. CI-ready (Linux nm: no underscore prefix).
# Usage: linker-oracle.sh [build-dir]
# ABI namespaces (docs/research/contracts/DECISION-ABI-ORACLE-BOUNDARY.md):
# nvds_, Nv[A-Z], gst_nv (gst_nvds_, gst_nvmessage_, gst_nvevent_,
# gst_nvquery_) and provider_. Test-only counters use mainstream_test_ and are
# not ABI.
set -e
BUILD=${1:-build}
fail=0
for golden in abi/*.sym; do
  lib=$(basename "$golden" .sym)
  f=$(find "$BUILD" -name "lib${lib}.a" 2>/dev/null | head -1)
  if [ -z "$f" ]; then
    f=$(find "$BUILD" -name "lib${lib}.so" 2>/dev/null | head -1)
  fi
  [ -z "$f" ] && continue
  case "$f" in
    *.so) symbols=$(nm -D --defined-only "$f") ;;
    *) symbols=$(nm -g "$f") ;;
  esac
  current=$(printf '%s\n' "$symbols" | grep ' [TDB] ' | awk '{print $3}' | sed 's/^_//; s/@.*$//' \
            | grep -E '^(nvds_|Nv[A-Z]|gst_nv|provider_)' | sort -u)
  echo "$current" > /tmp/oracle-current.txt
  if diff /tmp/oracle-current.txt "$golden" >/dev/null 2>&1; then
    echo "OK: $lib ($(wc -l < /tmp/oracle-current.txt | tr -d ' ') symbols)"
  else
    echo "ABI BREAK: $lib"
    diff "$golden" /tmp/oracle-current.txt | head -6
    fail=1
  fi
done
rm -f /tmp/oracle-current.txt
exit $fail
