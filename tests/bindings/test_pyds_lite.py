import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
import pyds_lite as pyds

b = pyds.BatchMeta(2)
f = b.acquire_frame_meta()
b.add_frame_meta(f)
o = b.acquire_obj_meta()
b.add_obj_meta(f, o)
view = o.view()
view.obj_label = "person"
assert view.obj_label == "person"
assert view.object_id == 0xFFFFFFFFFFFFFFFF, "UNTRACKED default exposed"
n = 0
node = f.obj_meta_list
while node:
    assert node.data.obj_label == "person"
    n += 1
    node = node.next
assert n == 1 and f.num_obj_meta == 1
b.destroy()

surf = pyds.alloc_nvds_buf_surface(8, 8)
view = pyds.get_nvds_buf_surface(surf, 0)
assert view.__array_interface__["typestr"] == "|u1"
assert view.__array_interface__["shape"][0] == 8
assert view.__array_interface__["data"][0]
gpu = pyds.get_nvds_buf_surface_gpu(surf, 0)
assert gpu.__cuda_array_interface__["typestr"] == "|u1"
assert gpu.__cuda_array_interface__["shape"][0] == 8
pyds.unmap_nvds_buf_surface(view)
pyds.unmap_nvds_buf_surface(gpu)
pyds.free_nvds_buf_surface(surf)
print("pyds_lite v0 conformance passed")
