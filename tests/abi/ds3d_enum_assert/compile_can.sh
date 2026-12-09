#!/bin/bash
# Compile the unmodified deepstream-can-orientation-app sources with assertions
# enabled. -DNDEBUG is a failure: it is what used to hide assert(t) on a
# scoped DataType.
set -euo pipefail
ROOT=$(readlink -f "${1:?repo root}")
STUB=$(readlink -f "${2:?cuda declaration stub}")
HEADER="$ROOT/includes/ds3d/common/func_utils.h"
APP="$ROOT/src/apps/sample_apps/deepstream-can-orientation-app"
if grep -n 'assert(t);' "$HEADER"; then
    echo "FAIL: scoped-enum assert(t) is still in $HEADER" >&2
    exit 1
fi
grep -n 'assert(t == static_cast<DataType>(-1));' "$HEADER" >/dev/null
CFLAGS=(-g -O0 -fvisibility=hidden -Wall -Werror -fPIC -std=c++14
    -I"$ROOT/includes" -I"$ROOT/src/libs" -I"$STUB")
read -r -a PKG <<< "$(pkg-config --cflags gstreamer-1.0 yaml-cpp)"
for flag in "${CFLAGS[@]}" "${PKG[@]}"; do
    case "$flag" in
    *NDEBUG*)
        echo "FAIL: NDEBUG in compile flags: $flag" >&2
        exit 1
        ;;
    esac
done
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
echo "COMPILE without -DNDEBUG $APP"
g++ -c -o "$OUT/deepstream_can_context.o" "${CFLAGS[@]}" "${PKG[@]}" \
    "$APP/deepstream_can_context.cpp"
g++ -c -o "$OUT/deepstream_can_main.o" "${CFLAGS[@]}" "${PKG[@]}" \
    "$APP/deepstream_can_main.cpp"
echo "COMPILE_OK context=$(stat -c%s "$OUT/deepstream_can_context.o") main=$(stat -c%s "$OUT/deepstream_can_main.o")"
