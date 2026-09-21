"""pyds_lite — pyds-compatible subset over libnvds_meta via ctypes shim.
Porting rule: `import pyds` → `import pyds_lite as pyds` for the census surface.
"""

import ctypes
import pathlib

UNTRACKED_OBJECT_ID = 0xFFFFFFFFFFFFFFFF
MAX_LABEL_SIZE = 128  # includes/nvdsmeta.h
MAX_ELEMENTS_IN_DISPLAY_META = 16
NVBUF_MEM_DEFAULT = 0
NVBUF_MEM_CUDA_PINNED = 1
NVBUF_MEM_CUDA_DEVICE = 2
NVBUF_MEM_CUDA_UNIFIED = 3
NVBUF_MEM_SYSTEM = 6  # includes/nvbufsurface.h
NVDS_INVALID_META = -1
NVDS_BATCH_META = 1
NVDS_FRAME_META = 2
NVDS_OBJ_META = 3
NVDS_DISPLAY_META = 4
NVDS_CLASSIFIER_META = 5
NVDS_LABEL_INFO_META = 6
NVDS_USER_META = 7
NVDSINFER_TENSOR_OUTPUT_META = 12
NVDSINFER_SEGMENTATION_META = 13

_lib = None


def _load():
    global _lib
    if _lib:
        return _lib
    for cand in (pathlib.Path(__file__).parent / "_shim").glob("*pyds_shim*"):
        _lib = ctypes.CDLL(str(cand))
        break
    else:
        raise ImportError("pyds_shim shared library not built (run cmake)")
    void_p = ctypes.c_void_p
    binds = (
        ("shim_obj_label", ctypes.c_char_p, [void_p]),
        ("shim_obj_set_label", None, [void_p, ctypes.c_char_p]),
        ("shim_obj_class_id", ctypes.c_int, [void_p]),
        ("shim_obj_set_class_id", None, [void_p, ctypes.c_int]),
        ("shim_obj_object_id", ctypes.c_ulonglong, [void_p]),
        ("shim_obj_confidence", ctypes.c_float, [void_p]),
        ("shim_obj_bbox", None, [void_p, ctypes.POINTER(ctypes.c_float)]),
        ("shim_obj_set_bbox", None, [void_p, ctypes.POINTER(ctypes.c_float)]),
        ("shim_obj_rect_params", void_p, [void_p]),
        ("shim_obj_classifier_list", void_p, [void_p]),
        ("shim_obj_user_list", void_p, [void_p]),
        ("shim_list_data", void_p, [void_p]),
        ("shim_list_next", void_p, [void_p]),
        ("shim_create_batch", void_p, [ctypes.c_uint]),
        ("shim_acquire_frame", void_p, [void_p]),
        ("shim_add_frame", None, [void_p, void_p]),
        ("shim_acquire_obj", void_p, [void_p]),
        ("shim_add_obj", None, [void_p, void_p, void_p]),
        ("shim_frame_obj_list", void_p, [void_p]),
        ("shim_frame_num_objs", ctypes.c_uint, [void_p]),
        ("shim_frame_display_list", void_p, [void_p]),
        ("shim_frame_user_list", void_p, [void_p]),
        ("shim_frame_batch_id", ctypes.c_uint, [void_p]),
        ("shim_frame_num", ctypes.c_int, [void_p]),
        ("shim_frame_source_id", ctypes.c_uint, [void_p]),
        ("shim_frame_pad_index", ctypes.c_uint, [void_p]),
        ("shim_frame_buf_pts", ctypes.c_ulonglong, [void_p]),
        ("shim_batch_frame_list", void_p, [void_p]),
        ("shim_batch_user_list", void_p, [void_p]),
        ("shim_destroy_batch", ctypes.c_int, [void_p]),
        ("shim_acquire_meta_lock", None, [void_p]),
        ("shim_release_meta_lock", None, [void_p]),
        ("shim_acquire_classifier", void_p, [void_p]),
        ("shim_add_classifier", None, [void_p, void_p]),
        ("shim_classifier_unique_id", ctypes.c_int, [void_p]),
        ("shim_classifier_set_unique_id", None, [void_p, ctypes.c_int]),
        ("shim_classifier_num_labels", ctypes.c_uint, [void_p]),
        ("shim_classifier_label_list", void_p, [void_p]),
        ("shim_classifier_type", ctypes.c_char_p, [void_p]),
        ("shim_acquire_label", void_p, [void_p]),
        ("shim_add_label", None, [void_p, void_p]),
        ("shim_label_result", ctypes.c_char_p, [void_p]),
        ("shim_label_set_result", None, [void_p, ctypes.c_char_p]),
        ("shim_label_prob", ctypes.c_float, [void_p]),
        ("shim_label_set_prob", None, [void_p, ctypes.c_float]),
        ("shim_label_class_id", ctypes.c_uint, [void_p]),
        ("shim_label_set_class_id", None, [void_p, ctypes.c_uint]),
        ("shim_label_id", ctypes.c_uint, [void_p]),
        ("shim_label_set_id", None, [void_p, ctypes.c_uint]),
        ("shim_label_num_classes", ctypes.c_uint, [void_p]),
        ("shim_acquire_display", void_p, [void_p]),
        ("shim_add_display", None, [void_p, void_p]),
        ("shim_display_num_rects", ctypes.c_uint, [void_p]),
        ("shim_display_set_num_rects", None, [void_p, ctypes.c_uint]),
        ("shim_display_num_labels", ctypes.c_uint, [void_p]),
        ("shim_display_set_num_labels", None, [void_p, ctypes.c_uint]),
        ("shim_display_num_lines", ctypes.c_uint, [void_p]),
        ("shim_display_set_num_lines", None, [void_p, ctypes.c_uint]),
        ("shim_display_num_arrows", ctypes.c_uint, [void_p]),
        ("shim_display_set_num_arrows", None, [void_p, ctypes.c_uint]),
        ("shim_display_num_circles", ctypes.c_uint, [void_p]),
        ("shim_display_set_num_circles", None, [void_p, ctypes.c_uint]),
        ("shim_display_rect_at", void_p, [void_p, ctypes.c_int]),
        ("shim_display_text_at", void_p, [void_p, ctypes.c_int]),
        ("shim_display_line_at", void_p, [void_p, ctypes.c_int]),
        ("shim_display_arrow_at", void_p, [void_p, ctypes.c_int]),
        ("shim_display_circle_at", void_p, [void_p, ctypes.c_int]),
        ("shim_display_text", ctypes.c_char_p, [void_p, ctypes.c_int]),
        ("shim_display_set_text", None, [void_p, ctypes.c_int, ctypes.c_char_p]),
        ("shim_acquire_user", void_p, [void_p]),
        ("shim_add_user_frame", None, [void_p, void_p]),
        ("shim_add_user_obj", None, [void_p, void_p]),
        ("shim_add_user_batch", None, [void_p, void_p]),
        ("shim_user_data", void_p, [void_p]),
        ("shim_user_set_data", None, [void_p, void_p]),
        ("shim_user_base", void_p, [void_p]),
        ("shim_base_meta_type", ctypes.c_int, [void_p]),
        ("shim_base_set_meta_type", None, [void_p, ctypes.c_int]),
        ("shim_test_alloc_seg", void_p, [ctypes.c_uint, ctypes.c_uint, ctypes.c_uint]),
        ("shim_test_seg_set", None, [void_p, ctypes.c_uint, ctypes.c_uint, ctypes.c_int]),
        ("shim_test_free_seg", None, [void_p]),
        ("shim_seg_width", ctypes.c_uint, [void_p]),
        ("shim_seg_height", ctypes.c_uint, [void_p]),
        ("shim_seg_classes", ctypes.c_uint, [void_p]),
        ("shim_seg_unique_id", ctypes.c_int, [void_p]),
        ("shim_seg_class_map", void_p, [void_p]),
        ("shim_test_gst_buffer_with_batch", void_p, [ctypes.c_uint]),
        ("shim_gst_buffer_get_nvds_batch_meta", void_p, [void_p]),
        ("shim_gst_buffer_unref", None, [void_p]),
        ("shim_nvbuf_create", void_p, [ctypes.c_uint, ctypes.c_uint]),
        ("shim_nvbuf_create_mem", void_p, [ctypes.c_uint, ctypes.c_uint, ctypes.c_uint]),
        ("shim_nvbuf_destroy", ctypes.c_int, [void_p]),
        ("shim_nvbuf_map", ctypes.c_int, [void_p, ctypes.c_int]),
        ("shim_nvbuf_unmap", ctypes.c_int, [void_p, ctypes.c_int]),
        ("shim_nvbuf_addr", void_p, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_device_addr", void_p, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_width", ctypes.c_uint, [void_p, ctypes.c_int]),
        ("shim_nvbuf_height", ctypes.c_uint, [void_p, ctypes.c_int]),
        ("shim_nvbuf_pitch", ctypes.c_uint, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_bpp", ctypes.c_uint, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_memtype", ctypes.c_uint, [void_p]),
        ("shim_gst_buffer_to_nvbuf", void_p, [void_p]),
        ("shim_test_gst_buffer_with_surface", void_p, [ctypes.c_uint, ctypes.c_uint]),
    )
    for name, res, args in binds:
        fn = getattr(_lib, name)
        fn.restype = res
        fn.argtypes = args
    return _lib


def _vp(x):
    if x is None:
        return ctypes.c_void_p(None)
    if isinstance(x, ctypes.c_void_p):
        return x
    return ctypes.c_void_p(int(x))


def _ptr(x):
    if x is None:
        return ctypes.c_void_p(None)
    if hasattr(x, "_p"):
        return _vp(x._p)
    return _vp(x)


def _alive(p):
    return bool(p) and bool(getattr(p, "value", p))


class NvOSD_ColorParams(ctypes.Structure):
    _fields_ = [
        ("red", ctypes.c_double),
        ("green", ctypes.c_double),
        ("blue", ctypes.c_double),
        ("alpha", ctypes.c_double),
    ]


class NvOSD_RectParams(ctypes.Structure):
    _fields_ = [
        ("left", ctypes.c_float),
        ("top", ctypes.c_float),
        ("width", ctypes.c_float),
        ("height", ctypes.c_float),
        ("border_width", ctypes.c_uint),
        ("border_color", NvOSD_ColorParams),
        ("has_bg_color", ctypes.c_uint),
        ("reserved", ctypes.c_uint),
        ("bg_color", NvOSD_ColorParams),
        ("has_color_info", ctypes.c_int),
        ("color_id", ctypes.c_int),
        ("rotation_angle", ctypes.c_float),
    ]


class NvOSD_FontParams(ctypes.Structure):
    _fields_ = [
        ("font_name", ctypes.c_char_p),
        ("font_size", ctypes.c_uint),
        ("font_color", NvOSD_ColorParams),
    ]


class NvOSD_TextParams(ctypes.Structure):
    _fields_ = [
        ("display_text", ctypes.c_char_p),
        ("x_offset", ctypes.c_uint),
        ("y_offset", ctypes.c_uint),
        ("font_params", NvOSD_FontParams),
        ("set_bg_clr", ctypes.c_int),
        ("text_bg_clr", NvOSD_ColorParams),
    ]


class NvOSD_LineParams(ctypes.Structure):
    _fields_ = [
        ("x1", ctypes.c_uint),
        ("y1", ctypes.c_uint),
        ("x2", ctypes.c_uint),
        ("y2", ctypes.c_uint),
        ("line_width", ctypes.c_uint),
        ("line_color", NvOSD_ColorParams),
    ]


class GList:
    """pyds-style list node: .data is the raw pointer for NvDs*.cast()."""

    def __init__(self, node):
        self._n = node

    @property
    def data(self):
        if not self._n:
            return None
        return _load().shim_list_data(_vp(self._n))

    @property
    def next(self):
        if not self._n:
            return None
        nxt = _load().shim_list_next(_vp(self._n))
        return GList(nxt) if nxt else None

    def __bool__(self):
        return bool(self._n)


class _SlotArray:
    def __init__(self, owner, at_fn, wrap, nmax=MAX_ELEMENTS_IN_DISPLAY_META):
        self._owner = owner
        self._at = at_fn
        self._wrap = wrap
        self._nmax = nmax

    def __getitem__(self, i):
        i = int(i)
        if i < 0 or i >= self._nmax:
            raise IndexError(i)
        addr = self._at(self._owner._p, i)
        if not addr:
            raise IndexError(i)
        return self._wrap(self._owner, i, addr)


class _TextParamsView:
    def __init__(self, display, idx, addr):
        self._d = display
        self._i = idx
        self._raw = NvOSD_TextParams.from_address(int(addr))

    @property
    def display_text(self):
        raw = _load().shim_display_text(self._d._p, self._i)
        return raw.decode() if raw else ""

    @display_text.setter
    def display_text(self, s):
        _load().shim_display_set_text(self._d._p, self._i, (s or "").encode())

    @property
    def x_offset(self):
        return self._raw.x_offset

    @x_offset.setter
    def x_offset(self, v):
        self._raw.x_offset = int(v)

    @property
    def y_offset(self):
        return self._raw.y_offset

    @y_offset.setter
    def y_offset(self, v):
        self._raw.y_offset = int(v)

    @property
    def font_params(self):
        return self._raw.font_params


class NvDsBaseMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def meta_type(self):
        return _load().shim_base_meta_type(self._p) if _alive(self._p) else NVDS_INVALID_META

    @meta_type.setter
    def meta_type(self, v):
        if _alive(self._p):
            _load().shim_base_set_meta_type(self._p, int(v))


class NvDsObjectMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def object_id(self):
        return _load().shim_obj_object_id(self._p) if _alive(self._p) else 0

    @property
    def class_id(self):
        return _load().shim_obj_class_id(self._p) if _alive(self._p) else 0

    @class_id.setter
    def class_id(self, v):
        if _alive(self._p):
            _load().shim_obj_set_class_id(self._p, int(v))

    @property
    def confidence(self):
        return _load().shim_obj_confidence(self._p) if _alive(self._p) else 0.0

    @property
    def obj_label(self):
        if not _alive(self._p):
            return ""
        raw = _load().shim_obj_label(self._p)
        return raw.decode() if raw else ""

    @obj_label.setter
    def obj_label(self, s):
        if _alive(self._p):
            _load().shim_obj_set_label(self._p, (s or "").encode())

    @property
    def rect_params(self):
        if not _alive(self._p):
            return None
        addr = _load().shim_obj_rect_params(self._p)
        if not addr:
            return None
        return NvOSD_RectParams.from_address(addr)

    @property
    def classifier_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_obj_classifier_list(self._p))

    @property
    def obj_user_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_obj_user_list(self._p))

    @property
    def user_meta_list(self):
        return self.obj_user_meta_list

    def add_classifier_meta(self, meta):
        nvds_add_classifier_meta_to_object(self, meta)

    def add_user_meta(self, meta):
        nvds_add_user_meta_to_obj(self, meta)

    def view(self):
        return self


class NvDsClassifierMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def unique_component_id(self):
        return _load().shim_classifier_unique_id(self._p) if _alive(self._p) else 0

    @unique_component_id.setter
    def unique_component_id(self, v):
        if _alive(self._p):
            _load().shim_classifier_set_unique_id(self._p, int(v))

    @property
    def num_labels(self):
        return _load().shim_classifier_num_labels(self._p) if _alive(self._p) else 0

    @property
    def label_info_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_classifier_label_list(self._p))

    @property
    def classifier_type(self):
        if not _alive(self._p):
            return ""
        raw = _load().shim_classifier_type(self._p)
        return raw.decode() if raw else ""


class NvDsLabelInfo:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def result_label(self):
        if not _alive(self._p):
            return ""
        raw = _load().shim_label_result(self._p)
        return raw.decode() if raw else ""

    @result_label.setter
    def result_label(self, s):
        if _alive(self._p):
            _load().shim_label_set_result(self._p, (s or "").encode())

    @property
    def result_prob(self):
        return _load().shim_label_prob(self._p) if _alive(self._p) else 0.0

    @result_prob.setter
    def result_prob(self, v):
        if _alive(self._p):
            _load().shim_label_set_prob(self._p, float(v))

    @property
    def result_class_id(self):
        return _load().shim_label_class_id(self._p) if _alive(self._p) else 0

    @result_class_id.setter
    def result_class_id(self, v):
        if _alive(self._p):
            _load().shim_label_set_class_id(self._p, int(v))

    @property
    def label_id(self):
        return _load().shim_label_id(self._p) if _alive(self._p) else 0

    @label_id.setter
    def label_id(self, v):
        if _alive(self._p):
            _load().shim_label_set_id(self._p, int(v))

    @property
    def num_classes(self):
        return _load().shim_label_num_classes(self._p) if _alive(self._p) else 0


class NvDsDisplayMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    def _count(self, get):
        return get(self._p) if _alive(self._p) else 0

    def _set_count(self, setf, v):
        if _alive(self._p):
            setf(self._p, int(v))

    @property
    def num_rects(self):
        return self._count(_load().shim_display_num_rects)

    @num_rects.setter
    def num_rects(self, v):
        self._set_count(_load().shim_display_set_num_rects, v)

    @property
    def num_labels(self):
        return self._count(_load().shim_display_num_labels)

    @num_labels.setter
    def num_labels(self, v):
        self._set_count(_load().shim_display_set_num_labels, v)

    @property
    def num_lines(self):
        return self._count(_load().shim_display_num_lines)

    @num_lines.setter
    def num_lines(self, v):
        self._set_count(_load().shim_display_set_num_lines, v)

    @property
    def num_arrows(self):
        return self._count(_load().shim_display_num_arrows)

    @num_arrows.setter
    def num_arrows(self, v):
        self._set_count(_load().shim_display_set_num_arrows, v)

    @property
    def num_circles(self):
        return self._count(_load().shim_display_num_circles)

    @num_circles.setter
    def num_circles(self, v):
        self._set_count(_load().shim_display_set_num_circles, v)

    @property
    def rect_params(self):
        return _SlotArray(
            self,
            _load().shim_display_rect_at,
            lambda _o, _i, addr: NvOSD_RectParams.from_address(int(addr)),
        )

    @property
    def text_params(self):
        return _SlotArray(self, _load().shim_display_text_at, _TextParamsView)

    @property
    def line_params(self):
        return _SlotArray(
            self,
            _load().shim_display_line_at,
            lambda _o, _i, addr: NvOSD_LineParams.from_address(int(addr)),
        )


class NvDsUserMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def user_meta_data(self):
        if not _alive(self._p):
            return None
        return _load().shim_user_data(self._p)

    @user_meta_data.setter
    def user_meta_data(self, v):
        if _alive(self._p):
            _load().shim_user_set_data(self._p, _vp(v) if v else ctypes.c_void_p(None))

    @property
    def base_meta(self):
        if not _alive(self._p):
            return NvDsBaseMeta(None)
        return NvDsBaseMeta(_load().shim_user_base(self._p))


class NvDsFrameMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def num_obj_meta(self):
        return _load().shim_frame_num_objs(self._p) if _alive(self._p) else 0

    @property
    def obj_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_frame_obj_list(self._p))

    @property
    def display_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_frame_display_list(self._p))

    @property
    def frame_user_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_frame_user_list(self._p))

    @property
    def batch_id(self):
        return _load().shim_frame_batch_id(self._p) if _alive(self._p) else 0

    @property
    def frame_num(self):
        return _load().shim_frame_num(self._p) if _alive(self._p) else 0

    @property
    def source_id(self):
        return _load().shim_frame_source_id(self._p) if _alive(self._p) else 0

    @property
    def pad_index(self):
        return _load().shim_frame_pad_index(self._p) if _alive(self._p) else 0

    @property
    def buf_pts(self):
        return _load().shim_frame_buf_pts(self._p) if _alive(self._p) else 0

    def add_user_meta(self, meta):
        nvds_add_user_meta_to_frame(self, meta)

    def add_obj_meta(self, obj, parent=None):
        _load().shim_add_obj(self._p, _ptr(obj), _ptr(parent) if parent else None)

    def get_frame_user_meta_list(self):
        return self.frame_user_meta_list


class NvDsBatchMeta:
    def __init__(self, max_frames=1, ptr=None):
        if ptr is not None:
            self._p = _vp(ptr)
        else:
            self._p = _vp(_load().shim_create_batch(max_frames))

    @classmethod
    def cast(cls, data):
        return cls(ptr=data)

    def acquire_frame_meta(self):
        return NvDsFrameMeta(_load().shim_acquire_frame(self._p))

    def add_frame_meta(self, f):
        _load().shim_add_frame(self._p, f._p)

    def acquire_obj_meta(self):
        return NvDsObjectMeta(_load().shim_acquire_obj(self._p))

    def add_obj_meta(self, f, o, parent=None):
        _load().shim_add_obj(f._p, o._p, parent._p if parent else None)

    @property
    def frame_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_batch_frame_list(self._p))

    @property
    def batch_user_meta_list(self):
        if not _alive(self._p):
            return GList(None)
        return GList(_load().shim_batch_user_list(self._p))

    def destroy(self):
        if _alive(self._p):
            _load().shim_destroy_batch(self._p)
            self._p = ctypes.c_void_p(None)


class NvDsInferSegmentationMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(data)

    @property
    def width(self):
        return _load().shim_seg_width(self._p) if _alive(self._p) else 0

    @property
    def height(self):
        return _load().shim_seg_height(self._p) if _alive(self._p) else 0

    @property
    def classes(self):
        return _load().shim_seg_classes(self._p) if _alive(self._p) else 0

    @property
    def unique_id(self):
        return _load().shim_seg_unique_id(self._p) if _alive(self._p) else 0


class _SegMaskView:
    def __init__(self, meta):
        lib = _load()
        p = _ptr(meta)
        w = int(lib.shim_seg_width(p))
        h = int(lib.shim_seg_height(p))
        addr = lib.shim_seg_class_map(p)
        self.shape = (h, w)
        self.__array_interface__ = {
            "data": (addr, False),
            "shape": (h, w),
            "strides": (w * ctypes.sizeof(ctypes.c_int), ctypes.sizeof(ctypes.c_int)),
            "typestr": "<i4",
            "version": 3,
        }


# Test scaffolding names used by earlier v0 tests.
BatchMeta = NvDsBatchMeta
FrameMeta = NvDsFrameMeta
ObjectMeta = NvDsObjectMeta
_MetaPtr = NvDsObjectMeta


def gst_buffer_get_nvds_batch_meta(hbuf):
    """pyds: gst_buffer_get_nvds_batch_meta(hash(gst_buffer))."""
    p = _load().shim_gst_buffer_get_nvds_batch_meta(_vp(hbuf))
    return NvDsBatchMeta.cast(p) if p else None


def nvds_acquire_meta_lock(batch_meta):
    _load().shim_acquire_meta_lock(_ptr(batch_meta))


def nvds_release_meta_lock(batch_meta):
    _load().shim_release_meta_lock(_ptr(batch_meta))


def nvds_acquire_classifier_meta_from_pool(batch_meta):
    p = _load().shim_acquire_classifier(_ptr(batch_meta))
    return NvDsClassifierMeta.cast(p) if p else None


def nvds_add_classifier_meta_to_object(obj_meta, classifier_meta):
    _load().shim_add_classifier(_ptr(obj_meta), _ptr(classifier_meta))


def nvds_acquire_label_info_meta_from_pool(batch_meta):
    p = _load().shim_acquire_label(_ptr(batch_meta))
    return NvDsLabelInfo.cast(p) if p else None


def nvds_add_label_info_meta_to_classifier(classifier_meta, label_info):
    _load().shim_add_label(_ptr(classifier_meta), _ptr(label_info))


def nvds_acquire_display_meta_from_pool(batch_meta):
    p = _load().shim_acquire_display(_ptr(batch_meta))
    return NvDsDisplayMeta.cast(p) if p else None


def nvds_add_display_meta_to_frame(frame_meta, display_meta):
    _load().shim_add_display(_ptr(frame_meta), _ptr(display_meta))


def nvds_acquire_user_meta_from_pool(batch_meta):
    p = _load().shim_acquire_user(_ptr(batch_meta))
    return NvDsUserMeta.cast(p) if p else None


def nvds_add_user_meta_to_frame(frame_meta, user_meta):
    _load().shim_add_user_frame(_ptr(frame_meta), _ptr(user_meta))


def nvds_add_user_meta_to_obj(obj_meta, user_meta):
    _load().shim_add_user_obj(_ptr(obj_meta), _ptr(user_meta))


def nvds_add_user_meta_to_batch(batch_meta, user_meta):
    _load().shim_add_user_batch(_ptr(batch_meta), _ptr(user_meta))


def glist_get_nvds_frame_meta(item):
    data = item.data if isinstance(item, GList) else item
    return NvDsFrameMeta.cast(data)


def glist_get_nvds_object_meta(item):
    data = item.data if isinstance(item, GList) else item
    return NvDsObjectMeta.cast(data)


def glist_get_nvds_display_meta(item):
    data = item.data if isinstance(item, GList) else item
    return NvDsDisplayMeta.cast(data)


def get_string(string):
    if string is None:
        return ""
    if isinstance(string, bytes):
        return string.decode()
    if isinstance(string, str):
        return string
    raw = ctypes.cast(int(string), ctypes.c_char_p).value
    return raw.decode() if raw else ""


def get_ptr(data):
    if data is None:
        return 0
    if hasattr(data, "_p"):
        return int(getattr(data._p, "value", 0) or 0)
    if isinstance(data, ctypes.c_void_p):
        return int(data.value or 0)
    return int(data)


def get_segmentation_masks(data):
    """Zero-copy class_map view, shape (height, width), matching pyds."""
    return _SegMaskView(data)


def _test_gst_buffer_with_batch(n=1):
    return _load().shim_test_gst_buffer_with_batch(n)


def _test_gst_buffer_unref(buf):
    _load().shim_gst_buffer_unref(_vp(buf))


def _test_gst_buffer_with_surface(width, height):
    return _load().shim_test_gst_buffer_with_surface(width, height)


def _alloc_segmentation_meta(width, height, classes=1):
    return _load().shim_test_alloc_seg(width, height, classes)


def _seg_set_class(seg, y, x, cls):
    _load().shim_test_seg_set(_vp(seg), int(y), int(x), int(cls))


def _free_segmentation_meta(seg):
    _load().shim_test_free_seg(_vp(seg))


def _resolve_nvbuf(gst_buffer_or_surf):
    lib = _load()
    peeked = lib.shim_gst_buffer_to_nvbuf(_vp(gst_buffer_or_surf))
    return peeked if peeked else gst_buffer_or_surf


class NvDsBufSurface:
    """Zero-copy view of an NvBufSurface plane.
    Host (SYSTEM) → __array_interface__. Device memType → __cuda_array_interface__.
    """

    def __init__(self, surf, batch_id=0, plane=0, gpu=False):
        lib = _load()
        self._surf = _vp(_resolve_nvbuf(surf))
        self._index = batch_id
        self._plane = plane
        if lib.shim_nvbuf_map(self._surf, batch_id) != 0:
            raise RuntimeError("NvBufSurfaceMap failed")
        addr = lib.shim_nvbuf_addr(self._surf, batch_id, plane)
        w = lib.shim_nvbuf_width(self._surf, batch_id)
        h = lib.shim_nvbuf_height(self._surf, batch_id)
        pitch = lib.shim_nvbuf_pitch(self._surf, batch_id, plane)
        bpp = lib.shim_nvbuf_bpp(self._surf, batch_id, plane) or 1
        mem = lib.shim_nvbuf_memtype(self._surf)
        shape = (int(h), int(w), int(bpp)) if bpp > 1 else (int(h), int(w))
        strides = (int(pitch), int(bpp), 1) if bpp > 1 else (int(pitch), 1)
        iface = {
            "data": (addr, False),
            "shape": shape,
            "strides": strides,
            "typestr": "|u1",
            "version": 3,
        }
        self.__array_interface__ = iface
        if gpu and mem != NVBUF_MEM_SYSTEM:
            dev = lib.shim_nvbuf_device_addr(self._surf, batch_id, plane)
            if dev:
                cu = dict(iface)
                cu["data"] = (dev, False)
                self.__cuda_array_interface__ = cu

    def unmap(self):
        _load().shim_nvbuf_unmap(self._surf, self._index)


def _alloc_nvds_buf_surface(width, height):
    p = _load().shim_nvbuf_create(width, height)
    if not p:
        raise RuntimeError("NvBufSurfaceCreate failed")
    return p


def _alloc_nvds_buf_surface_mem(width, height, memtype):
    return _load().shim_nvbuf_create_mem(width, height, int(memtype))


def _free_nvds_buf_surface(surf):
    return _load().shim_nvbuf_destroy(_vp(surf))


# Census names used by scripts; alloc/free stay underscored (not in pyds).
alloc_nvds_buf_surface = _alloc_nvds_buf_surface
free_nvds_buf_surface = _free_nvds_buf_surface


def get_nvds_buf_surface(gst_buffer_or_surf, batch_id=0):
    """Map plane 0 for CPU. Accepts GstBuffer hash or NvBufSurface pointer."""
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=False)


def get_nvds_buf_surface_gpu(gst_buffer_or_surf, batch_id=0):
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=True)


def unmap_nvds_buf_surface(hbuf_or_view, batch_id=0):
    if hbuf_or_view is None:
        return
    unmap = getattr(hbuf_or_view, "unmap", None)
    if callable(unmap):
        unmap()
        return
    lib = _load()
    lib.shim_nvbuf_unmap(_vp(_resolve_nvbuf(hbuf_or_view)), int(batch_id))
