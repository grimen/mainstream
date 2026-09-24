# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Official sample import contract from deepstream_python_apps test1–4.

The samples import ``pyds`` without changing their source. These are the
symbols their probe callbacks use (Apache-2.0 sample call sites).
"""

import importlib


def main():
    pyds = importlib.import_module("pyds")
    required = (
        "gst_buffer_get_nvds_batch_meta",
        "NvDsFrameMeta",
        "NvDsObjectMeta",
        "NvDsUserMeta",
        "NvDsMetaType",
        "nvds_acquire_display_meta_from_pool",
        "nvds_add_display_meta_to_frame",
        "nvds_acquire_user_meta_from_pool",
        "nvds_add_user_meta_to_frame",
        "get_string",
        "NvDsEventMsgMeta",
        "NvDsVehicleObject",
        "NvDsPersonObject",
        "NvDsEventType",
        "NvDsObjectType",
        "alloc_nvds_event_msg_meta",
        "alloc_nvds_vehicle_object",
        "alloc_nvds_person_object",
        "alloc_buffer",
        "generate_ts_rfc3339",
    )
    missing = [name for name in required if not hasattr(pyds, name)]
    exports = {}
    exec("from pyds import *", exports)
    assert all(name in exports for name in required), "star import omitted sample API"
    assert not missing, f"official test1–4 probe API missing: {missing}"
    for name in ("NvDsFrameMeta", "NvDsObjectMeta", "NvDsUserMeta",
                 "NvDsEventMsgMeta", "NvDsVehicleObject", "NvDsPersonObject"):
        assert callable(getattr(pyds, name).cast), f"{name}.cast"


if __name__ == "__main__":
    main()
