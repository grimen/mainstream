# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Views used by the pinned Apache-2.0 Python sample suite (#446).

Native offsets and array bounds are read from the C shim compiled against the
open DeepStream headers. These views do not own the underlying user metadata.
"""

import ctypes
import json
from types import SimpleNamespace

import pyds_lite as _impl

from . import _schema

__all__ = [
    "NvDsTargetMiscDataBatch",
    "NvDsTargetMiscDataStream",
    "NvDsTargetMiscDataObject",
    "NvDsTargetMiscDataFrame",
    "NvDsOpticalFlowMeta",
    "get_optical_flow_vectors",
    "NvDsAnalyticsObjInfo",
    "NvDsAnalyticsFrameMeta",
    "GstNvDsPreProcessBatchMeta",
    "nvds_measure_buffer_latency",
    "NvDsFrameLatencyInfo",
    "NvDsInferTensorMeta",
    "NvDsInferLayerInfo",
    "get_nvds_LayerInfo",
    "get_detections",
    "NvDsInferObjectDetectionInfo",
]


def _lib():
    lib = _schema._lib()
    specs = (
        ("schema_tracker_batch_item", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint]),
        ("schema_tracker_stream_item", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint]),
        ("schema_tracker_object_item", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint]),
        ("schema_tracker_frame_bbox", None, [ctypes.c_void_p, ctypes.POINTER(ctypes.c_float)]),
        ("schema_optical_flow_data", ctypes.c_void_p, [ctypes.c_void_p]),
        ("mainstream_analytics_obj_json", ctypes.c_char_p, [ctypes.c_void_p]),
        ("mainstream_analytics_frame_json", ctypes.c_char_p, [ctypes.c_void_p]),
        ("mainstream_preprocess_roi_count", ctypes.c_size_t, [ctypes.c_void_p]),
        (
            "mainstream_preprocess_roi_box",
            ctypes.c_int,
            [ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_float)],
        ),
        (
            "mainstream_preprocess_roi_frame_meta",
            ctypes.c_void_p,
            [ctypes.c_void_p, ctypes.c_size_t],
        ),
        (
            "schema_measure_buffer_latency",
            ctypes.c_uint,
            [
                ctypes.c_void_p,
                ctypes.POINTER(ctypes.c_uint),
                ctypes.POINTER(ctypes.c_uint),
                ctypes.POINTER(ctypes.c_double),
                ctypes.POINTER(ctypes.c_double),
                ctypes.c_uint,
            ],
        ),
        ("schema_tensor_unique_id", ctypes.c_uint, [ctypes.c_void_p]),
        ("schema_tensor_num_layers", ctypes.c_uint, [ctypes.c_void_p]),
        ("schema_tensor_device_buffers", ctypes.c_void_p, [ctypes.c_void_p]),
        ("schema_tensor_layer", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint]),
        ("schema_tensor_layer_host_buffer", ctypes.c_void_p, [ctypes.c_void_p, ctypes.c_uint]),
        ("schema_layer_name", ctypes.c_char_p, [ctypes.c_void_p]),
        ("schema_layer_data_type", ctypes.c_int, [ctypes.c_void_p]),
        ("schema_layer_is_input", ctypes.c_int, [ctypes.c_void_p]),
        ("schema_layer_num_elements", ctypes.c_uint64, [ctypes.c_void_p]),
        ("schema_layer_num_dims", ctypes.c_uint, [ctypes.c_void_p]),
        ("schema_layer_dim", ctypes.c_uint, [ctypes.c_void_p, ctypes.c_uint]),
    )
    for name, result, args in specs:
        fn = getattr(lib, name)
        fn.restype, fn.argtypes = result, args
    return lib


def _items(parent, name, count, kind):
    if count < 0 or count > 100000:
        raise ValueError(f"invalid {kind} metadata count: {count}")
    fn = getattr(_lib(), name)
    items = [fn(_impl.get_ptr(parent), i) for i in range(count)]
    if any(not item for item in items):
        raise ValueError(f"{kind.__name__} metadata array is null")
    return [kind(item) for item in items]


class NvDsTargetMiscDataBatch(_schema._View):
    numFilled = _schema._Field("NvDsTargetMiscDataBatch", ctypes.c_uint32)

    @staticmethod
    def list(batch):
        return _items(batch, "schema_tracker_batch_item", batch.numFilled, NvDsTargetMiscDataStream)


class NvDsTargetMiscDataStream(_schema._View):
    streamID = _schema._Field("NvDsTargetMiscDataStream", ctypes.c_uint32)
    surfaceStreamID = _schema._Field("NvDsTargetMiscDataStream", ctypes.c_uint64)
    numFilled = _schema._Field("NvDsTargetMiscDataStream", ctypes.c_uint32)

    @staticmethod
    def list(stream):
        return _items(
            stream, "schema_tracker_stream_item", stream.numFilled, NvDsTargetMiscDataObject
        )


class _TrackerLabel:
    def __get__(self, obj, owner=None):
        if obj is None:
            return self
        offset = _lib().schema_field_offset(b"NvDsTargetMiscDataObject", b"objLabel")
        if offset < 0:
            raise AttributeError("NvDsTargetMiscDataObject.objLabel missing from shim")
        addr = obj._p.value + offset
        return ctypes.string_at(addr, _impl.MAX_LABEL_SIZE).split(b"\0", 1)[0].decode()


class NvDsTargetMiscDataObject(_schema._View):
    numObj = _schema._Field("NvDsTargetMiscDataObject", ctypes.c_uint32)
    uniqueId = _schema._Field("NvDsTargetMiscDataObject", ctypes.c_uint64)
    classId = _schema._Field("NvDsTargetMiscDataObject", ctypes.c_uint16)
    objLabel = _TrackerLabel()

    @staticmethod
    def list(obj):
        return _items(obj, "schema_tracker_object_item", obj.numObj, NvDsTargetMiscDataFrame)


class NvDsTargetMiscDataFrame(_schema._View):
    frameNum = _schema._Field("NvDsTargetMiscDataFrame", ctypes.c_uint32)
    confidence = _schema._Field("NvDsTargetMiscDataFrame", ctypes.c_float)
    age = _schema._Field("NvDsTargetMiscDataFrame", ctypes.c_uint32)

    @property
    def tBbox(self):
        values = (ctypes.c_float * 4)()
        _lib().schema_tracker_frame_bbox(_impl.get_ptr(self), values)
        return SimpleNamespace(left=values[0], top=values[1], width=values[2], height=values[3])


class NvDsOpticalFlowMeta(_schema._View):
    rows = _schema._Field("NvDsOpticalFlowMeta", ctypes.c_uint)
    cols = _schema._Field("NvDsOpticalFlowMeta", ctypes.c_uint)
    mv_size = _schema._Field("NvDsOpticalFlowMeta", ctypes.c_uint)
    frame_num = _schema._Field("NvDsOpticalFlowMeta", ctypes.c_ulong)


def get_optical_flow_vectors(meta):
    """Return the public NvOFFlowVector short-pair grid as float32 NumPy data.

    The stock optical-flow probe casts every frame user meta and only catches
    StopIteration. A parked GstBuffer wrapper is not a flow grid; stop the
    probe there. A real grid with the wrong vector width is still a ValueError.
    """
    import numpy as np

    view = NvDsOpticalFlowMeta.cast(meta)
    rows, cols, mv_size = view.rows, view.cols, view.mv_size
    plausible = 0 < rows <= 100000 and 0 < cols <= 100000
    if mv_size != 4 or not plausible:
        if plausible and mv_size != 4:
            raise ValueError(
                f"expected 4-byte NvOFFlowVector, got {mv_size} "
                f"rows={rows} cols={cols} frame={view.frame_num}"
            )
        raise StopIteration
    n = rows * cols
    if n > 100000000:
        raise ValueError("optical-flow grid is unreasonably large")
    ptr = _lib().schema_optical_flow_data(_impl.get_ptr(view))
    if n and not ptr:
        raise ValueError("optical-flow vector pointer is null")
    return np.frombuffer(ctypes.string_at(ptr, n * 4), dtype=np.int16).astype(np.float32)


class NvDsFrameLatencyInfo:
    """One row from nvds_measure_buffer_latency (includes/nvds_latency_meta.h)."""

    __slots__ = ("source_id", "frame_num", "comp_in_timestamp", "latency")

    def __init__(self, source_id, frame_num, comp_in_timestamp, latency):
        self.source_id = int(source_id)
        self.frame_num = int(frame_num)
        self.comp_in_timestamp = float(comp_in_timestamp)
        self.latency = float(latency)


def nvds_measure_buffer_latency(buffer):
    """Frame latencies from C nvds_measure_buffer_latency, or [] when none match."""
    lib = _lib()
    cap = 64
    source_id = (ctypes.c_uint * cap)()
    frame_num = (ctypes.c_uint * cap)()
    comp_in = (ctypes.c_double * cap)()
    latency = (ctypes.c_double * cap)()
    count = int(
        lib.schema_measure_buffer_latency(
            _impl.get_ptr(buffer), source_id, frame_num, comp_in, latency, cap
        )
        or 0
    )
    if count > cap:
        raise RuntimeError(f"latency entry count {count} exceeds cap {cap}")
    return [
        NvDsFrameLatencyInfo(source_id[i], frame_num[i], comp_in[i], latency[i])
        for i in range(count)
    ]


class _AnalyticsView(_schema._View):
    _kind = None
    _fields = {}

    def __getattr__(self, name):
        key = self._fields.get(name)
        if key is None:
            raise AttributeError(name)
        raw = getattr(_lib(), f"mainstream_analytics_{self._kind}_json")(_impl.get_ptr(self))
        if raw is None:
            raise ValueError("analytics metadata pointer is null")
        value = json.loads(raw)[key]
        if self._kind == "frame" and name == "ocStatus":
            return {label: bool(flag) for label, flag in value.items()}
        if self._kind == "frame" and name == "objCnt":
            return {int(class_id): count for class_id, count in value.items()}
        return value


class NvDsAnalyticsObjInfo(_AnalyticsView):
    _kind = "obj"
    _fields = {
        "roiStatus": "roi_status",
        "ocStatus": "oc_status",
        "lcStatus": "lc_status",
        "dirStatus": "dir_status",
        "objStatus": "obj_status",
        "unique_id": "unique_id",
    }


class NvDsAnalyticsFrameMeta(_AnalyticsView):
    _kind = "frame"
    _fields = {
        "ocStatus": "oc_status",
        "objInROIcnt": "obj_in_roi_cnt",
        "objLCCurrCnt": "obj_lc_curr_cnt",
        "objLCCumCnt": "obj_lc_cum_cnt",
        "objCnt": "obj_cnt",
        "unique_id": "unique_id",
    }


class GstNvDsPreProcessBatchMeta(_schema._View):
    @property
    def roi_vector(self):
        lib = _lib()
        ptr = _impl.get_ptr(self)
        count = lib.mainstream_preprocess_roi_count(ptr)
        if count > 100000:
            raise ValueError("preprocess ROI vector is unreasonably large")
        rois = []
        for i in range(count):
            box = (ctypes.c_float * 4)()
            if not lib.mainstream_preprocess_roi_box(ptr, i, box):
                raise ValueError("preprocess ROI disappeared while reading")
            frame = lib.mainstream_preprocess_roi_frame_meta(ptr, i)
            rois.append(
                SimpleNamespace(
                    roi=SimpleNamespace(left=box[0], top=box[1], width=box[2], height=box[3]),
                    frame_meta=_impl.NvDsFrameMeta.cast(frame) if frame else None,
                )
            )
        return rois


class NvDsInferTensorMeta(_schema._View):
    @property
    def unique_id(self):
        return _lib().schema_tensor_unique_id(_impl.get_ptr(self))

    @property
    def num_output_layers(self):
        return _lib().schema_tensor_num_layers(_impl.get_ptr(self))

    @property
    def out_buf_ptrs_dev(self):
        return _lib().schema_tensor_device_buffers(_impl.get_ptr(self))


class _LayerInfo(_schema._View):
    def __init__(self, ptr, buffer):
        super().__init__(ptr)
        self._buffer = buffer

    @property
    def dataType(self):
        return _lib().schema_layer_data_type(_impl.get_ptr(self))

    @property
    def layerName(self):
        value = _lib().schema_layer_name(_impl.get_ptr(self))
        return value.decode() if value else ""

    @property
    def buffer(self):
        return self._buffer

    @property
    def isInput(self):
        return bool(_lib().schema_layer_is_input(_impl.get_ptr(self)))

    @property
    def inferDims(self):
        lib = _lib()
        ptr = _impl.get_ptr(self)
        n = lib.schema_layer_num_dims(ptr)
        if n > 8:
            raise ValueError("tensor layer has more than 8 dimensions")
        return SimpleNamespace(
            numDims=n,
            d=[lib.schema_layer_dim(ptr, i) for i in range(n)],
            numElements=lib.schema_layer_num_elements(ptr),
        )

    @property
    def dims(self):
        return self.inferDims


NvDsInferLayerInfo = _LayerInfo


def get_nvds_LayerInfo(tensor_meta, index):
    lib = _lib()
    view = NvDsInferTensorMeta.cast(tensor_meta)
    if index < 0 or index >= view.num_output_layers:
        raise IndexError(index)
    ptr = lib.schema_tensor_layer(_impl.get_ptr(view), index)
    if not ptr:
        raise ValueError("tensor output layer pointer is null")
    buffer = lib.schema_tensor_layer_host_buffer(_impl.get_ptr(view), index)
    return _LayerInfo(ptr, buffer)


def get_detections(buffer, index):
    if index < 0 or not buffer:
        raise ValueError("detection buffer or index is invalid")
    return ctypes.cast(_impl.get_ptr(buffer), ctypes.POINTER(ctypes.c_float))[index]


class NvDsInferObjectDetectionInfo:
    def __init__(self):
        self.classId = 0
        self.left = 0.0
        self.top = 0.0
        self.width = 0.0
        self.height = 0.0
        self.detectionConfidence = 0.0
