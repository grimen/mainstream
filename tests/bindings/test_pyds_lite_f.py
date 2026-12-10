# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""F1–F4 on a bare `import pyds_lite` (no `pyds` import).

Event, tensor, tracker, and analytics values are allocated by the C/C++ shim
and read back through the shipped views. Latency numbers come from
nvds_measure_buffer_latency, not from a Python constant.
"""

import ctypes
import os
import pathlib
import re
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds_lite  # noqa: E402

assert "pyds" not in sys.modules, "pyds_lite must not import the pyds package"


def check_names():
    needed = (
        "NvDsEventMsgMeta",
        "NvDsVehicleObject",
        "NvDsPersonObject",
        "NvDsEventType",
        "NvDsObjectType",
        "alloc_nvds_event_msg_meta",
        "alloc_nvds_vehicle_object",
        "alloc_nvds_person_object",
        "generate_ts_rfc3339",
        "NvDsInferTensorMeta",
        "NvDsInferLayerInfo",
        "get_nvds_LayerInfo",
        "NvDsTargetMiscDataBatch",
        "NvDsTargetMiscDataStream",
        "NvDsTargetMiscDataObject",
        "NvDsTargetMiscDataFrame",
        "NvDsAnalyticsObjInfo",
        "NvDsAnalyticsFrameMeta",
        "gst_buffer_add_nvds_meta",
        "nvds_measure_buffer_latency",
        "nvds_set_input_system_timestamp",
        "nvds_add_reference_timestamp_meta",
        "configure_source_for_ntp_sync",
        "NvDsFrameLatencyInfo",
    )
    missing = [name for name in needed if not hasattr(pyds_lite, name)]
    assert not missing, f"pyds_lite is missing F1–F4 names: {missing}"


def check_event(kind):
    original = pyds_lite._test_gst_buffer_with_batch(1)
    copy = None
    try:
        batch = pyds_lite.gst_buffer_get_nvds_batch_meta(original)
        frame = pyds_lite.nvds_acquire_frame_meta_from_pool(batch)
        pyds_lite.nvds_add_frame_meta_to_batch(batch, frame)
        user = pyds_lite.nvds_acquire_user_meta_from_pool(batch)
        event = pyds_lite.alloc_nvds_event_msg_meta(user)
        assert event and pyds_lite.get_ptr(user.user_meta_data) == pyds_lite.get_ptr(event)
        event.bbox.top = 12.5
        event.bbox.left = 14.25
        event.frameId = 37
        event.trackingId = 2**40 + 3
        event.confidence = 0.75
        event.sensorStr = "sensor-385"
        event.objectId = "obj-385"
        event.ts = pyds_lite.alloc_buffer(33)
        pyds_lite.generate_ts_rfc3339(event.ts, 33)
        stamp = pyds_lite.get_string(event.ts)
        assert re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ", stamp), stamp

        if kind == "vehicle":
            event.objType = pyds_lite.NvDsObjectType.NVDS_OBJECT_TYPE_VEHICLE
            event.type = pyds_lite.NvDsEventType.NVDS_EVENT_MOVING
            obj = pyds_lite.alloc_nvds_vehicle_object()
            obj.type = "sedan"
            obj.make = "Bugatti"
            obj.model = "chiron"
            obj.color = "blue"
            obj.region = "CA"
            obj.license = "385"
            event.extMsg = obj
        else:
            event.objType = pyds_lite.NvDsObjectType.NVDS_OBJECT_TYPE_PERSON
            event.type = pyds_lite.NvDsEventType.NVDS_EVENT_ENTRY
            obj = pyds_lite.alloc_nvds_person_object()
            obj.age = 45
            obj.gender = "male"
            obj.hair = "black"
            obj.cap = "none"
            obj.apparel = "coat"
            event.extMsg = obj
        event.extMsgSize = sys.getsizeof(type(obj))

        user.base_meta.meta_type = pyds_lite.NvDsMetaType.NVDS_EVENT_MSG_META
        pyds_lite.nvds_add_user_meta_to_frame(frame, user)
        copy = pyds_lite._test_gst_buffer_copy(original)
        copied_batch = pyds_lite.gst_buffer_get_nvds_batch_meta(copy)
        copied_frame = pyds_lite.NvDsFrameMeta.cast(copied_batch.frame_meta_list.data)
        copied_user = pyds_lite.NvDsUserMeta.cast(copied_frame.frame_user_meta_list.data)
        copied_event = pyds_lite.NvDsEventMsgMeta.cast(copied_user.user_meta_data)
        assert pyds_lite.get_ptr(copied_event) != pyds_lite.get_ptr(event)
        assert copied_event.sensorStr == "sensor-385"
        assert copied_event.objectId == "obj-385"
        assert pyds_lite.get_string(copied_event.ts) == stamp
        copied_obj = type(obj).cast(copied_event.extMsg)
        assert pyds_lite.get_ptr(copied_obj) != pyds_lite.get_ptr(obj)
        if kind == "vehicle":
            assert (copied_obj.type, copied_obj.make, copied_obj.model) == (
                "sedan",
                "Bugatti",
                "chiron",
            )
            assert (copied_obj.color, copied_obj.region, copied_obj.license) == (
                "blue",
                "CA",
                "385",
            )
        else:
            assert (copied_obj.age, copied_obj.gender, copied_obj.hair) == (45, "male", "black")
            assert (copied_obj.cap, copied_obj.apparel) == ("none", "coat")
    finally:
        if copy:
            pyds_lite._test_gst_buffer_unref(copy)
        pyds_lite._test_gst_buffer_unref(original)


def check_tensor():
    ptr = pyds_lite._test_alloc_tensor()
    try:
        meta = pyds_lite.NvDsInferTensorMeta.cast(ptr)
        assert meta.unique_id == 3
        assert meta.num_output_layers == 1
        assert pyds_lite.get_ptr(meta.out_buf_ptrs_dev) != 0
        layer = pyds_lite.get_nvds_LayerInfo(meta, 0)
        assert isinstance(layer, pyds_lite.NvDsInferLayerInfo)
        assert layer.layerName == "probe"
        assert layer.dataType == 0  # NvDsInferDataType FLOAT, written by the allocator
        assert not layer.isInput
        assert layer.inferDims.numDims == 1
        assert list(layer.inferDims.d) == [3]
        assert layer.dims.numElements == 3
        vals = [pyds_lite.get_detections(layer.buffer, i) for i in range(3)]
        assert [abs(v - e) < 1e-6 for v, e in zip(vals, (0.25, 0.5, 0.75))] == [True, True, True]
    finally:
        pyds_lite._test_free_tensor(ptr)


class _PastFrame(ctypes.Structure):
    _fields_ = [
        ("frameNum", ctypes.c_uint32),
        ("tBbox", pyds_lite.NvOSD_RectParams),
        ("confidence", ctypes.c_float),
        ("age", ctypes.c_uint32),
        ("trackerState", ctypes.c_int),
        ("visibility", ctypes.c_float),
        ("ptWorldFeet", ctypes.c_float * 2),
    ]


class _PastObject(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(_PastFrame)),
        ("numObj", ctypes.c_uint32),
        ("numAllocated", ctypes.c_uint32),
        ("uniqueId", ctypes.c_uint64),
        ("classId", ctypes.c_uint16),
        ("objLabel", ctypes.c_char * 128),
    ]


class _PastStream(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(_PastObject)),
        ("streamID", ctypes.c_uint32),
        ("surfaceStreamID", ctypes.c_uint64),
        ("numAllocated", ctypes.c_uint32),
        ("numFilled", ctypes.c_uint32),
    ]


class _PastBatch(ctypes.Structure):
    _fields_ = [
        ("list", ctypes.POINTER(_PastStream)),
        ("numAllocated", ctypes.c_uint32),
        ("numFilled", ctypes.c_uint32),
        ("priv_data", ctypes.c_void_p),
    ]


def check_tracker():
    frames = (_PastFrame * 1)()
    frames[0].frameNum = 37
    frames[0].tBbox.left, frames[0].tBbox.width = 2.5, 10.0
    frames[0].confidence = 0.75
    frames[0].age = 9
    objects = (_PastObject * 1)()
    objects[0].list = frames
    objects[0].numObj = 1
    objects[0].uniqueId = 2**40 + 3
    objects[0].classId = 2
    objects[0].objLabel = b"car"
    streams = (_PastStream * 1)()
    streams[0].list = objects
    streams[0].streamID = 4
    streams[0].surfaceStreamID = 2**35
    streams[0].numFilled = 1
    batch = _PastBatch(streams, 1, 1, None)
    view = pyds_lite.NvDsTargetMiscDataBatch.cast(ctypes.addressof(batch))
    (stream,) = pyds_lite.NvDsTargetMiscDataBatch.list(view)
    (obj,) = pyds_lite.NvDsTargetMiscDataStream.list(stream)
    (frame,) = pyds_lite.NvDsTargetMiscDataObject.list(obj)
    assert (stream.streamID, stream.surfaceStreamID) == (4, 2**35)
    assert (obj.numObj, obj.uniqueId, obj.classId, obj.objLabel) == (1, 2**40 + 3, 2, "car")
    assert (frame.frameNum, frame.age, frame.confidence) == (37, 9, 0.75)
    assert (frame.tBbox.left, frame.tBbox.width) == (2.5, 10.0)


def check_analytics():
    obj = pyds_lite.NvDsAnalyticsObjInfo.cast(pyds_lite._test_analytics_obj())
    assert obj.roiStatus == ["gate"]
    assert obj.ocStatus == ["crowd"] and obj.lcStatus == ["door"]
    assert obj.dirStatus == "east" and obj.objStatus == "moving"
    assert obj.unique_id == 9
    frame = pyds_lite.NvDsAnalyticsFrameMeta.cast(pyds_lite._test_analytics_frame())
    assert frame.ocStatus == {"gate": True} and frame.ocStatus["gate"] is True
    assert frame.objInROIcnt == {"gate": 5}
    assert frame.objLCCurrCnt == {"door": 2}
    assert frame.objLCCumCnt == {"door": 11}
    assert frame.objCnt == {3: 8}
    assert frame.unique_id == 9


def check_add_meta():
    buf = pyds_lite._test_gst_buffer_new()
    copy = None
    try:
        batch = pyds_lite.NvDsBatchMeta(2)
        added = pyds_lite.gst_buffer_add_nvds_meta(
            buf,
            batch,
            None,
            pyds_lite._nvds_batch_meta_copy_func(),
            pyds_lite._nvds_batch_meta_release_func(),
        )
        assert added
        got = pyds_lite.gst_buffer_get_nvds_batch_meta(buf)
        assert got and pyds_lite.get_ptr(got) == pyds_lite.get_ptr(batch)
        frame = pyds_lite.nvds_acquire_frame_meta_from_pool(batch)
        frame.frame_num = 11
        frame.source_id = 3
        pyds_lite.nvds_add_frame_meta_to_batch(batch, frame)
        copy = pyds_lite._test_gst_buffer_copy(buf)
        copied = pyds_lite.gst_buffer_get_nvds_batch_meta(copy)
        assert copied and pyds_lite.get_ptr(copied) != pyds_lite.get_ptr(batch)
        cframe = pyds_lite.NvDsFrameMeta.cast(copied.frame_meta_list.data)
        assert (cframe.frame_num, cframe.source_id) == (11, 3)
    finally:
        if copy:
            pyds_lite._test_gst_buffer_unref(copy)
        pyds_lite._test_gst_buffer_unref(buf)


def check_latency_empty():
    buffer = pyds_lite._test_gst_buffer_with_batch(1)
    try:
        assert pyds_lite.nvds_measure_buffer_latency(buffer) == []
    finally:
        pyds_lite._test_gst_buffer_unref(buffer)


def check_latency_measured():
    buffer = pyds_lite._test_gst_buffer_with_batch(1)
    try:
        batch = pyds_lite.gst_buffer_get_nvds_batch_meta(buffer)
        frame = pyds_lite.nvds_acquire_frame_meta_from_pool(batch)
        frame.source_id = 7
        frame.frame_num = 42
        pyds_lite.nvds_add_frame_meta_to_batch(batch, frame)
        user = pyds_lite.nvds_set_input_system_timestamp(buffer, "nvv4l2decoder")
        assert user, "set_input must attach latency meta when measurement is enabled"
        pyds_lite._test_latency_set_ids(user, 7, 42)
        pyds_lite.nvds_add_reference_timestamp_meta(buffer, "nvv4l2decoder", 42)
        stamp = pyds_lite._test_latency_in_timestamp(user)
        assert stamp > 0
        time.sleep(0.03)
        infos = pyds_lite.nvds_measure_buffer_latency(buffer)
        assert len(infos) == 1
        info = infos[0]
        assert isinstance(info, pyds_lite.NvDsFrameLatencyInfo)
        assert (info.source_id, info.frame_num) == (7, 42)
        assert info.comp_in_timestamp == stamp
        # Milliseconds since the decoder stamp. The value is computed in C;
        # the sleep only proves it is not a hardcoded zero.
        assert 15.0 <= info.latency < 5000.0
    finally:
        pyds_lite._test_gst_buffer_unref(buffer)


def check_ntp():
    src = pyds_lite._test_make_ntp_src()
    try:
        assert pyds_lite._test_ntp_sync_value(src) == 0
        pyds_lite.configure_source_for_ntp_sync(src)
        assert pyds_lite._test_ntp_sync_value(src) == 1
    finally:
        pyds_lite._test_gst_object_unref(src)
    fake = pyds_lite._test_make_fakesrc()
    assert fake
    try:
        pyds_lite.configure_source_for_ntp_sync(fake)
        assert pyds_lite._test_ntp_sync_value(fake) == -1
    finally:
        pyds_lite._test_gst_object_unref(fake)


def main():
    # Latency switches are read once, at the first latency call, and cached
    # (src/libs/gst_helper/HIDDEN-API.md), so enable measurement up front.
    os.environ["NVDS_ENABLE_LATENCY_MEASUREMENT"] = "1"
    check_names()
    pyds_lite._schema._check_layout()
    check_event("vehicle")
    check_event("person")
    check_tensor()
    check_tracker()
    check_analytics()
    check_add_meta()
    check_latency_empty()
    check_latency_measured()
    check_ntp()
    assert "pyds" not in sys.modules
    print("pyds_lite F1–F4 passed")


if __name__ == "__main__":
    main()
