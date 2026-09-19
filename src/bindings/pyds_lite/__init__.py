"""pyds_lite v0 — pyds-compatible subset over libnvds_meta via ctypes shim.
Porting rule: `import pyds` -> `import pyds_lite as pyds` for this surface."""

import ctypes
import pathlib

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
    for f, res in (
        ("shim_obj_label", ctypes.c_char_p),
        ("shim_obj_set_label", None),
        ("shim_obj_class_id", ctypes.c_int),
        ("shim_obj_object_id", ctypes.c_ulonglong),
        ("shim_obj_confidence", ctypes.c_float),
        ("shim_obj_bbox", None),
        ("shim_list_data", ctypes.c_void_p),
        ("shim_list_next", ctypes.c_void_p),
        ("shim_create_batch", ctypes.c_void_p),
        ("shim_acquire_frame", ctypes.c_void_p),
        ("shim_add_frame", None),
        ("shim_acquire_obj", ctypes.c_void_p),
        ("shim_add_obj", None),
        ("shim_frame_obj_list", ctypes.c_void_p),
        ("shim_frame_num_objs", ctypes.c_uint),
        ("shim_destroy_batch", ctypes.c_int),
        ("shim_nvbuf_create", ctypes.c_void_p),
        ("shim_nvbuf_destroy", ctypes.c_int),
        ("shim_nvbuf_map", ctypes.c_int),
        ("shim_nvbuf_unmap", ctypes.c_int),
        ("shim_nvbuf_addr", ctypes.c_void_p),
        ("shim_nvbuf_width", ctypes.c_uint),
        ("shim_nvbuf_height", ctypes.c_uint),
        ("shim_nvbuf_pitch", ctypes.c_uint),
        ("shim_nvbuf_bpp", ctypes.c_uint),
    ):
        getattr(_lib, f).restype = res
    return _lib


def _vp(x):
    return x if isinstance(x, ctypes.c_void_p) else ctypes.c_void_p(x)


class ObjectMeta:  # pyds-shaped view (attribute API)
    def __init__(self, ptr):
        self._p = _vp(ptr)
        _load()

    @property
    def object_id(self):
        return _load().shim_obj_object_id(self._p)

    @property
    def class_id(self):
        return _load().shim_obj_class_id(self._p)

    @property
    def confidence(self):
        return _load().shim_obj_confidence(self._p)

    @property
    def obj_label(self):
        return _load().shim_obj_label(self._p).decode()

    @obj_label.setter
    def obj_label(self, s):
        _load().shim_obj_set_label(self._p, s.encode())

    @property
    def rect_params(self):
        buf = (ctypes.c_float * 4)()
        _load().shim_obj_bbox(self._p, buf)

        class _R:
            left, top, width, height = buf[0], buf[1], buf[2], buf[3]

        return _R()


class FrameMeta:
    def __init__(self, ptr):
        self._p = _vp(ptr)
        _load()

    @property
    def num_obj_meta(self):
        return _load().shim_frame_num_objs(self._p)

    @property
    def obj_meta_list(self):  # pyds-style GList node iteration
        return _GList(_load().shim_frame_obj_list(self._p))


class _GList:
    def __init__(self, node):
        self._n = node
        _load()

    @property
    def data(self):
        return ObjectMeta(_load().shim_list_data(_vp(self._n))) if self._n else None

    @property
    def next(self):
        return _GList(_load().shim_list_next(_vp(self._n))) if self._n else None

    def __bool__(self):
        return bool(self._n)


class BatchMeta:
    def __init__(self, max_frames=1):
        self._p = _vp(_load().shim_create_batch(max_frames))

    def acquire_frame_meta(self):
        return FrameMeta(_load().shim_acquire_frame(self._p))

    def add_frame_meta(self, f):
        _load().shim_add_frame(self._p, f._p)

    def acquire_obj_meta(self):
        return _MetaPtr(_load().shim_acquire_obj(self._p))

    def add_obj_meta(self, f, o, parent=None):
        _load().shim_add_obj(f._p, o._p, parent._p if parent else None)

    def destroy(self):
        _load().shim_destroy_batch(self._p)


class _MetaPtr:
    def __init__(self, ptr):
        self._p = _vp(ptr)

    def view(self):
        return ObjectMeta(self._p)


class NvDsBufSurface:
    """Zero-copy view of an NvBufSurface plane. Exposes __array_interface__
    and __cuda_array_interface__ (HIP device ptr uses the CUDA-shaped dict
    pyds/CuPy expect)."""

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
        if gpu:
            self.__cuda_array_interface__ = dict(iface)

    def unmap(self):
        _load().shim_nvbuf_unmap(self._surf, self._index)


def alloc_nvds_buf_surface(width, height):
    p = _load().shim_nvbuf_create(width, height)
    if not p:
        raise RuntimeError("NvBufSurfaceCreate failed")
    return p


def free_nvds_buf_surface(surf):
    return _load().shim_nvbuf_destroy(_vp(surf))


def get_nvds_buf_surface(gst_buffer_or_surf, batch_id=0):
    """Map plane 0 for CPU. Accepts an NvBufSurface pointer (int/c_void_p).
    pyds passes hash(gst_buffer); pygobject GstBuffer mapping is follow-up."""
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=False)


def get_nvds_buf_surface_gpu(gst_buffer_or_surf, batch_id=0):
    return NvDsBufSurface(gst_buffer_or_surf, batch_id, 0, gpu=True)


def unmap_nvds_buf_surface(view):
    view.unmap()
