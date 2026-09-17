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
print("pyds_lite v0 conformance passed")
