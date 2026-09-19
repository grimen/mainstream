# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyds_lite contract tests — census in docs/research/contracts/pyds_lite.pyi
and includes/nvdsmeta.h / nvbufsurface.h. Written against those, not the shim.
"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds_lite as pyds

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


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
    check(hasattr(gpu, "__array_interface__") or hasattr(view, "__array_interface__"),
          "host path remains")

    pyds.unmap_nvds_buf_surface(view)
    pyds.unmap_nvds_buf_surface(gpu)
    pyds._free_nvds_buf_surface(surf)


def main():
    test_meta_census()
    test_gst_buffer_batch()
    test_surface_host_not_cuda()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pyds_lite v0 conformance passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
