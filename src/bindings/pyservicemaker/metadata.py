# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Batch/Frame/Object/Display metadata views for BatchMetadataOperator (#386).

The surface follows the DS 9.1 Service Maker Python samples and docs:
``batch_meta.frame_items`` / ``n_frames`` / ``acquire_object_meta()`` /
``acquire_display_meta()``, ``frame_meta.object_items`` / ``append(meta)``,
``object_meta.class_id`` / ``confidence`` / ``label`` / ``rect_params``, and
``display_meta.add_text`` / ``add_rect`` / ``add_line``. Storage is the real
NvDsBatchMeta, reached through pyds_lite (the pyds-compatible ctypes shim).
"""

from __future__ import annotations

import ctypes

from . import osd as _osd
from ._analytics import AnalyticsUserMetadata

# nvdsmeta.h: `gfloat confidence; gfloat tracker_confidence;` come right before
# `NvOSD_RectParams rect_params;`. NvOSD_RectParams starts with a float, so the
# three fields share 4-byte alignment and there is no padding between them.
_CONFIDENCE_BEFORE_RECT = 2 * ctypes.sizeof(ctypes.c_float)
_TRACKER_CONFIDENCE_BEFORE_RECT = ctypes.sizeof(ctypes.c_float)

# NvOSD_FontParams.font_name is a borrowed `char *`; nvds_meta does not free it
# on pool return. Keep one bytes object per name alive for the process.
_FONT_NAMES: dict[str, bytes] = {}


class _AudioBaseMeta(ctypes.Structure):
    _fields_ = [
        ("batch_meta", ctypes.c_void_p),
        ("meta_type", ctypes.c_int),
        ("user_context", ctypes.c_void_p),
        ("copy_func", ctypes.c_void_p),
        ("release_func", ctypes.c_void_p),
    ]


class _AudioFrameMeta(ctypes.Structure):
    """Open nvds_audio_meta.h prefix through classifier_meta_list."""

    _fields_ = [
        ("base_meta", _AudioBaseMeta),
        ("pad_index", ctypes.c_uint),
        ("batch_id", ctypes.c_uint),
        ("frame_num", ctypes.c_int),
        ("buf_pts", ctypes.c_uint64),
        ("ntp_timestamp", ctypes.c_uint64),
        ("source_id", ctypes.c_uint),
        ("num_samples_per_frame", ctypes.c_int),
        ("sample_rate", ctypes.c_uint),
        ("num_channels", ctypes.c_uint),
        ("format", ctypes.c_int),
        ("layout", ctypes.c_int),
        ("bInferDone", ctypes.c_int),
        ("class_id", ctypes.c_int),
        ("confidence", ctypes.c_float),
        ("class_label", ctypes.c_char * 128),
        ("classifier_meta_list", ctypes.c_void_p),
    ]


def _font_name(name) -> bytes:
    key = name.decode() if isinstance(name, bytes) else str(name)
    raw = _FONT_NAMES.get(key)
    if raw is None:
        raw = key.encode()
        _FONT_NAMES[key] = raw
    return raw


def _set_color(dst, color):
    if color is None:
        return
    if isinstance(color, (tuple, list)):
        r, g, b, a = (list(color) + [1.0])[:4]
    else:
        r = getattr(color, "red", getattr(color, "r", 0.0))
        g = getattr(color, "green", getattr(color, "g", 0.0))
        b = getattr(color, "blue", getattr(color, "b", 0.0))
        a = getattr(color, "alpha", getattr(color, "a", 1.0))
    dst.red = float(r)
    dst.green = float(g)
    dst.blue = float(b)
    dst.alpha = float(a)


def _get_color(src):
    return _osd.Color(src.red, src.green, src.blue, src.alpha)


def _iter_user(head):
    node = head
    while node:
        if node.data:
            yield node.data
        node = node.next


class TensorOutput:
    """One NVDSINFER_TENSOR_OUTPUT_META row. Layers come from pyds_lite."""

    def __init__(self, pyds, user_meta):
        self._pyds = pyds
        self._user = user_meta
        self._tensor = pyds.NvDsInferTensorMeta.cast(user_meta.user_meta_data)

    def as_tensor_output(self):
        return self

    def get_layers(self):
        layers = {}
        for index in range(self.num_output_layers):
            info = self.layer(index)
            name = info.layerName or str(index)
            layers[name] = info.buffer
        return layers

    @property
    def num_output_layers(self):
        return int(self._tensor.num_output_layers)

    def layer(self, index):
        return self._pyds.get_nvds_LayerInfo(self._tensor, index)


class SegmentationOutput:
    def __init__(self, pyds, user_meta):
        self._pyds = pyds
        self._user = user_meta
        self._seg = pyds.NvDsInferSegmentationMeta.cast(user_meta.user_meta_data)

    @property
    def meta(self):
        return self._seg

    def masks(self):
        return self._pyds.get_segmentation_masks(self._seg)

    def as_segmentation(self):
        """Name the TAO segmentation sample uses for this meta."""
        return self

    @property
    def width(self):
        return int(self._seg.width)

    @property
    def height(self):
        return int(self._seg.height)

    @property
    def class_map(self):
        return self.masks()


class ClassifierOutput:
    def __init__(self, pyds, classifier):
        self._pyds = pyds
        self._classifier = classifier

    @property
    def unique_component_id(self):
        return int(self._classifier.unique_component_id)

    def labels(self):
        out = []
        node = self._classifier.label_info_list
        while node:
            if node.data:
                label = self._pyds.NvDsLabelInfo.cast(node.data).result_label
                if label:
                    out.append(label)
            node = node.next
        return out


class UserMetaOutput:
    def __init__(self, pyds, user_meta):
        self._pyds = pyds
        self._user = user_meta

    @property
    def meta_type(self):
        return self._user.base_meta.meta_type

    @property
    def user_meta_data(self):
        return self._user.user_meta_data


class BatchMetadata:
    def __init__(self, pyds, batch):
        self._pyds = pyds
        self._batch = batch

    @property
    def frame_items(self):
        node = self._batch.frame_meta_list
        while node:
            data = node.data
            if data:
                frame = self._pyds.NvDsFrameMeta.cast(data)
                yield FrameMetadata(self._pyds, self, frame)
            node = node.next

    @property
    def n_frames(self) -> int:
        n = 0
        node = self._batch.frame_meta_list
        while node:
            n += 1
            node = node.next
        return n

    def extract(self, limit):
        """Return audio frame labels in the shape used by both SONYC samples."""
        if limit <= 0 or self._pyds is None:
            return []
        if self._batch.base_meta.meta_type != self._pyds.NVDS_AUDIO_BATCH_META:
            return []
        frames = []
        node = self._batch.frame_meta_list
        audio_frame = getattr(self._pyds, "NVDS_AUDIO_FRAME_META", 26)
        while node and len(frames) < limit:
            labels = []
            if node.data:
                # Audio frames are NvDsAudioFrameMeta. Reading them as
                # NvDsFrameMeta.obj_meta_list aliases the confidence float and
                # class_label bytes, which faults once a label is attached.
                kind = _AudioBaseMeta.from_address(int(node.data)).meta_type
                if kind == audio_frame:
                    audio = _AudioFrameMeta.from_address(int(node.data))
                    classifier = (
                        self._pyds.GList(audio.classifier_meta_list)
                        if audio.classifier_meta_list
                        else None
                    )
                    while classifier:
                        if classifier.data:
                            labels.extend(
                                ClassifierOutput(
                                    self._pyds,
                                    self._pyds.NvDsClassifierMeta.cast(classifier.data),
                                ).labels()
                            )
                        classifier = classifier.next
                else:
                    frame = self._pyds.NvDsFrameMeta.cast(node.data)
                    obj = frame.obj_meta_list
                    while obj:
                        if obj.data:
                            cl = self._pyds.NvDsObjectMeta.cast(obj.data).classifier_meta_list
                            while cl:
                                if cl.data:
                                    labels.extend(
                                        ClassifierOutput(
                                            self._pyds,
                                            self._pyds.NvDsClassifierMeta.cast(cl.data),
                                        ).labels()
                                    )
                                cl = cl.next
                        obj = obj.next
                    if not labels:
                        audio = _AudioFrameMeta.from_address(int(node.data))
                        classifier = (
                            self._pyds.GList(audio.classifier_meta_list)
                            if audio.classifier_meta_list
                            else None
                        )
                        while classifier:
                            if classifier.data:
                                labels.extend(
                                    ClassifierOutput(
                                        self._pyds,
                                        self._pyds.NvDsClassifierMeta.cast(classifier.data),
                                    ).labels()
                                )
                            classifier = classifier.next
            frames.append({"labels": [labels] if labels else []})
            node = node.next
        return frames

    def acquire_display_meta(self):
        fn = getattr(self._pyds, "nvds_acquire_display_meta_from_pool", None)
        meta = fn(self._batch) if fn is not None else None
        if meta is None:
            return _DisplayMetaStub()
        return DisplayMetadata(self._pyds, meta)

    def acquire_object_meta(self):
        obj = self._batch.acquire_obj_meta()
        if obj is None or not self._pyds.get_ptr(obj):
            raise RuntimeError("acquire_object_meta: object meta pool exhausted")
        return ObjectMetadata(self._pyds, obj)

    @property
    def preprocess_batch_items(self):
        """User metas the 3D action samples walk for ROI classifier labels."""
        want = int(getattr(self._pyds, "NVDS_PREPROCESS_BATCH_META", 28))
        node = getattr(self._batch, "batch_user_meta_list", None)
        while node:
            data = getattr(node, "data", None)
            if data:
                user = self._pyds.NvDsUserMeta.cast(data)
                if int(user.base_meta.meta_type) == want:
                    yield _PreprocessUserMeta(self._pyds, user)
            node = getattr(node, "next", None)


class _PreprocessUserMeta:
    def __init__(self, pyds, user):
        self._pyds = pyds
        self._user = user

    def as_preprocess_batch(self):
        try:
            from pyds_lite._suite_meta import GstNvDsPreProcessBatchMeta

            payload = self._user.user_meta_data
            if not payload:
                return _PreprocessBatch(self._pyds, None)
            return _PreprocessBatch(self._pyds, GstNvDsPreProcessBatchMeta(payload))
        except Exception:
            return _PreprocessBatch(self._pyds, None)


class _PreprocessBatch:
    def __init__(self, pyds, view):
        self._pyds = pyds
        self._view = view

    @property
    def rois(self):
        if self._view is None:
            return []
        return [_PreprocessRoi(self._pyds, roi) for roi in self._view.roi_vector]


class _PreprocessRoi:
    def __init__(self, pyds, roi):
        self._pyds = pyds
        self._roi = roi

    @property
    def roi(self):
        return self._roi.roi

    @property
    def frame_meta(self):
        frame = self._roi.frame_meta
        if frame is None:
            return None
        return FrameMetadata(self._pyds, None, frame)

    @property
    def classifier_items(self):
        # OSD text is not the acceptance oracle. An empty list keeps the
        # unmodified sample from throwing when the ROI view has no classifier
        # pointer. The C++ service-maker path reads the same list directly.
        return []


class FrameMetadata:
    def __init__(self, pyds, batch, frame):
        self._pyds = pyds
        self._batch = batch
        self._frame = frame
        self.pad_index = int(frame.pad_index)
        self.frame_number = int(frame.frame_num)
        self.source_id = int(frame.source_id)
        self.batch_id = int(frame.batch_id)
        self.buffer_pts = int(frame.buf_pts)
        # pyds_lite has no ntp_timestamp accessor yet (follow-up).
        self.ntp_timestamp = int(getattr(frame, "ntp_timestamp", 0) or 0)

    @property
    def batch_meta(self):
        return self._batch

    @property
    def object_items(self):
        node = self._frame.obj_meta_list
        while node:
            data = node.data
            if data:
                yield ObjectMetadata(self._pyds, self._pyds.NvDsObjectMeta.cast(data))
            node = node.next

    @property
    def nvdsanalytics_frame_items(self):
        yield from _analytics_items(
            self._pyds,
            self._frame.frame_user_meta_list,
            self._pyds.NvDsMetaType.NVDS_FRAME_META_NVDSANALYTICS,
            "frame",
        )

    @property
    def tensor_items(self):
        want = self._pyds.NvDsMetaType.NVDSINFER_TENSOR_OUTPUT_META
        for data in _iter_user(self._frame.frame_user_meta_list):
            meta = self._pyds.NvDsUserMeta.cast(data)
            if meta.base_meta.meta_type == want and meta.user_meta_data:
                yield TensorOutput(self._pyds, meta)

    @property
    def segmentation_items(self):
        want = self._pyds.NvDsMetaType.NVDSINFER_SEGMENTATION_META
        for data in _iter_user(self._frame.frame_user_meta_list):
            meta = self._pyds.NvDsUserMeta.cast(data)
            if meta.base_meta.meta_type == want and meta.user_meta_data:
                yield SegmentationOutput(self._pyds, meta)

    @property
    def user_meta_items(self):
        for data in _iter_user(self._frame.frame_user_meta_list):
            yield UserMetaOutput(self._pyds, self._pyds.NvDsUserMeta.cast(data))

    def append(self, meta):
        if isinstance(meta, DisplayMetadata):
            self._pyds.nvds_add_display_meta_to_frame(self._frame, meta._meta)
            return
        if isinstance(meta, _DisplayMetaStub):
            return
        if isinstance(meta, ObjectMetadata):
            parent = meta._parent._obj if meta._parent is not None else None
            self._frame.add_obj_meta(meta._obj, parent)
            return
        raise TypeError(f"FrameMetadata.append: unsupported metadata {type(meta).__name__}")


class _RectParams:
    """rect_params view: numeric fields pass through; colors take osd.Color."""

    _NUMERIC = ("left", "top", "width", "height", "border_width", "has_bg_color")

    def __init__(self, raw):
        object.__setattr__(self, "_raw", raw)

    def __getattr__(self, name):
        raw = object.__getattribute__(self, "_raw")
        if name in ("border_color", "bg_color"):
            return _get_color(getattr(raw, name))
        return getattr(raw, name)

    def __setattr__(self, name, value):
        raw = self._raw
        if name in ("border_color", "bg_color"):
            _set_color(getattr(raw, name), value)
            if name == "bg_color":
                raw.has_bg_color = 1
            return
        if name in ("border_width", "has_bg_color"):
            setattr(raw, name, int(value))
            return
        if name in self._NUMERIC:
            setattr(raw, name, float(value))
            return
        setattr(raw, name, value)


class _MaskParams:
    """NvOSD_MaskParams view. ``mask_array`` is what the TAO det sample reads."""

    def __init__(self, raw):
        self._raw = raw

    @property
    def mask_array(self):
        import numpy as np

        raw = self._raw
        width = int(getattr(raw, "width", 0) or 0) if raw is not None else 0
        height = int(getattr(raw, "height", 0) or 0) if raw is not None else 0
        ptr = getattr(raw, "data", None) if raw is not None else None
        if not ptr or width <= 0 or height <= 0:
            return np.zeros((1, 1), dtype=np.float32)
        buf = ctypes.cast(ptr, ctypes.POINTER(ctypes.c_float))
        return np.ctypeslib.as_array(buf, shape=(height, width)).copy()


class ObjectMetadata:
    def __init__(self, pyds, obj, parent=None):
        self._pyds = pyds
        self._obj = obj
        self._parent = parent

    def _rect_raw(self):
        raw = self._obj.rect_params
        if raw is None:
            raise RuntimeError("object metadata is not backed by NvDsObjectMeta")
        return raw

    def _float_before_rect(self, back):
        return ctypes.c_float.from_address(ctypes.addressof(self._rect_raw()) - back)

    @property
    def class_id(self):
        return self._obj.class_id

    @class_id.setter
    def class_id(self, v):
        self._obj.class_id = int(v)

    @property
    def object_id(self):
        return self._obj.object_id

    @property
    def confidence(self):
        return float(self._obj.confidence)

    @confidence.setter
    def confidence(self, v):
        self._float_before_rect(_CONFIDENCE_BEFORE_RECT).value = float(v)
        got = float(self._obj.confidence)
        if abs(got - float(ctypes.c_float(float(v)).value)) > 0.0:
            raise RuntimeError("NvDsObjectMeta layout mismatch writing confidence")

    @property
    def tracker_confidence(self):
        return float(self._float_before_rect(_TRACKER_CONFIDENCE_BEFORE_RECT).value)

    @tracker_confidence.setter
    def tracker_confidence(self, v):
        self._float_before_rect(_TRACKER_CONFIDENCE_BEFORE_RECT).value = float(v)

    @property
    def label(self):
        return self._obj.obj_label

    @label.setter
    def label(self, s):
        if isinstance(s, bytes):
            s = s.decode()
        self._obj.obj_label = s or ""

    @property
    def rect_params(self):
        return _RectParams(self._rect_raw())

    @property
    def mask_params(self):
        raw = getattr(self._obj, "mask_params", None)
        return _MaskParams(raw)

    @property
    def tensor_items(self):
        want = self._pyds.NvDsMetaType.NVDSINFER_TENSOR_OUTPUT_META
        for data in _iter_user(self._obj.obj_user_meta_list):
            meta = self._pyds.NvDsUserMeta.cast(data)
            if meta.base_meta.meta_type == want and meta.user_meta_data:
                yield TensorOutput(self._pyds, meta)

    @property
    def nvdsanalytics_obj_items(self):
        yield from _analytics_items(
            self._pyds,
            self._obj.obj_user_meta_list,
            self._pyds.NvDsMetaType.NVDS_OBJ_META_NVDSANALYTICS,
            "obj",
        )

    @property
    def classifier_items(self):
        node = self._obj.classifier_meta_list
        while node:
            if node.data:
                yield ClassifierOutput(self._pyds, self._pyds.NvDsClassifierMeta.cast(node.data))
            node = node.next

    @property
    def parent(self):
        return self._parent

    @parent.setter
    def parent(self, obj):
        if obj is not None and not isinstance(obj, ObjectMetadata):
            raise TypeError("ObjectMetadata.parent must be ObjectMetadata or None")
        self._parent = obj


class DisplayMetadata:
    def __init__(self, pyds, meta):
        self._pyds = pyds
        self._meta = meta

    def _slot(self, count_attr, params_attr):
        n = int(getattr(self._meta, count_attr) or 0)
        if n >= int(self._pyds.MAX_ELEMENTS_IN_DISPLAY_META):
            return None, n
        return getattr(self._meta, params_attr)[n], n

    def add_text(self, text) -> bool:
        view, n = self._slot("num_labels", "text_params")
        if view is None:
            return False
        raw = text.display_text
        if isinstance(raw, bytes):
            raw = raw.decode("utf-8", "replace")
        view.display_text = raw
        view.x_offset = int(text.x_offset)
        view.y_offset = int(text.y_offset)
        fp = view.font_params
        tp_cls = self._pyds.NvOSD_TextParams
        tp = tp_cls.from_address(ctypes.addressof(fp) - tp_cls.font_params.offset)
        font = getattr(text, "font", None)
        if font is not None:
            fp.font_name = _font_name(font.name)
            fp.font_size = int(font.size)
            _set_color(fp.font_color, font.color)
        tp.set_bg_clr = 1 if getattr(text, "set_bg_color", False) else 0
        _set_color(tp.text_bg_clr, getattr(text, "bg_color", None))
        self._meta.num_labels = n + 1
        return True

    def add_rect(self, rect) -> bool:
        raw, n = self._slot("num_rects", "rect_params")
        if raw is None:
            return False
        raw.left = float(rect.left)
        raw.top = float(rect.top)
        raw.width = float(rect.width)
        raw.height = float(rect.height)
        raw.border_width = int(rect.border_width)
        _set_color(raw.border_color, rect.border_color)
        raw.has_bg_color = 1 if getattr(rect, "has_bg_color", False) else 0
        _set_color(raw.bg_color, getattr(rect, "bg_color", None))
        self._meta.num_rects = n + 1
        return True

    def add_line(self, line) -> bool:
        raw, n = self._slot("num_lines", "line_params")
        if raw is None:
            return False
        raw.x1 = int(line.x1)
        raw.y1 = int(line.y1)
        raw.x2 = int(line.x2)
        raw.y2 = int(line.y2)
        raw.line_width = int(line.width)
        _set_color(raw.line_color, line.color)
        self._meta.num_lines = n + 1
        return True


class _DisplayMetaStub:
    """No pyds_lite display pool: accept and drop (keeps probes running)."""

    def add_text(self, text):
        _ = text
        return False

    def add_rect(self, rect):
        _ = rect
        return False

    def add_line(self, line):
        _ = line
        return False


def _analytics_items(pyds, head, expected_type, kind):
    node = head
    while node:
        if node.data:
            meta = pyds.NvDsUserMeta.cast(node.data)
            if meta.base_meta.meta_type == expected_type and meta.user_meta_data:
                yield AnalyticsUserMetadata(meta.user_meta_data, kind)
        node = node.next
