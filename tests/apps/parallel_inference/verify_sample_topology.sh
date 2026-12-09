#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail
[[ $# -eq 1 ]] || { echo "usage: $0 REPO_ROOT" >&2; exit 2; }
repo_root=$(realpath "$1")
app="$repo_root/src/apps/reference_apps/deepstream_parallel_inference_app/tritonclient/sample/apps/deepstream-parallel-infer/deepstream_parallel_infer_app.cpp"
osd="$repo_root/src/apps/common/src/deepstream_osd_bin.c"

[[ $(grep -Fc 'NvDsInstanceBin *instance_bin = &appCtx->pipeline.instance_bins[0];' "$app") -eq 1 ]] || {
  echo "sample no longer selects exactly one processing instance" >&2; exit 1;
}
[[ $(grep -Fc 'osd_sink_pad = gst_element_get_static_pad(instance_bin->osd_bin.nvosd, "sink");' "$app") -eq 1 ]] || {
  echo "sample merged-output probe topology changed" >&2; exit 1;
}
[[ $(grep -Fc 'gst_pad_add_probe(osd_sink_pad, GST_PAD_PROBE_TYPE_BUFFER,' "$app") -eq 1 ]] || {
  echo "sample merged-output probe registration changed" >&2; exit 1;
}
[[ $(grep -Fc 'gst_element_factory_make (NVDS_ELEM_OSD, "nvosd0")' "$osd") -eq 1 ]] || {
  echo "common OSD element identity changed" >&2; exit 1;
}
echo "PASS: sample has one merged output at nvosd0:sink"
