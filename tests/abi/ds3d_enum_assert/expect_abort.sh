#!/bin/bash
# The debug binary must abort on an unlisted DataType. Exit 134 is SIGABRT.
set -euo pipefail
BIN=${1:?datatype binary}
ERR=$(mktemp)
trap 'rm -f "$ERR"' EXIT
set +e
OUT=$("$BIN" invalid 2>"$ERR")
CODE=$?
set -e
if [[ "$CODE" -ne 134 ]]; then
    echo "FAIL: expected SIGABRT 134, got $CODE" >&2
    printf '%s\n' "$OUT" >&2
    exit 1
fi
if [[ "$OUT" != *"INVALID_WILL_ABORT"* ]]; then
    echo "FAIL: abort happened before the invalid call" >&2
    exit 1
fi
if [[ "$OUT" == *"NDEBUG_INVALID_OK"* ]]; then
    echo "FAIL: assertions were compiled out" >&2
    exit 1
fi
echo "ABORT_OK code=$CODE"
