# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyds_lite contract tests — census in docs/research/contracts/pyds_lite.pyi
and includes/nvdsmeta.h / gstnvdsmeta.h / nvbufsurface.h / gstnvdsinfer.h.
Written against those, not the shim.
"""

import ctypes
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds_lite as pyds

fails = 0

# includes/nvdsmeta.h: NVDS_BATCH_META = 1, then sequential.
# NVDSINFER_SEGMENTATION_META is the 13th positive enumerator.
_HDR_NVDSINFER_SEGMENTATION_META = 13
_HDR_NVDS_USER_META = 7
_HDR_MAX_LABEL_SIZE = 128
_HDR_MAX_DISPLAY_ELEMENTS = 16
_HDR_NVBUF_MEM_SYSTEM = 6


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def _glist_len(node):
    n = 0
    while node:
        n += 1
        node = node.next
    return n


def test_meta_census():
    check(pyds.UNTRACKED_OBJECT_ID == 0xFFFFFFFFFFFFFFFF, "UNTRACKED_OBJECT_ID")
    b = pyds.NvDsBatchMeta(2)
    check(b is not None, "batch create")
    f = b.acquire_frame_meta()
    b.add_frame_meta(f)
    o = b.acquire_obj_meta()
    b.add_obj_meta(f, o)
    view = pyds.NvDsObjectMeta.cast(o._p)
    view.obj_label = "person"
    check(view.obj_label == "person", "obj_label set/get")
    check(view.object_id == pyds.UNTRACKED_OBJECT_ID, "untracked default")
    view.class_id = 7
    check(view.class_id == 7, "class_id write roundtrip")
    view.rect_params.left = 11.5
    view.rect_params.top = 22.5
    view.rect_params.width = 33.5
    view.rect_params.height = 44.5
    check(view.rect_params.left == 11.5, "rect_params.left live")
    check(view.rect_params.top == 22.5, "rect_params.top live")
    check(abs(view.rect_params.width - 33.5) < 1e-4, "rect_params.width live")

    long_lab = "x" * 200
    view.obj_label = long_lab
    check(len(view.obj_label) < 200, "MAX_LABEL_SIZE truncates")
    check(len(view.obj_label) <= 127, "label fits MAX_LABEL_SIZE-1")

    n = 0
    node = f.obj_meta_list
    while node:
        obj = pyds.NvDsObjectMeta.cast(node.data)
        check(obj.class_id == 7, "cast GList.data")
        n += 1
        node = node.next
    check(n == 1 and f.num_obj_meta == 1, "one object on frame")

    pyds.nvds_acquire_meta_lock(b)
    pyds.nvds_release_meta_lock(b)
    check(pyds.get_string(view.obj_label).startswith("x"), "get_string")

    b.destroy()
    b.destroy()  # idempotent
    check(True, "double destroy")


def test_gst_buffer_batch():
    hbuf = pyds._test_gst_buffer_with_batch(2)
    check(hbuf, "test gst buffer")
    batch = pyds.gst_buffer_get_nvds_batch_meta(hbuf)
    check(batch is not None, "gst_buffer_get_nvds_batch_meta")
    wrapped = pyds.NvDsBatchMeta.cast(batch._p)
    check(wrapped is not None, "NvDsBatchMeta.cast")
    pyds._test_gst_buffer_unref(hbuf)


def test_surface_host_not_cuda():
    surf = pyds._alloc_nvds_buf_surface(8, 8)
    view = pyds.get_nvds_buf_surface(surf, 0)
    iface = view.__array_interface__
    check(iface["typestr"] == "|u1", "host typestr")
    check(iface["shape"][0] == 8, "host height")
    check(len(iface["strides"]) >= 1 and iface["strides"][0] >= 8, "host pitch stride")
    host_addr = iface["data"][0]
    check(host_addr, "mapped host addr")

    gpu = pyds.get_nvds_buf_surface_gpu(surf, 0)
    # SYSTEM memory must not advertise a CUDA/HIP device pointer.
    if hasattr(gpu, "__cuda_array_interface__"):
        cuda_addr = gpu.__cuda_array_interface__["data"][0]
        check(cuda_addr != host_addr, "SYSTEM cuda iface must not alias host addr")
    else:
        check(True, "SYSTEM has no __cuda_array_interface__")
    check(
        hasattr(gpu, "__array_interface__") or hasattr(view, "__array_interface__"),
        "host path remains",
    )

    pyds.unmap_nvds_buf_surface(view)
    pyds.unmap_nvds_buf_surface(gpu)
    pyds._free_nvds_buf_surface(surf)


def test_classifier_label_roundtrip():
    """batch → frame → object → classifier → label (includes/nvdsmeta.h)."""
    check(
        not issubclass(pyds.NvDsClassifierMeta, ctypes.Structure),
        "NvDsClassifierMeta is not a ctypes overlay of object-meta layout",
    )
    check(
        not issubclass(pyds.NvDsLabelInfo, ctypes.Structure),
        "NvDsLabelInfo is not a ctypes overlay of object-meta layout",
    )

    b = pyds.NvDsBatchMeta(1)
    f = b.acquire_frame_meta()
    b.add_frame_meta(f)
    o = b.acquire_obj_meta()
    b.add_obj_meta(f, o)

    check(_glist_len(o.classifier_meta_list) == 0, "classifier list empty before add")

    c = pyds.nvds_acquire_classifier_meta_from_pool(b)
    check(c is not None, "nvds_acquire_classifier_meta_from_pool")
    c.unique_component_id = 5
    pyds.nvds_add_classifier_meta_to_object(o, c)

    li = pyds.nvds_acquire_label_info_meta_from_pool(b)
    check(li is not None, "nvds_acquire_label_info_meta_from_pool")
    li.result_label = "person"
    li.result_prob = 0.91
    li.result_class_id = 3
    li.label_id = 1
    pyds.nvds_add_label_info_meta_to_classifier(c, li)

    nclass = 0
    cnode = o.classifier_meta_list
    while cnode:
        cm = pyds.NvDsClassifierMeta.cast(cnode.data)
        check(cm.unique_component_id == 5, "classifier unique_component_id")
        check(cm.num_labels == 1, "classifier num_labels from add")
        nlab = 0
        lnode = cm.label_info_list
        while lnode:
            lab = pyds.NvDsLabelInfo.cast(lnode.data)
            check(lab.result_label == "person", "label result_label")
            check(abs(lab.result_prob - 0.91) < 1e-4, "label result_prob")
            check(lab.result_class_id == 3, "label result_class_id")
            check(lab.label_id == 1, "label label_id")
            nlab += 1
            lnode = lnode.next
        check(nlab == 1, "one NvDsLabelInfo on classifier")
        nclass += 1
        cnode = cnode.next
    check(nclass == 1, "one NvDsClassifierMeta on object")
    check(cnode is None or not cnode, "classifier list terminates")

    b.destroy()


def test_display_meta_roundtrip():
    """NvDsDisplayMeta on frame_meta.display_meta_list (nvdsmeta.h)."""
    check(
        not issubclass(pyds.NvDsDisplayMeta, ctypes.Structure),
        "NvDsDisplayMeta is not a ctypes overlay of object-meta layout",
    )
    b = pyds.NvDsBatchMeta(1)
    f = b.acquire_frame_meta()
    b.add_frame_meta(f)
    check(_glist_len(f.display_meta_list) == 0, "display list empty before add")

    d = pyds.nvds_acquire_display_meta_from_pool(b)
    check(d is not None, "nvds_acquire_display_meta_from_pool")
    d.num_rects = 1
    d.rect_params[0].left = 10.0
    d.rect_params[0].top = 20.0
    d.rect_params[0].width = 30.0
    d.rect_params[0].height = 40.0
    d.num_labels = 1
    d.text_params[0].display_text = "frame"
    d.text_params[0].x_offset = 4
    d.text_params[0].y_offset = 8
    pyds.nvds_add_display_meta_to_frame(f, d)

    n = 0
    node = f.display_meta_list
    while node:
        dm = pyds.NvDsDisplayMeta.cast(node.data)
        check(dm.num_rects == 1, "display num_rects authoritative")
        check(abs(dm.rect_params[0].left - 10.0) < 1e-4, "display rect_params live")
        check(abs(dm.rect_params[0].height - 40.0) < 1e-4, "display rect height")
        check(dm.num_labels == 1, "display num_labels")
        check(dm.text_params[0].display_text == "frame", "display text_params")
        check(dm.text_params[0].x_offset == 4, "display text x_offset")
        n += 1
        node = node.next
    check(n == 1, "one NvDsDisplayMeta on frame")
    b.destroy()


def test_user_meta_lists():
    """frame_user_meta_list / obj_user_meta_list / batch_user_meta_list."""
    check(
        not issubclass(pyds.NvDsUserMeta, ctypes.Structure),
        "NvDsUserMeta is not a ctypes overlay of object-meta layout",
    )
    b = pyds.NvDsBatchMeta(1)
    f = b.acquire_frame_meta()
    b.add_frame_meta(f)
    o = b.acquire_obj_meta()
    b.add_obj_meta(f, o)

    um_f = pyds.nvds_acquire_user_meta_from_pool(b)
    um_o = pyds.nvds_acquire_user_meta_from_pool(b)
    um_b = pyds.nvds_acquire_user_meta_from_pool(b)
    check(um_f and um_o and um_b, "nvds_acquire_user_meta_from_pool")
    um_f.user_meta_data = 0x1001
    um_o.user_meta_data = 0x1002
    um_b.user_meta_data = 0x1003
    um_f.base_meta.meta_type = _HDR_NVDS_USER_META
    pyds.nvds_add_user_meta_to_frame(f, um_f)
    pyds.nvds_add_user_meta_to_obj(o, um_o)
    pyds.nvds_add_user_meta_to_batch(b, um_b)

    fu = pyds.NvDsUserMeta.cast(f.frame_user_meta_list.data)
    ou = pyds.NvDsUserMeta.cast(o.obj_user_meta_list.data)
    bu = pyds.NvDsUserMeta.cast(b.batch_user_meta_list.data)
    check(int(fu.user_meta_data) == 0x1001, "frame_user_meta_list payload")
    check(int(ou.user_meta_data) == 0x1002, "obj_user_meta_list payload")
    check(int(bu.user_meta_data) == 0x1003, "batch_user_meta_list payload")
    check(_glist_len(f.frame_user_meta_list) == 1, "one frame user meta")
    check(_glist_len(o.obj_user_meta_list) == 1, "one obj user meta")
    check(_glist_len(b.batch_user_meta_list) == 1, "one batch user meta")
    check(int(fu.base_meta.meta_type) == _HDR_NVDS_USER_META, "user base_meta.meta_type")
    b.destroy()


def test_segmentation_masks():
    """get_segmentation_masks over NvDsInferSegmentationMeta.class_map (gstnvdsinfer.h)."""
    check(
        pyds.NVDSINFER_SEGMENTATION_META == _HDR_NVDSINFER_SEGMENTATION_META,
        "NVDSINFER_SEGMENTATION_META enumerator",
    )
    b = pyds.NvDsBatchMeta(1)
    f = b.acquire_frame_meta()
    b.add_frame_meta(f)
    w, h = 4, 3
    seg = pyds._alloc_segmentation_meta(w, h, 2)
    check(seg, "alloc NvDsInferSegmentationMeta")
    pyds._seg_set_class(seg, 1, 2, 7)
    um = pyds.nvds_acquire_user_meta_from_pool(b)
    um.user_meta_data = seg
    um.base_meta.meta_type = pyds.NVDSINFER_SEGMENTATION_META
    pyds.nvds_add_user_meta_to_frame(f, um)

    found = 0
    node = f.frame_user_meta_list
    while node:
        user = pyds.NvDsUserMeta.cast(node.data)
        if int(user.base_meta.meta_type) == pyds.NVDSINFER_SEGMENTATION_META:
            found += 1
            segmeta = pyds.NvDsInferSegmentationMeta.cast(user.user_meta_data)
            check(segmeta.width == w and segmeta.height == h, "segmeta width/height")
            masks = pyds.get_segmentation_masks(segmeta)
            check(tuple(masks.shape) == (h, w), "mask shape height x width")
            iface = masks.__array_interface__
            check(iface["typestr"] in ("<i4", "i4", "<i", "|i4"), "class_map int32")
            addr = iface["data"][0]
            check(addr, "class_map pointer")
            pix = ctypes.c_int.from_address(int(addr) + (1 * w + 2) * ctypes.sizeof(ctypes.c_int))
            check(pix.value == 7, "class_map[y*width+x] pixel")
        node = node.next
    check(found == 1, "walked NVDSINFER_SEGMENTATION_META user meta")
    um.user_meta_data = 0
    pyds._free_segmentation_meta(seg)
    b.destroy()


def test_surface_map_unmap_roundtrip():
    """SYSTEM NvBufSurface map, write, unmap, map again (nvbufsurface.h)."""
    check(pyds.NVBUF_MEM_SYSTEM == _HDR_NVBUF_MEM_SYSTEM, "NVBUF_MEM_SYSTEM")
    surf = pyds._alloc_nvds_buf_surface(8, 8)
    view = pyds.get_nvds_buf_surface(surf, 0)
    addr = view.__array_interface__["data"][0]
    check(addr, "map addr")
    pix = (ctypes.c_ubyte * 4).from_address(int(addr))
    pix[0], pix[1], pix[2], pix[3] = 11, 22, 33, 44
    pyds.unmap_nvds_buf_surface(view)

    view2 = pyds.get_nvds_buf_surface(surf, 0)
    addr2 = view2.__array_interface__["data"][0]
    pix2 = (ctypes.c_ubyte * 4).from_address(int(addr2))
    check(list(pix2) == [11, 22, 33, 44], "SYSTEM write survives unmap/remap")
    pyds.unmap_nvds_buf_surface(view2)
    pyds._free_nvds_buf_surface(surf)


def test_surface_from_gst_buffer():
    """pyds get_nvds_buf_surface(hash(gst_buffer), batch_id) — GstBuffer holds NvBufSurface."""
    hbuf = pyds._test_gst_buffer_with_surface(8, 8)
    check(hbuf, "gst buffer wrapping SYSTEM NvBufSurface")
    view = pyds.get_nvds_buf_surface(hbuf, 0)
    iface = view.__array_interface__
    check(iface["shape"][0] == 8, "gst-wrapped surface height")
    check(iface["data"][0], "gst-wrapped mapped addr")
    pyds.unmap_nvds_buf_surface(view)
    pyds.unmap_nvds_buf_surface(hbuf, 0)
    pyds._test_gst_buffer_unref(hbuf)


def test_surface_is_numpy_rgba():
    """get_nvds_buf_surface returns the frame as a NumPy array (RGBA), as the
    DS pyds docstring states (deepstream_python_apps bindings/docstrings/
    functionsdoc.h, get_nvds_buf_surface). The imagedata sample hands it to
    cv2.line and np.array(n_frame, copy=True) directly."""
    import numpy as np

    hbuf = pyds._test_gst_buffer_with_surface(8, 4)
    frame = pyds.get_nvds_buf_surface(hbuf, 0)
    check(isinstance(frame, np.ndarray), "get_nvds_buf_surface returns numpy.ndarray")
    check(frame.dtype == np.uint8, "RGBA frame dtype uint8")
    check(frame.shape == (4, 8, 4), "RGBA frame shape (height, width, 4)")
    # A view of the mapped plane, not a copy: a write is seen by a second map.
    frame[1, 2] = (9, 8, 7, 6)
    again = pyds.get_nvds_buf_surface(hbuf, 0)
    check(list(again[1, 2]) == [9, 8, 7, 6], "array is a view of the mapped surface")
    copy = np.array(frame, copy=True, order="C")
    check(copy.flags["C_CONTIGUOUS"] and copy.shape == (4, 8, 4), "np.array copy of the frame")
    pyds.unmap_nvds_buf_surface(again)
    pyds.unmap_nvds_buf_surface(frame)
    pyds.unmap_nvds_buf_surface(hbuf, 0)
    pyds._test_gst_buffer_unref(hbuf)


def test_surface_gpu_device_if_available():
    """__cuda_array_interface__ only when memType is not SYSTEM and a device ptr exists."""
    create = getattr(pyds, "_alloc_nvds_buf_surface_mem", None)
    if create is None:
        check(True, "no device-alloc helper (CPU map is the minimum)")
        return
    surf = create(8, 8, getattr(pyds, "NVBUF_MEM_CUDA_DEVICE", 2))
    if not surf:
        print("SKIP CUDA_DEVICE NvBufSurface (VA/HIP unavailable)")
        return
    gpu = pyds.get_nvds_buf_surface_gpu(surf, 0)
    host = pyds.get_nvds_buf_surface(surf, 0)
    host_addr = host.__array_interface__["data"][0]
    if hasattr(gpu, "__cuda_array_interface__"):
        dev = gpu.__cuda_array_interface__["data"][0]
        check(dev, "device iface has pointer")
        check(int(dev) != int(host_addr or 0), "device ptr is not host map addr")
    pyds.unmap_nvds_buf_surface(gpu)
    pyds.unmap_nvds_buf_surface(host)
    pyds._free_nvds_buf_surface(surf)


def test_header_constants():
    check(pyds.MAX_LABEL_SIZE == _HDR_MAX_LABEL_SIZE, "MAX_LABEL_SIZE")
    check(
        pyds.MAX_ELEMENTS_IN_DISPLAY_META == _HDR_MAX_DISPLAY_ELEMENTS,
        "MAX_ELEMENTS_IN_DISPLAY_META",
    )


def test_frame_and_object_accessors():
    """Exercise pyds_lite shim getters/setters across frame and object metadata."""
    hbuf = pyds._test_gst_buffer_with_batch(1)
    try:
        batch = pyds.gst_buffer_get_nvds_batch_meta(hbuf)
        check(batch is not None, "batch meta for accessor test")
        frame_in = pyds.nvds_acquire_frame_meta_from_pool(batch)
        pyds.nvds_add_frame_meta_to_batch(batch, frame_in)
        frame = pyds.NvDsFrameMeta.cast(batch.frame_meta_list.data)
        check(frame.batch_id == 0, "frame batch_id getter")
        check(frame.frame_num >= 0, "frame frame_num getter")
        check(frame.source_id >= 0, "frame source_id getter")
        check(frame.pad_index >= 0, "frame pad_index getter")
        check(frame.buf_pts >= 0, "frame buf_pts getter")
        obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
        obj.class_id = 3
        obj.obj_label = "bike"
        obj.rect_params.left = 12.0
        obj.rect_params.top = 14.0
        obj.rect_params.width = 40.0
        obj.rect_params.height = 30.0
        pyds.nvds_add_obj_meta_to_frame(frame, obj, None)
        check(frame.num_obj_meta == 1, "frame num_obj_meta == 1")
        obj2 = pyds.NvDsObjectMeta.cast(frame.obj_meta_list.data)
        check(obj2.class_id == 3, "obj class_id roundtrip")
        check(obj2.obj_label == "bike", "obj_label roundtrip")
        check(obj2.object_id >= 0, "obj object_id getter")
        check(obj2.confidence >= 0.0, "obj confidence getter")
        check(
            obj2.rect_params.left == 12.0
            and obj2.rect_params.top == 14.0
            and obj2.rect_params.width == 40.0
            and obj2.rect_params.height == 30.0,
            "obj rect_params roundtrip",
        )
    finally:
        pyds._test_gst_buffer_unref(hbuf)


def main():
    test_meta_census()
    test_gst_buffer_batch()
    test_surface_host_not_cuda()
    test_classifier_label_roundtrip()
    test_display_meta_roundtrip()
    test_user_meta_lists()
    test_segmentation_masks()
    test_surface_map_unmap_roundtrip()
    test_surface_from_gst_buffer()
    test_surface_is_numpy_rgba()
    test_surface_gpu_device_if_available()
    test_header_constants()
    test_frame_and_object_accessors()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pyds_lite census conformance passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
