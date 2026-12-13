#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Throughput of a static batch-1 ONNX in nvinfer at batch-size 8 with no
# infer-dims, against the same model at batch-size 1, on MIGraphX.
#
# nvinfer compiles a static ONNX at batch-size, as DeepStream builds its
# engine at batch-size; when that compile fails it runs chunks of the
# model's own batch (src/libs/gstelements/nvinfer/nvinfer_engine.c). This
# script shows which one happened: one batch-8 program means every cached
# .mxr is keyed b8 (the provider caches a host-staged and a device-input
# build of the same program), no "running chunks" warning, and
# samples/calls of 8 summed over the nvinfer timing lines (one line per
# overlap slot).
#
# Usage: measure.sh <build-dir> <out-dir> <model.onnx> [<model.onnx> ...]
#   FRAMES   frames per source in the measured run (default 300; 8 sources)
#   WARMUP   frames per source in the compile run (default 8)
#   EXPECT_BATCH8   compiled (default) or chunks for a fixed batch-1 graph
# The build dir needs gst-plugins/ with nvstreammux and nvinfer. Run it on
# a quiet GPU host: it measures throughput. Each measured run prints the
# 1-minute load average before and after it; a number taken while load1 is
# above MAX_LOAD (default 2) is marked invalid. After compilation it waits
# up to QUIET_TIMEOUT seconds (default 300) for load to settle.
set -u
BUILD=$(cd "$1" && pwd)
OUT=$2
shift 2
FRAMES=${FRAMES:-300}
WARMUP=${WARMUP:-8}
SOURCES=8
EXPECT_BATCH8=${EXPECT_BATCH8:-compiled}
case "$EXPECT_BATCH8" in
    compiled|chunks) ;;
    *) echo "EXPECT_BATCH8 must be compiled or chunks" >&2; exit 2 ;;
esac
MAX_LOAD=${MAX_LOAD:-2}
QUIET_TIMEOUT=${QUIET_TIMEOUT:-300}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
export GST_PLUGIN_PATH="$BUILD/gst-plugins"
export GST_REGISTRY="$OUT/gst-registry.bin"
export MAINSTREAM_NVINFER_TIMING=1
export PATH="/opt/rocm/bin:$PATH"

# Sum of the numbers on stdin, one per line (0 when there are none).
add_up() { awk '{ s += $1 } END { print s + 0 }'; }

wait_for_quiet() {
    local deadline=$((SECONDS + QUIET_TIMEOUT))
    while ! awk -v limit="$MAX_LOAD" '$1 <= limit { ready = 1 } END { exit !ready }' /proc/loadavg; do
        if [ "$SECONDS" -ge "$deadline" ]; then
            echo "Host load did not settle below $MAX_LOAD" >&2
            return 1
        fi
        sleep 5
    done
}

# NCHW input of the model, from its ONNX graph: "N C H W".
input_chw() {
    python3 - "$1" <<'EOF'
import sys
import onnx
m = onnx.load(sys.argv[1], load_external_data=False)
inits = {i.name for i in m.graph.initializer}
for i in m.graph.input:
    if i.name in inits:
        continue
    d = [x.dim_value for x in i.type.tensor_type.shape.dim]
    print(d[0], d[1], d[2], d[3])
    break
EOF
}

# run <model> <batch> <frames> <cache-dir> <tag>: one pipeline, 8 sources.
run() {
    local model=$1 batch=$2 frames=$3 cache=$4 tag=$5
    local cfg="$OUT/$tag.txt" log="$OUT/$tag.log"
    cat > "$cfg" <<EOF
[property]
gpu-id=0
onnx-file=$model
batch-size=$batch
network-mode=2
network-type=100
output-tensor-meta=1
gie-unique-id=1
net-scale-factor=0.0039215697906911373
EOF
    local srcs=""
    for i in $(seq 0 $((SOURCES - 1))); do
        srcs="$srcs videotestsrc num-buffers=$frames pattern=ball ! video/x-raw,format=NV12,width=$W,height=$H,framerate=1000/1 ! m.sink_$i"
    done
    local t0 t1
    t0=$(date +%s.%N)
    # nvinfer_engine.c logs the chunk warning in the default category.
    # shellcheck disable=SC2086
    MAINSTREAM_MXR_CACHE="$cache" GST_DEBUG="nvinfer:2,default:2" timeout 1800 gst-launch-1.0 -q \
        nvstreammux name=m batch-size=$batch width=$W height=$H batched-push-timeout=40000 \
        ! nvinfer config-file-path="$cfg" ! fakesink sync=false $srcs > "$log" 2>&1
    local rc=$?
    t1=$(date +%s.%N)
    echo "$rc $(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.3f", b - a }')"
}

failed=0
for model in "$@"; do
    model=$(cd "$(dirname "$model")" && pwd)/$(basename "$model")
    name=$(basename "$model" .onnx)
    read -r N C H W < <(input_chw "$model")
    echo "== $name: declared input [$N,$C,$H,$W]"
    for batch in 1 8; do
        cache="$OUT/mxr-$name-b$batch"
        rm -rf "$cache"
        mkdir -p "$cache"
        read -r rc secs < <(run "$model" "$batch" "$WARMUP" "$cache" "$name-b$batch-warm")
        echo "  batch-size=$batch compile run: rc=$rc ${secs}s"
        [ "$rc" = 0 ] || exit 1
        wait_for_quiet || exit 1
        load0=$(cut -d' ' -f1 /proc/loadavg)
        read -r rc secs < <(run "$model" "$batch" "$FRAMES" "$cache" "$name-b$batch")
        load1=$(cut -d' ' -f1 /proc/loadavg)
        execution_batch=$batch
        if [ "$batch" = 8 ] && [ "$EXPECT_BATCH8" = chunks ]; then
            execution_batch=1
        fi
        total=$((FRAMES * SOURCES))
        fps=$(awk -v n="$total" -v s="$secs" 'BEGIN { printf "%.1f", n / s }')
        summary=$(grep -h "mainstream-nvinfer-primary:" "$OUT/$name-b$batch.log")
        calls=$(sed -n 's/.* calls=\([0-9]*\).*/\1/p' <<<"$summary" | add_up)
        samples=$(sed -n 's/.* samples=\([0-9]*\).*/\1/p' <<<"$summary" | add_up)
        failures=$(sed -n 's/.* failures=\([0-9]*\).*/\1/p' <<<"$summary" | add_up)
        cbatch=$(sed -n 's/.* batch=\([0-9]*\) .*/\1/p' <<<"$summary" | sort -u | paste -sd,)
        chunks=$(grep -hc "running chunks" "$OUT/$name-b$batch-warm.log" "$OUT/$name-b$batch.log" |
            add_up)
        programs=$(find "$cache" -type f -name "*.mxr" | wc -l)
        keyed=$(find "$cache" -type f -name "*__b${execution_batch}_fp16_*.mxr" | wc -l)
        printf '  requested-batch=%d measured: rc=%s frames=%d time=%ss fps=%s\n' \
            "$batch" "$rc" "$total" "$secs" "$fps"
        echo "    nvinfer: batch=${cbatch:-?} calls=$calls samples=$samples failures=$failures (summed over $(grep -c . <<<"$summary") slot lines)"
        if awk -v a="$load0" -v b="$load1" -v m="$MAX_LOAD" 'BEGIN { exit !(a > m || b > m) }'; then
            quiet="INVALID: host busy (load1 above $MAX_LOAD)"
        else
            quiet="quiet"
        fi
        echo "    load1 before=$load0 after=$load1: $quiet"
        echo "    programs cached=$programs keyed b$execution_batch fp16=$keyed chunk-warnings=$chunks"
        if [ "$rc" != 0 ] || [ "$quiet" != quiet ] || [ "$cbatch" != "$execution_batch" ] ||
            [ "$calls" -eq 0 ] || [ "$samples" != "$total" ] || [ "$failures" != 0 ] ||
            [ "$programs" -eq 0 ] || [ "$keyed" != "$programs" ]; then
            echo "    verdict: INVALID throughput trial (see $OUT/$name-b$batch.log)"
            failed=1
            continue
        fi
        if [ "$batch" = 8 ]; then
            if [ "$EXPECT_BATCH8" = chunks ] && [ "$chunks" -gt 0 ] && [ "$samples" = "$calls" ]; then
                echo "    verdict: batch-1 MIGraphX chunks for requested batch 8"
            elif [ "$EXPECT_BATCH8" = compiled ] && [ "$chunks" = 0 ] && [ $((samples / calls)) -ge 7 ]; then
                echo "    verdict: one batch-8 MIGraphX program"
            else
                echo "    verdict: INVALID throughput trial (see $OUT/$name-b8*.log)"
                failed=1
            fi
        fi
    done
done
exit "$failed"
