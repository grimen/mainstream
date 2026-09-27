# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Synthetic tensor and segmentation metadata survive a native buffer copy."""

import ctypes
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402

fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
attach = fixture.pyds_suite_attach_fixed_meta
attach.argtypes = [ctypes.c_void_p, ctypes.c_int]
attach.restype = ctypes.c_uint


def check(kind, meta_type):
    original = pyds._test_gst_buffer_with_batch(1)
    copied = None
    try:
        batch = pyds.gst_buffer_get_nvds_batch_meta(original)
        frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
        pyds.nvds_add_frame_meta_to_batch(batch, frame)
        if kind == 1:
            unrelated = pyds.nvds_acquire_user_meta_from_pool(batch)
            unrelated.base_meta.meta_type = pyds.NvDsMetaType.NVDS_USER_META
            pyds.nvds_add_user_meta_to_frame(frame, unrelated)
        assert attach(original, kind) == 1
        if kind == 1:
            # The pinned SSD callback never advances past a non-tensor node.
            assert frame.frame_user_meta_list.next is None
        copied = pyds._test_gst_buffer_copy(original)
        other_batch = pyds.gst_buffer_get_nvds_batch_meta(copied)
        other_frame = pyds.NvDsFrameMeta.cast(other_batch.frame_meta_list.data)
        user = pyds.NvDsUserMeta.cast(other_frame.frame_user_meta_list.data)
        assert user.base_meta.meta_type == meta_type
        pyds._test_gst_buffer_unref(original)
        original = None
        if kind == 1:
            tensor = pyds.NvDsInferTensorMeta.cast(user.user_meta_data)
            assert tensor.num_output_layers == 4
            score = pyds.get_nvds_LayerInfo(tensor, 1)
            assert abs(pyds.get_detections(score.buffer, 0) - 0.95) < 1e-6
        else:
            import numpy as np

            seg = pyds.NvDsInferSegmentationMeta.cast(user.user_meta_data)
            mask = np.asarray(pyds.get_segmentation_masks(seg))
            assert mask.shape == (16, 16)
            assert (int(mask[0, 0]), int(mask[0, 15])) == (0, 1)
    finally:
        if copied:
            pyds._test_gst_buffer_unref(copied)
        if original:
            pyds._test_gst_buffer_unref(original)


check(1, pyds.NvDsMetaType.NVDSINFER_TENSOR_OUTPUT_META)
check(2, pyds.NVDSINFER_SEGMENTATION_META)
print("fixed tensor/segmentation metadata copy and release passed")
