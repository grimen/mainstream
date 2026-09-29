# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Re-export the event-message views defined on pyds_lite.

One implementation lives in pyds_lite._schema. This module keeps the pyds
package path (`pyds._schema._check_layout`) and the wheel layout stable.
"""

from pyds_lite._schema import (
    CustomDataStruct,
    NvDsEventMsgMeta,
    NvDsEventType,
    NvDsObjectType,
    NvDsPersonObject,
    NvDsRect,
    NvDsVehicleObject,
    alloc_custom_struct,
    alloc_nvds_event_msg_meta,
    alloc_nvds_person_object,
    alloc_nvds_vehicle_object,
    generate_ts_rfc3339,
)
from pyds_lite._schema import _check_layout as _check_layout
from pyds_lite._schema import _Field as _Field
from pyds_lite._schema import _lib as _lib
from pyds_lite._schema import _View as _View

__all__ = [
    "CustomDataStruct",
    "NvDsEventMsgMeta",
    "NvDsEventType",
    "NvDsObjectType",
    "NvDsPersonObject",
    "NvDsRect",
    "NvDsVehicleObject",
    "alloc_custom_struct",
    "alloc_nvds_event_msg_meta",
    "alloc_nvds_person_object",
    "alloc_nvds_vehicle_object",
    "generate_ts_rfc3339",
]
