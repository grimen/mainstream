# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Metadata contracts exercised by the pinned Python sample suite.

The tracker and optical-flow layouts below are transcribed from the public
nvds_tracker_meta.h and nvds_opticalflow_meta.h headers, not binding internals.
"""

import ctypes
import pathlib
import sys

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402


class PastFrame(ctypes.Structure):
    _fields_ = [
        ("frameNum", ctypes.c_uint32),
        ("tBbox", pyds.NvOSD_RectParams),
        ("confidence", ctypes.c_float),
        ("age", ctypes.c_uint32),
        ("trackerState", ctypes.c_int),
        ("visibility", ctypes.c_float),
        ("ptWorldFeet", ctypes.c_float * 2),
    ]


class PastObject(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(PastFrame)),
        ("numObj", ctypes.c_uint32),
        ("numAllocated", ctypes.c_uint32),
        ("uniqueId", ctypes.c_uint64),
        ("classId", ctypes.c_uint16),
        ("objLabel", ctypes.c_char * 128),
    ]


class PastStream(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(PastObject)),
        ("streamID", ctypes.c_uint32),
        ("surfaceStreamID", ctypes.c_uint64),
        ("numAllocated", ctypes.c_uint32),
        ("numFilled", ctypes.c_uint32),
    ]


class PastBatch(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(PastStream)),
        ("numAllocated", ctypes.c_uint32),
        ("numFilled", ctypes.c_uint32),
        ("priv_data", ctypes.c_void_p),
    ]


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


def check_tracker():
    frames = (PastFrame * 1)()
    frames[0].frameNum = 37
    frames[0].tBbox.left, frames[0].tBbox.width = 2.5, 10.0
    frames[0].confidence = 0.75
    frames[0].age = 9
    objects = (PastObject * 1)()
    objects[0].list = frames
    objects[0].numObj = 1
    objects[0].uniqueId = 2**40 + 3
    objects[0].classId = 2
    objects[0].objLabel = b"car"
    streams = (PastStream * 1)()
    streams[0].list = objects
    streams[0].streamID = 4
    streams[0].surfaceStreamID = 2**35
    streams[0].numFilled = 1
    batch = PastBatch(streams, 1, 1, None)
    view = pyds.NvDsTargetMiscDataBatch.cast(ctypes.addressof(batch))
    (stream,) = pyds.NvDsTargetMiscDataBatch.list(view)
    (obj,) = pyds.NvDsTargetMiscDataStream.list(stream)
    (frame,) = pyds.NvDsTargetMiscDataObject.list(obj)
    assert (stream.streamID, stream.surfaceStreamID) == (4, 2**35)
    assert (obj.numObj, obj.uniqueId, obj.classId, obj.objLabel) == (1, 2**40 + 3, 2, "car")
    assert (frame.frameNum, frame.age, frame.confidence) == (37, 9, 0.75)
    assert (frame.tBbox.left, frame.tBbox.width) == (2.5, 10.0)


def check_flow():
    raw = (ctypes.c_int16 * 8)(1, -2, 3, -4, 5, -6, 7, -8)
    meta = OpticalFlow(2, 2, 4, 0, 37, ctypes.addressof(raw), None, None, None)
    view = pyds.NvDsOpticalFlowMeta.cast(ctypes.addressof(meta))
    values = pyds.get_optical_flow_vectors(view)
    assert (view.rows, view.cols, view.frame_num) == (2, 2, 37)
    assert isinstance(values, np.ndarray) and values.dtype == np.float32
    assert values.reshape(2, 2, 2).tolist() == [[[1, -2], [3, -4]], [[5, -6], [7, -8]]]
    meta.mv_size = 1
    try:
        pyds.get_optical_flow_vectors(view)
    except ValueError as exc:
        assert "expected 4-byte NvOFFlowVector" in str(exc)
    else:
        raise AssertionError("accepted metadata that is not an NvOFFlowVector grid")


def check_latency():
    buffer = pyds._test_gst_buffer_with_batch(1)
    try:
        assert pyds.nvds_measure_buffer_latency(buffer) == []
    finally:
        pyds._test_gst_buffer_unref(buffer)


if __name__ == "__main__":
    check_tracker()
    check_flow()
    check_latency()
    print("pyds tracker and optical-flow views passed")
