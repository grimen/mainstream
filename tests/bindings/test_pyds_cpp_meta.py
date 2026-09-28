# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Public C++ analytics/preprocess metadata as seen by unchanged Python apps."""

import ctypes
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402

fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
for name in (
    "pyds_suite_analytics_obj",
    "pyds_suite_analytics_frame",
    "pyds_suite_preprocess_batch",
):
    getattr(fixture, name).restype = ctypes.c_void_p

obj = pyds.NvDsAnalyticsObjInfo.cast(fixture.pyds_suite_analytics_obj())
assert obj.roiStatus == ["roi-a"] and obj.lcStatus == ["line-a"]
assert obj.dirStatus == "north"

frame = pyds.NvDsAnalyticsFrameMeta.cast(fixture.pyds_suite_analytics_frame())
assert frame.objInROIcnt == {"roi-a": 3}
assert frame.objLCCurrCnt == {"line-a": 2}
assert frame.ocStatus == {"roi-a": True} and frame.ocStatus["roi-a"] is True
assert frame.objCnt == {2: 4}

pre = pyds.GstNvDsPreProcessBatchMeta.cast(fixture.pyds_suite_preprocess_batch())
(roi,) = pre.roi_vector
assert (roi.roi.left, roi.roi.top, roi.roi.width, roi.roi.height) == (2.5, 4, 20, 10)
assert (roi.frame_meta.frame_num, roi.frame_meta.source_id) == (37, 4)
print("pyds C++ analytics/preprocess views passed")
