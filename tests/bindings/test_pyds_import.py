# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Official test1–4 import contract plus shared pyds/pyds_lite behavior."""

import pathlib
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src/bindings"))

import pyds  # noqa: E402 - original sample import, no source rewrite
import pyds_lite  # noqa: E402
from pyds import NvDsFrameMeta, NvDsObjectMeta, get_string  # noqa: E402

assert pyds is pyds_lite, "pyds must use the existing binding module"
assert NvDsFrameMeta is pyds_lite.NvDsFrameMeta
assert get_string is pyds_lite.get_string

required = (
    "gst_buffer_get_nvds_batch_meta", "NvDsFrameMeta", "NvDsObjectMeta",
    "NvDsUserMeta", "NvDsMetaType", "nvds_acquire_display_meta_from_pool",
    "nvds_add_display_meta_to_frame", "nvds_acquire_user_meta_from_pool",
    "nvds_add_user_meta_to_frame", "get_string", "NvDsEventMsgMeta",
    "NvDsVehicleObject", "NvDsPersonObject", "NvDsEventType", "NvDsObjectType",
    "alloc_nvds_event_msg_meta", "alloc_nvds_vehicle_object",
    "alloc_nvds_person_object", "alloc_buffer", "generate_ts_rfc3339",
)
missing = [name for name in required if not hasattr(pyds, name)]
exports = {}
exec("from pyds import *", exports)
assert not missing, f"official test1–4 probe API missing: {missing}"
assert all(name in exports for name in required), "star import omitted sample API"
for name in ("NvDsFrameMeta", "NvDsObjectMeta", "NvDsUserMeta",
             "NvDsEventMsgMeta", "NvDsVehicleObject", "NvDsPersonObject"):
    assert callable(getattr(pyds, name).cast), f"{name}.cast"

hbuf = pyds._test_gst_buffer_with_batch(1)
hcopy = None
try:
    batch_meta = pyds.gst_buffer_get_nvds_batch_meta(hbuf)
    frame_meta = pyds.nvds_acquire_frame_meta_from_pool(batch_meta)
    frame_meta.frame_num = 7
    pyds.nvds_add_frame_meta_to_batch(batch_meta, frame_meta)

    obj_meta = pyds.nvds_acquire_obj_meta_from_pool(batch_meta)
    obj_meta.class_id = 2
    obj_meta.rect_params.border_color.set(0.0, 0.0, 1.0, 0.8)
    pyds.nvds_add_obj_meta_to_frame(frame_meta, obj_meta, None)

    display_meta = pyds.nvds_acquire_display_meta_from_pool(batch_meta)
    display_meta.num_labels = 1
    text = display_meta.text_params[0]
    text.display_text = "Frame Number=7 Number of Objects=1"
    text.x_offset = 10
    text.font_params.font_name = "Serif"
    text.font_params.font_size = 10
    pyds.nvds_add_display_meta_to_frame(frame_meta, display_meta)

    hcopy = pyds._test_gst_buffer_copy(hbuf)
    copied = pyds.gst_buffer_get_nvds_batch_meta(hcopy)
    copied_frame = NvDsFrameMeta.cast(copied.frame_meta_list.data)
    copied_obj = NvDsObjectMeta.cast(copied_frame.obj_meta_list.data)
    copied_text = pyds.NvDsDisplayMeta.cast(copied_frame.display_meta_list.data).text_params[0]
    assert copied_frame.frame_num == 7
    assert copied_frame.num_obj_meta == 1
    assert copied_obj.class_id == 2
    assert copied_obj.rect_params.border_color.blue == 1.0
    assert get_string(copied_text.display_text) == "Frame Number=7 Number of Objects=1"
    assert copied_text.x_offset == 10
    assert get_string(copied_text.font_params.font_name) == "Serif"
finally:
    if hcopy:
        pyds._test_gst_buffer_unref(hcopy)
    pyds._test_gst_buffer_unref(hbuf)

print("pyds import-compatible probe passed")
