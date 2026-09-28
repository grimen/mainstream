# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Upstream probes receive only metadata they cast, with live frame links."""

import ctypes
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402

fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
for name in (
    "pyds_suite_keep_flow_meta",
    "pyds_suite_attach_unlinked_preprocess_meta",
    "pyds_suite_link_preprocess_frames",
    "pyds_suite_attach_image_object",
    "pyds_suite_capture_flow_meta",
    "pyds_suite_restore_flow_meta",
):
    fn = getattr(fixture, name)
    fn.argtypes = [ctypes.c_void_p]
    fn.restype = ctypes.c_uint


class OpticalFlow(ctypes.Structure):
    _fields_ = [
        ("rows", ctypes.c_uint),
        ("cols", ctypes.c_uint),
        ("mv_size", ctypes.c_uint),
        ("cost_size", ctypes.c_uint),
        ("frame_num", ctypes.c_ulong),
        ("data", ctypes.c_void_p),
        ("cost", ctypes.c_void_p),
        ("priv", ctypes.c_void_p),
        ("reserved", ctypes.c_void_p),
    ]


def buffer_with_frame():
    buffer = pyds._test_gst_buffer_with_batch(1)
    batch = pyds.gst_buffer_get_nvds_batch_meta(buffer)
    frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
    frame.frame_num = 37
    frame.source_id = 4
    pyds.nvds_add_frame_meta_to_batch(batch, frame)
    return buffer, batch, frame


def check_flow():
    buffer, batch, frame = buffer_with_frame()
    vectors = (ctypes.c_int16 * 2)(3, -2)
    flow = OpticalFlow(1, 1, 4, 0, 37, ctypes.addressof(vectors), None, None, None)
    try:
        unrelated = pyds.nvds_acquire_user_meta_from_pool(batch)
        unrelated.base_meta.meta_type = pyds.NvDsMetaType.NVDS_USER_META
        pyds.nvds_add_user_meta_to_frame(frame, unrelated)
        user = pyds.nvds_acquire_user_meta_from_pool(batch)
        user.base_meta.meta_type = pyds.NvDsMetaType.NVDS_OPTICAL_FLOW_META
        user.user_meta_data = ctypes.addressof(flow)
        pyds.nvds_add_user_meta_to_frame(frame, user)
        assert fixture.pyds_suite_keep_flow_meta(buffer) == 1
        assert frame.frame_user_meta_list.next is None
        selected = pyds.NvDsUserMeta.cast(frame.frame_user_meta_list.data)
        assert selected.base_meta.meta_type == pyds.NvDsMetaType.NVDS_OPTICAL_FLOW_META
        assert pyds.get_optical_flow_vectors(selected.user_meta_data).tolist() == [3, -2]
        assert fixture.pyds_suite_capture_flow_meta(buffer) == 1
        vectors[0] = 99  # the captured flow must own its own vector bytes
    finally:
        pyds._test_gst_buffer_unref(buffer)
    output, _batch, frame = buffer_with_frame()
    try:
        assert fixture.pyds_suite_restore_flow_meta(output) == 1
        selected = pyds.NvDsUserMeta.cast(frame.frame_user_meta_list.data)
        assert pyds.get_optical_flow_vectors(selected.user_meta_data).tolist() == [3, -2]
    finally:
        pyds._test_gst_buffer_unref(output)


def check_preprocess():
    buffer, batch, frame = buffer_with_frame()
    try:
        assert fixture.pyds_suite_attach_unlinked_preprocess_meta(buffer) == 1
        user = pyds.NvDsUserMeta.cast(batch.batch_user_meta_list.data)
        pre = pyds.GstNvDsPreProcessBatchMeta.cast(user.user_meta_data)
        assert pre.roi_vector[0].frame_meta is None
        assert fixture.pyds_suite_link_preprocess_frames(buffer) == 1
        linked = pre.roi_vector[0].frame_meta
        assert (linked.frame_num, linked.source_id) == (frame.frame_num, frame.source_id)
    finally:
        pyds._test_gst_buffer_unref(buffer)


def check_image():
    buffer, _batch, frame = buffer_with_frame()
    try:
        assert fixture.pyds_suite_attach_image_object(buffer) == 1
        assert frame.num_obj_meta == 1
        obj = pyds.NvDsObjectMeta.cast(frame.obj_meta_list.data)
        assert obj.class_id == 2 and 0.3 < obj.confidence < 0.4
    finally:
        pyds._test_gst_buffer_unref(buffer)


if __name__ == "__main__":
    check_flow()
    check_preprocess()
    check_image()
    print("probe metadata selection, ROI frame link, and image object passed")
