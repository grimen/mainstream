# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Event-message views for the unmodified Apache-2.0 deepstream-test4 app.

All offsets and allocations come from the C compiler against the open
nvdsmeta_schema.h header. Python never guesses NvDsEventMsgMeta's layout.
"""

import ctypes
import enum

import pyds_lite as _impl


def _lib():
    lib = _impl._load()
    if not hasattr(lib, "schema_field_offset"):
        raise ImportError("pyds schema shim is missing; rebuild mainstream")
    signatures = (
        ("schema_field_offset", ctypes.c_long, [ctypes.c_char_p, ctypes.c_char_p]),
        ("schema_struct_size", ctypes.c_long, [ctypes.c_char_p]),
        ("schema_replace_string", None, [ctypes.c_void_p, ctypes.c_char_p]),
        ("schema_alloc_event_msg_meta", ctypes.c_void_p, [ctypes.c_void_p]),
        ("schema_alloc_vehicle_object", ctypes.c_void_p, []),
        ("schema_alloc_person_object", ctypes.c_void_p, []),
        ("schema_alloc_custom_struct", ctypes.c_void_p, [ctypes.c_void_p]),
        ("schema_generate_ts_rfc3339", None, [ctypes.c_void_p, ctypes.c_int]),
    )
    for name, result, args in signatures:
        fn = getattr(lib, name)
        fn.restype = result
        fn.argtypes = args
    return lib


class _Field:
    """A schema field whose offset is checked by the compiled C shim."""

    def __init__(self, structure, kind):
        self.structure = structure
        self.kind = kind
        self.name = None
        self.offset = None

    def __set_name__(self, owner, name):
        self.name = name

    def _address(self, obj):
        if self.offset is None:
            self.offset = _lib().schema_field_offset(self.structure.encode(), self.name.encode())
            if self.offset < 0:
                raise AttributeError(f"{self.structure}.{self.name} missing from shim")
        return obj._p.value + self.offset

    def __get__(self, obj, owner=None):
        if obj is None:
            return self
        addr = self._address(obj)
        if self.kind == "rect":
            return NvDsRect.from_address(addr)
        if self.kind == "string":
            value = ctypes.c_char_p.from_address(addr).value
            return value.decode() if value else ""
        return self.kind.from_address(addr).value

    def __set__(self, obj, value):
        addr = self._address(obj)
        if self.kind == "rect":
            raise AttributeError("set rectangle fields directly")
        if self.kind == "string":
            encoded = value.encode() if isinstance(value, str) else value
            _lib().schema_replace_string(addr, encoded)
        elif self.kind is ctypes.c_void_p:
            self.kind.from_address(addr).value = _impl.get_ptr(value) or None
        else:
            self.kind.from_address(addr).value = value


class _View:
    __slots__ = ("_p",)

    def __init__(self, ptr):
        self._p = ctypes.c_void_p(_impl.get_ptr(ptr))

    @classmethod
    def cast(cls, data):
        return cls(data)

    def __bool__(self):
        return bool(self._p.value)


class NvDsRect(ctypes.Structure):
    __slots__ = ()
    _fields_ = [(name, ctypes.c_float) for name in ("top", "left", "width", "height")]


class NvDsVehicleObject(_View):
    type = _Field("NvDsVehicleObject", "string")
    make = _Field("NvDsVehicleObject", "string")
    model = _Field("NvDsVehicleObject", "string")
    color = _Field("NvDsVehicleObject", "string")
    region = _Field("NvDsVehicleObject", "string")
    license = _Field("NvDsVehicleObject", "string")


class NvDsPersonObject(_View):
    gender = _Field("NvDsPersonObject", "string")
    hair = _Field("NvDsPersonObject", "string")
    cap = _Field("NvDsPersonObject", "string")
    apparel = _Field("NvDsPersonObject", "string")
    age = _Field("NvDsPersonObject", ctypes.c_uint)


class CustomDataStruct(_View):
    structId = _Field("CustomDataStruct", ctypes.c_int)
    message = _Field("CustomDataStruct", "string")
    sampleInt = _Field("CustomDataStruct", ctypes.c_int)


class NvDsEventMsgMeta(_View):
    type = _Field("NvDsEventMsgMeta", ctypes.c_int)
    objType = _Field("NvDsEventMsgMeta", ctypes.c_int)
    bbox = _Field("NvDsEventMsgMeta", "rect")
    objClassId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    sensorId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    moduleId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    placeId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    componentId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    frameId = _Field("NvDsEventMsgMeta", ctypes.c_int)
    confidence = _Field("NvDsEventMsgMeta", ctypes.c_double)
    trackingId = _Field("NvDsEventMsgMeta", ctypes.c_uint64)
    ts = _Field("NvDsEventMsgMeta", ctypes.c_void_p)
    objectId = _Field("NvDsEventMsgMeta", "string")
    sensorStr = _Field("NvDsEventMsgMeta", "string")
    otherAttrs = _Field("NvDsEventMsgMeta", "string")
    videoPath = _Field("NvDsEventMsgMeta", "string")
    extMsg = _Field("NvDsEventMsgMeta", ctypes.c_void_p)
    extMsgSize = _Field("NvDsEventMsgMeta", ctypes.c_uint)


class NvDsEventType(enum.IntEnum):
    NVDS_EVENT_ENTRY = 0
    NVDS_EVENT_EXIT = 1
    NVDS_EVENT_MOVING = 2
    NVDS_EVENT_STOPPED = 3
    NVDS_EVENT_EMPTY = 4
    NVDS_EVENT_PARKED = 5
    NVDS_EVENT_RESET = 6
    NVDS_EVENT_RESERVED = 0x100
    NVDS_EVENT_CUSTOM = 0x101


class NvDsObjectType(enum.IntEnum):
    NVDS_OBJECT_TYPE_VEHICLE = 0
    NVDS_OBJECT_TYPE_PERSON = 1
    NVDS_OBJECT_TYPE_FACE = 2
    NVDS_OBJECT_TYPE_BAG = 3
    NVDS_OBJECT_TYPE_BICYCLE = 4
    NVDS_OBJECT_TYPE_ROADSIGN = 5
    NVDS_OBJECT_TYPE_RESERVED = 0x100
    NVDS_OBJECT_TYPE_CUSTOM = 0x101
    NVDS_OBJECT_TYPE_UNKNOWN = 0x102


def alloc_nvds_event_msg_meta(user_meta):
    ptr = _lib().schema_alloc_event_msg_meta(_impl.get_ptr(user_meta))
    return NvDsEventMsgMeta(ptr) if ptr else None


def alloc_nvds_vehicle_object():
    return NvDsVehicleObject(_lib().schema_alloc_vehicle_object())


def alloc_nvds_person_object():
    return NvDsPersonObject(_lib().schema_alloc_person_object())


def alloc_custom_struct(user_meta):
    ptr = _lib().schema_alloc_custom_struct(_impl.get_ptr(user_meta))
    return CustomDataStruct(ptr) if ptr else None


def generate_ts_rfc3339(buffer, size):
    _lib().schema_generate_ts_rfc3339(_impl.get_ptr(buffer), int(size))


def _check_layout():
    size = _lib().schema_struct_size(b"NvDsRect")
    if size != ctypes.sizeof(NvDsRect):
        raise ImportError(f"NvDsRect layout mismatch: C={size}, Python={ctypes.sizeof(NvDsRect)}")
