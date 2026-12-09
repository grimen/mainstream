#!/bin/sh
# Build the unmodified custom sequence library against the HIP cuda shim.
# The sample Makefile and sources are not edited. -lamdhip64 is only on this
# .so; the nvdspreprocess plugin dlopens it and does not link the HIP runtime.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../../.." && pwd)
SRC="$ROOT/src/apps/sample_apps/deepstream-3d-action-recognition/custom_sequence_preprocess"
SHIM="$ROOT/src/libs/gstelements/nvdspreprocess/cuda_shim"
OUTDIR="$ROOT/build"
mkdir -p "$OUTDIR"
PKG=$(pkg-config --cflags gstreamer-1.0)
INC="-I$SHIM -I$ROOT/includes -I$ROOT/src/gst-plugins/gst-nvdspreprocess/include -I$SRC"
COMMON="-fPIC -std=c++17 -Wno-non-c-typedef-for-linkage -D__HIP_PLATFORM_AMD__=1 -I/opt/rocm/include $INC $PKG"
g++ -c -o "$OUTDIR/sequence_image_process.o" $COMMON \
    -include "$ROOT/tests/apps/action_tensor_evidence/cuda_preamble.h" \
    -fvisibility=hidden \
    "$SRC/sequence_image_process.cpp"
hipcc -c -o "$OUTDIR/sequence_preprocess_kernel.o" --offload-arch=gfx1100 \
    -fPIC -std=c++17 $INC \
    "$SRC/sequence_preprocess_kernel.cu"
g++ -shared -o "$OUTDIR/libnvds_custom_sequence_preprocess.so" \
    "$OUTDIR/sequence_image_process.o" "$OUTDIR/sequence_preprocess_kernel.o" \
    -L/opt/rocm/lib -lamdhip64 -Wl,-rpath,/opt/rocm/lib \
    $(pkg-config --libs gstreamer-1.0)
echo "SEQUENCE_LIB $OUTDIR/libnvds_custom_sequence_preprocess.so"
