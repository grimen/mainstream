# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Pinned, unmodified SSD Python parser consumes native tensor metadata."""

import ctypes
import os
import pathlib
import sys

sys.dont_write_bytecode = True  # keep the pinned upstream checkout untouched
root = pathlib.Path(__file__).parents[2]
sys.path.insert(0, str(root / "src/bindings"))
import pyds  # noqa: E402

source = os.environ.get("DEEPSTREAM_PYTHON_APPS_SSD")
if not source:
    print("SKIP: separately pinned upstream SSD parser source unavailable")
    raise SystemExit(0)
app = pathlib.Path(source) / "apps/deepstream-ssd-parser"
if not app.is_dir():
    print("SKIP: upstream SSD parser source unavailable")
    raise SystemExit(0)
sys.path.insert(0, str(app))
import ssd_parser  # noqa: E402

fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
fixture.pyds_suite_ssd_tensor.restype = ctypes.c_void_p
meta = pyds.NvDsInferTensorMeta.cast(fixture.pyds_suite_ssd_tensor())
assert meta.num_output_layers == 4
layers = [pyds.get_nvds_LayerInfo(meta, i) for i in range(meta.num_output_layers)]
assert [layer.layerName for layer in layers] == [
    "num_detections",
    "detection_scores",
    "detection_classes",
    "detection_boxes",
]
assert layers[3].inferDims.d[0] == 4
assert abs(pyds.get_detections(layers[1].buffer, 0) - 0.95) < 1e-6

objects = ssd_parser.nvds_infer_parse_custom_tf_ssd(
    layers,
    ssd_parser.DetectionParam(91, 0.5),
    ssd_parser.BoxSizeParam(1080, 1920, 1, 1),
    ssd_parser.NmsParam(),
)
assert len(objects) == 1
obj = objects[0]
assert obj.classId == 2 and abs(obj.detectionConfidence - 0.95) < 1e-6
assert abs(obj.left - 0.2) < 1e-6 and abs(obj.width - 0.5) < 1e-6
print("pyds SSD tensor parser passed")
