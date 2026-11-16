#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
#
# Fetch the NOTES.md 4-model ONNX matrix (gitignored weights).
# B4 / nvinfer functional tests look in tests/models/,
# docs/research/inference/models/, and $MAINSTREAM_MODELS_DIR.
#
# cpu-ci: do not download here. `./scripts/fetch-models.sh --help` (and
# `--check` when files are absent) exit 0 so GitHub ubuntu stays green.
#
# Usage:
#   scripts/fetch-models.sh             # download + sha256
#   scripts/fetch-models.sh --check     # verify present files; missing is OK
#   scripts/fetch-models.sh --dest DIR  # extra install directory
set -eu

ROOT=$(CDPATH='' cd -- "$(dirname "$0")/.." && pwd)
DOCS_DEST="$ROOT/docs/research/inference/models"
TESTS_DEST="$ROOT/tests/models"
EXTRA_DEST="${MAINSTREAM_MODELS_DIR:-}"
CHECK_ONLY=0
ONLY=
DEST_ONLY=0

YOLO11N_SHA256=634279b40c07c6391472c51ad45b81ebc48706a9a1fe72dd3396322acd0c053b
YOLO11N_SEG_SHA256=0bc32bc92e985b881141ef9bd2216e2a746f70519d0d24da9fc85decc4428cf4
RESNET50_SHA256=79102261eb6e5fd7af5d27f41316293e388c5cb691e5d25bfb035c4f64fefe31
OMZ_ONNX_SHA256=c8e581c8e47af217b3d1f64f5cc67b03a0c54a43cec28df9a49157f67f1264a9
OMZ_XML_SHA256=33acc96a73898256a127a53af71b6bfb169df83bd514984b01beacbcf7b2cc04
OMZ_BIN_SHA256=f3731a76de6a26ef7f380a08831bc13d74fc1e6ae774fd9ea30267a487084f2c

YOLO11N_URL=https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n.onnx
YOLO11N_SEG_URL=https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n-seg.onnx
RESNET50_URL=https://media.githubusercontent.com/media/onnx/models/main/validated/vision/classification/resnet/model/resnet50-v2-7.onnx
RESNET50_URL_ALT=https://huggingface.co/webai-community/models-bk/resolve/main/resnet50-v2-7.onnx
OMZ_XML_URL=https://storage.openvinotoolkit.org/repositories/open_model_zoo/2023.0/models_bin/1/person-detection-retail-0013/FP32/person-detection-retail-0013.xml
OMZ_BIN_URL=https://storage.openvinotoolkit.org/repositories/open_model_zoo/2023.0/models_bin/1/person-detection-retail-0013/FP32/person-detection-retail-0013.bin

usage() {
    cat <<'EOF'
fetch-models.sh — download the 4-model ONNX matrix (gitignored weights)

Usage:
  scripts/fetch-models.sh [--dest DIR] [--check] [--help]
  scripts/fetch-models.sh --only yolo11n --dest DIR --dest-only

  --dest DIR   extra install directory (also used if $MAINSTREAM_MODELS_DIR is set)
  --dest-only  install only into --dest (requires --dest; no runtime checkout writes)
  --only NAME  fetch/check one slot: yolo11n, yolo11n-seg, resnet50, omz
  --check      verify sha256 of files that are present; missing weights are OK
  --help       print this help (ctest / cpu-ci)

Installs into docs/research/inference/models/ and tests/models/ so B4
(`test_migraphx_functional`) and nvinfer functional tests can find them.
Weights are gitignored (*.onnx, docs/research/inference/models/); do not
git add -f.

Slots (docs/models-info/README.md, docs/research/inference/NOTES.md):
  Primary detector          yolo11n.onnx
  Secondary classifier      resnet50-v2-7.onnx
  Segmentation              yolo11n-seg.onnx
  PeopleNet-like detector   person-detection-retail-0013.onnx
                            (OMZ IR from storage.openvinotoolkit.org, Apache-2.0,
                             converted locally to ONNX)

Missing weights must not fail cpu-ci. Run this script on the AMD box.
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
    --dest)
        [ $# -ge 2 ] || {
            echo "fetch-models.sh: --dest needs a directory" >&2
            exit 2
        }
        EXTRA_DEST=$2
        shift 2
        ;;
    --dest-only)
        DEST_ONLY=1
        shift
        ;;
    --only)
        [ $# -ge 2 ] || {
            echo "fetch-models.sh: --only needs a model name" >&2
            exit 2
        }
        ONLY=$2
        shift 2
        ;;
    --check)
        CHECK_ONLY=1
        shift
        ;;
    -h | --help)
        usage
        exit 0
        ;;
    *)
        echo "fetch-models.sh: unknown argument: $1" >&2
        usage >&2
        exit 2
        ;;
    esac
done

case "$ONLY" in
"" | yolo11n | yolo11n-seg | resnet50 | omz) ;;
*)
    echo "fetch-models.sh: unknown --only model: $ONLY" >&2
    exit 2
    ;;
esac
if [ "$DEST_ONLY" -eq 1 ] && [ -z "$EXTRA_DEST" ]; then
    echo "fetch-models.sh: --dest-only requires --dest DIR" >&2
    exit 2
fi

need_cmd() {
    command -v "$1" >/dev/null 2>&1 || {
        echo "fetch-models.sh: missing $1" >&2
        exit 1
    }
}

file_sha256() {
    sha256sum "$1" | awk '{print $1}'
}

is_lfs_pointer() {
    # Git LFS pointer is a tiny text file, not the payload.
    sz=$(wc -c <"$1" | tr -d ' [:space:]')
    [ "$sz" -lt 1000 ]
}

install_into() {
    src=$1
    name=$2
    dest=$3
    [ -n "$dest" ] || return 0
    if [ "$DEST_ONLY" -eq 1 ] && [ "$dest" != "$EXTRA_DEST" ]; then
        return 0
    fi
    mkdir -p "$dest"
    if [ -f "$dest/$name" ] && [ "$(file_sha256 "$dest/$name")" = "$(file_sha256 "$src")" ]; then
        return 0
    fi
    if [ "$src" != "$dest/$name" ]; then
        ln -f "$src" "$dest/$name" 2>/dev/null || cp -f "$src" "$dest/$name"
    fi
}

install_model() {
    src=$1
    name=$2
    install_into "$src" "$name" "$DOCS_DEST"
    install_into "$src" "$name" "$TESTS_DEST"
    if [ -n "$EXTRA_DEST" ] && [ "$EXTRA_DEST" != "$DOCS_DEST" ] && [ "$EXTRA_DEST" != "$TESTS_DEST" ]; then
        install_into "$src" "$name" "$EXTRA_DEST"
    fi
}

find_existing() {
    name=$1
    for d in "$EXTRA_DEST" "$TESTS_DEST" "$DOCS_DEST"; do
        [ -n "$d" ] || continue
        if [ -f "$d/$name" ]; then
            printf '%s\n' "$d/$name"
            return 0
        fi
    done
    return 1
}

check_one() {
    name=$1
    expect=$2
    path=$(find_existing "$name" || true)
    if [ -z "$path" ]; then
        echo "ABSENT $name (ok — run scripts/fetch-models.sh to download)"
        return 0
    fi
    got=$(file_sha256 "$path")
    if [ "$got" = "$expect" ]; then
        echo "OK     $name  $got"
        return 0
    fi
    echo "MISMATCH $name" >&2
    echo "  path     $path" >&2
    echo "  expected $expect" >&2
    echo "  got      $got" >&2
    return 1
}

download() {
    url=$1
    out=$2
    echo "GET $url"
    curl -fL --retry 3 --retry-delay 2 --connect-timeout 30 -o "$out" "$url"
}

download_and_verify() {
    url=$1
    alt=$2
    out=$3
    expect=$4
    download "$url" "$out" || {
        if [ -n "$alt" ]; then
            echo "retry $alt"
            download "$alt" "$out"
        else
            return 1
        fi
    }
    if is_lfs_pointer "$out"; then
        if [ -n "$alt" ]; then
            echo "LFS pointer from $url, retry $alt"
            download "$alt" "$out"
        fi
    fi
    if is_lfs_pointer "$out"; then
        echo "fetch-models.sh: $out looks like a Git LFS pointer, not weights" >&2
        return 1
    fi
    got=$(file_sha256 "$out")
    if [ "$got" != "$expect" ]; then
        echo "fetch-models.sh: sha256 mismatch for $out" >&2
        echo "  expected $expect" >&2
        echo "  got      $got" >&2
        return 1
    fi
}

ensure_ov2onnx() {
    venv=$ROOT/.cache/fetch-models-ov2onnx
    py=
    if command -v python3.11 >/dev/null 2>&1; then
        py=$(command -v python3.11)
    elif command -v python3 >/dev/null 2>&1; then
        py=$(command -v python3)
    else
        echo "fetch-models.sh: python3.11 (or python3) required to convert OMZ IR → ONNX" >&2
        exit 1
    fi
    if [ ! -x "$venv/bin/python" ]; then
        mkdir -p "$ROOT/.cache"
        if command -v uv >/dev/null 2>&1; then
            uv venv --python "$py" "$venv" >&2
        else
            "$py" -m venv "$venv"
        fi
    fi
    if ! "$venv/bin/python" -c 'import importlib.metadata as m
import openvino, openvino2onnx, onnx
pins = {"openvino": "2026.4.0", "openvino2onnx": "1.1.0", "onnx": "1.23.0", "numpy": "2.1.3", "protobuf": "7.36.2"}
assert all(m.version(name) == version for name, version in pins.items())' 2>/dev/null; then
        echo "fetch-models.sh: installing pinned openvino2onnx (OMZ IR → ONNX)" >&2
        if command -v uv >/dev/null 2>&1; then
            uv pip install --python "$venv/bin/python" \
                "openvino==2026.4.0" "openvino2onnx==1.1.0" \
                "onnx==1.23.0" "numpy==2.1.3" "protobuf==7.36.2" >&2
        else
            "$venv/bin/pip" install --upgrade pip >&2
            "$venv/bin/pip" install \
                "openvino==2026.4.0" "openvino2onnx==1.1.0" \
                "onnx==1.23.0" "numpy==2.1.3" "protobuf==7.36.2" >&2
        fi
    fi
    printf '%s\n' "$venv/bin/python"
}

convert_omz_ir() {
    xml=$1
    onnx_out=$2
    py=$(ensure_ov2onnx)
    "$py" - "$xml" "$onnx_out" <<'PY'
import heapq, sys, types
from onnx import TensorProto
from onnx import helper as oh

class TensorDtypeMap:
    def __init__(self, np_dtype, name=""):
        import numpy as np
        self.np_dtype = np.dtype(np_dtype)
        self.name = name

TENSOR_TYPE_MAP = {}
for attr in dir(TensorProto):
    if attr.startswith("_") or not attr.isupper():
        continue
    val = getattr(TensorProto, attr)
    if not isinstance(val, int) or val == 0:
        continue
    try:
        npdt = oh.tensor_dtype_to_np_dtype(val)
    except Exception:
        continue
    TENSOR_TYPE_MAP[int(val)] = TensorDtypeMap(npdt, name="tensor(%s)" % attr.lower())

mapping = types.ModuleType("onnx.mapping")
mapping.TENSOR_TYPE_MAP = TENSOR_TYPE_MAP
sys.modules["onnx.mapping"] = mapping

from openvino2onnx import convert
import onnx

def expose_raw_ssd_heads(model):
    # OMZ's final DetectionOutput is an OpenVINO postprocessor, not an ONNX
    # operator. Its three inputs are the actual SSD model outputs. Export
    # them in loc/conf/prior order so MIGraphX can compile the detector body.
    heads = [node for node in model.graph.node if node.op_type == "DetectionOutput"]
    if len(heads) != 1 or len(heads[0].input) != 3:
        raise ValueError("expected one three-input OMZ DetectionOutput")
    head = heads[0]
    inferred = onnx.shape_inference.infer_shapes(model, strict_mode=False)
    values = {value.name: value for value in inferred.graph.value_info}
    expected = ([1, 32640], [1, 16320], [1, 2, 32640])
    outputs = []
    for name, shape in zip(head.input, expected):
        value = values.get(name)
        if value is None or value.type.tensor_type.elem_type != TensorProto.FLOAT or \
           [dim.dim_value for dim in value.type.tensor_type.shape.dim] != shape:
            raise ValueError("unexpected OMZ SSD raw head: " + name)
        outputs.append(value)
    nodes = [node for node in model.graph.node if node is not head]
    model.graph.ClearField("node")
    model.graph.node.extend(nodes)
    model.graph.ClearField("output")
    model.graph.output.extend(outputs)
    onnx.checker.check_model(model)
    onnx.shape_inference.infer_shapes(model, strict_mode=True)

def canonicalize_nodes(graph):
    # openvino2onnx emits ready nodes (particularly Constants) in hash-set
    # order. Sort the same DAG topologically with a stable lexical tie-break,
    # preserving every dependency and all node/weight bytes.
    nodes = list(graph.node)
    producers = {}
    for index, node in enumerate(nodes):
        for value in node.output:
            if value:
                if value in producers:
                    raise ValueError("duplicate ONNX value: " + value)
                producers[value] = index
    edges = [set() for _ in nodes]
    indegree = [0] * len(nodes)
    for index, node in enumerate(nodes):
        for value in node.input:
            parent = producers.get(value)
            if parent is not None and index not in edges[parent]:
                edges[parent].add(index)
                indegree[index] += 1
    keys = [(node.name, node.op_type, tuple(node.output),
             node.SerializeToString(deterministic=True)) for node in nodes]
    ready = [(keys[index], index) for index, count in enumerate(indegree) if count == 0]
    heapq.heapify(ready)
    ordered = []
    while ready:
        _, index = heapq.heappop(ready)
        ordered.append(nodes[index])
        for child in edges[index]:
            indegree[child] -= 1
            if indegree[child] == 0:
                heapq.heappush(ready, (keys[child], child))
    if len(ordered) != len(nodes):
        raise ValueError("ONNX graph has a cycle")
    graph.ClearField("node")
    graph.node.extend(ordered)

src, dst = sys.argv[1], sys.argv[2]
model = convert(src, print_passes=False, target_opset=13, strict=False)
expose_raw_ssd_heads(model)
canonicalize_nodes(model.graph)
with open(dst, "wb") as output:
    output.write(model.SerializeToString(deterministic=True))
print("converted", src, "->", dst)
PY
}

if [ "$CHECK_ONLY" -eq 1 ]; then
    need_cmd sha256sum
    fail=0
    if [ -z "$ONLY" ] || [ "$ONLY" = yolo11n ]; then
        check_one yolo11n.onnx "$YOLO11N_SHA256" || fail=1
    fi
    if [ -z "$ONLY" ] || [ "$ONLY" = yolo11n-seg ]; then
        check_one yolo11n-seg.onnx "$YOLO11N_SEG_SHA256" || fail=1
    fi
    if [ -z "$ONLY" ] || [ "$ONLY" = resnet50 ]; then
        check_one resnet50-v2-7.onnx "$RESNET50_SHA256" || fail=1
    fi
    if [ -z "$ONLY" ] || [ "$ONLY" = omz ]; then
        check_one person-detection-retail-0013.onnx "$OMZ_ONNX_SHA256" || fail=1
    fi
    exit "$fail"
fi

need_cmd curl
need_cmd sha256sum
if [ "$DEST_ONLY" -eq 0 ]; then
    mkdir -p "$DOCS_DEST" "$TESTS_DEST"
fi
WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/fetch-models.XXXXXX")
trap 'rm -rf "$WORKDIR"' EXIT

fetch_direct() {
    name=$1
    expect=$2
    url=$3
    alt=$4
    existing=$(find_existing "$name" || true)
    if [ -n "$existing" ] && [ "$(file_sha256 "$existing")" = "$expect" ]; then
        echo "have $name"
        install_model "$existing" "$name"
        return 0
    fi
    download_and_verify "$url" "$alt" "$WORKDIR/$name" "$expect"
    install_model "$WORKDIR/$name" "$name"
    echo "ok $name"
}

if [ -z "$ONLY" ] || [ "$ONLY" = yolo11n ]; then
    fetch_direct yolo11n.onnx "$YOLO11N_SHA256" "$YOLO11N_URL" ""
fi
if [ -z "$ONLY" ] || [ "$ONLY" = yolo11n-seg ]; then
    fetch_direct yolo11n-seg.onnx "$YOLO11N_SEG_SHA256" "$YOLO11N_SEG_URL" ""
fi
if [ -z "$ONLY" ] || [ "$ONLY" = resnet50 ]; then
    fetch_direct resnet50-v2-7.onnx "$RESNET50_SHA256" "$RESNET50_URL" "$RESNET50_URL_ALT"
fi

if [ -z "$ONLY" ] || [ "$ONLY" = omz ]; then
    omz_name=person-detection-retail-0013.onnx
    existing=$(find_existing "$omz_name" || true)
    if [ -n "$existing" ] && [ "$(file_sha256 "$existing")" = "$OMZ_ONNX_SHA256" ]; then
        echo "have $omz_name"
        install_model "$existing" "$omz_name"
    else
        download_and_verify "$OMZ_XML_URL" "" "$WORKDIR/person-detection-retail-0013.xml" "$OMZ_XML_SHA256"
        download_and_verify "$OMZ_BIN_URL" "" "$WORKDIR/person-detection-retail-0013.bin" "$OMZ_BIN_SHA256"
        # Converter reads weights next to the XML.
        convert_omz_ir "$WORKDIR/person-detection-retail-0013.xml" "$WORKDIR/$omz_name"
        got=$(file_sha256 "$WORKDIR/$omz_name")
        if [ "$got" != "$OMZ_ONNX_SHA256" ]; then
            echo "fetch-models.sh: OMZ ONNX sha256 mismatch after IR convert" >&2
            echo "  expected $OMZ_ONNX_SHA256" >&2
            echo "  got      $got" >&2
            echo "  pin openvino==2026.4.0 openvino2onnx==1.1.0 onnx==1.23.0 target_opset=13" >&2
            exit 1
        fi
        install_model "$WORKDIR/$omz_name" "$omz_name"
        echo "ok $omz_name (OMZ IR → ONNX)"
    fi
fi

echo
if [ "$DEST_ONLY" -eq 1 ]; then
    echo "Requested model installed: $EXTRA_DEST"
else
    echo "Model matrix installed:"
    echo "  $DOCS_DEST"
    echo "  $TESTS_DEST"
    if [ -n "$EXTRA_DEST" ]; then
        echo "  $EXTRA_DEST"
    fi
fi
echo "Hashes: docs/models-info/README.md"
echo "B4: ctest --test-dir build -R provider_migraphx_functional --output-on-failure"
