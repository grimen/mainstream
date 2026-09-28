# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""C-owned event payload contract exercised by unmodified deepstream-test4.

Copying a GstBuffer must produce distinct payload and string allocations;
downstream nvmsgconv may retain the copied buffer after the Python probe ends.
"""

import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds  # noqa: E402


def check_event(kind):
    original = pyds._test_gst_buffer_with_batch(1)
    batch = pyds.gst_buffer_get_nvds_batch_meta(original)
    frame = pyds.nvds_acquire_frame_meta_from_pool(batch)
    pyds.nvds_add_frame_meta_to_batch(batch, frame)
    user = pyds.nvds_acquire_user_meta_from_pool(batch)
    event = pyds.alloc_nvds_event_msg_meta(user)
    assert event and pyds.get_ptr(user.user_meta_data) == pyds.get_ptr(event)
    event.bbox.top = 12.5
    event.bbox.left = 14.25
    event.frameId = 37
    event.trackingId = 2**40 + 3
    event.confidence = 0.75
    event.sensorStr = "sensor-428"
    event.ts = pyds.alloc_buffer(33)
    pyds.generate_ts_rfc3339(event.ts, 33)
    stamp = pyds.get_string(event.ts)
    assert re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ", stamp), stamp

    if kind == "vehicle":
        event.objType = pyds.NvDsObjectType.NVDS_OBJECT_TYPE_VEHICLE
        event.type = pyds.NvDsEventType.NVDS_EVENT_MOVING
        obj = pyds.alloc_nvds_vehicle_object()
        obj.type = "sedan"
        obj.make = "Bugatti"
        obj.color = "blue"
        event.extMsg = obj
        event.extMsgSize = sys.getsizeof(pyds.NvDsVehicleObject)
    else:
        event.objType = pyds.NvDsObjectType.NVDS_OBJECT_TYPE_PERSON
        event.type = pyds.NvDsEventType.NVDS_EVENT_ENTRY
        obj = pyds.alloc_nvds_person_object()
        obj.age = 45
        obj.hair = "black"
        event.extMsg = obj
        event.extMsgSize = sys.getsizeof(pyds.NvDsPersonObject)

    user.base_meta.meta_type = pyds.NvDsMetaType.NVDS_EVENT_MSG_META
    pyds.nvds_add_user_meta_to_frame(frame, user)
    copy = pyds._test_gst_buffer_copy(original)
    copied_batch = pyds.gst_buffer_get_nvds_batch_meta(copy)
    copied_frame = pyds.NvDsFrameMeta.cast(copied_batch.frame_meta_list.data)
    copied_user = pyds.NvDsUserMeta.cast(copied_frame.frame_user_meta_list.data)
    copied_event = pyds.NvDsEventMsgMeta.cast(copied_user.user_meta_data)

    assert pyds.get_ptr(copied_event) != pyds.get_ptr(event)
    assert (copied_event.bbox.top, copied_event.bbox.left) == (12.5, 14.25)
    assert copied_event.frameId == 37 and copied_event.trackingId == 2**40 + 3
    assert copied_event.sensorStr == "sensor-428"
    assert pyds.get_string(copied_event.ts) == stamp
    assert pyds.get_ptr(copied_event.extMsg) != pyds.get_ptr(event.extMsg)
    copied_obj = type(obj).cast(copied_event.extMsg)
    if kind == "vehicle":
        assert (copied_obj.type, copied_obj.make, copied_obj.color) == ("sedan", "Bugatti", "blue")
    else:
        assert (copied_obj.age, copied_obj.hair) == (45, "black")

    pyds._test_gst_buffer_unref(original)
    assert copied_event.sensorStr == "sensor-428"
    pyds._test_gst_buffer_unref(copy)


def main():
    pyds._schema._check_layout()
    check_event("vehicle")
    check_event("person")
    print("pyds event-message copy/release passed")


if __name__ == "__main__":
    main()
