"""pyds_lite — pyds-compatible subset over libnvds_meta via ctypes shim.
Porting rule: `import pyds` → `import pyds_lite as pyds` for the census surface.
"""

import ctypes
import enum
import functools
import pathlib
import traceback
import types

UNTRACKED_OBJECT_ID = 0xFFFFFFFFFFFFFFFF
MAX_LABEL_SIZE = 128  # includes/nvdsmeta.h
MAX_ELEMENTS_IN_DISPLAY_META = 16
NVBUF_MEM_DEFAULT = 0
NVBUF_MEM_CUDA_PINNED = 1
NVBUF_MEM_CUDA_DEVICE = 2
NVBUF_MEM_CUDA_UNIFIED = 3
NVBUF_MEM_SYSTEM = 6  # includes/nvbufsurface.h
MAX_USER_FIELDS = 4  # includes/nvdsmeta.h


class NvDsMetaType(enum.IntEnum):
    """includes/nvdsmeta.h NvDsMetaType, same order and values.
    Exported at module level too (pyds.NVDS_USER_META and
    pyds.NvDsMetaType.NVDS_USER_META are both used by the samples)."""

    NVDS_INVALID_META = -1
    NVDS_BATCH_META = 1
    NVDS_FRAME_META = 2
    NVDS_OBJ_META = 3
    NVDS_DISPLAY_META = 4
    NVDS_CLASSIFIER_META = 5
    NVDS_LABEL_INFO_META = 6
    NVDS_USER_META = 7
    NVDS_PAYLOAD_META = 8
    NVDS_EVENT_MSG_META = 9
    NVDS_OPTICAL_FLOW_META = 10
    NVDS_LATENCY_MEASUREMENT_META = 11
    NVDSINFER_TENSOR_OUTPUT_META = 12
    NVDSINFER_SEGMENTATION_META = 13
    NVDS_CROP_IMAGE_META = 14
    NVDS_TRACKER_PAST_FRAME_META = 15
    NVDS_TRACKER_BATCH_REID_META = 16
    NVDS_TRACKER_OBJ_REID_META = 17
    NVDS_TRACKER_TERMINATED_LIST_META = 18
    NVDS_TRACKER_SHADOW_LIST_META = 19
    NVDS_OBJ_VISIBILITY = 20
    NVDS_OBJ_IMAGE_FOOT_LOCATION = 21
    NVDS_OBJ_WORLD_FOOT_LOCATION = 22
    NVDS_OBJ_IMAGE_CONVEX_HULL = 23
    NVDS_OBJ_3D_META = 24
    NVDS_AUDIO_BATCH_META = 25
    NVDS_AUDIO_FRAME_META = 26
    NVDS_PREPROCESS_FRAME_META = 27
    NVDS_PREPROCESS_BATCH_META = 28
    NVDS_CUSTOM_MSG_BLOB = 29
    NVDS_ROI_META = 30
    NVDS_CUSTOM_MSG_SPARSE4D = 31
    NVDS_FRAME_META_NVDSANALYTICS = 32
    NVDS_OBJ_META_NVDSANALYTICS = 33
    NVDS_RESERVED_META = 4095
    NVDS_GST_CUSTOM_META = 4096
    NVDS_START_USER_META = 4096 + 4096 + 1
    NVDS_FORCE32_META = 0x7FFFFFFF


globals().update(NvDsMetaType.__members__)


class NvDsInferDataType(enum.IntEnum):
    """includes/nvdsinfer.h NvDsInferDataType. Not exported at module level:
    FLOAT would collide with ordinary names. Savant reads pyds.NvDsInferDataType.FLOAT."""

    FLOAT = 0
    HALF = 1
    INT8 = 2
    INT32 = 3
    INT64 = 4
    UINT8 = 5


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
        ("shim_test_gst_buffer_with_raw_surface", void_p, [ctypes.c_uint, ctypes.c_uint]),
        ("shim_field_offset", ctypes.c_long, [ctypes.c_char_p, ctypes.c_char_p]),
        ("shim_field_size", ctypes.c_long, [ctypes.c_char_p, ctypes.c_char_p]),
        ("shim_field_kind", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p]),
        ("shim_struct_size", ctypes.c_long, [ctypes.c_char_p]),
        ("shim_text_params_get", ctypes.c_char_p, [void_p]),
        ("shim_text_params_set", None, [void_p, ctypes.c_char_p]),
        ("shim_intern_string", void_p, [ctypes.c_char_p]),
        ("shim_alloc_buffer", void_p, [ctypes.c_size_t]),
        ("shim_free_buffer", None, [void_p]),
        ("shim_remove_obj", None, [void_p, void_p]),
        ("shim_get_user_meta_type", ctypes.c_int, [ctypes.c_char_p]),
        ("shim_test_gst_buffer_copy", void_p, [void_p]),
        ("shim_test_gst_buffer_new", void_p, []),
        ("shim_gst_buffer_add_nvds_meta", void_p, [void_p, void_p, void_p, void_p, void_p]),
        ("shim_nvds_batch_meta_copy_func", void_p, []),
        ("shim_nvds_batch_meta_release_func", void_p, []),
        ("shim_configure_source_for_ntp_sync", None, [void_p]),
        ("shim_nvds_set_input_system_timestamp", void_p, [void_p, ctypes.c_char_p]),
        ("shim_nvds_add_reference_timestamp_meta", None, [void_p, ctypes.c_char_p, ctypes.c_uint]),
        ("shim_test_latency_set_ids", None, [void_p, ctypes.c_uint, ctypes.c_uint]),
        ("shim_test_latency_in_timestamp", ctypes.c_double, [void_p]),
        ("shim_test_alloc_tensor", void_p, []),
        ("shim_test_free_tensor", None, [void_p]),
        ("shim_test_analytics_obj", void_p, []),
        ("shim_test_analytics_frame", void_p, []),
        ("shim_test_make_ntp_src", void_p, []),
        ("shim_test_make_fakesrc", void_p, []),
        ("shim_test_ntp_sync_value", ctypes.c_int, [void_p]),
        ("shim_gst_object_unref", None, [void_p]),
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


def _addr(p):
    """Integer address of a c_void_p / int, 0 for NULL."""
    if p is None:
        return 0
    return int(getattr(p, "value", p) or 0)


def _cstr(s):
    if s is None:
        return None
    if isinstance(s, bytes):
        return s
    return str(s).encode()


_KIND = {
    "i": ctypes.c_int32,
    "I": ctypes.c_uint32,
    "q": ctypes.c_int64,
    "Q": ctypes.c_uint64,
    "f": ctypes.c_float,
    "d": ctypes.c_double,
    "p": ctypes.c_void_p,
}


def _is_struct(cls):
    return isinstance(cls, type) and issubclass(cls, ctypes.Structure)


class _Field:
    """A header field of a meta view, at the offset the compiler gives the shim
    (shim_field_offset/size/kind over includes/nvdsmeta.h). Python keeps no
    offsets. `wrap` turns a nested struct address, or a non-NULL pointer
    value, into its view; arrays (e.g. misc_obj_info) come back as ctypes
    arrays over C memory, so [i] reads/writes and bounds-checks in place."""

    def __init__(self, struct, wrap=None):
        self._struct = struct
        self._wrap = wrap
        self._info = None
        self.name = None

    def __set_name__(self, owner, name):
        self.name = name

    def _resolve(self):
        if self._info is None:
            lib = _load()
            st, fld = self._struct.encode(), self.name.encode()
            off = lib.shim_field_offset(st, fld)
            if off < 0:
                raise AttributeError(f"{self._struct}.{self.name} not in shim field table")
            kind = chr(lib.shim_field_kind(st, fld))
            size = lib.shim_field_size(st, fld)
            ctype = _KIND.get(kind)
            if ctype is not None and size != ctypes.sizeof(ctype):
                if size % ctypes.sizeof(ctype):
                    raise TypeError(f"{self._struct}.{self.name}: size {size} vs {kind}")
                ctype = ctype * (size // ctypes.sizeof(ctype))
                kind = "a"
            if kind == "s" and _is_struct(self._wrap) and ctypes.sizeof(self._wrap) != size:
                raise TypeError(f"{self._struct}.{self.name}: struct size drift")
            self._info = (off, kind, ctype)
        return self._info

    def __get__(self, obj, owner=None):
        if obj is None:
            return self
        off, kind, ctype = self._resolve()
        base = _addr(obj._p)
        if not base:
            return None if kind in ("s", "a") or self._wrap else 0
        addr = base + off
        if kind == "s":
            if _is_struct(self._wrap):
                return self._wrap.from_address(addr)
            return self._wrap(addr)
        if kind == "a":
            return ctype.from_address(addr)
        val = ctype.from_address(addr).value
        if kind == "p":
            if self._wrap is not None:
                return self._wrap(val) if val else None
            return val or 0
        return val

    def __set__(self, obj, value):
        off, kind, ctype = self._resolve()
        if kind in ("s", "a"):
            raise AttributeError(f"{self.name} is not assignable; set its fields")
        base = _addr(obj._p)
        if not base:
            return
        if kind == "p":
            value = get_ptr(value) or None
        elif kind in ("f", "d"):
            value = float(value)
        else:
            value = int(value)
        ctype.from_address(base + off).value = value


class _OSDStruct(ctypes.Structure):
    """Base for NvOSD mirrors: no Python-side attributes, so a typo raises
    AttributeError (pybind11 behaviour) instead of silently doing nothing."""

    __slots__ = ()

    @classmethod
    def cast(cls, data):
        p = get_ptr(data)
        return cls.from_address(p) if p else None


class NvOSD_ColorParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("red", ctypes.c_double),
        ("green", ctypes.c_double),
        ("blue", ctypes.c_double),
        ("alpha", ctypes.c_double),
    ]

    def set(self, red, green, blue, alpha):
        """pyds: color.set(r, g, b, a) — deepstream_test_1 border/font colors."""
        self.red, self.green, self.blue, self.alpha = (
            float(red),
            float(green),
            float(blue),
            float(alpha),
        )


class NvBbox_Coords(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("left", ctypes.c_float),
        ("top", ctypes.c_float),
        ("width", ctypes.c_float),
        ("height", ctypes.c_float),
    ]


class NvDsComp_BboxInfo(_OSDStruct):
    __slots__ = ()
    _fields_ = [("org_bbox_coords", NvBbox_Coords)]


class NvOSD_RectParams(_OSDStruct):
    __slots__ = ()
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


class NvOSD_FontParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("_font_name", ctypes.c_void_p),
        ("font_size", ctypes.c_uint),
        ("font_color", NvOSD_ColorParams),
    ]

    @property
    def font_name(self):
        return get_string(self._font_name) if self._font_name else ""

    @font_name.setter
    def font_name(self, name):
        # The meta engine never frees font_name (C plugins store literals),
        # so store a process-lifetime interned copy, never Python memory.
        self._font_name = _load().shim_intern_string(_cstr(name)) if name else None


class NvOSD_TextParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("_display_text", ctypes.c_void_p),
        ("x_offset", ctypes.c_uint),
        ("y_offset", ctypes.c_uint),
        ("font_params", NvOSD_FontParams),
        ("set_bg_clr", ctypes.c_int),
        ("text_bg_clr", NvOSD_ColorParams),
    ]

    @property
    def display_text(self):
        raw = _load().shim_text_params_get(ctypes.addressof(self))
        return raw.decode() if raw else ""

    @display_text.setter
    def display_text(self, s):
        # g_strdup'd: the meta engine g_frees display_text on pool return.
        _load().shim_text_params_set(ctypes.addressof(self), _cstr(s) if s is not None else None)


class NvOSD_MaskParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("data", ctypes.c_void_p),
        ("size", ctypes.c_uint),
        ("threshold", ctypes.c_float),
        ("width", ctypes.c_uint),
        ("height", ctypes.c_uint),
    ]


class NvOSD_LineParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("x1", ctypes.c_uint),
        ("y1", ctypes.c_uint),
        ("x2", ctypes.c_uint),
        ("y2", ctypes.c_uint),
        ("line_width", ctypes.c_uint),
        ("line_color", NvOSD_ColorParams),
    ]


class NvOSD_ArrowParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("x1", ctypes.c_uint),
        ("y1", ctypes.c_uint),
        ("x2", ctypes.c_uint),
        ("y2", ctypes.c_uint),
        ("arrow_width", ctypes.c_uint),
        ("arrow_head", ctypes.c_int),  # NvOSD_Arrow_Head_Direction
        ("arrow_color", NvOSD_ColorParams),
        ("reserved", ctypes.c_uint),
    ]


class NvOSD_CircleParams(_OSDStruct):
    __slots__ = ()
    _fields_ = [
        ("xc", ctypes.c_uint),
        ("yc", ctypes.c_uint),
        ("radius", ctypes.c_uint),
        ("circle_color", NvOSD_ColorParams),
        ("has_bg_color", ctypes.c_uint),
        ("bg_color", NvOSD_ColorParams),
        ("circle_width", ctypes.c_uint),
        ("reserved", ctypes.c_uint),
    ]


# NvOSD_Arrow_Head_Direction (includes/nvll_osd_struct.h)
START_HEAD = 0
END_HEAD = 1
BOTH_HEAD = 2


class GList:
    """pyds-style list node: .data is the raw pointer for NvDs*.cast()."""

    __slots__ = ("_n",)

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


def _glist(node):
    """pyds returns None for a NULL GList (sample loops use `is not None`)."""
    return GList(node) if node else None


class _SlotArray:
    __slots__ = ("_owner", "_at", "_cls", "_nmax")

    def __init__(self, owner, at_fn, cls, nmax=MAX_ELEMENTS_IN_DISPLAY_META):
        self._owner = owner
        self._at = at_fn
        self._cls = cls
        self._nmax = nmax

    def __getitem__(self, i):
        i = int(i)
        if i < 0 or i >= self._nmax:
            raise IndexError(i)
        addr = self._at(self._owner._p, i)
        if not addr:
            raise IndexError(i)
        return self._cls.from_address(int(addr))

    def __len__(self):
        return self._nmax


class _MetaView:
    """Zero-copy view over one C meta struct. Only header fields can be set."""

    __slots__ = ("_p",)

    def __init__(self, ptr):
        self._p = _vp(ptr)

    @classmethod
    def cast(cls, data):
        return cls(get_ptr(data) if hasattr(data, "_p") else data)


class NvDsBaseMeta(_MetaView):
    __slots__ = ()

    @property
    def meta_type(self):
        return (
            _load().shim_base_meta_type(self._p)
            if _alive(self._p)
            else NvDsMetaType.NVDS_INVALID_META
        )

    @meta_type.setter
    def meta_type(self, v):
        if _alive(self._p):
            _load().shim_base_set_meta_type(self._p, int(v))

    batch_meta = _Field("NvDsBaseMeta", wrap=lambda p: NvDsBatchMeta.cast(p))
    uContext = _Field("NvDsBaseMeta")
    copy_func = _Field("NvDsBaseMeta")
    release_func = _Field("NvDsBaseMeta")


class NvDsObjectMeta(_MetaView):
    __slots__ = ()

    base_meta = _Field("NvDsObjectMeta", wrap=NvDsBaseMeta)
    parent = _Field("NvDsObjectMeta", wrap=lambda p: NvDsObjectMeta(p))
    unique_component_id = _Field("NvDsObjectMeta")
    object_id = _Field("NvDsObjectMeta")
    confidence = _Field("NvDsObjectMeta")
    tracker_confidence = _Field("NvDsObjectMeta")
    detector_bbox_info = _Field("NvDsObjectMeta", wrap=NvDsComp_BboxInfo)
    tracker_bbox_info = _Field("NvDsObjectMeta", wrap=NvDsComp_BboxInfo)
    mask_params = _Field("NvDsObjectMeta", wrap=NvOSD_MaskParams)
    text_params = _Field("NvDsObjectMeta", wrap=NvOSD_TextParams)
    misc_obj_info = _Field("NvDsObjectMeta")

    @property
    def class_id(self):
        return _load().shim_obj_class_id(self._p) if _alive(self._p) else 0

    @class_id.setter
    def class_id(self, v):
        if _alive(self._p):
            _load().shim_obj_set_class_id(self._p, int(v))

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
            return None
        return _glist(_load().shim_obj_classifier_list(self._p))

    @property
    def obj_user_meta_list(self):
        if not _alive(self._p):
            return None
        return _glist(_load().shim_obj_user_list(self._p))

    @property
    def user_meta_list(self):
        return self.obj_user_meta_list

    def add_classifier_meta(self, meta):
        nvds_add_classifier_meta_to_object(self, meta)

    def add_user_meta(self, meta):
        nvds_add_user_meta_to_obj(self, meta)

    def view(self):
        return self


class NvDsClassifierMeta(_MetaView):
    __slots__ = ()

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
            return None
        return _glist(_load().shim_classifier_label_list(self._p))

    @property
    def classifier_type(self):
        if not _alive(self._p):
            return ""
        raw = _load().shim_classifier_type(self._p)
        return raw.decode() if raw else ""


class NvDsLabelInfo(_MetaView):
    __slots__ = ()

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


class NvDsDisplayMeta(_MetaView):
    __slots__ = ()

    def _count(self, get):
        return get(self._p) if _alive(self._p) else 0

    def _set_count(self, setf, v):
        if _alive(self._p):
            setf(self._p, int(v))

    @property
    def base_meta(self):
        return NvDsBaseMeta(self._p)  # base_meta is the first member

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
        return _SlotArray(self, _load().shim_display_rect_at, NvOSD_RectParams)

    @property
    def text_params(self):
        return _SlotArray(self, _load().shim_display_text_at, NvOSD_TextParams)

    @property
    def line_params(self):
        return _SlotArray(self, _load().shim_display_line_at, NvOSD_LineParams)

    @property
    def arrow_params(self):
        return _SlotArray(self, _load().shim_display_arrow_at, NvOSD_ArrowParams)

    @property
    def circle_params(self):
        return _SlotArray(self, _load().shim_display_circle_at, NvOSD_CircleParams)


class NvDsUserMeta(_MetaView):
    __slots__ = ()

    @property
    def user_meta_data(self):
        if not _alive(self._p):
            return None
        return _load().shim_user_data(self._p)

    @user_meta_data.setter
    def user_meta_data(self, v):
        if _alive(self._p):
            p = get_ptr(v) if v else 0
            _load().shim_user_set_data(self._p, _vp(p) if p else ctypes.c_void_p(None))

    @property
    def base_meta(self):
        if not _alive(self._p):
            return NvDsBaseMeta(None)
        return NvDsBaseMeta(_load().shim_user_base(self._p))


class NvDsFrameMeta(_MetaView):
    __slots__ = ()

    base_meta = _Field("NvDsFrameMeta", wrap=NvDsBaseMeta)
    pad_index = _Field("NvDsFrameMeta")
    batch_id = _Field("NvDsFrameMeta")
    frame_num = _Field("NvDsFrameMeta")
    buf_pts = _Field("NvDsFrameMeta")
    ntp_timestamp = _Field("NvDsFrameMeta")
    source_id = _Field("NvDsFrameMeta")
    num_surfaces_per_frame = _Field("NvDsFrameMeta")
    source_frame_width = _Field("NvDsFrameMeta")
    source_frame_height = _Field("NvDsFrameMeta")
    surface_type = _Field("NvDsFrameMeta")
    surface_index = _Field("NvDsFrameMeta")
    num_obj_meta = _Field("NvDsFrameMeta")
    bInferDone = _Field("NvDsFrameMeta")
    misc_frame_info = _Field("NvDsFrameMeta")
    pipeline_width = _Field("NvDsFrameMeta")
    pipeline_height = _Field("NvDsFrameMeta")

    @property
    def obj_meta_list(self):
        if not _alive(self._p):
            return None
        return _glist(_load().shim_frame_obj_list(self._p))

    @property
    def display_meta_list(self):
        if not _alive(self._p):
            return None
        return _glist(_load().shim_frame_display_list(self._p))

    @property
    def frame_user_meta_list(self):
        if not _alive(self._p):
            return None
        return _glist(_load().shim_frame_user_list(self._p))

    def add_user_meta(self, meta):
        nvds_add_user_meta_to_frame(self, meta)

    def add_obj_meta(self, obj, parent=None):
        _load().shim_add_obj(self._p, _ptr(obj), _ptr(parent) if parent else None)

    def get_frame_user_meta_list(self):
        return self.frame_user_meta_list


class NvDsBatchMeta(_MetaView):
    __slots__ = ()

    def __init__(self, max_frames=1, ptr=None):
        if ptr is not None:
            self._p = _vp(ptr)
        else:
            self._p = _vp(_load().shim_create_batch(max_frames))

    @classmethod
    def cast(cls, data):
        return cls(ptr=get_ptr(data) if hasattr(data, "_p") else data)

    base_meta = _Field("NvDsBatchMeta", wrap=NvDsBaseMeta)
    max_frames_in_batch = _Field("NvDsBatchMeta")
    num_frames_in_batch = _Field("NvDsBatchMeta")
    misc_batch_info = _Field("NvDsBatchMeta")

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
            return None
        return _glist(_load().shim_batch_frame_list(self._p))

    @property
    def batch_user_meta_list(self):
        if not _alive(self._p):
            return None
        return _glist(_load().shim_batch_user_list(self._p))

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


def nvds_acquire_frame_meta_from_pool(batch_meta):
    p = _load().shim_acquire_frame(_ptr(batch_meta))
    return NvDsFrameMeta.cast(p) if p else None


def nvds_add_frame_meta_to_batch(batch_meta, frame_meta):
    _load().shim_add_frame(_ptr(batch_meta), _ptr(frame_meta))


def nvds_acquire_obj_meta_from_pool(batch_meta):
    p = _load().shim_acquire_obj(_ptr(batch_meta))
    return NvDsObjectMeta.cast(p) if p else None


def nvds_add_obj_meta_to_frame(frame_meta, obj_meta, obj_parent=None):
    _load().shim_add_obj(_ptr(frame_meta), _ptr(obj_meta), _ptr(obj_parent))


def nvds_remove_obj_meta_from_frame(frame_meta, obj_meta):
    _load().shim_remove_obj(_ptr(frame_meta), _ptr(obj_meta))


def nvds_get_user_meta_type(meta_descriptor):
    """Registry type for a "COMPANY.COMPONENT.META" descriptor (>= NVDS_START_USER_META)."""
    return _load().shim_get_user_meta_type(_cstr(meta_descriptor))


# ---- user meta copy/release callbacks (pyds user_copyfunc/user_releasefunc) --
# The meta engine calls both with the NvDsUserMeta * and base_meta.uContext
# (nvdsmeta.h NvDsMetaCopyFunc/NvDsMetaReleaseFunc). Each Python function gets
# one C thunk. Thunks are never freed (metas copied in C keep pointing at
# them); unset_callback_funcs() disconnects them from Python instead.

_COPY_FUNC_T = ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p)
_RELEASE_FUNC_T = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)
_cb_generation = 0
_cb_thunks = {}  # (kind, func) -> (func, thunk) for the current generation
_cb_retired = []  # thunks from earlier generations: kept alive, disconnected


def _cb_thunk(kind, func):
    try:
        key = (kind, func)  # equal bound methods share one thunk
        hit = _cb_thunks.get(key)
    except TypeError:  # unhashable callable
        key = (kind, id(func))
        hit = _cb_thunks.get(key)
    if hit is not None:
        return hit[1]
    gen = _cb_generation

    if kind == "copy":

        def tramp(data, user_data):
            if gen != _cb_generation:
                return None
            try:
                return get_ptr(func(data, user_data)) or None
            except Exception:  # noqa: BLE001 - must not unwind into C
                traceback.print_exc()
                return None

        thunk = _COPY_FUNC_T(tramp)
    else:

        def tramp(data, user_data):
            if gen != _cb_generation:
                return
            try:
                func(data, user_data)
            except Exception:  # noqa: BLE001 - must not unwind into C
                traceback.print_exc()

        thunk = _RELEASE_FUNC_T(tramp)
    _cb_thunks[key] = (func, thunk)
    return thunk


def _fn_addr(thunk):
    return ctypes.cast(thunk, ctypes.c_void_p).value


def user_copyfunc(user_meta, func):
    """pyds: set func(data, user_data) -> payload as the user meta copy_func."""
    base = NvDsUserMeta.cast(user_meta).base_meta
    base.copy_func = _fn_addr(_cb_thunk("copy", func)) if func else 0


def user_releasefunc(user_meta, func):
    """pyds: set func(data, user_data) as the user meta release_func."""
    base = NvDsUserMeta.cast(user_meta).base_meta
    base.release_func = _fn_addr(_cb_thunk("release", func)) if func else 0


def unset_callback_funcs():
    """pyds: call before exit, after the pipeline is set to NULL. Metas that
    still hold our thunks then no-op (copy returns NULL) instead of running
    the Python functions. The thunks stay allocated for the process."""
    global _cb_generation
    _cb_generation += 1
    _cb_retired.extend(t for _f, t in _cb_thunks.values())
    _cb_thunks.clear()


def alloc_buffer(size):
    """pyds: zeroed C buffer (g_malloc0) of `size` bytes; returns its address."""
    return _load().shim_alloc_buffer(int(size)) or 0


def free_buffer(buffer):
    """pyds: free a buffer from alloc_buffer (g_free); NULL is a no-op."""
    p = get_ptr(buffer)
    if p:
        _load().shim_free_buffer(_vp(p))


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
    if isinstance(data, ctypes.Structure):
        return ctypes.addressof(data)
    return int(data)


def get_segmentation_masks(data):
    """Zero-copy class_map view, shape (height, width), matching pyds."""
    return _SegMaskView(data)


def _test_gst_buffer_with_batch(n=1):
    return _load().shim_test_gst_buffer_with_batch(n)


def _test_gst_buffer_unref(buf):
    _load().shim_gst_buffer_unref(_vp(buf))


def _test_gst_buffer_copy(buf):
    """gst_buffer_copy(): runs the NvDsMeta copy path (deep batch copy)."""
    return _load().shim_test_gst_buffer_copy(_vp(buf))


def _c_sizeof(struct_name):
    """sizeof() of a header struct as compiled into the shim (-1 if unknown)."""
    return _load().shim_struct_size(_cstr(struct_name))


def _c_offsetof(struct_name, field):
    """offsetof() of a header field as compiled into the shim (-1 if unknown)."""
    return _load().shim_field_offset(_cstr(struct_name), _cstr(field))


def _test_gst_buffer_with_surface(width, height):
    return _load().shim_test_gst_buffer_with_surface(width, height)


def _test_gst_buffer_with_raw_surface(width, height):
    return _load().shim_test_gst_buffer_with_raw_surface(width, height)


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


@functools.cache
def _nvds_buf_array_type():
    import numpy as np

    class NvDsBufArray(np.ndarray):
        """NumPy view of a mapped NvBufSurface plane; unmap() releases the map."""

        def unmap(self):
            view = self
            while isinstance(view, np.ndarray):
                view = view.base
            if isinstance(view, NvDsBufSurface):
                view.unmap()

    return np, NvDsBufArray


def get_nvds_buf_surface(gst_buffer_or_surf, batch_id=0):
    """Map plane 0 for CPU and return it as a NumPy array, as DS pyds does.

    Accepts a GstBuffer hash or an NvBufSurface pointer. The array is a view of
    the mapped plane (no copy), shaped (height, width, channels) for packed
    formats such as RGBA.
    """
    view = NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=False)
    np, array_type = _nvds_buf_array_type()
    return np.asarray(view).view(array_type)


class _NvDsGpuSurfaceInfo(tuple):
    """NVIDIA get_nvds_buf_surface_gpu result.

    Unpacks as (dtype, shape, strides, PyCapsule, size) and still unmaps.
    Array interfaces forward to the mapped view. SYSTEM memory raises
    AttributeError for __cuda_array_interface__ so hasattr stays false.
    """

    def __new__(cls, view, items):
        obj = tuple.__new__(cls, items)
        obj._view = view
        return obj

    def unmap(self):
        self._view.unmap()

    @property
    def __array_interface__(self):
        return self._view.__array_interface__

    @property
    def __cuda_array_interface__(self):
        try:
            return self._view.__cuda_array_interface__
        except AttributeError:
            raise AttributeError("__cuda_array_interface__") from None


class _UnmappedGpuSurface:
    """Device pointer with no CPU map. NvBufSurfaceMap can fail on a VA surface."""

    def __init__(self, addr, shape, strides):
        self._cuda = {
            "data": (int(addr), False),
            "shape": shape,
            "strides": strides,
            "typestr": "|u1",
            "version": 3,
        }

    def unmap(self):
        return None

    @property
    def __cuda_array_interface__(self):
        return self._cuda

    @property
    def __array_interface__(self):
        raise AttributeError("__array_interface__")


def _gpu_surface_capsule(addr):
    """PyCapsule with a NULL name. The sample calls PyCapsule_GetPointer(cap, None)."""
    new = ctypes.pythonapi.PyCapsule_New
    new.restype = ctypes.py_object
    new.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p]
    return new(ctypes.c_void_p(int(addr) if addr else 0), None, None)


def _gpu_surface_tuple(holder, shape, strides, addr, size):
    import numpy as np

    return _NvDsGpuSurfaceInfo(
        holder,
        (np.dtype(np.uint8), shape, strides, _gpu_surface_capsule(addr), int(size)),
    )


def _gpu_surface_from_device(surf, batch_id, dev):
    lib = _load()
    width = int(lib.shim_nvbuf_width(surf, batch_id))
    height = int(lib.shim_nvbuf_height(surf, batch_id))
    pitch = int(lib.shim_nvbuf_pitch(surf, batch_id, 0))
    channels = int(lib.shim_nvbuf_bpp(surf, batch_id, 0) or 0)
    if channels not in (3, 4) or width < 1 or height < 1 or pitch < width * channels:
        raise RuntimeError("get_nvds_buf_surface_gpu supports RGB and RGBA only")
    shape = (height, width, channels)
    strides = (pitch, channels, 1)
    holder = _UnmappedGpuSurface(int(dev), shape, strides)
    return _gpu_surface_tuple(holder, shape, strides, int(dev), pitch * height)


def get_nvds_buf_surface_gpu(gst_buffer_or_surf, batch_id=0):
    """RGB/RGBA surface as the CuPy sample unpacks it.

    Shape is (height, width, channels), strides (pitch, channels, 1), and the
    capsule points at the HIP device pointer when the surface is not SYSTEM.
    A device pointer is returned without NvBufSurfaceMap. VA surfaces often
    cannot map onto the CPU, and the sample only needs the device pointer.
    """
    lib = _load()
    surf = _vp(_resolve_nvbuf(gst_buffer_or_surf))
    batch_id = int(batch_id)
    if surf and lib.shim_nvbuf_memtype(surf) != NVBUF_MEM_SYSTEM:
        dev = lib.shim_nvbuf_device_addr(surf, batch_id, 0)
        if dev:
            return _gpu_surface_from_device(surf, batch_id, dev)
    view = NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=True)
    iface = view.__array_interface__
    shape = iface["shape"]
    if len(shape) != 3 or int(shape[2]) not in (3, 4):
        view.unmap()
        raise RuntimeError("get_nvds_buf_surface_gpu supports RGB and RGBA only")
    height, width, channels = int(shape[0]), int(shape[1]), int(shape[2])
    pitch = int(iface["strides"][0])
    try:
        dev = view.__cuda_array_interface__["data"][0]
    except AttributeError:
        dev = None
    addr = int(dev or iface["data"][0] or 0)
    return _gpu_surface_tuple(
        view,
        (height, width, channels),
        (pitch, channels, 1),
        addr,
        pitch * height,
    )


def unmap_nvds_buf_surface(hbuf_or_view, batch_id=0):
    if hbuf_or_view is None:
        return
    unmap = getattr(hbuf_or_view, "unmap", None)
    if callable(unmap):
        unmap()
        return
    lib = _load()
    lib.shim_nvbuf_unmap(_vp(_resolve_nvbuf(hbuf_or_view)), int(batch_id))


def _fnptr(func):
    addr = _addr(func)
    return ctypes.c_void_p(addr) if addr else ctypes.c_void_p(None)


def gst_buffer_add_nvds_meta(buffer, meta_data, user_data=None, copy_func=None, release_func=None):
    """Attach metadata with C gst_buffer_add_nvds_meta. Returns the NvDsMeta address."""
    meta = _load().shim_gst_buffer_add_nvds_meta(
        _vp(get_ptr(buffer)),
        _vp(get_ptr(meta_data)),
        _vp(get_ptr(user_data)) if user_data else ctypes.c_void_p(None),
        _fnptr(copy_func),
        _fnptr(release_func),
    )
    return int(meta) if meta else 0


def _nvds_batch_meta_copy_func():
    return _load().shim_nvds_batch_meta_copy_func()


def _nvds_batch_meta_release_func():
    return _load().shim_nvds_batch_meta_release_func()


def _test_gst_buffer_new():
    return _load().shim_test_gst_buffer_new()


def configure_source_for_ntp_sync(src_elem):
    """C configure_source_for_ntp_sync: set ntp-sync when that property exists."""
    _load().shim_configure_source_for_ntp_sync(_vp(get_ptr(src_elem)))


def nvds_set_input_system_timestamp(buffer, element_name):
    """C nvds_set_input_system_timestamp. None when latency measurement is off."""
    ptr = _load().shim_nvds_set_input_system_timestamp(_vp(get_ptr(buffer)), _cstr(element_name))
    return NvDsUserMeta.cast(ptr) if ptr else None


def nvds_add_reference_timestamp_meta(buffer, element_name, frame_id):
    """C nvds_add_reference_timestamp_meta (no-op unless latency measurement is on)."""
    _load().shim_nvds_add_reference_timestamp_meta(
        _vp(get_ptr(buffer)), _cstr(element_name), int(frame_id)
    )


def _test_latency_set_ids(user_meta, source_id, frame_num):
    _load().shim_test_latency_set_ids(_vp(get_ptr(user_meta)), int(source_id), int(frame_num))


def _test_latency_in_timestamp(user_meta):
    return float(_load().shim_test_latency_in_timestamp(_vp(get_ptr(user_meta))))


def _test_alloc_tensor():
    return _load().shim_test_alloc_tensor()


def _test_free_tensor(tensor):
    _load().shim_test_free_tensor(_vp(get_ptr(tensor)))


def _test_analytics_obj():
    return _load().shim_test_analytics_obj()


def _test_analytics_frame():
    return _load().shim_test_analytics_frame()


def _test_make_ntp_src():
    return _load().shim_test_make_ntp_src()


def _test_make_fakesrc():
    return _load().shim_test_make_fakesrc()


def _test_ntp_sync_value(elem):
    return int(_load().shim_test_ntp_sync_value(_vp(get_ptr(elem))))


def _test_gst_object_unref(obj):
    _load().shim_gst_object_unref(_vp(get_ptr(obj)))


def _publish(mod):
    names = getattr(mod, "__all__", None)
    if not names:
        names = [name for name in dir(mod) if not name.startswith("_")]
    for name in names:
        obj = getattr(mod, name)
        if isinstance(obj, types.ModuleType):
            continue
        globals()[name] = obj


from . import (  # noqa: E402
    _schema,
    _suite_meta,
)

_publish(_schema)
_publish(_suite_meta)
