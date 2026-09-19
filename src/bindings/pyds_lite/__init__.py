"""pyds_lite — pyds-compatible subset over libnvds_meta via ctypes shim.
Porting rule: `import pyds` → `import pyds_lite as pyds` for the census surface.
"""

import ctypes
import pathlib

UNTRACKED_OBJECT_ID = 0xFFFFFFFFFFFFFFFF
NVBUF_MEM_SYSTEM = 6  # includes/nvbufsurface.h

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
        ("shim_list_data", void_p, [void_p]),
        ("shim_list_next", void_p, [void_p]),
        ("shim_create_batch", void_p, [ctypes.c_uint]),
        ("shim_acquire_frame", void_p, [void_p]),
        ("shim_add_frame", None, [void_p, void_p]),
        ("shim_acquire_obj", void_p, [void_p]),
        ("shim_add_obj", None, [void_p, void_p, void_p]),
        ("shim_frame_obj_list", void_p, [void_p]),
        ("shim_frame_num_objs", ctypes.c_uint, [void_p]),
        ("shim_batch_frame_list", void_p, [void_p]),
        ("shim_destroy_batch", ctypes.c_int, [void_p]),
        ("shim_acquire_meta_lock", None, [void_p]),
        ("shim_release_meta_lock", None, [void_p]),
        ("shim_test_gst_buffer_with_batch", void_p, [ctypes.c_uint]),
        ("shim_gst_buffer_get_nvds_batch_meta", void_p, [void_p]),
        ("shim_gst_buffer_unref", None, [void_p]),
        ("shim_nvbuf_create", void_p, [ctypes.c_uint, ctypes.c_uint]),
        ("shim_nvbuf_destroy", ctypes.c_int, [void_p]),
        ("shim_nvbuf_map", ctypes.c_int, [void_p, ctypes.c_int]),
        ("shim_nvbuf_unmap", ctypes.c_int, [void_p, ctypes.c_int]),
        ("shim_nvbuf_addr", void_p, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_width", ctypes.c_uint, [void_p, ctypes.c_int]),
        ("shim_nvbuf_height", ctypes.c_uint, [void_p, ctypes.c_int]),
        ("shim_nvbuf_pitch", ctypes.c_uint, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_bpp", ctypes.c_uint, [void_p, ctypes.c_int, ctypes.c_int]),
        ("shim_nvbuf_memtype", ctypes.c_uint, [void_p]),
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

    def view(self):
        return self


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

    def destroy(self):
        if _alive(self._p):
            _load().shim_destroy_batch(self._p)
            self._p = ctypes.c_void_p(None)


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
    _load().shim_acquire_meta_lock(batch_meta._p)


def nvds_release_meta_lock(batch_meta):
    _load().shim_release_meta_lock(batch_meta._p)


def get_string(string):
    if string is None:
        return ""
    if isinstance(string, bytes):
        return string.decode()
    if isinstance(string, str):
        return string
    raw = ctypes.cast(int(string), ctypes.c_char_p).value
    return raw.decode() if raw else ""


def _test_gst_buffer_with_batch(n=1):
    return _load().shim_test_gst_buffer_with_batch(n)


def _test_gst_buffer_unref(buf):
    _load().shim_gst_buffer_unref(_vp(buf))


class NvDsBufSurface:
    """Zero-copy view of an NvBufSurface plane.
    Host (SYSTEM) → __array_interface__. Device memType → __cuda_array_interface__.
    """

    def __init__(self, surf, batch_id=0, plane=0, gpu=False):
        lib = _load()
        self._surf = _vp(surf)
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
        # Only advertise a CUDA-shaped device dict for non-SYSTEM memory.
        if gpu and mem != NVBUF_MEM_SYSTEM:
            self.__cuda_array_interface__ = dict(iface)

    def unmap(self):
        _load().shim_nvbuf_unmap(self._surf, self._index)


def _alloc_nvds_buf_surface(width, height):
    p = _load().shim_nvbuf_create(width, height)
    if not p:
        raise RuntimeError("NvBufSurfaceCreate failed")
    return p


def _free_nvds_buf_surface(surf):
    return _load().shim_nvbuf_destroy(_vp(surf))


# Census names used by scripts; alloc/free stay underscored (not in pyds).
alloc_nvds_buf_surface = _alloc_nvds_buf_surface
free_nvds_buf_surface = _free_nvds_buf_surface


def get_nvds_buf_surface(gst_buffer_or_surf, batch_id=0):
    """Map plane 0 for CPU. Accepts an NvBufSurface pointer (int/c_void_p)."""
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=False)


def get_nvds_buf_surface_gpu(gst_buffer_or_surf, batch_id=0):
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=True)


def unmap_nvds_buf_surface(view):
    if view is not None:
        view.unmap()
